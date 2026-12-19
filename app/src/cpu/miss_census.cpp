// renut-ultimate (2026-12-13, game-code batch 3): the model behind miss_census.h. A measurement build only.
#if defined(RENUT_MISS_CENSUS)
#include "cpu/miss_census.h"
#include "cpu/miss_model.h"

#include <atomic>
#include <memory>
#include <vector>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace {

using namespace renut::miss;

#ifndef RENUT_MISS_L2_WAYS
#define RENUT_MISS_L2_WAYS 6
#endif
static_assert(RENUT_MISS_L2_WAYS >= 1 && RENUT_MISS_L2_WAYS <= int(kL2MostWays));
L2& SharedL2() {
  static L2* const l2 = [] {
    L2* l = new L2;
    l->ways = RENUT_MISS_L2_WAYS;
    return l;
  }();
  return *l2;
}

std::mutex g_mutex;
RexMissSite* g_sites = nullptr;
std::atomic<int64_t> g_next{0};

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// What each thread's model says in all: its cycles, the part it waited for loads, the part its prefetches waited.
struct Totals {
  uint64_t cycles = 0, waited = 0, prefetch_waited = 0, accesses = 0, prefetches = 0;
  Totals* next = nullptr;
};
Totals* g_threads = nullptr;

void Write() {
  std::lock_guard<std::mutex> lock(g_mutex);
  std::FILE* f = std::fopen("logs/miss_census.txt", "w");
  if (!f) return;
  uint32_t id = 0;
  for (RexMissSite* s = g_sites; s; s = s->next) s->id = ++id;
  for (const Totals* t = g_threads; t; t = t->next)
    if (t->accesses > 1000000)
      std::fprintf(f, "# thread: %llu accesses, %llu cycles, %llu waiting for loads, %llu in %llu prefetches\n", (unsigned long long)t->accesses,
                   (unsigned long long)t->cycles, (unsigned long long)t->waited, (unsigned long long)t->prefetch_waited, (unsigned long long)t->prefetches);
  std::fprintf(f, "# id file line accesses l1_misses waits_in_misses_worth 0 | step regular behind link chained value_step value_regular gap : offset misses lead by-id ...\n");
  for (RexMissSite* s = g_sites; s; s = s->next) {
    std::fprintf(f, "%u %s %u %llu %llu %llu %llu", s->id, s->file, s->line, (unsigned long long)s->n, (unsigned long long)s->l1,
                 (unsigned long long)(s->stall / kMemoryCycles), 0ull);
    if (s->behind) {
      std::fprintf(f, " | %d %llu %llu %u %llu %d %llu %llu :", s->usual, (unsigned long long)s->regular, (unsigned long long)(s->behind / kMemoryCycles), s->link,
                   (unsigned long long)s->chained, s->value_step, (unsigned long long)s->value_regular,
                   (unsigned long long)(s->gap / (s->gaps ? s->gaps : 1)));
      for (const RexMissLine& l : s->lines)
        if (l.misses >= kMemoryCycles)
          std::fprintf(f, " %d %llu %llu %u", int(l.off), (unsigned long long)(l.misses / kMemoryCycles), (unsigned long long)(l.lead / l.misses), l.by->id);
      std::fputs(" |", f);
      if (s->parent)
        std::fprintf(f, " ^ %u %u %u %u", s->parent->id, s->parent_off, s->parent_hits, s->parent_tries ? s->parent_tries : 1);
    }
    std::fputc('\n', f);
  }
  std::fclose(f);
  f = std::fopen("logs/miss_silent.txt", "w");
  if (!f) return;
  std::fprintf(f, "# stores: file line runs l1_misses l2_misses changed_nothing\n");
  for (RexMissSite* s = g_sites; s; s = s->next)
    if (s->store && s->l1) std::fprintf(f, "%s %u %llu %llu %llu %llu\n", s->file, s->line, (unsigned long long)s->n, (unsigned long long)s->l1, (unsigned long long)s->l2, (unsigned long long)s->silent);
  std::fclose(f);
}

void Register(RexMissSite& s) {
  if (s.registered) return;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (s.registered) return;
  s.registered = 1;
  s.next = g_sites;
  g_sites = &s;
}

thread_local Pointers<RexMissSite*> t_pointers;
using Source = Pointers<RexMissSite*>::Source;

void Charge(const Source& from, const RexMissSite* by, uint64_t cycles) {
  if (!from.site) return;
  RexMissSite& s = *from.site;
  s.behind += cycles;
  RexMissLine* low = &s.lines[0];
  for (RexMissLine& q : s.lines) {
    if (q.off == from.off && q.by == by) {
      q.misses += cycles;
      q.lead += cycles * from.lead;
      return;
    }
    if (q.misses < low->misses) low = &q;
  }
  *low = {uint16_t(from.off), by, low->misses + cycles, from.lead * (low->misses + cycles)};  // the cheapest gives way
}

// The trace (miss_census.h). Each thread fills a block of its own; full blocks go into the file's order as they fill.
struct Access {
  uint32_t ea, value, what;  // what: the site's number (20 bits), 1 << 20 a store, 2 << 20 the game's own prefetch, the thread << 24
};
constexpr uint32_t kBlock = 2048;
constexpr size_t kTrace = size_t(36) << 20;  // accesses in a trace: 432 MB
std::atomic<int> g_tracing{0};               // the trace's number, 0: none
std::atomic<uint32_t> g_thread_numbers{0};
std::mutex g_trace_mutex;
std::vector<Access> g_trace;
uint32_t g_trace_sites = 0, g_traces = 0;
std::FILE* g_trace_names = nullptr;
struct TraceBlock {
  Access at[kBlock];
  uint32_t n = 0, thread = 0;
  int of = 0;
};
thread_local std::unique_ptr<TraceBlock> t_block;

void TraceFlush(TraceBlock& b) {
  std::lock_guard<std::mutex> lock(g_trace_mutex);
  const int now = g_tracing.load(std::memory_order_relaxed);
  if (b.of == now && now && g_trace.size() + b.n <= kTrace) {
    g_trace.insert(g_trace.end(), b.at, b.at + b.n);
    if (g_trace.size() + kBlock > kTrace) {
      char name[64];
      std::snprintf(name, sizeof(name), "logs/miss_trace_%d.bin", now);
      if (std::FILE* f = std::fopen(name, "wb")) {
        std::fwrite(g_trace.data(), sizeof(Access), g_trace.size(), f);
        std::fclose(f);
      }
      std::vector<Access>().swap(g_trace);
      if (g_trace_names) std::fflush(g_trace_names);
      g_tracing.store(0, std::memory_order_relaxed);
    }
  }
  b.n = 0;
}

void TraceAccess(RexMissSite& s, uint32_t ea, uint32_t kind) {
  const int now = g_tracing.load(std::memory_order_relaxed);
  if (!now) return;
  if (!t_block) {
    t_block = std::make_unique<TraceBlock>();
    t_block->thread = ++g_thread_numbers;
  }
  TraceBlock& b = *t_block;
  if (b.of != now) {
    b.of = now;
    b.n = 0;
  }
  if (!s.trace) {
    std::lock_guard<std::mutex> lock(g_trace_mutex);
    if (!s.trace) {
      if (!g_trace_names) g_trace_names = std::fopen("logs/miss_trace_sites.txt", "w");
      s.trace = ++g_trace_sites;
      if (g_trace_names) std::fprintf(g_trace_names, "%u %s %u\n", s.trace, s.file, s.line);
    }
  }
  if (b.n == kBlock) TraceFlush(b);
  b.at[b.n++] = {ea, 0, (s.trace & 0xFFFFFu) | ((kind | (s.store ? 1u : 0u)) << 20) | (b.thread << 24)};
}

// A trace asked for? Looked at with each report (30 s) and at every 4,096th miss in between.
void TraceAsked() {
  if (g_tracing.load(std::memory_order_relaxed)) return;
  std::FILE* f = std::fopen("logs/miss_trace.go", "r");
  if (!f) return;
  std::fclose(f);
  std::remove("logs/miss_trace.go");
  std::lock_guard<std::mutex> lock(g_trace_mutex);
  g_trace.reserve(kTrace);
  g_tracing.store(int(++g_traces), std::memory_order_relaxed);
}

// What to know again when the thread waits for an access: who made it, and the pointer its address came from.
struct Tag {
  RexMissSite* site = nullptr;
  Source from;
};
thread_local Thread<Tag> t_time;
thread_local Totals* t_totals = nullptr;

}  // namespace

thread_local RexMissSite* rex_miss_last = nullptr;

void RexMissLoaded(RexMissSite& s, uint32_t ea, uint32_t value) {
  const int32_t d = int32_t(ea - s.last_ea);
  if (d == s.step && d != 0) ++s.regular;
  if (d == s.usual) {
    ++s.usual_votes;
  } else if (s.usual_votes == 0) {
    s.usual = d;
    s.usual_votes = 1;
  } else {
    --s.usual_votes;
  }
  s.step = d;
  s.last_ea = ea;
  const uint32_t link = ea - s.last_value;
  if (link < 4096) {
    if (link == s.link) ++s.chained;
    s.link = link;
  }
  const uint32_t now = t_time.now, gap = now - s.last_when;
  if (gap < 20000) {
    s.gap += gap;
    ++s.gaps;
  }
  s.last_when = now;
  // the usual distance of the pointers themselves, by majority vote
  const int32_t vd = int32_t(value - s.last_value);
  if (vd != 0) {
    if (vd == s.value_step) {
      ++s.value_regular;
      ++s.value_old;
    } else if (s.value_old == 0) {
      s.value_step = vd;
      s.value_old = 1;
      s.value_regular = 1;
    } else {
      --s.value_old;
    }
  }
  s.last_value = value;
  if (g_tracing.load(std::memory_order_relaxed) && t_block && t_block->n) t_block->at[t_block->n - 1].value = value;
  if (value < 0x10000u || value >= 0xFFFF0000u) return;  // no address
  Register(s);
  t_time.Pointer(value);
  if ((s.n & 15) == 0) {
    ++s.parent_tries;
    if (const Source up = t_pointers.Find(ea, now); up.site) {
      if (up.site == s.parent && up.off == s.parent_off) {
        ++s.parent_votes;
        ++s.parent_hits;
      } else if (s.parent_votes == 0) {
        s.parent = up.site;
        s.parent_off = up.off;
        s.parent_votes = s.parent_hits = 1;
        s.parent_tries = 1;
      } else {
        --s.parent_votes;
      }
    }
  }
  t_pointers.Add(value, now, &s);
}

void RexMissHit(RexMissSite& s, uint32_t ea) {
  ++s.n;
  rex_miss_last = &s;
  TraceAccess(s, ea, 0);
  Thread<Tag>& t = t_time;
  if (!t_totals) {
    t_totals = new Totals;  // the writer may read it after the thread is gone
    std::lock_guard<std::mutex> lock(g_mutex);
    t_totals->next = g_threads;
    g_threads = t_totals;
  }
  t.Next([](const Tag& l, uint64_t stood) {
    l.site->stall += stood;
    Charge(l.from, l.site, stood);
  });
  const auto a = t.Access(SharedL2(), s.stride, ea);
  if (a.l1_miss) {
    Register(s);
    s.l2 += a.l2_miss;
    if ((++s.l1 & 0xFFF) == 0) {
      t_totals->cycles = t.cycles;
      t_totals->waited = t.waited;
      t_totals->prefetch_waited = t.prefetch_waited;
      t_totals->accesses = t.now;
      t_totals->prefetches = t.prefetches;
      TraceAsked();
      const int64_t now = NowMs();
      int64_t next = g_next.load(std::memory_order_relaxed);
      if (next == 0) {
        g_next.compare_exchange_strong(next, now + 30000);
      } else if (now >= next && g_next.compare_exchange_strong(next, now + 30000)) {
        Write();
      }
    }
  }
  if (s.store || !t.IsLate(a.ready)) return;  // the store buffer hides a store's miss
  Register(s);
  t.Wait(a.ready, {&s, t_pointers.Find(ea, t.now)});
}

void RexMissPrefetchFar(uint32_t ea) { t_time.PrefetchFar(SharedL2(), ea); }
void RexMissPrefetch(uint32_t ea) { t_time.Prefetch(SharedL2(), ea); }

void RexMissDcbt(RexMissSite& s, uint32_t ea) {
  TraceAccess(s, ea, 2);
  RexMissPrefetch(ea);
  RexMissPrefetch(ea + 64);
}

// What the byte loops skip (rex/ppc/byte_loops.h): strcmp, strlen, memcmp by length, for logs/miss_text.txt.
static std::atomic<uint64_t> g_text[3][33];
void RexTextCensus(int kind, uint32_t n) {
  if ((g_text[kind][n < 32 ? n : 32].fetch_add(1, std::memory_order_relaxed) & 0xFFFFF) != 0xFFFFF) return;
  if (std::FILE* f = std::fopen("logs/miss_text.txt", "w")) {
    for (int k = 0; k < 3; ++k) {
      std::fprintf(f, "%s:", k == 0 ? "strcmp" : k == 1 ? "strlen" : "memcmp");
      for (const auto& c : g_text[k]) std::fprintf(f, " %llu", (unsigned long long)c.load(std::memory_order_relaxed));
      std::fputc('\n', f);
    }
    std::fclose(f);
  }
}
#endif

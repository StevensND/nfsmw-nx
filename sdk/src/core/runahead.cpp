// renut-ultimate (2026-12-17, the redesign table's T14): the run-ahead helper. rex/runahead.h says what it is for; here is who it
// follows and how it spends its time.
//
// Who: every guest thread gets a run ring of its own at its start, while there are rings (kMostThreads); one more posts into the idle
// ring and nobody reads it. Only threads whose code has `run` rules post at all (REX_PF_RUN), so the rings of the others stay empty.
//
// The helper's time: it reads each followed ring's new words; a word asks for its rule's entries ahead of the loop at once. Between two
// looks it waits memory_runahead_look_us (it never spins at full speed: at the game threads' priority, 0x3B, the lowest the process may
// give (0x3F refused), on its own core, so any game thread or the renderer's stage there takes turns with it). Nothing the game does waits for it; without it the game runs as before.
#include <rex/runahead.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>

#if defined(__SWITCH__)
#include <switch.h>

#include <malloc.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "guest_memory_switch.h"  // RexGmBase
#include "threading_switch.h"

extern "C" void RexSwitchPerfSetThreadName(uint32_t handle, const char* name) __attribute__((weak));  // sdk/src/ui/switch_perf.cpp
// The in-run A/B's target 660 (app/src/renut_engine/gpu/banjo_renut_tuning.cpp): nonzero while its off half runs. Weak: a build without
// Renut's A/B has no such word, and the helper always asks.
extern "C" int rex_runahead_ab_off_ __attribute__((weak));
#endif

REXCVAR_DEFINE_BOOL(memory_runahead, true, "Memory",
                    "Switch (the redesign table's T14, rex/runahead.h): a helper thread asks for what a game loop will read some entries "
                    "ahead of it, from where the loop is now (the game's `run` rules; a build with RENUT_RUNAHEAD, ON). On at the user's word "
                    "(2026-12-18). A game without `run` rules has no helper. false: none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_runahead_cores, 8, "Memory",
                     "Switch: the cores the run-ahead helper may run on, a mask (8: core 3, the one the game's threads leave idle; 0: "
                     "the game's cores)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_runahead_look_us, 5, "Memory",
                     "Switch: the run-ahead helper's wait between two looks at the rings, in microseconds (0-1000; 0: a yield only)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// The cheaper helper (2026-12-17): the console's profile of the first
// form (22 % of core 3) had it wake about 89,000 times a second (a sleep only when a pass found nothing), two full barriers a slot a
// pass, and each post asking again for 7 of the previous post's 8 entries.
REXCVAR_DEFINE_INT32(memory_runahead_period_us, 50, "Memory",
                     "Switch: the run-ahead helper looks at the rings at most once in this many microseconds, busy or not (it sleeps "
                     "the rest of the period after each look; 0-2000; 0: the first form, a sleep of memory_runahead_look_us only "
                     "after a look that found nothing; 50: Beautiful Katamari's console tuning, 3.4 % of core 3 against the first "
                     "form's 22 %)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(memory_runahead_incremental, true, "Memory",
                    "Switch: a post of the same rule as the thread's last one, m entries further on (m below the rule's count), asks "
                    "only for its last m entries: the others were asked for by the posts before it. false: every post asks for all")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_runahead_skip_add, 12, "Memory",
                     "Switch: added to every run rule's first entry (how far ahead the helper starts asking; -64..64, the sum "
                     "clamped to 0..64)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(memory_runahead_from, "A0000000", "Memory",
                      "Switch: a peeked element is followed only where it points at or above this guest address (hex; the first "
                      "form: A0000000, the physical views; Beautiful Katamari's main thread also reads 00000000-02FFFFFF and the image)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(memory_runahead_to, "FFD00000", "Memory",
                      "Switch: ... and below this one (hex)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(memory_runahead_plain, "", "Memory",
                      "Switch: run rules (1-64, the order of the build's rules; \"3,7,12\") whose entries are asked for where they are, "
                      "without reading them as pointers (mode 0): the per-rule lines of the log show which rules' entries are rarely "
                      "pointers")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(memory_runahead_skip_rules, "", "Memory",
                      "Switch: run rules (1-64) the helper leaves alone (their posts are read and dropped)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_runahead_auto_drop, 10, "Memory",
                     "Switch: a run rule whose peeks found an object in fewer than this many per cent of them, once it has made "
                     "memory_runahead_auto_after peeks, is left alone from then on (Beautiful Katamari: 25 of its 64 rules read values, not "
                     "pointers: 55 % of the peeks for 0.4 % of the lines; 0: never)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_runahead_auto_after, 20000, "Memory",
                     "Switch: the peeks a run rule makes before memory_runahead_auto_drop judges it (1000-10000000)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_runahead_count_cap, 0, "Memory",
                     "Switch: at most this many entries a post (1-64; 0: each rule's own count)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::runahead {

#if defined(__SWITCH__)

namespace {

constexpr uint32_t kMostThreads = 16;

struct Slot {
  std::atomic<PPCContext*> ctx{nullptr};
  uint64_t* ring = nullptr;  // its own (made once, kept: a late post lands in it)
  uint32_t read = 0;         // words read, by their place in the ring
  uint32_t last_rule = 0;    // the thread's last post read (memory_runahead_incremental)
  uint32_t last_ea = 0;
};

// The helper's passes, counted at the end of each (release): ThreadEnds waits for the pass that may still hold the ending thread's
// context to end, instead of the first form's two full barriers a slot a pass. g_running: the helper's loop has started.
std::atomic<uint32_t> g_pass{0};
std::atomic<bool> g_running{false};

std::mutex g_mutex;
Slot g_slots[kMostThreads];
const Rule* g_rules = nullptr;
uint32_t g_rule_count = 0;
bool g_started = false;
Thread g_helper;
std::atomic<uint64_t> g_posts{0}, g_asks{0};

uint64_t* NewRing() {
  void* p = memalign(2 * kRingBytes, kRingBytes);  // on twice its size: the post's wrap clears bit kWrapBit
  if (p) std::memset(p, 0, kRingBytes);
  return static_cast<uint64_t*>(p);
}

// A guest word through the fault-safe look of the prefetch rules (sdk/src/core/exception_handler_switch.cpp, rex_spec_load): 0 where
// nothing is mapped. Big-endian, as the game wrote it.
[[gnu::noinline]] uint32_t Peek(const uint8_t* base, uint32_t ea) {
  uint32_t v;
  __asm__ __volatile__(
      "1:\tldr %w0, [%1]\n\t.pushsection rex_spec_load, \"a\", %%progbits\n\t.balign 4\n\t.word 1b - .\n\t.popsection"
      : "=r"(v)
      : "r"(base + ea)
      : "memory");
  return __builtin_bswap32(v);
}

void Main(void*) {
  if (RexSwitchPerfSetThreadName) RexSwitchPerfSetThreadName(threadGetCurHandle(), "run-ahead helper");
  const uint8_t* const base = RexGmBase();
  const s64 look = s64(std::clamp(int(REXCVAR_GET(memory_runahead_look_us)), 0, 1000)) * 1000;
  const u64 second = armGetSystemTickFreq();
  const u64 period = u64(std::clamp(int(REXCVAR_GET(memory_runahead_period_us)), 0, 2000)) * second / 1000000;
  const bool incremental = REXCVAR_GET(memory_runahead_incremental);
  const int skip_add = std::clamp(int(REXCVAR_GET(memory_runahead_skip_add)), -64, 64);
  const int count_cap = std::clamp(int(REXCVAR_GET(memory_runahead_count_cap)), 0, 64);
  uint64_t asks = 0, peeks = 0, posts = 0, passes = 0, sleeps = 0, cut = 0;
  uint64_t by_top[17] = {};  // what the peeks gave, by the top hex digit (16: zero)
  // per rule (1-64): posts, peeks, peeks that found an object (inside lo..hi), lines asked for
  struct PerRule { uint64_t posts, peeks, found, asks; };
  static PerRule per[Rule::kMost + 1] = {};
  uint32_t cur = 0;  // the rule being expanded
  const auto rule_list = [](const std::string& t) {
    uint64_t bits = 0;  // bit r: rule r listed (1-64)
    unsigned n = 0;
    bool digit = false;
    for (const char c : t + ",") {
      if (c >= '0' && c <= '9') n = n * 10 + unsigned(c - '0'), digit = true;
      else {
        if (digit && n >= 1 && n <= Rule::kMost) bits |= uint64_t(1) << (n - 1);
        n = 0, digit = false;
      }
    }
    return bits;
  };
  const uint64_t plain = rule_list(REXCVAR_GET(memory_runahead_plain));
  uint64_t dropped = rule_list(REXCVAR_GET(memory_runahead_skip_rules));
  const uint32_t auto_pct = uint32_t(std::clamp(int(REXCVAR_GET(memory_runahead_auto_drop)), 0, 100));
  const uint64_t auto_after = uint64_t(std::clamp(int(REXCVAR_GET(memory_runahead_auto_after)), 1000, 10000000));
  uint64_t judged = 0;  // bit r: rule r judged already
  u64 detail_at = armGetSystemTick() + 120 * armGetSystemTickFreq();
  const auto hex = [](const std::string& t, uint32_t dflt) {
    char* end = nullptr;
    const unsigned long v = std::strtoul(t.c_str(), &end, 16);
    return end && *end == 0 && !t.empty() ? uint32_t(v) : dflt;
  };
  const uint32_t lo = hex(REXCVAR_GET(memory_runahead_from), 0xA0000000u), hi = hex(REXCVAR_GET(memory_runahead_to), 0xFFD00000u);
  const auto ask = [base, &asks, &cur](uint32_t a) {
    __asm__ __volatile__("prfm pldl2keep, [%0]" : : "r"(base + a));
    ++asks, ++per[cur].asks;
  };
  const uint32_t lo_ = lo, hi_ = hi;  // the range a peek's word is followed in
  const auto peek = [base, &peeks, &by_top, &cur, &lo_, &hi_](uint32_t a) {
    ++peeks, ++per[cur].peeks;
    const uint32_t v = Peek(base, a);
    ++by_top[v ? v >> 28 : 16];
    if (v >= lo_ && v < hi_ && !(v & 3)) ++per[cur].found;
    return v;
  };
  REXLOG_INFO("[runahead] helper loop: period {} us, look {} us, incremental {}, skip {:+}, count cap {}, followed {:08X}-{:08X}",
              REXCVAR_GET(memory_runahead_period_us), look / 1000, incremental, skip_add, count_cap, lo, hi);
  g_running.store(true, std::memory_order_release);
  u64 said = armGetSystemTick();
  for (;;) {
    const u64 began = armGetSystemTick();
    uint32_t took = 0;
    // the A/B's off half: the rings are read (so the posts of that half are not asked for later) but nothing is asked
    const bool ab_off = &rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ != 0;
    for (Slot& s : g_slots) {
      if (!s.ring) continue;
      PPCContext* const ctx = s.ctx.load(std::memory_order_acquire);
      if (!ctx) continue;
      // 2026-12-18: the ring is read by its words, not by the thread's run_box: a post is never 0 (its rule's number + 1 is in the high
      // half) and the helper clears each word it reads, so the next unread word is the first non-zero one from where it stopped. The
      // thread's run_box may then live in a register for a whole loop (RENUT_RUNAHEAD_REG_POSTS: no load and store of it a post).
      uint32_t k = s.read;
      for (uint32_t seen = 0; seen < kRing; ++seen, k = (k + 1) % kRing) {
        const uint64_t w = std::atomic_ref<uint64_t>(s.ring[k]).load(std::memory_order_relaxed);
        if (!w) break;
        std::atomic_ref<uint64_t>(s.ring[k]).store(0, std::memory_order_relaxed);
        const uint32_t rule = uint32_t(w >> 32), ea = uint32_t(w);
        if (rule == 0 || rule > g_rule_count) continue;
        if ((dropped >> (rule - 1)) & 1) continue;
        if (auto_pct && !((judged >> (rule - 1)) & 1) && per[rule].peeks >= auto_after) {
          // the rule's entries have been read enough times to tell whether they are pointers
          judged |= uint64_t(1) << (rule - 1);
          const uint64_t pct100 = per[rule].found * 100;
          if (pct100 < uint64_t(auto_pct) * per[rule].peeks) {
            dropped |= uint64_t(1) << (rule - 1);
            REXLOG_INFO("[runahead] rule {} left alone: {:.1f} % of its {} peeks found an object (memory_runahead_auto_drop {})", rule,
                        100.0 * double(per[rule].found) / double(per[rule].peeks), per[rule].peeks, auto_pct);
            continue;
          }
        }
        Rule r = g_rules[rule - 1];
        if ((plain >> (rule - 1)) & 1) r.mode = 0;
        cur = rule, ++per[rule].posts;
        r.skip = uint16_t(std::clamp(int(r.skip) + skip_add, 0, 64));
        if (count_cap && r.count > count_cap) r.count = uint16_t(count_cap);
        if (incremental && rule == s.last_rule && r.step != 0) {
          // the loop moved m entries since the thread's last post: its first count - m entries were asked for then
          const int64_t d = int64_t(int32_t(ea - s.last_ea));
          if (d % r.step == 0) {
            const int64_t m = d / r.step;
            if (m >= 0 && m < r.count) {
              cut += uint32_t(r.count - m);
              r.skip = uint16_t(r.skip + r.count - m), r.count = uint16_t(m);
            }
          }
        }
        s.last_rule = rule, s.last_ea = ea;
        if (r.count && !ab_off) Expand(r, ea, peek, ask, lo, hi);
        ++took;
      }
      s.read = k;
    }
    g_pass.fetch_add(1, std::memory_order_release);
    ++passes, posts += took;
    const u64 now = armGetSystemTick();
    if (now - said >= 30 * second) {
      g_posts.store(posts, std::memory_order_relaxed), g_asks.store(asks, std::memory_order_relaxed);
      REXLOG_INFO("[runahead] {} posts, {} lines asked for, {} peeks, {} entries skipped as asked already; {} passes, {} sleeps", posts,
                  asks, peeks, cut, passes, sleeps);
      std::string tops;
      for (int i = 0; i < 17; ++i)
        if (by_top[i]) tops += fmt::format(" {}:{}", i == 16 ? std::string("zero") : fmt::format("{:X}", i), by_top[i]);
      REXLOG_INFO("[runahead] peeks by the top hex digit of what they read:{}", tops);
      said = now;
    }
    if (now >= detail_at) {
      // per rule, at two minutes and every five after: which rules' entries are pointers, and what each asks for
      detail_at = now + 300 * second;
      for (uint32_t i = 1; i <= g_rule_count; ++i) {
        const PerRule& q = per[i];
        if (!q.posts) continue;
        REXLOG_INFO("[runahead] rule {} (step {}, count {}, skip {}, mode {}{}): {} posts, {} peeks, {:.1f} % found an object, {} lines asked for",
                    i, g_rules[i - 1].step, g_rules[i - 1].count, g_rules[i - 1].skip, g_rules[i - 1].mode,
                    ((plain >> (i - 1)) & 1) ? ", plain" : "", q.posts, q.peeks, q.peeks ? 100.0 * double(q.found) / double(q.peeks) : 0.0,
                    q.asks);
      }
    }
    if (period) {
      // the rest of the period, busy or not
      const u64 used = now - began;
      if (used < period) svcSleepThread(s64((period - used) * 1000000000 / second)), ++sleeps;
    } else if (!took) {
      svcSleepThread(look), ++sleeps;  // (0: a yield to the threads of its priority)
    }
  }
}

}  // namespace

void Rules(const Rule* rules, uint32_t n) {
  std::lock_guard lock(g_mutex);
  g_rules = rules, g_rule_count = rules ? std::min<uint32_t>(n, Rule::kMost) : 0;
}

void ThreadStarts(PPCContext* ctx, const char* name) {
  if (!ctx || !REXCVAR_GET(memory_runahead)) return;
  std::lock_guard lock(g_mutex);
  if (!g_rule_count) return;
  for (Slot& s : g_slots) {
    if (s.ctx.load(std::memory_order_relaxed)) continue;
    if (!s.ring && !(s.ring = NewRing())) return;
    std::memset(s.ring, 0, kRingBytes);  // (a ring a thread had before: its unread words are not this thread's)
    s.read = 0;
    std::atomic_ref<uint64_t*>(ctx->run_box).store(s.ring, std::memory_order_release);
    s.ctx.store(ctx, std::memory_order_seq_cst);
    break;
  }
  if (g_started) return;
  g_started = true;
  if (R_FAILED(threadCreate(&g_helper, Main, nullptr, nullptr, 0x10000, 0x3B, -2))) {
    REXLOG_WARN("[runahead] no helper thread: the game runs without it");
    return;
  }
  const unsigned cores = unsigned(REXCVAR_GET(memory_runahead_cores)) & RexSwitchProcessCoreMask();
  svcSetThreadCoreMask(g_helper.handle, -1, cores ? cores : RexSwitchAppCoreMask());
  threadStart(&g_helper);
  REXLOG_INFO("[runahead] helper on cores {:#x}, {} rules (first thread {})", cores ? cores : RexSwitchAppCoreMask(), g_rule_count,
              name ? name : "?");
}

void ThreadEnds(PPCContext* ctx) {
  if (!ctx) return;
  std::lock_guard lock(g_mutex);
  for (Slot& s : g_slots) {
    if (s.ctx.load(std::memory_order_relaxed) != ctx) continue;
    std::atomic_ref<uint64_t*>(ctx->run_box).store(rex_runahead_idle_box(), std::memory_order_release);
    s.ctx.store(nullptr, std::memory_order_seq_cst);
    if (!g_running.load(std::memory_order_acquire)) continue;
    // a pass that read the context before the store above ends before the counter moves on (at most a period and a pass; it
    // sleeps between, so this is not a spin). 100 ms at most: then it goes on (the helper only reads run_box, and a ring outside
    // its slot's is ignored).
    const uint32_t p = g_pass.load(std::memory_order_seq_cst);
    for (int i = 0; i < 2000 && g_pass.load(std::memory_order_acquire) == p; ++i) svcSleepThread(50000);
  }
}

#else

void Rules(const Rule*, uint32_t) {}
void ThreadStarts(PPCContext*, const char*) {}
void ThreadEnds(PPCContext*) {}

#endif

}  // namespace rex::runahead

// The ring every thread starts with, and goes back to at its end: nobody reads it. On twice its size, so the post's wrap holds.
extern "C" uint64_t* rex_runahead_idle_box(void) noexcept {
#if defined(__SWITCH__)
  static uint64_t* const ring = [] {
    void* p = memalign(2 * rex::runahead::kRingBytes, rex::runahead::kRingBytes);
    if (!p) std::abort();
    return static_cast<uint64_t*>(p);
  }();
  return ring;
#else
  return nullptr;
#endif
}

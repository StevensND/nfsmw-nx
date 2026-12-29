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
#include <rex/helper_rest.h>  // port 1733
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
REXCVAR_DEFINE_INT32(memory_runahead_quiet_us, 300, "Memory",
                     "Switch (port 1512): once no post has come for this many microseconds the run-ahead helper looks only every "
                     "memory_runahead_quiet_times periods until one comes: its wake-ups are nearly all it costs (0-100000; 0: a look every "
                     "period, as before)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_runahead_quiet_times, 4, "Memory",
                     "Switch (port 1512): how many periods the run-ahead helper rests at a time while no posts come (1-20)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_helpers_rest_us, 5000, "Memory",
                     "Switch (port 1733): while every game thread that posts to it is in a wait, a memory helper (the run-ahead's and the "
                     "trail's) sleeps until the first of them is back, this many microseconds at most, instead of looking by the clock "
                     "(100-50000; 0: by the clock always, as before). In-run A/B 676")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(memory_runahead_incremental, true, "Memory",
                    "Switch: a post of the same rule as the thread's last one, m entries further on (m below the rule's count), asks "
                    "only for its last m entries: the others were asked for by the posts before it. false: every post asks for all")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_runahead_by_rule, 4, "Memory",
                     "Switch (port 1510): memory_runahead_incremental remembers the last post of each rule, not only the thread's, so "
                     "that two rules in one loop, whose posts come in turn, do not ask for everything again at every post; a rule's "
                     "last post counts for this many looks (1-64: about 0.1 ms each, the L2 keeps a line about 2 ms). 0: the thread's "
                     "last post only, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_runahead_max_pct, 9, "Memory",
                     "Switch (port 1510): the most the run-ahead helper may use of its core, in per cent of the last second (the user's "
                     "limit is 10): above it the helper asks for nothing until the share is down again. 0: no limit")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(memory_runahead_strides, true, "Memory",
                    "Switch (port 1510): the run rules that step over whole objects (mode 0: no pointer is read, the lines lie at fixed "
                    "steps from the loop's place) are followed. false: their posts are read and dropped")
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
                     "Switch: at most this many entries a post (1-512; 0: each rule's own count)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::runahead {

#if defined(__SWITCH__)

namespace {

constexpr uint32_t kMostThreads = 16;

struct Slot {
  std::atomic<PPCContext*> ctx{nullptr};
  uint64_t* ring = nullptr;  // its own (made once, kept: a late post lands in it)
  uint32_t starts = 0;       // how many threads have had it: a new one is read from the ring's start
  helper_rest::Poster* poster = nullptr;  // port 1733: when it waits and runs (null: not known)
};

// The helper's passes, counted at the end of each (release): ThreadEnds waits for the pass that may still hold the ending thread's
// context to end, instead of the first form's two full barriers a slot a pass. g_running: the helper's loop has started.
std::atomic<uint32_t> g_pass{0};
std::atomic<bool> g_running{false};
// Port 1482: how often a thread started or ended: only then does the helper go over the slots.
std::atomic<uint32_t> g_changes{0};

std::mutex g_mutex;
Slot g_slots[kMostThreads];
const Rule* g_rules = nullptr;
uint32_t g_rule_count = 0;
bool g_started = false;
Thread g_helper;

uint64_t* NewRing() {
  void* p = memalign(2 * kRingBytes, kRingBytes);  // on twice its size: the post's wrap clears bit kWrapBit
  if (p) std::memset(p, 0, kRingBytes);
  return static_cast<uint64_t*>(p);
}

// A guest word through the fault-safe look of the prefetch rules (sdk/src/core/exception_handler_switch.cpp, rex_spec_load): 0 where
// nothing is mapped. Big-endian, as the game wrote it.
// (inlined at its one place: the handler knows it by its table entry, and gives 0 in the register the instruction names)
[[gnu::always_inline]] inline uint32_t Peek(const uint8_t* base, uint32_t ea) {
  uint32_t v;
  __asm__ __volatile__(
      "1:\tldr %w0, [%1]\n\t.pushsection rex_spec_load, \"a\", %%progbits\n\t.balign 4\n\t.word 1b - .\n\t.popsection\n\t"
      ".pushsection rex_spec_load_own, \"a\", %%progbits\n\t.balign 4\n\t.word 1b - .\n\t.popsection"  // port 1485: not a rule's
      : "=r"(v)
      : "r"(base + ea));  // (nothing here waits for what the game writes, and the rule stays in registers over it)
  return __builtin_bswap32(v);
}

// Port 1482 (host code round, 2026-12-27): the helper's own state. 20,000 times a second it looks at the ring of every thread that has one, and
// nearly always there is nothing: that look is a load of the place and a load of the word there, for the followed threads alone, and the
// loads of all of them are on their way together (the first form took an acquire load of each slot's context, and every load behind
// one of those waits for it). The rules are made ready once; what is said in the log, read from the keys or judged lies out of the way.
// Port 1848: two lines, the first only read (with it: strides, a rule of mode 0, port 1510, which the in-run A/B's target 614 leaves alone; dropped, one left
// alone, by memory_runahead_skip_rules or judged so), the second its counts. (136 bytes before, three lines a post for most.)
struct alignas(64) RuleWork {
  Ready ready;
  alignas(64) uint64_t judge_at = 0;  // the peeks after which memory_runahead_auto_drop looks at it (all ones: never, or done)
  uint64_t posts = 0, peeks = 0, found = 0, asks = 0;  // found: peeks that found an object (inside from..to)
  uint64_t cut = 0;        // entries left out as asked for already
};
static_assert(sizeof(RuleWork) == 128);
struct Last {  // the thread's last post read (memory_runahead_incremental)
  uint32_t rule = 0, ea = 0;
};
struct Helper {
  uint32_t followed = 0, changes = 0;
  uint64_t* at[kMostThreads]{};  // the next word to read of each followed ring, side by side
  Last last[kMostThreads]{};
  uint8_t slot[kMostThreads]{};
  uint32_t starts[kMostThreads]{};  // by the slot
  uint32_t rules = 0;
  bool incremental = false;
  uint32_t fresh = 0;     // memory_runahead_by_rule
  uint32_t looks = 0;     // looks at the rings so far (never 0 while posts are read)
  Follow follow{0, 0};
  uint64_t by_top[17]{};  // what the peeks of one look in sixteen gave, by the top hex digit (16: zero)
  RuleWork work[Rule::kMost + 1];
  Asked asked[kMostThreads]{};  // port 1510: by the slot
  // what only the reports and the judge need
  uint64_t plain = 0;
  uint32_t auto_pct = 0;
  s64 look = 0;
  u64 second = 0, said = 0, detail_at = 0, due = 0;
  // port 1510: its limit (memory_runahead_max_pct)
  uint32_t max_pct = 0;
  bool stopped = false;      // above it: nothing is asked for
  uint32_t stops = 0;        // parts of a second it stood still, since the last report
  u64 busy = 0;              // its passes, by the clock (where the kernel does not tell its time)
  u64 share_at = 0;          // when the next part of a second ends
  u64 most_used = 0, most_took = 1;  // the busiest second since the last report
  Share share;
  Rest rest;  // port 1512
  // Port 1733, by the slot: the posts of this tenth of a second, the tenths in a row with fewer than kHeard, and whether it is waited for (it
  // posted enough in the last second, or is new: only such a thread's waits and runs count, and only it wakes the helper).
  static constexpr uint32_t kHeard = 8;
  uint32_t heard[kMostThreads]{}, silent[kMostThreads]{};
  bool listens[kMostThreads]{};
  helper_rest::Poster* poster[kMostThreads]{};
  s64 most_rest = 0;     // memory_helpers_rest_us, in ns; 0: never
  uint64_t still = 0;    // what StillOf said at the look before
  bool spare = false;    // port 1846: the game has time to spare: the rings are not looked at
  bool stale = false;    // the first look after that: what stands in the rings is read and dropped
  uint64_t rests = 0;
};
Helper g_h;  // (the helper's thread only)

uint64_t RuleList(const std::string& t) {
  uint64_t bits = 0;  // bit r: rule r + 1 listed (1-64)
  unsigned n = 0;
  bool digit = false;
  for (size_t i = 0; i <= t.size(); ++i) {
    const char c = i < t.size() ? t[i] : ',';
    if (c >= '0' && c <= '9') n = n * 10 + unsigned(c - '0'), digit = true;
    else {
      if (digit && n >= 1 && n <= Rule::kMost) bits |= uint64_t(1) << (n - 1);
      n = 0, digit = false;
    }
  }
  return bits;
}
uint32_t Hex(const std::string& t, uint32_t dflt) {
  char* end = nullptr;
  const unsigned long v = std::strtoul(t.c_str(), &end, 16);
  return end && *end == 0 && !t.empty() ? uint32_t(v) : dflt;
}

// The helper's own CPU time so far in ticks, the kernel's part of its sleeps with it; its passes by the clock where the kernel does not say.
u64 OwnTime(const Helper& h) {
  u64 ticks = 0;
  return R_SUCCEEDED(svcGetInfo(&ticks, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX)) && ticks ? ticks : h.busy;
}

// Port 1566 (memory round 3, 2026-12-27): not gnu::cold: Main always calls it, and GCC then takes that loop for cold as well
// (compiled for size, in .text.unlikely; tools/cold_callers.py).
[[gnu::noinline]] void Begins(Helper& h) {
  if (RexSwitchPerfSetThreadName) RexSwitchPerfSetThreadName(threadGetCurHandle(), "run-ahead helper");
  h.look = s64(std::clamp(int(REXCVAR_GET(memory_runahead_look_us)), 0, 1000)) * 1000;
  if (const int us = REXCVAR_GET(memory_helpers_rest_us); us > 0) h.most_rest = s64(std::clamp(us, 100, 50000)) * 1000;
  h.second = armGetSystemTickFreq();
  h.rest.period = u64(std::clamp(int(REXCVAR_GET(memory_runahead_period_us)), 0, 2000)) * h.second / 1000000;
  h.rest.quiet = u64(std::clamp(int(REXCVAR_GET(memory_runahead_quiet_us)), 0, 100000)) * h.second / 1000000;
  h.rest.times = uint32_t(std::clamp(int(REXCVAR_GET(memory_runahead_quiet_times)), 1, 20));
  h.rest.worked = armGetSystemTick();
  h.incremental = REXCVAR_GET(memory_runahead_incremental);
  h.fresh = uint32_t(std::clamp(int(REXCVAR_GET(memory_runahead_by_rule)), 0, 64));
  const bool strides = REXCVAR_GET(memory_runahead_strides);
  const int skip_add = std::clamp(int(REXCVAR_GET(memory_runahead_skip_add)), -64, 64);
  const int count_cap = std::clamp(int(REXCVAR_GET(memory_runahead_count_cap)), 0, 512);
  h.plain = RuleList(REXCVAR_GET(memory_runahead_plain));
  const uint64_t dropped = RuleList(REXCVAR_GET(memory_runahead_skip_rules));
  h.auto_pct = uint32_t(std::clamp(int(REXCVAR_GET(memory_runahead_auto_drop)), 0, 100));
  const uint64_t auto_after = uint64_t(std::clamp(int(REXCVAR_GET(memory_runahead_auto_after)), 1000, 10000000));
  const uint32_t lo = Hex(REXCVAR_GET(memory_runahead_from), 0xA0000000u), hi = Hex(REXCVAR_GET(memory_runahead_to), 0xFFD00000u);
  h.follow = Follow(lo, hi);
  h.rules = g_rule_count;  // (the app gives its rules once, before the first game thread)
  for (uint32_t i = 1; i <= h.rules; ++i) {
    RuleWork& w = h.work[i];
    w.ready = Prepare(g_rules[i - 1], skip_add, count_cap, (h.plain >> (i - 1)) & 1);
    w.ready.strides = g_rules[i - 1].mode == 0;
    w.ready.dropped = ((dropped >> (i - 1)) & 1) || (w.ready.strides && !strides);
    w.judge_at = h.auto_pct ? auto_after : ~uint64_t(0);
  }
  REXLOG_INFO("[runahead] helper loop: period {} us ({} times that after {} us without a post), look {} us, incremental {}, skip {:+}, count cap {}, followed {:08X}-{:08X}",
              REXCVAR_GET(memory_runahead_period_us), h.rest.times, h.rest.quiet * 1000000 / h.second, h.look / 1000, h.incremental, skip_add, count_cap, lo, hi);
  h.said = armGetSystemTick(), h.detail_at = h.said + 120 * h.second;
  h.max_pct = uint32_t(std::clamp(int(REXCVAR_GET(memory_runahead_max_pct)), 0, 100));
  h.share.Begin(h.said, OwnTime(h));
  h.due = h.share_at = h.said + h.second / Share::kParts;
}

// Port 1733: whether the threads that post are all in a wait (helper_rest::Still). Not while one has started or ended since the pass
// began: ThreadEnds waits for the next pass, and rings behind its count, so either the word has moved on or this sees the count.
uint64_t StillOf(const Helper& h) {
  if (g_changes.load(std::memory_order_acquire) != h.changes) return 0;
  if (h.spare) return 1;  // (port 1846: whoever runs)
  helper_rest::Still still;
  for (uint32_t i = 0; i < h.followed; ++i)
    if (const uint32_t k = h.slot[i]; h.listens[k]) still.Add(h.poster[k]);
  return still.Sum();
}
void Listens(Helper& h, uint32_t k, bool listens) {
  h.listens[k] = listens;
  helper_rest::Wants(h.poster[k], helper_rest::kRunahead, listens && h.most_rest && !h.spare);
}
// Port 1846: the game has time to spare from now on (nobody wakes the helper then), or no longer.
[[gnu::noinline, gnu::cold]] void Spares(Helper& h, bool spare) {
  h.spare = spare, h.stale = !spare;
  for (uint32_t i = 0; i < h.followed; ++i) Listens(h, h.slot[i], h.listens[h.slot[i]]);
}
// A tenth of a second is over.
void HeardEnds(Helper& h) {
  if (h.spare) return;  // (nothing is read, so nothing is heard)
  for (uint32_t i = 0; i < h.followed; ++i) {
    const uint32_t k = h.slot[i];
    h.silent[k] = h.heard[k] >= Helper::kHeard ? 0 : std::min(h.silent[k] + 1u, 10u);
    h.heard[k] = 0;
    if (const bool listens = h.silent[k] < 10; listens != h.listens[k]) Listens(h, k, listens);
  }
}

// Threads have started or ended: the followed rings anew. A thread that stays keeps its place.
[[gnu::noinline, gnu::cold]] void Changed(Helper& h, uint32_t changes) {
  uint64_t* at[kMostThreads]{};  // by the slot
  Last last[kMostThreads]{};
  for (uint32_t i = 0; i < h.followed; ++i) at[h.slot[i]] = h.at[i], last[h.slot[i]] = h.last[i];
  h.changes = changes, h.followed = 0;
  for (uint32_t k = 0; k < kMostThreads; ++k) {
    Slot& s = g_slots[k];
    if (!s.ctx.load(std::memory_order_acquire)) continue;
    const bool stays = at[k] && h.starts[k] == s.starts;
    h.starts[k] = s.starts;
    if (!stays) h.asked[k] = Asked{}, h.heard[k] = h.silent[k] = 0, h.poster[k] = s.poster, Listens(h, k, true);
    h.at[h.followed] = stays ? at[k] : s.ring;
    h.last[h.followed] = stays ? last[k] : Last{};
    h.slot[h.followed++] = uint8_t(k);
  }
}

// The rule's entries have been read enough times to tell whether they are pointers: if not, it is left alone from now on.
[[gnu::noinline, gnu::cold]] void JudgedOut(Helper& h, uint32_t rule) {
  RuleWork& w = h.work[rule];
  w.judge_at = ~uint64_t(0);
  if (w.found * 100 >= uint64_t(h.auto_pct) * w.peeks) return;
  w.ready.dropped = true;
  REXLOG_INFO("[runahead] rule {} left alone: {:.1f} % of its {} peeks found an object (memory_runahead_auto_drop {})", rule,
              100.0 * double(w.found) / double(w.peeks), w.peeks, h.auto_pct);
}

[[gnu::noinline, gnu::cold]] void Report(Helper& h, u64 now, uint64_t passes, uint64_t sleeps) {
  if (now >= h.share_at) {
    h.share_at = now + h.second / Share::kParts;
    HeardEnds(h);
    h.stopped = h.share.Over(now, OwnTime(h), h.max_pct);
    h.stops += h.stopped;
    if (h.share.took_all >= h.second * 9 / 10 && h.share.used_all * h.most_took > h.most_used * h.share.took_all)
      h.most_used = h.share.used_all, h.most_took = h.share.took_all;
  }
  if (now - h.said >= 30 * h.second) {
    RuleWork all;
    for (const RuleWork& w : h.work) all.posts += w.posts, all.asks += w.asks, all.peeks += w.peeks, all.cut += w.cut;
    REXLOG_INFO("[runahead] {} posts, {} lines asked for, {} peeks, {} entries skipped as asked already; {} passes, {} sleeps, {} of them until a "
                "thread was back (port 1733)", all.posts, all.asks, all.peeks, all.cut, passes, sleeps, h.rests);
    std::string tops;
    for (int i = 0; i < 17; ++i)
      if (h.by_top[i]) tops += fmt::format(" {}:{}", i == 16 ? std::string("zero") : fmt::format("{:X}", i), h.by_top[i]);
    REXLOG_INFO("[runahead] peeks by the top hex digit of what they read (one look in sixteen):{}", tops);
    REXLOG_INFO("[runahead] the helper's busiest second: {:.1f} % of its core; above its limit ({} %) for {:.1f} s of {:.0f}",
                100.0 * double(h.most_used) / double(h.most_took), h.max_pct, double(h.stops) / Share::kParts,
                double(now - h.said) / double(h.second));
    h.most_used = 0, h.most_took = 1, h.stops = 0;
    h.said = now;
  }
  if (now >= h.detail_at) {
    // per rule, at two minutes and every five after: which rules' entries are pointers, and what each asks for
    h.detail_at = now + 300 * h.second;
    for (uint32_t i = 1; i <= h.rules; ++i) {
      const RuleWork& q = h.work[i];
      if (!q.posts) continue;
      REXLOG_INFO("[runahead] rule {} (step {}, count {}, skip {}, mode {}{}): {} posts, {} peeks, {:.1f} % found an object, {} lines asked for",
                  i, g_rules[i - 1].step, g_rules[i - 1].count, g_rules[i - 1].skip, g_rules[i - 1].mode,
                  ((h.plain >> (i - 1)) & 1) ? ", plain" : "", q.posts, q.peeks, q.peeks ? 100.0 * double(q.found) / double(q.peeks) : 0.0,
                  q.asks);
    }
  }
  h.due = std::min({h.said + 30 * h.second, h.detail_at, h.share_at});
}

// The new words of a followed ring (`ring`: its place in h.at), from `word`, the first. Whether one was a post of a rule that is followed.
[[gnu::noinline]] bool Posts(Helper& h, uint64_t** ring, uint64_t word, const uint8_t* base) {
  // the A/B's off half: the rings are read (so the posts of that half are not asked for later) but nothing is asked
  // (port 1510: 1, every rule, target 660; 2, the rules that step over objects, target 614; 3, port 1512, nothing here)
  const int ab_off = &rex_runahead_ab_off_ != nullptr ? rex_runahead_ab_off_ : 0;
  const uint32_t place = uint32_t(ring - h.at), slot = h.slot[place];
  Asked& asked = h.asked[slot];
  // 2026-12-18: the ring is read by its words, not by the thread's run_box: a post is never 0 (its rule's number + 1 is in the high
  // half) and the helper clears each word it reads, so the next unread word is the first non-zero one from where it stopped. The
  // thread's run_box may then live in a register for a whole loop (RENUT_RUNAHEAD_REG_POSTS: no load and store of it a post).
  uint64_t* at = *ring;
  // Port 1848: what no post changes, out of the loop; and what the peeks gave is counted in one look of sixteen (the log's line says so).
  const uint32_t rules = h.rules, looks = h.looks, fresh = h.fresh;
  const bool incremental = h.incremental, asking = !h.stopped && !h.stale;
  // Port 1902: nearly always all of them ask, and each rule knows its own last post: one test for that. The thread's last post is kept only where it is asked for.
  const bool usual = asking && incremental && fresh && (ab_off == 0 || ab_off > 2);
  const Follow follow = h.follow;
  uint64_t* const by_top = looks & 15 ? nullptr : h.by_top;
  uint32_t heard = 0;  // port 1733
  for (uint32_t seen = 0; seen < kRing; ++seen) {
    if (seen) word = std::atomic_ref<uint64_t>(*at).load(std::memory_order_relaxed);
    if (!word) break;
    std::atomic_ref<uint64_t>(*at).store(0, std::memory_order_relaxed);
    at = reinterpret_cast<uint64_t*>(reinterpret_cast<uintptr_t>(at + 1) & ~uintptr_t(kRingBytes));  // (the ring lies on twice its size: the post's own wrap)
    const uint32_t rule = uint32_t(word >> 32), ea = uint32_t(word);
    if (rule - 1 >= rules) [[unlikely]] continue;
    RuleWork& w = h.work[rule];
    if (w.ready.dropped) continue;
    ++heard;
    bool asks = true;
    uint32_t before;
    if (usual) [[likely]] {
      before = asked.Take(w.ready, rule, ea, looks, fresh);
    } else {
      asks = asking && AsksInHalf(ab_off, w.ready.strides);
      Last& last = h.last[place];
      before = !incremental ? 0 : fresh ? asked.Take(w.ready, rule, ea, looks, fresh, asks) : rule == last.rule ? AskedBefore(w.ready, ea, last.ea) : 0;
      last = {rule, ea};
    }
    Tally t;
    if (asks) [[likely]]
      t = ExpandReady(
          w.ready, ea, before, follow,
          [by_top, base](uint32_t a) __attribute__((always_inline)) {
            const uint32_t v = Peek(base, a);
            if (by_top) [[unlikely]] ++by_top[v ? v >> 28 : 16];
            return v;
          },
          [base](uint32_t a) __attribute__((always_inline)) { __asm__ __volatile__("prfm pldl2keep, [%0, %w1, uxtw]" : : "r"(base), "r"(a)); });
    ++w.posts, w.cut += before;
    w.peeks += t.peeks, w.found += t.found, w.asks += t.asks;
    if (w.peeks >= w.judge_at) [[unlikely]] JudgedOut(h, rule);  // (port 1902: behind the post that brought the last peek, not in front of the rule's next)
  }
  *ring = at;
  h.heard[slot] += heard;
  return heard != 0;
}

void Main(void*) {
  Helper& h = g_h;
  Begins(h);
  const uint8_t* const base = RexGmBase();
  uint64_t passes = 0, sleeps = 0;
  g_running.store(true, std::memory_order_release);
  for (;;) {
    const u64 began = armGetSystemTick();
    bool took = false;
    h.looks += h.looks == ~0u ? 2 : 1;  // (never 0)
    // (behind the pass's count below, in the order both have for ThreadEnds: it changes this one, then reads that one)
    if (const uint32_t changes = g_changes.load(std::memory_order_seq_cst); changes != h.changes) [[unlikely]] Changed(h, changes);
    // Port 1846 (the in-run A/B's off half, target 677: never)
    const bool spare = helper_rest::g_spare.load(std::memory_order_relaxed) && !(&rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ == 5);
    if (spare != h.spare) [[unlikely]] Spares(h, spare);
    // Port 1733: asked before the look: a thread that waits then has posted all it will. (0 in the in-run A/B's off half, target 676.)
    const uint64_t still = h.most_rest && !(&rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ == 4) ? StillOf(h) : 0;
    for (uint64_t **ring = h.at, **const end = ring + (spare ? 0 : h.followed); ring != end; ++ring) {
      const uint64_t word = std::atomic_ref<uint64_t>(**ring).load(std::memory_order_relaxed);
      if (!word) [[likely]] continue;
      took |= Posts(h, ring, word, base);
    }
    h.stale = false;
    g_pass.store(uint32_t(++passes), std::memory_order_seq_cst);  // (only this thread writes it)
    const u64 now = armGetSystemTick();
    h.busy += now - began;
    if (now >= h.due) [[unlikely]] Report(h, now, passes, sleeps);
    // (waiting since the look before too: a wait shorter than a period makes no thread wake the helper)
    const bool stood = still != 0 && still == h.still && !took;
    h.still = still;
    if (stood && helper_rest::Rest(helper_rest::g_bells[helper_rest::kRunahead], still, [&h] { return StillOf(h); },
                                   [&h](std::atomic<uint32_t>& word, uint32_t seen) {
                                     RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t*>(&word), seen, h.spare ? std::max(h.most_rest, helper_rest::kSpareRest) : h.most_rest);
                                   })) {
      ++sleeps, ++h.rests;
      h.rest.worked = armGetSystemTick();  // (a thread is back: it looks as often as while posts come)
      continue;
    }
    if (h.rest.period) {
      // the rest of the period, busy or not (port 1512: a longer one while no posts come; the in-run A/B's target 615 has the one length in its off half)
      const u64 longer = h.rest.After(now, took);
      const u64 used = now - began, period = &rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ == 3 ? h.rest.period : longer;
      if (used < period) svcSleepThread(s64(armTicksToNs(period - used))), ++sleeps;
    } else if (!took) {
      svcSleepThread(h.look), ++sleeps;  // (0: a yield to the threads of its priority)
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
    ++s.starts;
    s.poster = helper_rest::t_poster;  // (this thread's: xthread.cpp)
    std::atomic_ref<uint64_t*>(ctx->run_box).store(s.ring, std::memory_order_release);
    s.ctx.store(ctx, std::memory_order_seq_cst);
    g_changes.fetch_add(1, std::memory_order_seq_cst);
    helper_rest::Ring(helper_rest::g_bells[helper_rest::kRunahead]);  // port 1733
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
    g_changes.fetch_add(1, std::memory_order_seq_cst);
    helper_rest::Ring(helper_rest::g_bells[helper_rest::kRunahead]);  // port 1733: the pass waited for below is not a rest away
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

// Port 1733 (rex/helper_rest.h).
void rex::helper_rest::Ring(Bell& bell) noexcept {
#if defined(__SWITCH__)
  bell.rung.store(armGetSystemTick(), std::memory_order_relaxed);  // port 1853
#endif
  bell.rings.fetch_add(1, std::memory_order_release);
#if defined(__SWITCH__)
  RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t*>(&bell.rings), -1);
#endif
}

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

// renut-ultimate (2026-12-14, port 779): the trail's helper thread. rex/trail.h says what it is for; here is who gets a trail and how the
// helper spends its time.
//
// Who: every game thread is known from its start to its end, and the helper follows the ones that use the most time
// (memory_trail_threads of them, looked at again every second). No game has to name its threads. A thread without a trail tests a
// null pointer at each visit and goes on.
//
// The helper's time: it sleeps memory_trail_look_us between two looks, and longer while nothing is written; it never spins. It has the lowest
// priority an application may give, on the cores the game's threads run on: but those have the same one as a rule, so it takes turns with
// them and its time is not for nothing. What the console said (2026-12-15, Beautiful Katamari at normal clocks, port 790): three threads and a
// look every 50 microseconds 18.2 % of a core, two and 100 us 16.1 %, the main thread -9.3 % both times. 40 % of that was one load that
// missed the L1 (rex/trail.h, kEarly and recent_): 13.2 % since port 791. So: the two busiest threads, every 100 us, and 1,500 visits ahead, as a later look wants more of them.
//
// Port 792, the judge (rex/trail.h, Judge): PGR3's main thread took 2.4 % more CPU a frame with the asks (pgr3-nx, 2026-12-15). Half a minute
// after the start and then every memory_trail_judge_every_s, the helper asks in every other memory_trail_judge_ms and not in the others, for
// memory_trail_judge_pairs pairs; a thread whose CPU a visit was not lower with the asks by memory_trail_judge_gain writes no trail until the
// next look ("[trail] judged" in the log). Only the helper writes a thread's trail pointer besides the thread itself: to null, again each second
// while the thread is quiet (a visit under way may put it back), and the ring is never freed, so a late write lands in it.
#include <rex/trail.h>

#include <rex/core_clock.h>  // port 1851
#include <rex/cvar.h>
#include <rex/helper_rest.h>  // port 1733
#include <rex/logging.h>
#include <rex/ppc/context.h>

#if defined(__SWITCH__)
#include <switch.h>

#include <fmt/format.h>
#include <malloc.h>

#include <cstdlib>

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>

#include "threading_switch.h"

extern "C" void RexSwitchPerfSetThreadName(uint32_t handle, const char* name) __attribute__((weak));  // sdk/src/ui/switch_perf.cpp
extern "C" int rex_runahead_ab_off_ __attribute__((weak));  // the in-run A/B (runahead.cpp); 4: port 1733's off half
#endif

REXCVAR_DEFINE_BOOL(memory_trail, true, "Memory",
                    "Switch: a helper thread on a free core fetches the busiest game threads' memory ahead of them, by the order "
                    "their objects had a frame ago (rex/trail.h; only where the game's rules have `trail` loads). false: none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_threads, 2, "Memory",
                     "Switch: how many game threads memory_trail follows at a time, the busiest ones (1-6; 512 KB each)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_ahead, 1500, "Memory",
                     "Switch: how many visits ahead memory_trail asks (16-4096), on a core at 1020 MHz (memory_trail_ahead_by_clock)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(memory_trail_ahead_by_clock, false, "Memory",
                    "Switch (port 1851): on a core faster than 1020 MHz memory_trail asks as many more visits ahead, twice at the most: the helper's sleep and "
                    "the memory take as long, and the game's thread makes more visits meanwhile. Off: dearer on the console. In-run A/B 689")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_lines, 2000, "Memory",
                     "Switch: how many lines memory_trail may have asked for that the game has not come to yet (64-8192): an object brings "
                     "up to fifteen, and the L2 the game has is some 12,000")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_look_us, 100, "Memory",
                     "Switch: memory_trail's sleep between two looks, in microseconds (2-1000; four times as long while its threads "
                     "write nothing)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_quick_us, 0, "Memory",
                     "Switch (port 1849): memory_trail's sleep after a look that found visits, in microseconds (20-1000; try 50): it then learns sooner where its "
                     "threads are, for more wake-ups. 0: memory_trail_look_us, as before. In-run A/B 679")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_ring_ahead, 256, "Memory",
                     "Switch (port 1513): the helper fetches the trail's own words this many entries before it reads them (0-1024; 0: not at all, "
                     "as before: a sixth of its time was waiting for them)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_step, 0, "Memory",
                     "Switch (port 1847): the helper follows this many entries, asks for their lines and goes on (1-256), so that the lines come while it "
                     "follows, and it finds out which entries ask without a branch. 0: it follows all of them first. Off: with 16 all threads took 0.23 ms a frame more in "
                     "Beautiful Katamari's hub, the main thread none less. In-run A/B 678 (with the key at 16)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_max_pct, 9, "Memory",
                     "Switch (port 1514): the most memory_trail's helper may use of a core, in per cent of the last second (the user's limit is 10): "
                     "above it it asks only for the thread its asks are worth most to, then for none, until the share is down again. 0: no limit")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(memory_trail_once, true, "Memory",
                    "Switch (port 1901): memory_trail asks at another place of a thread's last round only once the thread has been there for thirty-two visits, and does "
                    "not go over a piece again it asked for a moment ago. false: it asks at every place its thread seems to be at, at once (as before). In-run A/B 1301")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(memory_trail_held_rest, true, "Memory",
                    "Switch (port 1900): above its limit (memory_trail_max_pct) memory_trail's helper does not follow the threads it asks nothing for either, and "
                    "learns their last round from their trails when it asks again; the time goes to the thread its asks are worth most to. false: it follows them "
                    "all the same, which alone can take the whole limit (as before). In-run A/B 1300")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_cores, 0, "Memory",
                     "Switch: the cores memory_trail's helper may run on, a mask (0: all the game's)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(memory_trail_judge, true, "Memory",
                    "Switch (port 792): memory_trail times its own asks every few minutes, and a thread they do not make faster writes no trail "
                    "until the next look (\"[trail] judged\" in the log). false: it always asks")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_judge_ms, 500, "Memory",
                     "Switch: memory_trail_judge's phases, with the asks and without, in milliseconds (100-10000)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_judge_pairs, 12, "Memory",
                     "Switch: how many pairs of phases memory_trail_judge times in a look (4-64)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_judge_every_s, 300, "Memory",
                     "Switch: seconds between two of memory_trail_judge's looks (10-3600; the first is half a minute after the start)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(memory_trail_choose_by_gain, true, "Memory",
                    "Switch: memory_trail follows the threads its asks are worth most to, their CPU share times the judge's last measured "
                    "saving (rex/trail.h, Judge::Worth; unjudged threads as 3 %). false: by CPU share alone (as before)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 838 (2026-12-17): 15, was 5. At 0.5 %
// the judge kept trails on noise: Beautiful Katamari's job thread F8000078 measured -1.1, -0.5, -0.0, -0.1, -0.3 % in five runs
// of the same demos, kept in two, and a kept one asked up to 396 K lines a second (the main thread's trail 125 K): the job pool
// 2.5 % slower in those runs (8.10 against 7.90 ms a frame) and the helper 7 s more CPU a run. The judge times only the thread it
// judges, not what its asks cost the others in the shared L2. The main thread's trail measures -5.7 to -7.4 %: kept either way.
REXCVAR_DEFINE_INT32(memory_trail_judge_gain, 15, "Memory",
                     "Switch: how much less CPU a visit memory_trail_judge wants with the asks, in tenths of a percent (0-200; 15: "
                     "1.5 %, port 838; 5 was the old bar, which kept trails worth no more than the noise)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DECLARE(int32_t, memory_helpers_rest_us);  // port 1733: runahead.cpp
REXCVAR_DEFINE_INT32(memory_helpers_busy_pct, 0, "Memory",
                     "Switch (port 1846): while all the game's threads together use less than this many per cent of one core, both memory "
                     "helpers (the trail's and the run-ahead's) stand still: such a game waits for the next frame anyway, and they use more "
                     "than they save it. The game's own threads then take some per cent more of a time they have to spare. 0: they always "
                     "work (as before). It needs memory_trail, whose helper measures it. In-run A/B 677")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::trail {

#if defined(__SWITCH__)
namespace {

constexpr int kMostThreads = 64, kMostTrails = 6;

struct GameThread {
  PPCContext* ctx = nullptr;
  Handle handle = 0;
  u64 ticks = 0;     // its CPU time at the last look
  double share = 0;  // of a core, over some seconds
  int trail = -1;
  helper_rest::Poster* poster = nullptr;  // port 1733: when it waits and runs (null: not known)
  float paid = -1;  // what the asks saved it a visit at its last verdict (1 - the median ratio); below 0: never judged
  char name[32]{};
};
struct One {  // (port 1481: what each look reads comes first, the follower with its 80 KB of tables last)
  uint32_t* ring = nullptr;
  std::atomic<PPCContext*> ctx{nullptr};  // whose trail it is
  std::atomic<bool> looked{false};        // the helper is at it: the context must not go
  std::atomic<bool> follow{false};
  helper_rest::Poster* poster = nullptr;  // port 1733: its thread's (the helper's thread only)
  bool first = false;         // the thread the asks are worth most to (port 1514; the helper's thread only)
  bool quiet = false;         // judged: the asks did not pay, and the thread writes no trail until the next look (the judge's, under g_mutex)
  uint32_t last_end = 0;      // port 801: where the helper last saw the writer (the helper's thread only)
  uint32_t handed_again = 0;  // port 801: hand-overs a write under way undid, made again
  bool held = false;          // port 1900: it was not followed at the look before, as the helper is above its limit (the helper's thread only)
  u64 unseen = 0, unseen_said = 0;  // port 1900: the visits it made meanwhile, and those the log has named
  u64 visits_at = 0;          // port 1900: its visits, followed or not, at the last choice
  double visits = 0;          // port 1900: a tick, over some seconds (Judge::First)
  // Port 792, the judge's (the helper's thread only, under g_mutex)
  Handle handle = 0;
  PPCContext* judged = nullptr;  // whose figures these are
  u64 ticks0 = 0, visits0 = 0;   // at the start of the phase
  double cost[2]{-1, -1};        // CPU ticks a visit, without the asks [0] and with them [1], in this pair
  uint32_t pairs = 0;
  float ratios[Judge::kMostPairs]{};
  Follower::Counts said;
  Follower follower;
};

std::mutex g_mutex;  // g_threads, and which trail is whose
GameThread g_threads[kMostThreads];
One* g_trails[kMostTrails]{};  // (made in this order and kept: behind a null there is none)
const uint8_t* g_base = nullptr;
Thread g_helper;
bool g_started = false;
constinit std::atomic<bool> g_game_writes{false};
constinit const Fan* g_fans = nullptr;  // set before any game thread starts
constinit uint32_t g_fan_rows = 0;
constinit bool g_addresses = false;  // batch 10, 5452: the game writes addresses

constexpr double kPrior = 0.03;  // an unjudged thread's saving, for Judge::Worth
bool g_by_gain = false;           // memory_trail_choose_by_gain, read once by the helper before its first choice

double Weight(const GameThread& t) {
  const bool followed = t.trail >= 0 && g_trails[t.trail]->follow.load(std::memory_order_relaxed);
  return g_by_gain ? Judge::Worth(t.share, t.paid, followed, kPrior) : t.share * (followed ? 1.33 : 1.0);
}

// A trail anew: the ring emptied, the follower made again where it lies (it has 96 KB, and assigned from a new one it was first built on this
// thread's stack: port 787's first build ended there), and the judge's figures gone.
void Begin(One& one) {
  std::memset(one.ring, 0, kSize * 4);
  std::destroy_at(&one.follower);
  ::new (static_cast<void*>(&one.follower)) Follower();
  one.follower.ahead = uint32_t(std::clamp(int(REXCVAR_GET(memory_trail_ahead)), 16, 4096));
  one.follower.lines = uint32_t(std::clamp(int(REXCVAR_GET(memory_trail_lines)), 64, 8192));
  one.follower.fans = g_fans;
  one.follower.rows = g_fan_rows;
  one.follower.addresses = g_addresses;
  one.follower.Start(one.ring);
  one.last_end = 0;
  one.held = false;
  one.unseen = one.unseen_said = one.visits_at = 0, one.visits = 0;
  one.said = {};
  one.quiet = false;
  one.judged = nullptr;
  one.pairs = 0;
}

struct Ask {
  const uint8_t* base;
  [[gnu::always_inline]] void operator()(uint32_t line) const {
    const uint8_t* from = base;
    if (line >= 0xE0000000u >> 6) from += 0x1000;  // the view at 0xE0000000 lies 4 KB further on
    __asm__ __volatile__("prfm pldl2keep, [%0]" : : "r"(from + (uint64_t(line) << 6)));
  }
};

// Ports 1733 and 1846: only the threads that are followed wake the helper, and nobody while the game has time to spare. (A quiet one too: the
// judge's next look has it write again, and nobody comes by here before that look is over.) Under g_mutex.
void WhoWakes(bool spare) {
  for (GameThread& t : g_threads)
    if (t.ctx) helper_rest::Wants(t.poster, helper_rest::kTrail, !spare && t.trail >= 0 && g_trails[t.trail]->follow.load(std::memory_order_relaxed));
}

// Port 1846: whether the helpers stand still now (never in the in-run A/B's off half, target 677).
bool Spares() { return helper_rest::g_spare.load(std::memory_order_relaxed) && !(&rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ == 5); }

// Once a second: the helper follows the busiest threads (over some seconds: a game's start is not its play), and one that is
// followed for the first time gets its ring. A thread that is not followed any more keeps it, and goes on writing: nobody but the thread
// itself can stop that safely, and it may be among the busiest again.
// What the game's threads used together since the last time, in ticks.
// steady: the thread that is asked for above the limit is chosen by Judge::First (port 1900), else it is the busiest of the moment.
u64 Choose(u64 passed, bool steady) {
  std::lock_guard lock(g_mutex);
  const int most = std::clamp(int(REXCVAR_GET(memory_trail_threads)), 1, kMostTrails);
  GameThread* best[kMostTrails]{};  // the busiest, the first the most
  u64 used = 0;
  for (GameThread& t : g_threads) {
    if (!t.ctx) continue;
    u64 ticks = 0;
    if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, t.handle, u64(-1)))) ticks = t.ticks;
    const double now = t.ticks && passed ? double(ticks - t.ticks) / double(passed) : 0;
    if (t.ticks) used += ticks - t.ticks;
    t.share = 0.75 * t.share + 0.25 * now;
    t.ticks = ticks;
    if (t.share < 0.03) continue;
    GameThread* in = &t;
    for (int k = 0; k < most && in; ++k)  // (a thread that is followed has to be beaten by a third)
      if (!best[k] || Weight(*in) > Weight(*best[k])) std::swap(in, best[k]);
  }
  for (GameThread& t : g_threads)
    if (t.ctx && t.trail >= 0) g_trails[t.trail]->follow.store(false, std::memory_order_relaxed);
  Judge::Asker askers[kMostTrails];
  One* whose[kMostTrails];
  int count = 0;
  for (GameThread* t : best) {
    if (!t) continue;
    if (t->trail < 0) {
      int k = 0;
      while (k < kMostTrails && g_trails[k] && g_trails[k]->ctx.load(std::memory_order_relaxed)) ++k;
      if (k == kMostTrails) continue;
      if (!g_trails[k]) {
        One* one = new (std::nothrow) One;
        uint32_t* ring = one ? static_cast<uint32_t*>(memalign(kSize * 8, kSize * 4)) : nullptr;  // (port 801: on a megabyte: the writer clears bit 19 to wrap)
        if (!ring) {
          delete one;
          continue;
        }
        one->ring = ring;
        g_trails[k] = one;
      }
      One& one = *g_trails[k];
      Begin(one);
      one.handle = t->handle;
      one.poster = t->poster;
      t->trail = k;
      std::atomic_ref<uint32_t*>(t->ctx->trail).store(one.ring, std::memory_order_release);
      one.ctx.store(t->ctx, std::memory_order_release);
      REXLOG_INFO("[trail] {} ({:.0f} % of a core) gets a trail: its memory is fetched ahead of it by the order of its last round", t->name,
                  100.0 * t->share);
    }
    One& one = *g_trails[t->trail];
    one.follow.store(true, std::memory_order_relaxed);
    const u64 visits = one.follower.counts.entries + one.unseen, more = visits - std::exchange(one.visits_at, visits);
    if (passed) one.visits = 0.75 * one.visits + 0.25 * double(more) / double(passed);
    askers[count] = {Weight(*t), one.visits, t->paid >= 0.0f, one.first};
    if (!steady) one.first = t == best[0];
    whose[count++] = &one;
  }
  if (steady) {
    One* const first = count ? whose[Judge::First(askers, count)] : nullptr;
    for (One* one : g_trails)
      if (one) one->first = one == first;
  }
  WhoWakes(Spares());
  // Port 792: a quiet thread's trail stays off (a visit under way when it was turned off writes the pointer back)
  for (One* one : g_trails)
    if (PPCContext* ctx = one && one->quiet ? one->ctx.load(std::memory_order_relaxed) : nullptr)
      if (std::atomic_ref<uint32_t*>(ctx->trail).load(std::memory_order_relaxed) != rex_trail_idle_ring())
        std::atomic_ref<uint32_t*>(ctx->trail).store(rex_trail_idle_ring(), std::memory_order_relaxed);
  return used;
}

// Port 792, the judge. A look starts: the quiet threads write their trails again (anew: the look's first phase is not timed, a round to learn).
void LookStarts() {
  std::lock_guard lock(g_mutex);
  for (One* one : g_trails) {
    if (!one) continue;
    PPCContext* ctx = one->ctx.load(std::memory_order_relaxed);  // (under the lock: a thread that ends waits for it)
    if (one->quiet && ctx) {
      Begin(*one);
      std::atomic_ref<uint32_t*>(ctx->trail).store(one->ring, std::memory_order_release);
    }
    one->judged = nullptr;
    one->pairs = 0;
  }
}

// A phase has ended (-1: the warm-up): each followed thread's CPU a visit in it, and a pair's ratio after its second half.
// limited: the helper was above its limit in it and asked for less than it would (port 1514): the pair does not count.
void PhaseEnds(int32_t phase, bool limited) {
  std::lock_guard lock(g_mutex);
  for (One* one : g_trails) {
    if (!one) continue;
    if (phase >= 0 && !(phase & 1)) one->cost[0] = one->cost[1] = -1;  // a pair starts
    PPCContext* ctx = one->ctx.load(std::memory_order_relaxed);
    u64 ticks = 0;
    if (!ctx || one->quiet || !one->follow.load(std::memory_order_relaxed) ||
        R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, one->handle, u64(-1)))) {
      one->judged = nullptr;
      continue;
    }
    const u64 visits = one->follower.counts.entries;
    if (phase >= 0 && one->judged == ctx) {
      const u64 dv = visits - one->visits0;
      one->cost[Judge::Asking(uint32_t(phase)) ? 1 : 0] = dv >= 1000 && !limited ? double(ticks - one->ticks0) / double(dv) : -1;
      if ((phase & 1) && one->cost[0] > 0 && one->cost[1] > 0 && one->pairs < Judge::kMostPairs)
        one->ratios[one->pairs++] = float(one->cost[1] / one->cost[0]);
    }
    one->ticks0 = ticks, one->visits0 = visits, one->judged = ctx;
  }
}

// The look's end: each followed thread's verdict.
void LookEnds(uint32_t pairs, double gain) {
  std::lock_guard lock(g_mutex);
  for (GameThread& t : g_threads) {
    if (!t.ctx) continue;
    // (choose_by_gain: a verdict older than this look counts half as much again, so a thread left out comes back in time to be judged anew)
    if (t.paid >= 0.0f) t.paid = float(0.5 * (double(t.paid) + kPrior));
    if (t.trail < 0) continue;
    One& one = *g_trails[t.trail];
    if (one.ctx.load(std::memory_order_relaxed) != t.ctx || one.quiet) continue;
    const int keep = Judge::Keep(one.ratios, one.pairs, pairs / 2, gain);
    if (keep >= 0) t.paid = std::max(0.0f, 1.0f - Judge::Median(one.ratios, one.pairs));
    if (keep < 0) {
      if (one.pairs || one.follow.load(std::memory_order_relaxed))
        REXLOG_INFO("[trail] judged {}: {} pairs of {} timed, too few to say; it goes on asking", t.name, one.pairs, pairs);
      continue;
    }
    REXLOG_INFO("[trail] judged {}: its CPU a visit {:+.1f} % with the asks (the median of {} pairs; wanted: {:.1f} % or less): {}", t.name,
                100.0 * (Judge::Median(one.ratios, one.pairs) - 1.0), one.pairs, -100.0 * gain,
                keep ? "they go on" : "no trail until the next look");
    if (!keep) {
      one.quiet = true;
      std::atomic_ref<uint32_t*>(t.ctx->trail).store(rex_trail_idle_ring(), std::memory_order_relaxed);
    }
  }
}

// Port 1853 (2026-12-28): whether the helper is there in time, for its report. It runs on the game's cores with the game's priority, so while all of
// them are busy it is ready and stands behind; a line it asks for after the game has read it is worth nothing. Only the helper's thread uses these.
struct Over {
  u64 sum = 0, most = 0;
  uint32_t n = 0, long_ones = 0;
  void Add(u64 ticks, u64 second) {
    sum += ticks, ++n, long_ones += ticks * 10000 > second;  // (over 100 us)
    if (ticks > most) most = ticks;
  }
  std::string Text(u64 second) const {
    const double us = 1e6 / double(second);
    return fmt::format("{:.0f} us (the longest {:.0f}, over 100 us {} of {})", n ? us * double(sum) / n : 0.0, us * double(most), long_ones, n);
  }
};
Over g_overslept, g_rung;  // its sleeps beyond what it asked for; from a thread's bell until it runs

void Say() {
  std::lock_guard lock(g_mutex);
  for (const GameThread& t : g_threads) {
    if (!t.ctx || t.trail < 0) continue;
    One& one = *g_trails[t.trail];
    const Follower::Counts c = one.follower.counts, o = one.said;
    one.said = c;
    const double n = double(c.entries - o.entries);
    if (const u64 unseen = one.unseen - std::exchange(one.unseen_said, one.unseen))
      REXLOG_INFO("[trail] {}: {:.0f} K visits a second more while the helper was above its limit and did not follow it", t.name, double(unseen) / 30e3);
    if (n <= 0) continue;
    REXLOG_INFO("[trail] {}: {:.0f} K visits a second, {:.1f} % as the last time, {:.1f} % found again, {:.1f} % new; {:.0f} K lines asked for a second; {:.2f} % passed before they were asked for",
                t.name, n / 30e3, 100.0 * double(c.same - o.same) / n, 100.0 * double(c.found - o.found) / n,
                100.0 * double(c.lost - o.lost) / n, double(c.asked - o.asked) / 30e3, 100.0 * double(c.late - o.late) / n);
  }
}

// Port 1481 (host code round, 2026-12-27): what the helper does once a second and at the judge's times, out of its loop: the loop asks the clock
// one question a look (is anything due?), and the choosing, the judging and their lines in the log lie by themselves.
struct Pace {
  u64 second = 0, phase_len = 0, every = 0;
  double gain = 0;
  uint32_t pairs = 0;
  s64 sleep = 0;
  // Port 792, the judge: phase -1 is a warm-up (the trails woken again learn a round), 0 to 2 * pairs - 1 are timed; kIdle between looks.
  static constexpr int32_t kIdle = -2;
  int32_t phase = kIdle;
  bool judge = false, asking = true;
  u64 due = 0, chosen = 0, said = 0, phase_at = 0, next_look = 0;
  // Port 1514
  Limit limit;
  uint32_t max_pct = 0, held = 0;  // held: parts of a second it was above its limit, since the last report
  bool limited = false;            // in this phase of the judge's
  bool once = false;               // port 1901: memory_trail_once
  bool held_rest = false;          // port 1900: a thread that is not asked for is not followed (memory_trail_held_rest)
  u64 part_at = 0;                 // when the next part of a second ends
  u64 most_used = 0, most_took = 1;  // the busiest second since the last report
  uint32_t rests = 0;                // port 1733: sleeps until a thread was back, since the last report
  // Port 1846
  helper_rest::Slack slack;
  uint32_t busy_pct = 0;
  u64 counted = 0;                   // when Choose last read the threads' times
  u64 used = 0, used_in = 0;         // what they used, and in what time, since the last report
  uint32_t ahead = 0, plain = 0;     // port 1851: the visits ahead the helper asks at this clock, and memory_trail_ahead itself
  bool by_clock = false;
  uint32_t mhz = 0;
  uint32_t spared = 0;               // the seconds of it in which the helpers stood still
  bool judged = false;               // the judge's first look is over

  u64 JudgeDue() const { return phase == kIdle ? next_look : phase_at + phase_len; }
  void SetDue() {
    due = chosen + second;
    if (judge && int64_t(JudgeDue() - due) < 0) due = JudgeDue();
    if (int64_t(part_at - due) < 0) due = part_at;
  }
};

// The helper's own CPU time so far in ticks, the kernel's part of its sleeps with it (0 where the kernel does not say: then there is no limit).
u64 OwnTime() {
  u64 ticks = 0;
  return R_SUCCEEDED(svcGetInfo(&ticks, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX)) ? ticks : 0;
}

// Port 1851: the clock may change while the game runs (docked, handheld, a tool of the user's), so it is looked at once a second, first before any
// thread is followed (Due).
[[gnu::noinline]] void Clock(Pace& p) {
  if (!p.by_clock) return;
  const uint32_t mhz = CoreMhz();
  p.ahead = AheadAt(p.plain, mhz);
  if (mhz * 20 >= p.mhz * 19 && mhz * 20 <= p.mhz * 21) return;  // (as it was, by 5 %)
  p.mhz = mhz;
  REXLOG_INFO("[trail] the core runs at {} MHz: {} visits ahead", mhz, p.ahead);
}

// Port 1566 (memory round 3, 2026-12-27): not gnu::cold: Main always calls it, and GCC then takes that loop for cold as well
// (compiled for size, in .text.unlikely; tools/cold_callers.py).
[[gnu::noinline]] void Begins(Pace& p) {
  if (RexSwitchPerfSetThreadName) RexSwitchPerfSetThreadName(threadGetCurHandle(), "trail helper");
  p.second = armGetSystemTickFreq();
  p.sleep = s64(std::clamp(int(REXCVAR_GET(memory_trail_look_us)), 2, 1000)) * 1000;
  const u64 now = armGetSystemTick();
  p.chosen = now, p.said = now, p.phase_at = now, p.counted = now;
  p.busy_pct = uint32_t(std::clamp(int(REXCVAR_GET(memory_helpers_busy_pct)), 0, 1000));
  p.judge = REXCVAR_GET(memory_trail_judge);
  g_by_gain = p.judge && REXCVAR_GET(memory_trail_choose_by_gain);  // (before the first Choose; only the helper reads it, under g_mutex)
  p.phase_len = u64(std::clamp(int(REXCVAR_GET(memory_trail_judge_ms)), 100, 10000)) * p.second / 1000;
  p.pairs = uint32_t(std::clamp(int(REXCVAR_GET(memory_trail_judge_pairs)), 4, int(Judge::kMostPairs)));
  p.every = u64(std::clamp(int(REXCVAR_GET(memory_trail_judge_every_s)), 10, 3600));
  p.gain = std::clamp(int(REXCVAR_GET(memory_trail_judge_gain)), 0, 200) / 1000.0;
  p.next_look = now + 30 * p.second;  // (a game's first half minute is its loading)
  p.max_pct = uint32_t(std::clamp(int(REXCVAR_GET(memory_trail_max_pct)), 0, 100));
  p.held_rest = REXCVAR_GET(memory_trail_held_rest), p.once = REXCVAR_GET(memory_trail_once);
  p.plain = p.ahead = uint32_t(std::clamp(int(REXCVAR_GET(memory_trail_ahead)), 16, 4096));
  p.by_clock = REXCVAR_GET(memory_trail_ahead_by_clock);
  p.limit.Begin(now, OwnTime());
  p.part_at = now + p.second / runahead::Share::kParts;
  p.SetDue();
}

// Port 1900: whether a thread nobody asks for is left alone now (10: the in-run A/B's off half, target 1300).
bool HeldRest(const Pace& p) { return p.held_rest && !(&rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ == 10); }

// more: the followers have not caught up yet, and only the judge's clock counts.
[[gnu::noinline, gnu::cold]] void Due(Pace& p, u64 now, bool more) {
  if (int64_t(now - p.part_at) >= 0) {
    p.part_at = now + p.second / runahead::Share::kParts;
    const uint32_t step = p.limit.Part(now, OwnTime(), p.max_pct, HeldRest(p));
    p.held += step != 0, p.limited |= step != 0;
    const runahead::Share& s = p.limit.share;
    if (s.took_all >= p.second * 9 / 10 && s.used_all * p.most_took > p.most_used * s.took_all) p.most_used = s.used_all, p.most_took = s.took_all;
  }
  if (p.judge && int64_t(now - p.JudgeDue()) >= 0) {
    if (p.phase == Pace::kIdle && p.judged && helper_rest::g_spare.load(std::memory_order_relaxed)) {
      p.next_look = now + p.second;  // (port 1846: there is nothing to judge)
    } else if (p.phase == Pace::kIdle) {
      LookStarts();
      p.phase = -1, p.phase_at = now, p.asking = true, p.limited = false;
    } else {
      PhaseEnds(p.phase, p.limited);
      p.phase_at = now, p.limited = p.limit.step != 0;
      if (++p.phase == int32_t(2 * p.pairs)) {
        LookEnds(p.pairs, p.gain);
        p.judged = true;
        p.phase = Pace::kIdle, p.next_look = now + p.every * p.second, p.asking = true;
      } else {
        p.asking = Judge::Asking(uint32_t(p.phase));
      }
    }
  }
  if (!more && now - p.chosen >= p.second) {
    Clock(p);
    if (p.phase == Pace::kIdle) {  // (during a look the same threads are followed: a pair needs both its halves)
      // (port 1846: by the time since it last read them: behind a look of twelve seconds every share came out as twelve seconds' work in one)
      const u64 passed = now - std::exchange(p.counted, now), used = Choose(passed, HeldRest(p));
      p.used += used, p.used_in += passed;
      // (the judge's first look comes first: its verdicts hold until there is something to judge again)
      const bool spare = (p.judged || !p.judge) && p.slack.Second(used, passed, p.busy_pct);
      helper_rest::g_spare.store(spare, std::memory_order_relaxed);
      p.spared += spare;
    }
    p.chosen = now;
    if (now - p.said >= 30 * p.second) {
      Say();
      REXLOG_INFO("[trail] the helper's busiest second: {:.1f} % of a core; above its limit ({} %) for {:.1f} s of {:.0f}; {} sleeps until a thread was back",
                  100.0 * double(p.most_used) / double(p.most_took), p.max_pct, double(p.held) / runahead::Share::kParts,
                  double(now - p.said) / double(p.second), std::exchange(p.rests, 0));
      REXLOG_INFO("[trail] the helper's sleeps end late by {}; from a thread's bell until it runs {}", std::exchange(g_overslept, {}).Text(p.second),
                  std::exchange(g_rung, {}).Text(p.second));
      if (p.busy_pct && p.used_in)
        REXLOG_INFO("[trail] the game's threads use {:.0f} % of a core together; below {} % the memory helpers stand still (memory_helpers_busy_pct): {} s of {:.0f}",
                    100.0 * double(p.used) / double(p.used_in), p.busy_pct, p.spared, double(now - p.said) / double(p.second));
      p.used = 0, p.used_in = 0, p.spared = 0;
      p.most_used = 0, p.most_took = 1, p.held = 0;
      p.said = now;
    }
  }
  p.SetDue();
}

// Port 1733: whether the followed threads are all in a wait (helper_rest::Still). A quiet one writes no trail.
uint64_t StillNow() {
  if (Spares()) return 1;  // (port 1846: whoever runs)
  helper_rest::Still still;
  for (One* const* slot = g_trails; slot != g_trails + kMostTrails && *slot; ++slot)
    if ((*slot)->follow.load(std::memory_order_relaxed) && !(*slot)->quiet) still.Add((*slot)->poster);
  return still.Sum();
}

// The judge's side without the asks: it follows the same, the look's two sides differ by the PRFMs alone.
[[gnu::noinline]] bool AskNobody(Follower& f) {
  return f.AskAhead(256, [](uint32_t) {});
}
[[gnu::noinline]] uint32_t LookNobody(Follower& f, uint32_t end, bool* left) {
  return f.Look(end, 1024, 256, [](uint32_t) {}, left);
}

std::atomic<BesideWork> g_beside{nullptr};  // port 1852

void Main(void*) {
  Pace p;
  Begins(p);
  const u64 quiet = p.second / 2000;  // 500 us
  const uint32_t ring_ahead = uint32_t(std::clamp(int(REXCVAR_GET(memory_trail_ring_ahead)), 0, 1024));
  const int quick_us = REXCVAR_GET(memory_trail_quick_us);
  const s64 quick = quick_us > 0 ? s64(std::clamp(quick_us, 20, 1000)) * 1000 : p.sleep;
  const uint32_t turns = uint32_t(std::clamp(int(REXCVAR_GET(memory_trail_step)), 0, 256));
  u64 worked = armGetSystemTick();
  const int rest_us = REXCVAR_GET(memory_helpers_rest_us);
  const s64 most_rest = rest_us > 0 ? s64(std::clamp(rest_us, 100, 50000)) * 1000 : 0;
  uint64_t stood_at = 0;  // what StillNow said at the look before
  bool spare = false;     // port 1846
  for (;;) {
    bool back = false;
    if (const bool now = Spares(); now != spare) [[unlikely]] {
      spare = now, back = !now;
      std::lock_guard lock(g_mutex);
      WhoWakes(spare);
    }
    // Port 1733: asked before the look: a thread that waits then has written all it will. (0 in the in-run A/B's off half, target 676.)
    const uint64_t waiting = most_rest && !(&rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ == 4) ? StillNow() : 0;
    const uint32_t step = &rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ == 6 ? 0 : turns;  // port 1847 (6: target 678's off half)
    const bool trial = !(&rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ == 8);  // port 1850 (8: target 688's off half)
    const uint32_t ahead = &rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ == 9 ? p.plain : p.ahead;  // port 1851 (9: target 689's off half)
    const bool held_rest = HeldRest(p);
    const bool once = p.once && !(&rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ == 11);  // port 1901 (11: target 1301's off half)
    uint32_t took = 0, gone = 0;  // gone: visits of threads it does not follow now
    bool more = false;
    for (One* const* slot = g_trails; slot != g_trails + kMostTrails; ++slot) {
      One* const one = *slot;
      if (!one || spare) break;
      if (!one->follow.load(std::memory_order_relaxed) || one->quiet) continue;
      one->looked.store(true, std::memory_order_seq_cst);
      if (PPCContext* ctx = one->ctx.load(std::memory_order_seq_cst)) {
        const uint32_t* at = std::atomic_ref<uint32_t*>(ctx->trail).load(std::memory_order_acquire);
        // Port 801: the pointer is never null. One outside this ring is the idle ring's: the thread's write under way when the ring
        // was handed to it stored its old place back (four instructions wide; the null test of before could not lose a hand-over).
        // The ring is handed over again where the helper last saw its writer, so the follower goes on.
        const uintptr_t into = uintptr_t(at) - uintptr_t(one->ring);
        if (into >= uintptr_t(kSize) * 4) [[unlikely]] {
          std::atomic_ref<uint32_t*>(ctx->trail).store(one->ring + one->last_end, std::memory_order_release);
          ++one->handed_again;
        } else {
          const uint32_t end = uint32_t(into / 4), before = one->last_end;
          one->last_end = end;
          const bool asks = p.limit.Asks(one->first);  // (else it asks again from where the thread is, once the share is down)
          uint32_t n;
          if (!asks && held_rest) {  // port 1900: it is left alone, but for the ring's lines below
            n = (end - before) & kMask;
            one->held = true, one->unseen += n, gone += n;
          } else {
            if (one->held) [[unlikely]] one->held = false, one->follower.Learn(end);
            else if (back) one->follower.Skip(end);
            bool left;
            one->follower.step = step, one->follower.trial = trial, one->follower.ahead = ahead, one->follower.once = once;
            if (asks && step) [[likely]] {
              n = p.asking ? one->follower.Look(end, 1024, 256, Ask{g_base}, &left) : LookNobody(one->follower, end, &left);
            } else {
              n = one->follower.Follow(end, 1024, &left);
              if (asks) left |= p.asking ? one->follower.AskAhead(256, Ask{g_base}) : AskNobody(one->follower);
            }
            // the last round's words the next looks will read (port 1513), into the L2: the helper sleeps in between
            if (ring_ahead)
              one->follower.RingAhead(ring_ahead, [](const uint32_t* word) { __asm__ __volatile__("prfm pldl2keep, [%0]" : : "r"(word)); });
            took += n;
            more |= left;
          }
          // the ring's lines it will write next, into the L2 to be written: no trip to the memory for them
          for (uint32_t k = 0; k < n; k += 16) __asm__ __volatile__("prfm pstl2keep, [%0]" : : "r"(&one->ring[(end + 256 + k) & kMask]));
        }
      }
      one->looked.store(false, std::memory_order_release);
    }
    const u64 now = armGetSystemTick();
    if (int64_t(now - p.due) >= 0) Due(p, now, more);
    if (took || more || gone) worked = now;
    // Port 1852: what somebody else wants done now and then; the sleeps below end when the next of it is due.
    s64 most = INT64_MAX;
    if (const BesideWork beside = g_beside.load(std::memory_order_relaxed); beside && !spare && p.limit.Beside()) {
      const u64 left = beside(now);
      if (!left) more = true;
      else if (left < p.second) most = s64(armTicksToNs(left));
    }
    if (more) {
      stood_at = 0;
      continue;
    }
    // (waiting since the look before too: a wait shorter than a look's sleep makes no thread wake the helper)
    const bool stood = waiting != 0 && waiting == stood_at && !took && !gone;
    stood_at = waiting;
    if (stood && helper_rest::Rest(helper_rest::g_bells[helper_rest::kTrail], waiting, StillNow, [&](std::atomic<uint32_t>& word, uint32_t seen) {
          RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t*>(&word), seen, spare ? std::max(most_rest, s64(helper_rest::kSpareRest)) : std::min(most_rest, most));
          if (word.load(std::memory_order_acquire) != seen)  // (rung, not the sleep's end)
            g_rung.Add(armGetSystemTick() - helper_rest::g_bells[helper_rest::kTrail].rung.load(std::memory_order_relaxed), p.second);
        })) {
      ++p.rests;
      worked = armGetSystemTick();  // (a thread is back: it looks as often as while visits come)
      continue;
    }
    // Nothing written for half a millisecond: the thread waits for something. For a twentieth of a second: a menu, a loading screen.
    const u64 still = now - worked;
    // Port 1849: after a look that found visits its own length (not in the off half of the in-run A/B's target 679).
    const s64 soon = took && !(&rex_runahead_ab_off_ != nullptr && rex_runahead_ab_off_ == 7) ? quick : p.sleep;
    const s64 sleep = std::min(most, still < quiet && !(gone && !took) ? soon : still < 100 * quiet ? 4 * p.sleep : std::max<s64>(4 * p.sleep, 1000000));
    const u64 until = armGetSystemTick() + armNsToTicks(u64(sleep));
    svcSleepThread(sleep);
    const int64_t over = int64_t(armGetSystemTick() - until);
    g_overslept.Add(over > 0 ? u64(over) : 0, p.second);
  }
}

}  // namespace

void Beside(BesideWork work) { g_beside.store(work, std::memory_order_relaxed); }

void ThreadStarts(PPCContext* ctx, const char* name, const uint8_t* base) {
  if (!g_game_writes.load(std::memory_order_relaxed) || !REXCVAR_GET(memory_trail)) return;
  std::lock_guard lock(g_mutex);
  g_base = base;
  for (GameThread& t : g_threads) {
    if (t.ctx) continue;
    t = {};
    t.ctx = ctx;
    t.handle = threadGetCurHandle();
    t.poster = helper_rest::t_poster;  // port 1733 (this thread's: xthread.cpp)
    std::strncpy(t.name, name ? name : "?", sizeof(t.name) - 1);
    break;
  }
  if (g_started) return;
  g_started = true;
  if (R_FAILED(threadCreate(&g_helper, Main, nullptr, nullptr, 0x10000, 0x3B, -2))) {
    REXLOG_WARN("[trail] no helper thread: the game runs without it");
    return;
  }
  const unsigned cores = unsigned(REXCVAR_GET(memory_trail_cores)) & RexSwitchProcessCoreMask();
  svcSetThreadCoreMask(g_helper.handle, -1, cores ? cores : RexSwitchAppCoreMask());
  threadStart(&g_helper);
}

void GameWrites(const Fan* fans, uint32_t rows, bool addresses) {
  g_fans = fans, g_fan_rows = fans ? std::min(rows, 4 * Fan::kMost) : 0;
  g_addresses = addresses && !g_fan_rows;
  g_game_writes.store(true, std::memory_order_relaxed);
}

void ThreadEnds(PPCContext* ctx) {
  std::lock_guard lock(g_mutex);
  for (GameThread& t : g_threads) {
    if (t.ctx != ctx) continue;
    std::atomic_ref<uint32_t*>(ctx->trail).store(rex_trail_idle_ring(), std::memory_order_release);  // (this thread's own: nothing is written after it)
    if (t.trail >= 0) {
      One& one = *g_trails[t.trail];
      one.ctx.store(nullptr, std::memory_order_seq_cst);
      one.follow.store(false, std::memory_order_relaxed);
      while (one.looked.load(std::memory_order_seq_cst)) svcSleepThread(50000);  // (it has the lowest priority: not a spin)
    }
    t = {};
  }
}

#else

void Beside(BesideWork) {}
void ThreadStarts(PPCContext*, const char*, const uint8_t*) {}
void ThreadEnds(PPCContext*) {}
void GameWrites(const Fan*, uint32_t, bool) {}

#endif

}  // namespace rex::trail

// Port 801 (2026-12-17): the ring of every thread nobody follows. The trail write has no null test any more (tools/prefetch_ahead.py,
// rex_pf_trail_): PPCContext::trail starts here, and the helper puts a thread back here instead of null. Half a megabyte on a megabyte,
// as the real rings, so the write's wrap (bit 19 cleared) holds; nobody reads it. Made once, by the first context (thread-safe static).
extern "C" uint32_t* rex_trail_idle_ring(void) noexcept {
#if defined(__SWITCH__)
  static uint32_t* const ring = [] {
    void* p = memalign(rex::trail::kSize * 8, rex::trail::kSize * 4);
    if (!p) std::abort();  // half a megabyte at the first thread's start: there is no game without it
    return static_cast<uint32_t*>(p);
  }();
  return ring;
#else
  return nullptr;  // (the PC writes no trail: rex_pf_trail_ is the Switch's alone)
#endif
}

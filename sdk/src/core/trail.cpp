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

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>

#if defined(__SWITCH__)
#include <switch.h>

#include <malloc.h>

#include <cstdlib>

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <utility>

#include "threading_switch.h"

extern "C" void RexSwitchPerfSetThreadName(uint32_t handle, const char* name) __attribute__((weak));  // sdk/src/ui/switch_perf.cpp
#endif

REXCVAR_DEFINE_BOOL(memory_trail, true, "Memory",
                    "Switch: a helper thread on a free core fetches the busiest game threads' memory ahead of them, by the order "
                    "their objects had a frame ago (rex/trail.h; only where the game's rules have `trail` loads). false: none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_threads, 2, "Memory",
                     "Switch: how many game threads memory_trail follows at a time, the busiest ones (1-6; 512 KB each)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_ahead, 1500, "Memory",
                     "Switch: how many visits ahead memory_trail asks (16-4096)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_lines, 2000, "Memory",
                     "Switch: how many lines memory_trail may have asked for that the game has not come to yet (64-8192): an object brings "
                     "up to fifteen, and the L2 the game has is some 12,000")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(memory_trail_look_us, 100, "Memory",
                     "Switch: memory_trail's sleep between two looks, in microseconds (2-1000; four times as long while its threads "
                     "write nothing)")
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
  float paid = -1;  // what the asks saved it a visit at its last verdict (1 - the median ratio); below 0: never judged
  char name[32]{};
};
struct One {
  Follower follower;
  uint32_t* ring = nullptr;
  std::atomic<PPCContext*> ctx{nullptr};  // whose trail it is
  std::atomic<bool> looked{false};        // the helper is at it: the context must not go
  std::atomic<bool> follow{false};
  Follower::Counts said;
  uint32_t last_end = 0;      // port 801: where the helper last saw the writer (the helper's thread only)
  uint32_t handed_again = 0;  // port 801: hand-overs a write under way undid, made again
  // Port 792, the judge's (the helper's thread only, under g_mutex)
  Handle handle = 0;
  bool quiet = false;            // judged: the asks did not pay, and the thread writes no trail until the next look
  PPCContext* judged = nullptr;  // whose figures these are
  u64 ticks0 = 0, visits0 = 0;   // at the start of the phase
  double cost[2]{-1, -1};        // CPU ticks a visit, without the asks [0] and with them [1], in this pair
  uint32_t pairs = 0;
  float ratios[Judge::kMostPairs]{};
};

std::mutex g_mutex;  // g_threads, and which trail is whose
GameThread g_threads[kMostThreads];
One* g_trails[kMostTrails]{};
const uint8_t* g_base = nullptr;
Thread g_helper;
bool g_started = false;
constinit std::atomic<bool> g_game_writes{false};
constinit const Fan* g_fans = nullptr;  // set before any game thread starts
constinit uint32_t g_fan_rows = 0;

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
  one.follower.Start(one.ring);
  one.last_end = 0;
  one.said = {};
  one.quiet = false;
  one.judged = nullptr;
  one.pairs = 0;
}

void Ask(uint32_t line) {
  const uint32_t ea = line << 6;
  const uint8_t* host = g_base + ea + (ea >= 0xE0000000u ? 0x1000u : 0u);  // the view at 0xE0000000 lies 4 KB further on
  __asm__ __volatile__("prfm pldl2keep, [%0]" : : "r"(host));
}

// Once a second: the helper follows the busiest threads (over some seconds: a game's start is not its play), and one that is
// followed for the first time gets its ring. A thread that is not followed any more keeps it, and goes on writing: nobody but the thread
// itself can stop that safely, and it may be among the busiest again.
void Choose(u64 passed) {
  std::lock_guard lock(g_mutex);
  const int most = std::clamp(int(REXCVAR_GET(memory_trail_threads)), 1, kMostTrails);
  GameThread* best[kMostTrails]{};  // the busiest, the first the most
  for (GameThread& t : g_threads) {
    if (!t.ctx) continue;
    u64 ticks = 0;
    if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, t.handle, u64(-1)))) ticks = t.ticks;
    const double now = t.ticks && passed ? double(ticks - t.ticks) / double(passed) : 0;
    t.share = 0.75 * t.share + 0.25 * now;
    t.ticks = ticks;
    if (t.share < 0.03) continue;
    GameThread* in = &t;
    for (int k = 0; k < most && in; ++k)  // (a thread that is followed has to be beaten by a third)
      if (!best[k] || Weight(*in) > Weight(*best[k])) std::swap(in, best[k]);
  }
  for (GameThread& t : g_threads)
    if (t.ctx && t.trail >= 0) g_trails[t.trail]->follow.store(false, std::memory_order_relaxed);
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
      t->trail = k;
      std::atomic_ref<uint32_t*>(t->ctx->trail).store(one.ring, std::memory_order_release);
      one.ctx.store(t->ctx, std::memory_order_release);
      REXLOG_INFO("[trail] {} ({:.0f} % of a core) gets a trail: its memory is fetched ahead of it by the order of its last round", t->name,
                  100.0 * t->share);
    }
    g_trails[t->trail]->follow.store(true, std::memory_order_relaxed);
  }
  // Port 792: a quiet thread's trail stays off (a visit under way when it was turned off writes the pointer back)
  for (One* one : g_trails)
    if (PPCContext* ctx = one && one->quiet ? one->ctx.load(std::memory_order_relaxed) : nullptr)
      if (std::atomic_ref<uint32_t*>(ctx->trail).load(std::memory_order_relaxed) != rex_trail_idle_ring())
        std::atomic_ref<uint32_t*>(ctx->trail).store(rex_trail_idle_ring(), std::memory_order_relaxed);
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
void PhaseEnds(int32_t phase) {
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
      one->cost[Judge::Asking(uint32_t(phase)) ? 1 : 0] = dv >= 1000 ? double(ticks - one->ticks0) / double(dv) : -1;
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

void Say() {
  std::lock_guard lock(g_mutex);
  for (const GameThread& t : g_threads) {
    if (!t.ctx || t.trail < 0) continue;
    One& one = *g_trails[t.trail];
    const Follower::Counts c = one.follower.counts, o = one.said;
    one.said = c;
    const double n = double(c.entries - o.entries);
    if (n <= 0) continue;
    REXLOG_INFO("[trail] {}: {:.0f} K visits a second, {:.1f} % as the last time, {:.1f} % found again, {:.1f} % new; {:.0f} K lines asked for a second",
                t.name, n / 30e3, 100.0 * double(c.same - o.same) / n, 100.0 * double(c.found - o.found) / n,
                100.0 * double(c.lost - o.lost) / n, double(c.asked - o.asked) / 30e3);
  }
}

void Main(void*) {
  if (RexSwitchPerfSetThreadName) RexSwitchPerfSetThreadName(threadGetCurHandle(), "trail helper");
  const u64 second = armGetSystemTickFreq(), quiet = second / 2000;  // 500 us
  const s64 sleep = s64(std::clamp(int(REXCVAR_GET(memory_trail_look_us)), 2, 1000)) * 1000;
  u64 worked = armGetSystemTick(), chosen = worked, said = worked;
  // Port 792, the judge: phase -1 is a warm-up (the trails woken again learn a round), 0 to 2 * pairs - 1 are timed; kIdle between looks.
  const bool judge = REXCVAR_GET(memory_trail_judge);
  g_by_gain = judge && REXCVAR_GET(memory_trail_choose_by_gain);  // (before the first Choose; only the helper reads it, under g_mutex)
  const u64 phase_len = u64(std::clamp(int(REXCVAR_GET(memory_trail_judge_ms)), 100, 10000)) * second / 1000;
  const uint32_t pairs = uint32_t(std::clamp(int(REXCVAR_GET(memory_trail_judge_pairs)), 4, int(Judge::kMostPairs)));
  const u64 every = u64(std::clamp(int(REXCVAR_GET(memory_trail_judge_every_s)), 10, 3600));
  const double gain = std::clamp(int(REXCVAR_GET(memory_trail_judge_gain)), 0, 200) / 1000.0;
  constexpr int32_t kIdle = -2;
  int32_t phase = kIdle;
  u64 phase_at = worked, next_look = worked + 30 * second;  // (a game's first half minute is its loading)
  bool asking = true;
  for (;;) {
    uint32_t took = 0;
    bool more = false;
    for (One* one : g_trails) {
      if (!one || !one->follow.load(std::memory_order_relaxed) || one->quiet) continue;
      one->looked.store(true, std::memory_order_seq_cst);
      if (PPCContext* ctx = one->ctx.load(std::memory_order_seq_cst)) {
        const uint32_t* at = std::atomic_ref<uint32_t*>(ctx->trail).load(std::memory_order_acquire);
        // Port 801: the pointer is never null. One outside this ring is the idle ring's: the thread's write under way when the ring
        // was handed to it stored its old place back (four instructions wide; the null test of before could not lose a hand-over).
        // The ring is handed over again where the helper last saw its writer, so the follower goes on.
        const uintptr_t into = uintptr_t(at) - uintptr_t(one->ring);
        if (into >= uintptr_t(kSize) * 4) {
          std::atomic_ref<uint32_t*>(ctx->trail).store(one->ring + one->last_end, std::memory_order_release);
          ++one->handed_again;
          at = nullptr;
        }
        if (at) {
          const uint32_t end = uint32_t(at - one->ring) & kMask;
          one->last_end = end;
          bool left = false;
          // (without the asks it follows the same: the look's two sides differ by the PRFMs alone)
          const uint32_t n = asking ? one->follower.Step(end, 1024, 256, Ask, &left)
                                    : one->follower.Step(end, 1024, 256, [](uint32_t) {}, &left);
          // the ring's lines it will write next, into the L2 to be written: no trip to the memory for them
          for (uint32_t k = 0; k < n; k += 16) __asm__ __volatile__("prfm pstl2keep, [%0]" : : "r"(&one->ring[(end + 256 + k) & kMask]));
          took += n;
          more |= left;
        }
      }
      one->looked.store(false, std::memory_order_release);
    }
    const u64 now = armGetSystemTick();
    if (judge && phase == kIdle && int64_t(now - next_look) >= 0) {
      LookStarts();
      phase = -1, phase_at = now, asking = true;
    } else if (judge && phase != kIdle && now - phase_at >= phase_len) {
      PhaseEnds(phase);
      phase_at = now;
      if (++phase == int32_t(2 * pairs)) {
        LookEnds(pairs, gain);
        phase = kIdle, next_look = now + every * second, asking = true;
      } else {
        asking = Judge::Asking(uint32_t(phase));
      }
    }
    if (took || more) worked = now;
    if (more) continue;
    if (now - chosen >= second) {
      if (phase == kIdle) Choose(now - chosen);  // (during a look the same threads are followed: a pair needs both its halves)
      chosen = now;
      if (now - said >= 30 * second) {
        Say();
        said = now;
      }
    }
    // Nothing written for half a millisecond: the thread waits for something. For a twentieth of a second: a menu, a loading screen.
    const u64 still = now - worked;
    svcSleepThread(still < quiet ? sleep : still < 100 * quiet ? 4 * sleep : std::max<s64>(4 * sleep, 1000000));
  }
}

}  // namespace

void ThreadStarts(PPCContext* ctx, const char* name, const uint8_t* base) {
  if (!g_game_writes.load(std::memory_order_relaxed) || !REXCVAR_GET(memory_trail)) return;
  std::lock_guard lock(g_mutex);
  g_base = base;
  for (GameThread& t : g_threads) {
    if (t.ctx) continue;
    t = {};
    t.ctx = ctx;
    t.handle = threadGetCurHandle();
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

void GameWrites(const Fan* fans, uint32_t rows) {
  g_fans = fans, g_fan_rows = fans ? std::min(rows, 4 * Fan::kMost) : 0;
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

void ThreadStarts(PPCContext*, const char*, const uint8_t*) {}
void ThreadEnds(PPCContext*) {}
void GameWrites(const Fan*, uint32_t) {}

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

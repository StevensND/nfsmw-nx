/**
 * @file    gpu/backend/render_thread.cpp
 */
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/ssasr_host50.h"  // ssasr-nx (2026-11-26, batch 4)
#include "renut_engine/gpu/backend/cold_start.h"  // port 1562
#include "renut_engine/gpu/stage_census.h"  // blur-nx (2026-11-17, the Renut audit's census)
#include "renut_engine/gpu/host_batch.h"  // blur-nx (2026-11-18, the Renut host batch)
#include "renut_engine/gpu/sasrt_gpu_round.h"  // sasrt-nx (2026-11-20): the second render-thread round

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <functional>
#include <memory>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <fmt/format.h>
#include <string>
#include <rex/frame_latency.h>
#include <vector>

#include "renut_engine/perf/frame_stats.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/direct_batch.h"  // port 1823 (tested: tools/tests/direct_batch_test.py)
#include "renut_engine/gpu/backend/late_slack.h"  // tabletennis-nx (tested: tools/tests/late_slack_test.cpp)
#include "renut_engine/gpu/backend/direct_frame.h"  // port 1821 (tested: tools/tests/direct_frame_test.py)
#include "renut_engine/gpu/backend/direct_turn.h"  // port 1800 (tested: tools/tests/direct_turn_test.py)
#include "renut_engine/gpu/backend/load_word.h"  // port 1412
#include "renut_engine/gpu/backend/queued.h"  // port 1817: HeldRowDone
#include "renut_engine/gpu/backend/held_push.h"  // port 1871
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/backend/wake_once.h"  // port 1177 (tested: tools/tests/wake_once_test.py)
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/banjo_renut_checks.h"  // port 1885
#include "renut_engine/gpu/d3d/d3d.h"  // renut_ring_narrow_lines: the device's offsets
#include "renut_engine/gpu/ultimate.h"  // port 571: LatchUltimateSwitches
#include "renut_engine/display_sync.h"  // sa2-nx (2026-10-28): LateInputGuardUs
#include "renut_engine/gpu/host30_ab.h"  // renut-ultimate (2026-12-18): group A/B targets 695-699
#include "renut_engine/wake_boost.h"  // port 2045

#include <rex/cvar.h>
#include <rex/helper_rest.h>  // port 1733
#include <rex/kernel/guest_block_hook.h>  // ssasr-nx (the thread batch F3)
#include <rex/latched_switch.h>           // port 1177
#include <rex/system/wait_trace.h>        // port 1315
#include <rex/system/xthread.h>           // port 1822: SetGuestSuspendHook
#include <rex/thread/mutex_in_line.h>     // port 1814

REXCVAR_DECLARE(bool, banjo_fence_waits_exports);  // render/draw.cpp (CompleteFence)

// banjo-nx (2026-10-20, from sa2-nx): see g_done_waiters and Run.
// rr6-nx (2026-11-03, from sasrt-nx, which found this on its console): the game running ahead of the render thread can
// rewrite data before the render thread reads it. Ryujinx rarely shows it; a slow GPU shows it constantly.
// ssasr-nx (2026-11-28): 0 for a day  for the big flat coloured
// triangles, then 1 again : the triangles were not
// late reads but the particle batch's indices running past its vertex fetch range, which frames ahead only changed the
// timing of (draw.cpp ssasr_oob_triangles; docs/ssasr-notes.md).
REXCVAR_DEFINE_INT32(rr6_frames_ahead, 1, "Banjo/Enhancements",
                     "How many frames the game may run ahead of Renut's render thread. 0: the game waits at its Swap "
                     "until the render thread has done the frame. 1: one frame ahead. 2 (blur-nx #37, near-exact): two "
                     "frames ahead (the game may rewrite data the render thread has yet to read)")
    .range(0, int32_t(renut::gpu::render_thread::kMaxFramesAhead))  // 2 was refused until 2026-12-13
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1800 (mf2_nx, MasaGratoR, its pull request 3 of 2026-12-27: "Remove renut render thread"): see direct_turn.h.
// On by default since 28 December 2026: about the same CPU time in all, a core free and a frame less from the pad to the picture. A game whose
// drawing thread sets the frame rate may do better with false.
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-29): a render thread. Heritage Heights, 3 laps, about 2,700 draws a frame made by a thread that is busy with
// the game: 99 % of the seconds at 30 fps with one, 53 % without (26.9 fps, the worst second 19).
#define RENUT_DIRECT_DEFAULT false
#else
#define RENUT_DIRECT_DEFAULT true
#endif
REXCVAR_DEFINE_BOOL(renut_direct, RENUT_DIRECT_DEFAULT, "Renut",
                    "Port 1800 (from mf2_nx): no render thread. The game's thread does the renderer's work itself, at each Direct3D "
                    "call, in the same order: no queue, no copy handed from one core to another, no wait for another thread, one "
                    "frame less between the pad and the picture; but the drawing thread has the renderer's work on top of its "
                    "own. ssasr_submit_worker is off with it. false: a render thread, as before; for a game whose drawing thread is the limit "
                    "(MasaGratoR: may be faster with few draws, below 1,000 a frame, by a thread that is over 70 % busy)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1821: backend/direct_frame.h.
REXCVAR_DEFINE_BOOL(renut_direct_wait_outside, true, "Renut",
                    "With renut_direct: the game's Swap waits for the display's next image before it takes the renderer's turn, so "
                    "that the game's other threads can go on drawing, creating and waiting meanwhile; and the time it waits "
                    "counts as the frame's slack for banjo_late_input, as the wait for the render thread does without "
                    "renut_direct. false: the wait is in the middle of the present. In-run A/B 1240")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1822: StopOutside, below.
REXCVAR_DEFINE_BOOL(renut_direct_safe_suspend, true, "Renut",
                    "With renut_direct: a thread of the game that suspends another one waits until that one has given the renderer's "
                    "turn and its locks back. false: it is stopped at once, wherever it stands, and with the turn taken every "
                    "thread that draws, or waits for the GPU, stops too until it is resumed. With a render thread (port 1876): the "
                    "draws' own locks alone")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1823: backend/direct_batch.h. Port 1875 (2026-12-28): 128, not 32. A row costs one change from the game's code to the renderer's and back, whatever
// its length, and Katamari's levels had 13 to 31 rows a frame, 6 to 17 of them cut only because they were full (its hub 13 and 3). Its records leave
// the first data cache with 32 already, are asked for one draw ahead, and stay in the second one: a row of plain draws that has written 64 KB (some 90
// of Katamari's) is full with 32 or more (held_push.h RowHasMuch). Not proven on the console: 32 against 12 took 0.057 +- 0.026 ms a frame (A/B 1242),
// 512 against 32 only 0.021 +- 0.022 (A/B 1243); A/B 1284 is this one's.
REXCVAR_DEFINE_INT32(renut_direct_batch, 128, "Renut",
                     "With renut_direct: a plain draw waits until so many are there, and the thread that made them runs them in a "
                     "row; anything else that is queued (a clear, a resolve, a fence, a frame), or waits for the renderer, runs them "
                     "first. The same draws in the same order. 0: each draw at once, straight from the device; 512 at most, about "
                     "a frame's. In-run A/B 1241 (0), 1242 (12), 1284 (32), 1243 (512)")
    .range(0, 512)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1824: backend/queued.cpp PushRecord. Katamari's hub has 24 of them a frame beside its 100 draws: each cut the row and was a change of its own.
REXCVAR_DEFINE_BOOL(renut_direct_hold_passes, true, "Renut",
                    "With renut_direct and renut_direct_batch: a clear or a resolve waits in the row with the draws instead of being "
                    "made at its call, after the draws before it. The game sees neither by itself: what tells it (a fence, a callback, a "
                    "read, a frame) makes them first. The same order. In-run A/B 1244")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1818: HoldPlain, below; backend/direct_turn.h BeforeRelease.
REXCVAR_DEFINE_BOOL(renut_direct_one_release, true, "Renut",
                    "Port 1818, with renut_direct and renut_direct_batch: a held draw lets the renderer's turn and the drawing side's lock go together, "
                    "behind one barrier for its stores, not with a waiting store each. Exact. In-run A/B 1232. false: one after the other")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1871: backend/direct_turn.h Door, queued.cpp QueuePlainHeld.
REXCVAR_DEFINE_BOOL(renut_direct_one_word, true, "Renut",
                    "Port 1871, with renut_direct_one_release: a held plain draw takes the drawing side's lock and the renderer's turn with one exchange "
                    "before its record is written, not the turn with one of its own behind it, and goes into the list without a call. Exact. "
                    "In-run A/B 1281. false: one after the other")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(rr6_diag_render_delay_ms, 0, "Banjo/Enhancements",
                     "Diagnostic: each frame's work on the render thread waits this long first, so the PC lags behind "
                     "the game as a console does")
    .range(0, 500)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_done_notify_waiters, true, "Banjo/Enhancements",
                    "Renut's render thread signals its work done (frames, fences, drains) only when a thread waits for "
                    "it: a signal is a kernel call on the Switch even with nobody waiting, and it made one after every "
                    "batch of work. Off: after every batch, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_render_address_wait, true, "Banjo/Renut",
                    "blur-nx (the Renut audit's #11, exact; the Switch): with the lock-free ring, the render thread sleeps "
                    "on an address (svcWaitForAddress) and a push wakes it with svcSignalToAddress, without g_mutex on "
                    "either side (Blur's Game Master: 0.88 % in notify_one waking it). false: g_work_cv, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_done_lockfree, true, "Banjo/Renut",
                    "blur-nx (the Renut audit's #12, exact): the lock-free ring's batch end counts its items and reads "
                    "the done waiters as atomics, taking g_mutex only to wake one (with banjo_renut_done_notify_waiters). "
                    "false: g_mutex at every batch end, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr4-nx (2026-12-05, 's 24 h render-thread task; A/B 250): see RunRing.
REXCVAR_DEFINE_BOOL(renut_render_hold_state_lock, true, "Renut",
                    "Renut's render thread keeps State().mutex from one queued draw to the next when the next is "
                    "already published and takes it too (at most 8 in a row), instead of letting it go and taking it "
                    "again between them. Never while it waits for an item. false: each item takes it alone, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_prefetch_next, true, "Banjo/Enhancements",
                    "Renut's render thread asks for the next draw's capture (written on the game thread's core) to be "
                    "brought into its cache while it does the draw before it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-11-20, render-thread batch, experiment #58): see RunRing.
REXCVAR_DEFINE_INT32(banjo_renut_ring_spin_us, 0, "Banjo/Renut",
                     "Experiment: microseconds Renut's render thread looks for new work before it sleeps on an empty "
                     "ring (0: sleeps at once)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(prototype_submit_spin_us, 0, "Banjo/Renut",
                     "Port 675 (prototype-nx, 2026-12-06; off: a console A/B decides): the submit worker looks at its "
                     "empty ring this many microseconds before it sleeps, so the drawing thread's next push finds it "
                     "awake (no wake-up kernel call on the thread that limits the frame). The same items in the same "
                     "order. 0: sleeps at once, as before")
    .range(0, 2000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_wake_batch, 16, "Banjo/Enhancements",
                     "Renut's render thread, when it has caught up and sleeps, is woken by the game's draws only once "
                     "this many are queued (each wake is a kernel call on both threads; the fourth console run woke it "
                     "for almost every draw). Every other item (frames, fences, resources), every wait for it and a "
                     "2 ms timer still wake it at once. 1 or less: every draw wakes it, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_wake_once, true, "Renut",
                    "The push that wakes Renut's sleeping render thread (and the recorder that wakes the command stage) "
                    "takes its waiting flag, so the pushes behind it, until the thread has really run, make no kernel "
                    "signal of their own. The same items in the same order. In-run A/B 1005. false: each signals, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_batch_clock, true, "Banjo/Enhancements",
                    "Renut's render thread reads the clock once per batch of work instead of once per item (about "
                    "1,800 items a frame in City Escape); its busy time per frame is the same sum")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// dishonored-nx (sa2-nx's of 2026-10-28; port 105): the render queue as a lock-free ring.
REXCVAR_DEFINE_BOOL(dishonored_renut_lockfree_queue, true, "Banjo/Enhancements",
                    "From dishonored-nx (sa2-nx's): Renut's render thread takes its work from a lock-free ring (one "
                    "compare-and-swap a push) instead of a vector under the queue's mutex, which every draw of the game "
                    "thread took and the render thread took back (two lock round trips a draw on two cores, and the "
                    "wake decision under the lock). Same order, same wakes. Off: the mutex and the vector")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// ssasr-nx (2026-11-27, the thread batch T1 / T6 / T7: out/thread_plan.md).
REXCVAR_DEFINE_BOOL(ssasr_submit_worker, false, "Banjo/Renut",
                    "Every push from a thread other than the render thread goes to a submit ring, in the order of the "
                    "pushes, and a submit worker thread (not the render thread) hands it on to the render thread's "
                    "ring, finishing a staged draw capture first (queued.cpp: the shadow compare, the delta and the "
                    "shadow's upkeep), so the game thread only copies the chunks a draw marked. Exact: the same captures "
                    "in the same order. Needs dishonored_renut_lockfree_queue")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(ssasr_setter_log, false, "Banjo/Renut",
                    "With ssasr_submit_worker: the drawing device's setter writes are logged, and the submit worker "
                    "rebuilds the chunks only the setters wrote from its shadow and the log instead of the game thread "
                    "copying them from the device at the draw (the thread batch F1). Exact; checked at the sparse mark "
                    "check (a difference turns it off for the run)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(ssasr_draw_runs, false, "Banjo/Renut",
                    "With ssasr_submit_worker: the drawing thread's staged draws go to the submit ring in runs of up to "
                    "six, one slot each, claimed at the run's first draw (its place in the order) and published when "
                    "full, before any other push, before a wait for the render thread and before the thread blocks in "
                    "the kernel (the thread batch F3). The same items in the same order. renut-ultimate (2026-11-27): Beautiful Katamari's PC renderer presented no frame with it on (the submit worker and the setter log alone ran right): checked in ssasr-nx only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(ssasr_submit_worker_core, 2, "Banjo/Renut",
                     "The submit worker's core (ssasr_submit_worker; -1: not pinned). The render thread is on core 1 "
                     "(banjo_ring_core) and the game thread on core 0")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#if defined(__SWITCH__)
// blur-nx (2026-11-17, the Renut audit's #11): the SDK's address-wait helpers (threading_switch.cpp).
extern "C" bool RexSwitchWaitIfEqual(volatile uint32_t* word, uint32_t value, int64_t ns);
extern "C" void RexSwitchWakeAddress(volatile uint32_t* word, int32_t count);
#endif

namespace renut::gpu {
bool SasrtKickNotesOn();       // render/draw.h (sasrt_renut_kick_stream_copies)
void SettleExportsForFence();  // port 170: render/draw.cpp (banjo_fence_waits_exports)
}

namespace renut::gpu::render_thread {

namespace {

using Clock = std::chrono::steady_clock;

// ssasr-nx (2026-11-27, loads batch L123): the closure behind a pointer (a std::function item is rare: the race's pushes
// are 100 % plain), so that an item is 48 bytes and a ring slot with its sequence one cache line (it was 72 and two):
// half the lines a push writes and the render thread reads.
using Work = std::unique_ptr<std::function<void()>>;
inline Work MakeWork(std::function<void()> &&f) {
  return f ? std::make_unique<std::function<void()>>(std::move(f)) : Work();
}
struct Item {
  Work work;
  bool locked = true;  // run with State.mutex held
  // ssasr-nx (2026-11-27, the thread batch T1): in the submit ring, the item is a draw (the render ring's wake batch);
  // in the padding after 'locked' (an item stays 48 bytes).
  bool submit_draw = false;
  // pgr4-nx (2026-12-08, A/B 519): the lines from prefetch[1] the item reads (a capture's delta), 0: not known; in the
  // padding too (an item stays 48 bytes).
  uint16_t prefetch1_lines = 0;
  const void *prefetch[2] = {};  // banjo-nx (2026-10-20, from sa2-nx, banjo_renut_prefetch_next): fetched while the item before runs
  // ssasr-nx (2026-11-26, batch 4 #1): a plain item instead (QueuePrefetchedPlain: the game's draws): a function and
  // its argument, no std::function to build, move into the ring, call through its invoker and destroy.
  void (*plain)(void *) = nullptr;
  void *arg = nullptr;
};

// pgr4-nx (2026-12-08): see PrefetchItem.
// Off by default: console e46 +0.2 % a draw (74 cycles), no gain (deltas average ~295 bytes: the six lines covered most).
REXCVAR_DEFINE_BOOL(renut_ring_prefetch_whole_delta, false, "Renut",
                    "Renut's renderer: the render thread prefetches the next draw's whole capture delta (its length "
                    "given with the item, 24 lines at most), not its first six lines. Prefetches only. In-run A/B 519 "
                    "(off by default: no gain on the console)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
[[gnu::always_inline]] inline bool WholeDeltaPrefetchOn() {
  static const bool on = REXCVAR_GET(renut_ring_prefetch_whole_delta);
  return on && banjo::renut_gpu::g_ab_off_plain != 519;
}
// pgr4-nx (2026-12-09, renut_ring_run_delta_lines, A/B 584): see RunRingDraws. Off by default (2026-12-10): no gain in
// two balanced A/Bs (e124 -0.10 %, se 0.09 %; e132 +0.01 %, se 0.08 %).
REXCVAR_DEFINE_BOOL(renut_ring_run_delta_lines, false, "Renut",
                    "Renut's renderer, with renut_ring_draw_runs: a run keeps each draw's delta length, and the next "
                    "draw's whole delta (24 lines at most) is prefetched a draw ahead, not its first four lines; a "
                    "run's first draw and single items get their lines past six too (519's loop). Prefetches only. "
                    "In-run A/B 584")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
[[gnu::always_inline]] inline bool RunDeltaLinesOn() {
  static const bool on = REXCVAR_GET(renut_ring_run_delta_lines);
  return on && banjo::renut_gpu::g_ab_off_plain != 584;
}
// pgr3-nx (2026-12-02, the per-draw batch's #144; on this base 2026-12-14): the next draw's capture and delta lines asked for
// into the L2 cache, not the L1: ten lines at once fill the A57's six L1 fill buffers, so the draw at hand waits behind them,
// and the L1 has turned over by the time they are read. PGR3's console: -1.5 % render thread (11 of 11 windows).
REXCVAR_DEFINE_BOOL(pgr3_ring_prefetch_l2, true, "PGR3/Renderer",
                    "Renut's render thread asks for the next queued draw's lines into the L2 cache, not the L1. Prefetches only. "
                    "In-run A/B 430")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
[[gnu::always_inline]] inline bool RingPrefetchL2On() {  // (the render thread's alone)
  return ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsPgr3RingL2, [] {
    static const bool on = REXCVAR_GET(pgr3_ring_prefetch_l2);
    return on && banjo::renut_gpu::g_ab_off_plain != 430;
  });
}
inline void PrefetchNextL2(const void *capture, const void *delta, uint32_t delta_lines) {
  if (const auto *a = static_cast<const char *>(capture)) {
    __builtin_prefetch(a, 0, 2);
    __builtin_prefetch(a + 64, 0, 2);
    __builtin_prefetch(a + 128, 0, 2);
  }
  if (const auto *b = static_cast<const char *>(delta))
    for (uint32_t line = 0; line < delta_lines; ++line)
      __builtin_prefetch(b + 64 * line, 0, 2);
}
// Port 1283 (2026-12-27, memory round): a Begin*Vertices draw's capture is a whole device narrowed to the ranges a draw reads (40 a
// frame in Katamari's hub, 59 in its demos, 60-100 in PGR4's race). Its look-ahead asked for the image's lines 0-5, which such a copy
// never writes and no draw reads (kDeltaUnreadEnd = 0x480), and the draw then waited for memory at each line it does read (console
// samples: ~200-300 cycles at each of ~12 loads). These are those lines: the fields' own offsets, so another game's d3d.h moves them too.
// Hints only: no value is read here. Console (Katamari's hub, 45 pairs of 4 s): all threads -0.116 +- 0.018 ms a frame (-0.6 %).
REXCVAR_DEFINE_BOOL(renut_ring_narrow_lines, true, "Renut",
                    "Renut's renderer: the look-ahead for a narrowed capture (a Begin*Vertices draw) asks for the state lines the "
                    "draw reads, not for the first lines of its device image, which it does not hold. Prefetches only. In-run A/B 1012")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1652: the key latched by Start, as the pushes' other switches (it was behind a static's guard, in a function of its own).
bool g_ring_narrow_lines = false;
template <size_t... I>
[[gnu::always_inline]] inline void PrefetchAt(const char *image, const uint32_t (&at)[sizeof...(I)], std::index_sequence<I...>) {
  // (Port 1659: the word of eight bytes each is in: the same line, as an image is a new[]'s, and an offset the instruction itself holds.)
  (__builtin_prefetch(image + (at[I] & ~7u), 0, 2), ...);  // into the L2 (as renut's pgr3_ring_prefetch_l2: more lines than the L1's six fill buffers)
}
[[gnu::always_inline]] inline void PrefetchNarrowedLines(const char *image) {
  constexpr uint32_t kC = uint32_t(offsetof(d3d::Device, m_Constants));
  constexpr uint32_t kAt[] = {
      kC, kC + uint32_t(offsetof(d3d::Constants, VertexShaderF)), kC + uint32_t(offsetof(d3d::Constants, PixelShaderF)),  // textures 0-1, c0-c3
      kC + uint32_t(offsetof(d3d::Constants, VertexShaderI)), kC + uint32_t(offsetof(d3d::Constants, VertexShaderI)) + 64,
      kC + uint32_t(offsetof(d3d::Constants, VertexShaderI)) + 124,  // the loop constants, both stages' 128 bytes
      uint32_t(offsetof(d3d::Device, m_DestinationPacket)) + 8, uint32_t(offsetof(d3d::Device, m_WindowPacket)) + 8,
      uint32_t(offsetof(d3d::Device, m_ValuesPacket)) + 60, uint32_t(offsetof(d3d::Device, m_ControlPacket)) + 20,
      d3d::kDeviceOffsetVtxCntl,  // the word ComputeViewport reads (render/draw.h kField29C0)
      d3d::kDeviceOffsetVertexDeclaration, d3d::kDeviceOffsetRenderTargets, d3d::kDeviceOffsetPixelShader};
  static_assert(d3d::kDeviceOffsetVertexShader == d3d::kDeviceOffsetPixelShader + 4);
  static_assert(kAt[std::size(kAt) - 1] + 8 <= d3d::kDeviceSnapshotSize);
  PrefetchAt(image, kAt, std::make_index_sequence<std::size(kAt)>{});  // (port 1652: one after another, no loop over a table in memory)
}
[[gnu::noinline]] inline void PrefetchNarrowedImage(const char *image) { PrefetchNarrowedLines(image); }
// The look-ahead of one draw's capture and image; false: not a narrowed one (or off), as before.
[[gnu::always_inline]] inline bool PrefetchNarrowed(const void *capture, const void *image, uint32_t lines) {
  if (lines != kNarrowedImageLines || !image || !RingNarrowLinesOn()) [[likely]]
    return false;
  if (const auto *a = static_cast<const char *>(capture)) {
    __builtin_prefetch(a, 0, 2);
    __builtin_prefetch(a + 64, 0, 2);
    __builtin_prefetch(a + 128, 0, 2);
  }
  PrefetchNarrowedImage(static_cast<const char *>(image));
  return true;
}
// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_prefetch_next): the next item's data into the cache (its first lines).
// Port 1417 (host code round, 2026-12-27): the way into the L1 (pgr3_ring_prefetch_l2 off, A/B 430) out of line.
[[gnu::cold, gnu::noinline]] void PrefetchItemL1(const Item &item);
// Port 1652 (host code round 2, 2026-12-27): 'prefetch1_lines' of a plain item that brings its function's arguments along in 'prefetch' (PushWords: a
// fence's completion, a callback's marker, a frame): no addresses. (A delta has as many lines only at 4 MB.)
constexpr uint16_t kItemWords = 0xFFFE;
inline void PrefetchItem(const Item &item) {
  // Port 1651: what a plain item is called with: a run's first line, from the drawing thread's core (RunRingDraws waited for it before it
  // could ask for anything else); a draw's own capture, which is prefetch[0] as well.
  __builtin_prefetch(item.arg);
  if (item.prefetch1_lines == kItemWords) [[unlikely]]
    return;
  if (PrefetchNarrowed(item.prefetch[0], item.prefetch[1], item.prefetch1_lines))  // renut_ring_narrow_lines
    return;
  if (RingPrefetchL2On()) [[likely]]  // pgr3-nx (A/B 430)
    PrefetchNextL2(item.prefetch[0], item.prefetch[1], 6);
  else
    PrefetchItemL1(item);
}
void PrefetchItemL1(const Item &item) {
  if (const auto *a = static_cast<const char *>(item.prefetch[0])) {
    __builtin_prefetch(a);
    __builtin_prefetch(a + 64);
    // sasrt-nx (2026-11-12, batch C/D, item C8; port 93): prefetch[0] is a draw's capture (QueuePrefetched's only
    // caller, QueueCapture): its call's second line (with its binding) and its stack headers' count (blur-nx's, port 76),
    // which the lambda reads first. (sasrt-nx's +320 and +384, its recorded surfaces' headers, are the stack headers'
    // own here, read only when the count is not 0: not fetched.)
    __builtin_prefetch(a + 128);  // (and the stack headers' count: on this line since loads batch L122, not at +256)
  }
  if (const auto *b = static_cast<const char *>(item.prefetch[1])) {
    __builtin_prefetch(b);
    __builtin_prefetch(b + 64);
    __builtin_prefetch(b + 128);
    __builtin_prefetch(b + 192);
    // sasrt-nx (2026-11-20, sasrt_rt2_ring_prefetch; the second render-thread round's #30): a narrowed delta averages
    // ~360 bytes in Sonic Transformed's 4-player race (6-7 lines): two lines more.
    if (sasrt::gpu_round::On(sasrt::gpu_round::kRt2RingPrefetch)) {
      __builtin_prefetch(b + 256);
      __builtin_prefetch(b + 320);
    }
    // pgr4-nx (2026-12-08, the 16.5 ms goal; renut_ring_prefetch_whole_delta, A/B 519): the rest of a delta the pusher
    // gave the length of (24 lines at most). A/B 518 found the captures' reads cold: with the game thread ~0.6 frame
    // ahead a capture is out of the L2 when read, and capping its lead (-3.2 % a draw) cost the game thread its waits;
    // the first six lines were asked for, a delta's chunks and constant groups run past them.
    if (item.prefetch1_lines > 6 && item.prefetch1_lines != kNarrowedImageLines &&
        (WholeDeltaPrefetchOn() || RunDeltaLinesOn())) {  // (or A/B 584)
      const uint32_t lines = item.prefetch1_lines < 24 ? item.prefetch1_lines : 24u;
      for (uint32_t line = 6; line < lines; ++line)
        __builtin_prefetch(b + 64 * line);
    }
  }
}

std::mutex g_mutex;
std::condition_variable g_work_cv;  // work queued, or stopping
// banjo-nx (banjo_renut_queue_notify_idle): the render thread is in g_work_cv.wait (under g_mutex). A push notifies only
// then: on the Switch every notify is a kernel call, about 1,500 a frame from the game threads, most of them while the
// render thread is busy and not waiting. The render thread reads the queue under g_mutex before it sleeps, so a push
// it has not seen is never missed.
bool g_render_waiting = false;
std::condition_variable g_done_cv;  // work done: frames, fences, drains; or stopped
// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_done_notify_waiters): threads in g_done_cv's waits (under g_mutex). A done signal goes
// only when there is one: a waiter checks its condition under g_mutex before it counts itself and sleeps, and the
// state it waits for changes under g_mutex too, so no signal it needs is skipped.
// blur-nx (2026-11-17, the Renut audit's #12): atomics (sequentially consistent), so the ring's batch end can count
// its items and read the waiters without g_mutex (blur_renut_done_lockfree, RunRing); every other access is still
// under g_mutex as before.
// Port 1659 (host code round 2, 2026-12-27): with them on one line of their own what a completed fence looks at and counts (WriteFence, FenceStraight:
// some eight times a frame, each a few lines apart in memory before); the names below are the ones the code always used.
struct alignas(64) FenceLine {
  std::atomic<uint64_t> fences_done{0}, callbacks_run{0}, reads_wanted{0}, reads_done{0};
  std::atomic<uint32_t> fences_waiting{0};
  std::atomic<int> done_waiters{0}, work_waiters{0};
  std::atomic<int8_t> waits_exports{0};  // banjo_fence_waits_exports, latched (CompleteFence)
  std::atomic<int8_t> notify_waiters{0};  // port 1888: banjo_renut_done_notify_waiters, latched (a static's guard and value: two more lines a fence)
};
static_assert(sizeof(FenceLine) == 64);
constinit FenceLine g_fence_line;
constexpr std::atomic<int> &g_done_waiters = g_fence_line.done_waiters;
// Port 1659 (in-run A/B 1159): of those in g_done_cv the ones an item or a fence can satisfy (Drain, WaitForFenceProgress). The Swap's wait for a
// frame is not among them: while the render thread is the slower one, every fence of the frame it still draws woke the game's thread, which took
// g_mutex, found its frame not done and slept again: a signal here and a wake, a lock and a sleep there, for nothing. A waiter counts itself
// here as in g_done_waiters, before it tests its condition; what can end a frame's wait (FrameDone, DeferredReadsDone, a stop) signals as before.
constexpr std::atomic<int> &g_work_waiters = g_fence_line.work_waiters;
[[gnu::always_inline]] inline bool WorkWaiters() {
  return (banjo::renut_gpu::g_ab_off_plain == 1159 ? g_done_waiters : g_work_waiters).load(std::memory_order_seq_cst) > 0;
}
bool DoneNotifyAll() {
  return !::rex::LatchedFlag(g_fence_line.notify_waiters, [] { return bool(REXCVAR_GET(banjo_renut_done_notify_waiters)); });
}
// blur-nx (2026-11-17, the Renut audit's #11, blur_renut_render_address_wait; the Switch): the ring's sleep on an
// address instead of g_work_cv. The render thread reads g_wake_word, looks at the ring once more and sleeps while the
// word is unchanged (svcWaitForAddress); a push that publishes, then reads g_waiting true, adds to the word and wakes
// the address (svcSignalToAddress): no g_mutex on either side, and the woken thread does not take a mutex first (a
// condition variable's wake on Horizon hands it the mutex). Either the push's add comes before the render thread's read
// of the word (then its look at the ring, after that read, sees the item) or after it (then the wait sees the word
// changed, or is woken). g_stop_flag: g_stopping for the sleeper, which holds no g_mutex.
std::atomic<uint32_t> g_wake_word{0};
std::atomic<bool> g_stop_flag{false};
// blur-nx (2026-11-17, audit #11): blur_renut_render_address_wait (the Switch only).
bool AddressWakeOn() {
#if defined(__SWITCH__)
  static const bool on = REXCVAR_GET(blur_renut_render_address_wait);
  return on;
#else
  return false;
#endif
}
// A push's wake of the sleeping render thread (g_waiting read true): the address, or g_work_cv (taking g_mutex first,
// so the notify cannot come between the render thread's last look and its wait; Locked: the caller holds g_mutex).
void WakeRenderAddress() {
#if defined(__SWITCH__)
  g_wake_word.fetch_add(1, std::memory_order_seq_cst);
  RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t *>(&g_wake_word), 1);
#endif
}
// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_wake_batch): the draws queued before a sleeping render thread is woken (1: each).
size_t WakeBatch() {
  static const size_t n = size_t(std::max(1, int(REXCVAR_GET(banjo_renut_wake_batch))));
  return n;
}
std::vector<Item> g_queue;

// dishonored-nx (sa2-nx's of 2026-10-28, dishonored_renut_lockfree_queue; port 105): the queue as a bounded ring of
// kRingSlots items (D. Vyukov's bounded MPMC queue, with the render thread its one consumer). A push claims the next
// position with a compare-and-swap, moves its item into the slot and publishes it by the slot's sequence (release); the
// render thread takes the positions in order (acquire), runs each item in its slot and gives the slot back for the push
// kRingSlots positions later. The order is the order of the claims, as it was the order of the lock. sa2-nx's 2P console
// profile had the queue's mutex and vector at 1.4 % of the game thread and its share of the locks (2.5 %) besides, with
// the render thread on the same lock's cache line at every batch. A full ring (kRingSlots items queued, more than the
// game thread can be ahead by with one frame queued) makes a pusher wait for the render thread; the render thread itself
// runs its own item at once instead (logged: never expected).
// Latched by Start before the thread is made and before g_started's release, which every Push reads first (acquire): a
// plain load per push.
// ssasr-nx (2026-11-27, batch 5 N17): the three latched words every push reads on a cache line of their own (the console's
// 5C profile: 54 samples, 1.1 % of the game thread, on the load of g_notify_idle after the publish; its line held
// video.cpp's .data too).
struct alignas(64) PushConfig {
  bool lockfree = false;
  bool notify_idle = true;
  bool submit = false;  // ssasr-nx (2026-11-27, the thread batch T1): the submit ring takes the pushes (Start latches it)
  // Port 1413: PublishRingSlot's two switches of host50, fixed for the run, on this line (four loads from two others).
  bool store_barrier = false;  // N20
  bool batch_look = false;     // N4, with notify_idle
  size_t wake_batch = 16;
};
PushConfig g_push_config;
bool &g_lockfree = g_push_config.lockfree;
bool LockfreeOn() {
  return g_lockfree;
}
// The same for the two PushRing reads at every push: QueueNotifyIdleOn and WakeBatch, latched by Start.
bool &g_notify_idle = g_push_config.notify_idle;
size_t &g_wake_batch = g_push_config.wake_batch;
// sa2-nx (2026-10-28, the console's first run of the ring): with 32,768 slots (2 MB) every push's slot was a line from
// memory (a slot came round again nine frames later, long out of the caches): 30 of PushRing's 86 samples were the load
// of its sequence. A push now prefetches the slot kRingAhead positions on for writing, a few draws before it needs it,
// and the ring is 16,384 slots (1 MB): still more than two frames of the two-player race's items (about 3,500 a frame),
// so that a pusher never waits on a full ring while it may hold a lock the render thread's item needs.
// ssasr-nx (2026-11-27, loads batch L94): 8,192 one-line slots (512 KB; it was 16,384 of two lines, 2 MB, the size of
// the cores' shared L2, a slot coming round again eight frames later, long gone from it): still more than three frames
// of this race's items (~2,400 a frame at its start).
constexpr uint64_t kRingSlots = uint64_t(1) << 14;  // renut-ultimate: the base's 16,384 kept (ssasr-nx's L94 took it to 8,192: a game with more items a frame than its race fills it sooner)
constexpr uint64_t kRingAhead = 8;
// ssasr-nx (2026-11-27, batch 5 N20): the publish as dmb ishst and a plain store (AArch64 only; elsewhere the release).
#if defined(__aarch64__)
constexpr bool kStoreBarrierPublish = true;
#else
constexpr bool kStoreBarrierPublish = false;
#endif
struct alignas(64) RingSlot {
  std::atomic<uint64_t> seq{0};
  Item item;
  std::atomic<uint32_t> run{0};  // port 1651: the number of the draw run last opened at this slot (OpenRingRun), for who closes it by its place
};
static_assert(sizeof(RingSlot) == 64, "a ring slot is one cache line (L123)");
RingSlot *g_ring = nullptr;                      // made by Start, before the thread runs
// ssasr-nx (2026-11-27, batch 5 N4): with the pushers' first position whose draw may need a wake (PushRingWith) on the
// same line, which only the pushers write (a thread_local was a call at every push on the Switch: __aarch64_read_tp).
// Any pusher's look holds for every position (it is about the render thread's state), so one word serves them all.
struct alignas(64) EnqueueLine {
  std::atomic<uint64_t> pos{0};
  std::atomic<uint64_t> next_wake_check{0};
};
EnqueueLine g_enqueue_line;
std::atomic<uint64_t> &g_enqueue = g_enqueue_line.pos;  // the next position a push claims (the items queued)
alignas(64) std::atomic<uint64_t> g_dequeue{0};  // the next position the render thread takes (its own)
// ssasr-nx (2026-11-27, batch 5 N7): g_waiting on a cache line of its own. The render thread writes it at every sleep
// and wake; the linker had put it on the line of g_started and g_accepting, which every push reads.
struct alignas(64) WaitingLine {
  std::atomic<bool> flag{false};
};
WaitingLine g_waiting_line;
std::atomic<bool> &g_waiting = g_waiting_line.flag;  // the render thread is going to sleep, or asleep, in g_work_cv
// Port 1177 (mf2_nx, MasaGratoR, 2026-12-26; renut_wake_once): see wake_once.h. After a read of g_waiting that said it sleeps.
std::atomic<uint64_t> g_wakes_spared{0};
bool WakeOnceOn() {
  static std::atomic<int8_t> latched{0};
  return ::rex::LatchedFlag(latched, [] { return bool(REXCVAR_GET(renut_wake_once)); }) &&
         banjo::renut_gpu::g_ab_off_plain != 1005;
}
bool TakeRenderWake() {
  if (TakeWake(g_waiting, WakeOnceOn()))
    return true;
  g_wakes_spared.fetch_add(1, std::memory_order_relaxed);
  return false;
}
std::atomic<bool> g_accepting{false};            // started and not stopping: pushes go to the ring
// The slot at 'pos' holds a published item.
inline bool RingReady(uint64_t pos) {
  return g_ring[pos & (kRingSlots - 1)].seq.load(std::memory_order_acquire) == pos + 1;
}
// pgr4-nx (2026-12-05, 's 24 h render-thread task; A/B 249): the next slot's readiness for PrefetchItem only,
// read relaxed. The acquire (an LDAR on the A57) held every later load until that slot's line came over from the game
// thread's core, which had just written it: the current item's draw waited on the next one's slot, 1.3 % of the render
// thread's console samples (batch 5) on that one load. A stale answer only prefetches the wrong lines (nothing reads
// them); the test before an item runs (RingReady) stays an acquire, and finds the line here by then.
inline bool RingReadyHint(uint64_t pos) {
  if (banjo::renut_gpu::g_ab_off_plain == 249) [[unlikely]]  // A/B 249: the acquire, as before
    return RingReady(pos);
  return g_ring[pos & (kRingSlots - 1)].seq.load(std::memory_order_relaxed) == pos + 1;
}
// The same as the sleeping side's last look: sequentially consistent, so that it is ordered after its store of
// g_waiting (an ldar after an stlr on AArch64, which needs no barrier between them; a push publishes the same way).
inline bool RingReadySc(uint64_t pos) {
  return g_ring[pos & (kRingSlots - 1)].seq.load(std::memory_order_seq_cst) == pos + 1;
}

// ---------------------------------------------------------------------------
// pgr4-nx (2026-12-08, the 16.5 ms goal; renut_ring_draw_runs, A/B 530): the drawing thread's plain draws in runs of up to
// kRingRunDraws in one render ring slot, the render thread running them as one item. Each item cost the render thread
// its slot's line from the game thread's core, its readiness tests, the next slot's prefetch and its sequence's store
// (RunRing ~3.5 % of the render thread in run e54, its hottest lines on those), and the game thread a claim and a publish
// each. A run's slot is claimed at its first draw (its place in the order is that draw's), and the draws go into a run
// buffer beside the ring (one per slot), each counted into the run's state word by a compare-and-swap. A run is closed
// by one compare-and-swap, and whoever closes it publishes its slot: the drawing thread when it is full or before any
// other push of its own; any other thread before it pushes (so that nothing it pushes is overtaken by a later draw of
// the run); the render thread as soon as it has caught up with it (it never waits on an open run). A draw whose count
// lost to a close goes into a new run. The same items in the same order.
// ---------------------------------------------------------------------------
REXCVAR_DEFINE_BOOL(renut_ring_draw_runs, true, "Renut",
                    "Renut's renderer: the drawing thread's draws go to the render ring in runs of up to six a slot, "
                    "run as one item by the render thread (claimed at the run's first draw: the same order). In-run "
                    "A/B 530")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr4-nx (2026-12-08, renut_ring_draw_runs_12, A/B 531): up to 12 a run (four lines), 6 in A/B 531's off half.
REXCVAR_DEFINE_BOOL(renut_ring_draw_runs_12, true, "Renut",
                    "Renut's renderer, with renut_ring_draw_runs: runs of up to twelve draws, not six. In-run A/B 531")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr uint32_t kRingRunDraws = 12;
// pgr4-nx (2026-12-10, the game thread's host code): the key read once into a plain flag (-1: not read yet), not a
// static with a guard: RingRunAppend asks at every draw, and the guard's load is an acquire.
inline int8_t g_ring_runs_12 = -1;
inline uint32_t RingRunLimit() {
  int8_t twelve = g_ring_runs_12;
  if (twelve < 0) [[unlikely]]
    twelve = g_ring_runs_12 = REXCVAR_GET(renut_ring_draw_runs_12) ? 1 : 0;
  return twelve && banjo::renut_gpu::g_ab_off_plain != 531 ? 12u : 6u;
}
constexpr uint64_t kRunClosed = 1u << 7, kRunCount = 0x7Fu;
constexpr uint32_t kWrittenAll = UINT32_MAX;  // port 1654: a run whose draws are counted with release, as before
struct alignas(64) RingDrawRun {
  std::atomic<uint64_t> state{0};  // (position + 1) << 8 | closed (bit 7) | the draws counted (bits 0-6)
  void (*fn)(void *) = nullptr;
  // pgr4-nx (A/B 584): each draw's delta in lines (255 at most), 0: not a delta. Port 1651: in front of the draws, on the line of
  // every run's first two (it was behind them, on the fourth line, which a run of three draws wrote and read for these alone).
  uint8_t lines[kRingRunDraws] = {};
  // Port 1654 (host code round 2, 2026-12-27; A/B 1153): the draws written so far, their captures with them: stored with release before the draw is
  // counted in 'state', whose exchange orders nothing then (RingRunState's 'apart'). Who closes the run of another thread waits for it (CloseRingRun).
  std::atomic<uint32_t> written{0};
  struct {
    void *arg;
    const void *prefetch1;
  } draw[kRingRunDraws] = {};  // (two on the first line, four each on the second and third, two on the fourth)
};
static_assert(sizeof(RingDrawRun) == 256 && offsetof(RingDrawRun, draw) == 32, "a ring draw run is four lines");
RingDrawRun *g_ring_runs = nullptr;          // as many as ring slots (made by Start with the ring), or null: off
// Port 1651 (host code round 2, 2026-12-27; prefetches: A/B 1151): the runs' own numbers, counted as they are opened, not their slots'. A slot comes
// round after 16,384 items and its run's four lines with it, 4 MB in all: every run was four lines from memory, asked for by the
// very stores that filled them, and each draw's counting exchange waits until those before it are through. Which slot the next
// run has nobody knows (clears, resolves and fences lie between); its number is known, so its lines are asked for a run ahead.
std::atomic<uint32_t> g_ring_run_next{0};
std::atomic<uint64_t> g_open_run{0};         // the drawing thread's open run's position + 1, 0: none
// pgr3-nx (2026-12-14): the drawing thread, the first to push a plain draw, until another has pushed renut_ring_run_owner_turns draws with none
// of its own among them: then that one is. It was the first for good: PGR3's first 22 seconds are drawn by a thread that ends
// (one draw a frame), so its race's 3,400 draws a frame never went into a run (the 10 s line: "0 runs of 0 draws"). Its key
// (ThreadKey: 64 bytes aligned at least) with the number of its state below in the low bits: each owner its own state, so one that
// comes back as it is replaced shares no plain word with the next.
// (Port 1637: on the line of the push's word, which every draw reads, too.)
constexpr std::atomic<uintptr_t> &g_ring_run_owner = g_push_look.run_owner;
struct alignas(64) RingRunState {
  // Port 1413 (host code round, 2026-12-27): the run itself and the state it has while nobody else closed it, not the
  // position and the count they were worked out from at every draw.
  RingDrawRun *run = nullptr;   // its open run, null: none
  uint64_t state = 0;           // (position + 1) << 8 | the draws in it
  uint32_t limit = UINT32_MAX;  // the draws it may take, where fewer than every run's (RegisterOpenRun: 1, closed at its first)
  // Port 1296 (renut_ring_run_late_guard), from here on; all set as its thread becomes the drawing thread.
  bool guard = false;                // the key
  bool apart = false;                // port 1654: its open run counts its draws without order, 'written' has it (else that is kWrittenAll)
  uint64_t others = 0;               // the other states (a bit each) that named a run then
  std::atomic<uintptr_t> thread{0};  // the thread whose state this is, for good (0: nobody's yet)
  std::atomic<uint64_t> full{0};     // port 1651: its runs closed full, counted as g_ring_run_closes, by this thread alone (no exclusive pair)
  // 'run' is written by its thread alone, which reads it as it is; the later drawing threads look at it too.
  void Name(RingDrawRun *r, std::memory_order order) { std::atomic_ref<RingDrawRun *>(run).store(r, order); }
  RingDrawRun *Named(std::memory_order order) { return std::atomic_ref<RingDrawRun *>(run).load(order); }
};
static_assert(sizeof(RingRunState) == 64);
constexpr uintptr_t kRunStates = 64;  // (8 in pgr3-nx: a thread stopped in RingRunAppend for eight changes shared its state with a new owner)
RingRunState g_ring_run_states[kRunStates];
// renut-ultimate (audit, 2026-12-15): a key, so that a game this fails can have the first thread for good again (0).
REXCVAR_DEFINE_INT32(renut_ring_run_owner_turns, 2048, "Renut",
                     "Renut's renderer, with renut_ring_draw_runs: after how many draws pushed by other threads, none of the "
                     "drawing thread's among them, the next thread to draw becomes the drawing thread (0: never, the first one "
                     "for good). The same draws in the same order")
    .range(0, 1 << 20)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1296 (2026-12-27): a draw's words go into the open run between a look at the run's state and the exchange that counts them
// (AppendToOpenRun). A drawing thread stopped right there (the game suspends it, or it does not get its core) has its run closed
// by the others' pushes, and the exchange then fails: the draw goes into another run. But its words are written all the same as
// the thread goes on: into the buffer of its old run's slot, whatever is there by then. That is a run of another thread when
// this one has become the drawing thread meanwhile (renut_ring_run_owner_turns draws) and the ring has gone round to that slot
// (kRingSlots items). The draw that stood there was lost, and the late one run twice, its capture given back twice.
// tools/tests/ring_draw_runs_test.py makes it happen with the program's own numbers.
// Now a thread that becomes the drawing thread looks which runs the threads before it still name, and puts none of its own
// into those buffers while they do: a draw that would open one goes into its slot alone. For that each thread that draws keeps
// one state for good, it names a run before it opens it, and a thread that is not the drawing thread any more opens none. The
// draws that go into an open run do nothing new.
REXCVAR_DEFINE_BOOL(renut_ring_run_late_guard, true, "Renut",
                    "Renut's renderer, with renut_ring_draw_runs: port 1296: a drawing thread that was stopped in the middle of "
                    "a draw's push and replaced by another one cannot write that draw into a later run of the other thread "
                    "when it goes on. The same draws in the same order. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
inline uint32_t RunOwnerTurns() {
  static const uint32_t v = [] {
    const int32_t turns = REXCVAR_GET(renut_ring_run_owner_turns);
    return turns > 0 ? uint32_t(turns) : UINT32_MAX;
  }();
  return v;
}
std::atomic<uint32_t> g_ring_run_others{0};  // the draws other threads pushed since the owner's last new run
std::atomic<uint64_t> g_ring_run_turns{0};   // the owner changes so far (the 10 s line's)
// The 10 s line's: runs published, their draws, and who closed them (full, the drawing thread before another push of
// its own, another thread before its push, the render thread having caught up).
// Port 1413: one word each (the runs in the upper 32 bits, their draws below), so one count a run, not three.
std::atomic<uint64_t> g_ring_run_closes[4];  // (port 1651: [0] unused, the runs closed full: RingRunState's 'full')
// pgr4-nx (2026-12-10): a plain flag as RingRunLimit's (asked at every push).
inline int8_t g_ring_draw_runs_on = -1;
inline bool RingDrawRunsOn() {
  int8_t on = g_ring_draw_runs_on;
  if (on < 0) [[unlikely]]
    on = g_ring_draw_runs_on = REXCVAR_GET(renut_ring_draw_runs) ? 1 : 0;
  return on && banjo::renut_gpu::g_ab_off_plain != 530;
}
bool CloseRingRun(uint64_t pos, int who, bool wake);  // below
void DropUsualPush();                                 // port 1413, below
std::once_flag g_start_once;
// bangaio-nx (2026-10-29, v6): set once Start's call_once has run (relaxed: Push then takes g_mutex, under which Start
// set g_running). Push checks it first: std::call_once was a pthread_once call at every queued draw on the game thread
// (0.6 % of it in the v4 console storm).
std::atomic<bool> g_started{false};
std::thread::id g_thread_id;
bool g_running = false;   // the thread takes work
bool g_stopping = false;  // Stop: finish what is queued, then end
uint64_t g_items_queued = 0;
std::atomic<uint64_t> g_items_done{0};  // blur-nx (2026-11-17, audit #12): see g_done_waiters
uint64_t g_frames_queued = 0;
uint64_t g_frames_done = 0;
// Fence completions written, plus callbacks reached. Written under g_mutex; port 563 (fnv-nx): atomic, so FenceProgress
// reads it without the lock.
constexpr std::atomic<uint64_t> &g_fences_done = g_fence_line.fences_done;
uint64_t g_callbacks_reached = 0;
// renut-ultimate (2026-12-18, A/B 702): g_callbacks_reached as stored, for a look without g_mutex (CallbacksReachedSoFar).
std::atomic<uint64_t> g_callbacks_reached_seen{0};
constexpr std::atomic<uint64_t> &g_callbacks_run = g_fence_line.callbacks_run;  // (written under g_mutex, as the next ones; atomic since port 1652: FenceStraight)
// Fence completions waiting for their callbacks, in order.
struct PendingFence {
  u32 completion_va;
  u32 fence;
  uint64_t after_callback;
  uint64_t after_reads = 0;  // pgr3-nx (2026-12-02, #119): the deferred reads it waits for (NoteDeferredReads)
};
std::vector<PendingFence> g_pending_fences;
// pgr3-nx (2026-12-02, #119): the deferred reads handed over and done (under g_mutex).
constexpr std::atomic<uint64_t> &g_reads_wanted = g_fence_line.reads_wanted, &g_reads_done = g_fence_line.reads_done;
constexpr std::atomic<uint32_t> &g_fences_waiting = g_fence_line.fences_waiting;  // port 1652: g_pending_fences' number, for a look without g_mutex
// pgr3-nx (2026-12-14): frames done and callback markers reached that the game hears of once the reads before them are done, in
// order (under g_mutex). The render thread waited for those reads at each frame's end first, and the frame's last kick hands some
// over right before it: 29.5 fps against 29.9 on a grid at 30.
struct PendingMark {
  uint64_t after_reads;
  uint64_t callback;  // the marker's number, or 0: a frame
};
std::deque<PendingMark> g_pending_marks;
void TellMarkLocked(const PendingMark &m) {
  if (m.callback) {
    g_callbacks_reached = std::max(g_callbacks_reached, m.callback);
    g_callbacks_reached_seen.store(g_callbacks_reached, std::memory_order_release);  // (A/B 702)
    g_fences_done.fetch_add(1, std::memory_order_release);  // wakes WaitForFenceProgress: a callback to run
  } else {
    ++g_frames_done;
  }
}
// Now, or after the reads handed over so far; requires g_mutex. Whether it was now (port 1659).
bool MarkLocked(uint64_t callback) {
  if (g_pending_marks.empty() && g_reads_done >= g_reads_wanted) {
    TellMarkLocked({0, callback});
    return true;
  }
  g_pending_marks.push_back({g_reads_wanted, callback});
  return false;
}

// Requires g_mutex.
void WriteFence(u32 completion_va, u32 fence) {
  if (auto *word = GuestPtr<be_u32>(completion_va))
    *word = fence;
  g_fences_done.fetch_add(1, std::memory_order_seq_cst);  // (port 1652: seq_cst, FenceStraight's look at the waiters comes after it)
}

// Render thread only: time spent running work since the last frame ended, and
// when the running item started; of that time, how much it waited (WaitScope).
Clock::duration g_busy{};
Clock::time_point g_item_start{};
Clock::duration g_waited{};
thread_local bool t_render_thread = false;
// Port 1800: the renderer's turn (direct mode), and what a push leaves for whoever has it.
// (Port 1871: its line by a name of its own, and its word beside the drawing side's lock from StartDirect on: held_push.h.)
direct::Turn<Item, &g_turn_words> g_turn;
bool g_direct = false;                    // the mode, latched by Start before g_started
#if defined(__SWITCH__) && defined(__aarch64__)
// ssasr-nx (2026-11-27, the thread batch T1): the calling thread without a TLS call (__aarch64_read_tp is a call at
// every use on the Switch, batch 5 N14): its thread region's address, which the kernel keeps in tpidrro_el0, one per
// thread. The render thread's and the submit worker's, for SubmitRouted.
inline uintptr_t ThreadRegion() {
  uintptr_t tp;
  __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(tp));
  return tp;
}
std::atomic<uintptr_t> g_render_region{0}, g_submit_region{0};
#endif
// Port 1800: this thread, by a number of its own (no call on the Switch).
[[gnu::always_inline]] inline direct::Key ThisThread() { return direct::ThisThreadKey(); }
// This thread does the renderer's work now: the render thread's, or in direct mode the thread whose turn it is.
[[gnu::always_inline]] inline bool Rendering() {
  return g_direct ? g_turn.Mine(ThisThread()) : t_render_thread;
}

// Port 1417 (host code round, 2026-12-27): one lock and one let-go for both kinds of item (each kind had its own pair, with
// its own way out of an exception).
void Execute(Item &item) {
  ::renut::gpu::census::Scope census_scope(::renut::gpu::census::kRunItem);  // blur-nx (2026-11-17)
  std::unique_lock<std::mutex> lock;
  if (item.locked)
    lock = std::unique_lock<std::mutex>(State().mutex);
  if (item.plain)  // ssasr-nx (2026-11-26, batch 4 #1)
    item.plain(item.arg);
  else
    (*item.work)();
}

// dishonored-nx (sa2-nx's of 2026-10-28, dishonored_renut_lockfree_queue; port 105): Run with the ring. The items are
// taken in order as long as they are published, at most kRingRun before the done bookkeeping (Drain's count, the done
// waiters); with none ready the thread says it is going to sleep (g_waiting), looks once more, and sleeps in g_work_cv
// under g_mutex: a push that read g_waiting false after publishing (both sides store, then load, sequentially
// consistent: no store-load reordering) is seen by that last look, and one that read it true takes g_mutex before it
// notifies, so it cannot notify between the look and the wait.
constexpr size_t kRingRun = 256;
// banjo-nx (2026-11-20, render-thread batch, experiment #58): with the ring empty, the render thread looks again for up
// to this many microseconds (a YIELD between looks) before it sleeps: a push in that time is taken without the kernel's
// sleep and wake (svcWaitForAddress / svcSignalToAddress, tens of microseconds each way). 0: sleep at once, as before.
// It spends the render thread's core while it looks; measure it (tools/ab_halves.py) before keeping it.
// pgr4-nx (2026-12-08): the ring's backlog as the render thread starts a run of items: summed, counted, the most
// (written on the render thread, read by the 10 s line: a count may be lost to a reset).
uint64_t g_backlog_sum = 0, g_backlog_runs = 0, g_backlog_max = 0;
std::atomic<uint64_t> g_backlog_waits{0}, g_backlog_wait_us{0};  // A/B 518: the game threads' waits (NoteBacklogWait)
// Port 1417 (host code round, 2026-12-27): RunRing's looks and sleep with no item published at 'pos', apart from the loop
// that runs the items: false when there is still none (a sleep's time was up), 'stopping' then says whether to end.
[[gnu::noinline]] bool RingIdle(const uint64_t pos, const int spin_us, bool &stopping) {
  {
    // pgr4-nx (A/B 530): caught up with the drawing thread's open run: closed and taken now.
    if (g_ring_runs)
      CloseRingRun(pos, 3, false);
    if (spin_us > 0 && !RingReady(pos)) {
      const Clock::time_point until = Clock::now() + std::chrono::microseconds(spin_us);
      while (!RingReady(pos) && Clock::now() < until) {
#if defined(__aarch64__)
        __asm__ volatile("yield");
#endif
      }
    }
    if (!RingReady(pos)) {
      g_waiting.store(true, std::memory_order_seq_cst);
      if (AddressWakeOn()) {
        // blur-nx (2026-11-17, audit #11): the word read before the last look (see g_wake_word). With a wake batch,
        // draws queued without a wake are taken within 2 ms, as with g_work_cv; otherwise a 100 ms net.
        const int64_t slice_ns = WakeBatch() > 1 ? 2'000'000 : 100'000'000;
        // Port 1177: g_waiting set again before every sleep, after the read of the word (wake_once.h): a push that woke
        // this thread has cleared it, and the item it woke it for may be behind one still being filled.
        SleepOnWord(
            g_waiting, g_wake_word,
            [pos] {
              if (g_ring_runs)
                CloseRingRun(pos, 3, false);  // pgr4-nx (A/B 530): a run opened since the last look
              return RingReadySc(pos) || g_stop_flag.load(std::memory_order_acquire);
            },
            [slice_ns](uint32_t word) {
#if defined(__SWITCH__)
              RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t *>(&g_wake_word), word, slice_ns);
#else
              (void)word;
              (void)slice_ns;
#endif
            });
        stopping = g_stop_flag.load(std::memory_order_acquire);
      } else if (!RingReadySc(pos)) {
        std::unique_lock lock(g_mutex);
        g_render_waiting = true;
        const bool slices = WakeBatch() > 1 || g_ring_runs;
        SleepOnCondition(  // port 1177: g_waiting set again before every wait, as above
            g_waiting, [pos] { return RingReadySc(pos) || g_stopping; },
            [&lock, slices, pos] {
              if (!slices) {
                g_work_cv.wait(lock);
                return;
              }
              // banjo-nx (from sa2-nx) (banjo_renut_wake_batch): draws queued without a wake are taken within 2 ms at the latest.
              // pgr4-nx (A/B 530): and a run opened since the last look closed (no wake: its sequence alone).
              g_work_cv.wait_for(lock, std::chrono::milliseconds(2));
              if (g_ring_runs)
                CloseRingRun(pos, 3, false);
            });
        g_render_waiting = false;
        stopping = g_stopping;
      }
      g_waiting.store(false, std::memory_order_relaxed);
      return RingReady(pos);
    }
  }
  return true;
}
// Port 1417: RunRing's count of the items done, the way the keys ask for when it is not the lock-free one, and the wake of
// whoever waits for them.
[[gnu::noinline]] void RingDoneOther(size_t n, bool counted) {
  bool wake = counted;
  if (counted) {
    std::lock_guard lock(g_mutex);
  } else {
    std::lock_guard lock(g_mutex);
    g_items_done += n;
    wake = g_done_waiters > 0 || DoneNotifyAll();
  }
  if (wake)
    g_done_cv.notify_all();
}
[[gnu::noinline]] void RunRing() {
  // (Port 1417: every key once, before the loop: the last two were looked at behind a guard at each run of items.)
  const bool batch_clock = REXCVAR_GET(banjo_renut_batch_clock);
  const bool prefetch = REXCVAR_GET(banjo_renut_prefetch_next);
  const int spin_us = REXCVAR_GET(banjo_renut_ring_spin_us);
  const bool hold_on = REXCVAR_GET(renut_render_hold_state_lock);
  const bool lockfree = REXCVAR_GET(blur_renut_done_lockfree) && !DoneNotifyAll();
  // (A key looked at in the loop: the compiler otherwise makes the whole loop twice, once for each value.)
  const auto in_loop = [](bool key) {
#if defined(__GNUC__)
    __asm__ __volatile__("" : "+r"(key));
#endif
    return key;
  };
  uint64_t pos = g_dequeue.load(std::memory_order_relaxed);
  cold_start::SetLoopFrame(__builtin_frame_address(0));  // port 1562
  Clock::time_point ran_until = Clock::now();
  for (;;) {
    if (!RingReady(pos)) {
      bool stopping = false;
      if (!RingIdle(pos, spin_us, stopping)) {
        if (stopping)
          break;
        continue;
      }
    }
    const Clock::time_point start = Clock::now();
    // Port 1562: with the ring empty for a millisecond this thread's lines are gone from the L2 (cold_start_rule.h).
    cold_start::AfterWait(std::chrono::duration_cast<std::chrono::nanoseconds>(start - ran_until).count());
    if (batch_clock)
      g_item_start = start;
    // pgr4-nx (2026-12-08): the items queued ahead of the render thread as a run starts (LateInputReport's line).
    {
      const uint64_t ahead = g_enqueue.load(std::memory_order_relaxed) - pos;
      g_backlog_sum += ahead;
      ++g_backlog_runs;
      g_backlog_max = std::max(g_backlog_max, ahead);
    }
    size_t n = 0;
    Clock::time_point item_start = start;
    // pgr4-nx (2026-12-05, 's 24 h render-thread task; renut_render_hold_state_lock, A/B 250): State.mutex
    // kept from one locked plain item (a queued draw, clear or resolve) to the next when the next is already published
    // and is one too, at most kHoldItems in a row: each item took and let go of it (mutexLock / mutexUnlock, their
    // barriers between two draws' loads: ~1.5 % of the render thread in the batch 5 console profile). banjo-nx's try of
    // a hold across items (2026-10-19, proposal 19) hung at the first loading screen: it held the lock while it waited
    // for the next item, which a game thread's hook, waiting on the lock, was to queue. This one lets go before any
    // wait (the next item is published, or the lock goes), and before any other item (an unlocked item takes the lock
    // itself); a thread that wants the lock waits at most kHoldItems items.
    constexpr uint32_t kHoldItems = 8;
    std::unique_lock<std::mutex> held;
    uint32_t held_items = 0;
    do {
      RingSlot &slot = g_ring[pos & (kRingSlots - 1)];
      const bool ahead = in_loop(prefetch);
      if (ahead && RingReadyHint(pos + 1))
        PrefetchItem(g_ring[(pos + 1) & (kRingSlots - 1)].item);
      // pgr4-nx (2026-12-05, A/B 249): the slot after the next asked for now, so that the next item's test finds it
      // here (the item's draw is microseconds; the game thread has long published it while the render thread is behind).
      if (ahead && banjo::renut_gpu::g_ab_off_plain != 249)
        __builtin_prefetch(&g_ring[(pos + 2) & (kRingSlots - 1)]);
      if (!in_loop(batch_clock)) [[unlikely]]
        g_item_start = item_start;
      if (held.owns_lock()) {  // A/B 250: the lock kept from the item before (this one is a locked plain item)
        ::renut::gpu::census::Scope census_scope(::renut::gpu::census::kRunItem);
        slot.item.plain(slot.item.arg);
        ++held_items;
      } else {
        Execute(slot.item);
      }
      slot.item.prefetch1_lines = 0;  // pgr4-nx (A/B 519): not left for the slot's next item
      if (slot.item.plain)  // ssasr-nx (2026-11-26, batch 4 #1): nothing to destroy
        slot.item.plain = nullptr;
      else
        slot.item.work = nullptr;  // the closure's captures go now, as the batch's cleared vector freed them
      slot.seq.store(pos + kRingSlots, std::memory_order_release);
      ++pos;
      g_dequeue.store(pos, std::memory_order_relaxed);
      ++n;
      if (!in_loop(batch_clock)) [[unlikely]] {
        const Clock::time_point end = Clock::now();
        g_busy += end - item_start;
        item_start = end;
      }
      // A/B 250: keep the lock (or take it now, before the next item, which then runs under it) only for a published
      // locked plain item next, within the run and the hold's limit; else let it go.
      if (in_loop(hold_on) && banjo::renut_gpu::g_ab_off_plain != 250 && n < kRingRun && held_items < kHoldItems &&
          RingReady(pos)) {
        const Item &next = g_ring[pos & (kRingSlots - 1)].item;
        if (next.plain && next.locked) {
          if (!held.owns_lock()) {
            held = std::unique_lock<std::mutex>(State().mutex);
            held_items = 0;
          }
          continue;  // (the while's test: RingReady(pos), true)
        }
      }
      if (held.owns_lock())
        held.unlock();
      held_items = 0;
    } while (n < kRingRun && RingReady(pos));
    if (held.owns_lock())  // (never: the loop lets it go before a test that can end it)
      held.unlock();
    ran_until = item_start;
    if (batch_clock) {
      ran_until = Clock::now();
      g_busy += ran_until - start;
    }
    // blur-nx (2026-11-17, the Renut audit's #12, blur_renut_done_lockfree): the count added and the waiters read
    // without g_mutex (both sequentially consistent). A waiter counts itself under g_mutex before it tests its
    // condition: either this load sees it (and the wake takes g_mutex once, so the waiter is asleep in g_done_cv or
    // has not yet tested), or its test comes after this add and sees the new count.
    if (lockfree) [[likely]] {
      g_items_done.fetch_add(n, std::memory_order_seq_cst);
      if (WorkWaiters())  // (port 1659: a frame's wait does not ask for items)
        RingDoneOther(n, true);
    } else {
      RingDoneOther(n, false);
    }
  }
  {
    std::lock_guard lock(g_mutex);
    g_running = false;
  }
  g_accepting.store(false, std::memory_order_seq_cst);
  DropUsualPush();  // port 1413
  g_done_cv.notify_all();
}

// The queue under g_mutex (dishonored_renut_lockfree_queue off). Port 1417: a function of its own, cold (no run with the
// defaults takes it).
[[gnu::cold, gnu::noinline]] void RunQueue() {
  std::vector<Item> batch;
  for (;;) {
    {
      std::unique_lock lock(g_mutex);
      g_render_waiting = true;
      if (WakeBatch() > 1) {
        // banjo-nx (from sa2-nx) (banjo_renut_wake_batch): draws queued without a wake are taken within 2 ms at the latest.
        while (g_queue.empty() && !g_stopping)
          g_work_cv.wait_for(lock, std::chrono::milliseconds(2));
      } else {
        g_work_cv.wait(lock, [] { return !g_queue.empty() || g_stopping; });
      }
      g_render_waiting = false;
      if (g_queue.empty())
        break;
      batch.swap(g_queue);
    }
    // banjo-nx (2026-10-19, render-thread proposal 19): one clock read per item (the end of one is the start of the
    // next). Its other half, one State.mutex hold across consecutive locked items, hung the emulator run at the
    // first loading screen (a game thread's hook waits on the lock while the render thread's next item waits on it):
    // each item takes the lock on its own, as before.
    Clock::time_point start = Clock::now();
    static const bool batch_clock = REXCVAR_GET(banjo_renut_batch_clock);
    if (batch_clock) {
      // banjo-nx (2026-10-20, from sa2-nx): the batch's start for every item (QueueFrame's item counts its frame up to itself from
      // there and leaves the rest of the batch to the next frame), one clock read at the end.
      g_item_start = start;
      static const bool prefetch = REXCVAR_GET(banjo_renut_prefetch_next);
      const size_t n = batch.size();
      for (size_t i = 0; i < n; ++i) {
        if (prefetch && i + 1 < n)
          PrefetchItem(batch[i + 1]);
        Execute(batch[i]);
      }
      g_busy += Clock::now() - start;
    } else {
      for (Item &item : batch) {
        g_item_start = start;
        Execute(item);
        const Clock::time_point end = Clock::now();
        g_busy += end - start;
        start = end;
      }
    }
    bool wake;
    {
      std::lock_guard lock(g_mutex);
      g_items_done += batch.size();
      wake = g_done_waiters > 0 || DoneNotifyAll();
    }
    if (wake)
      g_done_cv.notify_all();
    batch.clear();
  }
  {
    std::lock_guard lock(g_mutex);
    g_running = false;
  }
  g_done_cv.notify_all();
}

void Run() {
  {
    // banjo-nx: the thread may be a plain pthread on the Switch (Start), so it records its own id.
    std::lock_guard lock(g_mutex);
    g_thread_id = std::this_thread::get_id();
  }
#if defined(_WIN32)
  SetThreadDescription(GetCurrentThread(), L"renut render");
#endif
  banjo::renut_gpu::OnRenderThreadStart();  // banjo-nx: its core and priority on the Switch
  t_render_thread = true;
#if defined(__SWITCH__) && defined(__aarch64__)
  g_render_region.store(ThreadRegion(), std::memory_order_relaxed);  // ssasr-nx (the thread batch T1): SubmitRouted
#endif
  if (LockfreeOn())  // dishonored-nx (port 105, dishonored_renut_lockfree_queue)
    RunRing();
  else
    RunQueue();
}

void StartSubmitWorker();  // ssasr-nx (2026-11-27, the thread batch T1): below

// ---------------------------------------------------------------------------
// Port 1800 (mf2_nx's pull request 3; renut_direct): the direct mode. A push runs its item at once, on the pushing thread, as the render
// thread would have: under State().mutex if the item asks for it, with this thread counted as the rendering one. One thread at a time
// has the turn. A push made while another thread has it, or by an item itself, is left with that thread, which runs it before
// it gives the turn back: every thread's items keep their order, and nobody waits for a turn but who asks for everything to be done
// (Drain). Every other entry point keeps its meaning: a fence is written once the work before it is done, a frame is
// done when its present is.
// ---------------------------------------------------------------------------
// Port 1822 (2026-12-27; renut_direct_safe_suspend): a game's thread suspends another one (rex::system::XThread::Suspend). The console and Windows stop a
// thread at whatever instruction it stands. In this mode that is one time in three inside a draw: with the turn taken, which nobody gets back
// until the thread is resumed, by a thread that may be waiting for its own work. So whoever suspends takes everything first that all need: the
// turn, State().mutex, the fences' lock, the list of what is left. A thread stopped while another holds them has none of them. Nor is it given one while
// it stands: on the console the kernel hands a lock to a thread that waits for it, stopped or not (threading_switch.h, RexSwitchPausedInLockWait);
// found in such a wait it goes on, and is stopped a little later. The wait that lasts, for a fence, ends within its 4 ms, and while somebody is to
// be stopped it is a plain sleep instead (g_stops_wanted). After kStopTime the thread is stopped as it stands.
// A thread that suspends itself does so in the game's code: no item runs any.
// What the other thread still wanted to do itself (it left an item and was stopped before it looked again) is done here, in the sweep.
// Port 1876 (2026-12-28): and the locks of the draws' side (queued.cpp TryHoldDrawLocks). A draw, a clear or a resolve holds one while it writes its record
// and puts it into the list: stopped there, it kept every other thread that draws, and the Swap, from going on.
// - The order: a pusher holds such a lock and then tries for the turn; taken, its work is left with the holder. So the turn comes first here: then whoever
//   has a lock of the draws is through with it in a moment, for what holds one for long (a full row run under it) has the turn too. Whoever has
//   State().mutex or the fences' lock without the turn wants none of the draws' locks, so these are taken before those two are waited for.
// - But a pusher does wait for the turn now and then with the draws' lock in hand (FinishHeld: the shadow settled). So these locks are never waited for:
//   a few looks at each (TakeSoon), and if one is not free everything is let go, the turn too, and tried again a little later. No order of anybody's makes a
//   deadlock with that; and a caller that has one of them itself (none does: no code of the game runs under them) stops the thread after kStopTime.
// - Nobody is given one while it is stopped: each is a word that the waiter itself exchanges (ChainMutex::LockSlow), and the kernel's own locks
//   (host50 #13 off, the twin's) are waited for in svcArbitrateLock, which RexSwitchPausedInLockWait knows whatever the lock; no condition goes with
//   one, so 'taken' names the fences' alone.
// - With a render thread too (Start), but these alone: the render thread has State().mutex most of the time and a wait for a fence lasts there, so a stop
//   that waited for those would take milliseconds. The turn is always free then: it only lets one thread stop another at a time.
constexpr std::chrono::milliseconds kStopTime{20};
std::atomic<uint64_t> g_stops{0}, g_stops_again{0};  // the 10 s line's
std::atomic<uint32_t> g_stops_wanted{0};             // threads that try to stop another right now, after the first try
// A wait for the turn (Turn::Take): the holder, wherever the game's priorities have put it, runs at this thread's priority while it has State().mutex:
// the console's kernel lends it to who holds a lock that others wait for. (The game's priorities do not reach the threads as they come:
// ignore_thread_priorities; switch_thread_priorities may set them apart.)
void LendToHolder() {
#if defined(__SWITCH__)
  std::lock_guard lend(State().mutex);
#endif
}
[[gnu::noinline]] void DirectSweep(direct::Key me);  // below
[[gnu::cold]] void StopOutside(bool (*stop)(void *arg, bool last, const void *taken), void *arg) {
  const direct::Key me = ThisThread();
  const bool direct = g_direct;
  g_stops.fetch_add(1, std::memory_order_relaxed);
#if defined(__SWITCH__)
  const void *const fences_word = static_cast<const void *>(g_mutex.native_handle());
#else
  const void *const fences_word = &g_mutex;  // (newer Windows libraries have no native_handle; only the console's side compares it)
#endif
  if (g_turn.Mine(me)) {
    stop(arg, true, fences_word);
    return;
  }
  const Clock::time_point from = Clock::now();
  for (bool again = false;; again = true) {
    bool stopped = false;
    g_turn.Take(me, LendToHolder);
    const bool draws = TryHoldDrawLocks();  // port 1876
    const bool last = again && Clock::now() - from > kStopTime;
    if (draws || last) {
      std::unique_lock state(State().mutex, std::defer_lock);
      std::unique_lock fences(g_mutex, std::defer_lock);
      if (direct) {
        state.lock();
        fences.lock();
      }
      const auto left = g_turn.HoldLeft();
      stopped = stop(arg, last, direct ? fences_word : nullptr);
    }
    if (draws)
      LetDrawLocksGo();
    g_turn.Done();
    DirectSweep(me);
    if (stopped) {
      if (again)
        g_stops_wanted.fetch_sub(1, std::memory_order_relaxed);
      return;
    }
    if (!again)
      g_stops_wanted.fetch_add(1, std::memory_order_relaxed);
    g_stops_again.fetch_add(1, std::memory_order_relaxed);
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
}
[[gnu::cold]] void StartDirect() {
  banjo::renut_gpu::OnDirectStart();
  g_turn.Attach(TurnBesideDrawLock());  // port 1871
  if (REXCVAR_GET(renut_direct_safe_suspend))
    rex::system::SetGuestSuspendHook(&StopOutside);  // port 1822
  {
    std::lock_guard lock(g_mutex);
    g_running = true;
    g_ring_narrow_lines = false;  // (nothing is fetched ahead: what a push wrote is in this core's cache)
    g_direct = true;
  }
  RGPU_INFO("No render thread (renut_direct): the game's threads do the renderer's work at their own Direct3D calls");
}
// An item that was left, moved here from where it was written: its two words went along.
inline void RunLeft(Item &item) {
  if (item.prefetch1_lines == kItemWords)
    item.arg = item.prefetch;
  Execute(item);
}
// The renderer's time, for the frame's "busy" figure: read when the turn is taken and when it is given back.
inline uint64_t DirectTicks() {
#if defined(__SWITCH__) && defined(__aarch64__)
  uint64_t t;
  __asm__ volatile("mrs %0, cntpct_el0" : "=r"(t));
  return t;
#else
  return uint64_t(Clock::now().time_since_epoch().count());
#endif
}
inline Clock::duration DirectSpan(uint64_t ticks) {
#if defined(__SWITCH__) && defined(__aarch64__)
  return std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(ticks * 625 / 12));  // 19.2 MHz
#else
  return Clock::duration(Clock::rep(ticks));
#endif
}
direct::FrameWaits g_direct_frame;  // port 1821: 'before' the Swap's thread's, the others written by the frame's item (g_mutex: FrameDone, FrameWait)
// Port 1811: the turn's own words (direct_turn.h Spent): 'since': when its holder took it, or when the frame's last count was.
[[gnu::always_inline]] inline void DirectBegun() { g_turn.spent.since = DirectTicks(); }
[[gnu::always_inline]] inline void DirectEnded() { g_turn.spent.ticks += DirectTicks() - g_turn.spent.since; }
struct DirectWork {  // the turn's holder, from here to the end of the scope
  [[gnu::always_inline]] DirectWork() { DirectBegun(); }
  [[gnu::always_inline]] ~DirectWork() { DirectEnded(); }
};
struct HeldCounts {  // the 10 s line's, written under the turn
  std::atomic<uint64_t> runs{0}, draws{0}, full{0}, pushed{0}, waited{0};  // (rows: all; at their length; for a push of something else; for a wait)
  static void Add(std::atomic<uint64_t> &to, uint64_t n) { to.store(to.load(std::memory_order_relaxed) + n, std::memory_order_relaxed); }
} g_held_counts;
uint32_t HeldKey() {
  static const uint32_t key = DirectOn() ? uint32_t(std::clamp<int32_t>(REXCVAR_GET(renut_direct_batch), 0, direct::HeldDraws::kMost)) : 0;
  return key;
}
uint32_t HeldMost() {  // this frame's (0: the key has no draw held, nor does a half of an A/B then)
  if (!HeldKey())
    return 0;
  switch (banjo::renut_gpu::g_ab_off_plain) {
  case 1241: return 0;
  case 1242: return 12;
  case 1284: return std::min(HeldKey(), 32u);  // port 1875
  case 1243: return direct::HeldDraws::kMost;
  default: return HeldKey();
  }
}
// The next draw's lines, as RunRingDraws asks for them, but from this core's own second cache at most: into the first.
[[gnu::always_inline]] inline void AskHeld(const direct::HeldDraw &draw) {
  const char *const a = static_cast<const char *>(draw.arg), *const b = static_cast<const char *>(draw.prefetch1);
  __builtin_prefetch(a);
  __builtin_prefetch(a + 64);
  if (draw.lines == kNarrowedImageLines && b && RingNarrowLinesOn()) [[unlikely]] {
    __builtin_prefetch(a + 128);
    PrefetchNarrowedLines(b);
    return;
  }
  if (!b) [[unlikely]]
    return;
  // Port 1873: six, however many it has (a held draw has more, and the lines behind a short record are the next one's): it was a jump for each.
  for (uint32_t k = 0; k < 6; ++k)
    __builtin_prefetch(b + 64 * k);
}
[[gnu::noinline, gnu::hot]] void RunHeld() {
  const uint32_t n = g_turn.spent.held;
  g_turn.spent.Count(n);
  HeldCounts::Add(g_held_counts.runs, 1);
  HeldCounts::Add(g_held_counts.draws, n);
  g_turn.spent.most = g_push_look.hold;  // port 1875: the next row's
  g_held.Run(g_turn.spent.held, [] { return std::unique_lock(State().mutex); }, AskHeld);
  HeldRowDone();  // port 1817
}
// The turn's holder, before anything of its own: the held draws, then what was left behind them.
[[gnu::always_inline]] inline void RunWaiting() {
  if (g_turn.spent.held)
    RunHeld();
  if (g_turn.LeftHere()) [[unlikely]]
    g_turn.RunLeft(RunLeft);
}
// Whoever left something looks whether the turn is free now, and does what was left if so (its holder may have looked for the last
// time just before).
[[gnu::noinline]] void DirectSweep(direct::Key me) {
  while (g_turn.Left() && g_turn.TryPast(me)) {
    {
      const DirectWork work;
      RunWaiting();
    }
    g_turn.Done();
  }
}
[[gnu::cold, gnu::noinline]] void DirectLeave(Item &&item, direct::Key me) {
  g_turn.Leave(std::move(item));
  if (!g_turn.Mine(me))
    DirectSweep(me);
}
// A push in direct mode.
template <typename Fill>
[[gnu::always_inline]] inline void DirectPush(const Fill &fill) {
  Item item;
  fill(item);
  const direct::Key me = ThisThread();
  if (!g_turn.Try(me)) [[unlikely]]
    return DirectLeave(std::move(item), me);
  {
    const DirectWork work;
    if (g_turn.Waiting()) [[unlikely]] {
      HeldCounts::Add(g_held_counts.pushed, g_turn.spent.held != 0);
      RunWaiting();
    }
    Execute(item);
    g_turn.spent.Count();
    if (g_turn.LeftHere()) [[unlikely]]  // (the item's own; another thread's: behind Done)
      g_turn.RunLeft(RunLeft);
  }
  g_turn.Done();
  if (g_turn.Left()) [[unlikely]]
    DirectSweep(me);
}
[[gnu::noinline]] void DirectPlain(void (*fn)(void *), void *arg) {
  DirectPush([fn, arg](Item &item) {
    item.plain = fn;
    item.arg = arg;
  });
}
// Port 1823: a draw, held until 'most' are. With another thread at work (or this one, inside an item) it is left with it, as ever: its own held
// ones go first there too.
// (Its rare parts are functions of their own, called last: the usual one keeps no register on the stack.)
[[gnu::noinline, gnu::cold]] void HoldLeave(void (*fn)(void *), void *arg, direct::Key me) {
  Item item;
  item.plain = fn;
  item.arg = arg;
  DirectLeave(std::move(item), me);
}
[[gnu::noinline, gnu::hot]] void HoldFull(direct::Key me) {  // the turn's holder, of either kind; gives it back
  g_turn.Stay(me);
  {
    const DirectWork work;
    HeldCounts::Add(g_held_counts.full, 1);
    RunWaiting();
  }
  g_turn.Done();
  if (g_turn.Left()) [[unlikely]]
    DirectSweep(me);
}
[[gnu::noinline, gnu::cold]] void HoldBehind(const void *prefetch1, void (*fn)(void *), void *arg, uint32_t lines, uint32_t most, direct::Key me) {
  g_turn.Stay(me);
  {
    const DirectWork work;
    RunWaiting();
  }
  if (g_held.Put(g_turn.spent.held, {fn, arg, prefetch1, lines}, most))
    return HoldFull(me);
  g_turn.Done();
  if (g_turn.Left())
    DirectSweep(me);
}
// kIn: the draw is in the list, and the turn's short hold is still to be given back. Else HoldRest does what is left to do.
enum class Held : uint32_t { kIn, kNoTurn, kBehind, kFull };
[[gnu::always_inline]] inline Held HoldShort(const void *prefetch1, void (*fn)(void *), void *arg, uint32_t lines, uint32_t most, direct::Key me) {
  if (!g_turn.TryShort(me)) [[unlikely]]  // port 1825
    return Held::kNoTurn;
  if (g_turn.LeftHere()) [[unlikely]]  // (left by another thread, or by this one while that had the turn: before this draw)
    return Held::kBehind;
  return g_held.Put(g_turn.spent.held, {fn, arg, prefetch1, lines}, most) ? Held::kFull : Held::kIn;
}
// (Null: HoldPlain's answer; one call at the end of either, so that the usual way of both has nothing on the stack.)
[[gnu::noinline]] std::atomic<direct::Key> *HoldRest(const void *prefetch1, void (*fn)(void *), void *arg, uint32_t lines, uint32_t most, direct::Key me,
                                                     Held how) {
  switch (how) {
  case Held::kNoTurn: HoldLeave(fn, arg, me); break;
  case Held::kBehind: HoldBehind(prefetch1, fn, arg, lines, most, me); break;
  case Held::kFull: HoldFull(me); break;
  case Held::kIn: break;
  }
  return nullptr;
}
[[gnu::noinline, gnu::hot]] void HoldDraw(const void *prefetch1, void (*fn)(void *), void *arg, uint32_t lines, uint32_t most) {
  const direct::Key me = ThisThread();
  if (const Held how = HoldShort(prefetch1, fn, arg, lines, most, me); how != Held::kIn) [[unlikely]] {
    HoldRest(prefetch1, fn, arg, lines, most, me, how);
    return;
  }
  g_turn.DoneShort();
}
// Port 1823: what is held is run now if the turn is free (else whoever has it does that): before this thread waits for something else.
void DirectRunHeld() {
  const direct::Key me = ThisThread();
  if (!g_turn.TryPast(me))
    return;
  if (g_turn.Waiting()) {
    const DirectWork work;
    HeldCounts::Add(g_held_counts.waited, g_turn.spent.held != 0);
    RunWaiting();
  }
  g_turn.Done();
  DirectSweep(me);
}
// Everything pushed so far is done as this returns.
void DirectFinish() {
  const direct::Key me = ThisThread();
  g_turn.Take(me, LendToHolder);
  {
    const DirectWork work;
    RunWaiting();
  }
  g_turn.Done();
  DirectSweep(me);
}

void Start() {
  std::call_once(g_start_once, [] {
    // Port 571 (pgr4-nx's latched switches, ultimate.h Ult): latched here, before the render thread is made, so it and
    // every thread queuing to it read finished values (Ult's first read latches them too, as a fallback).
    banjo::renut_gpu::LatchUltimateSwitches();
    InstallLateInput();  // banjo-nx (2026-10-19, banjo_late_input): the delay function (it reads the key per frame)
    if (DirectOn()) {  // port 1800: no thread, no ring
      StartDirect();
      return;
    }
    if (REXCVAR_GET(renut_direct_safe_suspend))
      rex::system::SetGuestSuspendHook(&StopOutside);  // port 1876
    std::lock_guard lock(g_mutex);
    g_running = true;
    // dishonored-nx (port 105, dishonored_renut_lockfree_queue): latched before the thread is made and before
    // g_started's release; the ring, each slot free for its position.
    g_lockfree = REXCVAR_GET(dishonored_renut_lockfree_queue);
    g_notify_idle = banjo::renut_gpu::QueueNotifyIdleOn();
    g_wake_batch = WakeBatch();
    g_push_config.store_barrier = kStoreBarrierPublish && ::ssasr::host50::On(::ssasr::host50::N(20));  // port 1413
    g_push_config.batch_look = g_notify_idle && ::ssasr::host50::On(::ssasr::host50::N(4));
    g_ring_narrow_lines = REXCVAR_GET(renut_ring_narrow_lines);  // port 1652
    if (LockfreeOn()) {
      g_ring = new RingSlot[kRingSlots];
      for (uint64_t i = 0; i < kRingSlots; ++i)
        g_ring[i].seq.store(i, std::memory_order_relaxed);
      if (REXCVAR_GET(renut_ring_draw_runs))
        g_ring_runs = new RingDrawRun[kRingSlots];  // pgr4-nx (A/B 530)
      StartSubmitWorker();  // ssasr-nx (2026-11-27, the thread batch T1): before anything is accepted
      g_accepting.store(true, std::memory_order_release);
    }
    // Never joined or destroyed: the renderer's objects are left at exit too
    // (Video::BeginShutdown), and a joinable std::thread destroyed at exit
    // would terminate the process.
    // banjo-nx: a 1 MB stack on the Switch (the conversions and the driver run deep on this thread), never joined
    // (banjo_renut_tuning.h); Run records its id.
    banjo::renut_gpu::StartLongLivedThread(Run, 1024 * 1024);
    RGPU_INFO("Render thread started");
  });
  // dishonored-nx (port 105): release, read with acquire by Push: the ring's latch and the ring itself are seen with it
  // (a push into the ring takes no g_mutex, which made relaxed enough before).
  g_started.store(true, std::memory_order_release);
}

// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_wake_batch): before a thread waits for the render thread, the draws queued without a
// wake are handed over. Requires g_mutex.
void WakeSubmitForWait();  // ssasr-nx (2026-11-27, the thread batch T1): below

void WakeForWaitLocked() {
  if (LockfreeOn()) {  // dishonored-nx (port 105, dishonored_renut_lockfree_queue)
    WakeSubmitForWait();  // ssasr-nx (the thread batch T1): the worker's draws waiting for their batch, handed on now
    if (AddressWakeOn()) {  // blur-nx (2026-11-17, audit #11): the sleeper holds no g_mutex; g_waiting says it sleeps
      if (g_waiting.load(std::memory_order_seq_cst) && g_ring && RingReady(g_dequeue.load(std::memory_order_relaxed)) &&
          TakeRenderWake())  // port 1177
        WakeRenderAddress();
      return;
    }
    if (g_render_waiting && g_ring && RingReady(g_dequeue.load(std::memory_order_relaxed)))
      g_work_cv.notify_one();
    return;
  }
  if (g_render_waiting && !g_queue.empty())
    g_work_cv.notify_one();
}

// vivapinata-nx (2026-11-11, vivapinata_tiles_once): SetBeforePushHook's function.
std::atomic<void (*)()> g_before_push{nullptr};
// banjo-nx (2026-11-23, banjo_renut_tile_twin_merge): a second one (queued.cpp's held tile twin), called first.
std::atomic<void (*)()> g_before_push2{nullptr};
// Port 796 (queued.cpp's held resolve clears): a third, called before the other two, armed only while a clear is held.
std::atomic<void (*)()> g_before_push3{nullptr};
const std::atomic<bool> *g_before_push3_armed = nullptr;

// pgr4-nx (2026-12-11, the main game thread's host code; renut_push_hot_line, A/B 611): every plain push read
// ssasr_host50's #1 and its latch, LockfreeOn's config, RingDrawRunsOn's and RingRunLimit's flags and the A/B word
// (530, 531), and the two hooks' pointers; with the tile twin merge's hook set (PGR4), t_render_thread too (a call,
// __aarch64_read_tp) and the hook itself (FlushHeldTwin: 0.15 % of e153's main thread), which returns at once unless a
// draw is held. Now the switches from one line (RefreshPushHot, once a frame, once the ring has started) with the
// hooks' presence (set where they are) and hook 2's armed flag (g_twin_holding): unarmed, the hook is not called (it
// would have returned at its first test). Off: as before.
REXCVAR_DEFINE_BOOL(renut_push_hot_line, true, "Renut",
                    "Renut's renderer: the draw push's switches read from one cache line, and the tile twin hook "
                    "called only when a draw is held. Off: as before. In-run A/B 611")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_push_started_line, true, "Renut",
                    "Renut's renderer: a draw's push takes 'the render thread started' from the push line once it has "
                    "started (it never stops being so). Exact. In-run A/B 709")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
struct alignas(64) PushHot {
  bool on = false;          // renut_push_hot_line, the ring started, not A/B 611's off half (RefreshPushHot)
  bool plain = false;       // ssasr_host50 #1 and LockfreeOn
  bool runs = false;        // RingDrawRunsOn (A/B 530's half in it)
  bool hook1 = false;       // g_before_push set (SetBeforePushHook)
  bool hook2 = false;       // g_before_push2 set (SetBeforePushHook2)
  bool hook3 = false;       // port 796: g_before_push3 set (SetBeforePushHook3)
  uint32_t run_limit = 12;  // RingRunLimit (A/B 531's half in it)
  const std::atomic<bool> *hook2_armed = nullptr;  // SetBeforePushHook2's 'armed'
  const std::atomic<bool> *hook1_armed = nullptr;  // port 1582: SetBeforePushHook's
  bool started = false;     // renut-ultimate (2026-12-18, A/B 709): g_started seen true (it never goes back)
};
PushHot g_push_hot;
// Port 1413: every push looks at everything again, until the next RefreshPushHot: called after something it decides from
// has changed. The count first: a RefreshPushHot under way on another thread sees it and takes back what it stored, or
// its store comes before the one here.
std::atomic<uint32_t> g_push_look_changes{0};
void DropUsualPush() {
  g_push_look_changes.fetch_add(1, std::memory_order_seq_cst);
  g_push_look.usual.store(false, std::memory_order_seq_cst);
  g_push_look.direct.store(false, std::memory_order_seq_cst);  // port 1811
  g_push_look.hold_both.store(false, std::memory_order_seq_cst);  // port 1871
}
// ssasr-nx (2026-11-27, batch 5 N14): the hooks read first and the thread only when one is set (t_render_thread is a
// call at every push on the Switch, __aarch64_read_tp, for two hooks that are null in a race). The same calls.
[[gnu::always_inline]] inline void BeforePush() {
  const PushHot &ph = g_push_hot;
  // Port 796: the held resolve clears first (their hook returns at once unless armed; set only with the key on).
  if (ph.hook3 && g_before_push3_armed->load(std::memory_order_relaxed) && !Rendering()) [[unlikely]]
    g_before_push3.load(std::memory_order_relaxed)();
  if (ph.on) {
    // (A/B 611) hook 2 unarmed would return at once: as if no hook were set (port 1582: hook 1 too)
    if (!(ph.hook1 && (!ph.hook1_armed || ph.hook1_armed->load(std::memory_order_relaxed))) && !(ph.hook2 && (!ph.hook2_armed || ph.hook2_armed->load(std::memory_order_relaxed)))) [[likely]]
      return;
  } else if (!(g_before_push2.load(std::memory_order_relaxed) || g_before_push.load(std::memory_order_relaxed))) [[likely]]
    return;
  if (Rendering())
    return;
  if (void (*hook)() = g_before_push2.load(std::memory_order_relaxed)) [[unlikely]]
    hook();
  if (void (*hook)() = g_before_push.load(std::memory_order_relaxed)) [[unlikely]]
    hook();
}

// dishonored-nx (sa2-nx's of 2026-10-28, dishonored_renut_lockfree_queue; port 105): Push with the ring; false when the
// item was not queued (the ring is full and this is the render thread, which cannot wait for itself). The wake decision
// is Push's: a non-draw item, or WakeBatch draws not yet taken, wakes a render thread that is going to sleep (RunRing
// says why no wake is lost).
// ssasr-nx (2026-11-27, batch 5 H12): the slot filled by 'fill' (PushRing moves an Item in; a plain draw writes its
// four fields straight into the slot, no std::function moved or destroyed).
template <typename Fill>
bool PushRingWith(Fill &&fill, bool draw);
template <typename Fill>
bool PushSlotWith(Fill &&fill, bool draw);

[[gnu::hot]] bool PushRing(Item &&item, bool draw) {
  return PushRingWith([&item](Item &slot_item) { slot_item = std::move(item); }, draw);
}

// ---------------------------------------------------------------------------
// ssasr-nx (2026-11-27, the thread batch T1 / T6 / T7; out/thread_plan.md): the submit worker. With
// ssasr_submit_worker, every push from a thread other than the render thread and the worker goes to the submit ring
// (the render ring's form: claimed positions, published by their sequence) and the worker takes the positions in order,
// runs an item's 'pre' (queued.cpp's finish of a staged draw capture) and pushes it on to the render ring: the render
// thread gets the same items in the same order, one stage later. The game thread's push is the same kind of push as
// before; what it no longer does is the capture's compare and delta (on the worker) and the render ring's publish and
// wakes (the worker's).
// ---------------------------------------------------------------------------
struct alignas(64) SubSlot {
  std::atomic<uint64_t> seq{0};
  Item item;
  void (*pre)(void *) = nullptr;
};
static_assert(sizeof(SubSlot) == 64, "a submit slot is one cache line");
constexpr uint64_t kSubSlots = uint64_t(1) << 12;  // 256 KB; the worker is a few items behind at most
SubSlot *g_sub_ring = nullptr;                    // made by Start before the worker runs
EnqueueLine g_sub_enqueue_line;
std::atomic<uint64_t> &g_sub_enqueue = g_sub_enqueue_line.pos;
alignas(64) std::atomic<uint64_t> g_sub_dequeue{0};    // the next position the worker takes (its own)
alignas(64) std::atomic<uint64_t> g_sub_forwarded{0};  // the positions handed on to the render ring (Drain)
WaitingLine g_sub_waiting_line;
std::atomic<bool> &g_sub_waiting = g_sub_waiting_line.flag;
alignas(64) std::atomic<uint32_t> g_sub_wake_word{0};
std::atomic<bool> g_sub_stop{false};
std::mutex g_sub_mutex;  // the condition variable's (off the Switch)
std::condition_variable g_sub_cv;
std::atomic<uint64_t> g_sub_pre_count{0}, g_sub_sleeps{0}, g_sub_wakes{0}, g_sub_full{0};
thread_local bool t_submit_worker = false;

inline bool SubReady(uint64_t pos) {
  return g_sub_ring[pos & (kSubSlots - 1)].seq.load(std::memory_order_acquire) == pos + 1;
}
inline bool SubReadySc(uint64_t pos) {
  return g_sub_ring[pos & (kSubSlots - 1)].seq.load(std::memory_order_seq_cst) == pos + 1;
}
// The submit ring takes this thread's pushes: it is on, and this is neither the render thread nor the worker.
[[gnu::always_inline]] inline bool SubmitRouted() {
  if (!g_push_config.submit) [[likely]]
    return false;
#if defined(__SWITCH__) && defined(__aarch64__)
  const uintptr_t me = ThreadRegion();
  return me != g_render_region.load(std::memory_order_relaxed) && me != g_submit_region.load(std::memory_order_relaxed);
#else
  return !t_render_thread && !t_submit_worker;
#endif
}
void WakeSubmit() {
  g_sub_wakes.fetch_add(1, std::memory_order_relaxed);
#if defined(__SWITCH__)
  if (AddressWakeOn()) {
    g_sub_wake_word.fetch_add(1, std::memory_order_seq_cst);
    RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t *>(&g_sub_wake_word), 1);
    return;
  }
#endif
  {
    std::lock_guard lock(g_sub_mutex);
  }
  g_sub_cv.notify_one();
}

// A submit slot claimed (its position in 'pos'): the order of the claims is the order of the work.
[[gnu::hot]] SubSlot *SubmitClaim(uint64_t &pos) {
  pos = g_sub_enqueue.load(std::memory_order_relaxed);
  SubSlot *slot;
  for (;;) {
    slot = &g_sub_ring[pos & (kSubSlots - 1)];
    const uint64_t seq = slot->seq.load(std::memory_order_acquire);
    const int64_t diff = int64_t(seq - pos);
    if (diff == 0) {
      if (g_sub_enqueue.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
        break;
    } else if (diff < 0) {
      g_sub_full.fetch_add(1, std::memory_order_relaxed);
      if (g_sub_waiting.load(std::memory_order_seq_cst))
        WakeSubmit();
      std::this_thread::yield();
      pos = g_sub_enqueue.load(std::memory_order_relaxed);
    } else {
      pos = g_sub_enqueue.load(std::memory_order_relaxed);
    }
  }
  __builtin_prefetch(&g_sub_ring[(pos + kRingAhead) & (kSubSlots - 1)], 1);
  return slot;
}
void SubmitPublish(SubSlot *slot, uint64_t pos);

// ssasr-nx (2026-11-27, the thread batch F3, ssasr_draw_runs): the drawing thread's staged draws in runs of up to
// kRunDraws, one submit slot each. A run's slot is claimed at its first draw, so its place in the order is the place
// of that draw's push, as before; it is published when the run is full, before the thread's next push of anything
// else, before it waits for the render thread (Drain, a frame, a fence) and before it blocks or yields in the kernel
// (rex::kernel's guest block hook): it never blocks while its open run holds up the worker and what others queued
// after it. One claim, one line and one publish for up to six draws instead of one each (the push's cost was its
// line traffic: the load after its stlr, 30 % of its samples, and its slot's sequence, 10 %). The worker hands each
// draw on as its own item, as the draw pushes did: the same items in the same order.
// Port 745 (blacklight_reswitch, 2026-12-04): its game gained 0.4-0.9 frames a second with runs of 14 draws (fewer claims
// and publishes on the drawing thread); 30 lost 1.8 (the render thread fed later). RENUT_SUBMIT_RUN_DRAWS (CMake), 6 here
// as before: a port measures its own (14 makes a run four lines, the pool 1 MB instead of 512 KB).
#ifndef RENUT_SUBMIT_RUN_DRAWS
#define RENUT_SUBMIT_RUN_DRAWS 6
#endif
constexpr u32 kRunDraws = RENUT_SUBMIT_RUN_DRAWS;
static_assert(kRunDraws == 6 || kRunDraws == 14, "RENUT_SUBMIT_RUN_DRAWS: 6 (two lines a run) or 14 (four)");
struct alignas(64) DrawRun {
  void (*fn)(void *) = nullptr;
  void (*pre)(void *) = nullptr;
  u32 count = 0;
  u32 pad = 0;
  struct {
    void *arg;
    const void *prefetch1;
  } draw[kRunDraws] = {};
};
static_assert(sizeof(DrawRun) == (kRunDraws == 6 ? 128 : 256), "a draw run is two lines, or four");
constexpr uint64_t kRuns = kSubSlots;  // (as many as the slots: a run's buffer is free again before its slot is)
DrawRun *g_runs = nullptr;
std::atomic<uintptr_t> g_run_owner{0};  // the one thread that makes runs (the first to push a staged draw)
thread_local bool t_run_owner = false;  // (off the Switch: the same, by TLS)
// The owner's own state.
uint64_t g_run_next = 0;          // the run being filled (index into g_runs)
SubSlot *g_run_slot = nullptr;    // its claimed submit slot; null: none open
uint64_t g_run_pos = 0;           // that slot's position
alignas(64) std::atomic<uint64_t> g_runs_done{0};  // runs the worker has handed on (their buffers free)
std::atomic<uint64_t> g_runs_published{0}, g_run_draws{0};
void RunMarker(void *) {}  // a run's slot's 'pre' (never called: the worker's sign)

[[gnu::always_inline]] inline bool RunOwnerIsMe() {
#if defined(__SWITCH__) && defined(__aarch64__)
  const uintptr_t owner = g_run_owner.load(std::memory_order_relaxed);
  return owner && owner == ThreadRegion();
#else
  return t_run_owner;
#endif
}

// The open run published (the owner's).
void FlushRun() {
  SubSlot *const slot = g_run_slot;
  if (!slot)
    return;
  g_run_slot = nullptr;
  DrawRun &run = g_runs[g_run_next % kRuns];
  ++g_run_next;
  slot->item.locked = true;
  slot->item.plain = nullptr;
  slot->item.arg = &run;
  slot->item.prefetch[0] = run.draw[0].arg;
  slot->item.prefetch[1] = run.draw[0].prefetch1;
  slot->item.submit_draw = true;
  slot->pre = &RunMarker;
  g_runs_published.fetch_add(1, std::memory_order_relaxed);
  g_run_draws.fetch_add(run.count, std::memory_order_relaxed);
  SubmitPublish(slot, g_run_pos);
}
[[gnu::always_inline]] inline void FlushRunIfOwner() {
  if (g_runs && g_run_slot && RunOwnerIsMe())
    FlushRun();
}
// The guest block hook (rex::kernel): a run held by this thread published before it blocks.
void FlushRunBeforeBlock() {
  FlushRunIfOwner();
}

// A push into the submit ring: claimed, filled, published; the worker woken when it sleeps and this is not a draw, or
// a wake batch of draws is waiting, or someone waits for the render thread (a frame, a fence, Drain).
template <typename Fill>
[[gnu::hot]] bool SubmitPushWith(Fill &&fill, bool draw, void (*pre)(void *)) {
  FlushRunIfOwner();  // ssasr-nx (the thread batch F3): this thread's open run first (its slot is ahead of this one)
  uint64_t pos;
  SubSlot *slot = SubmitClaim(pos);
  fill(slot->item);
  slot->item.submit_draw = draw;
  slot->pre = pre;
  SubmitPublish(slot, pos);
  return true;
}

// The publish and the worker's wake.
[[gnu::hot]] void SubmitPublish(SubSlot *slot, uint64_t pos) {
  slot->seq.store(pos + 1, std::memory_order_seq_cst);
  // The render ring's N4: a push below the position a look said cannot need a wake skips the ordered load. Every item
  // waits for the wake batch here, draws or not (the PC check's first run: 101,049 wakes for 249,673 items, the
  // non-draw items each waking a sleeping worker, a kernel call on the Switch): a thread that waits for the render
  // thread wakes the worker itself (WakeForWaitLocked), and the worker's 2 ms slice bounds the rest. Same order.
  std::atomic<uint64_t> &next = g_sub_enqueue_line.next_wake_check;
  bool wake;
  if (g_done_waiters.load(std::memory_order_relaxed) == 0) {
    const uint64_t next_check = next.load(std::memory_order_relaxed);
    if (pos < next_check && next_check - pos <= g_wake_batch) {
      wake = false;
    } else if (!g_sub_waiting.load(std::memory_order_seq_cst)) {
      wake = false;
      next.store(pos + g_wake_batch, std::memory_order_relaxed);
    } else {
      const uint64_t done = g_sub_dequeue.load(std::memory_order_relaxed);
      wake = pos + 1 - done >= g_wake_batch;
      next.store(wake ? pos + 1 : done + g_wake_batch - 1, std::memory_order_relaxed);
    }
  } else {
    wake = g_sub_waiting.load(std::memory_order_seq_cst);
  }
  if (wake)
    WakeSubmit();
}

// pgr4-nx (2026-12-08, A/B 530): PushRingWith's claim and publish apart (the same code), so that a draw run's slot can
// be claimed at its first draw and published when it is closed.
// A slot claimed for position 'pos' (not yet published), or null: the ring full and this the render thread.
// Port 1413: the ring is full (the render thread is kRingSlots items behind): false on the render thread, which runs its
// own item at once; any other thread wakes a sleeping render thread, lets it run and looks again.
[[gnu::cold, gnu::noinline]] bool RingFullWait() {
  if (t_render_thread) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
      RGPU_WARN("Render thread queue full ({} items): the render thread's own item ran at once "
                "(dishonored_renut_lockfree_queue)", kRingSlots);
    return false;
  }
  if (g_waiting.load(std::memory_order_seq_cst) && TakeRenderWake()) {  // (a signal is a kernel call on the Switch: only to a sleeper)
    if (AddressWakeOn()) {
      WakeRenderAddress();  // blur-nx (2026-11-17, audit #11)
    } else {
      {
        std::lock_guard lock(g_mutex);
      }
      g_work_cv.notify_one();
    }
  }
  std::this_thread::yield();
  return true;
}
[[gnu::hot]] RingSlot *ClaimRingSlot(uint64_t &pos) {
  uint64_t at = LoadWord(g_enqueue);  // (port 1413: a register's, not the caller's word)
  RingSlot *slot;
  for (;;) {
    slot = &g_ring[at & (kRingSlots - 1)];
    const uint64_t seq = slot->seq.load(std::memory_order_acquire);
    const int64_t diff = int64_t(seq - at);
    if (diff == 0) [[likely]] {
      // renut-ultimate (audit, 2026-12-15): sequentially consistent, against RegisterOpenRun's store and this load's fellow
      // (CloseEarlierRun): of a claim and a run being opened at least one sees the other.
      if (g_enqueue.compare_exchange_weak(at, at + 1, std::memory_order_seq_cst, std::memory_order_relaxed))
        break;
    } else {
      if (diff < 0 && !RingFullWait())
        return nullptr;
      at = g_enqueue.load(std::memory_order_relaxed);
    }
  }
  pos = at;
  // The slot kRingAhead positions on, into this core's cache for writing while this one is filled (its line was last
  // the render thread's).
  __builtin_prefetch(&g_ring[(pos + kRingAhead) & (kRingSlots - 1)], 1);
  // ssasr-nx (2026-11-27, batch 5 N5): and its second line (a slot is 128 bytes: a plain draw's last two words, at 64
  // and 72, are there). The console's batch4d profile: 42 of PushRing's 75 samples on the ldar of g_waiting after the
  // publish, which waits for the fill's stores, the second line's a miss on the line the render thread wrote last.
  if (sizeof(RingSlot) > 64 && ::ssasr::host50::On(::ssasr::host50::N(5)))  // (L123: a slot is one line now)
    __builtin_prefetch(reinterpret_cast<const char *>(&g_ring[(pos + kRingAhead) & (kRingSlots - 1)]) + 64, 1);
  return slot;
}
// Port 1413: the render thread woken for a push (PublishRingSlot: it sleeps, and enough is queued; or, with no
// banjo_renut_queue_notify_idle, at every push).
[[gnu::cold, gnu::noinline]] void WakeForPush(bool draw) {
  if (g_notify_idle && !TakeRenderWake())  // port 1177: another push's signal is on its way
    return;
  const bool hb_census = ::renut::gpu::host_batch::CensusOn();  // blur-nx (2026-11-18, the census's #28)
  const uint64_t t0 = hb_census ? ::renut::gpu::host_batch::Ticks() : 0;
  if (AddressWakeOn()) {
    WakeRenderAddress();  // blur-nx (2026-11-17, audit #11)
  } else {
    {
      std::lock_guard lock(g_mutex);
    }
    g_work_cv.notify_one();
  }
  if (hb_census) {
    ::renut::gpu::host_batch::Add(draw ? ::renut::gpu::host_batch::kWakesDraw : ::renut::gpu::host_batch::kWakesOther);
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kWakeTicks, ::renut::gpu::host_batch::Ticks() - t0);
  }
}
// The slot at 'pos', filled, published, and the render thread woken as a push wakes it.
[[gnu::hot]] void PublishRingSlot(RingSlot *slot, uint64_t pos, bool draw) {
  // Published, then g_waiting read: a sequentially consistent store and load (stlr, ldar: no dmb), RunRing's order.
  // ssasr-nx (2026-11-27, batch 5 N20): on AArch64 the publish as a store barrier and a plain store (dmb ishst; str):
  // the console's A57 holds every load after an stlr until the stores before it have drained (5E: 37 samples on the
  // first load after the publish, a word on a line of its own). The render thread's acquire of the sequence still sees
  // the item: every store before the barrier is observed before the sequence's. The one order the release also gave,
  // the publish before the load of g_waiting (RunRing's guarantee against a lost wake), is a full barrier before that
  // load below, where one is made (with N4, about one draw in the wake batch).
  const bool store_barrier = g_push_config.store_barrier;  // (port 1413: latched by Start)
  if (store_barrier) {
#if defined(__aarch64__)
    __asm__ volatile("dmb ishst" ::: "memory");
#endif
    slot->seq.store(pos + 1, std::memory_order_relaxed);
  } else {
    slot->seq.store(pos + 1, std::memory_order_seq_cst);
  }
  // (N20: the store before any load of g_waiting, as the release gave it)
  const auto waiting_after_publish = [store_barrier] {
    if (store_barrier)
      std::atomic_thread_fence(std::memory_order_seq_cst);
    return g_waiting.load(std::memory_order_seq_cst);
  };
  // blur-nx (2026-11-18, the Renut host batch's #28, blur_renut_wake_batch_all / A/B 238): with a wake batch (the render
  // thread then looks every 2 ms by itself), any item may wait for the batch as draws do: command buffer runs and
  // resolves woke it at once, each a kernel call on the pushing thread (the Game Master's), with the render thread idle
  // half the time.
  const bool as_draw = draw || (g_wake_batch > 1 && ::renut::gpu::host_batch::On(::renut::gpu::host_batch::kWakeBatchAll));
  // ssasr-nx (2026-11-27, batch 5 N4): the ordered load of g_waiting (an ldar after the publish's stlr, which waits for
  // every store before it: 42 of PushRing's 75 samples in the console's batch4d profile) left out at the draws that
  // cannot wake. A look that read g_waiting false after publishing position P: the render thread cannot sleep before it
  // has taken P (its last look before sleeping comes after its store of true, so it sees P), so a draw at a position
  // below P + batch finds at most batch - 1 queued after its sleep and wakes nothing. A look that read it true with
  // 'done' taken and no wake: no draw below done + batch - 1 has a batch queued (done only grows). Any other draw
  // looks as before; g_dequeue is read no more often than before (only after g_waiting read true). The same wakes with
  // one pusher (the race's game thread); with several, a slot below P still being filled by another can let the render
  // thread sleep before P, and a wake may then come that other push's few positions later (its 2 ms slice still
  // bounds the wait). The picture is the same either way.
  if (as_draw && g_push_config.batch_look) {
    std::atomic<uint64_t> &next = g_enqueue_line.next_wake_check;
    const uint64_t next_check = LoadWord(next);
    if (pos < next_check && next_check - pos <= g_wake_batch) [[likely]]  // (a valid one is never further)
      return;
    if (!waiting_after_publish()) {
      next.store(pos + g_wake_batch, std::memory_order_relaxed);
      return;
    }
    const uint64_t done = g_dequeue.load(std::memory_order_relaxed);
    const bool wake = pos + 1 - done >= g_wake_batch;
    next.store(wake ? pos + 1 : done + g_wake_batch - 1, std::memory_order_relaxed);
    if (!wake)
      return;
  } else {
    const bool wake = waiting_after_publish() &&
                      (!as_draw || pos + 1 - g_dequeue.load(std::memory_order_relaxed) >= g_wake_batch);
    if (!wake && g_notify_idle)
      return;
  }
  WakeForPush(draw);
}

// pgr4-nx (2026-12-08, A/B 530): see renut_ring_draw_runs.
inline uintptr_t ThreadKey() {  // pgr3-nx: this thread's, at least 64 bytes aligned
#if defined(__SWITCH__) && defined(__aarch64__)
  return ThreadRegion();
#else
  alignas(64) static thread_local char key;
  return reinterpret_cast<uintptr_t>(&key);
#endif
}
inline bool RingRunOwnerIsMe() {
  return (g_ring_run_owner.load(std::memory_order_relaxed) & ~(kRunStates - 1)) == ThreadKey();
}
// A run's draws, run as one item (the first one's lines were asked for by PrefetchItem; each next one's here).
// Port 1413: the look-ahead's other ways apart: none (A/B 577), or into the L1 (pgr3_ring_prefetch_l2 off, A/B 430).
[[gnu::cold, gnu::noinline]] void RunRingDrawsL1(const RingDrawRun &run, uint32_t n, bool next_prefetch) {
  // pgr4-nx (2026-12-09, A/B 584): and the rest of the next draw's delta: deltas average ~6 lines (the header, ~2.4
  // chunks, ~2.7 constant groups), written on the game thread's core ~0.6 frame before and out of the L2 by now; the
  // constant groups' copies in DeviceForDraw waited on lines 4 and 5 (~14 % of its samples in e121).
  const bool delta_lines = RunDeltaLinesOn();
  for (uint32_t i = 0; i < n; ++i) {
    if (next_prefetch && i + 1 < n &&
        !PrefetchNarrowed(run.draw[i + 1].arg, run.draw[i + 1].prefetch1, run.lines[i + 1])) {  // renut_ring_narrow_lines
      if (const auto *a = static_cast<const char *>(run.draw[i + 1].arg)) {
        __builtin_prefetch(a);
        __builtin_prefetch(a + 64);
        __builtin_prefetch(a + 128);
      }
      if (const auto *b = static_cast<const char *>(run.draw[i + 1].prefetch1)) {
        __builtin_prefetch(b);
        __builtin_prefetch(b + 64);
        __builtin_prefetch(b + 128);
        __builtin_prefetch(b + 192);
        if (delta_lines && run.lines[i + 1] != kNarrowedImageLines) {
          const uint32_t lines = run.lines[i + 1] < 24 ? run.lines[i + 1] : 24u;
          for (uint32_t line = 4; line < lines; ++line)
            __builtin_prefetch(b + 64 * line);
        }
      }
    }
    run.fn(run.draw[i].arg);
  }
}
void RunRingDraws(void *arg) {
  const RingDrawRun &run = *static_cast<const RingDrawRun *>(arg);
  const uint32_t n = uint32_t(LoadWord(run.state) & kRunCount);
  // pgr4-nx (2026-12-09, A/B 556): the run's later lines (draws 2-5, 6-9, 10-11: the drawing thread wrote them, so
  // each was a cross-core miss when the loop below first read an entry there, ~0.4 % of the line bench's render thread
  // in e86) asked for at once. The run is closed: its first n entries are final.
  if (banjo::renut_gpu::g_ab_off_plain != 556 && ::banjo::renut_gpu::DrawRound3KeepsOn()) {  // (port 659)
    const char *const lines = reinterpret_cast<const char *>(&run);
    static_assert(offsetof(RingDrawRun, draw[2]) == 64 && offsetof(RingDrawRun, draw[10]) == 192);
    if (n > 2)
      __builtin_prefetch(lines + 64);
    if (n > 6)
      __builtin_prefetch(lines + 128);
    if (n > 10)
      __builtin_prefetch(lines + 192);
  }
  // pgr4-nx (2026-12-09, A/B 577): the next draw's lines below, but in 577's off half (left out there: +1.94 % on the
  // line, se 0.05 %: these, a draw ahead, pay).
  const bool next_prefetch = banjo::renut_gpu::g_ab_off_plain != 577;
  // Port 1413 (host code round, 2026-12-27): the look-ahead's switches read once a run, not at each of its draws (they
  // change between two frames at most, and choose prefetches only), and its usual way (pgr3-nx's, A/B 430) alone here.
  if (!next_prefetch || !RingPrefetchL2On()) [[unlikely]] {
    RunRingDrawsL1(run, n, next_prefetch);
    return;
  }
  void (*const fn)(void *) = run.fn;
  const uint8_t *lines = run.lines;
  // Port 1659 (host code round 2, 2026-12-27): PrefetchNarrowed's switch read once a run too, and its lines asked for here: a Begin*Vertices
  // draw's look-ahead was two calls.
  const bool narrow_lines = RingNarrowLinesOn();
  for (const auto *draw = run.draw, *const end = draw + n; draw != end;) {
    void *const this_arg = draw->arg;
    ++draw;
    ++lines;
    // (a null address is a hint that names nothing)
    if (draw == end) {
    } else if (*lines == kNarrowedImageLines && draw->prefetch1 && narrow_lines) {
      const char *const a = static_cast<const char *>(draw->arg);
      __builtin_prefetch(a, 0, 2);
      __builtin_prefetch(a + 64, 0, 2);
      __builtin_prefetch(a + 128, 0, 2);
      PrefetchNarrowedLines(static_cast<const char *>(draw->prefetch1));
    } else {
      // (Port 1417: the capture's first two lines, all a usual draw reads of it (queued.cpp RunCaptureItem, port 1416);
      // the third was asked for as well, and went from the game thread's core to this one for nothing.)
      const char *const a = static_cast<const char *>(draw->arg), *const b = static_cast<const char *>(draw->prefetch1);
      __builtin_prefetch(a, 0, 2);
      __builtin_prefetch(a + 64, 0, 2);
      __builtin_prefetch(b, 0, 2);
      __builtin_prefetch(b + 64, 0, 2);
      __builtin_prefetch(b + 128, 0, 2);
      __builtin_prefetch(b + 192, 0, 2);
      __builtin_prefetch(b + 256, 0, 2);
      __builtin_prefetch(b + 320, 0, 2);
    }
    fn(this_arg);
  }
}
void RunRingNothing(void *) {}  // a run closed before its first draw was counted
// The run at 'pos' closed and published by this thread, if it is open (false: not a run's slot, or closed already). It
// goes into its slot, published as a push (with its wake) or, by the render thread, the sequence alone (it takes it next;
// a wake would be its own, under g_mutex in the sleeping path).
void PublishRun(RingDrawRun &run, uint64_t pos, uint32_t count, bool wake);
bool CloseRingRun(uint64_t pos, int who, bool wake) {
  // Port 1651: the run by the number its slot has. One that is not (yet) the run at 'pos', or no run's at all, names a run of another place.
  RingDrawRun &run = g_ring_runs[g_ring[pos & (kRingSlots - 1)].run.load(std::memory_order_relaxed) & (kRingSlots - 1)];
  uint64_t s = run.state.load(std::memory_order_acquire);
  for (;;) {
    if ((s >> 8) != pos + 1 || (s & kRunClosed))
      return false;
    if (run.state.compare_exchange_weak(s, s | kRunClosed, std::memory_order_acq_rel, std::memory_order_acquire))
      break;
  }
  uint64_t open = pos + 1;
  g_open_run.compare_exchange_strong(open, 0, std::memory_order_acq_rel);
  const uint32_t count = uint32_t(s & kRunCount);
  // Port 1654: the draws counted are written when 'written' says so (its zero is older than the state read above). Its thread has made those
  // stores: they are on their way out of its core, which no switch of threads holds up. (This thread's own run: there already.)
  while (run.written.load(std::memory_order_acquire) < count) [[unlikely]] {
#if defined(__aarch64__)
    __asm__ volatile("yield");
#endif
  }
  g_ring_run_closes[who].fetch_add(uint64_t(1) << 32 | count, std::memory_order_relaxed);
  PublishRun(run, pos, count, wake);
  return true;
}
// A run this thread has closed, with 'count' draws, into its slot.
void PublishRun(RingDrawRun &run, uint64_t pos, uint32_t count, bool wake) {
  RingSlot *const slot = &g_ring[pos & (kRingSlots - 1)];
  Item &item = slot->item;
  item.locked = true;
  item.arg = &run;
  if (count) [[likely]] {
    item.prefetch1_lines = run.lines[0];  // pgr4-nx (A/B 584; 0 before)
    item.plain = &RunRingDraws;
    item.prefetch[0] = run.draw[0].arg;
    item.prefetch[1] = run.draw[0].prefetch1;
  } else {
    item.prefetch1_lines = 0;
    item.plain = &RunRingNothing;
    item.prefetch[0] = item.prefetch[1] = nullptr;
  }
  if (wake)
    PublishRingSlot(slot, pos, true);
  else
    slot->seq.store(pos + 1, std::memory_order_release);
}
// In any push to the render ring, once it has its place 'pos': the drawing thread's open run in front of it closed and
// published, so that nothing pushed now is overtaken by a draw the run takes later.
// renut-ultimate (audit, 2026-12-15): after the claim, not before it: the drawing thread may have claimed a run's place and
// not yet shown the run (RegisterOpenRun) when this looked, this push then took a later place, and the run went on
// taking draws in front of it (tools/tests/ring_draw_runs_test.py found one in 240,000 draws). Now either this sees the
// run, or the drawing thread sees this claim and keeps that run to the draw at hand.
[[gnu::noinline]] void ForgetOpenRun(uint64_t open) {
  g_open_run.compare_exchange_strong(open, 0, std::memory_order_acq_rel);
}
[[gnu::always_inline]] inline void CloseEarlierRun(uint64_t pos) {
  if (!g_ring_runs) [[likely]]
    return;
  const uint64_t open = g_open_run.load(std::memory_order_seq_cst);
  // (Port 1651: closed already, by the drawing thread as it was full, and still named: not looked at again.)
  if (open && open - 1 < pos && !CloseRingRun(open - 1, RingRunOwnerIsMe() ? 1 : 2, true))
    ForgetOpenRun(open);
}
// renut-ultimate (audit, 2026-12-15): the run at 'pos' into g_open_run, whatever stands there closed first. While the drawing
// thread changes, the old one may still be opening a run: a plain store let the one name hide the other run, which no push
// closed any more, so that a later draw of it went before an item pushed ahead of it (tools/tests/ring_draw_runs_test.py: 2
// draws in 433 changes). At most one run is open and named now, and a draw is in no other. False when another push has
// taken a place after the run's already: it may not have seen the run (CloseEarlierRun), so the run takes one draw only.
// Port 1651: the name of a closed run is replaced as it stands, in one exchange, not emptied first by another. 'last' is this thread's last
// run's (position + 1), closed since: the usual one to stand here, as CloseFullRun leaves it.
bool RegisterOpenRun(uint64_t pos, uint64_t last) {
  for (;;) {
    uint64_t open = g_open_run.load(std::memory_order_acquire);
    if (open && open != last) [[unlikely]]
      CloseRingRun(open - 1, 2, true);  // (false: one the render thread closed before it stood there)
    if (g_open_run.compare_exchange_strong(open, pos + 1, std::memory_order_seq_cst))
      return g_enqueue.load(std::memory_order_seq_cst) == pos + 1;
  }
}
// Port 1413 (host code round, 2026-12-27): RingRunAppend in parts: the append itself in line in the push, the rest apart.
// The draw into this thread's open run: false (and nothing done) with none open or one of another function, and when
// another thread or the render thread has closed it (it is forgotten then: a new run). Port 1651: the draw that makes it 'limit' is counted and
// the run closed in the one exchange (CloseFullRun made a second one).
[[gnu::always_inline]] inline bool AppendToOpenRun(RingRunState &mine, void (*fn)(void *), void *arg, const void *prefetch1,
                                                   uint8_t lines, uint32_t limit) {
  RingDrawRun *const run = mine.run;
  if (!run || run->fn != fn) [[unlikely]]
    return false;
  uint64_t expect = mine.state;
  // renut-ultimate (audit, 2026-12-15): looked at before the draw goes in: a thread replaced as the drawing thread while
  // it was here may find the slot holding a later owner's run. (The exchange below takes this line anyway.)
  // Port 1413: relaxed, and the exchange's success a release alone: nothing is read here that another thread wrote, and
  // the value both must find is the one this thread stored last, so an acquire had no store to pair with.
  if (LoadWord(run->state) != expect) [[unlikely]] {
    mine.Name(nullptr, std::memory_order_release);  // (as below: one store for both)
    return false;
  }
  const uint32_t k = uint32_t(expect & kRunCount);
  run->draw[k].arg = arg;
  run->draw[k].prefetch1 = prefetch1;
  run->lines[k] = lines;
  const uint64_t next = expect + 1 + (k + 1 >= limit ? kRunClosed : 0);
  // Port 1654: an exchange with release waits here until every store before it is through, and those are the draw's whole capture, often on
  // lines from memory (the level's profile: 11 of this function's 16 samples stood behind it). The order goes to a store of its own, which the
  // store buffer takes along; the exchange only decides whether the run was still open. A run that this thread closes itself, all but a
  // few, is published with release (PublishRun), so its reader needs no more.
  bool counted;
  if (mine.apart) [[likely]] {
    run->written.store(k + 1, std::memory_order_release);
    counted = run->state.compare_exchange_strong(expect, next, std::memory_order_relaxed, std::memory_order_relaxed);
  } else {  // (A/B 1153's half as before, or without renut_ring_run_late_guard: a late draw's 'written' would hold up another thread's run)
    counted = run->state.compare_exchange_strong(expect, next, std::memory_order_release, std::memory_order_relaxed);
  }
  if (!counted) [[unlikely]] {
    mine.Name(nullptr, std::memory_order_release);  // (port 1296: after the stores above, which came too late)
    return false;
  }
  mine.state = next;
  return true;
}
// This thread's run, full and closed with its last draw: published. (Port 1651: g_open_run still names it: the next run replaces that.)
[[gnu::noinline]] void CloseFullRun(RingRunState &mine) {
  RingDrawRun *const run = mine.run;
  mine.Name(nullptr, std::memory_order_relaxed);
  const uint32_t count = uint32_t(mine.state & kRunCount);
  mine.full.store(mine.full.load(std::memory_order_relaxed) + (uint64_t(1) << 32 | count), std::memory_order_relaxed);
  PublishRun(*run, (mine.state >> 8) - 1, count, true);
}
// The push's usual way: into the open run of this thread, when it is the drawing thread and has one.
[[gnu::always_inline]] inline bool RingRunAppendOpen(void (*fn)(void *), void *arg, const void *prefetch1, uint8_t lines,
                                                     uint32_t limit) {
  const uintptr_t owner = LoadWord(g_ring_run_owner);
  if ((owner & ~(kRunStates - 1)) != ThreadKey()) [[unlikely]]
    return false;
  RingRunState &mine = g_ring_run_states[owner & (kRunStates - 1)];
  if (!AppendToOpenRun(mine, fn, arg, prefetch1, lines, limit)) [[unlikely]]
    return false;
  if (mine.state & kRunClosed) [[unlikely]]
    CloseFullRun(mine);  // (a run with a limit of its own takes one draw: RingRunAppend closed it)
  return true;
}
// Port 1296: TakeRunOwner with renut_ring_run_late_guard: this thread takes over from 'owner' with the state it has for good.
uintptr_t TakeRunOwnerGuarded(uintptr_t owner) {
  const uintptr_t me = ThreadKey();
  uint32_t index = 0;  // (the states are taken in order and kept, so a thread's own stands before the first free one)
  for (; index < kRunStates; ++index) {
    uintptr_t thread = g_ring_run_states[index].thread.load(std::memory_order_acquire);
    if (thread == me || (!thread && g_ring_run_states[index].thread.compare_exchange_strong(thread, me, std::memory_order_acq_rel)))
      break;
  }
  if (index == kRunStates) {  // (more threads than states have drawn: this one's draws go on into slots of their own)
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
      RGPU_WARN("Render ring: {} threads have drawn, the next one's draws go without runs (renut_ring_run_late_guard)", kRunStates);
    g_ring_run_others.store(0, std::memory_order_relaxed);
    return 0;
  }
  RingRunState &mine = g_ring_run_states[index];
  mine.Name(nullptr, std::memory_order_relaxed);  // (this thread is in no append: what it named is over)
  mine.state = 0;  // (port 1651: RegisterOpenRun closes whatever is named)
  const uintptr_t next = me | index;
  if (!g_ring_run_owner.compare_exchange_strong(owner, next, std::memory_order_seq_cst))
    return 0;
  // Sequentially consistent, against OpenRingRun: either this sees the run a replaced thread has named, or that thread sees that
  // it is the drawing thread no more and does not open it. No state but this one names another run from here on.
  uint64_t others = 0;
  for (uint32_t i = 0; i < kRunStates; ++i)
    if (i != index && g_ring_run_states[i].Named(std::memory_order_seq_cst))
      others |= uint64_t(1) << i;
  mine.others = others;
  mine.guard = true;
  g_ring_run_others.store(0, std::memory_order_relaxed);
  g_ring_run_turns.fetch_add(1, std::memory_order_relaxed);
  return next;
}
// Port 1296: a state of 'mine.others' still names 'run': its thread may be about to write into it. One that names none any more is
// through with the last it named (the release it was given up with) and is not asked again.
[[gnu::noinline]] bool RunNamedByOther(RingRunState &mine, const RingDrawRun *run) {
  for (uint64_t left = mine.others; left; left &= left - 1) {
    const RingDrawRun *const named = g_ring_run_states[std::countr_zero(left)].Named(std::memory_order_acquire);
    if (named == run)
      return true;
    if (!named)
      mine.others &= ~(left & -left);
  }
  return false;
}
// This thread is not the drawing thread ('owner'): its new owner word when it becomes it now, 0 when it does not.
[[gnu::noinline]] uintptr_t TakeRunOwner(uintptr_t owner) {
  const uint32_t turns = RunOwnerTurns();
  if (owner && (turns == UINT32_MAX || g_ring_run_others.fetch_add(1, std::memory_order_relaxed) + 1 < turns))
    return 0;
  if (REXCVAR_GET(renut_ring_run_late_guard)) [[likely]]  // (read as it is: only a change of the drawing thread comes here)
    return TakeRunOwnerGuarded(owner);
  // (The last owner pushed none for that many draws; its open run, if any, was closed by the pushes since.)
  const uintptr_t next = ThreadKey() | (owner ? ((owner & (kRunStates - 1)) + 1) & (kRunStates - 1) : 0);
  if (!g_ring_run_owner.compare_exchange_strong(owner, next, std::memory_order_acq_rel))
    return 0;
  // renut-ultimate (audit, 2026-12-15): its state emptied once it is the owner, not before the exchange: two threads
  // at the turn together name the same state, and the one that lost emptied it under the one that had won.
  RingRunState &mine = g_ring_run_states[next & (kRunStates - 1)];
  mine.Name(nullptr, std::memory_order_relaxed);
  mine.state = 0;
  mine.limit = UINT32_MAX;
  g_ring_run_others.store(0, std::memory_order_relaxed);
  g_ring_run_turns.fetch_add(1, std::memory_order_relaxed);
  return next;
}
// Port 1296: a draw into the claimed slot by itself, as QueuePlainSlot's push has it.
[[gnu::noinline]] void PublishDrawAlone(RingSlot *slot, uint64_t pos, void (*fn)(void *), void *arg, const void *prefetch1, uint8_t lines) {
  CloseEarlierRun(pos);
  Item &item = slot->item;
  item.locked = true;
  item.prefetch[0] = arg;
  item.prefetch[1] = prefetch1;
  item.prefetch1_lines = lines;
  item.plain = fn;
  item.arg = arg;
  PublishRingSlot(slot, pos, true);
}
// A new run for this thread's draws of 'fn', at the place its slot was claimed: kNoRun when none could be; kDrawnAlone (port 1296):
// the slot took the draw itself, no run.
enum class NewRun { kNoRun, kOpen, kDrawnAlone };
NewRun OpenRingRun(RingRunState &mine, uintptr_t owner, void (*fn)(void *), void *arg, const void *prefetch1, uint8_t lines) {
  uint64_t pos;
  RingSlot *const slot = ClaimRingSlot(pos);
  if (!slot)
    return NewRun::kNoRun;
  // Port 1651: the next run by number, and the one after it asked for, for writing (into the L2: it is wanted some ten draws on).
  const uint32_t number = g_ring_run_next.fetch_add(1, std::memory_order_relaxed) & (kRingSlots - 1);
  RingDrawRun &fresh = g_ring_runs[number];
  if (banjo::renut_gpu::g_ab_off_plain != 1151) {
    const char *const ahead = reinterpret_cast<const char *>(&g_ring_runs[(number + 1) & (kRingSlots - 1)]);
    for (int line = 0; line < 4; ++line)
      __builtin_prefetch(ahead + 64 * line, 1, 2);
  }
  // The run that stood there was opened as many runs ago as there are slots, so at least as many places before, and is over: its slot is
  // this one or was given back before it. (But for two threads that open runs at once, in the other order than their places.)
  const uint64_t stood = LoadWord(fresh.state) >> 8;
  const bool taken = stood && int64_t(pos + 1 - stood) < int64_t(kRingSlots);
  // Port 1296: named, then the owner looked at (TakeRunOwnerGuarded has the other half); nobody has seen this run yet.
  mine.Name(&fresh, std::memory_order_seq_cst);
  if (taken || (mine.guard && (g_ring_run_owner.load(std::memory_order_seq_cst) != owner || (mine.others && RunNamedByOther(mine, &fresh))))) [[unlikely]] {
    mine.Name(nullptr, std::memory_order_relaxed);
    PublishDrawAlone(slot, pos, fn, arg, prefetch1, lines);
    return NewRun::kDrawnAlone;
  }
  const uint64_t state = (pos + 1) << 8;
  fresh.fn = fn;
  mine.apart = mine.guard && g_push_look.count_apart;
  fresh.written.store(mine.apart ? 0 : kWrittenAll, std::memory_order_relaxed);  // port 1654: before the state, by which others come to look at it
  slot->run.store(number, std::memory_order_relaxed);  // (before the state and the name, by which others come to look at it)
  fresh.state.store(state, std::memory_order_release);
  mine.limit = RegisterOpenRun(pos, mine.state >> 8) ? UINT32_MAX : 1u;
  mine.state = state;
  if (g_ring_run_others.load(std::memory_order_relaxed)) [[unlikely]]  // pgr3-nx: the owner still draws
    g_ring_run_others.store(0, std::memory_order_relaxed);
  return NewRun::kOpen;
}
// The drawing thread's draw into its run (a new one claimed when none is open): false when this thread is not the
// drawing thread or no slot could be claimed (the caller pushes the draw as before).
[[gnu::noinline]] bool RingRunAppend(void (*fn)(void *), void *arg, const void *prefetch1, uint8_t lines) {
  uintptr_t owner = g_ring_run_owner.load(std::memory_order_relaxed);
  if ((owner & ~(kRunStates - 1)) != ThreadKey()) [[unlikely]] {
    owner = TakeRunOwner(owner);
    if (!owner)
      return false;
  }
  RingRunState &mine = g_ring_run_states[owner & (kRunStates - 1)];
  for (int attempt = 0; attempt < 3; ++attempt) {
    if (const RingDrawRun *const run = mine.run; !run) {
      const NewRun opened = OpenRingRun(mine, owner, fn, arg, prefetch1, lines);
      if (opened != NewRun::kOpen)
        return opened == NewRun::kDrawnAlone;
    } else if (run->fn != fn) {
      mine.Name(nullptr, std::memory_order_relaxed);
      CloseRingRun((mine.state >> 8) - 1, 1, true);
      continue;
    }
    if (AppendToOpenRun(mine, fn, arg, prefetch1, lines, std::min(mine.limit, g_push_hot.on ? g_push_hot.run_limit : RingRunLimit()))) {  // (A/B 611)
      if (mine.state & kRunClosed)
        CloseFullRun(mine);
      return true;
    }
  }
  return false;
}

template <typename Fill>
[[gnu::hot]] bool PushRingWith(Fill &&fill, bool draw) {
  // ssasr-nx (2026-11-27, the thread batch T1): the submit ring first, while it is on (the worker pushes here itself).
  if (SubmitRouted())
    return SubmitPushWith(fill, draw, nullptr);
  return PushSlotWith(fill, draw);
}
// Port 1652: the render ring's half of it: no submit worker (g_push_config.submit), or its own push.
template <typename Fill>
[[gnu::always_inline]] inline bool PushSlotWith(Fill &&fill, bool draw) {
  uint64_t pos;
  RingSlot *const slot = ClaimRingSlot(pos);
  if (!slot)
    return false;
  CloseEarlierRun(pos);  // pgr4-nx (A/B 530)
  fill(slot->item);
  PublishRingSlot(slot, pos, draw);
  return true;
}

// ssasr-nx (2026-11-26, batch 4 #1): the ring's push of a ready item (Push's and PushPlain's).
void PushItem(Item &&item, bool draw) {
  if (g_accepting.load(std::memory_order_acquire) && PushRing(std::move(item), draw))
    return;
  Execute(item);  // stopping, or the render thread's own item in a full ring: run here, as Push does
}

// Port 1652: an item the ring did not take (stopping, or the render thread's own in a full ring), run here as PushItem does.
template <typename Fill>
[[gnu::cold, gnu::noinline]] void RunHere(const Fill &fill) {
  Item item;
  fill(item);
  Execute(item);
}

void Push(std::function<void()> work, bool locked, const void *prefetch0 = nullptr,
          const void *prefetch1 = nullptr, bool draw = false) {
  BeforePush();  // vivapinata-nx (2026-11-11): a held tile run goes in first
  if (!g_started.load(std::memory_order_acquire)) [[unlikely]]
    Start();  // bangaio-nx (2026-10-29, v6): only until it has run (g_started; acquire since port 105's ring)
  if (g_direct)  // port 1800
    return DirectPush([&work, locked](Item &item) {
      item.work = MakeWork(std::move(work));
      item.locked = locked;
    });
  if (LockfreeOn()) {  // dishonored-nx (port 105, dishonored_renut_lockfree_queue)
    Item item{MakeWork(std::move(work)), locked, false, 0, {prefetch0, prefetch1}};  // (0: A/B 519's lines)
    if (g_accepting.load(std::memory_order_acquire) && PushRing(std::move(item), draw))
      return;
    // Stopping, or the render thread's own item in a full ring: run here, as a push while stopping did.
    Execute(item);
    return;
  }
  {
    std::unique_lock lock(g_mutex);
    // (Work queued by the render thread's own work runs after it.)
    if (g_running && !g_stopping) {
      g_queue.push_back({MakeWork(std::move(work)), locked, false, 0, {prefetch0, prefetch1}});
      ++g_items_queued;
      // banjo-nx (from sa2-nx) (banjo_renut_wake_batch): a draw wakes a sleeping render thread once enough are queued.
      const bool wake = (g_render_waiting && (!draw || g_queue.size() >= WakeBatch())) ||
                        !banjo::renut_gpu::QueueNotifyIdleOn();
      lock.unlock();
      if (wake)
        g_work_cv.notify_one();
      return;
    }
  }
  // Shutting down: nothing takes work any more, so run it here.
  Item item{MakeWork(std::move(work)), locked, false, 0, {}};
  Execute(item);
}

// ssasr-nx (2026-11-27, the thread batch T1): the submit worker's loop. The positions in order: an item's 'pre' (a
// staged capture finished: queued.cpp), then the render ring's push (its publish and its wakes, T6). While anyone
// waits for the render thread (a frame's, a fence's, Drain), every item it hands on wakes the render thread (a draw no
// longer waits for its wake batch: the waiter's WakeForWaitLocked looked at the render ring before the item was in it).
// With the ring empty it says it is going to sleep, looks once more, and sleeps (the render thread's protocol, RunRing).
void SubmitRun() {
#if defined(__SWITCH__) && defined(__aarch64__)
  g_submit_region.store(ThreadRegion(), std::memory_order_relaxed);
#endif
  t_submit_worker = true;
  banjo::renut_gpu::OnSubmitWorkerStart(REXCVAR_GET(ssasr_submit_worker_core));
  uint64_t pos = g_sub_dequeue.load(std::memory_order_relaxed);
  static const int spin_us = REXCVAR_GET(prototype_submit_spin_us);  // port 675
  for (;;) {
    // Port 675 (prototype-nx, 2026-12-06, run98: the drawing thread woke this worker ~2,100 times a second, each a
    // kernel call on the thread that limits the frame): with the ring empty the worker first looks at it for a few
    // microseconds (its own core), so the next draw usually finds it awake and wakes nobody.
    if (spin_us > 0 && !SubReady(pos)) {
      const Clock::time_point until = Clock::now() + std::chrono::microseconds(spin_us);
      do {
        for (int i = 0; i < 32 && !SubReady(pos); ++i) {
#if defined(__aarch64__)
          __asm__ volatile("yield");
#endif
        }
      } while (!SubReady(pos) && !g_sub_stop.load(std::memory_order_acquire) && Clock::now() < until);
    }
    if (!SubReady(pos)) {
      g_sub_waiting.store(true, std::memory_order_seq_cst);
      g_sub_sleeps.fetch_add(1, std::memory_order_relaxed);
#if defined(__SWITCH__)
      if (AddressWakeOn()) {
        for (;;) {
          const uint32_t word = g_sub_wake_word.load(std::memory_order_seq_cst);
          if (SubReadySc(pos) || g_sub_stop.load(std::memory_order_acquire))
            break;
          RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t *>(&g_sub_wake_word), word, 2'000'000);
        }
      } else
#endif
      {
        std::unique_lock lock(g_sub_mutex);
        while (!SubReadySc(pos) && !g_sub_stop.load(std::memory_order_acquire))
          g_sub_cv.wait_for(lock, std::chrono::milliseconds(2));
      }
      g_sub_waiting.store(false, std::memory_order_relaxed);
      if (!SubReady(pos)) {
        if (g_sub_stop.load(std::memory_order_acquire))
          break;
        continue;
      }
    }
    do {
      SubSlot &slot = g_sub_ring[pos & (kSubSlots - 1)];
      Item item = std::move(slot.item);
      void (*const pre)(void *) = slot.pre;
      slot.item.plain = nullptr;
      slot.item.arg = nullptr;
      slot.pre = nullptr;
      slot.seq.store(pos + kSubSlots, std::memory_order_release);
      ++pos;
      g_sub_dequeue.store(pos, std::memory_order_relaxed);
      if (pre == &RunMarker) {  // ssasr-nx (the thread batch F3): a draw run, each draw handed on as its own item
        DrawRun *const run = static_cast<DrawRun *>(item.arg);
        for (u32 k = 0; k < run->count; ++k) {
          void *const arg = run->draw[k].arg;
          if (run->pre) {
            run->pre(arg);
            g_sub_pre_count.fetch_add(1, std::memory_order_relaxed);
          }
          Item each;
          each.locked = true;
          each.prefetch[0] = arg;
          each.prefetch[1] = run->draw[k].prefetch1;
          each.plain = run->fn;
          each.arg = arg;
          const bool draw_each = g_done_waiters.load(std::memory_order_seq_cst) == 0;
          if (!(g_accepting.load(std::memory_order_acquire) && PushRing(std::move(each), draw_each)))
            Execute(each);
        }
        run->count = 0;
        g_runs_done.fetch_add(1, std::memory_order_release);
        g_sub_forwarded.store(pos, std::memory_order_release);
        continue;
      }
      if (pre) {
        pre(item.arg);
        g_sub_pre_count.fetch_add(1, std::memory_order_relaxed);
      }
      const bool draw = item.submit_draw && g_done_waiters.load(std::memory_order_seq_cst) == 0;
      item.submit_draw = false;
      if (!(g_accepting.load(std::memory_order_acquire) && PushRing(std::move(item), draw)))
        Execute(item);  // stopping: run here, as a push while stopping does
      g_sub_forwarded.store(pos, std::memory_order_release);
    } while (SubReady(pos));
    // A waiter that counted itself after this batch's last look at g_done_waiters (it woke this thread before counting:
    // QueueFrame, Drain, the fence waits): the render thread, asleep with items, is woken now rather than at its slice.
    if (g_done_waiters.load(std::memory_order_seq_cst) > 0 && g_waiting.load(std::memory_order_seq_cst) &&
        RingReady(g_dequeue.load(std::memory_order_relaxed)) && TakeRenderWake()) {  // port 1177
      if (AddressWakeOn()) {
        WakeRenderAddress();
      } else {
        {
          std::lock_guard lock(g_mutex);
        }
        g_work_cv.notify_one();
      }
    }
  }
}

// Start's part (under g_mutex, before the render ring accepts): the ring, each slot free for its position, and the
// worker; then pushes are routed to it.
void StartSubmitWorker() {
  if (!LockfreeOn() || !REXCVAR_GET(ssasr_submit_worker))
    return;
  g_sub_ring = new SubSlot[kSubSlots];
  for (uint64_t i = 0; i < kSubSlots; ++i)
    g_sub_ring[i].seq.store(i, std::memory_order_relaxed);
  if (REXCVAR_GET(ssasr_draw_runs)) {  // ssasr-nx (the thread batch F3)
    g_runs = new DrawRun[kRuns];
    rex::kernel::SetGuestBlockHook(&FlushRunBeforeBlock);
  }
  banjo::renut_gpu::StartLongLivedThread(SubmitRun, 256 * 1024);
  g_push_config.submit = true;
  RGPU_INFO("Submit worker started (ssasr_submit_worker): the game's pushes go through it to the render thread{}",
            g_runs ? fmt::format("; staged draws in runs of up to {} (ssasr_draw_runs)", kRunDraws) : std::string());
}

// A thread about to wait for the render thread (WakeForWaitLocked): a sleeping worker with items is woken (it then
// hands them on with a wake each, g_done_waiters being counted by then or soon after: the 2 ms slices bound the rest).
void WakeSubmitForWait() {
  if (g_push_config.submit && g_sub_waiting.load(std::memory_order_seq_cst) &&
      SubReady(g_sub_dequeue.load(std::memory_order_relaxed)))
    WakeSubmit();
}

// Waits until the worker has handed on every push claimed so far (Drain's first half).
void DrainSubmit() {
  if (!g_push_config.submit || !SubmitRouted())
    return;
  const uint64_t target = g_sub_enqueue.load(std::memory_order_acquire);
  while (g_sub_forwarded.load(std::memory_order_acquire) < target) {
    if (g_sub_waiting.load(std::memory_order_seq_cst))
      WakeSubmit();
    std::this_thread::yield();
  }
}

} // namespace

bool RenderWakeOnce() {  // port 1177
  return WakeOnceOn();
}

// ssasr-nx (2026-11-27, the thread batch T1)
bool SubmitWorkerOn() {
  if (DirectOn())  // port 1800
    return false;
  static const bool on = REXCVAR_GET(ssasr_submit_worker) && REXCVAR_GET(dishonored_renut_lockfree_queue);
  return on;
}

// Port 1800
bool DirectOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(renut_direct)); });
}
bool OnRenderThread() { return Rendering(); }
bool Started() { return g_started.load(std::memory_order_acquire); }  // port 2004
bool HoldsDraws() { return HeldMost() != 0; }  // port 1823
bool HoldsDrawsEver() { return HeldKey() != 0; }
// Port 1871: FinishHeld inside QueuePlainHeld, which has the turn for a short hold already: that goes on as a usual one meanwhile.
[[gnu::cold, gnu::noinline]] static void FinishWithin(direct::Key me) {
  do {
    g_turn.Stay(me);
    {
      const DirectWork work;
      RunWaiting();
    }
    g_turn.Shorten(me);
  } while (g_turn.Left());
}
void FinishHeld() {  // port 1815
  if (!g_direct || Rendering())
    return;
  if (const direct::Key me = ThisThread(); g_turn.MineShort(me))
    return FinishWithin(me);
  DirectFinish();
}
void RunFullRow(direct::Key me) { HoldFull(me); }  // port 1871
void HoldPass(void (*fn)(void *), void *arg) {  // port 1824
  const uint32_t most = g_push_look.hold;
  if (!g_direct || !most) [[unlikely]]
    return QueuePlain(fn, arg);
  BeforePush();
  HoldDraw(static_cast<const char *>(arg) + 128, fn, arg, 1, most);
}
// Port 1811 (2026-12-27): what one draw needs of these two and no more: the mode and the held things are the draw's own look (UsualDirect),
// the holder's counts lie on the turn's line (four lines before), and only the look behind Done has an order of its own.
bool BeforeDirect() {
  if (!g_direct)
    return false;
  BeforePush();
  return true;
}
// Port 1814 (2026-12-27): the same mutex as everybody's (State().mutex), taken and given back in line (rex/thread/mutex_in_line.h: the library's was
// four functions on four lines each way), its word kept on the turn's line: nothing else of the state is read for it. A mutex somebody holds or
// waits for, and the first time: the library's way. The turn's holder.
[[gnu::cold, gnu::noinline]] void LockForDirect() {
  rex::thread::Lock(State().mutex);
#ifdef REX_MUTEX_IN_LINE
  if (rex::thread::g_mutex_in_line)
    g_turn.spent.lock = rex::thread::LockWord(State().mutex);
#endif
}
[[gnu::cold, gnu::noinline]] void UnlockForDirect() { rex::thread::Unlock(State().mutex); }
// (what other threads, or a draw itself, left: seldom, and out of line, so that the two below need no frame)
[[gnu::cold, gnu::noinline]] void DirectRunLeft() { g_turn.RunLeft(RunLeft); }
[[gnu::noinline]] void DirectRunWaiting() { RunWaiting(); }
bool BeginDirect() {
  if (!g_turn.Try(ThisThread())) [[unlikely]]
    return false;
  DirectBegun();
  if (g_turn.Waiting()) [[unlikely]]
    DirectRunWaiting();
  g_turn.spent.Count();
#ifdef REX_MUTEX_IN_LINE
  if (uint32_t *const word = g_turn.spent.lock; word && rex::thread::ChangeLockWord(word, 0, rex::thread::LockTag())) [[likely]]
    return true;
#endif
  LockForDirect();
  return true;
}
void EndDirect() {
#ifdef REX_MUTEX_IN_LINE
  if (uint32_t *const word = g_turn.spent.lock; !word || !rex::thread::ChangeLockWord(word, rex::thread::LockTag(), 0)) [[unlikely]]
#endif
    UnlockForDirect();
  if (g_turn.LeftHere()) [[unlikely]]  // (what the draw itself has pushed)
    DirectRunLeft();
  DirectEnded();
  g_turn.Done();
  if (g_turn.Left()) [[unlikely]]
    DirectSweep(ThisThread());
}

bool SetterLogOn() {  // ssasr-nx (2026-11-27, the thread batch F1)
  static const bool on = SubmitWorkerOn() && REXCVAR_GET(ssasr_setter_log);
  return on;
}

void QueuePrefetchedPlainPre(const void *prefetch0, const void *prefetch1, void (*fn)(void *), void *arg,
                             void (*pre)(void *)) {
  if (!g_started.load(std::memory_order_acquire)) [[unlikely]]
    Start();
  if (g_direct && !pre) {  // port 1800 (no worker: 'pre' is never given)
    BeforePush();
    return DirectPlain(fn, arg);
  }
  // ssasr-nx (2026-11-27, the thread batch F3): into the drawing thread's run (prefetch0 is the capture: 'arg').
  if (g_runs && pre && prefetch0 == arg && SubmitRouted() && g_accepting.load(std::memory_order_acquire)) {
    if (!RunOwnerIsMe()) {
      uintptr_t none = 0;
#if defined(__SWITCH__) && defined(__aarch64__)
      g_run_owner.compare_exchange_strong(none, ThreadRegion(), std::memory_order_relaxed);
#else
      if (g_run_owner.compare_exchange_strong(none, 1, std::memory_order_relaxed))
        t_run_owner = true;
#endif
    }
    if (RunOwnerIsMe()) {
      BeforePush();  // (the hooks' held work is a push of its own: it publishes this thread's open run before it)
      if (g_run_slot) {
        const DrawRun &open = g_runs[g_run_next % kRuns];
        if (open.fn != fn || open.pre != pre)
          FlushRun();
      }
      if (!g_run_slot) {
        while (g_run_next - g_runs_done.load(std::memory_order_acquire) >= kRuns) {
          if (g_sub_waiting.load(std::memory_order_seq_cst))
            WakeSubmit();
          std::this_thread::yield();
        }
        DrawRun &fresh = g_runs[g_run_next % kRuns];
        fresh.fn = fn;
        fresh.pre = pre;
        fresh.count = 0;
        g_run_slot = SubmitClaim(g_run_pos);
      }
      DrawRun &run = g_runs[g_run_next % kRuns];
      run.draw[run.count].arg = arg;
      run.draw[run.count].prefetch1 = prefetch1;
      if (++run.count == kRunDraws)
        FlushRun();
      return;
    }
  }
  if (!pre || !SubmitRouted() || !g_accepting.load(std::memory_order_acquire)) {
    if (pre)
      pre(arg);  // (the worker is off, or this thread is not routed: finished here, then queued as before)
    QueuePrefetchedPlain(prefetch0, prefetch1, fn, arg);
    return;
  }
  BeforePush();
  const auto fill = [&](Item &slot_item) {
    slot_item.locked = true;
    slot_item.prefetch[0] = prefetch0;
    slot_item.prefetch[1] = prefetch1;
    slot_item.plain = fn;
    slot_item.arg = arg;
  };
  SubmitPushWith(fill, true, pre);
}

std::string SubmitWorkerReport() {
  if (!g_push_config.submit)
    return std::string();
  return fmt::format("; submit worker: {} items handed on, {} captures finished, {} sleeps, {} wakes, {} full waits{}",
                     g_sub_forwarded.load(std::memory_order_relaxed), g_sub_pre_count.load(std::memory_order_relaxed),
                     g_sub_sleeps.load(std::memory_order_relaxed), g_sub_wakes.load(std::memory_order_relaxed),
                     g_sub_full.load(std::memory_order_relaxed),
                     g_runs ? fmt::format("; draw runs: {} published, {} draws in them",
                                          g_runs_published.load(std::memory_order_relaxed),
                                          g_run_draws.load(std::memory_order_relaxed))
                            : std::string());
}

constinit PushLook g_push_look;  // port 1413
constinit direct::TurnWords g_turn_words;  // port 1871 (held_push.h)
direct::HeldDraws g_held;                  // port 1823 (direct_batch.h)

void SetBeforePushHook(void (*hook)(), const std::atomic<bool> *armed) {
  g_push_hot.hook1_armed = armed;  // port 1582
  g_push_hot.hook1 = hook != nullptr;  // pgr4-nx (2026-12-11, A/B 611)
  g_before_push.store(hook, std::memory_order_relaxed);
  DropUsualPush();  // port 1413
}

void SetBeforePushHook3(void (*hook)(), const std::atomic<bool> *armed) {  // port 796
  g_before_push3_armed = armed;
  g_before_push3.store(hook, std::memory_order_relaxed);
  g_push_hot.hook3 = hook != nullptr && armed != nullptr;
  DropUsualPush();  // port 1413
}

void SetBeforePushHook2(void (*hook)(), const std::atomic<bool> *armed) {
  g_push_hot.hook2_armed = armed;  // pgr4-nx (2026-12-11, A/B 611)
  g_push_hot.hook2 = hook != nullptr;
  g_before_push2.store(hook, std::memory_order_relaxed);
  DropUsualPush();  // port 1413
}

void RefreshPushHot() {  // pgr4-nx (2026-12-11, A/B 611): once a frame (queued.cpp's RefreshDrawHot)
  static const bool key = REXCVAR_GET(renut_push_hot_line);
  PushHot &h = g_push_hot;
  h.plain = ::ssasr::host50::On(1) && LockfreeOn();
  h.runs = RingDrawRunsOn();
  h.run_limit = RingRunLimit();
  h.on = key && g_started.load(std::memory_order_acquire) && banjo::renut_gpu::g_ab_off_plain != 611;
  // renut-ultimate (2026-12-18, Katamari's draw thread; renut_push_started_line, A/B 709): QueuePrefetchedPlain's
  // acquire load of g_started at every push (an LDARB on a line of its own) answered from this line once it is true:
  // g_started is set once and never cleared, and this thread's own acquire load above saw it.
  static const bool started_key = REXCVAR_GET(renut_push_started_line);
  h.started = started_key && !banjo::renut_gpu::H30AbOff(banjo::renut_gpu::g_ab_off_plain, 709) && g_started.load(std::memory_order_acquire);
  // Port 1413: all of QueuePlainOther's looks at once (h.on: the ring has started), and no hook but the two whose flags
  // the push looks at itself.
  PushLook &look = g_push_look;
  const uint32_t changes = g_push_look_changes.load(std::memory_order_seq_cst);
  look.run_limit = h.run_limit;
  look.count_apart = banjo::renut_gpu::g_ab_off_plain != 1153;  // port 1654 (taken as a run is opened)
  const bool flags_say = (!h.hook1 || h.hook1_armed == &look.run_held) && (!h.hook2 || h.hook2_armed == &look.twin_held) &&
                         (!h.hook3 || g_before_push3_armed == &look.clears_held);
  look.usual.store(h.on && h.plain && h.runs && g_ring_runs && !g_push_config.submit && !::ssasr::host50::CensusOn() &&
                       g_accepting.load(std::memory_order_acquire) && flags_say,
                   std::memory_order_seq_cst);
  look.direct.store(flags_say && g_started.load(std::memory_order_acquire) && g_direct, std::memory_order_seq_cst);  // port 1811
  look.hold = uint16_t(HeldMost());  // port 1823
  static const bool passes_key = REXCVAR_GET(renut_direct_hold_passes);
  look.hold_passes = look.hold && passes_key && banjo::renut_gpu::g_ab_off_plain != 1244;  // port 1824
  look.no_kick_copies = !SasrtKickNotesOn();  // port 1888 (read at start)
  cold_start::SetPassCode(g_direct && look.hold_passes);  // port 1889
  static const bool release_key = REXCVAR_GET(renut_direct_one_release);
  look.hold_release = release_key && banjo::renut_gpu::g_ab_off_plain != 1232;  // port 1818
  static const bool word_key = REXCVAR_GET(renut_direct_one_word);
  look.hold_both.store(look.direct.load(std::memory_order_relaxed) && look.hold && look.hold_release && word_key && banjo::renut_gpu::g_ab_off_plain != 1281,
                       std::memory_order_seq_cst);  // port 1871
  if (g_push_look_changes.load(std::memory_order_seq_cst) != changes) [[unlikely]] {  // (see DropUsualPush)
    look.usual.store(false, std::memory_order_seq_cst);
    look.direct.store(false, std::memory_order_seq_cst);
    look.hold_both.store(false, std::memory_order_seq_cst);
  }
}

void RunBeforePushHook(int which) {
  if (void (*hook)() = (which == 2 ? g_before_push2 : g_before_push).load(std::memory_order_relaxed))
    hook();
}

void Queue(std::function<void()> work) {
  Push(std::move(work), true);
}

// (With the submit worker: PushItem's way.)
[[gnu::cold, gnu::noinline]] static bool PushPlainRouted(void (*fn)(void *), void *arg) {
  Item item;
  item.plain = fn;
  item.arg = arg;
  return PushRing(std::move(item), false);
}
void QueuePlain(void (*fn)(void *), void *arg) {
  if (g_direct) {  // port 1800 (true only once Start has run)
    BeforePush();
    return DirectPlain(fn, arg);
  }
  if (!::ssasr::host50::On(1) || !LockfreeOn()) [[unlikely]]  // (QueuePlainOther's test: a plain item is the ring's)
    return Push([fn, arg] { fn(arg); }, true);
  BeforePush();
  if (!g_started.load(std::memory_order_acquire)) [[unlikely]]
    Start();
  // Port 1652: straight into the slot (an item was made here, moved there and destroyed). 'arg' is a capture where it is not null (a clear's, a
  // resolve's): its lines are asked for ahead as a draw's are, those a clear and a resolve read first among them.
  const auto fill = [fn, arg](Item &item) {
    item.locked = true;
    item.prefetch1_lines = 0;
    item.prefetch[0] = arg;
    item.prefetch[1] = nullptr;
    item.plain = fn;
    item.arg = arg;
  };
  if (g_direct) [[likely]]  // (the push that started it)
    return DirectPlain(fn, arg);
  if (g_accepting.load(std::memory_order_acquire)) [[likely]] {
    if (!g_push_config.submit ? PushSlotWith(fill, false) : PushPlainRouted(fn, arg)) [[likely]]
      return;
  }
  RunHere(fill);
}

// Port 1652 (host code round 2, 2026-12-27): an unlocked plain item with two words of its own, in the slot: 'fn' is called with their address
// (WordsOf). It was a std::function: two allocations and a move on the game's thread, two frees and two calls on this one's.
template <bool kLocked>
[[gnu::always_inline]] static inline void QueueWordsAs(void (*fn)(void *), uint64_t a, uint64_t b) {
  BeforePush();
  if (!g_started.load(std::memory_order_acquire)) [[unlikely]]
    Start();
  if (g_direct)  // port 1800
    return DirectPush([fn, a, b](Item &item) {
      item.locked = kLocked;
      item.prefetch1_lines = kItemWords;
      item.prefetch[0] = reinterpret_cast<const void *>(uintptr_t(a));
      item.prefetch[1] = reinterpret_cast<const void *>(uintptr_t(b));
      item.plain = fn;
      item.arg = item.prefetch;  // (left with another thread: RunLeft sets it again)
    });
  if (!LockfreeOn() || g_push_config.submit) [[unlikely]] {  // (a list that moves its items: a word's address would not hold)
    Push([fn, a, b] {
      const void *words[2] = {reinterpret_cast<const void *>(uintptr_t(a)), reinterpret_cast<const void *>(uintptr_t(b))};
      fn(words);
    }, kLocked);
    return;
  }
  const auto fill = [fn, a, b](Item &item) {
    item.locked = kLocked;
    item.prefetch1_lines = kItemWords;
    item.prefetch[0] = reinterpret_cast<const void *>(uintptr_t(a));
    item.prefetch[1] = reinterpret_cast<const void *>(uintptr_t(b));
    item.plain = fn;
    item.arg = item.prefetch;
  };
  if (g_accepting.load(std::memory_order_acquire) && PushSlotWith(fill, false)) [[likely]]
    return;
  RunHere(fill);
}

void QueueWords(void (*fn)(void *), uint64_t a, uint64_t b) { QueueWordsAs<false>(fn, a, b); }
void QueueWordsLocked(void (*fn)(void *), uint64_t a, uint64_t b) { QueueWordsAs<true>(fn, a, b); }

void QueueHeld() { BeforePush(); }

void QueueUnlocked(std::function<void()> work) {
  Push(std::move(work), false);
}

bool RingNarrowLinesOn() {  // asked for narrowed captures only
  return g_ring_narrow_lines && banjo::renut_gpu::g_ab_off_plain != 1012;
}

void QueuePrefetched(const void *prefetch0, const void *prefetch1, std::function<void()> work) {
  Push(std::move(work), true, prefetch0, prefetch1, true);  // banjo-nx (from sa2-nx): the game's draws (banjo_renut_wake_batch)
}

// ssasr-nx (2026-11-26, batch 4 #1, ssasr_renut_host50): a draw as a plain item (a function and its argument).
// Port 1413 (host code round, 2026-12-27): in three parts: the usual push (QueuePrefetchedPlain: the word of the switches,
// then into the open run), its switches looked at one by one (QueuePlainOther), and a push that no open run took
// (QueuePlainSlot: a new run, 'runs', or a slot of its own).
[[gnu::noinline]] void QueuePlainSlot(const void *prefetch0, const void *prefetch1, void (*fn)(void *), void *arg,
                                      uint32_t prefetch1_bytes, bool runs) {
  // pgr4-nx (2026-12-08, A/B 530): into the drawing thread's run (prefetch0 is the capture: 'arg').
  if (runs && g_accepting.load(std::memory_order_acquire) && RingRunAppend(fn, arg, prefetch1, RunLines(prefetch1_bytes)))
    return;
  // pgr4-nx (A/B 519): the delta's lines (a slot's field: the render thread zeroes it as it empties the slot).
  const uint16_t prefetch1_lines = uint16_t(prefetch1_bytes ? (prefetch1_bytes < 65535u * 64u ? (prefetch1_bytes + 63u) / 64u : 65535u) : 0u);
  namespace h50 = ::ssasr::host50;
  if (h50::On(h50::H(12)) && g_accepting.load(std::memory_order_acquire)) {
    // ssasr-nx (2026-11-27, batch 5 H12): straight into the slot (its std::function is empty: the render thread
    // empties it after running a std::function item, and a plain one never fills it).
    const auto fill = [&](Item &slot_item) {
      slot_item.locked = true;
      slot_item.prefetch[0] = prefetch0;
      slot_item.prefetch[1] = prefetch1;
      slot_item.prefetch1_lines = prefetch1_lines;
      slot_item.plain = fn;
      slot_item.arg = arg;
    };
    if (PushRingWith(fill, true))
      return;
  }
  Item item;
  item.locked = true;
  item.prefetch[0] = prefetch0;
  item.prefetch[1] = prefetch1;
  item.prefetch1_lines = prefetch1_lines;
  item.plain = fn;
  item.arg = arg;
  PushItem(std::move(item), true);
}

[[gnu::noinline]] void QueuePlainOther(const void *prefetch0, const void *prefetch1, void (*fn)(void *), void *arg,
                                       uint32_t prefetch1_bytes) {
  if (const uint32_t most = g_push_look.hold; most && UsualDirect(g_push_look)) [[likely]]  // port 1823 (0 where a render thread draws)
    return HoldDraw(prefetch1, fn, arg, RunLines(prefetch1_bytes), most);
  if (g_direct) {  // port 1800
    BeforePush();
    if (const uint32_t most = g_push_look.hold)  // port 1823
      return HoldDraw(prefetch1, fn, arg, RunLines(prefetch1_bytes), most);
    return DirectPlain(fn, arg);
  }
  namespace h50 = ::ssasr::host50;
  if (h50::CensusOn()) {
    h50::Add(h50::kPushes);
    if (h50::On(1) && LockfreeOn())
      h50::Add(h50::kPlainPushes);
  }
  const PushHot &ph = g_push_hot;  // pgr4-nx (2026-12-11, A/B 611)
  if (ph.on ? !ph.plain : (!h50::On(1) || !LockfreeOn())) {
    Push([fn, arg] { fn(arg); }, true, prefetch0, prefetch1, true);
    return;
  }
  BeforePush();
  if (!ph.started && !g_started.load(std::memory_order_acquire)) [[unlikely]] {  // (A/B 709)
    Start();
    if (g_direct)  // port 1800
      return DirectPlain(fn, arg);
  }
  QueuePlainSlot(prefetch0, prefetch1, fn, arg, prefetch1_bytes,
                 g_ring_runs && prefetch0 == arg && !SubmitRouted() && (ph.on ? ph.runs : RingDrawRunsOn()));
}

// Port 1818: the looks of the three (QueuePrefetchedPlain, QueuePlainOther, HoldDraw) once.
[[gnu::noinline]] std::atomic<direct::Key> *HoldPlainOther(const void *prefetch1, void (*fn)(void *), void *arg, uint32_t prefetch1_bytes) {
  QueuePlainOther(arg, prefetch1, fn, arg, prefetch1_bytes);
  return nullptr;
}
[[gnu::hot]] std::atomic<direct::Key> *HoldPlain(const void *prefetch1, void (*fn)(void *), void *arg, uint32_t prefetch1_bytes) {
  const PushLook &look = g_push_look;
  const uint32_t most = look.hold;
  if (!most || !UsualDirect(look)) [[unlikely]]
    return HoldPlainOther(prefetch1, fn, arg, prefetch1_bytes);
  const bool release = look.hold_release;
  const uint32_t lines = RunLines(prefetch1_bytes);
  const direct::Key me = ThisThread();
  if (const Held how = HoldShort(prefetch1, fn, arg, lines, most, me); how != Held::kIn) [[unlikely]]
    return HoldRest(prefetch1, fn, arg, lines, most, me, how);
  if (release) [[likely]]
    return g_turn.ShortWord();
  g_turn.DoneShort();
  return nullptr;
}
[[gnu::hot]] void QueuePrefetchedPlain(const void *prefetch0, const void *prefetch1, void (*fn)(void *), void *arg,
                                      uint32_t prefetch1_bytes) {
  const PushLook &look = g_push_look;
  if (UsualPush(look) && prefetch0 == arg) [[likely]] {
    if (!RingRunAppendOpen(fn, arg, prefetch1, RunLines(prefetch1_bytes), look.run_limit)) [[unlikely]]
      QueuePlainSlot(prefetch0, prefetch1, fn, arg, prefetch1_bytes, true);
    return;
  }
  QueuePlainOther(prefetch0, prefetch1, fn, arg, prefetch1_bytes);
}

// ---------------------------------------------------------------------------
// pgr4-nx (2026-12-08, the 16.5 ms goal; renut_kick_copies_off_thread, A/B 526): the kick's vertex fetch copies
// (FlushVertexFillsLocked's g_copy_fills: PGR4's rewritten buffer, ~2 MB a frame, the memcpy ~2.8 % of the render thread
// in cmp_e50_b) made by a helper on the command stage's core (~55 % idle in the race) while the render thread goes on
// with the next draws. The kick's submit (the stage's StageKickCall, PublishAll) waits for the job's ticket, and the job
// cleans its lines for the GPU after copying them (the ring cleaner may have cleaned them before they were written).
// Guest memory is read a little later than at the kick: the bytes the kick's draws read can change only once the game
// knows those draws are done (its fence words, the callbacks' fences, a drain, a frame done), and the render thread
// makes every job first (KickCopiesWait) before any of those. Exact.
// Off by default: console e55 (74 cycles) +0.7 % a draw and -1.1 fps (~5 standard errors): the render thread was no
// faster without the copies (the helper's ~2 MB a frame went through the same shared L2 and memory while it worked) and
// the kick's submit waited for the helper.
// ---------------------------------------------------------------------------
REXCVAR_DEFINE_BOOL(renut_kick_copies_off_thread, false, "Renut",
                    "Renut's renderer, deko3d: a kick's vertex fetch copies are made by a helper thread on the command "
                    "stage's core instead of the render thread; the kick's submit waits for them, and so does anything "
                    "that tells the game the GPU has moved on (fences, drains, frames). Exact. In-run A/B 526")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
}  // namespace renut::gpu::render_thread
namespace banjo::renut_gpu::record {
void OnKickCopierStart();  // banjo_renut_record.cpp
}
namespace renut::gpu::render_thread {
namespace {
class KickCopier {
public:
  uint64_t Enqueue(std::vector<KickCopy> &&copies) {
    if (copies.empty())
      return 0;
    g_kick_copies_any.store(true, std::memory_order_release);  // port 1652: before anybody can have a ticket or wait for this job
    std::lock_guard lock(mutex_);
    Start();
    queue_.push_back({std::move(copies), ++last_ticket_});
    last_.store(last_ticket_, std::memory_order_release);
    cv_.notify_one();
    return last_ticket_;
  }
  // Every job up to 'ticket' made (UINT64_MAX: every one so far): the queued ones made here, those in progress waited.
  void Wait(uint64_t ticket) {
    if (!ticket || done_.load(std::memory_order_acquire) >= std::min(ticket, last_.load(std::memory_order_acquire)))
      return;
    std::unique_lock lock(mutex_);
    ticket = std::min(ticket, last_ticket_);
    while (!queue_.empty() && queue_.front().ticket <= ticket) {
      Job job = std::move(queue_.front());
      queue_.pop_front();
      busy_.push_back(job.ticket);
      lock.unlock();
      Copy(job.copies);
      lock.lock();
      Finished(job.ticket);
      ++taken_over_;
    }
    if (done_.load(std::memory_order_relaxed) < ticket) {
      render_thread::WaitScope wait("renderer: a kick's copies");
      done_cv_.wait(lock, [&] { return done_.load(std::memory_order_relaxed) >= ticket; });
    }
  }
  uint64_t Last() const { return last_.load(std::memory_order_acquire); }
  uint64_t TakeTakenOver() {
    std::lock_guard lock(mutex_);
    return std::exchange(taken_over_, 0);
  }
  static KickCopier &Instance() {
    static KickCopier copier;
    return copier;
  }

private:
  struct Job {
    std::vector<KickCopy> copies;
    uint64_t ticket;
  };
  static void Copy(const std::vector<KickCopy> &copies) {
    for (const KickCopy &c : copies) {
      if (c.readable)
        std::memcpy(c.dst, c.src, c.readable);
      if (c.readable < c.size)
        std::memset(c.dst + c.readable, 0, c.size - c.readable);
#if defined(__aarch64__)
      const uintptr_t end = uintptr_t(c.dst) + c.size;
      for (uintptr_t p = uintptr_t(c.dst) & ~uintptr_t(63); p < end; p += 64)
        asm volatile("dc cvac, %0" ::"r"(p) : "memory");
#endif
    }
#if defined(__aarch64__)
    asm volatile("dsb ish" ::: "memory");
#endif
  }
  // (mutex_ held) a job made: done_ is the last ticket with every job up to it made (none queued or in progress).
  void Finished(uint64_t ticket) {
    busy_.erase(std::find(busy_.begin(), busy_.end(), ticket));
    uint64_t d = queue_.empty() ? last_ticket_ : queue_.front().ticket - 1;
    for (const uint64_t b : busy_)
      d = std::min(d, b - 1);
    if (d > done_.load(std::memory_order_relaxed))
      done_.store(d, std::memory_order_release);
    done_cv_.notify_all();
  }
  void Start() {
    if (started_)
      return;
    started_ = true;
    banjo::renut_gpu::StartLongLivedThread([] { Instance().Run(); }, 64 * 1024);
  }
  void Run() {
    banjo::renut_gpu::record::OnKickCopierStart();
    std::unique_lock lock(mutex_);
    for (;;) {
      cv_.wait(lock, [this] { return !queue_.empty(); });
      Job job = std::move(queue_.front());
      queue_.pop_front();
      busy_.push_back(job.ticket);
      lock.unlock();
      Copy(job.copies);
      lock.lock();
      Finished(job.ticket);
    }
  }

  std::mutex mutex_;
  std::condition_variable cv_, done_cv_;
  std::deque<Job> queue_;
  std::vector<uint64_t> busy_;  // the tickets being made (by the thread or a waiter)
  uint64_t last_ticket_ = 0, taken_over_ = 0;
  std::atomic<uint64_t> last_{0}, done_{0};
  bool started_ = false;
};
}  // namespace

bool KickCopierOn() {
#if defined(PLUME_DEKO3D) && defined(__aarch64__)
  static const bool on = REXCVAR_GET(renut_kick_copies_off_thread);
  return on && banjo::renut_gpu::g_ab_off_plain != 526;
#else
  return false;
#endif
}
uint64_t KickCopiesEnqueue(std::vector<KickCopy> &&copies) {
  return KickCopier::Instance().Enqueue(std::move(copies));
}
void KickCopiesWaitAny(uint64_t ticket) { KickCopier::Instance().Wait(ticket); }
uint64_t KickCopiesLastTicketAny() { return KickCopier::Instance().Last(); }
uint64_t KickCopiesTakenOver() { return KickCopier::Instance().TakeTakenOver(); }

// Port 1652: the usual fence, behind which nothing waits, without g_mutex. It is this thread alone that adds to g_pending_fences (and the reads
// wanted); another one takes from it, and says so once it has written what it took: so none waiting stays none, and the fences' words are written
// in their order. The two counts looked at only grow. False: the way below, which looks again.
[[gnu::always_inline]] static inline bool FenceStraight(u32 completion_va, u32 fence, uint64_t after_callback) {
  if (g_fences_waiting.load(std::memory_order_acquire) || after_callback > g_callbacks_run.load(std::memory_order_acquire) ||
      g_reads_done.load(std::memory_order_acquire) < g_reads_wanted.load(std::memory_order_relaxed))
    return false;
  WriteFence(completion_va, fence);
  // As RunRing's count of the items done: a waiter counts itself, then looks at g_fences_done, both sequentially consistent, as here. It holds g_mutex
  // from the one until it sleeps, so taking it once has it asleep, or looking again.
  if (WorkWaiters() || DoneNotifyAll()) {
    { std::lock_guard lock(g_mutex); }
    g_done_cv.notify_all();
  }
  return true;
}
[[gnu::noinline]] static void FenceWaits(u32 completion_va, u32 fence, uint64_t after_callback) {
  bool wake;
  {
    std::lock_guard lock(g_mutex);
    // Fences complete in order: behind one still waiting, this one waits too.
    // pgr3-nx (2026-12-02, #119): and after the reads handed to another thread before it.
    if (g_pending_fences.empty() && after_callback <= g_callbacks_run && g_reads_done >= g_reads_wanted) {
      WriteFence(completion_va, fence);
    } else {
      g_pending_fences.push_back({completion_va, fence, after_callback, g_reads_wanted});
      g_fences_waiting.store(uint32_t(g_pending_fences.size()), std::memory_order_release);
    }
    wake = WorkWaiters() || DoneNotifyAll();  // banjo-nx (from sa2-nx)
  }
  if (wake)
    g_done_cv.notify_all();
}

void CompleteFence(u32 completion_va, u32 fence, uint64_t after_callback) {
  // Port 1659: port 170's work asked for here by its key (off by default): the call across the program came back with nothing at every fence.
  if (::rex::LatchedFlag(g_fence_line.waits_exports, [] { return bool(REXCVAR_GET(banjo_fence_waits_exports)); })) [[unlikely]]
    ::renut::gpu::SettleExportsForFence();
  KickCopiesWait(UINT64_MAX);  // pgr4-nx (A/B 526): the kicks' copies made before the game hears of the fence
  if (!FenceStraight(completion_va, fence, after_callback)) [[unlikely]]
    FenceWaits(completion_va, fence, after_callback);
}

// Port 1885 (idea 9210, 2026-12-28): a game kicks some eight times a frame, each time with little behind it. Without a render thread a kick was
// still written down as an item for one (its two words, a function to call, the lock's flag), taken and looked through on the spot: seven
// microseconds, most of it code that came in from memory. The same work in the same order: the turn, what is held, the renderer's lock with the
// flush under it, the fence behind it, what was left meanwhile.
REXCVAR_DEFINE_BOOL(renut_direct_kick_here, true, "Renut",
                    "Renut's renderer without a render thread (renut_direct): a kick's flush and fence are done where the game kicks, by one "
                    "function, not as an item of the queue; and what a kick that ends no command list has written of the upload memory is cleaned "
                    "with the next kick's while it is under 2 KB (both exact). false: as before. In-run A/B 1291")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
static constinit std::atomic<int8_t> g_kick_here{0};
[[gnu::cold, gnu::noinline]] static void KickLeftItems() { g_turn.RunLeft(RunLeft); }
[[gnu::hot]] bool KickHere(u32 completion_va, u32 fence, uint64_t after_callback) {
  if (!g_direct || banjo::renut_gpu::g_ab_off_plain == 1291 ||
      !::rex::LatchedFlag(g_kick_here, [] { return bool(REXCVAR_GET(renut_direct_kick_here)); })) [[unlikely]]
    return false;
  const uintptr_t me = ThisThread();
  if (!g_turn.Try(me)) [[unlikely]]
    return false;
  if (g_push_look.hold_passes) [[likely]]
    cold_start::AskPass(cold_start::Pass::kKick);  // port 1889: it comes while the held ones run
  {
    const DirectWork work;
    if (g_turn.spent.held) [[likely]] {  // (RunWaiting)
      HeldCounts::Add(g_held_counts.pushed, 1);
      RunHeld();
    }
    if (g_turn.LeftHere()) [[unlikely]]
      KickLeftItems();
    {
      std::lock_guard lock(State().mutex);
      banjo::renut_gpu::checks::FlushKick(true);
    }
    CompleteFence(completion_va, fence, after_callback);
    g_turn.spent.Count();
    if (g_turn.LeftHere()) [[unlikely]]
      KickLeftItems();
  }
  g_turn.Done();
  if (g_turn.Left()) [[unlikely]]
    DirectSweep(me);
  return true;
}

void QueueFenceCompletion(u32 completion_va, u32 fence, uint64_t after_callback) {
  QueueWords([](void *words) {
    const auto [fence_word, after] = WordsOf(words);
    CompleteFence(u32(fence_word), u32(fence_word >> 32), after);
  }, uint64_t(fence) << 32 | completion_va, after_callback);
}

void QueueCallbackMarker(uint64_t seq) {
  QueueWords([](void *words) {
    KickCopiesWait(UINT64_MAX);  // pgr4-nx (A/B 526): the kicks' copies made before the game's callback runs
    bool wake;
    {
      std::lock_guard lock(g_mutex);
      MarkLocked(WordsOf(words).a);  // pgr3-nx (#119): and the conversions handed to the ring cleaner done
      wake = WorkWaiters() || DoneNotifyAll();  // banjo-nx (from sa2-nx) (port 1659: a marker, no frame)
    }
    if (wake)
      g_done_cv.notify_all();
  }, seq, 0);
}

uint64_t CallbacksReached() {
  std::lock_guard lock(g_mutex);
  return g_callbacks_reached;
}
uint64_t CallbacksReachedSoFar() { return g_callbacks_reached_seen.load(std::memory_order_acquire); }

// The pending fences whose callbacks have run and whose deferred reads are done, in order (under g_mutex).
void WritePendingFencesLocked() {
  size_t written = 0;
  for (; written < g_pending_fences.size(); ++written) {
    const PendingFence &p = g_pending_fences[written];
    if (p.after_callback > g_callbacks_run || p.after_reads > g_reads_done)  // pgr3-nx (#119): the reads too
      break;
    WriteFence(p.completion_va, p.fence);
  }
  g_pending_fences.erase(g_pending_fences.begin(), g_pending_fences.begin() + written);
  g_fences_waiting.store(uint32_t(g_pending_fences.size()), std::memory_order_release);  // port 1652: after their words
}

void CallbacksRun(uint64_t seq) {
  bool wake;
  {
    std::lock_guard lock(g_mutex);
    g_callbacks_run = std::max<uint64_t>(g_callbacks_run, seq);
    WritePendingFencesLocked();
    wake = WorkWaiters() || DoneNotifyAll();  // banjo-nx (from sa2-nx)
  }
  if (wake)
    g_done_cv.notify_all();
}

// pgr3-nx (2026-12-02, #119): render_thread.h.
void NoteDeferredReads(uint64_t seq) {
  std::lock_guard lock(g_mutex);
  g_reads_wanted = std::max<uint64_t>(g_reads_wanted, seq);
}
void DeferredReadsDone(uint64_t seq) {
  bool wake;
  {
    std::lock_guard lock(g_mutex);
    g_reads_done = std::max<uint64_t>(g_reads_done, seq);
    bool frame = false;  // port 1659: a frame told, which the Swap's wait may be for
    while (!g_pending_marks.empty() && g_pending_marks.front().after_reads <= g_reads_done) {
      frame |= !g_pending_marks.front().callback;
      TellMarkLocked(g_pending_marks.front());
      g_pending_marks.pop_front();
    }
    WritePendingFencesLocked();
    wake = (frame ? g_done_waiters > 0 : WorkWaiters()) || DoneNotifyAll();
  }
  if (wake)
    g_done_cv.notify_all();
}

namespace {
// 'seen' null: the count as the lock is taken (the form before port 563).
bool WaitForFenceProgressFrom(const uint64_t *seen_before, std::chrono::milliseconds timeout) {
  BeforePush();  // vivapinata-nx (2026-11-11): nothing waits on work still held back
  if (g_direct)  // port 1800: what another thread left, if nobody has the turn; everything of this thread is done already, but the draws it
    DirectRunHeld();  // holds (port 1823): no fence waits for those, but now there is time for them
  FlushRunIfOwner();  // ssasr-nx (the thread batch F3)
  std::unique_lock lock(g_mutex);
  if (!g_running || g_stopping)
    return false;
  const uint64_t seen = seen_before ? *seen_before : g_fences_done.load(std::memory_order_relaxed);
  if (g_fences_done.load(std::memory_order_relaxed) != seen)
    return true;  // port 563: completed since the caller's snapshot (the flushes above may have done it)
  if (g_direct && g_stops_wanted.load(std::memory_order_relaxed)) [[unlikely]] {  // port 1822: this thread may be the one to stop: no wait on a lock
    lock.unlock();
    std::this_thread::sleep_for(std::chrono::microseconds(200));
    return true;
  }
  WakeForWaitLocked();  // banjo-nx (from sa2-nx) (banjo_renut_wake_batch)
  ++g_done_waiters;  // banjo-nx (from sa2-nx) (banjo_renut_done_notify_waiters)
  ++g_work_waiters;
  g_done_cv.wait_for(lock, timeout, [seen] {
    return g_fences_done.load(std::memory_order_seq_cst) != seen || !g_running || g_stopping;  // (seq_cst: FenceStraight)
  });
  --g_work_waiters;
  --g_done_waiters;
  return g_running && !g_stopping;
}
}  // namespace

bool WaitForFenceProgress(std::chrono::milliseconds timeout) {
  return WaitForFenceProgressFrom(nullptr, timeout);
}

uint64_t FenceProgress() {
  return g_fences_done.load(std::memory_order_acquire);
}

bool WaitForFenceProgress(uint64_t seen, std::chrono::milliseconds timeout) {
  return WaitForFenceProgressFrom(&seen, timeout);
}

// banjo-nx (2026-10-19, input latency, banjo_late_input): the game reads its controller at the start of a frame, and
// when the render thread is the slower of the two its frame then waits: the Swap below waits for the frame before to be
// done. The slack of a frame is that wait plus the delay its read already had: how much later the read could have been
// without the frame reaching the render thread any later. The next frame's first read is delayed by the least slack of
// the last kSlackFrames frames less kLateInputMarginUs (rex::latency::SetFrameReadDelayFunction): a frame whose game
// work runs long eats into the margin, and a run of them shrinks the delay; with the game thread or the frame cap the
// limit there is no wait, and the delay goes to 0.
namespace {
constexpr uint32_t kSlackFrames = 16;
constexpr uint64_t kLateInputMarginUs = 2000;
// banjo-nx (2026-10-19, latency batch 3): the most the read is delayed: 80 % of the game's frame interval (averaged over
// the frames at QueueFrame), at most kLateInputCeilingUs. A fixed 30 ms held it back where the GPU is the limit: the
// console's 18 fps scenes (package 35) delayed 30.0 ms with more slack than that.
constexpr uint64_t kLateInputCeilingUs = 60000;
std::atomic<uint64_t> g_frame_interval_us{0};
uint64_t g_last_queue_us = 0;
uint64_t g_slack_us[kSlackFrames] = {};
uint32_t g_slack_next = 0;
uint32_t g_slack_count = 0;
std::atomic<uint32_t> g_applied_delay_us{0};
std::atomic<uint64_t> g_delay_total_us{0}, g_delay_frames{0};

// banjo-nx (2026-10-20, package 36s): banjo_late_input_gpu (36l-36r), a second slack from the GPU queue's wait, is gone:
// on the console it gained nothing at the 30 fps cap and, in scenes just able to hold 30, its delay ratcheted up to
// 29 ms and cost about 6 fps (36q). docs/deko3d-renderer.md section 25.

REXCVAR_DEFINE_INT32(tt_late_input_frames, 600, "Tabletennis",
                     "banjo_late_input: the read is put off by the least slack of so many frames (whole sixteenths), and a frame that came late "
                     "has that much less slack: a game with a long frame now and then (a hit, a camera cut) keeps the room for it. 0: the least of "
                     "16 frames, late or not, as it was (backend/late_slack.h)")
    .range(0, 3600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
LateSlack g_late_slack;  // the game thread's that swaps; its delay for the reading thread:
std::atomic<uint32_t> g_late_delay_us{0};
uint32_t LateFrames() {
  static const uint32_t frames = uint32_t(REXCVAR_GET(tt_late_input_frames));
  return frames;
}

uint32_t LateInputDelay() {
  if (banjo::renut_gpu::LateInputOn() && LateFrames()) [[likely]] {
    const uint32_t delay = g_late_delay_us.load(std::memory_order_relaxed);
    g_applied_delay_us.store(delay, std::memory_order_relaxed);
    g_delay_total_us.fetch_add(delay, std::memory_order_relaxed);
    g_delay_frames.fetch_add(1, std::memory_order_relaxed);
    return delay;
  }
  if (!banjo::renut_gpu::LateInputOn() || g_slack_count < kSlackFrames) {
    g_applied_delay_us.store(0, std::memory_order_relaxed);
    return 0;
  }
  uint64_t least = UINT64_MAX;
  for (uint64_t s : g_slack_us)
    least = std::min(least, s);
  const uint64_t interval = g_frame_interval_us.load(std::memory_order_relaxed);
  const uint64_t ceiling = std::min(kLateInputCeilingUs, interval * 4 / 5);
  // sa2-nx (2026-10-28, sa2_renut_queue_drain, after ketsui-nx's display guard): with double buffering, 1 ms more margin
  // at each image late at its refresh (0.25 ms back after 180 in time), so a delayed read cannot push the frames back
  // into the late queue; 0 otherwise.
  const uint64_t margin = kLateInputMarginUs + banjo::display_sync::LateInputGuardUs();
  const uint64_t delay = least > margin ? std::min(least - margin, ceiling) : 0;
  g_applied_delay_us.store(uint32_t(delay), std::memory_order_relaxed);
  g_delay_total_us.fetch_add(delay, std::memory_order_relaxed);
  g_delay_frames.fetch_add(1, std::memory_order_relaxed);
  return uint32_t(delay);
}
}  // namespace

void InstallLateInput() {
  rex::latency::SetFrameReadDelayFunction(&LateInputDelay);
}

uint64_t Backlog() {
  return g_enqueue.load(std::memory_order_relaxed) - g_dequeue.load(std::memory_order_relaxed);
}
void NoteBacklogWait(uint64_t us) {
  g_backlog_waits.fetch_add(1, std::memory_order_relaxed);
  g_backlog_wait_us.fetch_add(us, std::memory_order_relaxed);
}

static std::atomic<uint64_t> g_frame_wakes_vain{0};  // port 1659: the Swap's wait woken with its frame not done (FrameWait)
std::string LateInputReport() {
  const uint64_t frames = g_delay_frames.exchange(0, std::memory_order_relaxed);
  const uint64_t total = g_delay_total_us.exchange(0, std::memory_order_relaxed);
  // pgr4-nx (2026-12-08): the ring's backlog (items queued ahead of the render thread as it starts a run).
  const uint64_t runs = std::exchange(g_backlog_runs, 0), sum = std::exchange(g_backlog_sum, 0),
                 most = std::exchange(g_backlog_max, 0);
  const uint64_t waits = g_backlog_waits.exchange(0, std::memory_order_relaxed),
                 wait_us = g_backlog_wait_us.exchange(0, std::memory_order_relaxed);
  const std::string backlog = fmt::format("; ring backlog at a run's start: {:.0f} items on average, {} at most ({} runs); "
                                          "the game threads waited for it {} times, {:.1f} ms in all (A/B 518)",
                                          runs ? double(sum) / double(runs) : 0.0, most, runs, waits,
                                          double(wait_us) / 1000.0);
  // pgr4-nx (2026-12-08, A/B 530): the ring's draw runs.
  std::string runs_line;
  if (g_ring_runs) {
    uint64_t done = 0, draws = 0, by[4];
    static uint64_t full_told = 0;  // (port 1651: the runs closed full are counted by their threads, for good)
    uint64_t full = 0;
    for (const RingRunState &state : g_ring_run_states)
      full += state.full.load(std::memory_order_relaxed);
    for (int i = 0; i < 4; ++i) {  // (port 1413: runs above, their draws below)
      const uint64_t both = i ? g_ring_run_closes[i].exchange(0, std::memory_order_relaxed) : full - std::exchange(full_told, full);
      by[i] = both >> 32;
      done += by[i];
      draws += uint32_t(both);
    }
    runs_line = fmt::format("; ring draw runs (A/B 530): {} runs of {} draws ({:.2f} a run), closed full {}, by the "
                            "drawing thread before a push {}, by another thread {}, by the render thread {}; the drawing "
                            "thread changed {} times so far",
                            done, draws, done ? double(draws) / double(done) : 0.0, by[0], by[1], by[2], by[3],
                            g_ring_run_turns.load(std::memory_order_relaxed));
  }
  if (g_direct) {  // port 1800
    static uint64_t items_told = 0, left_told = 0, rounds_told = 0;
    static uint64_t held_told[5]{};
    const auto held = [](const std::atomic<uint64_t> &count, int at) {
      const uint64_t now = count.load(std::memory_order_relaxed);
      return now - std::exchange(held_told[at], now);
    };
    const uint64_t items = g_turn.spent.items.load(std::memory_order_relaxed), left = g_turn.LeftSoFar(), rounds = g_turn.TakenAfterWait();
    runs_line = fmt::format("; no render thread (renut_direct): {} items done by the thread that made them, {} left with another or "
                            "for behind the item that made them, {} waits for a turn; {} times a thread suspended another, {} of these "
                            "tried again (renut_direct_safe_suspend); {} draws, clears and resolves held and run in {} rows ({} of them full, {} run for a push of something else, "
                            "{} before a wait or the frame's end; renut_direct_batch)",
                            items - std::exchange(items_told, items), left - std::exchange(left_told, left),
                            rounds - std::exchange(rounds_told, rounds), g_stops.exchange(0, std::memory_order_relaxed),
                            g_stops_again.exchange(0, std::memory_order_relaxed),  // port 1822
                            held(g_held_counts.draws, 0), held(g_held_counts.runs, 1), held(g_held_counts.full, 2),
                            held(g_held_counts.pushed, 3), held(g_held_counts.waited, 4));  // port 1823
  }
  return (frames ? fmt::format("late input: the first controller read of a frame delayed {:.1f} ms on average ({} "
                               "frames)",
                               double(total) / 1000.0 / double(frames), frames)
                 : std::string("late input: no delay")) +
         backlog + runs_line +
         fmt::format("; wakes of the render thread left to the push before (renut_wake_once, A/B 1005): {}",  // port 1177
                     g_wakes_spared.exchange(0, std::memory_order_relaxed)) +
         fmt::format("; the Swap's wait woken for nothing {} times (port 1659, A/B 1159)", g_frame_wakes_vain.exchange(0, std::memory_order_relaxed));
}

std::atomic<u32> g_unseen_device{0};  // port 1765
namespace {
// The frame's item is through (render thread).
void FrameDone() {
  bool wake;
  {
    std::lock_guard lock(g_mutex);
    const bool told = MarkLocked(0);  // pgr3-nx (#119): and the conversions handed to the ring cleaner done (else DeferredReadsDone tells it)
    wake = ((told || banjo::renut_gpu::g_ab_off_plain == 1159) && g_done_waiters > 0) || DoneNotifyAll();  // banjo-nx (from sa2-nx)
  }
  if (wake)
    g_done_cv.notify_all();
}
// The Swap's: one more frame queued, and the wait until no more than rr6_frames_ahead are; the frames done by then.
uint64_t FrameWait() {
  std::unique_lock lock(g_mutex);
  ++g_frames_queued;  // port 1659: here, not under a lock of its own before the push: this function alone reads it, below
  WakeForWaitLocked();  // banjo-nx (from sa2-nx) (banjo_renut_wake_batch)
  ++g_done_waiters;  // banjo-nx (from sa2-nx) (banjo_renut_done_notify_waiters); not one of g_work_waiters
  uint32_t looks = 0;
  g_done_cv.wait(lock, [&looks] {
    static const uint64_t ahead = std::min<uint64_t>(uint64_t(REXCVAR_GET(rr6_frames_ahead)), kMaxFramesAhead);  // rr6-nx
    ++looks;
    return !g_running || g_stopping || g_frames_queued - g_frames_done <= ahead;
  });
  --g_done_waiters;
  if (looks > 2)  // (the look before the sleep, and the one that ended it)
    g_frame_wakes_vain.fetch_add(looks - 2, std::memory_order_relaxed);
  return g_frames_done;
}
}  // namespace
// Port 1821: the direct mode's wait for the display, before the frame's item. Only of a frame that will be presented: one without a picture
// (renut_keep_speed) has nothing to wait for.
[[gnu::noinline]] static void DirectBeforeFrame(bool shown) {
  static const bool on = REXCVAR_GET(renut_direct_wait_outside);
  g_direct_frame.before = Clock::duration::zero();
  if (!on || !shown || banjo::renut_gpu::g_ab_off_plain == 1240 || Rendering())
    return;
  DirectRunHeld();  // port 1823: the frame's last draws are no part of the wait, and nothing is left to do behind it but the present
  const Clock::time_point from = Clock::now();
  Video::WaitForDisplay();
  g_direct_frame.before = Clock::now() - from;
}
// The Swap's wait as the slack counts it, 'after' it: what it waited behind its push.
[[gnu::noinline]] static Clock::duration DirectFrameSlack(Clock::duration after) {
  static const bool on = REXCVAR_GET(renut_direct_wait_outside);
  return on && banjo::renut_gpu::g_ab_off_plain != 1240 ? g_direct_frame.Slack(ThisThread(), after) : after;
}
uint64_t QueueFrame(void (*work)(void *), void *arg, bool shown) {
  if (g_direct) [[likely]]
    DirectBeforeFrame(shown);
  // (Port 1659: a function and its argument, nothing allocated: port 1652 left the one allocation for the frame's closure.)
  QueueWords([](void *words) {
    const TwoWords frame = WordsOf(words);
    if (static const int32_t delay = REXCVAR_GET(rr6_diag_render_delay_ms); delay > 0)  // rr6-nx
      std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    const Clock::duration waited_before = g_waited;  // (port 1821)
    reinterpret_cast<void (*)(void *)>(uintptr_t(frame.a))(reinterpret_cast<void *>(uintptr_t(frame.b)));
    // The frame's work includes this item's (the present); Run adds the whole
    // item afterwards, so what is left of it counts to the next frame.
    if (g_direct) {  // port 1800: the turns' time so far, this one's with it
      const uint64_t now = DirectTicks();
      g_busy = DirectSpan(g_turn.spent.ticks + (now - g_turn.spent.since));
      g_turn.spent.ticks = 0;
      g_turn.spent.since = now;
      g_item_start = Clock::now();
      g_direct_frame.inside = g_waited - waited_before;  // port 1821
      g_direct_frame.by = ThisThread();
    }
    const Clock::duration so_far = Clock::now() - g_item_start;
    const double busy_ms =
        std::chrono::duration<double, std::milli>(g_busy + so_far - g_waited).count();
    g_busy = -so_far;
    const Clock::time_point counted_until = g_item_start + so_far;
    frame_stats::OnRenderThreadFrame(busy_ms);
    // Port 1590 (memory round 3, 2026-12-27): the counting itself is no frame's work: it waits for the 10 s report, which the game thread
    // writes under the same mutex (Katamari's hub: ~170 ms with the log on the SD card, +0.3 ms on every frame of the "render thread
    // busy" line and +0.8 in the A/B's half it fell into).
    g_waited = Clock::now() - counted_until;
    if (g_direct)  // port 1800: g_busy is made anew at the next frame's end
      g_busy = Clock::duration::zero();
    KickCopiesWait(UINT64_MAX);  // pgr4-nx (A/B 526): the frame's kick copies made before the frame counts as done
    FrameDone();
  }, uint64_t(reinterpret_cast<uintptr_t>(work)), uint64_t(reinterpret_cast<uintptr_t>(arg)));
  const auto waiting = std::chrono::steady_clock::now();
  const uint64_t done = [] {
    const rex::helper_rest::Blocked blocked;  // port 1733: the game's drawing thread waits here for most of a frame
    if (g_direct) [[likely]]  // (nothing to wait for but the frame's own item)
      return FrameWait();
    const renut::WakeBoost boost;  // port 2045
    return FrameWait();
  }();
  auto waited = std::chrono::steady_clock::now() - waiting;
  if (g_direct) [[likely]]
    waited = DirectFrameSlack(waited);  // port 1821
  frame_stats::OnGameThreadWait(std::chrono::duration<double, std::milli>(waited).count(), 1);  // blur-nx: #37
  // banjo-nx (2026-10-19, banjo_late_input): this frame's slack (the game thread only: one Swap at a time).
  uint64_t took = 0, usual = 0;
  {
    // The game's frame interval (the game thread only), averaged over about 16 frames.
    const uint64_t at = uint64_t(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
    if (g_last_queue_us && at > g_last_queue_us) {
      const uint64_t gap = std::min<uint64_t>(at - g_last_queue_us, 1'000'000);
      const uint64_t avg = g_frame_interval_us.load(std::memory_order_relaxed);
      took = gap, usual = avg;
      g_frame_interval_us.store(avg ? avg + (int64_t(gap) - int64_t(avg)) / 16 : gap, std::memory_order_relaxed);
    }
    g_last_queue_us = at;
  }
  const uint64_t waited_us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(waited).count());
  const uint64_t applied_us = g_applied_delay_us.exchange(0, std::memory_order_relaxed);
  if (const uint32_t frames = LateFrames()) {  // tt_late_input_frames
    g_late_slack.Remember(frames);
    g_late_slack.Frame(waited_us, applied_us, took, usual);
    g_late_delay_us.store(uint32_t(g_late_slack.Delay(kLateInputMarginUs + banjo::display_sync::LateInputGuardUs(),
                                                      std::min(kLateInputCeilingUs, g_frame_interval_us.load(std::memory_order_relaxed) * 4 / 5))),
                          std::memory_order_relaxed);
  }
  g_slack_us[g_slack_next] = waited_us + applied_us;
  g_slack_next = (g_slack_next + 1) % kSlackFrames;
  g_slack_count = std::min(g_slack_count + 1, kSlackFrames);
  return done;
}

uint64_t FramesDone() {
  std::lock_guard lock(g_mutex);
  return g_frames_done;
}

void Drain() {
  rex::system::waitreg::WaitTraceSpan trace_span("the render thread's queue (Drain)");  // port 1315
  if (g_direct && Rendering())  // port 1800: what is before this item is done
    return;
  BeforePush();  // vivapinata-nx (2026-11-11): nothing waits on work still held back
  if (g_direct)
    DirectFinish();
  FlushRunIfOwner();  // ssasr-nx (the thread batch F3): this thread's open run published (Drain waits for it)
  DrainSubmit();  // ssasr-nx (2026-11-27, the thread batch T1): everything pushed so far in the render ring first
  std::unique_lock lock(g_mutex);
  if (!g_running || (!g_direct && std::this_thread::get_id() == g_thread_id))
    return;
  // dishonored-nx (port 105, dishonored_renut_lockfree_queue): with the ring, the items queued are its claimed positions.
  const uint64_t target = LockfreeOn() ? g_enqueue.load(std::memory_order_acquire) : g_items_queued;
  WakeForWaitLocked();  // banjo-nx (from sa2-nx) (banjo_renut_wake_batch)
  ++g_done_waiters;  // banjo-nx (from sa2-nx) (banjo_renut_done_notify_waiters)
  ++g_work_waiters;  // port 1659
  // pgr3-nx (2026-12-02, #119): and every read handed to another thread by then.
  g_done_cv.wait(lock, [target] { return !g_running || (g_items_done >= target && g_reads_done >= g_reads_wanted); });
  --g_work_waiters;
  --g_done_waiters;
  lock.unlock();
  KickCopiesWait(UINT64_MAX);  // pgr4-nx (A/B 526): the drained items' kick copies made before the game goes on
}

WaitScope::WaitScope(const char *what) : start_(Clock::now()), what_(what), counted_(Rendering()) {}

WaitScope::~WaitScope() {
  if (rex::system::waitreg::WaitTraceOpen()) [[unlikely]]  // port 1315 (NowNs is this clock's)
    rex::system::waitreg::WaitTraceMark(
        what_, uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(start_.time_since_epoch()).count()));
  if (counted_) {
    const Clock::duration waited = Clock::now() - start_;
    g_waited += waited;
    // Port 1562: after a long wait (the display's next image: 12.6 ms a frame in Katamari's hub) this thread's own lines are
    // gone from the L2: asked for at once, before the work they are for.
    cold_start::AfterWait(std::chrono::duration_cast<std::chrono::nanoseconds>(waited).count());
  }
}

void Stop() {
  {
    std::lock_guard lock(g_mutex);
    if (!g_running || g_stopping)
      return;
    g_stopping = true;
    if (g_direct)  // port 1800: nothing runs on that anybody could wait for (later pushes run as before, each by its thread)
      g_running = false;
    g_stop_flag.store(true, std::memory_order_release);  // blur-nx (2026-11-17, audit #11)
  }
  g_accepting.store(false, std::memory_order_seq_cst);  // dishonored-nx (port 105): later pushes run inline
  DropUsualPush();  // port 1413
  if (AddressWakeOn())
    WakeRenderAddress();  // blur-nx (2026-11-17, audit #11)
  g_work_cv.notify_all();
  g_done_cv.notify_all();
  if (g_push_config.submit) {  // ssasr-nx (2026-11-27, the thread batch T1): the worker hands on what it has and ends
    g_sub_stop.store(true, std::memory_order_release);
    WakeSubmit();
  }
}

} // namespace renut::gpu::render_thread

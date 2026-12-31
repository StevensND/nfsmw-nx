/**
 * @file    gpu/backend/render_thread.h
 * @brief   The renderer's own thread: everything that builds host GPU work runs
 *          there, in the order the game issued it.
 *
 * The game's D3D calls (hooks/) queue work instead of doing it: a draw takes a
 * snapshot of the device state it reads and copies of any data the game may
 * change after the call returns, and the render thread records it later. The
 * render thread owns every renderer structure (State(), textures, surfaces,
 * pipelines, the draw path) and takes State().mutex around each piece of work.
 *
 * Guest memory the draws read in place (vertex, index and texture data) stays
 * valid the way it does on the console: the game waits on a fence before
 * reusing it. Fences complete when the render thread has read the data of
 * the work kicked off before them (QueueFenceCompletion), and D3D's fence
 * waits wait for the render thread (hooks/device.cpp, CBlocker::Check).
 */
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <new>
#include <string>
#include <type_traits>
#include <vector>

#include <rex/types.h>

#include "renut_engine/gpu/backend/push_look.h"

namespace renut::gpu::render_thread {

// vivapinata-nx (2026-11-11, vivapinata_tiles_once): a function every queue and wait calls first on any thread but the
// render thread, so work held back on the game's side (a tile's command buffer run waiting for its twin) is queued
// before anything after it. Set once at start-up; null for none.
// (port 1582: 'armed' as for the two below, or null: called before every push)
void SetBeforePushHook(void (*hook)(), const std::atomic<bool> *armed = nullptr);
// banjo-nx (2026-11-23, banjo_renut_tile_twin_merge): a second such hook, called before the first. pgr4-nx (2026-12-11,
// A/B 611): 'armed', when given, is false whenever the hook would do nothing (the push then skips the call).
void SetBeforePushHook2(void (*hook)(), const std::atomic<bool> *armed = nullptr);
// Port 796 (queued.cpp's held resolve clears, renut_resolve_clears_held): a third such hook, called first; 'armed' false
// whenever it would do nothing.
void SetBeforePushHook3(void (*hook)(), const std::atomic<bool> *armed);
// pgr4-nx (2026-12-11, A/B 611): the push's switches on one line, once a frame (queued.cpp's RefreshDrawHot).
void RefreshPushHot();
// banjo-nx (2026-11-23): one of the two hooks now (1: SetBeforePushHook's, 2: SetBeforePushHook2's), when set: work held
// by the other holder queued before this one holds its own, so at most one thing is held at a time.
void RunBeforePushHook(int which);

// Port 1800 (mf2_nx's pull request 3; renut_direct): no render thread: a push is done by the thread that makes it, before it returns (or by
// the thread that is at work, behind what it does). In this file "the render thread" is then whoever has the turn.
bool DirectOn();
// This thread is doing the renderer's work: the render thread, or the one whose turn it is.
bool OnRenderThread();
bool Started();  // port 2004: the first work was queued; before it the thread that brings the renderer up records
// Port 1800, a draw made straight from the caller's device (queued.cpp, DirectDraw): what BeforePush holds back goes first (BeforeDirect,
// port 1811: only where push_look.h's UsualDirect does not say that nothing is held; false: the mode does not run yet), then the turn is taken, all
// that was left is done, and State().mutex is held until EndDirect. False (nothing held, nothing to end): another thread has the turn, or
// this one has it already: the draw goes as a push.
bool BeforeDirect();
bool BeginDirect();
void EndDirect();
// Port 1823 (renut_direct_batch): the draws of this frame are held and run some at a time, so they are written down as for a render thread (the
// chain's stream); 'Ever': whether that can be so in this run at all.
bool HoldsDraws();
bool HoldsDrawsEver();
// Port 1815: the draws held so far, and what was left behind them, are done as this returns (nothing that is held back is pushed: not Drain). Not from
// inside an item.
void FinishHeld();

// Runs 'work' on the render thread after everything queued before it, with
// State().mutex held.
void Queue(std::function<void()> work);
// Port 1417 (host code round, 2026-12-27): Queue for a function and its argument: no std::function made, kept in a block of its
// own and freed on the render thread. The same place in the queue, the same lock, the same wake.
void QueuePlain(void (*fn)(void *), void *arg);
// Port 1818: QueuePrefetchedPlain for a draw that is held (g_push_look.hold, most of the time; any other goes its way from here), straight into the
// list. Not null: the turn is still taken, for a short hold: the caller, which has a lock of its own to let go too, does both at once
// (direct_turn.h BeforeRelease, then a 0 into this word), calling and waiting for nothing before.
[[nodiscard]] std::atomic<uint32_t> *HoldPlain(const void *prefetch1, void (*fn)(void *), void *arg, uint32_t prefetch1_bytes);
// Port 1824 (renut_direct_hold_passes): the same for a clear or a resolve while g_push_look.hold_passes: it waits with the draws that are held
// (port 1823). 'arg': its record, three lines.
void HoldPass(void (*fn)(void *), void *arg);

// The same without taking State().mutex, for work that takes it itself
// (Video::Present, record destruction).
void QueueUnlocked(std::function<void()> work);
// Port 1652 (host code round 2, 2026-12-27): QueueUnlocked for a function and two words: they go along in the ring's slot, nothing is
// allocated. 'fn' gets their address and reads them with WordsOf, once.
void QueueWords(void (*fn)(void *), uint64_t a, uint64_t b);
void QueueWordsLocked(void (*fn)(void *), uint64_t a, uint64_t b);  // port 1659: Queue's (State().mutex held as it runs)
struct TwoWords {
  uint64_t a, b;
};
inline TwoWords WordsOf(const void *words) {
  const void *const *const w = static_cast<const void *const *>(words);
  return {uint64_t(reinterpret_cast<uintptr_t>(w[0])), uint64_t(reinterpret_cast<uintptr_t>(w[1]))};
}
// Port 1659 (host code round 2, 2026-12-27): Queue and QueueUnlocked of a closure that is no more than two words of plain bytes (an address, a
// number and a flag: a query's report, a command buffer's replay, a record's destruction, the end of the tiling): the closure itself goes
// along in the slot. It was made a std::function in a block of its own on the game's thread, and called through two pointers and given back on
// the render thread. The same place in the queue, the same lock, the same wake. A closure that owns something is a std::function as before.
template <class F>
concept FitsSlot = sizeof(F) <= sizeof(TwoWords) && alignof(F) <= alignof(TwoWords) && std::is_trivially_copyable_v<F> &&
                   std::is_trivially_destructible_v<F> && std::is_class_v<F> && std::is_invocable_r_v<void, F &>;
template <FitsSlot F>
void RunFromSlot(void *words) {
  const TwoWords w = WordsOf(words);
  alignas(TwoWords) unsigned char bytes[sizeof(TwoWords)];
  std::memcpy(bytes, &w, sizeof(bytes));
  (*std::launder(reinterpret_cast<F *>(bytes)))();
}
template <FitsSlot F>
TwoWords SlotWords(const F &work) {
  TwoWords w{};
  if constexpr (!std::is_empty_v<F>)
    std::memcpy(&w, &work, sizeof(F));
  return w;
}
template <FitsSlot F>
void Queue(F work) {
  const TwoWords w = SlotWords(work);
  QueueWordsLocked(&RunFromSlot<F>, w.a, w.b);
}
template <FitsSlot F>
void QueueUnlocked(F work) {
  const TwoWords w = SlotWords(work);
  QueueWords(&RunFromSlot<F>, w.a, w.b);
}
// What a push queues first, held work (the before-push hooks'), queued now.
void QueueHeld();
// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_prefetch_next): as Queue, and the two addresses (each may be null)
// are prefetched while the item before it runs.
void QueuePrefetched(const void *prefetch0, const void *prefetch1, std::function<void()> work);
// ssasr-nx (2026-11-26, batch 4 #1): the same with a plain function and its argument (no std::function).
// pgr4-nx (2026-12-08, A/B 519): 'prefetch1_bytes', the bytes from prefetch1 the item reads (a capture's delta): the
// render thread fetches that many (up to 24 lines) while the item before runs; 0: its first lines only, as before.
void QueuePrefetchedPlain(const void *prefetch0, const void *prefetch1, void (*fn)(void *), void *arg,
                          uint32_t prefetch1_bytes = 0);
// Port 1283 (renut_ring_narrow_lines): 'prefetch1' is a narrowed capture's device image (its bytes at their device offsets, nothing below the
// fetch constants written). 255 lines: more than any delta or whole device has (kDeviceSnapshotSize: checked in queued.cpp).
bool RingNarrowLinesOn();  // the render thread's alone
inline constexpr uint32_t kNarrowedImageLines = 255, kNarrowedImageBytes = kNarrowedImageLines * 64;

// Writes 'fence' to the guest word at 'completion_va' (the device's fence
// completion, which IsFencePending and BlockOnFence read) once the work queued
// before it has run, and the guest callbacks up to 'after_callback' (see
// QueueCallbackMarker) have run: on the console the GPU calls them on its way
// to the fence, and the game may free what they use once it has passed.
void QueueFenceCompletion(u32 completion_va, u32 fence, uint64_t after_callback);
// Port 1765 (svr2007-nx; renut_keep_speed): the device whose step is being played without its picture (d3d/hooks/device.cpp's Swap; 0:
// none, always with the key off). Its thread's draws, clears, resolves and command buffer runs are left out.
#if defined(__SWITCH__)
[[gnu::visibility("hidden")]]  // (reached without the GOT)
#endif
extern std::atomic<u32> g_unseen_device;
[[gnu::always_inline]] inline u32 UnseenDevice() { return g_unseen_device.load(std::memory_order_relaxed); }
// Port 1652: what that does once its turn has come: the render thread's, State().mutex not held (a kick's flush and its fence are one item).
void CompleteFence(u32 completion_va, u32 fence, uint64_t after_callback);

// Port 1885: with no render thread (renut_direct), a kick's flush and its fence done now, behind what is held: one function in the place of an
// item written, taken and run. False: nothing done (a render thread; another thread has the turn, or this one inside an item; the key): queue it.
bool KickHere(u32 completion_va, u32 fence, uint64_t after_callback);

// ssasr-nx (2026-11-27, the thread batch T1; ssasr_submit_worker): the submit worker. On, every push from a thread
// other than the render thread goes through it in order. QueuePrefetchedPlainPre is QueuePrefetchedPlain with a 'pre'
// the worker runs on 'arg' before handing the item on (on the pushing thread when the worker is off).
bool SubmitWorkerOn();
bool RenderWakeOnce();  // port 1177: renut_wake_once and its A/B
bool SetterLogOn();  // ssasr-nx (the thread batch F1, ssasr_setter_log; with the submit worker)
void QueuePrefetchedPlainPre(const void *prefetch0, const void *prefetch1, void (*fn)(void *), void *arg,
                             void (*pre)(void *));
std::string SubmitWorkerReport();  // "; submit worker: ..." for the 10 s report, empty when off

// Guest callbacks (D3DDevice_InsertCallback) are numbered from 1 by the game
// side (callbacks.h). The render thread reaches callback 'seq' once the work
// queued before this marker has run; a guest thread then runs it and reports
// with CallbacksRun, which writes the fence completions that waited for it.
void QueueCallbackMarker(uint64_t seq);
uint64_t CallbacksReached();
// renut-ultimate (2026-12-18, A/B 702): CallbacksReached without the lock: the value as last stored, never more than
// the locked look's (a look a moment old).
uint64_t CallbacksReachedSoFar();
void CallbacksRun(uint64_t seq);

// pgr3-nx (2026-12-02, the per-draw batch's #119, pgr3_fills_off_thread): guest reads the render thread handed to
// another thread (the kick's vertex conversions, on the ring cleaner), numbered from 1 in the order handed. A fence
// completion queued after such a hand-over is written only once those reads are done (the game may rewrite what they
// read once it sees the fence), and Drain waits for them too. NoteDeferredReads: the render thread, after handing over
// 'seq'; DeferredReadsDone: any thread, once every read up to 'seq' is done.
void NoteDeferredReads(uint64_t seq);
void DeferredReadsDone(uint64_t seq);

// Waits up to 'timeout' for the render thread to complete another fence or
// reach another callback. Returns false when it is not running (nothing would
// ever complete).
bool WaitForFenceProgress(std::chrono::milliseconds timeout);
// Port 563 (fnv-nx): the progress count now (any thread). Taken BEFORE a waiter checks its fence and runs the ready
// callbacks, and handed to the overload below, which returns at once when anything completed since: a completion
// between the check and the wait no longer costs the whole timeout (renut_fence_wait_snapshot).
uint64_t FenceProgress();
bool WaitForFenceProgress(uint64_t seen, std::chrono::milliseconds timeout);

// A guest frame: 'work' (the Swap) is queued; then the game thread waits while
// more than kMaxFramesAhead frames are queued but not yet done. Returns the
// number of frames the render thread has finished.
// blur-nx (2026-11-13, #37 of Blur's docs/cpu-near-exact-50-1113.md): 2, so rr6_frames_ahead = 2 can be tried (its
// default stays 1; two frames ahead lets the game rewrite data the render thread has yet to read: not exact).
constexpr uint64_t kMaxFramesAhead = 2;
// (port 1659: called on the render thread with 'arg', which stays as it is until then; port 1821: 'shown' false: 'work' presents nothing)
uint64_t QueueFrame(void (*work)(void *), void *arg, bool shown = true);
// banjo-nx (2026-10-19, banjo_late_input): the late input delay (rex::latency's frame read delay), and its line for the
// 10 s report.
void InstallLateInput();
std::string LateInputReport();
uint64_t FramesDone();
// pgr4-nx (2026-12-08, A/B 518): the items queued and not yet taken by the render thread (relaxed reads: a hint).
uint64_t Backlog();
// The game thread's waits for the backlog to fall (backend/queued.cpp QueueDraw): counted for the 10 s line.
void NoteBacklogWait(uint64_t us);

// Waits until everything queued so far has run.
void Drain();

// pgr4-nx (2026-12-08, renut_kick_copies_off_thread, A/B 526): a kick's vertex fetch copies made on a helper thread on
// the command stage's core instead of the render thread. 'readable' bytes of 'src' are copied, the rest of 'size' zeroed,
// and the lines cleaned for the GPU. Enqueue returns the job's ticket (0 for none); Wait(ticket) returns once every job
// up to it is made (UINT64_MAX: every job so far), making the queued ones on the calling thread. The kick's submit waits
// for its ticket; the render thread waits for every job before anything that tells the game the GPU has moved on (its
// fence words, the callbacks' fences, a drain, a frame done).
struct KickCopy {
  const uint8_t *src;
  uint8_t *dst;
  uint32_t size;
  uint32_t readable;
};
bool KickCopierOn();
uint64_t KickCopiesEnqueue(std::vector<KickCopy> &&copies);
// Port 1652: a word in front (the key is off by default, and this is asked at each fence, frame and submit): no job has ever been queued. It is
// set before a job's ticket is given out, and who waits without one waits for what an item before it queued.
inline std::atomic<bool> g_kick_copies_any{false};
void KickCopiesWaitAny(uint64_t ticket);
inline void KickCopiesWait(uint64_t ticket) {
  if (g_kick_copies_any.load(std::memory_order_relaxed)) [[unlikely]]
    KickCopiesWaitAny(ticket);
}
uint64_t KickCopiesLastTicketAny();
inline uint64_t KickCopiesLastTicket() {  // port 1659: the same word in front (asked at each kick's submit): no job, no ticket
  return g_kick_copies_any.load(std::memory_order_relaxed) ? KickCopiesLastTicketAny() : 0;
}
uint64_t KickCopiesTakenOver();  // jobs made by a waiting thread since the last call (the 10 s line)

// The render thread blocked (on a GPU fence, for a back buffer, in a present
// held to the display's refresh) for the scope: not work, so not counted in
// its busy time (frame_stats' Render). Nothing on other threads.
// Port 1315: 'what' (a literal) names it in the wait diagnostics (rex/system/wait_trace.h), on any thread.
class WaitScope {
public:
  explicit WaitScope(const char *what = "renderer: a wait");
  ~WaitScope();
  WaitScope(const WaitScope &) = delete;
  WaitScope &operator=(const WaitScope &) = delete;

private:
  std::chrono::steady_clock::time_point start_;
  const char *what_;
  bool counted_;
};

// Shutdown: the thread finishes what is queued and ends; nothing waits for it
// any more. Does not wait itself (the thread may be waiting on the UI thread
// for the overlay). Work queued afterwards runs on the calling thread.
void Stop();

} // namespace renut::gpu::render_thread

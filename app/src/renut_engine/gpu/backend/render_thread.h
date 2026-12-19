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
#include <functional>
#include <string>
#include <vector>

#include <rex/types.h>

namespace renut::gpu::render_thread {

// vivapinata-nx (2026-11-11, vivapinata_tiles_once): a function every queue and wait calls first on any thread but the
// render thread, so work held back on the game's side (a tile's command buffer run waiting for its twin) is queued
// before anything after it. Set once at start-up; null for none.
void SetBeforePushHook(void (*hook)());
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

// Runs 'work' on the render thread after everything queued before it, with
// State().mutex held.
void Queue(std::function<void()> work);
// nfsmw-nx (2026-12-09, Deko3D-NFSMW's ZPass): before any item that is not a plain item of 'draw' (the game's draws),
// the render thread calls 'flush' with State().mutex when 'pending' says something waits. Set once, before use.
void SetBeforeOtherWork(bool (*pending)(), void (*flush)(), void (*draw)(void *));

// The same without taking State().mutex, for work that takes it itself
// (Video::Present, record destruction).
void QueueUnlocked(std::function<void()> work);
// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_prefetch_next): as Queue, and the two addresses (each may be null)
// are prefetched while the item before it runs.
void QueuePrefetched(const void *prefetch0, const void *prefetch1, std::function<void()> work);
// ssasr-nx (2026-11-26, batch 4 #1): the same with a plain function and its argument (no std::function).
// pgr4-nx (2026-12-08, A/B 519): 'prefetch1_bytes', the bytes from prefetch1 the item reads (a capture's delta): the
// render thread fetches that many (up to 24 lines) while the item before runs; 0: its first lines only, as before.
void QueuePrefetchedPlain(const void *prefetch0, const void *prefetch1, void (*fn)(void *), void *arg,
                          uint32_t prefetch1_bytes = 0);

// Writes 'fence' to the guest word at 'completion_va' (the device's fence
// completion, which IsFencePending and BlockOnFence read) once the work queued
// before it has run, and the guest callbacks up to 'after_callback' (see
// QueueCallbackMarker) have run: on the console the GPU calls them on its way
// to the fence, and the game may free what they use once it has passed.
void QueueFenceCompletion(u32 completion_va, u32 fence, uint64_t after_callback);

// ssasr-nx (2026-11-27, the thread batch T1; ssasr_submit_worker): the submit worker. On, every push from a thread
// other than the render thread goes through it in order. QueuePrefetchedPlainPre is QueuePrefetchedPlain with a 'pre'
// the worker runs on 'arg' before handing the item on (on the pushing thread when the worker is off).
bool SubmitWorkerOn();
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
uint64_t QueueFrame(std::function<void()> work);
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
void KickCopiesWait(uint64_t ticket);
uint64_t KickCopiesLastTicket();
uint64_t KickCopiesTakenOver();  // jobs made by a waiting thread since the last call (the 10 s line)

// The render thread blocked (on a GPU fence, for a back buffer, in a present
// held to the display's refresh) for the scope: not work, so not counted in
// its busy time (frame_stats' Render). Nothing on other threads.
class WaitScope {
public:
  WaitScope();
  ~WaitScope();
  WaitScope(const WaitScope &) = delete;
  WaitScope &operator=(const WaitScope &) = delete;

private:
  std::chrono::steady_clock::time_point start_;
  bool counted_;
};

// Shutdown: the thread finishes what is queued and ends; nothing waits for it
// any more. Does not wait itself (the thread may be waiting on the UI thread
// for the overlay). Work queued afterwards runs on the calling thread.
void Stop();

} // namespace renut::gpu::render_thread

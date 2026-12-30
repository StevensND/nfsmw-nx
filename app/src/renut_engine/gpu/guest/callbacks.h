/**
 * @file    gpu/guest/callbacks.h
 * @brief   D3DDevice_InsertCallback: guest functions the GPU calls when it
 *          reaches their point in the ring.
 *
 * Here the render thread reaches the point (render_thread.h), and a guest
 * thread runs the callback at its next D3D call (RunReadyCallbacks): the
 * callbacks are guest code, which the render thread cannot run. A fence issued
 * after a callback completes only once the callback has run, as on the
 * console, where the game may free what a callback uses once the fence has
 * passed (N&B's XMV player frees itself after its last frame's
 * IXMediaXmvPlayer_Resume). Called on the game's threads, without
 * State().mutex.
 */
#pragma once

#include <atomic>
#include <cstdint>

#include <rex/types.h>

#include "renut_engine/gpu/backend/push_look.h"

namespace renut::gpu {

// Queues pCallback(Context) behind the work queued so far.
void InsertCallback(u32 function, u32 context);

// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_callbacks_fast): the hooks' first calls (RunReadyCallbacks, FlushDeferredVertices,
// FlushRecordedVertices) return without their locks when nothing waits. A plain flag, set at the first call (1 on, -1
// off; the same value whichever thread sets it): an inline read instead of a call with a static's guard.
extern std::atomic<int> g_hook_fast_paths;
bool HookFastPathsInit();
// renut-ultimate (2026-12-18, A/B 716): the callbacks waiting (g_waiting's count, kept under the callbacks' lock and
// read without it), for a hook that does RunReadyCallbacks' own first look itself.
// (g_callback_line: backend/push_look.h, port 1637)
[[gnu::always_inline]] inline bool CallbacksWaitingNone() {
  return g_callback_line.waiting.load(std::memory_order_relaxed) == 0;
}
inline bool HookFastPathsOn() {
  const int v = g_hook_fast_paths.load(std::memory_order_relaxed);
  return v ? v > 0 : HookFastPathsInit();
}

// The last callback inserted: the fence of a KickOff issued now completes
// after it (render_thread::QueueFenceCompletion).
// Port 1693 (host code round, 2026-12-27): read without the callbacks' lock, at every kick. A callback this thread (or one it
// has met since) inserted is in the number, as under the lock; one being inserted elsewhere at this moment is before or after
// the kick, whichever of the two the lock would have let in first.
[[gnu::always_inline]] inline uint64_t LastCallback() { return g_callback_line.last_seq.load(std::memory_order_acquire); }

// Runs the callbacks the render thread has reached, in order, on this thread.
// Port 1693: its first look in line for every hook (as QueueDraw's own, A/B 716): nothing waits nearly always.
void RunWaitingCallbacks();
inline void RunReadyCallbacks() {
  // ssasr-nx (2026-11-27): relaxed (was acquire): a nonzero count goes on to the lock, which orders the list.
  if (HookFastPathsOn() && CallbacksWaitingNone()) [[likely]]
    return;  // banjo-nx (from sa2-nx): nothing inserted and not run
  RunWaitingCallbacks();
}

} // namespace renut::gpu

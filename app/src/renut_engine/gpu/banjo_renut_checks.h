// banjo-nx (package 27c): the fills read before each completion point, the fix of the one-frame flashes.
//
// Package 28b removed banjo_renut_check_worker (the stream checks hashed by a worker thread at each kick): on the
// console it answered none of the render thread's checks (0 of about 300,000 every 10 s) while hashing 3.4 GB on core
// 0. The render thread hashes its checks itself, as before package 27c.
#pragma once

#include <cstdint>

namespace banjo::renut_gpu::checks {

// Game threads: a kick (KickDevice, the Swap's, a callback) for the render thread: the interval's vertex and texture
// fills are read there, before the fence or callback that lets the game rewrite them completes.
void QueueKickFlush();

// Port 1652 (host code round 2, 2026-12-27): the same in two steps, for a kick with a fence behind it (KickFence): the flush and the fence were two
// items of the ring one behind the other, each with its claim, its publish and its look whether the render thread sleeps. KickFlushWaits: what is held is
// queued now, as the flush's own push did; true: the flush goes with the fence (QueueKickFlushAndFence, next), false: it is queued.
bool KickFlushWaits();
void QueueKickFlushAndFence(uint32_t completion_va, uint32_t fence, uint64_t after_callback);
// The flush itself: the renderer's side, State().mutex held (port 1885: render_thread::KickHere, with 'leaves': Video::KickLocked).
void FlushKick(bool leaves = false);

}  // namespace banjo::renut_gpu::checks

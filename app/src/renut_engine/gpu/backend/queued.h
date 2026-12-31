/**
 * @file    gpu/backend/queued.h
 * @brief   The game thread's side of draws, clears and resolves on a device
 *          that is not recording a command buffer.
 *
 * Each call captures what the render thread will need and the game may change
 * once the call returns (a snapshot of the device state, the data of Draw*UP
 * calls) and queues the work (render_thread.h). A Begin*Vertices draw waits for
 * its vertices, which the game writes after the call, until the device's next
 * D3D call (FlushDeferredVertices) before it is queued. These are called on
 * the game's threads without State().mutex.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include <rex/types.h>

#include "renut_engine/gpu/render/draw.h"

namespace renut::gpu {

// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_snapshot_deltas: queued.cpp): a draw keeps only what changed in the device since the
// previous one. At each Swap: the frame's first draw keeps the whole device again.
#if defined(NFSMW_MOTOR_BASE)
void NotarResolveLuminancia(uint32_t textura_va);  // nfsmw-nx: src/nfsmw_motor/lecturas_resueltas.cpp
#endif
void SnapshotDeltasNewFrame();
// Port 1817 (renut_direct_ring_rows): the held draws, clears and resolves (render_thread.cpp RunHeld) are run, all of them: the turn's holder says so.
void HeldRowDone();
// Port 1871: the word beside the draws' lock where the renderer's turn is kept with renut_direct (direct_turn.h Door).
std::atomic<uint32_t> &TurnBesideDrawLock();
// Port 1876 (renut_direct_safe_suspend; render_thread.cpp StopOutside): the locks of the draws' side (the draws', the held clears', the waiting
// Begin*Vertices draws', the held tile twin's), so that no thread is stopped with one of them. False: one was not free within a few looks, and none is held.
bool TryHoldDrawLocks();
void LetDrawLocksGo();
// Something else consumed the dirty masks of 'device' (a command buffer's op): when it is the chain's device, the next
// draw keeps the whole device.
void ForgetSnapshotDeltas(const void *device);
// The 10 s "[renut] device snapshots" line (empty with the deltas off); resets its counts.
std::string SnapshotDeltaReport();

// 'up_vertex_bytes' / 'up_index_bytes': the sizes of call.up_vertices /
// call.up_indices, copied now.
void QueueDraw(u32 device_va, const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes);
// Port 1419 (host code round, 2026-12-27): DrawVertices ('start' the first vertex, 'base_vertex' 0) and DrawIndexedVertices
// ('start' the first index), as their hooks get them: the usual draw is queued from its words, any other goes through
// DrawPlainOther (d3d/hooks/draw.cpp: the hooks' looks, then QueueDraw or the recording).
void QueuePlainDraw(u32 device_va, u32 primitive, u32 start, u32 count, u32 base_vertex, bool indexed);
void DrawPlainOther(u32 device_va, u32 primitive, u32 start, u32 count, u32 base_vertex, bool indexed);
// From here on every such draw goes through the hooks' looks: one of what they look at has changed (the game is shutting down,
// or has shown a vertex declaration of its own). Any thread, after the change is stored.
void NoPlainDraws();
// Port 1765: until the device's next whole capture (the first draw of the next step that is shown).
void PausePlainDraws();
// Port 1637: the device begins or ends the recording of a command buffer (its word says so already).
void PlainDrawsWhileRecording(u32 device_va, bool records);

// Port 1091 (renut_kick_draws): a kick was queued (banjo_renut_checks.cpp QueueKickFlush): the draws since are counted anew.
void NoteKickQueued();

// A Begin*Vertices draw whose 'bytes' of vertices the game writes to 'scratch'
// after the call (and optionally 'index_bytes' of indices to 'index_scratch'; asura-nx).
void QueueDeferredDraw(u32 device_va, const DrawCall &call, const u8 *scratch, u32 bytes,
                       const u8 *index_scratch = nullptr, u32 index_bytes = 0);
// Port 1636: BeginVertices of the device whose way is kept, from the hook's words: its scratch memory's address, or 0: the hook's own way.
u32 QueueBeginUsual(u32 device_va, u32 primitive, u32 count, u32 stride);
// ... and that way, once the hook's own looks have found nothing in it: the renderer ready, no recording, no declaration of the game's own.
void KeepBeginWay(u32 device_va, u32 scratch, u32 scratch_bytes);

// Port 1760 (svr2007-nx; renut_merge_immediate_draws): a Begin*Vertices draw whose state is the waiting draw's joins it: where in the
// scratch its vertices go. 0: it does not (QueueDeferredDraw then).
u32 JoinImmediateRun(u32 device_va, const DrawCall &call, u32 bytes, u32 scratch_bytes);

// Queues the device's Begin*Vertices draw with its vertices as they are now,
// and copies those of one it recorded into a command buffer. Every hook calls
// this first for its device.
void FlushDeferredVertices(u32 device_va);

void QueueClear(u32 device_va, u32 flags, const ClearRect *rect, const float color[4], float depth,
                u32 stencil);

void QueueResolve(u32 device_va, u32 flags, const ClearRect *source_rect, u32 dest_texture_va,
                  i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                  const float clear_color[4], float clear_depth, u32 clear_stencil);

} // namespace renut::gpu

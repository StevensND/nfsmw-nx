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

#include <string>

#include <rex/types.h>

#include "renut_engine/gpu/render/draw.h"

namespace renut::gpu {

// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_snapshot_deltas: queued.cpp): a draw keeps only what changed in the device since the
// previous one. At each Swap: the frame's first draw keeps the whole device again.
// nfsmw-nx (2026-12-09): the float constant groups (bit 63 - group) a FlushState cleared from the device's masks before
// the draw was captured (NFSMW's layer); they follow the chain's next delta.
void NoteFlushedConstantGroups(uint64_t vs, uint64_t ps);
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09 night): the dirty tags (m_Pending words 2-4, +0x20/+0x28/+0x30) the same FlushState cleared, for
// the marked deltas' NFSMW map (queued.cpp, NfsmwTagChunks).
void NoteFlushedTags(uint64_t w20, uint64_t w28, uint64_t w30);
// nfsmw-nx (2026-12-12): at a draw's entry, the lines of the chunks every marked delta compares (cache hints only).
void PrefetchAlwaysChunks(u32 device_va);
// nfsmw-nx (2026-12-09): BeginZPass (begin) / EndZPass: the block's draws are drawn twice, depth only and normally.
void QueueZPass(u32 device_va, bool begin);
#endif
void SnapshotDeltasNewFrame();
// Something else consumed the dirty masks of 'device' (a command buffer's op): when it is the chain's device, the next
// draw keeps the whole device.
void ForgetSnapshotDeltas(const void *device);
// The 10 s "[renut] device snapshots" line (empty with the deltas off); resets its counts.
std::string SnapshotDeltaReport();

// 'up_vertex_bytes' / 'up_index_bytes': the sizes of call.up_vertices /
// call.up_indices, copied now.
void QueueDraw(u32 device_va, const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes);

// A Begin*Vertices draw whose 'bytes' of vertices the game writes to 'scratch'
// after the call (and optionally 'index_bytes' of indices to 'index_scratch'; asura-nx).
void QueueDeferredDraw(u32 device_va, const DrawCall &call, const u8 *scratch, u32 bytes,
                       const u8 *index_scratch = nullptr, u32 index_bytes = 0);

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

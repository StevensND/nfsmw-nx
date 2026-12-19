/**
 * @file    gpu/guest/command_buffers.h
 * @brief   D3D command buffers: draws recorded on one device, run on another.
 *
 * N&B records parts of its frame on worker threads, each with its own device
 * between D3DDevice_BeginCommandBuffer and EndCommandBuffer, and runs the
 * buffers on the title device with D3DDevice_RunCommandBuffer. The hooked
 * draw, clear and resolve calls of a recording device are kept with a copy of
 * the device state they read, and replayed through the same draw path when
 * the buffer runs. The guest buffer still gets the originals' packets for the
 * calls that are not replaced; nothing reads them.
 *
 * Every buffer N&B records inherits the vertex and pixel shader float
 * constants: those it does not set itself come from the running device.
 *
 * The recorded buffers have a lock of their own, which these functions take;
 * none of them needs State().mutex. A run is queued for the render thread
 * with the buffers as they are at the call (a buffer recorded again later is
 * a new one), so the game may record the next frame's while it replays.
 */
#pragma once
#include <atomic>

#include <string>

#include <rex/types.h>

#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/guest/guest_memory.h"  // pgr4-nx (2026-12-10): GuestPtr, for the inline test below

namespace renut::gpu {

// True while the device records a command buffer. pgr4-nx (2026-12-10, the game thread's host code): inline (the
// device's command buffer word): every draw hook asked it through a call into command_buffers.cpp.
// Port 761 (NFSMW-Renut, d76c8986): a port whose D3D records none (XDK 2.0.2135) sets kDeviceOffsetCommandBuffer to 0:
// always false, where the word read at another layout's offset was something else.
[[gnu::always_inline]] inline bool IsRecordingCommandBuffer(u32 device_va) {
#if defined(NFSMW_MOTOR_BASE)
  // nfsmw-nx (2026-12-09, as RecordingBuffer): NFSMW's D3D records no command buffer (one device, censo 1.1).
  (void)device_va;
  return false;
#else
  const auto *word = GuestPtr<const be_u32>(device_va + d3d::kDeviceOffsetCommandBuffer);
  return word && u32(*word) != 0;
#endif
}

// halo3-nx (2026-11-03, banjo_renut_recorded_binds; d3d/hooks/shader.cpp): a game thread, at a draw: the id of the
// D3DVertexShader_Bind its shader has now (0: none). The render thread, before that draw: the shader record takes it.
u32 LastBindingOf(u32 shader_va);
// renut-ultimate (2026-12-18, A/B 705): the same answer, the table's probes relaxed when 'relaxed' (d3d/hooks/shader.cpp).
u32 LastBindingOfProbes(u32 shader_va, bool relaxed, int8_t known = -1, bool id_only = false);
// ('id_only': the caller keeps the id alone, which the render thread resolves through its own acquire: no fence after
// relaxed probes. renut-ultimate, A/B 705)
// renut-ultimate (2026-12-18, A/B 724): LastBindingOf's two switches now (bit 0 recorded binds, bit 1 lock-free), for
// a caller that passes them as 'known' (-1: LastBindingOf reads them itself).
int8_t BindingSwitchesNow();
// ssasr-nx (2026-11-27, batch 5 H9): raised when a shader's last binding may have changed (d3d/hooks/shader.cpp).
extern std::atomic<uint32_t> g_last_binding_gen;
void NoteDrawBindingsChanged();  // pgr4-nx (2026-12-11, A/B 606): raised with it (backend/queued.cpp)
void ApplyBindingLocked(u32 id);

// After the original BeginCommandBuffer: drops what the buffer held before.
void BeginRecording(u32 device_va, u32 command_buffer_va);

// Records a draw on a recording device. 'up_vertex_bytes' / 'up_index_bytes'
// are the sizes of call.up_vertices / call.up_indices, copied now, as the GPU
// copies them into the buffer.
void RecordDraw(u32 device_va, const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes);

// Records a Begin*Vertices draw whose 'bytes' of vertex data (and optional
// 'index_bytes' of index data, BeginIndexedVertices': deadpool-nx) the game writes
// to 'scratch' / 'index_scratch' after the call; copied at the device's next hooked call.
void RecordDeferredDraw(u32 device_va, const DrawCall &call, const u8 *scratch, u32 bytes,
                        const u8 *index_scratch = nullptr, u32 index_bytes = 0);

void RecordClear(u32 device_va, u32 flags, const ClearRect *rect, const float color[4],
                 float depth, u32 stencil);

void RecordResolve(u32 device_va, u32 flags, const ClearRect *source_rect, u32 dest_texture_va,
                   i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                   const float clear_color[4], float clear_depth, u32 clear_stencil);

// D3DDevice_RunCommandBuffer on a recording device: records the run.
void RecordRun(u32 device_va, u32 command_buffer_va);
// banjo-nx (2026-10-26, banjo_renut_diag_fast_census): replayed recordings against the frame before's; empty when none.
// (2026-10-29: its own name; it shared render/draw.h's, one definition of the two was linked.)
std::string ReplayRepeatCensusReport();
// banjo-nx (2026-10-28, banjo_renut_diag_packet_census): replayed draws a whole-state keyed cache would answer.
std::string PacketCensusReport();
std::string StateSourceReport();  // banjo-nx (2026-10-26, banjo_renut_diag_fast_census)
std::string RecordLockReport();  // blur-nx (2026-11-17): NewOp's memo census and the record lock's slow paths

// Copies the data of the device's recorded Begin*Vertices draw, if any. Any
// thread, with or without State().mutex.
void FlushRecordedVertices(u32 device_va);
// ssasr-nx (2026-11-26, batch 4 #15): FlushRecordedVertices' fast path inline: nothing of this device's waits
// (blur_renut_flush_fast_local's count; the caller tests HookFastPathsOn).
extern std::atomic<u32> *const g_recorded_pending_by_device;
inline bool RecordedVerticesNoneFor(u32 device_va) {
  // ssasr-nx (2026-11-27): relaxed (was acquire): nonzero goes on to FlushRecordedVertices and its lock.
  return g_recorded_pending_by_device[(device_va * 2654435761u) >> 26].load(std::memory_order_relaxed) == 0;
}

// D3DDevice_RunCommandBuffer on a device that is not recording: queues the
// buffer's replay on it, with the device's state now (the constants the
// buffer inherits).
void QueueRunCommandBuffer(u32 device_va, u32 command_buffer_va);

void ReleaseCommandBuffer(u32 command_buffer_va);

// banjo-nx (2026-10-28, the heap): the spare buffers given back while the heap's room is below 256 MB (checked every
// 5 s; the frame's hook calls it).
void ReleaseSpareBuffersWhenHeapShort();
// banjo-nx (2026-10-28, the console's OOM): the spare buffers given back now (plume's memory pressure callback: a GPU
// memory block found no room in the heap). Any thread; takes only the spares' own lock.
void ReleaseSpareBuffersNow();

// For the memory report: the capacity of the recordings the game's command
// buffers hold now, and of the spare recordings kept for reuse; 'live'
// counts every recording, including older ones queued runs still hold.
struct CommandBufferMemory {
  size_t recorded_bytes = 0;
  size_t recorded = 0;
  size_t spare_bytes = 0;
  size_t spare = 0;
  size_t live = 0;
};
CommandBufferMemory CommandBufferMemoryUsage();

// banjo-nx (2026-10-26, banjo_renut_tags): the 10 s "[renut] recording from marks" line (empty with nothing recorded);
// resets its counts.
std::string TagsReport();
// banjo-nx (2026-10-27, banjo_renut_shadow_sort): the 10 s "[renut] shadow sort" line; resets its counts.
std::string ShadowSortReport();
// banjo-nx (2026-10-27, banjo_renut_shadow_sort): a shader object's content hash and whether its draws may be reordered
// (draw.h ShaderSortableByHash), where it is made; any thread.
void NoteShaderSortKey(u32 va, uint64_t hash, bool sortable);

// sasrt-nx (2026-10-21, sasrt_renut_constant_f4_pending): for a game's D3DDevice_BeginShaderConstantF4 hook, after the original
// succeeded: the range's float constant groups pending again on the device, so a recorded draw takes them from it.
void KeepConstantF4Pending(u32 device_va, bool pixel, u32 start, u32 count);

} // namespace renut::gpu

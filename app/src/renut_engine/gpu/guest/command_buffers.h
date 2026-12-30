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
#include "renut_engine/gpu/guest/resources.h"  // port 1640: AskShaderRecord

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
// blur-nx (2026-11-17, blur_renut_bindings_lockfree): the table LastBindingOfProbes looks in (d3d/hooks/shader.cpp), from this slot on.
inline constexpr u32 kLastBindingSlots = 1u << 14;
extern std::atomic<uint64_t> g_last_binding_fast[kLastBindingSlots];
constexpr u32 LastBindingSlot(u32 shader_va) { return (shader_va * 2654435761u) >> 18; }
static_assert(kLastBindingSlots == 1u << (32 - 18));
// Port 1591 (memory round 3, 2026-12-27): its line asked for: a hint, made where the game sets a vertex shader, some calls before the draw
// that looks it up (console, Katamari's hub: the first probe waited for memory, ~7 us a frame of the drawing thread).
// Port 1640: or the first line of the shader's own record, which answers instead (guest/resources.h).
[[gnu::always_inline]] inline void AskLastBinding(u32 shader_va) {
  if (!AskShaderRecord(shader_va))
    __builtin_prefetch(&g_last_binding_fast[LastBindingSlot(shader_va)]);
}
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
// Port 1412 (host code round, 2026-12-27): with it the immediate Begin*Vertices draws' count of the same device
// (queued.cpp's DeferredOf), hashed the same way: every hook looks at both, one line and one hash for the two, and no
// pointer read first. Two counts, not one word: dmc_record_index_pending_count off can take a recorded count below 0.
struct alignas(8) WaitingVertices {
  std::atomic<u32> recorded{0};  // g_pending_vertices' entries of these devices, under g_record_mutex
  std::atomic<u16> deferred{0};  // the draws in queued.cpp's g_deferred, under its lock
  // Port 1635 (host code round 2, 2026-12-27): 1: the draw in queued.cpp's image ring that waits is one of these devices'. Apart from the
  // count: whoever makes or takes that draw writes this alone, without the count's lock.
  std::atomic<u16> image{0};
};
#if defined(__SWITCH__)
[[gnu::visibility("hidden")]]  // (reached without the GOT)
#endif
extern WaitingVertices g_vertices_waiting[64];
inline u32 VerticesWaitingSlot(u32 device_va) { return (device_va * 2654435761u) >> 26; }
[[gnu::always_inline]] inline bool VerticesWaitingNoneIn(size_t slot) {  // (port 1633: by the slot, when it is known)
  // ssasr-nx (2026-11-27): relaxed (was acquire): nonzero goes on to the flushes and their locks.
  const WaitingVertices &w = g_vertices_waiting[slot];
#if defined(__aarch64__) && defined(__GNUC__)
  // (all of it in one instruction, each word whole: a relaxed load of each was three)
  uint32_t recorded, waiting;
  asm("ldp %w0, %w1, %2" : "=r"(recorded), "=r"(waiting) : "Ump"(w.recorded), "m"(w));
  return (recorded | waiting) == 0;
#else
  return (w.recorded.load(std::memory_order_relaxed) | w.deferred.load(std::memory_order_relaxed) |
          w.image.load(std::memory_order_relaxed)) == 0;
#endif
}
// Port 1638: nothing but the image ring's draw waits for a device of this slot.
[[gnu::always_inline]] inline bool VerticesWaitInImageAlone(size_t slot) {
  const WaitingVertices &w = g_vertices_waiting[slot];
  return (w.recorded.load(std::memory_order_relaxed) | w.deferred.load(std::memory_order_relaxed)) == 0 &&
         w.image.load(std::memory_order_relaxed) != 0;
}
// tabletennis-nx (2026-12-29): nothing but a draw begun in the draw stream ('image' is 2: queued.cpp kWaitsHeld) waits for a device of this slot.
[[gnu::always_inline]] inline bool VerticesWaitBegunAlone(size_t slot) {
  const WaitingVertices &w = g_vertices_waiting[slot];
  return (w.recorded.load(std::memory_order_relaxed) | w.deferred.load(std::memory_order_relaxed)) == 0 &&
         w.image.load(std::memory_order_relaxed) == 2;
}
// Port 1635: whether a draw waits in the image ring for this device (or for another of its slot).
[[gnu::always_inline]] inline bool VerticesWaitInImage(u32 device_va) {
  return g_vertices_waiting[VerticesWaitingSlot(device_va)].image.load(std::memory_order_relaxed) != 0;
}
inline bool VerticesWaitingNone(u32 device_va) { return VerticesWaitingNoneIn(VerticesWaitingSlot(device_va)); }

// D3DDevice_RunCommandBuffer on a device that is not recording: queues the
// buffer's replay on it, with the device's state now (the constants the
// buffer inherits).
void QueueRunCommandBuffer(u32 device_va, u32 command_buffer_va);

void ReleaseCommandBuffer(u32 command_buffer_va);

// banjo-nx (2026-10-28, the heap): the spare buffers given back while the heap's room is below 256 MB (checked every
// 5 s; the frame's hook calls it).
// Port 1699: 'now' and the answer, when to come again, in rex::chrono::RawTicks (backend/memory_report.h LookAtHeap); UINT64_MAX: never.
uint64_t ReleaseSpareBuffersWhenHeapShort(uint64_t now_ticks);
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

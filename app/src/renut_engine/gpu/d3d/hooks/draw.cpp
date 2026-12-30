/**
 * @file    gpu/d3d/hooks/draw.cpp
 * @brief   Draw, clear and resolve entry points, and the shader setters.
 *
 * The draws replace N&B's D3D entirely: the originals would flush the device's
 * dirty state into GPU packets, including binding shaders by reading their
 * microcode, which renderer-owned shader objects do not carry. Clear, Resolve
 * and tiling queue their host work and do the device work of N&B's D3D
 * natively (d3d_native.h): dirty masks, the tiling state, fences on the
 * destination.
 *
 * The host work runs on the render thread (queued.h); a device recording a
 * command buffer records its draws, clears and resolves (command_buffers.h)
 * instead. Neither takes State().mutex here.
 */
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <mutex>
#include <new>  // port 1639
#include <unordered_map>
#include <vector>

#include <rex/cvar.h>
#include <rex/latched_switch.h>  // port 1178
#include <rex/hook.h>

#include "renut_engine/gpu/banjo_renut_select.h"
#include <rex/types.h>

#include "renut_engine/gpu/guest/command_buffers.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/d3d/d3d_native.h"
#include "renut_engine/gpu/d3d/d3d_native_setters.h"  // port 1409: RENUT_QUICK_HOOK
#include "renut_engine/gpu/d3d/code_ahead.h"  // port 1720
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/guest/guest_records.h"
#include "renut_engine/gpu/guest/resources.h"  // port 1183: OwnDeclarationNow
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/cold_start.h"  // port 1889
#include "renut_engine/gpu/backend/queued.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/textures.h"  // port 618: NoteResolvedTextureVa
#include "renut_engine/gpu/backend/video.h"
#include "profiler/profiler.h"  // katamari-nx: the frame boundary at Present
#include <atomic>
#include <rex/cvar.h>

// deadpool-nx (2026-11-17, its checkpoint 8c90b5ca): D3DDevice_DrawIndexedVerticesUP below.
// Port 441 (Theft4-NX's R3: one inline draw's vertices fit in 1 MiB in GTA IV, whose guest physical memory is short).
REXCVAR_DEFINE_INT32(renut_vertices_scratch_mb, 4, "Renut",
                     "The guest scratch Begin*Vertices hands out, per device, in MiB: 1 to 16 (a draw larger than it is "
                     "refused, as before at 4). A port short of guest physical memory can take 1. 4: as before")
    .range(1, 16)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(deadpool_up_min_vertex, true, "Banjo/Enhancements",
                    "deadpool-nx (exact for legal indices): DrawIndexedVerticesUP copies the NumVertices vertices from "
                    "MinVertexIndex on (the base vertex -MinVertexIndex), not MinVertexIndex + NumVertices from vertex 0, "
                    "and a draw with no vertex or no index is not queued. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

using namespace renut::gpu;

// A float argument also takes the GPR (or stack) slot of its position, which
// the marshaling does not skip: the u32 after each double in the hooks'
// parameters stands in for it.

namespace {

constexpr u32 kE_OUTOFMEMORY = 0x8007000Eu;
// D3DVIEWPORT9 {0, 0, 0xFFFF, 0xFFFF, 0.0, 1.0} in N&B's data (unk_82001744):
// the whole surface.
constexpr u32 kFullViewport = 0x820FAEB4;  // katamari-nx: 0x82001744->0x820FAEB4
// D3DRS_HIZWRITEENABLE's index in the render state table.
constexpr u32 kRenderStateHiZWriteEnable = 97;

// Guest memory Begin*Vertices hands out; the game writes one draw's vertices
// into it before its next D3D call. One per device, as devices record on
// different threads.
// Port 441 (2026-11-30; Theft4-NX's R3, renut_vertices_scratch_mb): 4 MiB by default, as before; read once.
std::atomic<u32> g_vertices_scratch_size{0};  // port 455: as RingSinkSize (every BeginVertices reads it)
u32 VerticesScratchSize() {
  u32 size = g_vertices_scratch_size.load(std::memory_order_relaxed);
  if (!size) [[unlikely]] {
    size = u32(std::clamp(int(REXCVAR_GET(renut_vertices_scratch_mb)), 1, 16)) << 20;
    g_vertices_scratch_size.store(size, std::memory_order_relaxed);
  }
  return size;
}
std::mutex g_vertices_scratch_mutex;  // devices call from their own threads
std::unordered_map<u32, u32> g_vertices_scratch;

// Port 1419: the device last given its scratch here, and that scratch, in one word (read and written whole). A device's
// scratch never changes, so whoever reads it reads the truth: the thread's own answers (a call for the thread's block on the
// Switch) are only for a second device.
std::atomic<uint64_t> g_vertices_scratch_last{0};
[[gnu::noinline]] u32 VerticesScratchOther(u32 device);
[[gnu::always_inline]] inline u32 VerticesScratch(u32 device) {
  const uint64_t last = g_vertices_scratch_last.load(std::memory_order_relaxed);
  if (u32(last >> 32) == device && last) [[likely]]
    return u32(last);
  return VerticesScratchOther(device);
}
u32 VerticesScratchOther(u32 device) {
  // blur-nx (2026-11-17, the 24-hour run): a device's scratch never changes once made (the map is never erased), so
  // the thread's last answers are kept and a Begin*Vertices draw takes the lock only for a device new to its thread.
  thread_local u32 t_device[4], t_scratch[4];
  const u32 slot = (device * 2654435761u) >> 30;
  if (t_device[slot] == device && t_scratch[slot])
    return t_scratch[slot];
  std::lock_guard lock(g_vertices_scratch_mutex);
  u32 &scratch = g_vertices_scratch[device];
  if (!scratch)
    scratch = records::AllocPhysicalBlock(VerticesScratchSize());
  t_device[slot] = device;
  t_scratch[slot] = scratch;
  if (scratch)
    g_vertices_scratch_last.store((uint64_t(device) << 32) | scratch, std::memory_order_relaxed);
  return scratch;
}

// Port 1765: 'device' is in a step without its picture (backend/render_thread.h UnseenDevice): what it would draw is left out, what it
// records into a command buffer is not.
bool Active(u32 device) {
  if (render_thread::UnseenDevice() == device && device && !IsRecordingCommandBuffer(device)) [[unlikely]]
    return false;
  auto &s = State();
  // pgr4-nx (2026-12-10, the game thread's host code): relaxed, was acquire (at every draw hook; an acquire load holds
  // every later load back until it completes): the flag only decides whether the draw is queued, and nothing read after
  // it depends on the store that set it.
  return s.host_ready && !s.shutting_down.load(std::memory_order_relaxed);
}

void StoreU32(u32 va, u32 value) {
  if (auto *p = GuestPtr<be_u32>(va))
    *p = value;
}

u32 LoadU32(u32 va) {
  const auto *p = GuestPtr<const be_u32>(va);
  return p ? u32(*p) : 0;
}

bool ReadRect(u32 va, ClearRect &rect) {
  const auto *p = GuestPtr<const be_u32>(va);
  if (!p)
    return false;
  rect = {i32(u32(p[0])), i32(u32(p[1])), i32(u32(p[2])), i32(u32(p[3]))};
  return true;
}

bool ReadVector4(u32 va, float out[4]) {
  const auto *p = GuestPtr<const be_u32>(va);
  if (!p)
    return false;
  for (int i = 0; i < 4; ++i) {
    const u32 bits = p[i];
    std::memcpy(&out[i], &bits, 4);
  }
  return true;
}

// Port 1183 (mf2_nx; own_declaration_rule.h): a draw about to be queued or recorded takes the game's own vertex
// declaration as it is now.
[[gnu::always_inline]] inline void TakeOwnDeclaration(u32 device, DrawCall &call) {
  if (g_own_declarations_seen.load(std::memory_order_relaxed)) [[unlikely]]
    call.own_declaration = OwnDeclarationNow(device);
}

// void D3DDevice_DrawVertices(D3DDevice*, D3DPRIMITIVETYPE, UINT StartVertex,
//                             UINT VertexCount) [0x821FB880]
// Port 1419: with DrawIndexedVertices below: the usual draw queued from its words (QueuePlainDraw), any other DrawPlainOther's.
void D3DDevice_DrawVertices_hook(u32 device, u32 primitive, u32 start_vertex, u32 vertex_count) {
  QueuePlainDraw(device, primitive, start_vertex, vertex_count, 0, false);
}

// Port 1097 (smwos-nx, Web of Shadows; 2026-12-26; reworked): an index buffer whose header the game builds in per-frame
// scratch memory, with its indices, and writes over before the render thread gets to the draw: the header's address was then
// float data (crashes in the index read). With the key on, a draw made outside a command buffer checks the header and takes
// the indices now, as DrawIndexedVerticesUP does (renut_up_index_cache keeps the copies that come again); a header that is
// no index buffer's drops the draw, one whose byte order or range does not fit is left to the render thread, as before.
// Off by default: every draw's indices copied on the game's thread, for a game that needs none of it.
}  // namespace
// (outside: backend/queued.cpp reads it, port 1419)
REXCVAR_DEFINE_BOOL(renut_index_copy_at_draw, false, "Renut",
                    "DrawIndexedVertices checks its index buffer's header and copies the draw's indices when the game "
                    "makes the call, not when the render thread draws (smwos-nx: a game that reuses both within the "
                    "frame crashed). Off by default: a copy at every indexed draw that other games do not need")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
// The draw's indices into 'call' as UP ones (their bytes in 'bytes', 0: left as they are); false: drop the draw.
[[gnu::cold, gnu::noinline]] bool TakeIndicesAtDraw(u32 device, DrawCall &call, u32 &bytes) {
  const u32 header = LoadU32(device + d3d::kDeviceOffsetIndexBuffer);
  const auto *ib = header ? GuestPtr<const d3d::IndexBuffer>(header) : nullptr;
  if (!ib || !call.count)
    return true;
  const u32 common = ib->resource.Common, address = ib->Address, size = ib->Size;
  // A physical address, or one of the physical memory's views: 0x20000000-0x7FFFFFFF is neither.
  if ((common & d3d::kCommonTypeMask) != u32(d3d::ResourceType::IndexBuffer) ||
      (address >= 0x20000000u && address < 0x80000000u)) {
    static std::atomic<u32> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 8)
      RGPU_WARN("[renut] DrawIndexedVertices with no index buffer at {:08X} (Common {:08X}, address {:08X}, size {:08X}; "
                "{} indices from {}): dropped (renut_index_copy_at_draw)", header, common, address, size, call.count,
                call.start_index);
    return false;
  }
  const bool is32 = (common & d3d::kIndexBufferCommon32Bit) != 0;
  const u32 each = is32 ? 4u : 2u, total = size / each;
  const u8 *base = address < 0x20000000u ? GuestPhysicalPtr<const u8>(address) : GuestPtr<const u8>(address);
  if (!base || d3d::IndexBufferEndian(common) != (is32 ? 2u : 1u) || call.count > total ||
      call.start_index > total - call.count)
    return true;
  call.up_indices = base + size_t(call.start_index) * each;
  call.up_indices_32 = is32;
  call.start_index = 0;
  bytes = call.count * each;
  return true;
}

// void D3DDevice_DrawIndexedVertices(D3DDevice*, D3DPRIMITIVETYPE, INT BaseVertexIndex,
//                                    UINT StartIndex, UINT IndexCount) [0x8263F358]
void D3DDevice_DrawIndexedVertices_hook(u32 device, u32 primitive, u32 base_vertex,
                                        u32 start_index, u32 index_count) {
  QueuePlainDraw(device, primitive, start_index, index_count, base_vertex, true);
}

// void D3DDevice_DrawIndexedTessellatedVertices(D3DDevice*, D3DTESSPRIMITIVETYPE,
//     INT BaseVertexIndex, UINT StartIndex, UINT IndexCount) [0x821FF958]
// Replaced like the other draws: the original's state flush binds the shader
// from its microcode, and bugchecks (0xF5) on a tessellation shader without
// the tessellation state the original SetVertexShader keeps. The draw is
// tessellated on the host (DrawCall::tessellation).
void D3DDevice_DrawIndexedTessellatedVertices_hook(u32 device, u32 primitive, u32 base_vertex,
                                                   u32 start_index, u32 index_count) {
  if (!Active(device))
    return;
  DrawCall call;
  call.primitive = primitive;
  call.tessellation = true;
  call.indexed = true;
  call.base_vertex = i32(base_vertex);
  call.start_index = start_index;
  call.count = index_count;
  TakeOwnDeclaration(device, call);
  if (IsRecordingCommandBuffer(device))
    RecordDraw(device, call, 0, 0);
  else
    QueueDraw(device, call, 0, 0);
}

// void D3DDevice_DrawVerticesUP(D3DDevice*, D3DPRIMITIVETYPE, UINT VertexCount,
//                               const void *pVertexStreamZeroData, UINT Stride) [0x821FD698]
void D3DDevice_DrawVerticesUP_hook(u32 device, u32 primitive, u32 vertex_count, u32 data,
                                   u32 stride) {
  if (!Active(device) || !data)
    return;
  DrawCall call;
  call.primitive = primitive;
  call.count = vertex_count;
  call.up_vertices = GuestPtr<const u8>(data);
  call.up_stride = stride;
  call.up_vertex_count = vertex_count;
  TakeOwnDeclaration(device, call);
  if (IsRecordingCommandBuffer(device))
    RecordDraw(device, call, vertex_count * stride, 0);
  else
    QueueDraw(device, call, vertex_count * stride, 0);
}

// void D3DDevice_DrawIndexedVerticesUP(D3DDevice*, D3DPRIMITIVETYPE, UINT MinVertexIndex,
//     UINT NumVertices, UINT IndexCount, const void *pIndexData, D3DFORMAT IndexDataFormat,
//     const void *pVertexStreamZeroData, UINT VertexStreamZeroStride) [0x8263F2B8]
void D3DDevice_DrawIndexedVerticesUP_hook(u32 device, u32 primitive, u32 min_vertex,
                                          u32 num_vertices, u32 index_count, u32 index_data,
                                          u32 index_format, u32 vertex_data, u32 stride) {
  if (!Active(device) || !index_data || !vertex_data)
    return;
  // deadpool-nx (deadpool_up_min_vertex): the vertices the indices can name only (D3D: MinVertexIndex <= every index <
  // MinVertexIndex + NumVertices); BindStreams reads from base vertex + the lowest index, the same vertex as before.
  static std::atomic<int8_t> up_min_vertex_slot{0};  // port 1178
  const bool up_min_vertex =
      ::rex::LatchedFlag(up_min_vertex_slot, [] { return bool(REXCVAR_GET(deadpool_up_min_vertex)); });
  if (up_min_vertex && (!num_vertices || !index_count))
    return;
  DrawCall call;
  call.primitive = primitive;
  call.indexed = true;
  if (up_min_vertex)
    call.base_vertex = -i32(min_vertex);
  call.count = index_count;
  call.up_indices = GuestPtr<const u8>(index_data);
  call.up_indices_32 = (index_format & 4) != 0;  // D3DFMT_INDEX32
  call.up_vertices = GuestPtr<const u8>(up_min_vertex ? vertex_data + min_vertex * stride : vertex_data);
  call.up_stride = stride;
  call.up_vertex_count = up_min_vertex ? num_vertices : min_vertex + num_vertices;
  const u32 vertex_bytes = call.up_vertex_count * stride;
  const u32 index_bytes = index_count * (call.up_indices_32 ? 4 : 2);
  TakeOwnDeclaration(device, call);
  if (IsRecordingCommandBuffer(device))
    RecordDraw(device, call, vertex_bytes, index_bytes);
  else
    QueueDraw(device, call, vertex_bytes, index_bytes);
}

// void *D3DDevice_BeginVertices(D3DDevice*, D3DPRIMITIVETYPE, UINT VertexCount,
//                               UINT VertexStreamZeroStride) [0x821FBD30]
// Callers write the vertices, then end inline by restoring m_pRing from the
// device, so the draw's state is captured now and its vertices copied at the
// device's next hook (FlushDeferredVertices).
// Port 1636 (host code round 2, 2026-12-27): the usual one goes from its words (backend/queued.h QueueBeginUsual), any other here.
[[gnu::noinline]] u32 BeginVerticesOther(u32 device, u32 primitive, u32 vertex_count, u32 stride) {
  const u64 size = u64(vertex_count) * stride;
  if (!size || size > VerticesScratchSize())
    return 0;
  const u32 bytes = u32(size);
  // The inline end: m_pRing = [device + kDeviceOffsetVerticesRingEnd].
  StoreU32(device + d3d::kDeviceOffsetVerticesRingEnd,
           LoadU32(device + u32(offsetof(d3d::Device, m_pRing))));

  const u32 scratch = VerticesScratch(device);
  if (!scratch)
    return 0;
  DrawCall call;
  call.primitive = primitive;
  call.count = vertex_count;
  call.up_vertices = GuestPtr<const u8>(scratch);
  call.up_stride = stride;
  call.up_vertex_count = vertex_count;
  TakeOwnDeclaration(device, call);
  // Either way the device's previous Begin*Vertices data leaves the scratch
  // before the game writes this draw's over it.
  if (IsRecordingCommandBuffer(device))
    RecordDeferredDraw(device, call, call.up_vertices, bytes);
  else if (Active(device)) {
    if (!g_own_declarations_seen.load(std::memory_order_relaxed))
      KeepBeginWay(device, scratch, VerticesScratchSize());  // (for its next ones)
    if (const u32 at = JoinImmediateRun(device, call, bytes, VerticesScratchSize()))  // port 1760: behind the waiting draw's
      return scratch + at;
    QueueDeferredDraw(device, call, call.up_vertices, bytes);
  } else
    FlushDeferredVertices(device);
  return scratch;
}
u32 D3DDevice_BeginVertices_hook(u32 device, u32 primitive, u32 vertex_count, u32 stride) {
  if (const u32 scratch = QueueBeginUsual(device, primitive, vertex_count, stride)) [[likely]]
    return scratch;
  return BeginVerticesOther(device, primitive, vertex_count, stride);
}

}  // namespace

// Port 1419: DrawVertices and DrawIndexedVertices that are not the usual draw (queued.h): the hooks' own steps.
void renut::gpu::DrawPlainOther(u32 device, u32 primitive, u32 start, u32 count, u32 base_vertex, bool indexed) {
  if (!Active(device))
    return;
  DrawCall call;
  call.primitive = primitive;
  call.indexed = indexed;
  call.base_vertex = i32(base_vertex);
  (indexed ? call.start_index : call.start_vertex) = start;
  call.count = count;
  TakeOwnDeclaration(device, call);
  if (IsRecordingCommandBuffer(device)) {
    RecordDraw(device, call, 0, 0);
    return;
  }
  u32 index_bytes = 0;
  static std::atomic<int8_t> copy_at_draw{0};  // port 1097 (its key; port 1419: latched without a guard)
  if (indexed && ::rex::LatchedFlag(copy_at_draw, [] { return bool(REXCVAR_GET(renut_index_copy_at_draw)); }) &&
      !TakeIndicesAtDraw(device, call, index_bytes)) [[unlikely]]
    return;
  QueueDraw(device, call, 0, index_bytes);
}

namespace {

// A clear: the renderer's, recorded or queued, then N&B's device work.
// whole_target: BeginTiling's, of one tile's worth of EDRAM, which on the
// host is the whole tiled target.
void Clear(u32 device, u32 flags, const ClearRect *rect, const float color[4], float z,
           u32 stencil, bool whole_target) {
  const ClearRect *host_rect = whole_target ? nullptr : rect;
  if (IsRecordingCommandBuffer(device))
    RecordClear(device, flags, host_rect, color, z, stencil);
  else if (Active(device))
    QueueClear(device, flags, host_rect, color, z, stencil);
  const native::Rect native_rect = rect ? native::Rect{rect->x1, rect->y1, rect->x2, rect->y2}
                                        : native::Rect{};
  native::Clear(native::DeviceAt(device), flags, rect ? &native_rect : nullptr);
}

// A resolve: the renderer's copy (and clear), then N&B's device work.
void Resolve(u32 device, u32 flags, const ClearRect *rect, u32 dest_texture, i32 dest_x,
             i32 dest_y, u32 dest_level, u32 dest_slice, u32 color_va, float clear_z,
             u32 clear_stencil, u32 parameters) {
  float color[4] = {0, 0, 0, 0};
  const bool has_color = color_va && ReadVector4(color_va, color);
  // Port 618 (f3-nx v1.0.1, f3_resolve_lock_readback): the destination noted here, on the game's thread, when the resolve
  // is issued: the render thread's note comes after the work queued before it, so a lock right after the resolve found
  // the texture not noted yet (three saves of four in F3NX's logs). Nothing while the key is off.
  if (dest_texture && dest_level == 0 && dest_slice == 0)
    NoteResolvedTextureVa(dest_texture);
  if (IsRecordingCommandBuffer(device)) {
    RecordResolve(device, flags, rect, dest_texture, dest_x, dest_y, dest_level, dest_slice,
                  has_color ? color : nullptr, clear_z, clear_stencil);
  } else if (Active(device)) {
    QueueResolve(device, flags, rect, dest_texture, dest_x, dest_y, dest_level, dest_slice,
                 has_color ? color : nullptr, clear_z, clear_stencil);
  }
  native::Resolve(native::DeviceAt(device), flags, dest_texture, clear_z, clear_stencil,
                  parameters);
}

// void D3DDevice_ClearF(D3DDevice*, DWORD Flags, const D3DRECT *pRect,
//                       const D3DVECTOR4 *pColor, float Z, DWORD Stencil) [0x8224F110]
// Z takes r7's slot, so Stencil arrives in r8.
void D3DDevice_ClearF_hook(u32 device, u32 flags, u32 rect_va, u32 color_va, double z,
                           u32 /*z_slot*/, u32 stencil) {
  ClearRect rect;
  const bool has_rect = rect_va && ReadRect(rect_va, rect);
  float color[4] = {0, 0, 0, 0};  // unk_82001160 without one
  if (color_va)
    ReadVector4(color_va, color);
  Clear(device, flags, has_rect ? &rect : nullptr, color, float(z), stencil, false);
}

// void D3DDevice_Clear(D3DDevice*, DWORD Count, const D3DRECT *pRects, DWORD Flags,
//     D3DCOLOR Color, float Z, DWORD Stencil) [0x8224F238]: ClearF with the
// color as a vector (XMLoadColor: each byte as 1 + b / 2^23, scaled by
// 2^23 / 255 and offset), per rect. Z takes r8's slot.
void D3DDevice_Clear_hook(u32 device, u32 count, u32 rects_va, u32 flags, u32 color_argb,
                          double z, u32 /*z_slot*/, u32 stencil) {
  const float scale = std::bit_cast<float>(0x47008081u);  // aG, unk_82001150
  auto channel = [scale](u32 byte) {
    return std::fmaf(std::bit_cast<float>(0x3F800000u | (byte & 0xFF)), scale, -scale);
  };
  const float color[4] = {channel(color_argb >> 16), channel(color_argb >> 8),
                          channel(color_argb), channel(color_argb >> 24)};
  if (!rects_va) {
    Clear(device, flags, nullptr, color, float(z), stencil, false);
    return;
  }
  for (u32 i = 0; i < count; ++i) {
    ClearRect rect;
    if (ReadRect(rects_va + i * 16, rect))
      Clear(device, flags, &rect, color, float(z), stencil, false);
  }
}

// void D3DDevice_Resolve(D3DDevice*, DWORD Flags, const D3DRECT *pSourceRect,
//     D3DBaseTexture *pDestTexture, const D3DPOINT *pDestPoint, UINT DestLevel,
//     UINT DestSliceOrFace, const D3DVECTOR4 *pClearColor, float ClearZ,
//     DWORD ClearStencil, const D3DRESOLVE_PARAMETERS *pParameters) [0x821FC7A0]
// ClearZ is in f1 and takes the first stack slot; ClearStencil and pParameters
// are in the two after it.
void D3DDevice_Resolve_hook(u32 device, u32 flags, u32 rect_va, u32 dest_texture, u32 point_va,
                            u32 dest_level, u32 dest_slice, u32 color_va, double clear_z,
                            u32 /*z_slot*/, u32 clear_stencil, u32 parameters) {
  ClearRect rect;
  const bool has_rect = rect_va && ReadRect(rect_va, rect);
  i32 dest_x = 0, dest_y = 0;
  if (const auto *p = GuestPtr<const be_u32>(point_va)) {
    dest_x = i32(u32(p[0]));
    dest_y = i32(u32(p[1]));
  }
  Resolve(device, flags, has_rect ? &rect : nullptr, dest_texture, dest_x, dest_y, dest_level,
          dest_slice, color_va, float(clear_z), clear_stencil, parameters);
}

// void D3DDevice_BeginTiling(D3DDevice*, DWORD Count, const D3DRECT *pTileRects,
//     const D3DVECTOR4 *pClearColor) [0x82215510]: TU3's build dropped the
// arguments BeginTiling never used (Flags, ClearZ, ClearStencil).
// The surfaces bound from here to EndTiling are backed by targets covering
// every tile (SetTilingExtentLocked). N&B's BeginTiling clears with Z 0.0 and
// stencil 0, unless the device records a one-pass Z pass (Flags3 0x20); its
// ring segment for the tiles is left out.
// katamari-nx (2026-10-30): XDK 2.0.5632's BeginTiling keeps the full public form, BeginTiling(Flags, Count,
// pTileRects, pClearColor, ClearZ, ClearStencil) (sub_824EFBC8: r4 Flags, r5 Count, r6 rects, r7 colour, f1 Z,
// r9 stencil). It clears with ClearZ / ClearStencil and keeps them at +0x3390 / +0x3394 for EndTiling (stfs f31 /
// stw r24 there), stores Flags at +0x337C, sets Flags3 0x20 (and 0x10 with Flags bit 2) when Flags has bit 1, and
// skips its first clear when Flags has bit 0 or Flags3 has 0x20. KatamariBeginTiling passes those through; N&B's
// update form (no Flags, Z 0.0, stencil 0) is the call with flags 0 and the default clear values.
static void BeginTilingImpl(u32 device, u32 count, u32 rects_va, u32 color_va, u32 flags, float clear_z,
                            u32 clear_stencil);
void D3DDevice_BeginTiling_hook(u32 device, u32 count, u32 rects_va, u32 color_va) {
  BeginTilingImpl(device, count, rects_va, color_va, 0, 0.0f, 0);
}
// The clear BeginTiling makes: everything bound, 'width' x 'height' from the corner (the largest tile, from its origin: it covers
// a tile of EDRAM), with the viewport and scissor rect as they were after it. Port 2008: a function of its own, for BeginZPass.
static void ClearTile(native::Device d, u32 device, u32 width, u32 height, const float (&color)[4], float clear_z,
                      u32 clear_stencil) {
  // The viewport (x, y, width, height, min z, max z) and scissor rect, for
  // after the clear.
  float viewport[6];
  for (u32 i = 0; i < 6; ++i)
    viewport[i] = d.F(d3d::kDeviceOffsetViewport + i * 4);  // dmc_devil-nx: d3d.h's (katamari-nx: 0x3170->0x3160)
  i32 scissor[4];
  for (u32 i = 0; i < 4; ++i)
    scissor[i] = i32(d.W(native::off::ScissorRect + i * 4));
  native::SetViewport(d, kFullViewport);
  native::SetScissorRect(d, 0, 0, 0xFFFF, 0xFFFF);  // dword_82001190
  const ClearRect rect{0, 0, i32(width), i32(height)};
  Clear(device, 0x3F, &rect, color, clear_z, clear_stencil, true);
  native::SetViewport(d, viewport[0], viewport[1], viewport[2], viewport[3], viewport[4],
                      viewport[5]);
  native::SetScissorRect(d, scissor[0], scissor[1], scissor[2], scissor[3]);
}
static void BeginTilingImpl(u32 device, u32 count, u32 rects_va, u32 color_va, u32 flags, float clear_z,
                            u32 clear_stencil) {
  if (render_thread::g_push_look.hold_passes) [[likely]]
    cold_start::AskPass(cold_start::Pass::kTiles);  // port 1889: this function's own code and what it sends
  native::Device d = native::DeviceAt(device);
  if (!d)
    return;
  if (flags & 2) {
    d.SetB(native::off::Flags3, d.B(native::off::Flags3) | 0x20 | ((flags & 4) ? 0x10 : 0));
  }
  // Port 1639 (host code round 2, 2026-12-27): the tiles read into an array of this call's own (more than 16, which the device has no room for: a
  // vector as before), and sent in one block with their extent; it was five allocations each frame (the vector growing, its copy, the function).
  constexpr u32 kFewTiles = 16;
  ClearRect few[kFewTiles];
  std::vector<ClearRect> many;
  const bool are_few = count <= kFewTiles;
  u32 read = 0;
  for (; read < count; ++read) {
    ClearRect rect;
    if (!ReadRect(rects_va + read * 16, rect))
      break;
    if (are_few) [[likely]]
      few[read] = rect;
    else
      many.push_back(rect);
  }
  const ClearRect *const tiles = are_few ? few : many.data();
  count = read;
  if (!IsRecordingCommandBuffer(device)) {
    FlushDeferredVertices(device);
    struct TilesItem {
      u32 width = 0, height = 0, count = 0;
    };
    static_assert(std::is_trivially_copyable_v<ClearRect> && alignof(ClearRect) <= alignof(TilesItem));
    auto *const item = new (::operator new(sizeof(TilesItem) + count * sizeof(ClearRect))) TilesItem;  // (the rects behind it)
    item->count = count;
    for (u32 i = 0; i < count; ++i) {
      item->width = std::max(item->width, u32(tiles[i].x2));
      item->height = std::max(item->height, u32(tiles[i].y2));
    }
    if (count)
      std::memcpy(static_cast<void *>(item + 1), tiles, count * sizeof(ClearRect));
    render_thread::Queue([item] {
      SetTilingExtentLocked(item->width, item->height);
      SetTilesLocked(reinterpret_cast<const ClearRect *>(item + 1), item->count);
      ::operator delete(item);
    });
  }

  d.SetW(native::off::TileCount, count);
  u32 extent_x = 0, extent_y = 0;
  for (u32 i = 0; i < count; ++i) {
    const ClearRect &rect = tiles[i];
    extent_x = std::max(extent_x, u32(rect.x2));
    extent_y = std::max(extent_y, u32(rect.y2));
    d.SetW(native::off::TileRects + i * 16, u32(rect.x1));
    d.SetW(native::off::TileRects + i * 16 + 4, u32(rect.y1));
    d.SetW(native::off::TileRects + i * 16 + 8, u32(rect.x2));
    d.SetW(native::off::TileRects + i * 16 + 12, u32(rect.y2));
    d.SetW(native::off::TileOrigins + i * 8, u32(rect.x1) & ~31u);
    d.SetW(native::off::TileOrigins + i * 8 + 4, u32(rect.y1) & ~31u);
  }
  d.SetW(native::off::TilingExtent, extent_x);
  d.SetW(native::off::TilingExtent + 4, extent_y);
  d.SetW(native::off::TilingFlags, flags);  // XDK 2.0.5632 keeps Flags there (N&B's update: 0)

  if (!(flags & 1) && !(d.B(native::off::Flags3) & 0x20)) {
    // The largest tile, from its origin: its clear covers a tile of EDRAM.
    u32 width = 0, height = 0;
    for (u32 i = 0; i < count; ++i) {
      width = std::max(width, u32(tiles[i].x2) - d.W(native::off::TileOrigins + i * 8));
      height = std::max(height, u32(tiles[i].y2) - d.W(native::off::TileOrigins + i * 8 + 4));
    }
    float color[4] = {0, 0, 0, 0};
    if (color_va)
      ReadVector4(color_va, color);
    ClearTile(d, device, width, height, color, clear_z, clear_stencil);
  }
  if (const auto *color = color_va ? GuestPtr<const u8>(color_va) : nullptr)
    std::memcpy(d.bytes + native::off::TilingClearColor, color, 16);  // port 1099: named (d3d_native.h)
  else
    std::memset(d.bytes + native::off::TilingClearColor, 0, 16);
  d.SetF(native::off::TilingClearZ, clear_z);  // flt_82000D18 (XDK 2.0.5632: the ClearZ argument)
  d.SetW(native::off::TilingClearStencil, clear_stencil);  // XDK 2.0.5632: the ClearStencil argument

  const u32 target = d.W(native::off::RenderTargets);
  d.SetW(native::off::TilingSurface, target ? target : d.W(native::off::DepthStencil));
  for (u32 i = 0; i < 5; ++i)  // the 4 targets, then depth
    d.SetW(native::off::TilingSurfaces + i * 4, d.W(native::off::RenderTargets + i * 4));
  d.SetW(native::off::TilingState, 2);
  d.SetB(native::off::Flags, d.B(native::off::Flags) | 0x20);
  d.SetW(native::off::PredicationSet, 0);
  native::UpdateTilePredicated(d);
  d.SetW(native::off::RunPredicationState, 0);
  d.SetW(native::off::Predication, ~0u);
  d.SetW(native::off::TilePredication, 0);
  d.SetW(native::off::RunPredication, 0);
  // The tiles' commands go into a ring segment of their own from a KickOff.
  native::KickOff(device);
  native::SetViewport(d, kFullViewport);
  native::ResetAllState(d);
}

// HRESULT D3DDevice_EndTiling(D3DDevice*, D3DBaseTexture *pDestTexture,
//     const D3DVECTOR4 *pClearColor) [0x821B17C0]: TU3's build dropped the
// arguments EndTiling never used (ResolveFlags, pResolveRects, ClearZ,
// ClearStencil, pParameters).
// N&B's EndTiling resolves each tile's rect (flags 0x300: color and depth
// cleared) with BeginTiling's clear values, the last one with pClearColor,
// Z 1.0 and stencil 0. The host resolve reads each rect from the full-size
// target. Left out: the tiles' ring segment, D3D's WorkerDpc callback that
// replays it per tile, and its fence's packets.
// katamari-nx (2026-10-30): XDK 2.0.5632's EndTiling keeps the full form, EndTiling(ResolveFlags, pResolveRects,
// pDestTexture, pClearColor, ClearZ, ClearStencil, pParameters) (sub_824F0150: r4, r5, r6, r7, f1, r9, r10). Every
// tile but the last resolves with ResolveFlags | 0x100 when a colour target is bound (+0x3090) | 0x200 when a depth
// surface is (+0x30A0), BeginTiling's clear values (+0x3380 colour, +0x3390 Z, +0x3394 stencil) and no parameters;
// the last with ResolveFlags, the caller's colour, Z, stencil and parameters. The dest point is each tile's origin
// in both. (N&B's update dropped these arguments: always 0x300, then Z 1.0, stencil 0.) The game passes no
// pResolveRects (all three calls at 0x8272F2E0..0x8272F384): a non-null one is logged and the tiles used.
static u32 EndTilingImpl(u32 device, bool katamari, u32 resolve_flags, u32 rects_va, u32 dest_texture, u32 color_va,
                         float clear_z, u32 clear_stencil, u32 params);
u32 D3DDevice_EndTiling_hook(u32 device, u32 dest_texture, u32 color_va) {
  return EndTilingImpl(device, false, 0x300, 0, dest_texture, color_va, 1.0f, 0, 0);
}
static u32 EndTilingImpl(u32 device, bool katamari, u32 resolve_flags, u32 rects_va, u32 dest_texture, u32 color_va,
                         float clear_z, u32 clear_stencil, u32 params) {
  native::Device d = native::DeviceAt(device);
  if (!d)
    return 0;
  if (rects_va) {
    static bool once = false;
    if (!once) {
      once = true;
      RGPU_WARN("[katamari] EndTiling with pResolveRects 0x{:08X}: resolving the tiles' rects instead", rects_va);
    }
  }
  const u32 count = d.W(native::off::TileCount);
  if (dest_texture) {
    for (u32 i = 0; i < count; ++i) {
      const u32 tile = native::off::TileRects + i * 16;
      ClearRect rect{i32(d.W(tile)), i32(d.W(tile + 4)), i32(d.W(tile + 8)), i32(d.W(tile + 12))};
      // A tile at the surface's edge resolves to a multiple of 8.
      const u32 surface = d.W(native::off::TilingSurface);
      const auto *s = surface ? GuestPtr<const be_u32>(surface) : nullptr;
      const u32 size = s ? u32(s[9]) : 0;
      if (u32(rect.x2) == (size >> 18) + 1)
        rect.x2 = i32((u32(rect.x2) + 7) & ~7u);
      if (u32(rect.y2) == native::Extract(size, 3, 15) + 1)
        rect.y2 = i32((u32(rect.y2) + 7) & ~7u);
      native::SetPredication(d, 3u << (i * 2));
      native::SetRenderState(d, kRenderStateHiZWriteEnable,
                             (d.B(native::off::Flags3) & 0x20) ? 0 : 2);
      const i32 dest_x = i32(d.W(tile)), dest_y = i32(d.W(tile + 4));
      if (i + 1 < count) {
        u32 flags = resolve_flags;
        if (katamari) {
          if (d.W(native::off::RenderTargets))
            flags |= 0x100;
          if (d.W(native::off::DepthStencil))
            flags |= 0x200;
        }
        Resolve(device, flags, &rect, dest_texture, dest_x, dest_y, 0, 0, device + native::off::TilingClearColor,
                d.F(native::off::TilingClearZ), d.W(native::off::TilingClearStencil), 0);
      } else {
        Resolve(device, resolve_flags, &rect, dest_texture, dest_x, dest_y, 0, 0, color_va,
                clear_z /*N&B: flt_82000C1C*/, clear_stencil, params);
      }
    }
  }
  native::SetPredication(d, 0);
  native::SetRenderState(d, kRenderStateHiZWriteEnable, 2);
  if (count != 1) {
    // Around the WorkerDpc callback.
    native::SetPredication(d, 0x80000000u);
    native::SetPredication(d, 0);
  }
  native::KickOff(device);

  d.SetB(native::off::Flags3, d.B(native::off::Flags3) & 0xCF);
  d.SetB(native::off::Flags, d.B(native::off::Flags) & 0xDF);
  d.SetW(native::off::TilingSurface, 0);
  d.SetW(native::off::PredicationSet, 0);
  native::UpdateTilePredicated(d);
  d.SetW(native::off::RunPredicationState, 0);
  d.SetW(native::off::Predication, ~0u);
  d.SetW(native::off::TilePredication, 0);
  d.SetW(native::off::RunPredication, 0);
  // sub_821DF678: the segment's fence, unless the device's command memory ran
  // out (EndCommandBuffer marks a device so until the next Begin).
  const bool out_of_memory = (d.B(native::off::Flags1) & 0x20) != 0;
  if (out_of_memory) {
    d.SetB(native::off::Flags1, d.B(native::off::Flags1) & 0xDF);
    native::RewindRing(d);
  } else {
    native::SetFence(device);
  }
  native::SetViewport(d, kFullViewport);

  if (!IsRecordingCommandBuffer(device)) {
    render_thread::Queue([] {
      SetTilingExtentLocked(0, 0);
      SetTilesLocked(nullptr, 0);
    });
  }
  if (out_of_memory) {
    native::ResetAllState(d);
    return kE_OUTOFMEMORY;
  }
  return 0;
}

// Port 2008 (splatterhouse-nx, 2026-12-25): void D3DDevice_BeginZPass(D3DDevice*, DWORD Flags) and HRESULT D3DDevice_EndZPass(D3DDevice*), around
// a game's opaque draws. The console records the draws between them once and runs them twice, depth first: the picture is that of one run, which is
// what the renderer draws. Their own code writes packets for the ring and patches them, which nothing here reads. What must be kept is
// BeginZPass's clear: BeginTiling with Flags bit 1 (a one-pass Z pass: Flags3 0x20 until EndTiling) leaves its clear to it. Katamari's XDK, or the
// game, has neither: a port binds them at its addresses (splatterhouse-nx: sub_8223B7B0 and sub_8223BF60, its CDevice's layout as Sonic 4's).
constexpr u32 kDeviceTiles = (native::off::TileOrigins - native::off::TileRects) / 16;  // the tiles a device has room for: 15
void D3DDevice_BeginZPass_hook(u32 device, u32 /*flags*/) {
  native::Device d = native::DeviceAt(device);
  if (!d || (d.W(native::off::TilingFlags) & 1) || !(d.B(native::off::Flags3) & 0x20))
    return;  // (no clear asked for, or BeginTiling has made it)
  u32 width = 0, height = 0;
  for (u32 i = 0, count = std::min(u32(d.W(native::off::TileCount)), kDeviceTiles); i < count; ++i) {
    width = std::max(width, d.W(native::off::TileRects + i * 16 + 8) - d.W(native::off::TileOrigins + i * 8));
    height = std::max(height, d.W(native::off::TileRects + i * 16 + 12) - d.W(native::off::TileOrigins + i * 8 + 4));
  }
  if (!width || !height)
    return;
  float color[4];
  for (u32 i = 0; i < 4; ++i)
    color[i] = d.F(native::off::TilingClearColor + i * 4);
  ClearTile(d, device, width, height, color, d.F(native::off::TilingClearZ), d.W(native::off::TilingClearStencil));
}
u32 D3DDevice_EndZPass_hook(u32 /*device*/) { return 0; }

// void D3DDevice_BeginExport(D3DDevice*, DWORD Index, D3DResource*, DWORD Flags)
// [0x82237FE8]. The renderer finds a draw's memexport streams in its shaders.
void D3DDevice_BeginExport_hook(u32 device, u32 index, u32 resource, u32 flags) {
  native::BeginExport(native::DeviceAt(device), index, resource, flags);
}

// void D3DDevice_EndExport(D3DDevice*, DWORD Index, D3DResource*, DWORD Flags)
// [0x82237D80]: the resource is busy until the current fence, which completes
// once the render thread has written the stream's results.
void D3DDevice_EndExport_hook(u32 device, u32 index, u32 resource, u32 flags) {
  native::EndExport(native::DeviceAt(device), index, resource, flags);
}

// void D3DDevice_Present(D3DDevice*) [0x826352B8]: the automatic back buffer
// resolved into the automatic front buffer, then Swap. N&B creates its device
// without an automatic front buffer, so its callers (XUI, the threaded movie
// player) have nothing to resolve to.
void D3DDevice_Present_hook(u32 device) {
  native::Device d = native::DeviceAt(device);
  if (!d)
    return;
  FlushDeferredVertices(device);
  float viewport[6];
  for (u32 i = 0; i < 6; ++i)
    viewport[i] = d.F(d3d::kDeviceOffsetViewport + i * 4);  // dmc_devil-nx: d3d.h's (katamari-nx: 0x3170->0x3160)
  i32 scissor[4];
  for (u32 i = 0; i < 4; ++i)
    scissor[i] = i32(d.W(native::off::ScissorRect + i * 4));
  native::SetRenderTarget(d, 0, d.W(native::off::AutoBackBuffer));
  // SynchronizeToPresentationInterval (0x82258778): its swap callback and wait
  // go into the ring; the swap is pending.
  native::SetPredication(d, 0);
  d.SetB(native::off::Flags1, d.B(native::off::Flags1) | d3d::kSwapFlagPending);
  const u32 front_buffer = d.W(native::off::AutoFrontBuffer);
  if (front_buffer)
    Resolve(device, 0, nullptr, front_buffer, 0, 0, 0, 0, 0, 1.0f, 0, 0);
  native::KickOff(device);
  native::SetViewport(d, viewport[0], viewport[1], viewport[2], viewport[3], viewport[4],
                      viewport[5]);
  native::SetScissorRect(d, scissor[0], scissor[1], scissor[2], scissor[3]);
  native::Swap(device, front_buffer, device + native::off::SwapParameters);
  // katamari-nx: one game frame ends at Present (N&B's ended at its appMainDraw hook, renut_engine/FPS.cpp): frame
  // time, the Switch profiler's frame marks, the stall watchdog. blur-nx (2026-11-17): g_banjo_game_frames is counted
  // in the Swap hook (device.cpp) that native::Swap above runs: Blur swaps without Present.
  banjo::profiler::FrameBoundary();
}

// void D3DDevice_SetVertexShader(D3DDevice*, D3DVertexShader*) [0x821F90D8]
void D3DDevice_SetVertexShader_hook(u32 device, u32 shader) {
  native::SetVertexShader(native::DeviceAt(device), shader);
}

// void D3DDevice_SetPixelShader(D3DDevice*, D3DPixelShader*) [0x821F58A8]
void D3DDevice_SetPixelShader_hook(u32 device, u32 shader) {
  native::SetPixelShader(native::DeviceAt(device), shader);
}

} // namespace

BANJO_RENUT_HOOK(sub_824D9D08, D3DDevice_DrawVertices_hook);  // D3DDevice_DrawVertices  // katamari-nx: N&B sub_821FB880, signature 0.90 (next 0.77)
BANJO_RENUT_HOOK(sub_824DA0F0, D3DDevice_DrawIndexedVertices_hook);  // D3DDevice_DrawIndexedVertices  // katamari-nx: N&B sub_8263F358, signature 0.87 (next 0.78)
BANJO_RENUT_HOOK(sub_824DA9C0, D3DDevice_DrawIndexedTessellatedVertices_hook);  // D3DDevice_DrawIndexedTessellatedVertices  // katamari-nx: N&B sub_821FF958, signature 0.86 (next 0.65)
BANJO_RENUT_HOOK(sub_824D9758, D3DDevice_DrawVerticesUP_hook);  // D3DDevice_DrawVerticesUP  // katamari-nx: N&B sub_821FD698, D3DDevice_DrawVerticesUP: BeginVertices-style reserve, reads VerticesRingEnd +13428 (N&B +13444) and the flags +10940; sig 0.69/0.55
BANJO_RENUT_UNHOOKED_HOOK(sub_8263F2B8, D3DDevice_DrawIndexedVerticesUP_hook);  // D3DDevice_DrawIndexedVerticesUP  // katamari-nx: not hooked (D3DDevice_DrawIndexedVerticesUP: no counterpart found (sig 0.32))
BANJO_RENUT_HOOK(sub_824D92B8, D3DDevice_BeginVertices_hook);  // D3DDevice_BeginVertices  // katamari-nx: N&B sub_821FBD30, signature 0.87 (next 0.70)
// asura-nx: HRESULT D3DDevice_BeginIndexedVertices(D3DDevice*, D3DPRIMITIVETYPE, INT BaseVertexIndex, UINT NumVertices,
//     UINT IndexCount, D3DFORMAT IndexDataFormat, UINT VertexStreamZeroStride, void **ppIndexData, void **ppVertexData):
// r3-r10 and the ninth argument at sp+84. The vertices and the indices go to the device's scratch (indices after the
// vertices, 16-byte aligned) and the draw is deferred like BeginVertices'; the inline end is EndIndexedVertices.
// Katamari's XDK: not found here. A port binds it at its address with BANJO_RENUT_HOOK_RAW (asura-nx: sub_82999080).
// (Unlike BeginVertices, asura-nx's form does not record into a command buffer being recorded.)
// deadpool-nx (8c90b5ca): its BeginIndexedVertices recorded a draw inside a command buffer being recorded, as
// BeginVertices does here (RecordDeferredDraw, its indices copied at the device's next hooked call with its vertices).
REXCVAR_DEFINE_BOOL(deadpool_begin_indexed_record, true, "Banjo/Enhancements",
                    "deadpool-nx: a BeginIndexedVertices draw (a port that binds the hook) made while the device records "
                    "a command buffer goes into that buffer, as BeginVertices' does. false: queued at once, as "
                    "asura-nx's form (and the console never) does")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
BANJO_RENUT_UNHOOKED_HOOK_RAW(sub_BeginIndexedVertices) {
  const u32 device = ctx.r3.u32;
  const u32 primitive = ctx.r4.u32;
  const i32 base_vertex = i32(ctx.r5.u32);
  const u32 num_vertices = ctx.r6.u32;
  const u32 index_count = ctx.r7.u32;
  const u32 index_format = ctx.r8.u32;
  const u32 stride = ctx.r9.u32;
  const u32 pp_index_data = ctx.r10.u32;
  const u32 pp_vertex_data = LoadU32(ctx.r1.u32 + 84u);
  const bool indices_32 = (index_format & 4u) != 0;  // D3DFMT_INDEX32
  const u64 vert_bytes = u64(num_vertices) * stride;
  const u64 idx_bytes = u64(index_count) * (indices_32 ? 4u : 2u);
  const u64 vert_aligned = (vert_bytes + 15ull) & ~15ull;
  const u64 idx_padded = (idx_bytes + 3ull) & ~3ull;
  if (!vert_bytes || !idx_bytes || vert_aligned + idx_padded > VerticesScratchSize()) {
    if (pp_index_data)
      StoreU32(pp_index_data, 0);
    if (pp_vertex_data)
      StoreU32(pp_vertex_data, 0);
    ctx.r3.u64 = kE_OUTOFMEMORY;
    return;
  }
  const u32 scratch = VerticesScratch(device);
  if (!scratch) {
    if (pp_index_data)
      StoreU32(pp_index_data, 0);
    if (pp_vertex_data)
      StoreU32(pp_vertex_data, 0);
    ctx.r3.u64 = kE_OUTOFMEMORY;
    return;
  }
  StoreU32(device + d3d::kDeviceOffsetVerticesRingEnd,
           LoadU32(device + u32(offsetof(d3d::Device, m_pRing))));
  const u32 vert_scratch = scratch;
  const u32 idx_scratch = scratch + u32(vert_aligned);
  if (pp_index_data)
    StoreU32(pp_index_data, idx_scratch);
  if (pp_vertex_data)
    StoreU32(pp_vertex_data, vert_scratch);
  DrawCall call;
  call.primitive = primitive;
  call.indexed = true;
  call.base_vertex = base_vertex;
  call.count = index_count;
  call.up_vertices = GuestPtr<const u8>(vert_scratch);
  call.up_stride = stride;
  call.up_vertex_count = num_vertices;
  call.up_indices = GuestPtr<const u8>(idx_scratch);
  call.up_indices_32 = indices_32;
  static std::atomic<int8_t> record_slot{0};  // port 1178
  const bool record = ::rex::LatchedFlag(record_slot, [] { return bool(REXCVAR_GET(deadpool_begin_indexed_record)); });
  TakeOwnDeclaration(device, call);
  if (record && IsRecordingCommandBuffer(device))
    RecordDeferredDraw(device, call, call.up_vertices, u32(vert_bytes), call.up_indices, u32(idx_bytes));
  else if (Active(device))
    QueueDeferredDraw(device, call, call.up_vertices, u32(vert_bytes), call.up_indices, u32(idx_bytes));
  else
    FlushDeferredVertices(device);
  ctx.r3.u64 = 0;
}
// Port 1720 (gpu/d3d/code_ahead.h): what a Clear and a Resolve run.
RENUT_CODE_PIECE(g_code_clear_hook, kClear, &Clear, 9);
RENUT_CODE_PIECE(g_code_clear_queue, kClear, &renut::gpu::QueueClear, 7);
RENUT_CODE_PIECE(g_code_resolve_hook, kResolve, &Resolve, 16);
RENUT_CODE_PIECE(g_code_resolve_queue, kResolve, &renut::gpu::QueueResolve, 37);
BANJO_RENUT_HOOK(sub_824F3248, D3DDevice_ClearF_hook);  // D3DDevice_ClearF  // katamari-nx: N&B sub_8224F110, D3DDevice_ClearF: sig 0.71/0.40; reads the targets +12432.. and tiling surfaces +12720.. as N&B +12448 / +12736
BANJO_RENUT_HOOK(sub_824F3370, D3DDevice_Clear_hook);  // D3DDevice_Clear  // katamari-nx: N&B sub_8224F238, signature 0.84 (next 0.36)
BANJO_RENUT_HOOK(sub_824F12B8, D3DDevice_Resolve_hook);  // D3DDevice_Resolve  // katamari-nx: N&B sub_821FC7A0, signature 0.78 (next 0.33)
BANJO_RENUT_UNHOOKED_HOOK_SHARED(sub_82246798, D3DDevice_BeginTiling_hook);  // D3DDevice_BeginTiling: N&B's update form, see below
BANJO_RENUT_UNHOOKED_HOOK(sub_821E17C0, D3DDevice_EndTiling_hook);  // D3DDevice_EndTiling: N&B's update form, see below
// katamari-nx (2026-10-30): XDK 2.0.5632's BeginTiling (sub_824EFBC8: it stores the count at TileCount +0x31C4 and
// the targets at TilingSurfaces +0x31B0, where the zones put N&B's fields; the game calls it at 0x8271E62C) and
// EndTiling (sub_824F0150: sig 0.66/0.36, resolves through Resolve sub_824F12B8; called at 0x8272F2E0..0x8272F384),
// with their full arguments read from the registers (the float argument takes r8's place: ClearStencil is r9).
BANJO_RENUT_HOOK_RAW(sub_824EFBC8) {
  BeginTilingImpl(ctx.r3.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r4.u32, float(ctx.f1.f64), ctx.r9.u32);
}
BANJO_RENUT_HOOK_RAW(sub_824F0150) {
  ctx.r3.u64 = EndTilingImpl(ctx.r3.u32, true, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, float(ctx.f1.f64),
                             ctx.r9.u32, ctx.r10.u32);
}
BANJO_RENUT_UNHOOKED_HOOK(sub_BeginZPass, D3DDevice_BeginZPass_hook);  // D3DDevice_BeginZPass: a port's address (port 2008)
BANJO_RENUT_UNHOOKED_HOOK(sub_EndZPass, D3DDevice_EndZPass_hook);  // D3DDevice_EndZPass: a port's address (port 2008)
BANJO_RENUT_UNHOOKED_HOOK_SHARED(sub_82237FE8, D3DDevice_BeginExport_hook);  // D3DDevice_BeginExport  // katamari-nx: not hooked (D3DDevice_BeginExport: XDK 2.0.5632 has no memexport functions (as feedingfrenzy2-nx found for 6534))
BANJO_RENUT_UNHOOKED_HOOK_SHARED(sub_82237D80, D3DDevice_EndExport_hook);  // D3DDevice_EndExport  // katamari-nx: not hooked (D3DDevice_EndExport: as above)
BANJO_RENUT_HOOK(sub_824E9428, D3DDevice_Present_hook);  // D3DDevice_Present  // katamari-nx: N&B sub_826352B8, D3DDevice_Present: SynchronizeToPresentationInterval sub_824E89E8, Resolve sub_824F12B8, KickOff sub_824E0298, then Swap sub_824E8E90; sig 0.43/0.26
// Port 1409 (host code round, 2026-12-27): SetVertexShader and SetPixelShader for the drawing device, in the hook itself
// (QuickHook, banjo_renut_select.h; d3d_native_setters.h): the words native::SetVertexShader and SetPixelShader keep, stored
// and marked by the same rule.
namespace banjo::renut_gpu {
RENUT_QUICK_HOOK(D3DDevice_SetVertexShader_hook,
                 const bool other = d.ChangeW(::renut::gpu::native::setters::kVertexShader, ctx.r4.u32);
                 d.SetB(::renut::gpu::native::off::Flags2, d.B(::renut::gpu::native::off::Flags2) & 0x7F);
                 if (::renut::gpu::native::g_setter_hot.round4 & ::renut::gpu::native::kRound4AskBinding)  // port 1591
                   ::renut::gpu::AskLastBinding(ctx.r4.u32);
                 if (other && ::renut::gpu::native::setters::AsksForRecords())  // port 1831
                   ::renut::gpu::ask_ahead::Shader(ctx.r4.u32);
                 return true;)
RENUT_QUICK_HOOK(D3DDevice_SetPixelShader_hook,
                 if (d.ChangeW(::renut::gpu::native::setters::kPixelShader, ctx.r4.u32) &&
                     ::renut::gpu::native::setters::AsksForRecords())  // port 1831
                   ::renut::gpu::ask_ahead::Shader(ctx.r4.u32);
                 return true;)
}  // namespace banjo::renut_gpu
BANJO_RENUT_HOOK(sub_824D4930, D3DDevice_SetVertexShader_hook);  // D3DDevice_SetVertexShader  // katamari-nx: N&B sub_821F90D8, signature 0.87 (next 0.75)
BANJO_RENUT_HOOK(sub_824D4630, D3DDevice_SetPixelShader_hook);  // D3DDevice_SetPixelShader  // katamari-nx: N&B sub_821F58A8, signature 0.85 (next 0.73)

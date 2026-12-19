//ClearF, Resolve, the tiling and Begin*Vertices of the game, for the deko3d renderer at Direct3D level.
//
// All these originals are safe with the scratch ring (they do not wait for the GPU), so they run as they are: the device's
// mirror is exactly as the game's D3D leaves it. The hook queues the host's work first, with the snapshot of the device
// as it is at the call:
//   - ClearF (8259A500): the clear. Clear (8259A450) only calls ClearF, once a rectangle, with the colour already in
//     float4: it needs no hook. The ClearF calls Resolve makes inside (0x100/0x200) are not queued: the host's resolve
//     already clears (ResolveStateLocked).
//   - Resolve (82592538): the copy (and its clear). The game keeps the next fence in pDestTexture+4 and waits for it
//     before it reads the destination with the CPU (the exposure).
//   - BeginTiling (825992F0) / EndTiling (82599680): the host has no EDRAM; the targets cover every tile
//     (SetTilingExtentLocked) and the scene is drawn once. BeginTiling's clear and EndTiling's resolves by tile (each
//     with its SetPredication) go through the hooks of ClearF and Resolve. The counter of deferred blocks EndTiling
//     leaves in flight is handled by anillo.cpp (825AAC08).
//   - BeginVertices (825932D8): the original reserves the vertices in the ring (inline memory) and returns the pointer;
//     the game writes them afterwards. The draw is queued with the snapshot already taken and the vertices are copied at
//     the device's next hook (FlushDeferredVertices), before a fence says that memory can be reused. DrawVerticesUP
//     (82593588) is BeginVertices + memcpy + EndVertices: it goes through here.
//     BeginIndexedVertices / DrawIndexedVerticesUP (82593600 / 82593940) have no callers in the game: if one showed up,
//     it is noted once and drawn with the game's D3D (without an image).
#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "renut_engine/gpu/backend/queued.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "imagen.h"
#include "nfsmw_d3d.h"
#include "seleccion.h"
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/surfaces.h"

using namespace renut::gpu;

namespace deko3d_nfsmw {
namespace {

// Inside one of the game's Resolve calls (its inner ClearF is not queued). Only the game's thread that calls the D3D.
thread_local bool t_en_resolve = false;

constexpr u32 kMaxBaldosas = 15;  // BeginTiling copies 240 bytes of each tile table

u32 L32(u32 va) {
  const auto *p = GuestPtr<const be_u32>(va);
  return p ? u32(*p) : 0;
}

bool LeerRect(u32 va, ClearRect &rect) {
  const auto *p = va ? GuestPtr<const be_u32>(va) : nullptr;
  if (!p)
    return false;
  rect = {i32(u32(p[0])), i32(u32(p[1])), i32(u32(p[2])), i32(u32(p[3]))};
  return true;
}

bool LeerVector4(u32 va, float out[4]) {
  const auto *p = va ? GuestPtr<const be_u32>(va) : nullptr;
  if (!p)
    return false;
  for (int i = 0; i < 4; ++i) {
    const u32 bits = p[i];
    std::memcpy(&out[i], &bits, 4);
  }
  return true;
}

// Argument n (from 0, counting the floating point ones) that goes on the stack: r1 + 0x54 + (n - 8) * 8
// (rex/ppc/function.h, the same convention as HostToGuestFunction).
u32 ArgumentoPila(const PPCContext &ctx, u32 n) {
  return L32(ctx.r1.u32 + 0x54 + (n - 8) * 8);
}

}  // namespace
}  // namespace deko3d_nfsmw

namespace deko3d_nfsmw {
u32 g_ultimo_resolve = 0;
}  // namespace deko3d_nfsmw

using namespace deko3d_nfsmw;

DK_NFSMW_ORIGINAL(sub_8259A500);
DK_NFSMW_ORIGINAL(sub_82592538);
DK_NFSMW_ORIGINAL(sub_825992F0);
DK_NFSMW_ORIGINAL(sub_82599680);
DK_NFSMW_ORIGINAL(sub_825932D8);
DK_NFSMW_ORIGINAL(sub_82593600);

// void ClearF(dev r3, DWORD Flags r4, const D3DRECT *pRect r5, const D3DVECTOR4 *pColor r6, float Z f1,
//             DWORD Stencil r8) [8259A500]. Flags: 0x1-0x8 destinos 0-3, 0x10 Z, 0x20 stencil.
DK_NFSMW_GANCHO_CRUDO(sub_8259A500) {
  const u32 dev = ctx.r3.u32;
  if (!t_en_resolve && Listo()) {
    const u32 flags = ctx.r4.u32;
    ClearRect rect;
    const bool con_rect = LeerRect(ctx.r5.u32, rect);
    float color[4] = {0, 0, 0, 0};  // without pColor: (0,0,0,0) as a constant
    LeerVector4(ctx.r6.u32, color);
    QueueClear(dev, flags, con_rect ? &rect : nullptr, color, float(ctx.f1.f64), ctx.r8.u32);
  }
  __imp__sub_8259A500(ctx, base);
}

// HRESULT Resolve(dev r3, Flags r4, const D3DRECT *pSourceRect r5, D3DBaseTexture *pDestTexture r6,
//     const D3DPOINT *pDestPoint r7, DestLevel r8, DestSliceOrFace r9, const D3DVECTOR4 *pClearColor r10,
//     float ClearZ f1 (su hueco: argumento 8), DWORD ClearStencil (argumento 9), pParameters (argumento 10)) [82592538]
DK_NFSMW_GANCHO_CRUDO(sub_82592538) {
  const u32 dev = ctx.r3.u32;
  if (Listo()) {
    ClearRect rect;
    const bool con_rect = LeerRect(ctx.r5.u32, rect);
    i32 x = 0, y = 0;
    if (const auto *p = ctx.r7.u32 ? GuestPtr<const be_u32>(ctx.r7.u32) : nullptr) {
      x = i32(u32(p[0]));
      y = i32(u32(p[1]));
    }
    float color[4] = {0, 0, 0, 0};
    const bool con_color = LeerVector4(ctx.r10.u32, color);
    QueueResolve(dev, ctx.r4.u32, con_rect ? &rect : nullptr, ctx.r6.u32, x, y, ctx.r8.u32, ctx.r9.u32,
                 con_color ? color : nullptr, float(ctx.f1.f64), ArgumentoPila(ctx, 9));
  }
  g_ultimo_resolve = ctx.r6.u32;
  t_en_resolve = true;
  __imp__sub_82592538(ctx, base);
  t_en_resolve = false;
}

// void BeginTiling(dev r3, DWORD Flags r4, DWORD Count r5, const D3DRECT *pTileRects r6) [825992F0]
DK_NFSMW_GANCHO_CRUDO(sub_825992F0) {
  const u32 dev = ctx.r3.u32;
  std::vector<ClearRect> baldosas;
  const u32 cuenta = std::min(ctx.r5.u32, kMaxBaldosas);
  for (u32 i = 0; i < cuenta; ++i) {
    ClearRect rect;
    if (!LeerRect(ctx.r6.u32 + i * 16, rect))
      break;
    // Only ordered, non-negative, screen-sized rectangles; a negative x2/y2 taken to u32 would make surfaces of
    // thousands of millions of texels (SetTilingExtentLocked).
    constexpr i32 kMaxLado = 8192;
    if (rect.x1 < 0 || rect.y1 < 0 || rect.x2 <= rect.x1 || rect.y2 <= rect.y1 || rect.x2 > kMaxLado ||
        rect.y2 > kMaxLado) {
      static std::atomic<uint32_t> anotados{0};
      if (anotados.fetch_add(1) < 8)
        REXLOG_WARN("[deko3d_d3d] BeginTiling: baldosa {} descartada ({},{})-({},{})", i, rect.x1, rect.y1,
                    rect.x2, rect.y2);
      continue;
    }
    baldosas.push_back(rect);
  }
  FlushDeferredVertices(dev);
  u32 ancho = 0, alto = 0;
  for (const ClearRect &r : baldosas) {
    ancho = std::max(ancho, u32(r.x2));
    alto = std::max(alto, u32(r.y2));
  }
  // Before the original: its ClearF of the whole tiling already goes against the full-size targets.
  render_thread::Queue([baldosas, ancho, alto] {
    SetTilingExtentLocked(ancho, alto);
    SetTilesLocked(baldosas.data(), u32(baldosas.size()));
  });
  __imp__sub_825992F0(ctx, base);
}

// HRESULT EndTiling(dev r3, ResolveFlags r4, -, D3DBaseTexture *pDestTexture r6, const D3DVECTOR4 *pClearColor r7)
// [82599680]: a Resolve a tile (each goes through the hook), then the end of the tiling.
DK_NFSMW_GANCHO_CRUDO(sub_82599680) {
  __imp__sub_82599680(ctx, base);
  render_thread::Queue([] {
    SetTilingExtentLocked(0, 0);
    SetTilesLocked(nullptr, 0);
  });
}

// BeginZPass (825999D8) / EndZPass (82599A88): the scene's block the Xbox 360 runs twice (depth only and normal;
// 824431F0 queues it if byte 0x82A2CEDA is not zero). The originals only write packets and the block byte
// (dev+10432); EndZPass goes through 825AAC08 (anillo.cpp). The engine records the draws in between and draws them
// twice (backend/queued.cpp, QueueZPass).
DK_NFSMW_ORIGINAL(sub_825999D8);
DK_NFSMW_ORIGINAL(sub_82599A88);

DK_NFSMW_GANCHO_CRUDO(sub_825999D8) {
  const u32 dev = ctx.r3.u32;
  {
    static std::atomic<uint32_t> llamadas{0};
    if (llamadas.fetch_add(1) == 0)
      REXLOG_INFO("[deko3d_d3d] BeginZPass llamado por primera vez (desde {:08X})", u32(ctx.lr));
  }
  __imp__sub_825999D8(ctx, base);
  if (Listo())
    QueueZPass(dev, true);
}

DK_NFSMW_GANCHO_CRUDO(sub_82599A88) {
  const u32 dev = ctx.r3.u32;
  __imp__sub_82599A88(ctx, base);
  if (Listo())
    QueueZPass(dev, false);
}

// void *BeginVertices(dev r3, D3DPRIMITIVETYPE prim r4, UINT VertexCount r5, UINT Stride r6) [825932D8]
DK_NFSMW_GANCHO_CRUDO(sub_825932D8) {
  const u32 dev = ctx.r3.u32, primitiva = ctx.r4.u32, cuenta = ctx.r5.u32, zancada = ctx.r6.u32;
  // The previous one, if the game has called nothing of the device since, has its vertices written.
  FlushDeferredVertices(dev);
  const deko3d_nfsmw::ConstantesImagen imagen(dev);  // the final pass's yellow filter and blur (imagen.h)
  __imp__sub_825932D8(ctx, base);
  const u32 datos = ctx.r3.u32;
  const u64 bytes = u64(cuenta) * zancada;
  if (!datos || !bytes || bytes > (1u << 24) || !Listo())
    return;
  const u8 *p = GuestPtr<const u8>(datos);
  DiagnosticarSaltosDev(dev, cuenta);  // nfsmw_diag_saltos (diagnostics only)
  NotarDibujoConsulta(p, zancada, cuenta);  // nfsmw_diag_sol (diagnostics only)
  DrawCall call;
  call.primitive = primitiva & 0x3F;
  call.count = cuenta;
  call.up_vertices = p;
  call.up_stride = zancada;
  call.up_vertex_count = cuenta;
  QueueDeferredDraw(dev, call, p, u32(bytes));
}

// HRESULT BeginIndexedVertices(...) [82593600]: no known callers.
DK_NFSMW_GANCHO_CRUDO(sub_82593600) {
  static std::atomic<bool> anotado{false};
  if (!anotado.exchange(true))
    REXLOG_WARN("Deko3D-NFSMW: BeginIndexedVertices (82593600) llamado desde {:08X}: no se dibuja en el anfitrión",
                u32(ctx.lr));
  __imp__sub_82593600(ctx, base);
}

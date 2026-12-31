#include "store_cards.h"
//The ring, the fences, the waits, InsertCallback and the Swap of the game's D3D, for the deko3d renderer at Direct3D
// level.
//
// The ring is not rewound by hand: the original manager (KickOff 82597268 -> KickOffSegment 82596930 -> 825965C0) already
// goes round the 2 MB secondary ring, and its waits only look at two words the GPU writes in the block
// fb = [dev+10384]: [fb+0] the last completed fence and [fb+4] the ring's position with its generation. So:
//   1. 82596C18, the only place where the D3D hands work to the hardware (INDIRECT_BUFFER in the primary ring and
//      CP_RB_WPTR by MMIO), does nothing: nobody reads the ring.
//   2. After the fence increment 82596F90 (each KickOff that does not record): [fb+4] at once (the ring's inline data,
//      the vertices of Begin*Vertices, are copied before: FlushDeferredVertices) and [fb+0] = the fence when the render
//      thread has read the earlier work (render_thread::QueueFenceCompletion): the game reuses vertices and memory by
//      fence.
//   3. 825AAC08 (EndTiling, EndZPass) adds deferred blocks to dev+10492 that only a worker thread woken by a GPU
//      callback takes off; without a GPU it never goes down and BlockUntilIdle spins for ever: it is left as it was.
//   4. InsertCallback: the packet is written (in the scratch ring) and fn(ctx) is queued for when the render thread gets
//      there (guest/callbacks.h), except the worker's (825AAA10) and Synchronize's (82598798), which only release GPU
//      waits.
//   5. CBlocker_Check (825A5D18), the wait of all the D3D's waits: it does not count "ticks" up to the hang handler
//      (which without a callback runs a trap) but runs the notices that are due and waits for the render thread to
//      complete something.
//   6. Swap: the original (counts, the frame's fences, VdSwap, which only writes packets) and then the frame to the
//      render thread, which presents it; render_thread::QueueFrame limits the frames in flight, which KickOffSegment's
//      wait for fence N-2 no longer holds back.
#include <atomic>
#include <chrono>
#include <cmath>
#include <iterator>
#include <optional>
#include <thread>

#include <rex/cvar.h>  // port 161
#include <rex/hook.h>
#include <rex/frame_latency.h>
#include <rex/logging.h>
#include <rex/types.h>

#include "renut_engine/gpu/backend/memory_report.h"
#include "renut_engine/gpu/backend/queued.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_checks.h"
#include "nfsmw_d3d.h"
#include "seleccion.h"
#include "renut_engine/gpu/guest/callbacks.h"
#include "renut_engine/gpu/guest/command_buffers.h"  // ReleaseSpareBuffersWhenHeapShort
#include "renut_engine/display_sync.h"  // the base's NotePresented
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/pipeline.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/perf/frame_stats.h"

using namespace renut::gpu;

// nfsmw-nx (2026-12-07, port 161 of renut_nx_ultimate_base, fnxf_xiii's; exact).
REXCVAR_DEFINE_BOOL(banjo_renut_bookkeeping_after_present, true, "Banjo/Enhancements",
                    "Port 161: the render thread's frame bookkeeping (texture and stream-cache frames, the memory "
                    "report) after Video::Present, not before it (fnxf_xiii: 15-37 ms spikes there held the submit "
                    "back). The resolution latch stays before. The same frames")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace nfsmw::extras {
void CadaFotograma(uint8_t* base);  // nfsmw/nfsmw_extras.cpp: Black Edition and the UG2 bonus
}

namespace deko3d_nfsmw {
namespace {
bool BookkeepingAfterPresent() {  // port 161 (once a frame, on the render thread)
  static const bool on = REXCVAR_GET(banjo_renut_bookkeeping_after_present);
  return on;
}

constexpr u32 kBloqueVallas = 10384;      // -> fb: +0 última valla completada, +4 posición | generación
constexpr u32 kVallaSiguiente = 10396;    // goes up by 2 (82596F90)
constexpr u32 kPosicionPateo = 13528;     // dev+0 of the last kick
constexpr u32 kGeneracionPateo = 13532;   // dev+14004 of the last kick (its 2 low bits)
constexpr u32 kBloquesEnVuelo = 10492;    // 825AAC08 adds them; the worker thread takes them off
constexpr u32 kRetrollamadaTrabajador = 0x825AAA10;
constexpr u32 kRetrollamadaSincronizar = 0x82598798;

void DiagnosticarPreculler() {
  // Read only, on the game's thread. The list of accepted instances lives on the stack of 82445660 (+96); no pointer
  // to that stack is looked for or kept from another thread.
  static auto ultimo = std::chrono::steady_clock::now();
  const auto ahora = std::chrono::steady_clock::now();
  if (ahora - ultimo < std::chrono::seconds(10))
    return;
  ultimo = ahora;
  const auto leer32 = [](u32 va) { return u32(*GuestPtr<const be_u32>(va)); };
  const auto leer16 = [](u32 va) { return i32(int16_t(u16(*GuestPtr<const be_u16>(va)))); };
  // Retail addresses: 824C3468 loads the counter; 824C3168 publishes player 1's section.
  const i32 desactivaciones = i32(leer32(0x82A2D3A8));
  const i32 seccion = i32(leer32(0x828FA34C));
  constexpr u32 gestor = 0x82C52C48;  // 824C3168: lis -32059; addi 11336
  constexpr u32 lista = gestor + 0x10;
  i32 visibles = -1, filas_preculler = -1;
  bool tabla_preculler = false;
  i32 excepcion_booboo = -1, seccion_instancias = -1;
  const u32 camara = leer32(0x82A38070u + 112 + 64);  // eViews[1].pCamera
  if (camara >= 0x80000000u && camara < 0xE0000000u - 80 && !(camara & 3)) {
    const double x = float(*GuestPtr<const be_f32>(camara + 64));
    const double y = float(*GuestPtr<const be_f32>(camara + 68));
    if (std::isfinite(x) && std::isfinite(y) && x >= -2147483648.0 && x <= 2147483647.0 &&
        y >= -2147483648.0 && y <= 2147483647.0) {
      const u32 cx = u32(i32(x)) >> 5, cy = u32(i32(y)) >> 5;
      // Diagnostics only: the same masks of 824C0A70 and 824C3468 over the current position.
      const u32 bit = ((cy << 7) & 0x3F80u) | (cx & 0x7Fu);
      excepcion_booboo = (*GuestPtr<const u8>(0x82A24BA8u + (bit >> 3)) >> (bit & 7)) & 1;
      if (desactivaciones <= 0 && !excepcion_booboo)
        seccion_instancias = i32(((cy << 5) & 0x3E0u) | (cx & 0x1Fu));
    }
  }
  // Persistent list of drivable sections: the same search by number as VisibleSectionManager. A sanity bound; it
  // neither calls FindDrivableSection nor computes the culling again.
  u32 nodo = leer32(lista);
  for (u32 n = 0; seccion >= 0 && nodo && nodo != lista && n < 2800; ++n) {
    if (nodo < 0x80000000u || nodo >= 0xE0000000u - 0xA4 || (nodo & 3))
      break;
    if (leer16(nodo + 12) == seccion) {
      visibles = leer16(nodo + 16);  // 824C3168: NumVisibleSections and the table at +18
      break;
    }
    nodo = leer32(nodo);
  }
  if (seccion >= 0 && seccion < 2800) {
    const u32 usuario = leer32(gestor + 0x60 + u32(seccion) * 4);
    if (usuario >= 0x80000000u && usuario < 0xE0000000u - 8 && !(usuario & 3)) {
      const u32 cabecera = leer32(usuario + 4);
      if (cabecera >= 0x80000000u && cabecera < 0xE0000000u - 56 && !(cabecera & 3)) {
        tabla_preculler = leer32(cabecera + 48) != 0;
        filas_preculler = i32(leer32(cabecera + 52));
      }
    }
  }
  // PrecullerMode has no 0/2/3 selector in this retail build: 824C3468 applies effective mode 1, the counter > 0,
  // BooBoo and the exception of views 13/14.
  REXLOG_INFO("[preculler] PrecullerMode=1 (efectivo retail, sin selector depurable) "
              "DisablePrecullerCounter={} preculler_permitido={} PVS_seccion_jugador1={} "
              "PVS_secciones_visibles={} tabla_preculler={} filas={} usuarios_cargados={} "
              "BooBoo_jugador1={} preculler_seccion_jugador1_en_Swap={} "
              "(seccion preculler calculada solo para diagnostico; -1=no disponible/desactivada; "
              "descartes_instancias=no publicados)",
              desactivaciones, desactivaciones <= 0, seccion, visibles, tabla_preculler, filas_preculler,
              leer32(gestor + 0x2C20), excepcion_booboo, seccion_instancias);
}

void Escribir32(u32 va, u32 valor) {
  if (auto *p = GuestPtr<be_u32>(va)) {
    *p = valor;
    RexStoreCardsMarkGuest(va, 4);
  }
}

}  // namespace
}  // namespace deko3d_nfsmw

using namespace deko3d_nfsmw;

DK_NFSMW_ORIGINAL(sub_82596F90);
DK_NFSMW_ORIGINAL(sub_825AAC08);
DK_NFSMW_ORIGINAL(sub_82597D48);
DK_NFSMW_ORIGINAL(sub_825989D8);

// void 82596C18(dev r3, {words, address} r4, r5): the submission to the primary ring. Without hardware, nothing; with
// dev+10433 & 0x04 the original does nothing either, and its callers do not use what it leaves in r3.
DK_NFSMW_GANCHO_CRUDO(sub_82596C18) {}

// u32 *82596F90(dev r3, u32 *write r4): writes the fence's two EVENT_WRITE_SHD (in the scratch ring), raises
// dev+10396 and keeps the position in dev+13528/13532; returns r4 + 32.
DK_NFSMW_GANCHO_CRUDO(sub_82596F90) {
  const u32 dev = ctx.r3.u32;
  __imp__sub_82596F90(ctx, base);
  Dispositivo d = DispositivoEn(dev);
  if (!d)
    return;
  // What the host still reads of this stretch's guest memory, before the game is told it can reuse it: the vertices
  // of Begin*Vertices (in the ring) and the fills of vertices and textures.
  FlushDeferredVertices(dev);
  banjo::renut_gpu::checks::QueueKickFlush();
  const u32 fb = d.W(kBloqueVallas);
  if (!fb)
    return;
  const u32 valla = d.W(kVallaSiguiente) - 2;
  Escribir32(fb + 4, d.W(kPosicionPateo) | (d.W(kGeneracionPateo) & 3));
  render_thread::QueueFenceCompletion(fb, valla, LastCallback());
  RunReadyCallbacks();
}

// 825AAC08(dev r3, count r4, mask r5): publishes the deferred blocks of EndTiling / EndZPass for the worker thread.
// Without a GPU nobody repeats them (the engine draws the scene once): dev+10492 is left as it was.
DK_NFSMW_GANCHO_CRUDO(sub_825AAC08) {
  Dispositivo d = DispositivoEn(ctx.r3.u32);
  const u32 en_vuelo = d ? d.W(kBloquesEnVuelo) : 0;
  __imp__sub_825AAC08(ctx, base);
  if (d)
    d.SetW(kBloquesEnVuelo, en_vuelo);
}

// void InsertCallback(dev r3, DWORD flags r4, void (*fn)(DWORD) r5, DWORD ctx r6) [82597D48]
DK_NFSMW_GANCHO_CRUDO(sub_82597D48) {
  const u32 fn = ctx.r5.u32, contexto = ctx.r6.u32;
  __imp__sub_82597D48(ctx, base);
  if (fn && fn != kRetrollamadaTrabajador && fn != kRetrollamadaSincronizar)
    InsertCallback(fn, contexto);
}

// BOOL CBlocker_Check(CBlocker *r3) [825A5D18]: 1 = keep waiting, 0 = leave. Whoever waits looks at the condition
// again (BlockOnFence 82597690 on [fb+0], the allocator 82596500 on [fb+4]).
DK_NFSMW_GANCHO_CRUDO(sub_825A5D18) {
  RunReadyCallbacks();
  const auto inicio = std::chrono::steady_clock::now();
  const bool sigue = render_thread::WaitForFenceProgress(std::chrono::milliseconds(2));
  renut::frame_stats::OnGameThreadWait(
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - inicio).count());
  // Without a render thread nothing would complete the fence: as in the original's mode without hardware, it leaves.
  ctx.r3.u64 = sigue ? 1 : 0;
}

// void SynchronizeToPresentationInterval(dev r3) [82598868]: the game's pace (vblank at 30 Hz, PresentInterval). On
// the Xbox 360 the CPU does not wait here: the original leaves in the ring a GPU wait (WAIT_REG_MEM) that callback
// 82598798 releases in the vblank interrupt, when PresentInterval vblanks (dev+15600, raised by ISR 82597960) have
// passed since the last frame released (dev+15604); then it notes dev+15604 = dev+15600. The work behind it (Resolve,
// Swap) waits for the GPU, and the game for its fences. Without a GPU that wait disappeared and the game ran at the
// monitor's rate. Here the game's thread waits, with the same count; the fine adjustment by the scan line
// (PresentImmediateThreshold) is not made. A limit of 100 ms in case the vblank stops (without a vblank thread
// nothing would raise it).
DK_NFSMW_ORIGINAL(sub_82598868);
DK_NFSMW_GANCHO_CRUDO(sub_82598868) {
  const u32 dev = ctx.r3.u32;
  __imp__sub_82598868(ctx, base);
  Dispositivo d = DispositivoEn(dev);
  if (!d)
    return;
  constexpr u32 kIntervalo = 13772, kVblanks = 15600, kVblankSoltado = 15604, kFrontal = 13976;
  const u32 intervalo = d.W(kIntervalo);
  if (intervalo == 0x80000000u || !d.W(kFrontal))  // immediate, or without a front buffer: the original does not wait either
    return;
  const auto limite = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  while (d.W(kVblanks) - d.W(kVblankSoltado) < intervalo) {
    if (std::chrono::steady_clock::now() >= limite)
      break;
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  d.SetW(kVblankSoltado, d.W(kVblanks));
}

// void Swap(dev r3, D3DTexture *pFrontBuffer r4, const D3DVIDEO_SCALER_PARAMETERS *r5) [825989D8]
DK_NFSMW_GANCHO_CRUDO(sub_825989D8) {
  DiagnosticarPreculler();
  nfsmw::extras::CadaFotograma(base);
  renut::frame_stats::OnGameFrame();
  rex::latency::NoteGuestSwap();
  const uint64_t swap = rex::latency::SwapCount();
  const u32 dev = ctx.r3.u32, frontal = ctx.r4.u32;
  const u32 resuelto = g_ultimo_resolve;  // diagnóstico (D5)
  // The game's gamma ramp (D3DGAMMARAMP at dev+14060: red, green and blue, 256 big-endian 16-bit values), as it is
  // now: the base's presentation applies it (Video::NoteGameGamma, the form of SetGammaRamp).
  Video::NoteGameGamma(GuestPtr<const uint8_t>(dev + d3d::kDeviceOffsetGammaRamp), false);
  FlushDeferredVertices(dev);
  SnapshotDeltasNewFrame();  // The next frame starts with a complete snapshot.
  __imp__sub_825989D8(ctx, base);
  if (!Listo())
    return;
  // What the Swap hands to the render thread, in a ring (port 1696): QueueFrame returns with kMaxFramesAhead frames unfinished at most.
  struct alignas(64) DatosSwap {
    u32 frontal, resuelto;
    uint64_t swap;
    std::optional<d3d::TextureFetchConstant> formato;  // port 1252
  };
  static DatosSwap datos[8];
  static_assert(std::size(datos) >= render_thread::kMaxFramesAhead + 2);
  DatosSwap &estos = datos[swap % std::size(datos)];
  estos.frontal = frontal;
  estos.resuelto = resuelto;
  estos.swap = swap;
  // Port 1252: the front buffer's header as the game gives it (it can be another than the resolve's).
  estos.formato.reset();
  if (const auto *cabecera = PresentResolvedAliasOn() ? GuestPtr<const d3d::BaseTexture>(frontal) : nullptr)
    estos.formato = cabecera->Format;
  render_thread::QueueFrame([](void *arg) {
    const DatosSwap &d = *static_cast<const DatosSwap *>(arg);
    const uint64_t swap = d.swap;
    const bool despues = BookkeepingAfterPresent();  // port 161
    PresentImage image;
    {
      std::lock_guard lock(State().mutex);
      const u32 frontal = d.formato ? PresentTextureVaLocked(d.frontal, *d.formato) : d.frontal;
      image = FrontBufferImageLocked(frontal);
      // Diagnostics of the first image: ten Swaps in a row of every 600 (the game may alternate front buffers: one of
      // every 60 only sees the even ones), with the buffer, whether there is an image and whether it is a resolve's
      // destination.
      static uint32_t swaps = 0;
      if (swaps++ % 600 < 10) {
        REXLOG_INFO("[deko3d_d3d] Swap {}: búfer frontal {:08X} (último resolve a {:08X}) -> {} ({}x{})", swaps - 1,
                    d.frontal, d.resuelto, image.texture ? "imagen" : "SIN IMAGEN", image.width, image.height);
      }
      if (image.texture)
        State().last_front_buffer = frontal;
      // nfsmw-nx (2026-12-07, port 161 of renut_nx_ultimate_base: fnxf_xiii's banjo_renut_bookkeeping_after_present):
      // the frame's texture and stream-cache bookkeeping and the memory report after the present: the frame goes to
      // the GPU and the display first, and the bookkeeping runs while the GPU draws it (fnxf_xiii: 15-37 ms spikes
      // there held the submit back). It still comes before the next frame's commands (one render thread). The
      // resolution latch stays before the present: the swapchain follows it (05/11, live 720p/1080p).
      if (!despues) {
        AdvanceTextureFrameLocked();
        AdvanceStreamCacheFrameLocked();
      }
      LatchResolutionScaleLocked();
    }
    if (!despues)
      MaybeLookAtHeap();  // port 1699: the memory report, the unused pipelines and the spare buffers
    Video::NotePresentingSwap(swap);
    Video::Present(image.texture ? &image : nullptr);
    if (despues) {
      std::lock_guard lock(State().mutex);
      AdvanceTextureFrameLocked();
      AdvanceStreamCacheFrameLocked();
    }
    if (despues)
      MaybeLookAtHeap();
    rex::latency::NotePresented(swap);
    banjo::display_sync::NotePresented(swap);  // like the base's Swap
  }, &estos);
  RunReadyCallbacks();
}

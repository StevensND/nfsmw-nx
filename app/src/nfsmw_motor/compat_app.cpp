// What the engine of renut_nx_ultimate_base expects of the app that carries it and this port does not have (in the
// base it comes from files outside this build), and what this port's app expects of the renderer (frame counters,
// scene diagnostics).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>

#include <rex/logging.h>

#include <rex/cvar.h>

#include "profiler/profiler.h"
#include "renut_engine/gpu/d3d/code_ahead.h"
#include "renut_engine/gpu/d3d/d3d_native.h"
#include "renut_engine/perf/frame_stats.h"

// ---------------------------------------------------------------------------------------------------------------
// The cvars of banjo-nx's native renderer the engine reads (banjo_renut_tuning.cpp), with this game's values.
// ---------------------------------------------------------------------------------------------------------------
REXCVAR_DEFINE_BOOL(banjo_gpu_blend_skip, true, "NFSMW-NX",
                    "Los píxeles transparentes cuya mezcla dejaría el destino RGBA8 igual se descartan antes de la mezcla "
                    "(la imagen es la misma; banjo-nx, de sa2-nx)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_tess_grid, true, "NFSMW-NX", "Parches teselados dibujados con índices (NFSMW no tesela)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// false for this game (GPU hangs at the start of a race without robustness).
REXCVAR_DEFINE_BOOL(banjo_gpu_robustness_off, false, "NFSMW-NX", "Pipelines sin robustez de búferes e imágenes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_gpu_bool_spec, true, "NFSMW-NX",
                    "Pipelines especializados con los valores de las constantes booleanas que prueban sus shaders")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Core 2, and the render thread on core 1: faster than unpinned, with the same audio.
REXCVAR_DEFINE_INT32(banjo_background_compile_core, 2, "NFSMW-NX",
                     "Núcleo de los hilos de compilación de fondo del renderizador (-1 = sin fijar)")
    .range(-1, 3);
REXCVAR_DEFINE_BOOL(banjo_gpu_nvk_draw_contract, false, "NFSMW-NX", "Contrato por dibujo de NVK (no se usa con deko3d)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_prewarm_threads, 1, "NFSMW-NX", "Hilos que precalientan la lista de pipelines").range(1, 3);
REXCVAR_DEFINE_INT32(banjo_ring_core, 1, "NFSMW-NX", "Núcleo del hilo de render del renderizador (-1 = sin fijar)")
    .range(-1, 3);
// Port 1097 (in renut_nx_ultimate_base, d3d/hooks/draw.cpp, which NFSMW does not compile): its draws do not copy the indices.
REXCVAR_DEFINE_BOOL(renut_index_copy_at_draw, false, "NFSMW-NX", "Copiar los índices al pedir el dibujo (no se usa)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 2045 (en renut_nx_ultimate_base, katamari_keys.cpp; renut_engine/wake_boost.h).
REXCVAR_DEFINE_INT32(renut_wake_priority, 0, "NFSMW-NX",
                     "Prioridad del hilo que hace los fotogramas mientras espera (0 = no se sube)")
    .range(0, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 742: the pace LSFG wants the game at (0: none); lsfg_present.cpp writes it.
std::atomic<int> g_renut_lsfg_hold_fps{0};
// The A/B tests of ports 1680-1689 (audio), not in this build: banjo_renut_tuning.cpp writes it.
int rex_sound_ab_off_ = 0;
REXCVAR_DEFINE_BOOL(masseffect_native_nvk_cbufs, false, "NFSMW-NX", "Parche de NVK (no se usa con deko3d)");
REXCVAR_DEFINE_BOOL(masseffect_native_nvk_dynamic, false, "NFSMW-NX", "Parche de NVK (no se usa con deko3d)");
REXCVAR_DEFINE_BOOL(masseffect_native_nvk_emission, false, "NFSMW-NX", "Parche de NVK (no se usa con deko3d)");
REXCVAR_DEFINE_INT32(masseffect_native_nvk_measure, 0, "NFSMW-NX", "Medida de NVK (no se usa con deko3d)")
    .range(0, 4096);
REXCVAR_DEFINE_BOOL(masseffect_native_nvk_preload, false, "NFSMW-NX", "Parche de NVK (no se usa con deko3d)");
REXCVAR_DEFINE_BOOL(masseffect_native_set4_differences, false, "NFSMW-NX", "Parche de NVK (no se usa con deko3d)");

// ---------------------------------------------------------------------------------------------------------------
// The base's profiler, to this port's panel (nfsmw_panel_perfil.cpp).
// ---------------------------------------------------------------------------------------------------------------
namespace nfsmw::panel_perfil {
void AnotarFotogramaJuego();
void AnotarPresentacion();
void AnotarGpu(double ms);
void AnotarHiloDeRender(double ms);
}  // namespace nfsmw::panel_perfil

// Each second's [fotogramas] line: the game's frames, the worst interval and how many go over 33.4 ms, and the render
// thread and the GPU of the renderer's frames in that second (mean and worst). At INFO level.
REXCVAR_DEFINE_BOOL(nfsmw_fotogramas_por_segundo, true, "NFSMW-NX",
                    "Una línea por segundo en el registro ([fotogramas], nivel info): fotogramas, el peor, cuántos pasan "
                    "de 33,4 ms, y el hilo de render y la GPU (media y peor)");
namespace nfsmw::contador {
namespace {
struct Segundo {
  uint32_t fotogramas = 0, lentos = 0;
  double peor = 0.0;
  double render = 0.0, render_peor = 0.0, gpu = 0.0, gpu_peor = 0.0;
  uint32_t render_n = 0, gpu_n = 0;
};
std::mutex g_segundo_mutex;
Segundo g_segundo;
}  // namespace
void AnotarRender(double ms) {
  std::lock_guard lock(g_segundo_mutex);
  g_segundo.render += ms;
  g_segundo.render_peor = std::max(g_segundo.render_peor, ms);
  ++g_segundo.render_n;
}
void AnotarGpu(double ms) {
  std::lock_guard lock(g_segundo_mutex);
  g_segundo.gpu += ms;
  g_segundo.gpu_peor = std::max(g_segundo.gpu_peor, ms);
  ++g_segundo.gpu_n;
}
}  // namespace nfsmw::contador

namespace banjo::profiler {
void FrameBoundaryAtSwap(std::chrono::steady_clock::time_point) { nfsmw::panel_perfil::AnotarFotogramaJuego(); }
void SetGpuFrameMs(double ms) {
  nfsmw::panel_perfil::AnotarGpu(ms);
  nfsmw::contador::AnotarGpu(ms);
}
void RecordHostPresent() { nfsmw::panel_perfil::AnotarPresentacion(); }
void SetRenderThreadMs(double ms) {
  nfsmw::panel_perfil::AnotarHiloDeRender(ms);
  nfsmw::contador::AnotarRender(ms);
}
std::string ThreadCpuUsage() { return {}; }
ProcessCpuUsage QueryProcessCpuUsage() { return {}; }
}  // namespace banjo::profiler

// ---------------------------------------------------------------------------------------------------------------
// The game's frames. The base gives them at each Swap (perf/frame_stats.cpp, OnGameFrame -> FotogramaJuego).
// ---------------------------------------------------------------------------------------------------------------
namespace nfsmw::guardia30 {
void Latir(double ms);  // nfsmw_recorte_sombras.cpp: the 30 FPS guard and the peak cut
}  // namespace nfsmw::guardia30

namespace nfsmw::contador {
// The frames of the last closed second (the screen's counter, renut_engine/Fps.h).
std::atomic<uint32_t> g_fotogramas_segundo{0};
uint32_t FotogramasUltimoSegundo() { return g_fotogramas_segundo.load(std::memory_order_relaxed); }
// Those of the last second up to now (the moving window, for Status Monitor).
constexpr uint32_t kAnillo = 256;
std::atomic<int64_t> g_fin_fotograma[kAnillo];
std::atomic<uint32_t> g_siguiente{0};
// LSFG's generated ones, in their own ring: the thread that presents them writes them down (lsfg_present.cpp).
std::atomic<int64_t> g_fin_generado[kAnillo];
std::atomic<uint32_t> g_siguiente_generado{0};

// A generated frame, already presented (LSFG's present thread, the only one that writes here).
void FotogramaGenerado() {
  const uint32_t i = g_siguiente_generado.load(std::memory_order_relaxed);
  g_fin_generado[i % kAnillo].store(std::chrono::steady_clock::now().time_since_epoch().count(),
                                    std::memory_order_relaxed);
  g_siguiente_generado.store(i + 1, std::memory_order_release);
}

// The frames of a ring later than 'desde'.
unsigned CuentaDesde(const std::atomic<int64_t> (&anillo)[kAnillo], const std::atomic<uint32_t>& siguiente,
                     int64_t desde) {
  const uint32_t n = siguiente.load(std::memory_order_acquire);
  unsigned cuenta = 0;
  for (uint32_t k = 1; k <= kAnillo && k <= n; ++k) {
    if (anillo[(n - k) % kAnillo].load(std::memory_order_relaxed) <= desde)
      break;  // from the newest to the oldest: the first outside the window ends the count
    ++cuenta;
  }
  return cuenta;
}

// One of the game's frames (game thread).
void FotogramaJuego() {
  const auto ahora = std::chrono::steady_clock::now();
  const uint32_t i = g_siguiente.load(std::memory_order_relaxed);
  g_fin_fotograma[i % kAnillo].store(ahora.time_since_epoch().count(), std::memory_order_relaxed);
  g_siguiente.store(i + 1, std::memory_order_release);
  static std::chrono::steady_clock::time_point anterior{}, inicio_segundo{}, inicio_registro{};
  static uint32_t en_el_segundo = 0;
  double intervalo = 0.0;
  if (anterior.time_since_epoch().count() != 0) {
    intervalo = std::chrono::duration<double, std::milli>(ahora - anterior).count();
    nfsmw::guardia30::Latir(intervalo);
  }
  anterior = ahora;
  if (inicio_segundo.time_since_epoch().count() == 0)
    inicio_segundo = inicio_registro = ahora;
  ++en_el_segundo;
  Segundo cerrado;
  bool cierra = false;
  {
    std::lock_guard lock(g_segundo_mutex);
    ++g_segundo.fotogramas;
    g_segundo.peor = std::max(g_segundo.peor, intervalo);
    if (intervalo > 33.4)
      ++g_segundo.lentos;
    if (ahora - inicio_segundo >= std::chrono::seconds(1)) {
      cerrado = g_segundo;
      g_segundo = {};
      cierra = true;
    }
  }
  if (cierra) {
    g_fotogramas_segundo.store(en_el_segundo, std::memory_order_relaxed);
    en_el_segundo = 0;
    inicio_segundo = ahora;
    static const bool por_segundo = REXCVAR_GET(nfsmw_fotogramas_por_segundo);
    if (por_segundo)
      REXLOG_INFO("[fotogramas] {:.1f} s: {} fotogramas, peor {:.1f} ms, {} de mas de 33,4 ms; render {:.1f} ms "
                  "(peor {:.1f}), GPU {:.1f} ms (peor {:.1f})",
                  std::chrono::duration<double>(ahora - inicio_registro).count(), cerrado.fotogramas, cerrado.peor,
                  cerrado.lentos, cerrado.render_n ? cerrado.render / cerrado.render_n : 0.0, cerrado.render_peor,
                  cerrado.gpu_n ? cerrado.gpu / cerrado.gpu_n : 0.0, cerrado.gpu_peor);
  }
}
}  // namespace nfsmw::contador

// The SDK's Status Monitor block (sdk/src/ui/switch_perf.cpp) publishes these numbers.
extern "C" unsigned RexTitleFramesLastSecond(void) { return nfsmw::contador::FotogramasUltimoSegundo(); }
extern "C" unsigned RexTitleFramesSliding(void) {
  using namespace nfsmw::contador;
  const int64_t ahora = std::chrono::steady_clock::now().time_since_epoch().count();
  const int64_t desde =
      ahora - std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::seconds(1)).count();
  // The game's plus LSFG's generated ones: what is seen on the screen (without LSFG, only the game's).
  return CuentaDesde(g_fin_fotograma, g_siguiente, desde) +
         CuentaDesde(g_fin_generado, g_siguiente_generado, desde);
}

namespace banjo::renut_gpu {
// The game's Swaps (the signature of the split copies, main.cpp).
uint64_t FotogramasJuego() { return renut::frame_stats::GameFrames(); }
}  // namespace banjo::renut_gpu

// ---------------------------------------------------------------------------------------------------------------
// The diagnostics of the scene's draws (nfsmw_diag_dibujos_escena): not in the base's engine.
// ---------------------------------------------------------------------------------------------------------------
namespace renut::gpu {
bool DiagEscenaActivo() { return false; }
void DiagEscenaRender(uint32_t) {}
void DiagEscenaPaquete(uint32_t) {}
}  // namespace renut::gpu

// ---------------------------------------------------------------------------------------------------------------
// What the base's draw and queue read of Katamari's native D3D (d3d_native_state.cpp, d3d/hooks/state.cpp).
// ---------------------------------------------------------------------------------------------------------------
namespace renut::gpu::native {
// The touch slots of d3d_native.h (no native setters in this game: the devices go to the sinks).
u32 TouchSlotSlow(u32 va) {
  u32 slot = 0;
  if (va) {
    for (u32 i = 1; i < kTouchSlots; ++i) {
      if (g_touch_va[i].load(std::memory_order_acquire) == va) {
        slot = i;
        break;
      }
    }
  }
  const u32 index = TouchMapIndex(va);
  if (!slot)
    slot = kTouchSlots + index % kTouchSinks;
  g_touch_map[index].store(uint64_t(va) << 32 | slot, std::memory_order_relaxed);
  return slot;
}
// The line of the device that draws (port 1648): the queue takes the device, its slot and its bytes from it. As
// SetDrawingDevice of d3d_native_state.cpp, without 'plain': that is the native setters' shortcut, which NFSMW has not.
void SyncSetterHot() {
  SetterHot &h = g_setter_hot;
  h.touch_compare = g_touch_compare;
  h.tags_apart = g_tags_apart;
  h.chain_tags_apart_slot = g_chain_tags_apart_slot;
  h.chain_prefetch_slot = g_chain_prefetch_slot;
  h.log_slot = g_log_slot;
  h.chain_shadow = g_chain_shadow;
  h.apart_slots = ApartSlots(g_tags_apart, g_chain_tags_apart_slot, kTouchSlots);
}
void SetDrawingDevice(u32 va, u32 slot, u8 *bytes) {
  SyncSetterHot();
  g_setter_hot.dev_slot = slot;
  g_setter_hot.dev_bytes = bytes;
  g_setter_hot.dev_va = va;
}
u32 PlainDeviceMissing() { return 1; }
std::string PlainDeviceNames(u32 missing) { return missing ? "NFSMW has no native setters" : ""; }
// Port 1720: the native setters' code asked for in advance; without them there is none to ask for.
CodePiece::CodePiece(CodeSite, uintptr_t, uint32_t) {}
// Katamari's occlusion queries (this game's go through src/nfsmw_motor/consultas.cpp): never open.
bool g_occlusion_query_open = false;
float g_occlusion_draw_ratio = 0.0f;
bool OcclusionExcludeRoomLocked() { return true; }  // port 1988: NFSMW's count is taken around each draw of its own
void OcclusionExcludeBeginLocked() {}
void OcclusionExcludeEndLocked() {}
}  // namespace renut::gpu::native

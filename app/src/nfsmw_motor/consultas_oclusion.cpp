#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/video_internal.h"
#include "store_cards.h"
// The game's occlusion queries measured with the GPU (consultas_oclusion.h).
#include "consultas_oclusion.h"
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/surfaces.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif

#include <rex/cvar.h>

REXCVAR_DEFINE_BOOL(deko3d_d3d_oclusion, true, "Deko3D-NFSMW",
                    "deko3d_d3d: medir con la GPU las consultas de oclusión del juego (el destello del sol). false = "
                    "sin escribirlas: GetData sigue diciendo «aún no» y el destello se queda como estaba")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_oclusion_dibujos_inertes, true, "NFSMW",
                    "14/12/2026: con una consulta de oclusion abierta no se saltan los dibujos que no escriben nada "
                    "(el cuadrado con que el juego mide el sol). false = como antes: el sol mide siempre 0 y su "
                    "destello no sale")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DECLARE(bool, nfsmw_diag_sol);
REXCVAR_DEFINE_BOOL(nfsmw_oclusion_envio_por_consulta, false, "NFSMW",
                    "15/12/2026: true = como antes, cada END de una consulta de oclusion envia a la GPU lo grabado "
                    "(y el hilo de render espera a que el command stage lo reproduzca: unas 3 veces por fotograma). "
                    "false = las cuentas se escriben al retirar el fotograma (1-2 fotogramas despues, como el PC en "
                    "septiembre), sin esas esperas")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_diag_sol_sin_z_s, 0, "NFSMW",
                     "14/12/2026, solo diagnostico: con N > 0, alterna cada N segundos los dibujos medidos por las "
                     "consultas de oclusion con y sin prueba de profundidad (para saber por que cuentan 0)")
    .range(0, 600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

namespace native {
extern bool g_occlusion_query_open;  // compat_app.cpp
}

namespace {

constexpr uint32_t kConsultasPorRanura = 256;  // draws measured a frame (the sun: a few)
constexpr uint32_t kMaxMosaicos = 8;
constexpr uint32_t kMaxMuestras = 0xFFFFFF;    // GetData descarta 0x1000000 o más (82225438)

struct Tramo {
  uint32_t cuentas[kMaxMosaicos] = {};
  uint32_t mosaicos = 0;
  uint32_t consulta = 0, vida = 0;  // the game's object and its life when it was marked (VidaConsulta)
  uint32_t desde = 0, hasta = 0;  // the slot's GPU queries [from, to)
  uint32_t sin_medida = 0;        // the stretch's draws that did not fit
  bool cerrado = false;
  bool enviado = false, publicado = false, esperar = false;
};

struct Ranura {
  std::unique_ptr<plume::RenderQueryPool> pool;
  bool sin_pool = false;     // the backend does not have them: not tried again
  bool reiniciada = false;   // Vulkan: reset in this frame's first list
  uint32_t usadas = 0;
  double divisores[kConsultasPorRanura] = {};  // each draw's own scale and MSAA.
  std::vector<Tramo> tramos;
  std::unique_ptr<plume::RenderCommandFence> fences[kConsultasPorRanura];
};

Ranura g_ranuras[kFramesInFlight];
// The open stretch: its slot and its index (UINT32_MAX: none).
uint32_t g_abierto_ranura = UINT32_MAX, g_abierto = UINT32_MAX;
uint64_t g_escritas = 0, g_sin_medida = 0, g_descartadas = 0;

// The life of each of the game's queries (VidaConsulta / ConsultaLiberada), and the lock shared by the write of a
// result and the game's Release: with it held, a life equal to the mark's guarantees that the buffers still belong to
// that query while they are written.
std::mutex g_vidas_mutex;
std::unordered_map<uint32_t, uint32_t> g_vidas;

// nfsmw_diag_sol: what was seen in the current second (render thread, with State().mutex).
struct DiagSol {
  uint32_t dibujos = 0, consultas = 0, con_muestras = 0, max_muestras = 0;
  uint32_t dc = 0, color_va = 0, color_w = 0, color_h = 0, depth_va = 0, depth_w = 0, depth_h = 0;
  uint64_t depth_writes = 0, color_writes = 0;
  uint32_t sin_z = 0;  // draws measured without a depth test (nfsmw_diag_sol_sin_z_s)
  float escala = 0;
  bool hay_color = false, hay_depth = false;
} g_diag_sol;

bool DiagSol() {
  static const bool activo = REXCVAR_GET(nfsmw_diag_sol);
  return activo;
}

void DiagSolResultado(uint32_t muestras) {
  if (!DiagSol())
    return;
  auto &d = g_diag_sol;
  ++d.consultas;
  d.con_muestras += muestras != 0;
  d.max_muestras = std::max(d.max_muestras, muestras);
  static auto ultimo = std::chrono::steady_clock::now();
  const auto ahora = std::chrono::steady_clock::now();
  if (ahora - ultimo < std::chrono::seconds(1))
    return;
  ultimo = ahora;
  RGPU_INFO("[sol] 1 s: {} consultas, {} con muestras, máx {}; {} dibujos medidos ({} sin prueba de profundidad); "
            "DepthControl {:08X} (z {} escr {} func {}); color {} {:08X} {}x{} escrito {}; profundidad {} {:08X} {}x{} "
            "escrita {}; escala {}",
            d.consultas, d.con_muestras, d.max_muestras, d.dibujos, d.sin_z, d.dc, (d.dc >> 1) & 1, (d.dc >> 2) & 1,
            (d.dc >> 4) & 7, d.hay_color, d.color_va, d.color_w, d.color_h, d.color_writes, d.hay_depth, d.depth_va,
            d.depth_w, d.depth_h, d.depth_writes, d.escala);
  d = {};
}

bool Activas() {
  static const bool activas = REXCVAR_GET(deko3d_d3d_oclusion);
  return activas;
}

Tramo *Abierto(const VideoState &s) {
  if (g_abierto == UINT32_MAX)
    return nullptr;
  // A stretch left in another slot (the frame moved on with the query open) is not measured.
  if (g_abierto_ranura != s.frame || g_abierto >= g_ranuras[s.frame].tramos.size()) {
    g_abierto = g_abierto_ranura = UINT32_MAX;
    return nullptr;
  }
  return &g_ranuras[s.frame].tramos[g_abierto];
}

void Escribir32LE(uint32_t va, uint32_t valor) {
  if (auto *p = GuestPtr<uint8_t>(va)) {
    std::memcpy(p, &valor, 4);  // the Xbox 360's GPU writes them little-endian (GetData reads them with lwbrx)
    RexStoreCardsMarkGuest(va, 4);
  }
}

// One tile: BEGIN (+32) at zero and END with ZPass_A(+16) = `muestras`. GetData takes the query as finished as soon
// as it no longer has the four 0xFFFFFEED marks (+0, +8, +16, +24 of the last tile) and only adds ZPass_A(+16) +
// ZPass_B(+20) of END minus +48/+52 of BEGIN. Changing +16 is enough, and it is written last, without touching the
// marks +0, +8 and +24. So those of a later Issue(BEGIN) are never overwritten; if the game marks again at the same
// time, the worst it reads is 0xFFFFFEED at +16, which GetData gives as 0x1000000 or more and 82225438 drops. The
// release fence orders the writes on the host's side. The translated code reads without an acquire; on x86 the order
// of the writes is kept, and on ARM what could be seen early are zeros that were zeros already. The query is still
// pending for the game: the marks of Issue(BEGIN) (big-endian, written by the CPU) at +0, +8, +16 and +24 of the last
// tile's count buffer.
bool Pendiente(uint32_t base) {
  constexpr uint32_t kMarca = 0xFFFFFEEDu;
  for (uint32_t o = 0; o < 32; o += 8) {
    const auto *p = GuestPtr<const be_u32>(base + o);
    if (!p || u32(*p) != kMarca)
      return false;
  }
  return true;
}

void EscribirMosaico(uint32_t base, uint32_t muestras) {
  for (uint32_t o = 32; o < 64; o += 4)
    Escribir32LE(base + o, 0);
  Escribir32LE(base + 20, 0);
  std::atomic_thread_fence(std::memory_order_release);
  Escribir32LE(base + 16, muestras);
}

}  // namespace

uint32_t VidaConsulta(uint32_t consulta) {
  std::unique_lock lock(g_vidas_mutex);
  const auto it = g_vidas.find(consulta);
  return it != g_vidas.end() ? it->second : 0;
}

void ConsultaLiberada(uint32_t consulta) {
  std::unique_lock lock(g_vidas_mutex); // waits for the write in progress
  ++g_vidas[consulta];
}

void MarcaOclusionLocked(VideoState &s, bool empezar, const uint32_t *cuentas, uint32_t mosaicos, uint32_t consulta,
                         uint32_t vida) {
  if (!Activas())
    return;
  // The pipeline's key says whether a query is open (render/draw.cpp), and so does the misc of the fast path's
  // entries, which computes it again when it changes; here only the recorded packets expire.
  struct AvisoCaminoRapido {
    bool antes = OclusionActivaLocked();
    ~AvisoCaminoRapido() {
      if (OclusionActivaLocked() != antes) {
        // nfsmw-nx (2026-12-29): the renderer's own mark (its real queries'): no inert draw left out, the late depth
        // test's pipeline, no kept state of a draw outside the query (ports 395, 1253, 1600).
        native::g_occlusion_query_open = OclusionGuardaInertesLocked();
        SteadyOffLocked();
        InvalidateHostPacketsLocked();
      }
    }
  } aviso;
  Ranura &r = g_ranuras[s.frame];
  if (empezar) {
    if (Tramo *t = Abierto(s))  // a BEGIN without an END: that one is not written
      t->mosaicos = 0;
    if (!mosaicos || mosaicos > kMaxMosaicos || !cuentas)
      return;
    Tramo t;
    std::copy(cuentas, cuentas + mosaicos, t.cuentas);
    t.mosaicos = mosaicos;
    t.consulta = consulta;
    t.vida = vida;
    t.desde = t.hasta = r.usadas;
    r.tramos.push_back(t);
    g_abierto_ranura = s.frame;
    g_abierto = uint32_t(r.tramos.size() - 1);
    return;
  }
  Tramo *t = Abierto(s);
  if (!t)
    return;
  // The END belongs to the same query (the object, its life and its count buffers).
  if (consulta == t->consulta && vida == t->vida && mosaicos == t->mosaicos && cuentas &&
      std::equal(cuentas, cuentas + mosaicos, t->cuentas))
    t->cerrado = true;
  const uint32_t index = g_abierto;
  g_abierto = g_abierto_ranura = UINT32_MAX;
  static const bool envio_por_consulta = REXCVAR_GET(nfsmw_oclusion_envio_por_consulta);
  if (!envio_por_consulta)
    return;  // CompletarOclusionLocked when the slot is retired (backend/video.cpp)
  if (t->cerrado && index < kConsultasPorRanura) {
    auto &fence = r.fences[index];
    if (!fence) fence = s.device->createCommandFence();
    t->esperar = detail::SubmitPrefixLocked(s, fence.get());
    t->enviado = true;
  } else if (t->cerrado) {
    detail::SubmitAndWaitLocked(s);
    t->enviado = true;
  }
}

bool OclusionActivaLocked() {
  return g_abierto != UINT32_MAX;
}

// The base's engine skips inert draws (sasrt_gpu_skip_inert_draws) except with native::g_occlusion_query_open, which
// these queries did not set. The square the game measures the sun with writes neither colour nor depth: it was
// skipped, every query gave 0 samples and the sun never flared.
bool OclusionGuardaInertesLocked() {
  static const bool activo = REXCVAR_GET(nfsmw_oclusion_dibujos_inertes);
  return activo && g_abierto != UINT32_MAX;
}

void DiagSolDibujoLocked(uint32_t depth_control, const HostSurface *color, const HostSurface *depth, float escala) {
  if (!DiagSol() || g_abierto == UINT32_MAX)
    return;
  auto &d = g_diag_sol;
  ++d.dibujos;
  d.sin_z += DiagSolSinZLocked();
  d.dc = depth_control;
  d.escala = escala;
  d.hay_color = color != nullptr;
  d.hay_depth = depth != nullptr;
  if (color) {
    d.color_va = color->guest_va;
    d.color_w = color->width;
    d.color_h = color->height;
    d.color_writes = color->writes;
  }
  if (depth) {
    d.depth_va = depth->guest_va;
    d.depth_w = depth->width;
    d.depth_h = depth->height;
    d.depth_writes = depth->writes;
  }
}

bool DiagSolSinZLocked() {
  static const int32_t tramo = REXCVAR_GET(nfsmw_diag_sol_sin_z_s);
  if (tramo <= 0 || g_abierto == UINT32_MAX)
    return false;
  static const auto inicio = std::chrono::steady_clock::now();
  const auto s = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - inicio).count();
  return (s / tramo) & 1;
}

void SondearOclusionLocked(VideoState &s, uint32_t consulta) {
#if defined(PLUME_DEKO3D)
  if (!IsDeko3D()) return;
  // From the oldest slot to the current one; a signalled fence covers its whole prefix.
  for (uint32_t step = 1; step <= kFramesInFlight; ++step) {
    const uint32_t slot = (s.frame + step) % kFramesInFlight;
    auto &r = g_ranuras[slot];
    for (uint32_t i = 0; i < r.tramos.size(); ++i) {
      auto &t = r.tramos[i];
      if (t.consulta != consulta || !t.enviado || t.publicado) continue;
      if (t.esperar) {
        auto fence = plume::Deko3DCopyFence(r.fences[i].get());
        if (!plume::Deko3DFenceCopyDone(fence)) return;  // timeout 0: never waits for the GPU
        t.esperar = false;
      }
      CompletarOclusionLocked(s, slot, false, i);
    }
  }
#else
  (void)s;
  (void)consulta;  // Other backends publish when the completed slot is retired.
#endif
}

uint32_t EmpezarDibujoOclusionLocked(VideoState &s, float escala, uint32_t muestras_host, uint32_t muestras_juego) {
  Tramo *t = Abierto(s);
  if (!t || !s.command_list)
    return UINT32_MAX;
  Ranura &r = g_ranuras[s.frame];
  // The queries have to be reset (Vulkan) and contiguous in the stretch.
  if (!r.pool || !r.reiniciada || r.usadas >= kConsultasPorRanura || t->hasta != r.usadas) {
    ++t->sin_medida;
    return UINT32_MAX;
  }
  const uint32_t consulta = r.usadas++;
  r.divisores[consulta] = double(escala) * escala * std::max(muestras_host, 1u) / std::max(muestras_juego, 1u);
  t->hasta = r.usadas;
  s.command_list->beginOcclusionQuery(r.pool.get(), consulta);
  return consulta;
}

void AcabarDibujoOclusionLocked(VideoState &s, uint32_t consulta) {
  if (consulta == UINT32_MAX || !s.command_list)
    return;
  s.command_list->endOcclusionQuery(g_ranuras[s.frame].pool.get(), consulta);
}

void ReiniciarOclusionLocked(VideoState &s) {
  if (!Activas() || !s.command_list || !s.device)
    return;
  Ranura &r = g_ranuras[s.frame];
  if (r.reiniciada)
    return;
  if (!r.pool && !r.sin_pool) {
    r.pool = s.device->createOcclusionQueryPool(kConsultasPorRanura);
    if (!r.pool) {
      r.sin_pool = true;
      RGPU_WARN("[deko3d_d3d] el backend no tiene consultas de oclusión: el destello del sol no se medirá");
      return;
    }
  }
  if (!r.pool)
    return;
  s.command_list->resetQueryPool(r.pool.get(), 0, kConsultasPorRanura);
  r.reiniciada = true;
}

void CompletarOclusionLocked(VideoState &s, uint32_t slot, bool retirar, uint32_t hasta) {
  (void)s;
  Ranura &r = g_ranuras[slot % kFramesInFlight];
  if (retirar && g_abierto_ranura == slot % kFramesInFlight)
    g_abierto = g_abierto_ranura = UINT32_MAX;
  const uint64_t *resultados = nullptr;
  const uint32_t count = retirar ? r.usadas : r.tramos[hasta].hasta;
  if (r.pool && count) {
    // false: some not finished (Vulkan): nothing is written and GetData still says "not yet".
    if (r.pool->queryResults(count) || !r.pool->partialResults()) {
      resultados = r.pool->getResults();
    } else {
      // After the fence it should not happen. Only this frame is lost (the next measures again); it has to show in
      // the log.
      static uint32_t anotados = 0;
      if (anotados++ < 8)
        RGPU_WARN("[deko3d_d3d] oclusión: resultados sin terminar tras la valla ({} consultas); este fotograma no se "
                  "escribe", r.usadas);
    }
  }
  for (uint32_t i = 0; i < r.tramos.size() && i <= hasta; ++i) {
    Tramo &t = r.tramos[i];
    if (t.publicado || !t.cerrado || !t.mosaicos)
      continue;
    if (t.hasta > t.desde && !resultados)
      continue;
    t.publicado = true;
    double suma = 0;
    for (uint32_t i = t.desde; i < t.hasta; ++i)
      suma += double(resultados[i]) / r.divisores[i];
    // Not measured (no draw fitted): 0, never a made-up count.
    if (t.sin_medida)
      ++g_sin_medida;
    // Keeps the game's count even if the stretch changes target, scale or MSAA.
    const uint32_t muestras = uint32_t(std::min(suma, double(kMaxMuestras)));
    // The query may have been released (its Release returns the buffers to the allocator) and its memory belong to
    // something else. With g_vidas_mutex held (the game's Release waits here: ConsultaLiberada), a life equal to the
    // mark's guarantees that the buffers still belong to this query. Also, the game still waits for it (the four
    // marks of Issue(BEGIN) in the last tile): if not, there is nothing to answer.
    {
      std::unique_lock lock(g_vidas_mutex);
      const auto vida = g_vidas.find(t.consulta);
      if ((vida != g_vidas.end() ? vida->second : 0u) != t.vida || !Pendiente(t.cuentas[t.mosaicos - 1])) {
        ++g_descartadas;
        continue;
      }
      // The total goes in the first tile; the last one (whose marks GetData looks at) is written at the end.
      for (uint32_t m = 0; m + 1 < t.mosaicos; ++m)
        EscribirMosaico(t.cuentas[m], m == 0 ? muestras : 0);
      EscribirMosaico(t.cuentas[t.mosaicos - 1], t.mosaicos == 1 ? muestras : 0);
    }
    DiagSolResultado(muestras);
    if (g_escritas++ == 0)
      RGPU_INFO("[deko3d_d3d] oclusión: primera consulta medida, {} muestras en {} dibujos ({} sin medida)", muestras,
                t.hasta - t.desde, t.sin_medida);
    // Every 10 s: how many were written, how many with samples and the last one (a visible sun gives counts > 0).
    static uint64_t con_muestras = 0;
    con_muestras += muestras != 0;
    static auto ultimo = std::chrono::steady_clock::now();
    if (const auto ahora = std::chrono::steady_clock::now(); ahora - ultimo >= std::chrono::seconds(10)) {
      ultimo = ahora;
      RGPU_INFO("[deko3d_d3d] oclusión: {} consultas escritas, {} con muestras, la última {} muestras en {} dibujos; {} "
                "tramos sin medida; {} sin escribir (el juego ya no las esperaba)", g_escritas, con_muestras, muestras,
                t.hasta - t.desde, g_sin_medida, g_descartadas);
    }
  }
  if (!retirar) return;
  r.tramos.clear();
  r.usadas = 0;
  r.reiniciada = false;
}

}  // namespace renut::gpu

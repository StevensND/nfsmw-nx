// The occlusion queries of the game's D3D (the sun's flare), for the deko3d renderer at Direct3D level. The reason
// and the format are in render/consultas_oclusion.h. Only 8258EA28 is needed, the writer of the query's packets (dev
// r3, query r4, r5 = 1 BEGIN / 0 END): Issue(BEGIN) and Issue(END) (8258F810) call it after they set the marks, and
// GetData (8258F998) already reads the memory the GPU writes. The original runs (its packets go to the scratch ring;
// its dirty bits do no harm) and then the stretch's beginning or end goes to the render thread, in order with the
// draws. First the vertices of a pending Begin*Vertices are queued: without that, the sun's square drawn in that way
// would fall outside its query.
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/types.h>
#include <bit>
#include <chrono>
#include <mutex>
#include <string>

#include <fmt/format.h>

#include "renut_engine/gpu/backend/queued.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/video.h"
#include "nfsmw_d3d.h"
#include "seleccion.h"
#include "consultas_oclusion.h"
#include "store_cards.h"

using namespace renut::gpu;

REXCVAR_DEFINE_BOOL(nfsmw_diag_sol, false, "NFSMW",
                    "14/12/2026, solo diagnostico: anota los vertices del cuadrado con que el juego mide el sol, y en el "
                    "hilo de render su prueba de profundidad, sus destinos y las cuentas medidas (cada segundo)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace deko3d_nfsmw {
namespace {

// nfsmw_diag_sol: the game's open query and what was drawn inside it (game thread).
struct DiagSolJuego {
  bool abierta = false;
  u32 consulta = 0;
  const u8 *vertices = nullptr;
  u32 zancada = 0, cuenta = 0, otros = 0, up = 0;
} g_sol;

bool DiagSolJuegoActivo() {
  static const bool activo = REXCVAR_GET(nfsmw_diag_sol);
  return activo;
}

float FlotanteBe(const u8 *p) {
  return std::bit_cast<float>(u32(*reinterpret_cast<const be_u32 *>(p)));
}

// At the END (the vertices of BeginVertices already written): at most one line a query and second.
void AnotarSol(u32 consulta) {
  struct Ultima {
    u32 consulta = 0;
    std::chrono::steady_clock::time_point cuando{};
  };
  static Ultima ultimas[8];
  const auto ahora = std::chrono::steady_clock::now();
  Ultima *hueco = nullptr;
  for (auto &u : ultimas) {
    if (u.consulta == consulta) {
      hueco = &u;
      break;
    }
    if (!hueco || u.cuando < hueco->cuando)
      hueco = &u;
  }
  if (hueco->consulta == consulta && ahora - hueco->cuando < std::chrono::seconds(1))
    return;
  hueco->consulta = consulta;
  hueco->cuando = ahora;
  std::string v;
  if (g_sol.vertices) {
    const u32 floats = std::min<u32>(g_sol.zancada / 4, 6);
    for (u32 i = 0; i < std::min<u32>(g_sol.cuenta, 4); ++i) {
      v += " (";
      for (u32 k = 0; k < floats; ++k)
        v += fmt::format("{}{:.4g}", k ? "," : "", FlotanteBe(g_sol.vertices + i * g_sol.zancada + k * 4));
      v += ")";
    }
  }
  REXLOG_INFO("[sol] consulta {:08X}: {} dibujos UP ({} vertices de {} bytes), {} con bufer;{}", consulta, g_sol.up,
              g_sol.cuenta, g_sol.zancada, g_sol.otros, v);
}

constexpr u32 kConsultaTipo = 4;         // D3DQUERYTYPE (9 = oclusión)
constexpr u32 kConsultaReferencias = 12; // the reference count (Release lowers it)
constexpr u32 kTipoOclusion = 9;
constexpr u32 kConsultaCuentas = 24;     // +24 + 4i: the count buffer of tile i (virtual)
constexpr u32 kConsultaMosaicos = 144;   // number of tiles
constexpr u32 kMaxMosaicos = 8;

}  // namespace

void NotarDibujoConsulta(const u8 *vertices, u32 zancada, u32 cuenta) {
  if (!g_sol.abierta)
    return;
  if (!vertices) {
    ++g_sol.otros;
    return;
  }
  ++g_sol.up;
  g_sol.vertices = vertices;
  g_sol.zancada = zancada;
  g_sol.cuenta = cuenta;
}

}  // namespace deko3d_nfsmw

using namespace deko3d_nfsmw;

DK_NFSMW_ORIGINAL(sub_8258EA28);

DK_NFSMW_GANCHO_CRUDO(sub_8258EA28) {
  const u32 dev = ctx.r3.u32;
  const u32 consulta = ctx.r4.u32;
  const bool empezar = ctx.r5.u32 != 0;
  __imp__sub_8258EA28(ctx, base);
  // Covers the original query's results and marks, even before the renderer is ready. Each tile holds BEGIN and END.
  if (RexStoreCardsEnabled()) {
    const auto *q = GuestPtr<const u8>(consulta);
    if (q && u32(*reinterpret_cast<const be_u32 *>(q + kConsultaTipo)) == kTipoOclusion) {
      const u32 n = *reinterpret_cast<const be_u32 *>(q + kConsultaMosaicos);
      if (n && n <= kMaxMosaicos) {
        for (u32 i = 0; i < n; ++i) {
          const u32 cuentas = *reinterpret_cast<const be_u32 *>(q + kConsultaCuentas + i * 4);
          if (cuentas)
            RexStoreCardsMarkGuest(cuentas, 64);
        }
      }
    }
  }
  if (!Listo())
    return;
  const auto *bytes = GuestPtr<const u8>(consulta);
  if (!bytes)
    return;
  const u32 mosaicos = *reinterpret_cast<const be_u32 *>(bytes + kConsultaMosaicos);
  if (!mosaicos || mosaicos > kMaxMosaicos)
    return;
  struct Marca {
    u32 cuentas[kMaxMosaicos];
    u32 mosaicos;
    u32 consulta, vida;
    bool empezar;
  } marca{};
  for (u32 i = 0; i < mosaicos; ++i)
    marca.cuentas[i] = *reinterpret_cast<const be_u32 *>(bytes + kConsultaCuentas + i * 4);
  marca.mosaicos = mosaicos;
  marca.consulta = consulta;
  marca.vida = VidaConsulta(consulta);
  marca.empezar = empezar;
  FlushDeferredVertices(dev);
  if (DiagSolJuegoActivo()) [[unlikely]] {
    if (!empezar && g_sol.abierta && g_sol.consulta == consulta)
      AnotarSol(consulta);
    g_sol = {};
    g_sol.abierta = empezar;
    g_sol.consulta = consulta;
  }
  render_thread::Queue([marca] {
    MarcaOclusionLocked(State(), marca.empezar, marca.cuentas, marca.mosaicos, marca.consulta, marca.vida);
  });
}

// r6 are GetData's flags; the sun and 82214D48 pass 0. Without FLUSH the render thread is not even waited for: if it
// is busy, it is still pending.
REX_EXTERN(__imp__sub_8258F998);
#if defined(PLUME_DEKO3D)
REX_EXTERN(__real___imp__sub_8258F998);
#define NFSMW_GETDATA_ORIGINAL __real___imp__sub_8258F998
#else
#define NFSMW_GETDATA_ORIGINAL __imp__sub_8258F998
#endif
REX_HOOK_RAW(sub_8258F998) {
  if (deko3d_nfsmw::Activo() && Listo()) {
    const u32 consulta = ctx.r3.u32;
    constexpr u32 kGetDataFlush = 1;
    if (ctx.r6.u32 & kGetDataFlush) {
      // FLUSH asks for what is pending to be submitted, not for its result: the queued END already submits the
      // prefix. Drain only makes sure that submission reaches the driver.
      render_thread::Queue([consulta] { SondearOclusionLocked(State(), consulta); });
      render_thread::Drain();
    } else {
      auto &s = State();
      std::unique_lock lock(s.mutex, std::try_to_lock);
      if (lock.owns_lock())
        SondearOclusionLocked(s, consulta);
    }
  }
  NFSMW_GETDATA_ORIGINAL(ctx, base);
}

#if defined(PLUME_DEKO3D)
REX_HOOK_RAW(__wrap___imp__sub_8258F998) { sub_8258F998(ctx, base); }
#endif

// Release of the query (8258F670, r3 the query): takes one off the reference at +12 and, at 0, if it is an occlusion
// one (type 9 at +4), returns its count buffers to the allocator (8258F408). Before that its life is changed
// (ConsultaLiberada, under the lock of the result write), so no pending result is written to that memory any more
// (render/consultas_oclusion.h).
DK_NFSMW_ORIGINAL(sub_8258F670);

DK_NFSMW_GANCHO_CRUDO(sub_8258F670) {
  const u32 consulta = ctx.r3.u32;
  if (const auto *bytes = consulta ? GuestPtr<const u8>(consulta) : nullptr) {
    const u32 referencias = *reinterpret_cast<const be_u32 *>(bytes + kConsultaReferencias);
    const u32 tipo = *reinterpret_cast<const be_u32 *>(bytes + kConsultaTipo);
    if (referencias == 1 && tipo == kTipoOclusion)
      ConsultaLiberada(consulta);
  }
  __imp__sub_8258F670(ctx, base);
}

#include "renut_engine/gpu/backend/render_thread.h"
#include "store_cards.h"
// The readback of small resolved textures (lecturas_resueltas.h).
#include "lecturas_resueltas.h"

#include <algorithm>
#include <atomic>
#include "renut_engine/gpu/backend/video_internal.h"
#include "renut_engine/gpu/backend/backend.h"
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <vector>
#include <fmt/format.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif

#include <rex/cvar.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#if REX_PLATFORM_SWITCH
#include <switch/arm/counter.h>
#endif

REXCVAR_DEFINE_BOOL(deko3d_d3d_lecturas_resueltas, true, "Deko3D-NFSMW",
                    "deko3d_d3d: copiar a la memoria del juego las texturas resueltas pequeñas (hasta 64x64), que lee para su exposición. false = no (solo pruebas)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_lecturas_bloque, true, "NFSMW",
                    "El hilo de render lee el bufer de las texturas resueltas (memoria sin cache para la CPU) de 64 en "
                    "64 bytes por fila, no de 4 en 4 (07/12/2026). Mismos bytes: las primeras lecturas se comparan con "
                    "el camino antiguo y, si difieren, se apaga solo ('[lecturas bloque] APAGADO'); despues una parte "
                    "va por el camino antiguo para medir y, si va mas lento, tambien se apaga. Apagado: como antes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_lum_sondeo, true, "NFSMW",
                    "15/12/2026: el hilo de render publica la luminancia en la memoria del juego en cuanto la GPU "
                    "termina su valla (mirada sin esperar en cada kick), no al retirar la ranura: el LockRect del "
                    "fotograma siguiente la encuentra al dia y el hilo del juego no vacia la cola del render. Mismos "
                    "datos. false = como antes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_lum_espera_corta, true, "NFSMW",
                    "16/12/2026: si el LockRect de la luminancia no la encuentra al dia, el hilo del juego espera "
                    "solo esa lectura (hasta 30 ms; la publica el mismo, con State().mutex, en cuanto pasa su "
                    "valla), no a que el render vacie toda su cola. Mismos datos. false = vaciar la cola, como antes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_diag_lum_publicada, false, "NFSMW",
                    "14/12/2026, solo diagnostico del salto de luz de Heritage Heights: cada 0,5 s la media de los "
                    "texels de las dos luminancias publicadas en la memoria del juego, cuantas lecturas se publicaron, "
                    "cuantas se saltaron y cuantas resolves quedan sin publicar")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

namespace {

constexpr uint32_t kMaxTexels = 4096;             // como nfsmw_nativo_leer_resueltas_texels: 64x64
constexpr uint64_t kBytesPorRanura = 1u << 20;    // 64 readbacks of 64x64 a frame
constexpr uint32_t kFilaAlineada = 64;            // texels: rows of 256 bytes (what D3D12 asks for; Vulkan, free)

struct Lectura {
  uint64_t offset = 0;      // in the slot's buffer
  uint32_t fila = 0;        // texels a row in the buffer
  uint32_t ancho = 0, alto = 0;
  uint32_t base = 0;        // the guest's physical address (fetch dword1 & ~0xFFF)
  uint32_t pitch = 0;       // texels a row in the guest (fetch)
  bool tiled = false;
  uint32_t endian = 0;      // fetch dword1 bits 6-7: 0 nada, 1 8in16, 2 8in32, 3 16in32
  uint32_t x0 = 0, y0 = 0;  // the destination's texel in the guest
  uint32_t textura = 0;      // the destination's header in the guest and its word 1 when read (base, format)
  uint32_t palabra1 = 0;
  bool enviada = false, esperar = false, publicada = false;
};

struct Ranura {
  std::unique_ptr<plume::RenderBuffer> bufer;
  uint64_t usado = 0;
  std::vector<Lectura> pendientes;
  std::unique_ptr<plume::RenderCommandFence> fences[kBytesPorRanura / 256];
};
Ranura g_ranuras[kFramesInFlight];
uint64_t g_escritas = 0;
std::atomic<uint32_t> g_omitidas{0};

bool Luminancia(uint32_t base) {
  base &= 0x1FFFFFFFu;
  return base == 0x08B46000u || base == 0x08B4A000u;
}

bool Formato4Bytes(plume::RenderFormat f) {
  // RGBA8 only: X in the low byte, like the guest's texture (with BGRA it would be blue).
  return f == plume::RenderFormat::R8G8B8A8_UNORM;
}

// The order of a texel's 4 bytes in the guest's memory: the 32-bit value (X in the low byte, as the host's texture
// leaves it) with the fetch's endian swap.
inline uint32_t AlInvitado(uint32_t v, uint32_t endian) {
  switch (endian) {
    case 1:  // 8in16
      return ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
    case 2:  // 8in32
      return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
    case 3:  // 16in32
      return (v >> 16) | (v << 16);
    default:
      return v;
  }
}

// nfsmw-nx (2026-12-07, nfsmw_lecturas_bloque): the slot's buffer is a ReadbackBuffer, CPU-uncached on deko3d
// (plume_deko3d.cpp: only HOST_CACHED upload buffers are cached), so each 4-byte load of the texel loop went to the
// DRAM on its own: the build 92e2bcf2 console profile (out/logs_pordibujo_20261207, render thread) had 125 of its 6,757
// running samples (1.85 %) on that one load. The rows are now read 64 bytes at a time (four 16-byte vector loads,
// 16-byte aligned: a row starts 256-byte aligned and is a multiple of 64 texels long, so a chunk of 64 texels rounded up
// to 16 texels never leaves its row) into a cached copy, and the texel loop reads that. The same bytes.
//
// Its guard: the first kBloqueVerificar reads compare every texel with the old 4-byte load (turned off for the session
// on a difference, "[lecturas bloque] APAGADO"); then each read goes the new way or the old at random (half and half
// for the first kBloqueInicial of each, then 1 in 8 the old way) and the new one turns itself off when 2 % slower at
// the first decision or 3 % slower in two 10 s windows in a row. A line every 10 s with both times per texel. Render
// thread only (CompletarLecturasLocked runs under State().mutex).
constexpr uint32_t kBloqueTexels = 64;  // texels per chunk (256 bytes)
constexpr uint64_t kBloqueVerificar = 64, kBloqueInicial = 300;
struct MedidaBloque {
  uint64_t ticks[2] = {}, texels[2] = {}, lecturas[2] = {};  // this window's: [0] the old way, [1] by blocks
  uint64_t total_ticks[2] = {}, total_texels[2] = {}, total_lecturas[2] = {};
  uint64_t verificadas = 0;
  uint32_t azar = 0x7F4A7C15u;
  bool decidido = false, apagado = false;
  int ventanas_peores = 0;
  std::chrono::steady_clock::time_point ultima = std::chrono::steady_clock::now();
};
MedidaBloque g_bloque;

inline uint64_t TicksBloque() {
#if REX_PLATFORM_SWITCH
  return armGetSystemTick();
#else
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
#endif
}

inline double TicksANs(double ticks) {
#if REX_PLATFORM_SWITCH
  return ticks * (1000.0 / 19.2);  // the system counter runs at 19.2 MHz
#else
  return ticks;
#endif
}

// -1: the old way, not measured (off); 0: the old way (the control); 1: by blocks.
int8_t ElegirBloque() {
  static const bool activo = REXCVAR_GET(nfsmw_lecturas_bloque);
  MedidaBloque &m = g_bloque;
  if (!activo || m.apagado)
    return -1;
  if (m.verificadas < kBloqueVerificar)
    return 1;
  m.azar ^= m.azar << 13;
  m.azar ^= m.azar >> 17;
  m.azar ^= m.azar << 5;
  // Without nfsmw_ab_tras_decidir in the base's engine: decided, without control samples.
  const bool control = !m.decidido && (m.azar & 1u) == 0;
  return control ? 0 : 1;
}

// Copies 'n' texels (n <= kBloqueTexels) from the uncached row at 'src' (16-byte aligned) into 'dst'.
inline void CopiarBloque(uint8_t *dst, const uint8_t *src, uint32_t n) {
  const uint32_t bytes = ((n + 15u) & ~15u) * 4u;  // whole 64-byte groups: inside the row (see above)
#if defined(__aarch64__)
  for (uint32_t b = 0; b < bytes; b += 64) {
    const uint8x16_t v0 = vld1q_u8(src + b), v1 = vld1q_u8(src + b + 16);
    const uint8x16_t v2 = vld1q_u8(src + b + 32), v3 = vld1q_u8(src + b + 48);
    vst1q_u8(dst + b, v0);
    vst1q_u8(dst + b + 16, v1);
    vst1q_u8(dst + b + 32, v2);
    vst1q_u8(dst + b + 48, v3);
  }
#else
  std::memcpy(dst, src, bytes);
#endif
}

void AnotarBloque(int8_t modo, uint64_t ticks, uint64_t texels) {
  MedidaBloque &m = g_bloque;
  if (m.apagado || modo < 0 || !texels)
    return;
  if (m.verificadas < kBloqueVerificar) {
    ++m.verificadas;  // the verified reads are not timed (they do both loads)
    if (m.verificadas == kBloqueVerificar)
      RGPU_INFO("[lecturas bloque] {} lecturas comprobadas texel a texel: iguales; ahora se mide", kBloqueVerificar);
    return;
  }
  m.ticks[modo] += ticks;
  m.texels[modo] += texels;
  ++m.lecturas[modo];
  if (!m.decidido) {
    m.total_ticks[modo] += ticks;
    m.total_texels[modo] += texels;
    ++m.total_lecturas[modo];
    if (m.total_lecturas[0] >= kBloqueInicial && m.total_lecturas[1] >= kBloqueInicial) {
      m.decidido = true;
      const double t_sin = TicksANs(double(m.total_ticks[0]) / double(m.total_texels[0]));
      const double t_con = TicksANs(double(m.total_ticks[1]) / double(m.total_texels[1]));
      if (t_con > t_sin * 1.02) {
        m.apagado = true;
        RGPU_WARN("[lecturas bloque] APAGADO en la medida inicial: por bloques {:.1f} ns por texel, antiguo {:.1f} "
                  "({} y {} lecturas); desde ahora como antes",
                  t_con, t_sin, m.total_lecturas[1], m.total_lecturas[0]);
        return;
      }
      RGPU_INFO("[lecturas bloque] medida inicial: por bloques {:.1f} ns por texel, antiguo {:.1f} ({} y {} "
                "lecturas): sigue encendido, 1 de cada 8 lecturas por el camino antiguo para medir",
                t_con, t_sin, m.total_lecturas[1], m.total_lecturas[0]);
    }
  }
  const auto ahora = std::chrono::steady_clock::now();
  if (ahora - m.ultima < std::chrono::seconds(10))
    return;
  m.ultima = ahora;
  if (m.texels[0] && m.texels[1]) {
    const double t_sin = TicksANs(double(m.ticks[0]) / double(m.texels[0]));
    const double t_con = TicksANs(double(m.ticks[1]) / double(m.texels[1]));
    if (m.decidido && m.lecturas[0] >= 8)
      m.ventanas_peores = t_con > t_sin * 1.03 ? m.ventanas_peores + 1 : 0;
    m.apagado = m.ventanas_peores >= 2;
    const double us_lectura_sin = t_sin * double(m.texels[1]) / double(m.lecturas[1]) / 1000.0;
    const double us_lectura_con = t_con * double(m.texels[1]) / double(m.lecturas[1]) / 1000.0;
    RGPU_INFO("[lecturas bloque] {}: por bloques {:.1f} ns por texel ({} lecturas, {} texels), antiguo {:.1f} ({}, "
              "{}); ahorro {:.1f} us por lectura ({:.1f} %)",
              m.apagado ? "APAGADO (dos ventanas seguidas mas lento)" : "encendido", t_con, m.lecturas[1],
              m.texels[1], t_sin, m.lecturas[0], m.texels[0], us_lectura_sin - us_lectura_con,
              t_sin > 0 ? 100.0 * (t_sin - t_con) / t_sin : 0.0);
  }
  for (int k = 0; k < 2; ++k)
    m.ticks[k] = m.texels[k] = m.lecturas[k] = 0;
}

}  // namespace

// The resolves to each luminance queued by the game's thread, and those read and written to its memory by the render
// thread. Equal: the LockRect already has the last one and does not drain the render queue (the game alternates the
// two textures and locks the previous frame's, almost always already read). If a resolve is not read (skipped), they
// never match again and it always drains.
std::atomic<uint32_t> g_lum_encoladas[2], g_lum_publicadas[2];

void NotarResolveLuminancia(uint32_t textura_va) {
  const auto *cabecera = textura_va ? GuestPtr<const d3d::BaseTexture>(textura_va) : nullptr;
  if (!cabecera)
    return;
  const uint32_t base = (TextureFetch::FromHeader(cabecera->Format).BasePage() << 12) & 0x1FFFFFFFu;
  if (Luminancia(base))
    g_lum_encoladas[base == 0x08B4A000u].fetch_add(1, std::memory_order_relaxed);
}

bool LuminanciaAlDia(uint32_t direccion) {
  const uint32_t base = direccion & 0x1FFFFFFFu;
  if (!Luminancia(base))
    return false;
  const uint32_t i = base == 0x08B4A000u;
  return g_lum_publicadas[i].load(std::memory_order_acquire) == g_lum_encoladas[i].load(std::memory_order_relaxed);
}

bool LecturaResueltaPara(uint32_t ancho, uint32_t alto) {
  static const bool activas = REXCVAR_GET(deko3d_d3d_lecturas_resueltas);
  return activas && ancho && alto && uint64_t(ancho) * alto <= kMaxTexels;
}

bool LeerResueltaLocked(VideoState &s, HostTexture &dest, const TextureFetch &fetch, uint32_t host_x, uint32_t host_y,
                        uint32_t ancho, uint32_t alto, uint32_t guest_x, uint32_t guest_y,
                        uint32_t textura_va) {
  static const bool activas = REXCVAR_GET(deko3d_d3d_lecturas_resueltas);
  if (!activas)
    return false;
  if (!ancho || !alto || uint64_t(ancho) * alto > kMaxTexels || !fetch.IsTexture() ||
      FormatBitsPerPixel(fetch.Format()) != 32 || !Formato4Bytes(dest.host_format) || !s.command_list) {
    g_omitidas.fetch_or(1u, std::memory_order_relaxed);
    // Which ones (an unread luminance left the exposure running away).
    static uint32_t contadas = 0;
    if (contadas < 12) {
      ++contadas;
      RGPU_INFO("[resueltas] omitida: {}x{} en {:08X}, formato invitado {} ({} bits), formato del host {}, lista {}, "
                "textura {}; pasa a las lecturas de la base",
                ancho, alto, fetch.BasePage() << 12, uint32_t(fetch.Format()), FormatBitsPerPixel(fetch.Format()),
                uint32_t(dest.host_format), s.command_list ? 1 : 0, fetch.IsTexture() ? 1 : 0);
    }
    return false;
  }
  Ranura &r = g_ranuras[s.frame];
  const uint32_t fila = (ancho + kFilaAlineada - 1) & ~(kFilaAlineada - 1);
  const uint64_t bytes = uint64_t(fila) * alto * 4;
  if (!r.bufer) {
    r.bufer = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(kBytesPorRanura));
    if (!r.bufer) {
      RGPU_ERROR("[deko3d_d3d] no se pudo crear el búfer de lectura de las resueltas");
      return false;
    }
  }
  const uint64_t offset = (r.usado + 255) & ~uint64_t(255);
  if (offset + bytes > kBytesPorRanura) {
    g_omitidas.fetch_or(2u, std::memory_order_relaxed);
    return false;
  }
  TransitionTextureLocked(&dest, plume::RenderTextureLayout::COPY_SOURCE);
  const plume::RenderBox caja(int32_t(host_x), int32_t(host_y), int32_t(host_x + ancho), int32_t(host_y + alto));
  s.command_list->copyTextureRegion(
      plume::RenderTextureCopyLocation::PlacedFootprint(r.bufer.get(), dest.host_format, ancho, alto, 1, fila, offset),
      plume::RenderTextureCopyLocation::Subresource(dest.texture.get()), 0, 0, 0, &caja);
  TransitionTextureLocked(&dest, plume::RenderTextureLayout::SHADER_READ);
  r.usado = offset + bytes;
  Lectura l;
  l.offset = offset;
  l.fila = fila;
  l.ancho = ancho;
  l.alto = alto;
  l.base = fetch.BasePage() << 12;
  l.pitch = std::max(fetch.PitchTexels(), 32u);
  l.tiled = fetch.Tiled();
  l.endian = fetch.Endian();
  l.x0 = guest_x;
  l.y0 = guest_y;
  l.textura = textura_va;
  l.palabra1 = fetch.dword[1];
  r.pendientes.push_back(l);
  return true;
}

// The fence goes right after the resolve, before the rest of the frame.
void EnviarLecturasLocked(VideoState &s) {
  auto &r = g_ranuras[s.frame];
  if (r.pendientes.empty()) return;
  const uint32_t i = uint32_t(r.pendientes.size() - 1);
  auto &l = r.pendientes[i];
  if (l.enviada || !Luminancia(l.base)) return;
  auto &fence = r.fences[i];
  if (!fence) fence = s.device->createCommandFence();
  l.esperar = detail::SubmitPrefixLocked(s, fence.get());
  l.enviada = true;
}

void EsperarLecturaLocked(VideoState &s, uint32_t direccion) {
  const uint32_t base = direccion & 0x1FFFFFFFu;
  if (!Luminancia(base)) return;
  for (uint32_t step = 1; step <= kFramesInFlight; ++step) {
    const uint32_t slot = (s.frame + step) % kFramesInFlight;
    auto &r = g_ranuras[slot];
    for (uint32_t i = 0; i < r.pendientes.size(); ++i) {
      auto &l = r.pendientes[i];
      if ((l.base & 0x1FFFFFFFu) != base || l.publicada || !l.enviada) continue;
      if (l.esperar) {
        render_thread::WaitScope wait;
        s.queue->waitForCommandFence(r.fences[i].get());
        l.esperar = false;
      }
      CompletarLecturasLocked(slot, i, false);
    }
  }
}

// nfsmw-nx (2026-12-15, nfsmw_lum_sondeo): the game alternates two luminance textures and locks the one resolved the
// frame before, but its read was only published when that slot retired, at the end of the frame that locks it: almost
// every LockRect found it out of date and drained the render thread's queue (6.6 % of the main thread waiting in
// render_thread::Drain in the city, build 42ed3128). Now each kick looks at the luminance reads' fences without
// waiting, oldest first, as SondearOclusionLocked does, and publishes those the GPU has finished.
void SondearLuminanciasLocked(VideoState &s) {
#if defined(PLUME_DEKO3D)
  static const bool activo = REXCVAR_GET(nfsmw_lum_sondeo);
  if (!activo || !IsDeko3D()) return;
  for (uint32_t step = 1; step <= kFramesInFlight; ++step) {
    const uint32_t slot = (s.frame + step) % kFramesInFlight;
    auto &r = g_ranuras[slot];
    for (uint32_t i = 0; i < r.pendientes.size(); ++i) {
      auto &l = r.pendientes[i];
      if (!Luminancia(l.base) || !l.enviada || l.publicada) continue;
      if (l.esperar) {
        auto fence = plume::Deko3DCopyFence(r.fences[i].get());
        if (!plume::Deko3DFenceCopyDone(fence)) return;  // timeout 0: never waits for the GPU
        l.esperar = false;
      }
      CompletarLecturasLocked(slot, i, false);
    }
  }
#else
  (void)s;
#endif
}

// nfsmw-nx (2026-12-16, nfsmw_lum_espera_corta): with nfsmw_lum_sondeo, the LockRects that still found the
// luminance out of date (2-10 of ~300 every 10 s) drained the whole render queue, the frame being recorded included:
// about 20 ms each, 2.1 % of the main thread in the city's slow windows (profile pilaslum, build 4fe3fd42). Only that
// read is needed: the game thread now waits for it alone, looking every 100 us; with State().mutex (the render thread
// lets go of it at least every 8 items) it publishes the read itself once its fence has passed, the same
// CompletarLecturasLocked the render thread would run. Up to 30 ms; then, or when the read is not there and the render
// thread has nothing left to take, the drain as before.
// What the short waits cost the game thread (the [luminancia] line): microseconds in all and the longest.
std::atomic<uint64_t> g_corta_us{0}, g_corta_max_us{0};
bool EsperarLuminanciaCortaBucle(uint32_t direccion);
bool EsperarLuminanciaCorta(uint32_t direccion) {
  const auto antes = std::chrono::steady_clock::now();
  const bool hecho = EsperarLuminanciaCortaBucle(direccion);
  const uint64_t us = uint64_t(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - antes).count());
  g_corta_us.fetch_add(us, std::memory_order_relaxed);
  uint64_t previo = g_corta_max_us.load(std::memory_order_relaxed);
  while (us > previo && !g_corta_max_us.compare_exchange_weak(previo, us, std::memory_order_relaxed)) {
  }
  return hecho;
}
bool EsperarLuminanciaCortaBucle(uint32_t direccion) {
#if defined(PLUME_DEKO3D)
  static const bool activo = REXCVAR_GET(nfsmw_lum_espera_corta);
  if (!activo || !IsDeko3D()) return false;
  const uint32_t base = direccion & 0x1FFFFFFFu;
  if (!Luminancia(base)) return false;
  const auto limite = std::chrono::steady_clock::now() + std::chrono::milliseconds(30);
  for (;;) {
    if (LuminanciaAlDia(direccion)) return true;
    bool hay = false;
    {
      VideoState &s = State();
      std::lock_guard<std::mutex> cerrojo(s.mutex);
      for (uint32_t step = 1; step <= kFramesInFlight; ++step) {
        const uint32_t slot = (s.frame + step) % kFramesInFlight;
        auto &r = g_ranuras[slot];
        for (uint32_t i = 0; i < r.pendientes.size(); ++i) {
          auto &l = r.pendientes[i];
          if ((l.base & 0x1FFFFFFFu) != base || !l.enviada || l.publicada) continue;
          hay = true;
          if (l.esperar) {
            auto fence = plume::Deko3DCopyFence(r.fences[i].get());
            if (!plume::Deko3DFenceCopyDone(fence)) continue;  // timeout 0
            l.esperar = false;
          }
          CompletarLecturasLocked(slot, i, false);
        }
      }
    }
    if (LuminanciaAlDia(direccion)) return true;
    if ((!hay && render_thread::Backlog() == 0) || std::chrono::steady_clock::now() >= limite) return false;
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
#else
  (void)direccion;
  return false;
#endif
}

// The LockRects of the luminance on the game thread: found up to date, after the short wait, or draining the queue;
// a line every 10 s.
void NotarLockLuminancia(int como) {
  static std::atomic<uint32_t> al_dia{0}, cortas{0}, vaciadas{0};
  static std::atomic<int64_t> siguiente{0};
  (como == 0 ? al_dia : como == 1 ? cortas : vaciadas).fetch_add(1, std::memory_order_relaxed);
  const int64_t ahora = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
  int64_t toca = siguiente.load(std::memory_order_relaxed);
  if (ahora < toca || !siguiente.compare_exchange_strong(toca, ahora + 10000, std::memory_order_relaxed)) return;
  if (toca == 0) return;  // the first call only starts the clock
  RGPU_INFO("[luminancia] ultimos 10 s: LockRect al dia {}, con la espera corta {} ({:.1f} ms en total, la mas larga "
            "{:.2f} ms), vaciando la cola del render {}",
            al_dia.exchange(0, std::memory_order_relaxed), cortas.exchange(0, std::memory_order_relaxed),
            double(g_corta_us.exchange(0, std::memory_order_relaxed)) / 1000.0,
            double(g_corta_max_us.exchange(0, std::memory_order_relaxed)) / 1000.0,
            vaciadas.exchange(0, std::memory_order_relaxed));
}

void InformarLecturasOmitidas() {
  // Reported once, and from the game's thread.
  static std::atomic<uint32_t> informadas{0};
  const uint32_t omitidas = g_omitidas.load(std::memory_order_relaxed);
  const uint32_t nuevas = omitidas & ~informadas.fetch_or(omitidas, std::memory_order_relaxed);
  if (nuevas & 1) RGPU_WARN("[resueltas] lectura omitida: dimensiones, formato o lista no compatibles");
  if (nuevas & 2) RGPU_WARN("[resueltas] lectura omitida: bufer de ranura agotado");
  if (nuevas & 4) RGPU_WARN("[resueltas] lectura omitida: cabecera liberada o reutilizada");
  if (nuevas & 8) RGPU_WARN("[resueltas] lectura omitida: no se pudo mapear el bufer");
}

// nfsmw_diag_lum_publicada: what the game receives for its exposure, by luminance (0 = 08B46000, 1 = 08B4A000).
struct DiagLuminancia {
  uint64_t suma[2][4] = {};
  uint64_t texels[2] = {};
  uint32_t publicadas[2] = {}, saltadas[2] = {};
  std::chrono::steady_clock::time_point siguiente{};
} g_diag_lum;

void AnotarDiagLuminancia() {
  const auto ahora = std::chrono::steady_clock::now();
  if (ahora < g_diag_lum.siguiente) return;
  g_diag_lum.siguiente = ahora + std::chrono::milliseconds(500);
  std::string s;
  for (int i = 0; i < 2; ++i) {
    const uint64_t n = std::max<uint64_t>(g_diag_lum.texels[i], 1);
    s += fmt::format(" | lum{} media {:.1f},{:.1f},{:.1f},{:.1f} publicadas {} saltadas {} pendientes {}", i,
                     double(g_diag_lum.suma[i][0]) / n, double(g_diag_lum.suma[i][1]) / n,
                     double(g_diag_lum.suma[i][2]) / n, double(g_diag_lum.suma[i][3]) / n, g_diag_lum.publicadas[i],
                     g_diag_lum.saltadas[i],
                     int32_t(g_lum_encoladas[i].load(std::memory_order_relaxed) -
                             g_lum_publicadas[i].load(std::memory_order_relaxed)));
  }
  RGPU_INFO("[luminancia]{}", s);
  g_diag_lum = DiagLuminancia{};
  g_diag_lum.siguiente = ahora + std::chrono::milliseconds(500);
}

void CompletarLecturasLocked(uint32_t slot, uint32_t hasta, bool retirar) {
  static const bool diag_lum = REXCVAR_GET(nfsmw_diag_lum_publicada);
  Ranura &r = g_ranuras[slot % kFramesInFlight];
  if (r.pendientes.empty()) {
    r.usado = 0;
    return;
  }
  const auto *datos = r.bufer ? static_cast<const uint8_t *>(r.bufer->map()) : nullptr;
  if (datos) {
    for (uint32_t index = 0; index < r.pendientes.size() && index <= hasta; ++index) {
      Lectura &l = r.pendientes[index];
      if (l.publicada) continue;
      l.publicada = true;
      u8 *const fisica = GuestPhysicalPtr<u8>(0);
      if (!fisica)
        break;
      // If the game has let go of the texture or remade it since the resolve (its header no longer describes that
      // memory with that format), that memory may belong to something else: it is not written.
      const auto *cabecera = l.textura ? GuestPtr<const d3d::BaseTexture>(l.textura) : nullptr;
      if (!cabecera || TextureFetch::FromHeader(cabecera->Format).dword[1] != l.palabra1) {
        g_omitidas.fetch_or(4u, std::memory_order_relaxed);
        if (diag_lum && Luminancia(l.base)) ++g_diag_lum.saltadas[(l.base & 0x1FFFFFFFu) == 0x08B4A000u];
        continue;
      }
      const int lum_diag = diag_lum && Luminancia(l.base) ? int((l.base & 0x1FFFFFFFu) == 0x08B4A000u) : -1;
      // nfsmw-nx (2026-12-07, nfsmw_lecturas_bloque): see CopiarBloque. 'bloque' reads each chunk of 64 texels of a
      // row with vector loads into 'copia' first; while verifying, the old load is done too and compared.
      const int8_t bloque = ElegirBloque();
      const bool verificar = bloque == 1 && g_bloque.verificadas < kBloqueVerificar;
      const uint64_t t0 = bloque >= 0 ? TicksBloque() : 0;
      uint64_t texels = 0;
      alignas(16) uint8_t copia[kBloqueTexels * 4];
      for (uint32_t j = 0; j < l.alto; ++j) {
        const uint32_t ty = l.y0 + j;
        const uint8_t *fila = datos + l.offset + uint64_t(j) * l.fila * 4;
        for (uint32_t i = 0; i < l.ancho; ++i) {
          const uint32_t tx = l.x0 + i;
          if (tx >= l.pitch)
            break;
          if (bloque == 1 && (i % kBloqueTexels) == 0)
            CopiarBloque(copia, fila + i * 4, std::min(kBloqueTexels, l.ancho - i));
          const uint64_t desplazamiento =
              l.tiled ? uint64_t(TiledOffset2D(tx, ty, l.pitch, 2)) : (uint64_t(ty) * l.pitch + tx) * 4;
          const uint64_t direccion = uint64_t(l.base & 0x1FFFFFFFu) + desplazamiento;
          if (direccion + 4 > 0x20000000u)
            continue;
          uint32_t v;
          if (bloque == 1) {
            std::memcpy(&v, copia + (i % kBloqueTexels) * 4, 4);
            if (verificar) {
              uint32_t antiguo;
              std::memcpy(&antiguo, fila + i * 4, 4);
              if (antiguo != v && !g_bloque.apagado) {
                g_bloque.apagado = true;
                RGPU_WARN("[lecturas bloque] APAGADO: el texel ({}, {}) de una lectura difiere del camino antiguo "
                          "({:08X} y {:08X}); desde ahora como antes",
                          i, j, v, antiguo);
              }
              v = antiguo;  // the old value is the one written while verifying
            }
          } else {
            std::memcpy(&v, fila + i * 4, 4);
          }
          if (lum_diag >= 0) {
            for (int c = 0; c < 4; ++c) g_diag_lum.suma[lum_diag][c] += (v >> (c * 8)) & 0xFF;
            ++g_diag_lum.texels[lum_diag];
          }
          v = AlInvitado(v, l.endian);
          std::memcpy(fisica + direccion, &v, 4);
          RexStoreCardsMarkPhysical(uint32_t(direccion), 4);
          ++texels;
        }
      }
      if (bloque >= 0)
        AnotarBloque(bloque, TicksBloque() - t0, texels);
      ++g_escritas;
      // With its texels already in the guest's memory (LuminanciaAlDia).
      if (Luminancia(l.base))
        g_lum_publicadas[(l.base & 0x1FFFFFFFu) == 0x08B4A000u].fetch_add(1, std::memory_order_release);
      if (lum_diag >= 0) {
        ++g_diag_lum.publicadas[lum_diag];
        AnotarDiagLuminancia();
      }

    }
    r.bufer->unmap();
  }
  if (!datos) g_omitidas.fetch_or(8u, std::memory_order_relaxed);
  if (!retirar) return;
  r.pendientes.clear();
  r.usado = 0;
}

}  // namespace renut::gpu

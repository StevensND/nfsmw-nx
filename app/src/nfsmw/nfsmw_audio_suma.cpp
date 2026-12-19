// nfsmw - gain-scaled sum of the sound engine in native code (sub_825FDFB0)
//
// sub_825DCED8 mixes each source into its channels by calling through the pointer at 0x82A2B1C8, which in the
// measured race always points to sub_825FDFB0 (46,725 out of 46,725 calls). It is a leaf:
//   dst[i] = dst[i] + src[i] * g        for i < n
// with n in r3, the source in r5, the destination in r6 and the gain g in f1, in blocks of 4 samples plus a
// remainder. Each sample reads the source, reads the destination, does an fmadds
// (double(float(std::fma(src, g, dst)))) and stores the destination, in that order. The native code does the
// same sample by sample, so the result is bit-identical even if the source and the destination overlap. Only
// volatile registers change (r4, r7-r11, f0, f2-f13, cr6); r3 and f1 stay the same.
//
// nfsmw_audio_suma_nativa: 0 = recompiled; 1 = native (default); 2 = validate: runs the recompiled code, saves
// the destination, undoes it, runs the native code, compares and keeps the recompiled result. A summary is
// logged every 10 s.

#include "nfsmw_store_cards.h"
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include "nfsmw_informe_diferido.h"  // deferred reports

#include "nfsmw_audio_nativo.h"
#include "nfsmw_panel_audio.h"  // per-voice measurement for the panel

REXCVAR_DEFINE_INT32(nfsmw_audio_suma_nativa, 1, "NFSMW",
                     "Suma con ganancia del motor de sonido (sub_825FDFB0): 0 = codigo recompilado, 1 = nativo (mismo "
                     "resultado bit a bit; por defecto), 2 = validar el nativo contra el recompilado");

/*
 * THE ENGINE FAULT. EA's mixer (sub_825E3E28) times its thread at each 5.33 ms block and, if the mean of three
 * blocks goes over the budget, sub_82601720 calls sub_82601980, which expels the voices of lowest priority until it
 * fits. The engine's AEMS layers are among those (Ginsu, priority 101, is not), and the game does not start them
 * again until something restarts them, normally a gear change: the engine is much quieter for seconds. On the Xbox
 * 360 the mixer has a hardware thread of its own; here a thread that does not run for a moment looks like a slow
 * mixer. Found by the SpeedBreaker project (issue 35, runtime/apu/ea_cpu_budget.h); this is written over this port's
 * addresses.
 */
REXCVAR_DEFINE_BOOL(nfsmw_audio_ea_expulsa, false, "Audio",
                    "EA expulsa voces cuando su mezcla parece tardar demasiado, como en la consola. false (por defecto): no "
                    "expulsa nada y lo anota; true: conducta original, con la que el motor cae hasta el siguiente cambio de marcha");
REXCVAR_DECLARE(bool, nfsmw_nativo_informes_diferidos);  // the mixer does not write the log itself

REX_EXTERN(__imp__sub_825FDFB0);
REX_EXTERN(__imp__sub_825DD288);
REX_EXTERN(__imp__sub_82601980);
REX_EXTERN(__imp__sub_825D7148);
REX_EXTERN(__imp__sub_825E1C88);
REX_EXTERN(__imp__sub_8285C7B0);
REX_EXTERN(__imp__sub_8285BEF0);

namespace nfsmw::audio_suma {
namespace {

using namespace nfsmw::audio_nativo;

constexpr int32_t kMaxValidar = 1 << 20;

std::atomic<uint64_t> g_llamadas{0};
std::atomic<uint64_t> g_muestras{0};
std::atomic<uint64_t> g_diferencias{0};
std::atomic<int64_t> g_ultimo_informe_ms{0};
std::atomic<bool> g_diferencia_anotada{false};

int64_t AhoraMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void Informar(int32_t modo) {
  const int64_t ahora = AhoraMs();
  int64_t ultimo = g_ultimo_informe_ms.load(std::memory_order_relaxed);
  if (ultimo == 0) {
    g_ultimo_informe_ms.compare_exchange_strong(ultimo, ahora, std::memory_order_relaxed);
    return;
  }
  if (ahora - ultimo < 10000 || !g_ultimo_informe_ms.compare_exchange_strong(ultimo, ahora, std::memory_order_relaxed)) {
    return;
  }
  NFSMW_INFORME_DIFERIDO("[audio] suma con ganancia (modo {}): sub_825FDFB0 {} llamadas y {} muestras, diferencias con el "
              "recompilado {}",
              modo, g_llamadas.exchange(0), g_muestras.exchange(0), g_diferencias.exchange(0));
}

// The sum in native code, sample by sample and in the same order as the recompiled code.
void Nativo(uint8_t* base, int32_t n, uint32_t origen, uint32_t destino, double g) {
  if (n <= 0) {
    return;
  }
  const uint64_t bytes = uint64_t(n) * 4;
  // Below 0xE0000000 the host address is base + address on both platforms: it advances 4 bytes at a time.
  if (uint64_t(origen) + bytes <= 0xE0000000ull && uint64_t(destino) + bytes <= 0xE0000000ull) {
    const uint8_t* po = Dir(base, origen);
    uint8_t* pd = Dir(base, destino);
    for (int32_t i = 0; i < n; ++i) {
      uint32_t o;
      uint32_t d;
      std::memcpy(&o, po + size_t(i) * 4, 4);
      std::memcpy(&d, pd + size_t(i) * 4, 4);
      const float fo = std::bit_cast<float>(__builtin_bswap32(o));
      const float fd = std::bit_cast<float>(__builtin_bswap32(d));
      const uint32_t r = __builtin_bswap32(std::bit_cast<uint32_t>(float(std::fma(double(fo), g, double(fd)))));
      std::memcpy(pd + size_t(i) * 4, &r, 4);
    }
    NFSMW_STORE_CARDS_GUEST(destino, bytes);
    return;
  }
  for (int32_t i = 0; i < n; ++i) {
    const float fo = LeerFloat(base, origen + uint32_t(i) * 4);
    const uint32_t dir_d = destino + uint32_t(i) * 4;
    const float fd = LeerFloat(base, dir_d);
    EscribirFloat(base, dir_d, float(std::fma(double(fo), g, double(fd))));
  }
}

// Mode 2: compares the destination left by the recompiled and the native code, as 4-byte words.
void Validar(PPCContext& ctx, uint8_t* base) {
  const int32_t n = ctx.r3.s32;
  const uint32_t origen = ctx.r5.u32;
  const uint32_t destino = ctx.r6.u32;
  const double g = ctx.f1.f64;
  if (n <= 0 || n > kMaxValidar || uint64_t(destino) + uint64_t(n) * 4 > 0xE0000000ull) {
    __imp__sub_825FDFB0(ctx, base);
    return;
  }
  const size_t bytes = size_t(n) * 4;
  thread_local std::vector<uint8_t> antes;
  thread_local std::vector<uint8_t> recompilado;
  uint8_t* p = Dir(base, destino);
  antes.assign(p, p + bytes);
  __imp__sub_825FDFB0(ctx, base);
  recompilado.assign(p, p + bytes);
  std::memcpy(p, antes.data(), bytes);
  NFSMW_STORE_CARDS_HOST(p, bytes);
  Nativo(base, n, origen, destino, g);
  if (std::memcmp(p, recompilado.data(), bytes) != 0) {
    g_diferencias.fetch_add(1, std::memory_order_relaxed);
    if (!g_diferencia_anotada.exchange(true, std::memory_order_relaxed)) {
      size_t i = 0;
      while (i + 4 <= bytes && std::memcmp(p + i, recompilado.data() + i, 4) == 0) {
        i += 4;
      }
      REXLOG_WARN("[audio] suma con ganancia: primera diferencia en la muestra {} de {} (destino 0x{:08X}, origen "
                  "0x{:08X}, g {})",
                  i / 4, n, destino, origen, g);
    }
  }
  std::memcpy(p, recompilado.data(), bytes);  // the game continues with the recompiled result
  NFSMW_STORE_CARDS_HOST(p, bytes);
}

// Per-voice measurement for the audio panel (nfsmw_panel_audio.h), only with the panel on and READ ONLY: the energy
// of source x g of each call is added to its voice's entry (the source of its slot, VozActual; the source buffer is
// common to all). Every half second the window is closed, the level is kept in dB and the 8 voices with the highest
// mean level are published.
struct Acumulado {
  uint32_t origen = 0;
  double energia = 0.0;
  uint64_t muestras = 0;
  int64_t visto_ms = 0;
  float db_media = -120.0f;
  std::array<float, nfsmw::panel_audio::kVentanasVoz> historia{};
  uint32_t n = 0;
  uint32_t hz = 0;
};
constexpr size_t kAcumulados = 64;
std::mutex g_medida_cerrojo;
std::array<Acumulado, kAcumulados> g_acumulados;
int64_t g_ventana_ms = 0;
// Many sums a second could not be assigned to a voice and nobody measured their energy, so the layer that drops out
// could be among them. Those still without a voice are counted, with their energy.
uint64_t g_sin_voz = 0;
double g_sin_voz_energia = 0.0;

/*
 * MEASUREMENT BY DESTINATION. For each destination buffer of the sum: what goes in (sum of energies), what is left
 * after each block's last sum and, by voice, its energy and its gain. If what goes in falls, a gain has changed; if
 * the same goes in and less comes out, the voices cancel; if it goes in and comes out the same, the level falls
 * after these sums.
 */
struct VozDestino {
  uint32_t origen = 0;
  double energia = 0.0;
  float g = 0.0f;
};
struct Destino {
  uint32_t dir = 0;
  double entra = 0.0;
  double sale = 0.0;     // finished blocks
  double ultimo = 0.0;   // energy of the block in progress after the last sum
  uint32_t bloques = 0;
  uint32_t sumas = 0;
  std::array<VozDestino, 8> voces{};
};
std::array<Destino, 24> g_destinos;

void AnotarDestino(uint32_t destino, uint32_t origen, double energia, double previo, double despues, double g) {
  Destino* d = nullptr;
  for (Destino& x : g_destinos) {
    if (x.dir == destino || x.dir == 0) {
      d = &x;
      break;
    }
  }
  if (d == nullptr) {
    return;  // table full: ignored, it is only a measurement
  }
  d->dir = destino;
  if (previo == 0.0 && d->ultimo > 0.0) {  // empty buffer: a block starts and the previous one is complete
    d->sale += d->ultimo;
    ++d->bloques;
  }
  d->ultimo = despues;
  d->entra += energia;
  ++d->sumas;
  VozDestino* menor = &d->voces[0];
  for (VozDestino& v : d->voces) {
    if (v.origen == origen && v.energia > 0.0) {
      menor = &v;
      break;
    }
    if (v.energia < menor->energia) {
      menor = &v;
    }
  }
  if (menor->origen != origen) {
    *menor = VozDestino{};  // the one with least energy makes room
    menor->origen = origen;
  }
  menor->energia += energia;
  menor->g = float(g);
}

std::string CerrarDestinos(double segundos) {
  std::string linea;
  const auto db = [segundos](double e) { return 10.0 * std::log10(e / (segundos * 48000.0) + 1e-12); };
  for (Destino& d : g_destinos) {
    if (d.dir == 0) {
      continue;
    }
    if (d.sumas != 0) {
      linea += fmt::format(" | {:08X} e{:.1f} s{:.1f} b{} n{}", d.dir, db(d.entra), db(d.sale), d.bloques, d.sumas);
      for (const VozDestino& v : d.voces) {
        if (v.energia > 0.0) {
          linea += fmt::format(" {:08X}:{:.1f}:{:.3f}", v.origen, db(v.energia), v.g);
        }
      }
    }
    const uint32_t dir = d.dir;
    const double ultimo = d.ultimo;
    d = Destino{};
    d.dir = dir;
    d.ultimo = ultimo;  // the block in progress counts in the window where it ends
  }
  return linea;
}

void CerrarVentana(int64_t ahora) {
  const double segundos = double(ahora - g_ventana_ms) / 1000.0;
  std::array<const Acumulado*, kAcumulados> vivos{};
  size_t n_vivos = 0;
  std::string linea;  // each voice that sounded in this window, for the log
  uint32_t sonando = 0;
  for (Acumulado& a : g_acumulados) {
    if (a.origen == 0) {
      continue;
    }
    if (ahora - a.visto_ms > 5000) {
      a = Acumulado{};
      continue;
    }
    const float db = a.muestras ? float(10.0 * std::log10(a.energia / double(a.muestras) + 1e-12)) : -120.0f;
    a.historia[a.n % a.historia.size()] = db;
    ++a.n;
    a.db_media = a.n == 1 ? db : a.db_media + (db - a.db_media) * 0.1f;
    a.hz = segundos > 0.0 ? uint32_t(double(a.muestras) / segundos) : 0;
    if (a.muestras != 0) {
      ++sonando;
      linea += fmt::format(" {:08X}:{:.1f}", a.origen, db);
    }
    a.energia = 0.0;
    a.muestras = 0;
    vivos[n_vivos++] = &a;
  }
  const std::string destinos = segundos > 0.0 ? CerrarDestinos(segundos) : std::string();  // 03/11 (250)
  if (REXCVAR_GET(nfsmw_nativo_informes_diferidos)) {
    NFSMW_INFORME_DIFERIDO("[destinos]{}", destinos);
    NFSMW_INFORME_DIFERIDO("[capas] {} voces; {} sumas sin voz ({:.1f} dB);{}", sonando, g_sin_voz,
                           segundos > 0.0 ? 10.0 * std::log10(g_sin_voz_energia / (segundos * 48000.0) + 1e-12) : -120.0,
                           linea);
  }
  g_sin_voz = 0;
  g_sin_voz_energia = 0.0;
  const size_t k = std::min(n_vivos, nfsmw::panel_audio::kVocesPanel);
  std::partial_sort(vivos.begin(), vivos.begin() + k, vivos.begin() + n_vivos,
                    [](const Acumulado* x, const Acumulado* y) { return x->db_media > y->db_media; });
  std::lock_guard<std::mutex> cerrojo(nfsmw::panel_audio::g_cerrojo);
  for (size_t i = 0; i < k; ++i) {
    nfsmw::panel_audio::VozMezcla& v = nfsmw::panel_audio::g_voces[i];
    v.origen = vivos[i]->origen;
    v.db = vivos[i]->historia[(vivos[i]->n - 1) % vivos[i]->historia.size()];
    v.db_media = vivos[i]->db_media;
    v.hz = vivos[i]->hz;
    v.historia = vivos[i]->historia;
    v.n = vivos[i]->n;
  }
  nfsmw::panel_audio::g_voces_n = uint32_t(k);
}

// Which voice is being added. The source buffer is common ([mixer+180], each voice fills it before it is added) and
// the voice's registers are locals of the recompiled code, but sub_825DCED8 leaves in the voice's slot (table at
// [mixer+260], 92 bytes each, type 2 in byte 0) the last sample it made (+60, just before adding), and the gain comes
// from that slot: +28 + 4k for k < [mixer+9] channels, or [[slot+56] + 4j] for j < [0x828F3C9C] sends. The slot with
// that last sample and that gain is the voice's; its source ([slot+64]) is returned, or 0 if it is not found.
bool Valido(uint32_t dir) { return dir >= 0x40000000u && dir < 0xE0000000u && (dir & 3) == 0; }

uint32_t VozActual(uint8_t* base, uint32_t ultimo, double g) {
  constexpr uint32_t kMezclador = 0x82A2B0C0;
  const uint32_t cuantas = *Dir(base, kMezclador + 8);
  const uint32_t canales = *Dir(base, kMezclador + 9);
  const uint32_t tabla = Leer32(base, kMezclador + 260);
  const uint32_t envios = std::min<uint32_t>(Leer32(base, 0x828F3C9C), 16);
  if (!Valido(tabla)) {
    return 0;
  }
  const uint32_t bits_g = std::bit_cast<uint32_t>(float(g));
  // The source with that last sample even if the gain is not found; neither silence (+0 or -0) nor two sources with
  // the same sample can decide, and those sums stay without a voice.
  uint32_t solo_muestra = 0;
  bool ambigua = false;
  for (uint32_t s = 0; s < cuantas; ++s) {
    const uint32_t ranura = tabla + s * 92;
    if (*Dir(base, ranura) != 2 || Leer32(base, ranura + 60) != ultimo) {
      continue;
    }
    if ((ultimo & 0x7FFFFFFFu) != 0) {
      const uint32_t fuente = Leer32(base, ranura + 64);
      ambigua = ambigua || (solo_muestra != 0 && solo_muestra != fuente);
      solo_muestra = fuente;
    }
    for (uint32_t k = 0; k < canales && k < 16; ++k) {
      if (Leer32(base, ranura + 28 + 4 * k) == bits_g) {
        return Leer32(base, ranura + 64);
      }
    }
    const uint32_t ganancias = Leer32(base, ranura + 56);
    for (uint32_t j = 0; Valido(ganancias) && j < envios; ++j) {
      if (Leer32(base, ganancias + 4 * j) == bits_g) {
        return Leer32(base, ranura + 64);
      }
    }
  }
  return ambigua ? 0 : solo_muestra;
}

void Medir(uint8_t* base, int32_t n, uint32_t bufer, uint32_t destino, double g) {
  if (n <= 0 || n > kMaxValidar || bufer == 0 || uint64_t(bufer) + uint64_t(n) * 4 > 0xE0000000ull || destino == 0 ||
      uint64_t(destino) + uint64_t(n) * 4 > 0xE0000000ull) {
    return;
  }
  const uint32_t origen = VozActual(base, Leer32(base, bufer + uint32_t(n - 1) * 4), g);
  double energia = 0.0;
  double previo = 0.0;   // the destination before and after this sum
  double despues = 0.0;
  const uint8_t* po = Dir(base, bufer);
  const uint8_t* pd = Dir(base, destino);
  for (int32_t i = 0; i < n; ++i) {
    uint32_t o, q;
    std::memcpy(&o, po + size_t(i) * 4, 4);
    std::memcpy(&q, pd + size_t(i) * 4, 4);
    const double v = double(std::bit_cast<float>(__builtin_bswap32(o))) * g;
    const double d = double(std::bit_cast<float>(__builtin_bswap32(q)));
    energia += v * v;
    previo += d * d;
    const double nuevo = double(float(d + v));  // as the real destination, in float
    despues += nuevo * nuevo;
  }
  const int64_t ahora = AhoraMs();
  std::lock_guard<std::mutex> cerrojo(g_medida_cerrojo);
  if (g_ventana_ms == 0) {
    g_ventana_ms = ahora;
  }
  // If source and destination overlap, the real sum reads what it writes itself and this computation is not valid;
  // those sums do not count for the destination.
  const bool solapa = uint64_t(bufer) < uint64_t(destino) + uint64_t(n) * 4 && uint64_t(destino) < uint64_t(bufer) + uint64_t(n) * 4;
  if (!solapa) {
    AnotarDestino(destino, origen, energia, previo, despues, g);
  }
  if (origen == 0) {
    ++g_sin_voz;
    g_sin_voz_energia += energia;
    // The window is closed without a voice too; the stretch being looked for cannot be left without data.
    if (ahora - g_ventana_ms >= 500) {
      CerrarVentana(ahora);
      g_ventana_ms = ahora;
    }
    return;
  }
  // Search of the whole table (64 entries; those emptied leave gaps), otherwise the first gap; when full the
  // measurement is dropped.
  Acumulado* hueco = nullptr;
  Acumulado* a = nullptr;
  for (Acumulado& x : g_acumulados) {
    if (x.origen == origen) {
      a = &x;
      break;
    }
    if (x.origen == 0 && hueco == nullptr) {
      hueco = &x;
    }
  }
  if (a == nullptr && hueco != nullptr) {
    a = hueco;
    a->origen = origen;
  }
  if (a != nullptr) {
    a->energia += energia;
    a->muestras += uint64_t(n);
    a->visto_ms = ahora;
  }
  if (ahora - g_ventana_ms >= 500) {
    CerrarVentana(ahora);
    g_ventana_ms = ahora;
  }
}

/*
 * THE PACKET THAT LEAVES THE MIX. sub_825DD288 receives in r3 each channel's output pointers and in r4 the samples;
 * sub_825DCED8 copies there the channels already added, times a constant. With the panel on, the energy of each
 * channel of the packet is noted every 0.5 s. After this the packet goes through the game's XAudio to the frame the
 * console receives. Read only.
 */
constexpr size_t kCanalesPaquete = 6;
std::mutex g_paquete_cerrojo;
std::array<double, kCanalesPaquete> g_paquete_energia{};
uint64_t g_paquete_muestras = 0;
uint32_t g_paquete_llamadas = 0;
int64_t g_paquete_ms = 0;

void MedirPaquete(uint8_t* base, const std::array<uint32_t, kCanalesPaquete>& salidas, size_t canales, int32_t n) {
  if (n <= 0 || n > kMaxValidar) {
    return;
  }
  std::array<double, kCanalesPaquete> energia{};
  for (size_t c = 0; c < canales; ++c) {
    if (salidas[c] == 0 || uint64_t(salidas[c]) + uint64_t(n) * 4 > 0xE0000000ull) {
      continue;
    }
    const uint8_t* p = Dir(base, salidas[c]);
    for (int32_t i = 0; i < n; ++i) {
      uint32_t o;
      std::memcpy(&o, p + size_t(i) * 4, 4);
      const double v = double(std::bit_cast<float>(__builtin_bswap32(o)));
      energia[c] += v * v;
    }
  }
  const int64_t ahora = AhoraMs();
  std::lock_guard<std::mutex> cerrojo(g_paquete_cerrojo);
  if (g_paquete_ms == 0) {
    g_paquete_ms = ahora;
  }
  for (size_t c = 0; c < kCanalesPaquete; ++c) {
    g_paquete_energia[c] += energia[c];
  }
  g_paquete_muestras += uint64_t(n);
  ++g_paquete_llamadas;
  if (ahora - g_paquete_ms >= 500) {
    std::string linea;
    for (size_t c = 0; c < kCanalesPaquete; ++c) {
      linea += fmt::format(" {}:{:.1f}", c, 10.0 * std::log10(g_paquete_energia[c] / double(std::max<uint64_t>(g_paquete_muestras, 1)) + 1e-14));
    }
    NFSMW_INFORME_DIFERIDO("[paquete] {} llamadas, {} muestras;{}", g_paquete_llamadas, g_paquete_muestras, linea);
    g_paquete_energia = {};
    g_paquete_muestras = 0;
    g_paquete_llamadas = 0;
    g_paquete_ms = ahora;
  }
}

/*
 * THE GAME'S XAUDIO. sub_8285C7B0 applies each matrix: r3 matrix M (+0x0C voice, +0x14 routes, +0x18 array of
 * 12-byte routes: input, output, +4 current coefficient, +8 target; +0x20 mode), r4 input buffer and r5 destination
 * buffer (+0x0D channels, +0x14 data, planes of 256 floats). For each send, every 0.5 s: the input's energy by
 * channel, what it really adds to the destination (destination after minus destination before) and the coefficients
 * towards the centre. sub_8285BEF0 (r4 final buffer) gives the frame's 6 channels. Kind of voice, by method +0x50 of
 * its table: F source (sub_82856050), S submix (sub_8285FB50), M master (sub_8285E330). Read only; with the panel
 * off it does nothing.
 */
constexpr size_t kPlanos = 6;
constexpr size_t kMuestrasPlano = 256;
struct EnvioMedido {
  uint32_t matriz = 0;
  uint32_t voz = 0;
  uint32_t destino = 0;  // destination voice, for sources only
  char tipo = '?';
  uint8_t modo = 0;
  uint8_t categoria = 0;
  uint8_t rutas = 0;
  float volumen = 0.0f;
  float coef_min = 0.0f;
  float coef_max = 0.0f;
  bool hay_coef = false;
  uint32_t llamadas = 0;
  uint32_t solapadas = 0;
  std::array<double, kPlanos> entrada{};
  std::array<double, kPlanos> aporta{};
};
std::mutex g_xaudio_cerrojo;
std::array<EnvioMedido, 48> g_envios;
std::array<double, kPlanos> g_trama_energia{};
uint32_t g_trama_llamadas = 0;
int64_t g_xaudio_ms = 0;

inline float LeerF32(uint8_t* base, uint32_t dir) { return std::bit_cast<float>(Leer32(base, dir)); }

bool PlanosValidos(uint32_t datos, uint32_t canales) {
  return Valido(datos) && canales <= kPlanos &&
         uint64_t(datos) + uint64_t(canales) * kMuestrasPlano * 4 <= 0xE0000000ull;
}

void InformarXAudio(const std::array<EnvioMedido, 48>& g_envios, const std::array<double, kPlanos>& g_trama_energia,
                    uint32_t g_trama_llamadas) {
  // Without a lock and after the frame is submitted; with the deferred reports off it is not logged, because it would
  // write to the SD card from the audio thread.
  if (!REXCVAR_GET(nfsmw_nativo_informes_diferidos)) {
    return;
  }
  const auto db = [](double e, uint32_t llamadas) {
    return 10.0 * std::log10(e / double(std::max<uint32_t>(llamadas, 1) * kMuestrasPlano) + 1e-14);
  };
  std::string linea = "t";
  for (double e : g_trama_energia) {
    linea += fmt::format(" {:.1f}", db(e, g_trama_llamadas));
  }
  linea += fmt::format(" n{}", g_trama_llamadas);
  for (const EnvioMedido& e : g_envios) {
    if (e.matriz == 0) {
      continue;
    }
    if (e.llamadas != 0) {
      linea += fmt::format(" | {:08X} {:08X}>{:08X} {} m{} r{} c{} v{:.3f} n{} s{} i", e.matriz, e.voz, e.destino, e.tipo, e.modo,
                           e.rutas, e.categoria, e.volumen, e.llamadas, e.solapadas);
      for (double x : e.entrada) {
        linea += fmt::format("{:.1f},", db(x, e.llamadas));
      }
      linea += " a";
      for (double x : e.aporta) {
        linea += fmt::format("{:.1f},", db(x, e.llamadas));
      }
      if (e.hay_coef) {
        linea += fmt::format(" k{:.3f}/{:.3f}", e.coef_min, e.coef_max);
      }
    }
  }
  NFSMW_INFORME_DIFERIDO("[xaudio] {}", linea);
}

}  // namespace

void EnvioXAudio(PPCContext& ctx, uint8_t* base) {
  if (!nfsmw::panel_audio::Activo()) {
    __imp__sub_8285C7B0(ctx, base);
    return;
  }
  const uint32_t m = ctx.r3.u32;
  const uint32_t b = ctx.r4.u32;
  const uint32_t d = ctx.r5.u32;
  if (!Valido(m) || !Valido(b) || !Valido(d)) {
    __imp__sub_8285C7B0(ctx, base);
    return;
  }
  const uint32_t canales_e = std::min<uint32_t>(*Dir(base, b + 0x0D), kPlanos);
  const uint32_t canales_d = std::min<uint32_t>(*Dir(base, d + 0x0D), kPlanos);
  const uint32_t datos_e = Leer32(base, b + 0x14);
  const uint32_t datos_d = Leer32(base, d + 0x14);
  if (!PlanosValidos(datos_e, canales_e) || !PlanosValidos(datos_d, canales_d)) {
    __imp__sub_8285C7B0(ctx, base);
    return;
  }
  EnvioMedido med;
  med.matriz = m;
  med.voz = Leer32(base, m + 0x0C);
  med.modo = *Dir(base, m + 0x20);
  med.rutas = *Dir(base, m + 0x14);
  const uint32_t rutas = Leer32(base, m + 0x18);
  if (Valido(rutas)) {
    for (uint32_t r = 0; r < med.rutas; ++r) {
      const uint32_t ruta = rutas + r * 12;
      if (*Dir(base, ruta + 1) != 2) {
        continue;
      }
      const float actual = LeerF32(base, ruta + 4);
      const float objetivo = LeerF32(base, ruta + 8);
      med.coef_min = med.hay_coef ? std::min({med.coef_min, actual, objetivo}) : std::min(actual, objetivo);
      med.coef_max = med.hay_coef ? std::max({med.coef_max, actual, objetivo}) : std::max(actual, objetivo);
      med.hay_coef = true;
    }
  }
  if (Valido(med.voz)) {
    const uint32_t tabla = Leer32(base, med.voz);
    const uint32_t metodo = Valido(tabla) ? Leer32(base, tabla + 0x50) : 0;
    med.tipo = metodo == 0x82856050u ? 'F' : metodo == 0x8285FB50u ? 'S' : metodo == 0x8285E330u ? 'M' : '?';
    if (med.tipo == 'F') {
      med.volumen = LeerF32(base, med.voz + 0x8C);
      med.categoria = *Dir(base, med.voz + 0x90);
      const uint32_t envios = Leer32(base, med.voz + 0x48);
      const uint32_t cuantos = std::min<uint32_t>(*Dir(base, med.voz + 0x45), 16);
      for (uint32_t i = 0; Valido(envios) && i < cuantos; ++i) {
        if (Leer32(base, envios + i * 12 + 4) == m) {
          med.destino = Leer32(base, envios + i * 12);
          break;
        }
      }
    }
  }
  const auto muestra = [base](uint32_t datos, size_t c, size_t i) {
    return double(LeerF32(base, datos + uint32_t(c * kMuestrasPlano + i) * 4));
  };
  for (size_t c = 0; c < canales_e; ++c) {
    for (size_t i = 0; i < kMuestrasPlano; ++i) {
      const double v = muestra(datos_e, c, i);
      med.entrada[c] += v * v;
    }
  }
  const uint64_t fin_e = uint64_t(datos_e) + uint64_t(canales_e) * kMuestrasPlano * 4;
  const uint64_t fin_d = uint64_t(datos_d) + uint64_t(canales_d) * kMuestrasPlano * 4;
  const bool solapa = uint64_t(datos_e) < fin_d && uint64_t(datos_d) < fin_e;
  // With mode 1 the call changes the destination's channels; the 6 planes are kept, zeroed where they were not the
  // destination's yet, and it is measured with the channels it has afterwards.
  std::array<float, kPlanos * kMuestrasPlano> antes{};
  const bool medir_destino = !solapa && PlanosValidos(datos_d, kPlanos);
  if (medir_destino) {
    for (size_t c = 0; c < canales_d; ++c) {
      for (size_t i = 0; i < kMuestrasPlano; ++i) {
        antes[c * kMuestrasPlano + i] = float(muestra(datos_d, c, i));
      }
    }
  }
  __imp__sub_8285C7B0(ctx, base);  // r3-r5 do not survive the call; what is needed is already copied
  if (medir_destino) {
    const size_t canales_despues = std::min<size_t>(*Dir(base, d + 0x0D), kPlanos);
    for (size_t c = 0; c < canales_despues; ++c) {
      for (size_t i = 0; i < kMuestrasPlano; ++i) {
        const double a = muestra(datos_d, c, i) - double(antes[c * kMuestrasPlano + i]);
        med.aporta[c] += a * a;
      }
    }
  }
  std::lock_guard<std::mutex> cerrojo(g_xaudio_cerrojo);
  EnvioMedido* e = nullptr;
  for (EnvioMedido& x : g_envios) {
    if (x.matriz == m || x.matriz == 0) {
      e = &x;
      break;
    }
  }
  if (e == nullptr) {
    return;
  }
  e->matriz = m;
  e->voz = med.voz;
  e->destino = med.destino;
  e->tipo = med.tipo;
  e->modo = med.modo;
  e->rutas = med.rutas;
  e->categoria = med.categoria;
  e->volumen = med.volumen;
  if (med.hay_coef) {
    e->coef_min = e->hay_coef ? std::min(e->coef_min, med.coef_min) : med.coef_min;
    e->coef_max = e->hay_coef ? std::max(e->coef_max, med.coef_max) : med.coef_max;
    e->hay_coef = true;
  }
  ++e->llamadas;
  e->solapadas += medir_destino ? 0 : 1;
  for (size_t c = 0; c < kPlanos; ++c) {
    e->entrada[c] += med.entrada[c];
    e->aporta[c] += med.aporta[c];
  }
}

/*
 * THE SOUND GRAPH. Each node receives r3 node and r4 state and leaves its output in the current buffer, [state + 12
 * + 4 * byte 28], in planes of 256 floats (r3 == 0 on return: no output). Each sound is a chain of contiguous nodes
 * (sub_825D4CA0): 825EBF30 rate, 825EFF48 high pass +0x30, 825EC318 low pass +0x80, 825E7758 auxiliary send +0xD0,
 * 825F1790 volume +0x130, 825E5E10 panorama +0x168 and 825E7758 main send +0x260. With the panel on, every 0.5 s
 * [voces] notes each loud chain, with the LOCAL output of its nodes and their parameters at the end of the window.
 * What changes in the bus is not measured: the block's first contribution copies it and the others add. Read only.
 */
constexpr size_t kPalabrasNodo = 60;
struct NodoMedido {
  uint32_t funcion = 0;
  uint32_t nodo = 0;
  uint32_t llamadas = 0;
  uint32_t sin_salida = 0;
  uint32_t canales = 0;
  uint32_t n_palabras = 0;
  std::array<double, kPlanos> energia{};
  std::array<uint32_t, kPalabrasNodo> palabras{};
};
constexpr size_t kNodosTabla = 384;
std::mutex g_nodos_cerrojo;
std::array<NodoMedido, kNodosTabla> g_nodos;
int64_t g_nodos_ms = 0;
uint32_t g_nodos_ventana = 0;
uint32_t g_nodos_fuera = 0;  // calls with no room in the table
std::mutex g_nodos_copia_cerrojo;
std::array<NodoMedido, kNodosTabla> g_nodos_copia;  // the closed window, to write it without allocating

void InformarNodos(uint32_t ventana, uint32_t fuera) {
  const auto buscar = [](uint32_t funcion_b, uint32_t nodo_b) -> const NodoMedido* {
    for (const NodoMedido& n : g_nodos_copia) {
      if (n.nodo == 0) {
        break;
      }
      if (n.nodo == nodo_b && n.funcion == funcion_b) {
        return &n;
      }
    }
    return nullptr;
  };
  const auto db_n = [](double e, uint32_t llamadas) {
    return 10.0 * std::log10(e / double(std::max<uint32_t>(llamadas, 1) * kMuestrasPlano) + 1e-14);
  };
  const auto nivel = [&db_n](const NodoMedido* n) { return n ? db_n(n->energia[0], n->llamadas) : -999.0; };
  const auto flo = [](const NodoMedido* n, uint32_t palabra) {
    return n != nullptr && palabra < n->n_palabras ? std::bit_cast<float>(n->palabras[palabra]) : -9999.0f;
  };
  std::string voces;
  uint32_t cadenas = 0;
  for (const NodoMedido& n : g_nodos_copia) {
    if (n.nodo == 0) {
      break;
    }
    if (n.funcion != 0x825E5E10u) {
      continue;
    }
    ++cadenas;
    double fuerte = -200.0;
    for (double e : n.energia) {
      fuerte = std::max(fuerte, db_n(e, n.llamadas));
    }
    if (fuerte < -50.0) {
      continue;
    }
    const uint32_t bloque = n.nodo - 0x168;
    const NodoMedido* tasa = buscar(0x825EBF30u, bloque);
    const NodoMedido* alto = buscar(0x825EFF48u, bloque + 0x30);
    const NodoMedido* bajo = buscar(0x825EC318u, bloque + 0x80);
    const NodoMedido* auxiliar = buscar(0x825E7758u, bloque + 0xD0);
    const NodoMedido* volumen = buscar(0x825F1790u, bloque + 0x130);
    const NodoMedido* principal = buscar(0x825E7758u, bloque + 0x260);
    voces += fmt::format(" | {:08X} n{} x{} e", n.nodo, n.llamadas, n.sin_salida);
    for (double e : n.energia) {
      voces += fmt::format("{:.1f},", db_n(e, n.llamadas));
    }
    voces += fmt::format(" s{:.1f} f{:.1f} v{:.1f} r{:.3f} a{:.1f}/{:.4f} b{:.1f}/{:.4f} g{:.4f} ea{:.4f} ep{:.4f}/{:.4f} p", nivel(tasa), nivel(bajo),
                         nivel(volumen), flo(tasa, 10), flo(alto, 10), flo(alto, 12), flo(bajo, 10), flo(bajo, 12), flo(volumen, 10), flo(auxiliar, 14),
                         flo(principal, 14), flo(principal, 16));
    for (uint32_t k : {10u, 12u, 14u, 16u, 18u, 54u, 55u, 56u, 57u, 58u, 59u}) {
      voces += fmt::format("{:.3f},", flo(&n, k));
    }
  }
  NFSMW_INFORME_DIFERIDO("[voces] {} cadenas, {} fuera{}", cadenas, fuera, voces);
  std::string linea;
  for (const NodoMedido& n : g_nodos_copia) {
    if (n.nodo == 0) {
      break;
    }
    if (n.funcion == 0x825EBF30u || n.funcion == 0x825EFF48u || n.funcion == 0x825EC318u || n.funcion == 0x825F1790u ||
        n.funcion == 0x825E5E10u || n.funcion == 0x825E7758u) {
      continue;  // the chains are already in [voces]
    }
    linea += fmt::format(" | {:08X} {:08X} c{} n{} x{}", n.funcion, n.nodo, n.canales, n.llamadas, n.sin_salida);
    for (double e : n.energia) {
      linea += fmt::format(" {:.1f}", db_n(e, n.llamadas));
    }
    if (ventana % 4 == 0) {
      linea += " w";
      for (uint32_t k = 0; k < n.n_palabras; ++k) {
        linea += fmt::format("{:08X},", n.palabras[k]);
      }
    }
  }
  NFSMW_INFORME_DIFERIDO("[nodos]{}", linea);
}

void NodoGrafo(PPCContext& ctx, uint8_t* base, void (*original)(PPCContext&, uint8_t*), uint32_t funcion) {
  if (!nfsmw::panel_audio::Activo() || !Valido(ctx.r3.u32) || !Valido(ctx.r4.u32)) {
    original(ctx, base);
    return;
  }
  const uint32_t nodo = ctx.r3.u32;
  const uint32_t estado = ctx.r4.u32;
  original(ctx, base);  // r4 does not survive; of ctx only the result is looked at, in r3
  const bool hay_salida = ctx.r3.u32 != 0;
  const uint32_t canales = funcion == 0x825ED350u ? uint32_t(kPlanos)
                           : funcion == 0x825CD660u ? Leer32(base, nodo + 68)
                           : (funcion == 0x825E64B0u || funcion == 0x825E6EB0u || funcion == 0x825E7758u) ? uint32_t(*Dir(base, nodo + 29))
                                                                                                         : uint32_t(*Dir(base, nodo + 30));
  // How many words are meaningful in each class, from what each one allocates.
  const uint32_t n_palabras = funcion == 0x825ED350u   ? 13
                              : funcion == 0x825E3230u ? 9
                              : funcion == 0x825EBF30u ? 12
                              : funcion == 0x825EFF48u ? 20
                              : funcion == 0x825EC318u ? 20
                              : funcion == 0x825E7758u ? 24
                              : funcion == 0x825E7ED0u ? 21
                              : funcion == 0x825E90A0u ? 22
                              : funcion == 0x825F0B10u ? 28
                              : funcion == 0x825F1790u ? 14
                              : funcion == 0x825E5E10u ? 60
                                                       : 36;
  const uint32_t indice = *Dir(base, estado + 28);
  const uint32_t datos = indice <= 1 ? Leer32(base, estado + 12 + indice * 4) : 0;
  const bool medible = hay_salida && canales >= 1 && canales <= kPlanos && PlanosValidos(datos, canales);
  std::array<double, kPlanos> energia{};
  for (size_t c = 0; medible && c < canales; ++c) {
    for (size_t i = 0; i < kMuestrasPlano; ++i) {
      const double v = double(LeerF32(base, datos + uint32_t(c * kMuestrasPlano + i) * 4));
      energia[c] += v * v;
    }
  }
  bool informar = false;
  uint32_t ventana = 0;
  uint32_t fuera = 0;
  const int64_t ahora = AhoraMs();
  std::unique_lock<std::mutex> copia(g_nodos_copia_cerrojo, std::defer_lock);
  {
    std::lock_guard<std::mutex> cerrojo(g_nodos_cerrojo);
    if (g_nodos_ms == 0) {
      g_nodos_ms = ahora;
    }
    NodoMedido* sitio = nullptr;
    for (NodoMedido& n : g_nodos) {
      if (n.nodo == nodo || n.nodo == 0) {
        sitio = &n;
        break;
      }
    }
    if (sitio == nullptr) {
      ++g_nodos_fuera;
    } else {
      if (sitio->nodo == nodo && sitio->funcion != funcion) {
        *sitio = NodoMedido{};  // the address was reused for another class within the window
      }
      sitio->nodo = nodo;
      sitio->funcion = funcion;
      sitio->canales = canales;
      if (medible) {
        ++sitio->llamadas;
        for (size_t c = 0; c < kPlanos; ++c) {
          sitio->energia[c] += energia[c];
        }
      } else {
        ++sitio->sin_salida;
      }
      sitio->n_palabras = n_palabras;  // the parameters, those of the end of the window
      for (uint32_t k = 0; k < n_palabras; ++k) {
        sitio->palabras[k] = Leer32(base, nodo + k * 4);
      }
    }
    if (ahora - g_nodos_ms >= 500) {
      g_nodos_ms = ahora;
      ventana = ++g_nodos_ventana;
      fuera = g_nodos_fuera;
      g_nodos_fuera = 0;
      if (copia.try_lock()) {  // if another thread is still writing the previous one, this window is not logged
        g_nodos_copia = g_nodos;
        informar = true;
      }
      g_nodos.fill(NodoMedido{});
    }
  }
  if (informar) {
    if (REXCVAR_GET(nfsmw_nativo_informes_diferidos)) {
      InformarNodos(ventana, fuera);
    }
    copia.unlock();
  }
}

/*
 * WHAT CUTS THE VOICE. Two traces, read only and with the panel on:
 * - sub_825D7148 is SNDAEMSI_updateplayer: r3 player, +0x18 playcontrol (0-2), +0x0C previous, +0x14 sampleselect,
 *   +0x08 handle, +0x04 sample group (+0 how many, 12-byte entries from +4). Each change is noted. If +0x18 is still
 *   1 with +0x08 at zero, the voice was deleted and the branch that makes it does not run again.
 * - sub_825E1C88, a block EA queues to an XMA object: r3 object, r4 block (+0 source, +4 samples, +8 flag). By
 *   object, every 0.5 s, how many blocks and samples; it shows whether EA stops delivering, or delivers and XMA
 *   gives nothing.
 */
struct EstadoVisto {
  uint32_t objeto = 0;
  uint32_t pedido = 0xFFFFFFFFu;
  uint32_t anterior = 0xFFFFFFFFu;
  uint32_t muestra = 0xFFFFFFFFu;
  uint32_t voz = 0xFFFFFFFFu;
};
std::mutex g_estados_cerrojo;
std::array<EstadoVisto, 512> g_estados;  // 256 filled up
struct BloquesObjeto {
  uint32_t objeto = 0;
  uint32_t bloques = 0;
  uint64_t muestras = 0;
  uint32_t origen = 0;
};
std::mutex g_bloques_cerrojo;
std::array<BloquesObjeto, 128> g_bloques;
int64_t g_bloques_ms = 0;

void EstadoGrafo(PPCContext& ctx, uint8_t* base) {
  if (!nfsmw::panel_audio::Activo() || !Valido(ctx.r3.u32)) {
    __imp__sub_825D7148(ctx, base);
    return;
  }
  const uint32_t objeto = ctx.r3.u32;
  __imp__sub_825D7148(ctx, base);
  const uint32_t pedido = Leer32(base, objeto + 0x18);
  const uint32_t anterior = *Dir(base, objeto + 0x0C);
  const uint32_t muestra = Leer32(base, objeto + 0x14);
  const uint32_t voz = Leer32(base, objeto + 0x08);
  bool cambio = false;
  {
    std::lock_guard<std::mutex> cerrojo(g_estados_cerrojo);
    for (EstadoVisto& e : g_estados) {
      if (e.objeto == objeto || e.objeto == 0) {
        cambio = e.pedido != pedido || e.anterior != anterior || e.muestra != muestra || e.voz != voz;
        e = EstadoVisto{objeto, pedido, anterior, muestra, voz};
        break;
      }
    }
  }
  if (cambio && REXCVAR_GET(nfsmw_nativo_informes_diferidos)) {
    // The chosen sample entry, to know which sample of which bank this player plays.
    uint32_t e0 = 0, e1 = 0, e2 = 0;
    const uint32_t grupo = Leer32(base, objeto + 0x04);
    if (Valido(grupo)) {
      const uint32_t cuantas = Leer32(base, grupo);
      if (cuantas != 0 && cuantas < 256) {
        const uint32_t sel = std::min(static_cast<uint32_t>(std::max(static_cast<int32_t>(muestra), 0)), cuantas - 1);
        const uint32_t entrada = grupo + 4 + sel * 12;
        e0 = Leer32(base, entrada);
        e1 = Leer32(base, entrada + 4);
        e2 = Leer32(base, entrada + 8);
      }
    }
    NFSMW_INFORME_DIFERIDO("[estado] {:08X} pedido {} anterior {} muestra {} voz {:08X} e{:08X},{:08X},{:08X}", objeto, pedido, anterior, muestra, voz, e0, e1, e2);
  }
}

/*
 * WHAT EACH SOUND IS MADE OF. sub_825EA6C0 reads the header into a sound record (r5 of sub_825EB0E8): +68 codec, +69
 * channels, +70 kind (0 in memory, 1 streamed, 2 mixed), +32 hz, +36 frames, +40 loop start (-1 = no loop), +44 and
 * +48 stream data. If a loud voice ends by itself at frames / hz with +40 = -1, the sample ends by design and what
 * is missing is whoever starts it again; if it loops and ends, the loop fails. Each new or changed record is noted.
 */
struct SonidoVisto {
  uint32_t registro = 0;
  uint32_t hz = 0;
  uint32_t tramas = 0;
  uint32_t repite = 0;
};
std::mutex g_sonidos_cerrojo;
std::array<SonidoVisto, 256> g_sonidos;

void SonidoVoz(uint8_t* base, uint32_t voz, uint32_t registro) {
  if (!nfsmw::panel_audio::Activo() || !Valido(registro)) {
    return;
  }
  const uint32_t hz = Leer32(base, registro + 32);
  const uint32_t tramas = Leer32(base, registro + 36);
  const uint32_t repite = Leer32(base, registro + 40);
  bool nuevo = false;
  {
    std::lock_guard<std::mutex> cerrojo(g_sonidos_cerrojo);
    for (SonidoVisto& s : g_sonidos) {
      if (s.registro == registro || s.registro == 0) {
        nuevo = s.hz != hz || s.tramas != tramas || s.repite != repite;
        s = SonidoVisto{registro, hz, tramas, repite};
        break;
      }
    }
  }
  if (nuevo && REXCVAR_GET(nfsmw_nativo_informes_diferidos)) {
    NFSMW_INFORME_DIFERIDO("[sonido] voz {:08X} registro {:08X} codec {} canales {} tipo {} hz {} tramas {} repite {} d44 {} d48 {} dur {:.2f}", voz, registro,
                           uint32_t(*Dir(base, registro + 68)), uint32_t(*Dir(base, registro + 69)), uint32_t(*Dir(base, registro + 70)), hz, tramas,
                           static_cast<int32_t>(repite), Leer32(base, registro + 44), Leer32(base, registro + 48), hz ? double(tramas) / double(hz) : 0.0);
  }
}

void BloqueXma(PPCContext& ctx, uint8_t* base) {
  if (!nfsmw::panel_audio::Activo() || !Valido(ctx.r3.u32) || !Valido(ctx.r4.u32)) {
    __imp__sub_825E1C88(ctx, base);
    return;
  }
  const uint32_t objeto = ctx.r3.u32;
  const uint32_t origen = Leer32(base, ctx.r4.u32);
  const uint32_t muestras = Leer32(base, ctx.r4.u32 + 4);
  std::array<BloquesObjeto, 128> copia_bloques;
  bool informar = false;
  const int64_t ahora = AhoraMs();
  {
    std::lock_guard<std::mutex> cerrojo(g_bloques_cerrojo);
    if (g_bloques_ms == 0) {
      g_bloques_ms = ahora;
    }
    for (BloquesObjeto& b : g_bloques) {
      if (b.objeto == objeto || b.objeto == 0) {
        b.objeto = objeto;
        ++b.bloques;
        b.muestras += muestras;
        b.origen = origen;
        break;
      }
    }
    if (ahora - g_bloques_ms >= 500) {
      copia_bloques = g_bloques;
      g_bloques.fill(BloquesObjeto{});
      g_bloques_ms = ahora;
      informar = true;
    }
  }
  __imp__sub_825E1C88(ctx, base);
  if (informar && REXCVAR_GET(nfsmw_nativo_informes_diferidos)) {
    std::string linea;
    for (const BloquesObjeto& b : copia_bloques) {
      if (b.objeto == 0) {
        break;
      }
      linea += fmt::format(" | {:08X} b{} m{} o{:08X}", b.objeto, b.bloques, b.muestras, b.origen);
    }
    NFSMW_INFORME_DIFERIDO("[bloques]{}", linea);
  }
}

void TramaXAudio(PPCContext& ctx, uint8_t* base) {
  static std::array<EnvioMedido, 48> copia;  // this thread only: 7 KB off the stack, with no allocation
  std::array<double, kPlanos> copia_trama{};
  uint32_t copia_llamadas = 0;
  bool informar = false;
  if (nfsmw::panel_audio::Activo() && Valido(ctx.r4.u32)) {
    const uint32_t datos = Leer32(base, ctx.r4.u32 + 0x14);
    if (PlanosValidos(datos, kPlanos)) {
      std::array<double, kPlanos> energia{};
      for (size_t c = 0; c < kPlanos; ++c) {
        for (size_t i = 0; i < kMuestrasPlano; ++i) {
          const double v = double(LeerF32(base, datos + uint32_t(c * kMuestrasPlano + i) * 4));
          energia[c] += v * v;
        }
      }
      const int64_t ahora = AhoraMs();
      std::lock_guard<std::mutex> cerrojo(g_xaudio_cerrojo);
      if (g_xaudio_ms == 0) {
        g_xaudio_ms = ahora;
      }
      for (size_t c = 0; c < kPlanos; ++c) {
        g_trama_energia[c] += energia[c];
      }
      ++g_trama_llamadas;
      if (ahora - g_xaudio_ms >= 500) {
        copia = g_envios;
        copia_trama = g_trama_energia;
        copia_llamadas = g_trama_llamadas;
        g_envios = {};  // voices that stop sounding take no room
        g_trama_energia = {};
        g_trama_llamadas = 0;
        g_xaudio_ms = ahora;
        informar = true;
      }
    }
  }
  __imp__sub_8285BEF0(ctx, base);
  if (informar) {
    InformarXAudio(copia, copia_trama, copia_llamadas);
  }
}

void Mezcla825DD288(PPCContext& ctx, uint8_t* base) {
  if (!nfsmw::panel_audio::Activo()) {
    __imp__sub_825DD288(ctx, base);
    return;
  }
  // sub_825DD288 copies the pointers to its stack and does not touch r3's; they are read before because r3 does not
  // survive the call.
  const size_t canales = std::min<size_t>(*Dir(base, 0x82A2B0C0u + 9), kCanalesPaquete);
  std::array<uint32_t, kCanalesPaquete> salidas{};
  for (size_t c = 0; c < canales; ++c) {
    salidas[c] = Leer32(base, ctx.r3.u32 + uint32_t(c) * 4);
  }
  const int32_t n = ctx.r4.s32;
  __imp__sub_825DD288(ctx, base);
  MedirPaquete(base, salidas, canales, n);
}

// r3 mixer + 68, f1 how far it goes over, in its own units. Not expelling changes nothing else: the check only reads.
void ExpulsionEa(PPCContext& ctx, uint8_t* base) {
  static std::atomic<uint64_t> veces{0};
  static std::atomic<int64_t> ultima_ms{0};
  const uint64_t n = veces.fetch_add(1, std::memory_order_relaxed) + 1;
  const bool expulsa = REXCVAR_GET(nfsmw_audio_ea_expulsa);
  const int64_t ahora = AhoraMs();
  if (ahora - ultima_ms.load(std::memory_order_relaxed) >= 1000) {
    ultima_ms.store(ahora, std::memory_order_relaxed);
    NFSMW_INFORME_DIFERIDO("[presupuesto] EA {} voces: {} veces hasta ahora, esta vez se pasa {:.0f}", expulsa ? "expulsa" : "habria expulsado", n, ctx.f1.f64);
  }
  if (expulsa) {
    __imp__sub_82601980(ctx, base);
  }
}

void Suma825FDFB0(PPCContext& ctx, uint8_t* base) {
  if (nfsmw::panel_audio::Activo()) {
    Medir(base, ctx.r3.s32, ctx.r5.u32, ctx.r6.u32, ctx.f1.f64);
  }
  const int32_t modo = REXCVAR_GET(nfsmw_audio_suma_nativa);
  if (modo != 1 && modo != 2) {
    __imp__sub_825FDFB0(ctx, base);
    return;
  }
  const int32_t n = ctx.r3.s32;
  g_llamadas.fetch_add(1, std::memory_order_relaxed);
  g_muestras.fetch_add(uint64_t(std::max(n, 0)), std::memory_order_relaxed);
  Informar(modo);
  if (modo == 2) {
    Validar(ctx, base);
    return;
  }
  ctx.fpscr.disableFlushMode();
  Nativo(base, n, ctx.r5.u32, ctx.r6.u32, ctx.f1.f64);
}

}  // namespace nfsmw::audio_suma

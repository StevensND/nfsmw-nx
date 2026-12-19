// nfsmw - measurement probe for the engine sound (Ginsu): the acceleration sound that is slow to come back
// after braking
//
// On the console, in one particular corner, after braking hard and accelerating again, the engine's acceleration
// sound takes about 2.5 s to come back; the deceleration sound does play. It happens on both laps in the same
// corner and coincides with a zone load. This probe only measures: each hook calls the original function without
// touching its registers and then reads guest memory. It does not change the audio.
//
// How the engine sounds, as seen in the PowerPC of the recompiled code:
//  - Each .gin (signature "Gnsu2", checked byte by byte in sub_8220A3A0) is entirely in RAM: sub_821F6800 looks
//    it up by name in the resource table at 0x82A31370 (104-byte entries) and returns a pointer. Synthesis
//    does not read the disc.
//  - Each .gin has a 68-byte synthesizer (vtable 0x82072490) with two buffers of rate x 0.011 samples
//    (11 ms) in a 2620-byte workspace (sub_8220B110). It registers with the game's sound engine as a
//    user stream with the callback sub_8220ABF8 (sub_825D9768) and starts its voice with priority 101
//    (sub_8220B378 -> sub_825D98B0).
//  - When the voice consumes a buffer, the audio server thread (sub_825ED350, per packet) drains the queue
//    sub_825DA1E0, which calls sub_8220ABF8(r3 = buffer, r4 = synthesizer) -> sub_8220AC08 through a pointer.
//    That function refills the buffer by decoding the .gin from RAM (sub_8220AB10 and sub_8220A138, 32-sample
//    blocks) and queues it again (sub_825D9C58).
//  - If the voice asks for more samples than are queued, sub_825FDC38 gives it nothing for that packet: with
//    no consumption there is no callback, and with no callback there is no new buffer.
//  - Per frame, CARSFX_DualGinsuEng (vtable 0x82072498) runs sub_821F69E0 and, through its method +64,
//    sub_821F74B0: Ac voice volume = (gain [ctl+60] x DMX) >> 23 and Dc voice volume = ([ctl+64] x DMX) >> 23,
//    from 0 to 127; and it sets the rpm of both synthesizers (sub_8220B558). ctl = [this+64] is the controller
//    computed by sub_821CF0D8 -> sub_821CF770: rpm at +184, rpm delta per update at +172 and its moving average
//    at +144, mix weights at +208 and +212, and the AEMS, Ac and Dc gains at +56, +60 and +64.
//
// Hooks. All three are only called through pointers: the indirect call table in nfsmw_init.cpp sees the hook
// even though tools/llamadas_directas.py has put __imp__ on the direct calls (the patch checks this).
//  - sub_8220ABF8, on the audio server thread: per synthesizer it counts buffers, samples, silent buffers, the
//    peak of the last buffer, the time of the last one and gaps longer than 50 ms. Atomics only; it does not log.
//  - sub_821F74B0 (dual engine) and sub_821F7118 (single engine), on the thread that updates the car sound:
//    they read the state, watch for gaps and write the log. [motor] lines:
//      SIN MUESTRAS  a voice has gone over 50 ms without refilling a buffer while other voices keep refilling;
//      VUELVE        the voice refills again, with the exact duration of the gap;
//      Ac apagado    a stretch of 300 ms or more with the Ac voice below a quarter of the Dc, with a trace every
//                    100 ms starting 1 s before (to compare the bad corner with the good braking events);
//      la actualizacion no corrio   more than 100 ms between two engine updates;
//      resumen       every 10 s.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include "nfsmw_informe_diferido.h"  // deferred reports

#include "nfsmw_audio_nativo.h"
#include "nfsmw_panel_audio.h"  // on-screen audio panel

REXCVAR_DEFINE_BOOL(nfsmw_panel_audio, false, "Audio",
                    "Panel de audio en pantalla: rpm del motor, volumen y ganancia de las capas de aceleracion y "
                    "deceleracion con su grafica, los cortes de la aceleracion y, en Switch, las tramas que le faltan "
                    "a audout. Solo mira: no cambia el audio. Con el panel abierto se dibuja el menu en cada "
                    "fotograma; apagarlo al terminar");

REXCVAR_DEFINE_BOOL(nfsmw_audio_sonda_motor, true, "NFSMW",
                    "Sonda de medida del sonido del motor (Ginsu): buferes que rellena cada sintetizador, volumenes, "
                    "rpm y estado de las voces; anota en el log los huecos de mas de 50 ms y los tramos con la "
                    "aceleracion apagada. Solo mide: no cambia el audio");
REXCVAR_DEFINE_BOOL(nfsmw_audio_sonda_motor_traza, false, "NFSMW",
                    "Pruebas (30/09): con la sonda del motor, escribe en el log cada muestra de 100 ms del motor doble "
                    "(volumen de las voces de aceleracion y deceleracion, rpm, media del cambio de rpm, pesos, "
                    "ganancias y DMX), para ver que baja en un tramo en que el motor pierde fuerza. Solo mide; son "
                    "unas 20 lineas por segundo: no usarlo en la consola");
REXCVAR_DEFINE_BOOL(nfsmw_audio_sonda_motor_continua, true, "NFSMW",
                    "Pruebas (02/10, build 209): con la sonda del motor, guarda cada 250 ms el estado de cada motor "
                    "Sonda de medida del sonido del motor (Ginsu): buferes que rellena cada sintetizador, volumenes, "
                    "rpm y estado de las voces; anota en el log los huecos de mas de 50 ms y los tramos con la "
                    "aceleracion apagada. Solo mide: no cambia el audio");

namespace nfsmw::audio_motor_sonda {
namespace {

using nfsmw::audio_nativo::Dir;
using nfsmw::audio_nativo::Leer16;
using nfsmw::audio_nativo::Leer32;
using nfsmw::audio_nativo::LeerFloat;

// The game's sound engine (sub_825D9768, sub_825D9C58, sub_825DD8B0, sub_825FBC68, sub_825FDC38).
constexpr uint32_t kTablaFlujos = 0x82A2AD38 + 772;  // pointers to the user streams, by index
constexpr uint32_t kSnd = 0x82A2B1D0;  // +14 number of streams (byte), +48 number of voices (16 bits), +136 voices
constexpr uint32_t kTamVoz = 132;  // voice: +0 handle, +4 first physical voice, +56 volume, +105 in use,
                                       // +128 tono

constexpr int64_t kHuecoNs = 50'000'000;  // 50 ms without refilling a buffer...
constexpr uint64_t kOtrosMinimos = 3;  // ...while other voices refill at least 3
constexpr int64_t kActualizacionParadaNs = 100'000'000;
constexpr int64_t kResumenNs = 10'000'000'000;
constexpr int64_t kTrazaCadaNs = 100'000'000;  // one trace sample every 100 ms
constexpr int64_t kContinuaCadaNs = 250'000'000;       // nfsmw_audio_sonda_motor_continua: cada 250 ms
constexpr size_t kTraza = 64;                          // 6.4 s of trace
constexpr int64_t kTrazaAntesNs = 1'000'000'000;  // the trace of a stretch starts 1 s before
constexpr int64_t kApagadoMinimoNs = 300'000'000;  // stretches with the Ac voice off that get logged
constexpr int64_t kApagadoLargoNs = 4'000'000'000;     // a warning while it runs, if it does not return
constexpr int64_t kOlvidarNs = 60'000'000'000;  // an inactive synthesizer or engine is forgotten
constexpr int32_t kPicoMudo = 16;  // silent buffer: peak below 16 out of 32767
constexpr uint32_t kMaxMuestras = 552;  // buffer limit (sub_8220B0E0)

int64_t AhoraNs() {
  using namespace std::chrono;
  return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

// Guest pointers that can be followed (heap or image objects, non-null).
bool Valido(uint32_t dir) {
  return dir >= 0x10000 && dir < 0xF0000000u;
}

size_t IdHilo() {
  thread_local const size_t id = std::hash<std::thread::id>{}(std::this_thread::get_id());
  return id;
}

// What the server thread records on each synthesizer callback. Atomics only: it is read by the thread that
// updates the car sound.
struct Sintetizador {
  std::atomic<uint32_t> direccion{0};
  std::atomic<int64_t> ultima_ns{0};
  std::atomic<uint64_t> secuencia{0};  // value of g_secuencia at its last buffer
  std::atomic<uint64_t> buferes{0};
  std::atomic<uint64_t> muestras{0};
  std::atomic<uint64_t> mudos{0};
  std::atomic<int32_t> pico{0};  // of the last buffer
  std::atomic<int64_t> hueco_max_ns{0};
  // The last gap longer than 50 ms, measured when the voice refills again.
  std::atomic<uint64_t> huecos{0};
  std::atomic<int64_t> hueco_ns{0};
  std::atomic<uint64_t> hueco_otros{0};  // buffers from other voices during the gap
};

std::array<Sintetizador, 16> g_sint;
std::atomic<uint64_t> g_secuencia{0};
std::atomic<size_t> g_hilo_retrollamadas{0};

Sintetizador* Buscar(uint32_t s, bool crear) {
  if (!Valido(s)) {
    return nullptr;
  }
  for (Sintetizador& e : g_sint) {
    if (e.direccion.load(std::memory_order_acquire) == s) {
      return &e;
    }
  }
  if (!crear) {
    return nullptr;
  }
  for (Sintetizador& e : g_sint) {
    uint32_t libre = 0;
    if (e.direccion.compare_exchange_strong(libre, s, std::memory_order_acq_rel)) {
      return &e;
    }
  }
  return nullptr;  // table full: that synthesizer is not measured
}

// Audio server thread, after the original callback has refilled the buffer.
void AlRellenar(uint8_t* base, uint32_t bufer, uint32_t s) {
  Sintetizador* e = Buscar(s, true);
  if (e == nullptr) {
    return;
  }
  size_t sin_hilo = 0;
  g_hilo_retrollamadas.compare_exchange_strong(sin_hilo, IdHilo());
  const int64_t ahora = AhoraNs();
  const uint64_t secuencia = g_secuencia.fetch_add(1) + 1;
  const int64_t antes = e->ultima_ns.exchange(ahora);
  const uint64_t secuencia_antes = e->secuencia.exchange(secuencia);
  if (antes != 0) {
    const int64_t hueco = ahora - antes;
    if (hueco > e->hueco_max_ns.load(std::memory_order_relaxed)) {
      e->hueco_max_ns.store(hueco, std::memory_order_relaxed);
    }
    if (hueco > kHuecoNs) {
      e->hueco_ns.store(hueco);
      e->hueco_otros.store(secuencia - secuencia_antes - 1);
      e->huecos.fetch_add(1);
    }
  }
  // Peak of the freshly refilled buffer: [s+20] 16-bit big-endian samples.
  const uint32_t n = Leer32(base, s + 20);
  int32_t pico = 0;
  if (n > 0 && n <= kMaxMuestras && Valido(bufer)) {
    const uint8_t* p = Dir(base, bufer);
    for (uint32_t i = 0; i < n; ++i) {
      const int16_t v = static_cast<int16_t>(static_cast<uint16_t>((p[2 * i] << 8) | p[2 * i + 1]));
      pico = std::max<int32_t>(pico, std::abs(static_cast<int32_t>(v)));
    }
  }
  e->pico.store(pico, std::memory_order_relaxed);
  e->buferes.fetch_add(1, std::memory_order_relaxed);
  e->muestras.fetch_add(n, std::memory_order_relaxed);
  if (pico < kPicoMudo) {
    e->mudos.fetch_add(1, std::memory_order_relaxed);
  }
}

// One engine voice (slot 0 = Ac, slot 1 = Dc), read from the engine object, its synthesizer, its user
// stream and the sound engine voice.
struct Voz {
  uint32_t sint = 0;
  uint32_t manejador = 0;    // [this+104] o [this+128]
  int32_t volumen = 0;       // [this+136] o [this+140], 0..127
  bool valida = false;  // the same check as sub_825DD8B0
  int32_t tono = 0;          // [voz+128]
  float volumen_snd = -1.0f; // [voz fisica+56] (inferido de sub_825D93D0)
  uint32_t tasa = 0;  // [s+36]; 0 = the synthesizer has the voice stopped (sub_8220B6A0)
  uint32_t n = 0;  // [s+20], samples per buffer
  uint32_t pos = 0;  // [s+44], read pointer in the .gin
  uint32_t total = 0;  // [[s+40]+20], samples of the .gin
  int32_t actual = 0;        // [s+48]
  int32_t destino = 0;  // [s+52], set by sub_8220B558 from the rpm
  int32_t pasos = 0;         // [s+56]
  int32_t flujo = -1;        // [s+28]
  uint32_t voz_flujo = 0;    // [flujo+0]
  int32_t en_cola = 0;       // [flujo+72], muestras encoladas
  int32_t arrastre = 0;      // [flujo+76]
  int32_t buferes_cola = 0;  // [flujo+52]
};

struct Estado {
  bool doble = false;
  uint32_t listo = 0;   // [this+76]
  uint32_t activo = 0;  // [this+8]
  int32_t dmx = 0;      // [[this+16]+4] & 0x7FFF
  uint32_t ctl = 0;     // [this+64]
  float rpm = 0.0f, delta = 0.0f, delta_media = 0.0f, peso_a = 0.0f, peso_b = 0.0f;
  int32_t g_aems = 0, g_ac = 0, g_dc = 0;
  // What sub_821CF770 uses for the gains (nfsmw_audio_sonda_motor_traza). Ac = data[116] x B x factor and Dc =
  // data[92] x C x factor, with factor = [[ctl+40]+208] x constant; C = lerp(data[72], data[128], weight) x
  // curve(rpm) x (1 - f10). Data = [[ctl+24]+216], those of the car's audio.
  float a192 = 0.0f, b196 = 0.0f, c200 = 0.0f;
  int32_t d204 = 0, factor208 = 0;
  // The player's engine is weak with the throttle held: sub_821CFDE0 multiplies the AEMS, Ac and Dc gains by
  // [[ctl+40]+264] after computing them. And the parameter the AEMS object receives ([this+40]+20, from -32767 to 0).
  // Measures only.
  float factor264 = 0.0f;
  int32_t aems_p20 = 0;  // NOTE: the one the PREVIOUS update left (sub_821F69E0 writes it after Ginsu)
  int32_t dmx0 = 0;      // the DMX AEMS uses: ([this+16]+0 >> 16) & 0x7FFF (Ginsu's is [this+16]+4)
  int32_t dat68 = 0, dat92 = 0, dat116 = 0, dat132 = 0;
  // sub_821CED70 builds the curve from data[96] (idle), data[76] (cut-off), data[88] and data[80] (fractions).
  int32_t dat76 = 0, dat96 = 0;
  float dat80 = 0.0f, dat88 = 0.0f;
  float dat72 = 0.0f, dat100 = 0.0f, dat120 = 0.0f, dat128 = 0.0f;
  // From sub_821CF770: B_obj = lerp(P, lerp(data[124], data[144], peso_a), T), with T = clamp(q / 35, 0, 1) and q =
  // [[ctl+40]+292]; Ac = data[116] x B x factor.
  float dat124 = 0.0f, dat144 = 0.0f, q292 = 0.0f;
  // The rpm curve of ctl+68 ({points, count}, x/y pairs in floating point) that sub_823C59A8 evaluates: it gives 0,
  // and with it C and the deceleration voice.
  uint32_t curva_puntos = 0;
  int32_t curva_n = 0;
  std::array<float, 12> curva{};
  std::array<Voz, 2> voz{};
};

Voz LeerVoz(uint8_t* base, uint32_t s, uint32_t manejador, int32_t volumen) {
  Voz v;
  v.sint = s;
  v.manejador = manejador;
  v.volumen = volumen;
  if (static_cast<int32_t>(manejador) >= 0) {
    const uint32_t indice = manejador & 0xFF;
    const uint32_t cuantas = Leer16(base, kSnd + 48);
    const uint32_t tabla = Leer32(base, kSnd + 136);
    if (indice < cuantas && Valido(tabla)) {
      const uint32_t voz = tabla + indice * kTamVoz;
      v.valida = *Dir(base, voz + 105) != 0 && Leer32(base, voz) == manejador;
      v.tono = static_cast<int16_t>(Leer16(base, voz + 128));
      const uint32_t fisica = Leer16(base, voz + 4);
      if (fisica < cuantas) {
        v.volumen_snd = LeerFloat(base, tabla + fisica * kTamVoz + 56);
      }
    }
  }
  if (!Valido(s)) {
    return v;
  }
  v.tasa = Leer32(base, s + 36);
  v.n = Leer32(base, s + 20);
  v.pos = Leer32(base, s + 44);
  v.actual = static_cast<int32_t>(Leer32(base, s + 48));
  v.destino = static_cast<int32_t>(Leer32(base, s + 52));
  v.pasos = static_cast<int32_t>(Leer32(base, s + 56));
  const uint32_t datos = Leer32(base, s + 40);
  if (Valido(datos)) {
    v.total = Leer32(base, datos + 20);
  }
  v.flujo = static_cast<int32_t>(Leer32(base, s + 28));
  if (v.flujo >= 0 && v.flujo < static_cast<int32_t>(*Dir(base, kSnd + 14))) {
    const uint32_t f = Leer32(base, kTablaFlujos + static_cast<uint32_t>(v.flujo) * 4);
    if (Valido(f)) {
      v.voz_flujo = Leer32(base, f + 0);
      v.en_cola = static_cast<int32_t>(Leer32(base, f + 72));
      v.arrastre = static_cast<int32_t>(Leer32(base, f + 76));
      v.buferes_cola = static_cast<int16_t>(Leer16(base, f + 52));
    }
  }
  return v;
}

Estado LeerEstado(uint8_t* base, uint32_t objeto, bool doble) {
  Estado e;
  e.doble = doble;
  e.listo = *Dir(base, objeto + 76);
  e.activo = *Dir(base, objeto + 8);
  const uint32_t entradas = Leer32(base, objeto + 16);
  if (Valido(entradas)) {
    e.dmx = static_cast<int32_t>(Leer32(base, entradas + 4) & 0x7FFF);
    e.dmx0 = static_cast<int32_t>((Leer32(base, entradas) >> 16) & 0x7FFF);  // 10/10 (A2)
  }
  e.ctl = Leer32(base, objeto + 64);
  if (const uint32_t aems = Leer32(base, objeto + 40); Valido(aems)) {  // 10/10 (A2)
    e.aems_p20 = static_cast<int32_t>(Leer32(base, aems + 20));
  }
  if (Valido(e.ctl)) {
    e.rpm = LeerFloat(base, e.ctl + 184);
    e.delta = LeerFloat(base, e.ctl + 172);
    e.delta_media = LeerFloat(base, e.ctl + 144);
    e.peso_a = LeerFloat(base, e.ctl + 208);
    e.peso_b = LeerFloat(base, e.ctl + 212);
    e.g_aems = static_cast<int32_t>(Leer32(base, e.ctl + 56));
    e.g_ac = static_cast<int32_t>(Leer32(base, e.ctl + 60));
    e.g_dc = static_cast<int32_t>(Leer32(base, e.ctl + 64));
    e.a192 = LeerFloat(base, e.ctl + 192);
    e.b196 = LeerFloat(base, e.ctl + 196);
    e.c200 = LeerFloat(base, e.ctl + 200);
    e.d204 = static_cast<int32_t>(Leer32(base, e.ctl + 204));
    const uint32_t o40 = Leer32(base, e.ctl + 40);
    if (Valido(o40)) {
      e.factor208 = static_cast<int32_t>(Leer32(base, o40 + 208));
      e.factor264 = LeerFloat(base, o40 + 264);  // 10/10 (A2)
      e.q292 = LeerFloat(base, o40 + 292);       // 29/10: q de sub_821C9EF0 (T = q / 35)
    }
    e.curva_puntos = Leer32(base, e.ctl + 68);
    e.curva_n = static_cast<int32_t>(Leer32(base, e.ctl + 72));
    if (Valido(e.curva_puntos)) {
      for (int k = 0; k < 12 && k < 2 * std::max(e.curva_n, 0); ++k) {
        e.curva[k] = LeerFloat(base, e.curva_puntos + 4 * k);
      }
    }
    const uint32_t o24 = Leer32(base, e.ctl + 24);
    const uint32_t datos = Valido(o24) ? Leer32(base, o24 + 216) : 0;
    if (Valido(datos)) {
      e.dat68 = static_cast<int32_t>(Leer32(base, datos + 68));
      e.dat72 = LeerFloat(base, datos + 72);
      e.dat92 = static_cast<int32_t>(Leer32(base, datos + 92));
      e.dat100 = LeerFloat(base, datos + 100);
      e.dat116 = static_cast<int32_t>(Leer32(base, datos + 116));
      e.dat120 = LeerFloat(base, datos + 120);
      e.dat124 = LeerFloat(base, datos + 124);  // B at peso_a 0 and 1 (with T = 1)
      e.dat144 = LeerFloat(base, datos + 144);
      e.dat128 = LeerFloat(base, datos + 128);
      e.dat132 = static_cast<int32_t>(Leer32(base, datos + 132));
      e.dat76 = static_cast<int32_t>(Leer32(base, datos + 76));
      e.dat96 = static_cast<int32_t>(Leer32(base, datos + 96));
      e.dat80 = LeerFloat(base, datos + 80);
      e.dat88 = LeerFloat(base, datos + 88);
    }
  }
  e.voz[0] = LeerVoz(base, Leer32(base, objeto + 88), Leer32(base, objeto + 104),
                     static_cast<int32_t>(Leer32(base, objeto + 136)));
  if (doble) {
    e.voz[1] = LeerVoz(base, Leer32(base, objeto + 112), Leer32(base, objeto + 128),
                       static_cast<int32_t>(Leer32(base, objeto + 140)));
  }
  return e;
}

std::string TextoVoz(const char* nombre, const Voz& v, int64_t ahora) {
  std::string rellenos = "sin retrollamadas vistas";
  if (const Sintetizador* s = Buscar(v.sint, false)) {
    const int64_t ultima = s->ultima_ns.load();
    rellenos = fmt::format("{} buferes, ultimo hace {:.1f} ms con pico {}", s->buferes.load(),
                           ultima != 0 ? double(ahora - ultima) / 1e6 : -1.0, s->pico.load());
  }
  return fmt::format("{}: vol {} (SND {:.3f}), sint 0x{:08X} {} (tasa {} Hz, {} muestras por bufer), {}; "
                     ".gin pos {} de {}, actual {} destino {} pasos {}; voz 0x{:08X} {} tono {}; flujo {} "
                     "(voz 0x{:08X}) con {} muestras en cola + {} y {} buferes",
                     nombre, v.volumen, v.volumen_snd, v.sint, v.tasa != 0 ? "arrancado" : "PARADO", v.tasa, v.n,
                     rellenos, v.pos, v.total, v.actual, v.destino, v.pasos, v.manejador,
                     v.valida ? "valida" : "NO VALIDA", v.tono, v.flujo, v.voz_flujo, v.en_cola, v.arrastre,
                     v.buferes_cola);
}

std::string TextoEstado(const Estado& e, int64_t ahora) {
  std::string t = fmt::format("DMX {}, listo {}, activo {}; ctl 0x{:08X}: rpm {:.0f}, delta {:.1f} (media {:.1f}), "
                              "pesos {:.2f}/{:.2f}, ganancias AEMS {} Ac {} Dc {}; ",
                              e.dmx, e.listo, e.activo, e.ctl, e.rpm, e.delta, e.delta_media, e.peso_a, e.peso_b,
                              e.g_aems, e.g_ac, e.g_dc);
  t += TextoVoz("Ac (ranura 0)", e.voz[0], ahora);
  if (e.doble) {
    t += "; ";
    t += TextoVoz("Dc (ranura 1)", e.voz[1], ahora);
  }
  return t;
}

struct Muestra {
  int64_t ns = 0;
  int32_t vol_ac = 0, vol_dc = 0;
  float rpm = 0.0f, delta_media = 0.0f;
  int32_t g_ac = 0, g_dc = 0;
  uint64_t buferes_ac = 0, buferes_dc = 0;
};

// State of one engine (normally the player's car). Only the thread that updates it touches it, under g_cerrojo.
struct Motor {
  uint32_t objeto = 0;
  bool doble = false;
  bool presentado = false;
  int64_t visto_ns = 0;
  int64_t ultima_ns = 0;
  uint64_t actualizaciones = 0;
  int64_t hueco_max_ns = 0;
  bool en_mismo_hilo = false;
  std::array<uint32_t, 2> sint{};  // Ac and Dc synthesizers from the last update
  std::array<bool, 2> en_hueco{};
  std::array<uint64_t, 2> huecos_vistos{};
  // Counters of each synthesizer at the previous summary (reset if the synthesizer changes).
  std::array<uint32_t, 2> sint_antes{};
  std::array<uint64_t, 2> buferes_antes{}, muestras_antes{}, mudos_antes{}, huecos_antes{};
  uint64_t paradas_servidor = 0;  // gaps in which the other voices did not refill either
  bool apagado = false;
  bool apagado_avisado = false;
  int64_t apagado_desde_ns = 0;
  float rpm_al_apagar = 0.0f;
  int32_t vol_dc_max = 0;
  std::array<Muestra, kTraza> traza{};
  size_t traza_n = 0;
  int64_t traza_ultima_ns = 0;
  std::string continua;  // nfsmw_audio_sonda_motor_continua: 250 ms samples since the last summary
  int64_t continua_ultima_ns = 0;
};

std::mutex g_cerrojo;
std::array<Motor, 8> g_motores;
int64_t g_resumen_desde_ns = 0;

Motor* MotorDe(uint32_t objeto, bool doble, int64_t ahora) {
  Motor* libre = nullptr;
  for (Motor& m : g_motores) {
    if (m.objeto == objeto) {
      return &m;
    }
    if (libre == nullptr && (m.objeto == 0 || ahora - m.visto_ns > kOlvidarNs)) {
      libre = &m;
    }
  }
  if (libre != nullptr) {
    *libre = Motor{};
    libre->objeto = objeto;
    libre->doble = doble;
  }
  return libre;
}

std::string TextoTraza(const Motor& m, int64_t desde_ns) {
  std::string t;
  const size_t n = std::min(m.traza_n, kTraza);
  for (size_t i = m.traza_n - n; i < m.traza_n; ++i) {
    const Muestra& mu = m.traza[i % kTraza];
    if (mu.ns < desde_ns) {
      continue;
    }
    t += fmt::format("{}{}:{}/{} {:.0f} {:.1f} {}/{} {}/{}", t.empty() ? "" : " | ",
                     (mu.ns - m.apagado_desde_ns) / 1'000'000, mu.vol_ac, mu.vol_dc, mu.rpm, mu.delta_media, mu.g_ac,
                     mu.g_dc, mu.buferes_ac, mu.buferes_dc);
  }
  return t;
}

// One line per engine seen in the last 10 s, with what each synthesizer refilled in that time.
void Resumir(Motor& m, int64_t periodo_ns) {
  std::string texto;
  const int ranuras = m.doble ? 2 : 1;
  for (int k = 0; k < ranuras; ++k) {
    if (m.sint[k] != m.sint_antes[k]) {
      m.sint_antes[k] = m.sint[k];
      m.buferes_antes[k] = m.muestras_antes[k] = m.mudos_antes[k] = m.huecos_antes[k] = 0;
    }
    Sintetizador* s = Buscar(m.sint[k], false);
    if (s == nullptr) {
      texto += fmt::format("; {}: sin retrollamadas vistas", k == 0 ? "Ac" : "Dc");
      continue;
    }
    const uint64_t buferes = s->buferes.load();
    const uint64_t muestras = s->muestras.load();
    const uint64_t mudos = s->mudos.load();
    const uint64_t huecos = s->huecos.load();
    texto += fmt::format("; {} (sint 0x{:08X}): {} buferes, {} muestras, {} mudos, hueco maximo {:.1f} ms, {} huecos "
                         "de mas de 50 ms",
                         k == 0 ? "Ac" : "Dc", m.sint[k], buferes - m.buferes_antes[k], muestras - m.muestras_antes[k],
                         mudos - m.mudos_antes[k], double(s->hueco_max_ns.exchange(0)) / 1e6,
                         huecos - m.huecos_antes[k]);
    m.buferes_antes[k] = buferes;
    m.muestras_antes[k] = muestras;
    m.mudos_antes[k] = mudos;
    m.huecos_antes[k] = huecos;
  }
  NFSMW_INFORME_DIFERIDO("[motor] resumen de {:.1f} s: motor 0x{:08X} ({}) {} actualizaciones, hueco maximo {:.1f} ms, {}en el "
              "hilo de las retrollamadas, {} huecos con todas las voces paradas{}",
              double(periodo_ns) / 1e9, m.objeto, m.doble ? "doble" : "simple", m.actualizaciones,
              double(m.hueco_max_ns) / 1e6, m.en_mismo_hilo ? "" : "no ", m.paradas_servidor, texto);
  if (!m.continua.empty()) {
    NFSMW_INFORME_DIFERIDO("[motor] continua 0x{:08X}, cada 250 ms (s desde el resumen anterior:vol Ac/Dc rpm media "
                           "peso ganancia Ac; 10/10: ganancia AEMS, factor264, factor208, DMX de Ginsu, DMX0 de AEMS, parametro AEMS+20 "
                           "de la actualizacion anterior): {}",
                           m.objeto, m.continua);
    m.continua.clear();
  }
  m.actualizaciones = 0;
  m.hueco_max_ns = 0;
}

// Copies for the audio panel (nfsmw_panel_audio.h), one for each double engine (the player and the rivals). Following
// one engine only and changing it for the one with most DMX at the moment jumped to a near rival's and lost the cuts
// and the history. So each engine has its Foto, and the one with the highest mean DMX (about 4 s) is shown, with a
// margin so it does not go back and forth. Only with nfsmw::panel_audio::g_cerrojo held.
std::array<nfsmw::panel_audio::Foto, 4> g_panel_motores;
size_t g_panel_mostrado = 0;

void PublicarPanel(const Motor& m, const Estado& e, bool apagado, int64_t ahora) {
  using namespace nfsmw::panel_audio;
  std::lock_guard<std::mutex> cerrojo(nfsmw::panel_audio::g_cerrojo);
  size_t i = 0;
  while (i < g_panel_motores.size() && g_panel_motores[i].objeto != m.objeto) {
    ++i;
  }
  // An address another engine reuses (2 s without an update) starts from zero, and if the slot on show is replaced
  // the choice is made again with the hysteresis.
  const bool reutilizada = i < g_panel_motores.size() && ahora - g_panel_motores[i].actualizado_ns > 2'000'000'000;
  if (i == g_panel_motores.size() || reutilizada) {
    if (!reutilizada) {
      // A free slot, or the one that has gone longest without an update.
      i = 0;
      for (size_t j = 1; j < g_panel_motores.size(); ++j) {
        if (g_panel_motores[j].actualizado_ns < g_panel_motores[i].actualizado_ns) {
          i = j;
        }
      }
    }
    if (i == g_panel_mostrado) {
      g_panel_mostrado = g_panel_motores.size();
    }
    g_panel_motores[i] = Foto{};
    g_panel_motores[i].objeto = m.objeto;
    g_panel_motores[i].dmx_media = float(e.dmx);
  }
  Foto& f = g_panel_motores[i];
  f.dmx_media += (float(e.dmx) - f.dmx_media) * 0.01f;
  f.actualizado_ns = ahora;
  ++f.actualizaciones;
  f.rpm = e.rpm;
  f.delta = e.delta;
  f.delta_media = e.delta_media;
  f.peso_a = e.peso_a;
  f.dmx = e.dmx;
  f.g_aems = e.g_aems;
  f.g_ac = e.g_ac;
  f.g_dc = e.g_dc;
  f.vol_ac = e.voz[0].volumen;
  f.vol_dc = e.voz[1].volumen;
  f.b = e.b196;
  f.q = e.q292;
  f.datos124 = e.dat124;
  f.datos144 = e.dat144;
  f.aems_param = e.aems_p20;
  // Jumps of the delta as it is, and taken to 1/30 s with the real time (see Foto).
  if (f.anterior_ns != 0 && e.dat120 > 0.0f) {
    const double dt = double(ahora - f.anterior_ns) / 1e9;
    if (dt > 0.005 && dt < 0.2) {
      const float norm = float(double(e.delta) * (1.0 / 30.0) / dt);
      f.normalizados[f.normalizados_n % 4] = norm;
      ++f.normalizados_n;
      float media = 0.0f;
      const uint32_t k = std::min<uint32_t>(f.normalizados_n, 4);
      for (uint32_t i = 0; i < k; ++i) media += f.normalizados[i];
      media /= float(k);
      const double peso_norm = std::clamp(std::fabs(media + 10.0f) / e.dat120, 0.0f, 1.0f);
      f.s_d += e.delta; f.s_d2 += double(e.delta) * e.delta;
      f.s_n += norm; f.s_n2 += double(norm) * norm;
      f.s_p += e.peso_a; f.s_p2 += double(e.peso_a) * e.peso_a;
      f.s_q += peso_norm; f.s_q2 += peso_norm * peso_norm;
      f.s_t += dt * 1000.0; f.s_t2 += dt * dt * 1e6;
      f.s_salto += std::abs(e.voz[0].volumen - f.vol_ac_anterior);
      ++f.s_cuenta;
    }
  }
  f.anterior_ns = ahora;
  f.vol_ac_anterior = e.voz[0].volumen;
  if (f.salto_ventana_ns == 0) {
    f.salto_ventana_ns = ahora;
  } else if (ahora - f.salto_ventana_ns >= 2'000'000'000 && f.s_cuenta >= 8) {
    const double c = f.s_cuenta;
    auto sd = [c](double s, double s2) { return float(std::sqrt(std::max(0.0, s2 / c - (s / c) * (s / c)))); };
    f.sd_delta = sd(f.s_d, f.s_d2);
    f.sd_norm = sd(f.s_n, f.s_n2);
    f.sd_peso = sd(f.s_p, f.s_p2);
    f.sd_peso_norm = sd(f.s_q, f.s_q2);
    f.sd_dt_ms = sd(f.s_t, f.s_t2);
    f.dt_ms = float(f.s_t / c);
    f.salto_ac = float(f.s_salto / c);
    f.s_d = f.s_d2 = f.s_n = f.s_n2 = f.s_p = f.s_p2 = f.s_q = f.s_q2 = f.s_t = f.s_t2 = f.s_salto = 0;
    f.s_cuenta = 0;
    f.salto_ventana_ns = ahora;
    // One line a window in the log (deferred: this thread does not write the log), to compare later.
    NFSMW_INFORME_DIFERIDO("[panel_audio] 2 s: delta sd {:.1f} (a 1/30 s {:.1f}), peso sd {:.3f} (a 1/30 s {:.3f}), "
                           "salto Ac {:.1f}/actualizacion, dt {:.1f} ms sd {:.1f}, rpm {:.0f}",
                           f.sd_delta, f.sd_norm, f.sd_peso, f.sd_peso_norm, f.salto_ac, f.dt_ms, f.sd_dt_ms, e.rpm);
  }
  const bool cero = e.delta == 0.0f;
  const bool repetido = !cero && f.act_total != 0 && e.delta == f.delta_anterior && e.rpm == f.rpm_anterior;
  f.delta_anterior = e.delta;
  f.rpm_anterior = e.rpm;
  f.repetidos_ventana += repetido ? 1 : 0;
  f.ceros_total += cero ? 1 : 0;
  ++f.act_total;
  f.ceros_ventana += cero ? 1 : 0;
  ++f.act_ventana;
  if (f.ventana_ns == 0) {
    f.ventana_ns = ahora;
  } else if (ahora - f.ventana_ns >= 1'000'000'000) {
    f.ceros_pct = 100.0f * float(f.ceros_ventana) / float(f.act_ventana);
    f.repetidos_pct = 100.0f * float(f.repetidos_ventana) / float(f.act_ventana);
    f.repetidos_ventana = 0;
    f.act_s = float(double(f.act_ventana) * 1e9 / double(ahora - f.ventana_ns));
    f.ceros_ventana = 0;
    f.act_ventana = 0;
    f.ventana_ns = ahora;
  }
  const Sintetizador* ac = Buscar(e.voz[0].sint, false);
  const Sintetizador* dc = Buscar(e.voz[1].sint, false);
  f.huecos_ac = ac != nullptr ? ac->huecos.load(std::memory_order_relaxed) : 0;
  f.huecos_dc = dc != nullptr ? dc->huecos.load(std::memory_order_relaxed) : 0;
  if (apagado && !f.apagada) {
    f.apagada = true;
    f.apagada_desde_ns = ahora;
    f.rpm_al_apagar = e.rpm;
  } else if (!apagado && f.apagada) {
    f.apagada = false;
    const int64_t duracion = ahora - f.apagada_desde_ns;
    if (duracion >= kCorteMinimoNs) {
      ++f.cortes;
      f.cortes_largos += duracion >= kCorteLargoNs ? 1 : 0;
      f.ultimo_ms = float(double(duracion) / 1e6);
      f.ultimo_rpm_antes = f.rpm_al_apagar;
      f.ultimo_rpm_despues = e.rpm;
      f.ultimo_ns = ahora;
    }
  }
  Punto& p = f.historia[f.n % kHistoria];
  p.rpm = e.rpm;
  p.delta_media = e.delta_media;
  p.vol_ac = static_cast<int16_t>(e.voz[0].volumen);
  p.vol_dc = static_cast<int16_t>(e.voz[1].volumen);
  p.apagada = apagado;
  ++f.n;
  // The one on show changes if it has gone 1 s without an update or if another sounds 25 % louder on average.
  const auto vivo = [ahora](const Foto& x) { return x.objeto != 0 && ahora - x.actualizado_ns < 1'000'000'000; };
  if (g_panel_mostrado >= g_panel_motores.size() || !vivo(g_panel_motores[g_panel_mostrado])) {
    // With no engine on show: the live one with the highest mean DMX (f is).
    g_panel_mostrado = i;
    for (size_t j = 0; j < g_panel_motores.size(); ++j) {
      if (vivo(g_panel_motores[j]) && g_panel_motores[j].dmx_media > g_panel_motores[g_panel_mostrado].dmx_media) {
        g_panel_mostrado = j;
      }
    }
  } else if (i != g_panel_mostrado && f.dmx_media > g_panel_motores[g_panel_mostrado].dmx_media * 1.25f) {
    g_panel_mostrado = i;
  }
  if (g_panel_mostrado == i) {
    g_foto = f;
  }
}

// Thread that updates the car sound, after the original engine update.
void AlActualizar(uint8_t* base, uint32_t objeto, bool doble) {
  if (!Valido(objeto)) {
    return;
  }
  const int64_t ahora = AhoraNs();
  std::lock_guard<std::mutex> cerrojo(g_cerrojo);
  Motor* m = MotorDe(objeto, doble, ahora);
  if (m == nullptr) {
    return;
  }
  m->visto_ns = ahora;
  ++m->actualizaciones;
  m->en_mismo_hilo = IdHilo() == g_hilo_retrollamadas.load();
  const Estado e = LeerEstado(base, objeto, doble);
  m->sint[0] = e.voz[0].sint;
  m->sint[1] = e.voz[1].sint;

  if (!m->presentado && e.listo != 0) {
    m->presentado = true;
    REXLOG_INFO("[motor] motor 0x{:08X} ({}) listo; {}", objeto, doble ? "doble" : "simple", TextoEstado(e, ahora));
  }
  // 1. The engine update itself.
  if (m->ultima_ns != 0) {
    const int64_t hueco = ahora - m->ultima_ns;
    m->hueco_max_ns = std::max(m->hueco_max_ns, hueco);
    if (hueco > kActualizacionParadaNs) {
      REXLOG_INFO("[motor] la actualizacion del motor 0x{:08X} no corrio en {:.1f} ms; {}", objeto,
                  double(hueco) / 1e6, TextoEstado(e, ahora));
    }
  }
  m->ultima_ns = ahora;

  // 2. Gaps of each voice: no buffer refill while the other voices refill.
  const int ranuras = doble ? 2 : 1;
  for (int k = 0; k < ranuras; ++k) {
    const char* nombre = k == 0 ? "Ac (ranura 0)" : "Dc (ranura 1)";
    const Sintetizador* s = Buscar(e.voz[k].sint, false);
    if (s == nullptr) {
      continue;
    }
    const int64_t ultima = s->ultima_ns.load();
    const uint64_t otros = g_secuencia.load() - s->secuencia.load();
    if (!m->en_hueco[k] && ultima != 0 && ahora - ultima > kHuecoNs && otros >= kOtrosMinimos) {
      m->en_hueco[k] = true;
      REXLOG_INFO("[motor] SIN MUESTRAS {}: {:.1f} ms sin rellenar bufer mientras otras voces rellenaron {}; {}",
                  nombre, double(ahora - ultima) / 1e6, otros, TextoEstado(e, ahora));
    }
    const uint64_t huecos = s->huecos.load();
    if (huecos != m->huecos_vistos[k]) {
      m->huecos_vistos[k] = huecos;
      const uint64_t otros_hueco = s->hueco_otros.load();
      if (m->en_hueco[k] || otros_hueco >= kOtrosMinimos) {
        REXLOG_INFO("[motor] VUELVE {} tras {:.1f} ms sin rellenar (otras voces rellenaron {} buferes); {}", nombre,
                    double(s->hueco_ns.load()) / 1e6, otros_hueco, TextoEstado(e, ahora));
      } else {
        ++m->paradas_servidor;
      }
      m->en_hueco[k] = false;
    }
  }

  // 3. Trace every 100 ms and stretches with the Ac voice off while the Dc plays (dual engine only).
  if (doble) {
    if (REXCVAR_GET(nfsmw_audio_sonda_motor_continua) && ahora - m->continua_ultima_ns >= kContinuaCadaNs) {
      m->continua_ultima_ns = ahora;
      // Then the AEMS gain, the common factor +264, the factor +208, Ginsu's DMX, the DMX0 AEMS uses and the
      // parameter the AEMS object received at the PREVIOUS update (it is written after this read).
      m->continua += fmt::format("{}{:.2f}:{}/{} {:.0f} {:.1f} {:.2f} {} {} {:.3f} {} {} {} {}",
                                 m->continua.empty() ? "" : " | ", double(ahora - g_resumen_desde_ns) / 1e9,
                                 e.voz[0].volumen, e.voz[1].volumen, e.rpm, e.delta_media, e.peso_a, e.g_ac, e.g_aems,
                                 e.factor264, e.factor208, e.dmx, e.dmx0, e.aems_p20);
    }
    if (ahora - m->traza_ultima_ns >= kTrazaCadaNs) {
      m->traza_ultima_ns = ahora;
      Muestra& mu = m->traza[m->traza_n % kTraza];
      mu.ns = ahora;
      mu.vol_ac = e.voz[0].volumen;
      mu.vol_dc = e.voz[1].volumen;
      mu.rpm = e.rpm;
      mu.delta_media = e.delta_media;
      mu.g_ac = e.g_ac;
      mu.g_dc = e.g_dc;
      const Sintetizador* ac = Buscar(e.voz[0].sint, false);
      const Sintetizador* dc = Buscar(e.voz[1].sint, false);
      mu.buferes_ac = ac != nullptr ? ac->buferes.load() : 0;
      mu.buferes_dc = dc != nullptr ? dc->buferes.load() : 0;
      ++m->traza_n;
      if (REXCVAR_GET(nfsmw_audio_sonda_motor_traza)) {
        REXLOG_INFO("[motor] traza 0x{:08X}: vol Ac/Dc {}/{}, rpm {:.0f}, delta {:.1f}, media {:.1f}, pesos {:.2f}/{:.2f}, "
                    "ganancias AEMS {} Ac {} Dc {}, DMX {}; A/B/C {:.4f}/{:.4f}/{:.4f}, D {}, factor {}; datos "
                    "68={} 72={:.4f} 92={} 100={:.4f} 116={} 120={:.4f} 128={:.4f} 132={}; curva ctl+68: 0x{:08X}, {} "
                    "puntos: {:g},{:g} {:g},{:g} {:g},{:g} {:g},{:g} {:g},{:g} {:g},{:g}; ralenti datos[96]={} corte datos[76]={} fracciones {:g}/{:g}",
                    objeto, e.voz[0].volumen, e.voz[1].volumen, e.rpm, e.delta, e.delta_media, e.peso_a, e.peso_b,
                    e.g_aems, e.g_ac, e.g_dc, e.dmx, e.a192, e.b196, e.c200, e.d204, e.factor208, e.dat68, e.dat72,
                    e.dat92, e.dat100, e.dat116, e.dat120, e.dat128, e.dat132, e.curva_puntos, e.curva_n, e.curva[0],
                    e.curva[1], e.curva[2], e.curva[3], e.curva[4], e.curva[5], e.curva[6], e.curva[7], e.curva[8],
                    e.curva[9], e.curva[10], e.curva[11], e.dat96, e.dat76, e.dat88, e.dat80);
      }
    }
    const bool apagado = e.listo != 0 && e.dmx > 0 && e.voz[0].volumen * 4 < e.voz[1].volumen;
    if (apagado && !m->apagado) {
      m->apagado = true;
      m->apagado_avisado = false;
      m->apagado_desde_ns = ahora;
      m->rpm_al_apagar = e.rpm;
      m->vol_dc_max = 0;
    }
    if (apagado) {
      m->vol_dc_max = std::max(m->vol_dc_max, e.voz[1].volumen);
      if (!m->apagado_avisado && ahora - m->apagado_desde_ns > kApagadoLargoNs) {
        m->apagado_avisado = true;
        REXLOG_INFO("[motor] Ac lleva {:.0f} ms apagado con Dc sonando; {}",
                    double(ahora - m->apagado_desde_ns) / 1e6, TextoEstado(e, ahora));
      }
    } else if (m->apagado) {
      m->apagado = false;
      const int64_t duracion = ahora - m->apagado_desde_ns;
      if (duracion >= kApagadoMinimoNs) {
        REXLOG_INFO("[motor] Ac apagado {:.0f} ms con Dc sonando (vol Dc maximo {}), rpm {:.0f} -> {:.0f}; al volver: "
                    "{}; traza cada 100 ms desde 1 s antes (ms desde el inicio:vol Ac/Dc rpm delta_media "
                    "ganancia Ac/Dc buferes Ac/Dc): {}",
                    double(duracion) / 1e6, m->vol_dc_max, m->rpm_al_apagar, e.rpm, TextoEstado(e, ahora),
                    TextoTraza(*m, m->apagado_desde_ns - kTrazaAntesNs));
      }
    }
    if (nfsmw::panel_audio::Activo()) {
      PublicarPanel(*m, e, apagado, ahora);
    }
  }

  // 4. Summary every 10 s of the engines seen in that time, and forgetting dead synthesizers.
  if (g_resumen_desde_ns == 0) {
    g_resumen_desde_ns = ahora;
  } else if (ahora - g_resumen_desde_ns >= kResumenNs) {
    for (Motor& otro : g_motores) {
      if (otro.objeto != 0 && otro.actualizaciones != 0) {
        Resumir(otro, ahora - g_resumen_desde_ns);
      }
    }
    g_resumen_desde_ns = ahora;
    for (Sintetizador& s : g_sint) {
      const int64_t ultima = s.ultima_ns.load();
      if (s.direccion.load() != 0 && ultima != 0 && ahora - ultima > kOlvidarNs) {
        s.ultima_ns.store(0);
        s.buferes.store(0);
        s.muestras.store(0);
        s.mudos.store(0);
        s.huecos.store(0);
        s.direccion.store(0, std::memory_order_release);
      }
    }
  }
}

}  // namespace
}  // namespace nfsmw::audio_motor_sonda

/*
 * FIX OF THE ENGINE'S "FADE" (nfsmw_audio_motor_curva_arreglo). The controller's deceleration curve by rpm (ctl+68 =
 * {points at ctl+76, count at ctl+72 = 5}, x/y pairs) is built by sub_821CED70 with the data of the car's audio
 * ([[ctl+24]+216]: idle d[96], cut-off d[76]). In the port it is built while the car still has the default data
 * record, and it comes out degenerate (every X at 0): it gives 0 at any speed, the deceleration voice does not sound
 * and the engine "goes out" when the throttle is released. When the real data arrive nobody builds it again.
 *
 * Here, before each update of the engine: if the curve is still degenerate (X4 = ctl+108 at 0) and the car's data
 * now give a valid one (cut-off > idle >= 0), sub_821CED70 is called again with the same car ([ctl+20]), which
 * builds it with them as the game would have. Once for each data record (if it does not come out, it is not repeated
 * at each frame). No fixed addresses: it works for every edition.
 */
REXCVAR_DEFINE_BOOL(nfsmw_audio_motor_curva_arreglo, true, "NFSMW",
                    "Audio (01/10): si la curva de deceleracion del motor se construyo con los datos por defecto del "
                    "coche (degenerada: el motor se apaga al soltar el acelerador), se vuelve a construir con los "
                    "datos reales. false = como el juego");

REX_EXTERN(__imp__sub_821CED70);

namespace nfsmw::audio_motor_sonda {
namespace {

bool DireccionValida(uint32_t direccion) { return direccion >= 0x40000000u && direccion < 0xE0000000u; }

struct CurvaIntentada {
  uint32_t ctl = 0;
  uint32_t datos = 0;
};
// Few controllers at a time (the player and the rivals): a small table, used only by the thread that updates the
// engines.
std::array<CurvaIntentada, 32> g_curvas_intentadas{};
size_t g_curvas_siguiente = 0;
int g_curvas_avisos = 0;

void ArreglarCurva(PPCContext& ctx, uint8_t* base, uint32_t objeto) {
  if (!DireccionValida(objeto)) {
    return;
  }
  const uint32_t ctl = Leer32(base, objeto + 64);
  if (!DireccionValida(ctl) || Leer32(base, ctl + 72) != 5 || LeerFloat(base, ctl + 108) != 0.0f) {
    return;  // no controller, another form of curve, or the curve already has its cut-off
  }
  const uint32_t coche = Leer32(base, ctl + 20);
  const uint32_t o24 = Leer32(base, ctl + 24);
  if (!DireccionValida(coche) || !DireccionValida(o24)) {
    return;
  }
  const uint32_t datos = Leer32(base, o24 + 216);
  if (!DireccionValida(datos)) {
    return;
  }
  const int32_t ralenti = static_cast<int32_t>(Leer32(base, datos + 96));
  const int32_t corte = static_cast<int32_t>(Leer32(base, datos + 76));
  if (ralenti < 0 || corte <= ralenti) {
    return;  // estos datos tambien darian una curva degenerada
  }
  for (const CurvaIntentada& c : g_curvas_intentadas) {
    if (c.ctl == ctl && c.datos == datos) {
      return;  // already tried with these data and the curve did not come out: not repeated every frame
    }
  }

  // A call to the game in the middle of another: the volatile registers are saved and put back.
  const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64, r6 = ctx.r6.u64;
  const uint64_t r7 = ctx.r7.u64, r8 = ctx.r8.u64, r9 = ctx.r9.u64, r10 = ctx.r10.u64;
  const uint64_t r11 = ctx.r11.u64, r12 = ctx.r12.u64;
  const uint64_t lr = ctx.lr;
  std::array<double, 14> f{};
  f[0] = ctx.f0.f64;
  f[1] = ctx.f1.f64;
  f[2] = ctx.f2.f64;
  f[3] = ctx.f3.f64;
  f[4] = ctx.f4.f64;
  f[5] = ctx.f5.f64;
  f[6] = ctx.f6.f64;
  f[7] = ctx.f7.f64;
  f[8] = ctx.f8.f64;
  f[9] = ctx.f9.f64;
  f[10] = ctx.f10.f64;
  f[11] = ctx.f11.f64;
  f[12] = ctx.f12.f64;
  f[13] = ctx.f13.f64;
  ctx.r3.u64 = ctl;
  ctx.r4.u64 = coche;
  __imp__sub_821CED70(ctx, base);
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  ctx.r5.u64 = r5;
  ctx.r6.u64 = r6;
  ctx.r7.u64 = r7;
  ctx.r8.u64 = r8;
  ctx.r9.u64 = r9;
  ctx.r10.u64 = r10;
  ctx.r11.u64 = r11;
  ctx.r12.u64 = r12;
  ctx.lr = lr;
  ctx.f0.f64 = f[0];
  ctx.f1.f64 = f[1];
  ctx.f2.f64 = f[2];
  ctx.f3.f64 = f[3];
  ctx.f4.f64 = f[4];
  ctx.f5.f64 = f[5];
  ctx.f6.f64 = f[6];
  ctx.f7.f64 = f[7];
  ctx.f8.f64 = f[8];
  ctx.f9.f64 = f[9];
  ctx.f10.f64 = f[10];
  ctx.f11.f64 = f[11];
  ctx.f12.f64 = f[12];
  ctx.f13.f64 = f[13];

  // Only attempts that leave no curve are noted. One that comes out well is not: the game builds it again with the
  // default data at the start of each race, and then it has to be made once more.
  if (LeerFloat(base, ctl + 108) == 0.0f) {
    g_curvas_intentadas[g_curvas_siguiente] = {ctl, datos};
    g_curvas_siguiente = (g_curvas_siguiente + 1) % g_curvas_intentadas.size();
  }
  if (g_curvas_avisos < 16) {
    ++g_curvas_avisos;
    REXLOG_INFO("[motor] curva de deceleracion reconstruida: controlador 0x{:08X}, coche 0x{:08X}, datos 0x{:08X} "
                "(ralenti {} corte {}); X4 de 0 a {:g}",
                ctl, coche, datos, ralenti, corte, LeerFloat(base, ctl + 108));
  }
}

}  // namespace
}  // namespace nfsmw::audio_motor_sonda

// Callback of the Ginsu synthesizer (r3 = buffer to refill, r4 = synthesizer). Called through a pointer by
// the queue sub_825DA1E0 on the audio server thread; the original only swaps r3 and r4 and jumps to
// sub_8220AC08.
REX_EXTERN(__imp__sub_8220ABF8);
REX_HOOK_RAW(sub_8220ABF8) {
  const bool medir = REXCVAR_GET(nfsmw_audio_sonda_motor);
  const uint32_t bufer = ctx.r3.u32;
  const uint32_t sintetizador = ctx.r4.u32;
  __imp__sub_8220ABF8(ctx, base);
  if (medir) {
    nfsmw::audio_motor_sonda::AlRellenar(base, bufer, sintetizador);
  }
}

// Per-frame update of CARSFX_DualGinsuEng (method +64 of its vtable, called by sub_821F69E0).
namespace nfsmw::audio_motor_mezcla {
void Medir(uint8_t* base, uint32_t objeto, uint32_t tipo);
void Suelo(uint8_t* base, uint32_t objeto);  // the floor of the player's engine (nfsmw_audio_motor_suelo)
}

// Per-frame update of CARSFX_DualGinsuEng (method +64 of its vtable, called by sub_821F69E0).
REX_EXTERN(__imp__sub_821F74B0);
REX_HOOK_RAW(sub_821F74B0) {
  const bool medir = REXCVAR_GET(nfsmw_audio_sonda_motor);
  const uint32_t objeto = ctx.r3.u32;
  nfsmw::audio_motor_mezcla::Medir(base, objeto, 1);
  nfsmw::audio_motor_mezcla::Suelo(base, objeto);
  if (REXCVAR_GET(nfsmw_audio_motor_curva_arreglo)) {
    nfsmw::audio_motor_sonda::ArreglarCurva(ctx, base, objeto);
  }
  __imp__sub_821F74B0(ctx, base);
  if (medir) {
    nfsmw::audio_motor_sonda::AlActualizar(base, objeto, true);
  }
}

// The same for CARSFX_SingleGinsuEng (a single .gin; method +64 of vtable 0x820724E0).
REX_EXTERN(__imp__sub_821F7118);
REX_HOOK_RAW(sub_821F7118) {
  const bool medir = REXCVAR_GET(nfsmw_audio_sonda_motor);
  const uint32_t objeto = ctx.r3.u32;
  nfsmw::audio_motor_mezcla::Medir(base, objeto, 2);
  nfsmw::audio_motor_mezcla::Suelo(base, objeto);
  if (REXCVAR_GET(nfsmw_audio_motor_curva_arreglo)) {
    nfsmw::audio_motor_sonda::ArreglarCurva(ctx, base, objeto);
  }
  __imp__sub_821F7118(ctx, base);
  if (medir) {
    nfsmw::audio_motor_sonda::AlActualizar(base, objeto, false);
  }
}

// The controller's method that receives the car's data and builds the deceleration curve by rpm: {(0,0), (idle,0),
// (idle + d[88] x range, 1), (cut-off - d[80] x range, 1), (cut-off, 0)}, with idle = d[96], cut-off = d[76] and
// range = cut-off - idle (data = [[ctl+24]+216]). Called through a pointer. Measures only: it notes what it reads and
// the curve it leaves, the first 8 times.
REX_EXTERN(__imp__sub_821CED70);
REX_HOOK_RAW(sub_821CED70) {
  const uint32_t ctl = ctx.r3.u32;
  const uint32_t coche = ctx.r4.u32;
  __imp__sub_821CED70(ctx, base);
  static std::atomic<int> veces{0};
  if (REXCVAR_GET(nfsmw_audio_sonda_motor) && veces.fetch_add(1) < 8) {
    using namespace nfsmw::audio_motor_sonda;
    const uint32_t o24 = nfsmw::audio_nativo::Leer32(base, ctl + 24);
    const uint32_t datos = o24 >= 0x10000 && o24 < 0xF0000000u ? nfsmw::audio_nativo::Leer32(base, o24 + 216) : 0;
    std::string tabla;
    for (uint32_t k = 0; k < 10; ++k) {
      tabla += fmt::format(" {:g}", nfsmw::audio_nativo::LeerFloat(base, ctl + 76 + 4 * k));
    }
    if (datos >= 0x10000 && datos < 0xF0000000u) {
      REXLOG_INFO("[motor] curva de deceleracion del controlador 0x{:08X} (coche 0x{:08X}, tipo {}, datos 0x{:08X}): "
                  "ralenti d[96]={} corte d[76]={} fracciones d[88]={:g} d[80]={:g} -> puntos{}",
                  ctl, coche, nfsmw::audio_nativo::Leer32(base, coche + 20), datos,
                  static_cast<int32_t>(nfsmw::audio_nativo::Leer32(base, datos + 96)),
                  static_cast<int32_t>(nfsmw::audio_nativo::Leer32(base, datos + 76)),
                  nfsmw::audio_nativo::LeerFloat(base, datos + 88), nfsmw::audio_nativo::LeerFloat(base, datos + 80),
                  tabla);
    } else {
      REXLOG_INFO("[motor] curva de deceleracion del controlador 0x{:08X} (coche 0x{:08X}): sin datos -> puntos{}", ctl,
                  coche, tabla);
    }
  }
}


// WATCHDOG OF THE DECELERATION CURVE (PC only, nfsmw_audio_sonda_curva_vigilar; tests). The engine controller's curve
// by rpm (ctl+68: {points = ctl+76, 5}) comes out with every X at 0 (one at -0) and the Y at 0/0/1/1/0, so it gives 0
// at any speed and the deceleration voice never sounds. The constructor (sub_821CEBB0) leaves it all at 0; something
// fills it later. To know what: when the controller is made (the factory sub_821CEB28, called through a pointer),
// hardware write breakpoints on X1 (ctl+84) and X3 (ctl+100) in every thread, and each write goes to the log with the
// game function that makes it (symbols of nfsmw.pdb).
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstring>
#include <vector>

REXCVAR_DEFINE_BOOL(nfsmw_audio_sonda_curva_vigilar, false, "NFSMW",
                    "Pruebas (solo PC): vigila con el procesador quien escribe la curva de deceleracion del primer "
                    "controlador del motor y lo anota en el log con la funcion del juego");

namespace nfsmw::audio_motor_sonda {
namespace {

constexpr DWORD kPonerVigilancia = 0xE0DE0001;
std::atomic<uint64_t> g_vigilar[2];
std::atomic<int> g_escrituras{0};
std::atomic<bool> g_vigilando{false};

uint64_t Dr7Vigilar(uint64_t dr7) {
  // L0 and L1; RW = 01 (write) and LEN = 11 (4 bytes) for both.
  dr7 &= ~((0xFull << 16) | (0xFull << 20) | 0xFull);
  return dr7 | 0x1 | 0x4 | (0x1ull << 16) | (0x3ull << 18) | (0x1ull << 20) | (0x3ull << 22);
}

void NombreDe(DWORD64 dir, char* nombre, size_t tam, DWORD64& desp) {
  using SymInitializeFn = BOOL(WINAPI*)(HANDLE, PCSTR, BOOL);
  using SymFromAddrFn = BOOL(WINAPI*)(HANDLE, DWORD64, PDWORD64, PSYMBOL_INFO);
  static SymFromAddrFn sym_from_addr = [] {
    HMODULE m = LoadLibraryA("dbghelp.dll");
    if (!m) return SymFromAddrFn(nullptr);
    auto init = reinterpret_cast<SymInitializeFn>(GetProcAddress(m, "SymInitialize"));
    if (!init || !init(GetCurrentProcess(), nullptr, TRUE)) return SymFromAddrFn(nullptr);
    return reinterpret_cast<SymFromAddrFn>(GetProcAddress(m, "SymFromAddr"));
  }();
  std::snprintf(nombre, tam, "0x%llX", static_cast<unsigned long long>(dir));
  desp = 0;
  if (!sym_from_addr) return;
  alignas(SYMBOL_INFO) char memoria[sizeof(SYMBOL_INFO) + 256] = {};
  auto* s = reinterpret_cast<PSYMBOL_INFO>(memoria);
  s->SizeOfStruct = sizeof(SYMBOL_INFO);
  s->MaxNameLen = 255;
  if (sym_from_addr(GetCurrentProcess(), dir, &desp, s)) {
    std::snprintf(nombre, tam, "%s", s->Name);
  }
}

LONG CALLBACK ManejadorVigilante(EXCEPTION_POINTERS* ep) {
  CONTEXT* c = ep->ContextRecord;
  if (ep->ExceptionRecord->ExceptionCode == kPonerVigilancia) {
    c->Dr0 = g_vigilar[0].load();
    c->Dr1 = g_vigilar[1].load();
    c->Dr7 = Dr7Vigilar(c->Dr7);
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_SINGLE_STEP && (c->Dr6 & 0x3) && g_vigilando.load()) {
    const int k = (c->Dr6 & 0x1) ? 0 : 1;
    c->Dr6 = 0;
    if (g_escrituras.fetch_add(1) < 60) {
      uint32_t bits = 0;
      std::memcpy(&bits, reinterpret_cast<const void*>(g_vigilar[k].load()), 4);
      bits = __builtin_bswap32(bits);
      float v = 0.0f;
      std::memcpy(&v, &bits, 4);
      char nombre[300];
      DWORD64 desp = 0;
      NombreDe(c->Rip, nombre, sizeof(nombre), desp);
      REXLOG_INFO("[motor] escritura en la curva ({}): {} (0x{:08X}) desde {}+0x{:X}, hilo {}", k ? "X3, ctl+100" : "Y2, ctl+96",
                  v, bits, nombre, static_cast<uint64_t>(desp), GetCurrentThreadId());
    }
    return EXCEPTION_CONTINUE_EXECUTION;
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

// Sets the debug registers in the process's threads that do not have them yet (suspend, set, resume).
int ArmarHilos(std::vector<DWORD>& armados) {
  const DWORD yo = GetCurrentThreadId();
  int nuevos = 0;
  HANDLE foto = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (foto == INVALID_HANDLE_VALUE) {
    return 0;
  }
  THREADENTRY32 te{};
  te.dwSize = sizeof(te);
  for (BOOL ok = Thread32First(foto, &te); ok; ok = Thread32Next(foto, &te)) {
    if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == yo ||
        std::find(armados.begin(), armados.end(), te.th32ThreadID) != armados.end()) {
      continue;
    }
    HANDLE h = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
    if (!h) continue;
    if (SuspendThread(h) != DWORD(-1)) {
      CONTEXT c{};
      c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
      if (GetThreadContext(h, &c)) {
        c.Dr0 = g_vigilar[0].load();
        c.Dr1 = g_vigilar[1].load();
        c.Dr7 = Dr7Vigilar(c.Dr7);
        if (SetThreadContext(h, &c)) {
          armados.push_back(te.th32ThreadID);
          ++nuevos;
        }
      }
      ResumeThread(h);
    }
    CloseHandle(h);
  }
  CloseHandle(foto);
  return nuevos;
}

void Vigilar(uint8_t* base, uint32_t ctl) {
  if (ctl == 0 || g_vigilando.exchange(true)) {
    return;  // only the first controller
  }
  // Y2 (ctl+96) goes from 0 to 1 and X3 (ctl+100) from 0 to -0 after the constructor: whoever writes them fills the
  // curve.
  g_vigilar[0] = reinterpret_cast<uint64_t>(base + ctl + 96);
  g_vigilar[1] = reinterpret_cast<uint64_t>(base + ctl + 100);
  AddVectoredExceptionHandler(1, ManejadorVigilante);
  {
    std::string tabla;
    for (uint32_t k = 0; k < 12; ++k) {
      tabla += fmt::format(" {:g}", LeerFloat(base, ctl + 76 + 4 * k));
    }
    REXLOG_INFO("[motor] curva del controlador 0x{:08X} al salir de la fabrica: {} puntos en 0x{:08X}:{}", ctl,
                Leer32(base, ctl + 72), Leer32(base, ctl + 68), tabla);
  }
  // This thread: with an exception of its own that the handler turns into the debug registers.
  RaiseException(kPonerVigilancia, 0, 0, nullptr);
  // The others, and for 30 s those made later (new threads do not inherit the debug registers).
  auto* armados = new std::vector<DWORD>{GetCurrentThreadId()};
  const int primeros = ArmarHilos(*armados);
  REXLOG_INFO("[motor] vigilando Y2 y X3 de la curva del controlador 0x{:08X} en este hilo y en {} mas", ctl, primeros);
  new std::thread([armados] {
    const auto fin = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    int total = 0;
    while (std::chrono::steady_clock::now() < fin) {
      total += ArmarHilos(*armados);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    REXLOG_INFO("[motor] vigilante de la curva: {} hilos armados despues del primero", total);
  });
}

}  // namespace
}  // namespace nfsmw::audio_motor_sonda

// Factory of the engine's controller (216 bytes + constructor sub_821CEBB0); called through a pointer.
REX_EXTERN(__imp__sub_821CEB28);
REX_HOOK_RAW(sub_821CEB28) {
  __imp__sub_821CEB28(ctx, base);
  if (REXCVAR_GET(nfsmw_audio_sonda_curva_vigilar)) {
    nfsmw::audio_motor_sonda::Vigilar(base, ctx.r3.u32);
  }
}
#endif  // _WIN32

// THE ENGINE AT 30 UPDATES A SECOND. sub_821CF0D8 (a method of the engine sound's controller, once a frame and only
// through a pointer) calls sub_821CEF88, which sets [ctl+172] = the car's rpm ([[ctl+24]+100]) - the last rpm
// ([ctl+180]) and puts that change in a moving average (that of [ctl+144]). The mix weights come from that average
// (sub_821CF770, [ctl+208/212]), and with them the volume of the acceleration layer. The change is PER UPDATE,
// without the time: the Xbox 360 ran at 30 FPS, so at more updates a second the same acceleration gives smaller
// changes, the layer sounds lower, and it goes up and down with the FPS. A 120 ms hitch is the opposite: one huge
// change at once. Here, before the original, [ctl+180] is moved so the change about to be computed comes out on the
// scale of 1/30 s: change x (33.3 ms / real time since that controller's last update). Neither the average nor the
// filter is touched.
REXCVAR_DEFINE_BOOL(nfsmw_audio_motor_ritmo_30, false, "NFSMW",
                    "Sonido del motor: el cambio de rpm de cada actualizacion se pasa a la escala de 30 por segundo, "
                    "como en la consola, para que la capa de aceleracion no suene mas baja con mas FPS ni de golpe "
                    "tras un tiron (build 211). Apagado desde la 212: nfsmw_audio_30hz ya hace que todo el audio se "
                    "actualice 30 veces por segundo, y los dos a la vez lo ajustarian dos veces");

namespace nfsmw::audio_motor_sonda {
namespace {
struct RitmoControlador {
  uint32_t ctl = 0;
  int64_t ultima_ns = 0;
};
std::array<RitmoControlador, 16> g_ritmo{};  // only from the thread that updates the cars' sounds
std::atomic<uint64_t> g_ritmo_ajustes{0};

void AjustarRitmo(uint8_t* base, uint32_t ctl) {
  using nfsmw::audio_nativo::Leer32;
  using nfsmw::audio_nativo::LeerFloat;
  using nfsmw::audio_nativo::EscribirFloat;
  const int64_t ahora = AhoraNs();
  RitmoControlador* r = nullptr;
  RitmoControlador* libre = nullptr;
  for (RitmoControlador& c : g_ritmo) {
    if (c.ctl == ctl) {
      r = &c;
      break;
    }
    if (libre == nullptr && (c.ctl == 0 || ahora - c.ultima_ns > 5'000'000'000)) {
      libre = &c;
    }
  }
  if (r == nullptr) {
    if (libre != nullptr) {
      *libre = RitmoControlador{ctl, ahora};
    }
    return;  // the first time there is no time to compare with
  }
  const int64_t dt = ahora - r->ultima_ns;
  r->ultima_ns = ahora;
  // The same checks sub_821CF0D8 makes before it calls sub_821CEF88: if it does not call it, [ctl+180] is not used.
  const uint32_t coche = Leer32(base, ctl + 24);
  if (coche < 0x10000 || coche >= 0xF0000000u || Leer32(base, coche + 212) == 0) {
    return;
  }
  // Outside 15-240 updates a second (pause, loading, menus) it is left as it is.
  if (dt <= 4'000'000 || dt > 66'700'000 * 4) {
    return;
  }
  const double factor = std::clamp((1e9 / 30.0) / double(dt), 0.25, 2.0);
  const float rpm = LeerFloat(base, coche + 100);
  const float anterior = LeerFloat(base, ctl + 180);
  if (!std::isfinite(rpm) || !std::isfinite(anterior)) {
    return;
  }
  EscribirFloat(base, ctl + 180, float(rpm - (rpm - anterior) * factor));
  if (g_ritmo_ajustes.fetch_add(1, std::memory_order_relaxed) == 0) {
    REXLOG_INFO("[motor] ritmo de 30 activo: el cambio de rpm del sonido del motor se ajusta al tiempo real "
                "(primer factor {:.2f}, {:.1f} ms desde la anterior)",
                factor, double(dt) / 1e6);
  }
}
}  // namespace
}  // namespace nfsmw::audio_motor_sonda

REX_EXTERN(__imp__sub_821CF0D8);
REX_HOOK_RAW(sub_821CF0D8) {
  if (REXCVAR_GET(nfsmw_audio_motor_ritmo_30)) {
    nfsmw::audio_motor_sonda::AjustarRitmo(base, ctx.r3.u32);
  }
  __imp__sub_821CF0D8(ctx, base);
}

// ALL OF THE GAME'S AUDIO AT 30 UPDATES A SECOND, AS ON THE XBOX 360. sub_821B93A0 is EAXSound::Update(dt): the main
// loop calls it once a frame (sub_823AFF80 and sub_823AFE78, with dt = [0x82A39660] in f1) and all the game audio
// hangs from it: the state managers, each car's SFX controllers and objects (engine, skids, wind, sirens), the
// interactive music, the sound event queues and the mixer. The game was made for 30 FPS and much of that moves per
// update, not by time: engine volume ramps of up to 7000 a call, moving averages by number of samples, the skid
// volume (500 a call), one-pole filters, the gearbox's simulated rpm... At 36-48 FPS all of it ran up to 60 % faster
// or weaker. Here the main loop's calls (tools/audio_30hz_llamadas.py sends them through this hook) run 30 times a
// second of real time: a time budget is kept and the original is called only when it reaches 1/30 s, with f1 = the
// game dt gathered from the skipped frames (timers that do use the time lose nothing). Below 30 FPS it is called at
// every frame. The loading screens' calls stay direct.
// EVEN STEPS (nfsmw_audio_30hz_pasos_iguales): with the gathered dt, at 36-48 FPS the calls received 25 ms at times
// and 50 ms at others. Now each call carries exactly 1/30 s of game if that much was gathered (the rest stays for the
// next); when the game runs below 30 FPS up to 3 calls are made in a row so it does not fall behind. With the game
// paused (dt 0) it is still called, with dt 0, so the pause menu keeps its sound.
REXCVAR_DEFINE_BOOL(nfsmw_audio_30hz_pasos_iguales, true, "NFSMW",
                    "Cada actualizacion del audio a 30 Hz lleva exactamente 1/30 s de juego, como en la 360 (build 216). "
                    "false = el dt acumulado de los fotogramas, como en la 212");
REXCVAR_DEFINE_BOOL(nfsmw_audio_30hz, true, "NFSMW",
                    "Todo el audio de juego (coches, derrapes, sirenas, musica, eventos) se actualiza 30 veces por "
                    "segundo, como en la Xbox 360, aunque el juego vaya a mas FPS (build 212). false = en cada "
                    "fotograma, como antes");

namespace nfsmw::audio_motor_sonda {
namespace {
constexpr int64_t kPeriodo30Ns = 33'333'333;
constexpr int64_t kAdelantoNs = 5'000'000;   // a frame that comes a little before 1/30 s also counts
constexpr int64_t kPresupuestoMaxNs = 100'000'000;
int64_t g_30_ultimo_ns = 0;
int64_t g_30_presupuesto_ns = 0;
double g_30_dt = 0.0;
std::atomic<uint64_t> g_30_llamadas{0}, g_30_saltadas{0};
int64_t g_30_informe_ns = 0;
}  // namespace
}  // namespace nfsmw::audio_motor_sonda

// What nfsmw_audio_motor_tiempo.cpp needs to share each frame's rpm change among the 1/30 s audio steps (only the
// main thread writes and reads these variables).
namespace nfsmw::audio_motor_tiempo {
uint64_t g_fotograma = 0;     // goes up at each call of the main loop to EAXSound::Update
double g_dt_fotograma = 0.0;  // game dt since the previous audio update (what the rpm change spans)
double g_dt_acumulado = 0.0;  // game dt of the frames since that update
double g_paso = 0.0;          // game dt of the audio update in progress (1/30 s or less)
bool g_pasos_validos = false; // true only with even steps at 30 Hz
bool g_dentro = false;        // true while an audio update of this loop runs
}  // namespace nfsmw::audio_motor_tiempo

REX_EXTERN(__imp__sub_821B93A0);
REX_HOOK_RAW(sub_821B93A0) {
  using namespace nfsmw::audio_motor_sonda;
  // Only the game's main thread calls here (each frame's loop): no lock needed.
  if (!REXCVAR_GET(nfsmw_audio_30hz) || !(ctx.f1.f64 >= 0.0)) {
    __imp__sub_821B93A0(ctx, base);  // negative dt: the original leaves at once; let it do so
    return;
  }
  const int64_t ahora = AhoraNs();
  // The rpm change is shared only in the main loop's two calls (sub_823AFE78 and sub_823AFF80); those of loading
  // screens and waits (0x821BAE10, 0x821BAF00, 0x821B9E88, 0x821BD718, 0x823B3474) come through here but do not use
  // it.
  const bool desde_bucle = uint32_t(ctx.lr) == 0x823AFF54u || uint32_t(ctx.lr) == 0x823B010Cu;
  ++nfsmw::audio_motor_tiempo::g_fotograma;
  nfsmw::audio_motor_tiempo::g_dt_acumulado += ctx.f1.f64;
  nfsmw::audio_motor_tiempo::g_pasos_validos = REXCVAR_GET(nfsmw_audio_30hz_pasos_iguales);
  g_30_dt += ctx.f1.f64;
  if (g_30_ultimo_ns != 0) {
    g_30_presupuesto_ns = std::min(g_30_presupuesto_ns + (ahora - g_30_ultimo_ns), kPresupuestoMaxNs);
  } else {
    g_30_presupuesto_ns = kPeriodo30Ns;
  }
  g_30_ultimo_ns = ahora;
  if (g_30_presupuesto_ns + kAdelantoNs < kPeriodo30Ns) {
    g_30_saltadas.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (REXCVAR_GET(nfsmw_audio_30hz_pasos_iguales)) {
    constexpr double kPaso = 1.0 / 30.0;
    constexpr double kHolgura = 0.004;  // as kAdelantoNs: a little less than 1/30 s is a step too
    g_30_dt = std::min(g_30_dt, 4 * kPaso);  // after a long hitch not all of it is made up at once
    int pasos = 0;
    do {
      const double paso = g_30_dt >= kPaso - kHolgura ? kPaso : g_30_dt;
      g_30_dt = std::max(0.0, g_30_dt - paso);
      if (pasos > 0) g_30_presupuesto_ns -= kPeriodo30Ns;
      PPCContext c = ctx;
      c.f1.f64 = double(float(paso));
      nfsmw::audio_motor_tiempo::g_paso = paso;
      if (pasos == 0) {
        nfsmw::audio_motor_tiempo::g_dt_fotograma = nfsmw::audio_motor_tiempo::g_dt_acumulado;
        nfsmw::audio_motor_tiempo::g_dt_acumulado = 0.0;
      }
      g_30_llamadas.fetch_add(1, std::memory_order_relaxed);
      nfsmw::audio_motor_tiempo::g_dentro = desde_bucle;
      __imp__sub_821B93A0(c, base);
      nfsmw::audio_motor_tiempo::g_dentro = false;
      ++pasos;
    } while (pasos < 3 && g_30_presupuesto_ns + kAdelantoNs >= 2 * kPeriodo30Ns && g_30_dt >= kPaso - kHolgura);
    g_30_presupuesto_ns -= kPeriodo30Ns;
  } else {
    g_30_presupuesto_ns -= kPeriodo30Ns;
    ctx.f1.f64 = double(float(g_30_dt));
    g_30_dt = 0.0;
    g_30_llamadas.fetch_add(1, std::memory_order_relaxed);
    __imp__sub_821B93A0(ctx, base);
  }
  if (g_30_informe_ns == 0) {
    g_30_informe_ns = ahora;
  } else if (ahora - g_30_informe_ns >= 10'000'000'000) {
    const uint64_t n = g_30_llamadas.exchange(0), s = g_30_saltadas.exchange(0);
    NFSMW_INFORME_DIFERIDO("[audio] 30 Hz, ultimos {:.1f} s: {} actualizaciones del sonido ({:.1f} por segundo), {} "
                           "fotogramas sin actualizar",
                           double(ahora - g_30_informe_ns) / 1e9, n, double(n) * 1e9 / double(ahora - g_30_informe_ns),
                           s);
    g_30_informe_ns = ahora;
  }
}

// The engine's third path, AEMS. sub_821F69E0, the update of CARSFX_DualGinsuEng, applies the AEMS gain ([ctl+56] x
// DMX) to a sound object of the car's own in this+40 (made in sub_821F6890 with the car's data +148): it writes its
// parameters +20 and +24 (from -32767 to 0) and updates it (sub_821E1330 -> sub_825CACB0). Measures only: every 2 s
// per engine, if that object exists, which values it receives and the state of its voice.
namespace nfsmw::audio_motor_sonda {
void VaciarCopiasAems();  // at the end of the file
}
REX_EXTERN(__imp__sub_821F69E0);
REX_HOOK_RAW(sub_821F69E0) {
  const uint32_t objeto = ctx.r3.u32;
  __imp__sub_821F69E0(ctx, base);
  if (!REXCVAR_GET(nfsmw_audio_sonda_motor)) return;
  nfsmw::audio_motor_sonda::VaciarCopiasAems();  // the notes of sub_825D7618, now outside its lock
  using nfsmw::audio_nativo::Leer32;
  static std::mutex m;
  static std::array<std::pair<uint32_t, int64_t>, 16> ultimo{};
  const int64_t ahora = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
  {
    std::lock_guard<std::mutex> l(m);
    auto* hueco = &ultimo[0];
    bool hallado = false;
    for (auto& u : ultimo) {
      if (u.first == objeto) { hueco = &u; hallado = true; break; }
      if (!u.first) hueco = &u;
    }
    if (hallado && ahora - hueco->second < 2000) return;
    *hueco = {objeto, ahora};
  }
  const uint32_t aems = Leer32(base, objeto + 40);
  const uint32_t ctl = Leer32(base, objeto + 64);
  const uint32_t dmx = Leer32(base, objeto + 16);
  const uint32_t dmx0 = dmx ? (Leer32(base, dmx) >> 16) & 0x7FFF : 0;
  if (!aems) {
    REXLOG_INFO("[motor] AEMS: el motor 0x{:08X} NO tiene objeto AEMS (this+40 = 0); ganancia AEMS {}, DMX0 {}", objeto,
                ctl ? int32_t(Leer32(base, ctl + 56)) : 0, dmx0);
    return;
  }
  REXLOG_INFO("[motor] AEMS: motor 0x{:08X} objeto 0x{:08X} [+0] 0x{:08X} [+4] 0x{:08X} [+8] 0x{:08X} param+20 {} "
              "param+24 {} [+28] {} [+32] {}; ganancia AEMS {}, DMX0 {}",
              objeto, aems, Leer32(base, aems), Leer32(base, aems + 4), Leer32(base, aems + 8),
              int32_t(Leer32(base, aems + 20)), int32_t(Leer32(base, aems + 24)), int32_t(Leer32(base, aems + 28)),
              int32_t(Leer32(base, aems + 32)), ctl ? int32_t(Leer32(base, ctl + 56)) : 0, dmx0);
}

// The player's engine is weak with the throttle held. sub_825D7618 is the callback to which each engine's AEMS object
// hands out its parameters (sub_825CACB0 calls it through a pointer under the game's lock, from sub_821E1330): it
// copies n = byte [r4+16] words from r3 (= AEMS+4: selector, rpm, ..., P20, P24) to [r4+20...]. Here, after the
// original and still inside that lock, the first time each node is seen its n and first words are COPIED (no text, no
// new memory, no locks) to a fixed table of 32. The hook of sub_821F69E0 writes the log line later, outside the lock
// (VaciarCopiasAems). With the table full, new nodes are only counted.
namespace nfsmw::audio_motor_sonda {
namespace {
struct CopiaAems {
  std::atomic<uint32_t> nodo{0};
  std::atomic<uint32_t> estado{0};  // 0 free, 1 being filled, 2 ready for the log, 3 already logged
  uint32_t n = 0;
  uint32_t llamadas = 0;
  std::array<int32_t, 8> palabras{};
};
std::array<CopiaAems, 32> g_copias_aems{};
std::atomic<uint32_t> g_copias_llamadas{0};
std::atomic<uint32_t> g_copias_sin_sitio{0};
}  // namespace

void VaciarCopiasAems() {
  for (CopiaAems& c : g_copias_aems) {
    uint32_t lista = 2;
    if (!c.estado.compare_exchange_strong(lista, 3, std::memory_order_acquire)) continue;
    NFSMW_INFORME_DIFERIDO("[motor] AEMS copia: nodo 0x{:08X} con {} parametros: {} {} {} {} {} {} {} {} ({} llamadas "
                           "al callback hasta entonces; {} nodos sin sitio en la tabla)",
                           c.nodo.load(std::memory_order_relaxed), c.n, c.palabras[0], c.palabras[1], c.palabras[2],
                           c.palabras[3], c.palabras[4], c.palabras[5], c.palabras[6], c.palabras[7], c.llamadas,
                           g_copias_sin_sitio.load(std::memory_order_relaxed));
  }
}
}  // namespace nfsmw::audio_motor_sonda

REX_EXTERN(__imp__sub_825D7618);
REX_HOOK_RAW(sub_825D7618) {
  const uint32_t nodo = ctx.r4.u32;
  __imp__sub_825D7618(ctx, base);
  if (!REXCVAR_GET(nfsmw_audio_sonda_motor) || nodo < 0x40000000u || nodo >= 0xDFFFFF00u) return;
  using namespace nfsmw::audio_motor_sonda;
  const uint32_t llamadas = g_copias_llamadas.fetch_add(1, std::memory_order_relaxed) + 1;
  for (CopiaAems& c : g_copias_aems) {
    uint32_t actual = c.nodo.load(std::memory_order_relaxed);
    if (actual == nodo) return;
    if (actual == 0 && c.nodo.compare_exchange_strong(actual, nodo)) {
      c.estado.store(1, std::memory_order_relaxed);
      c.n = *nfsmw::audio_nativo::Dir(base, nodo + 16);
      for (uint32_t i = 0; i < 8; ++i) {
        c.palabras[i] = i < c.n ? int32_t(nfsmw::audio_nativo::Leer32(base, nodo + 20 + 4 * i)) : 0;
      }
      c.llamadas = llamadas;
      c.estado.store(2, std::memory_order_release);
      return;
    }
  }
  g_copias_sin_sitio.fetch_add(1, std::memory_order_relaxed);
}

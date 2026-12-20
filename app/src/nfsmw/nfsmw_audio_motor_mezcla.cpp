//nfsmw - the engine's dynamic mix volume. MEASURES ONLY: it changes nothing in the audio.
//
// WHY
//   In the career the engine sounds weak, and in pursuits almost not at all; in a custom race it does not. EA's voice
//   expulsion is already off (nfsmw_audio_suma.cpp, sub_82601980) and the game does not steal the engine's voices for
//   lack of room (sub_826018B0 is only called by that expulsion; sub_825E9A58 are normal stops). What is left is the
//   game's dynamic mix: the volume of each engine layer is its own volume times its object's mix output,
//   nDMixOut = GetDMixOutput(1, DMX_VOL), which comes from curves that follow the game's state (pursuit, radio, music...).
//
// WHERE
//   sub_821F74B0: the hybrid engine's update (CARSFX_Engine, AEMS layer): r3 = the object; [r3+16] = its mix outputs;
//   nDMixOut = [outputs+4] & 0x7FFF (Q15); TmpVol = [[r3+64]+60] * nDMixOut >> 15, to [r3+136] (0-127) and to the voice
//   (sub_825D93D0). sub_821F7118: the classic engine's (a single >> 15). They are CARSFX_DualGinsuEng and
//   CARSFX_SingleGinsuEng (method +64 of their vtable). Their hooks are in nfsmw_audio_motor_sonda.cpp (with the curve
//   fix) and call this measurement. (Hooks of their own here never ran: the link uses --allow-multiple-definition and
//   silently kept the others.)
//
// WHAT IT DOES
//   For each engine object (up to kObjetos), the minimum, mean and maximum of nDMixOut every 10 s, and how many calls.
//   There is one object a car (the player's, rivals and police, which the mix lowers with distance): the measurement
//   says which is the player's and how far the game lowers it in a pursuit against a custom race.

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include "nfsmw_informe_diferido.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>

#include <fmt/format.h>

REXCVAR_DEFINE_BOOL(nfsmw_audio_motor_medida, true, "Audio",
                    "12/12/2026: mide el volumen de mezcla dinamica de cada motor (min/media/max cada 10 s, linea "
                    "[motor mezcla]). Solo lee; false = no medir")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

/*
 * THE FLOOR OF THE PLAYER'S ENGINE.
 *
 * In the career the player's engine sounds weak, and in pursuits almost not at all; in a custom race it is fine. The
 * nDMixOut of the player's engine averages ~16,000 of 32,767 in both, but in a pursuit the dynamic mix sinks it at
 * times, down to 0.
 *
 * The object's mix outputs are at [object+16], two per 32-bit word (see Suelo). One is the volume of the AEMS layer,
 * the main engine (TmpVol = m_EngVolAEMS * nDMixOut >> 15, in sub_821F69E0 after the update hooked here), and
 * another that of the Ginsu layers (inside sub_821F74B0 / sub_821F7118). Before the original, if the object is the
 * player's, each is raised to this floor if it is below it. It touches neither the engine's own volume, nor that of
 * rivals or police, nor XMA, audout or the priorities.
 *
 * The player: SndBase::m_pStateBase at [object+0x14] and CSTATE_Base::m_eStateType at [state+0x14] == eMM_PLAYERCAR
 * (2), the same test the game makes. The [motor mezcla] line marks with J the object that meets it. 0 = as the game.
 */
REXCVAR_DEFINE_INT32(nfsmw_audio_motor_suelo, 16384, "Audio",
                     "Volumen minimo de la mezcla dinamica para el motor de TU coche (de 32767). El juego lo hunde en "
                     "las persecuciones hasta casi 0; con esto no baja de aqui. 16384 = la mitad, el nivel de carrera "
                     "personalizada. 0 = como el juego")
    .range(0, 32767);

namespace nfsmw::audio_motor_mezcla {
namespace {

constexpr int kObjetos = 12;

struct Objeto {
  std::atomic<uint32_t> direccion{0};
  std::atomic<uint32_t> minimo{0x7FFF};
  std::atomic<uint32_t> maximo{0};
  std::atomic<uint64_t> suma{0};
  std::atomic<uint64_t> llamadas{0};
  std::atomic<uint32_t> tipo{0};  // 1 hibrido (821F74B0), 2 clasico (821F7118)
  std::atomic<bool> jugador{false};
};
Objeto g_objetos[kObjetos];
std::atomic<int64_t> g_siguiente_ms{0};
std::atomic<uint64_t> g_subidas{0};  // the player's outputs raised to the floor (last 10 s)
std::atomic<uint64_t> g_en_pausa{0};  // times the floor did nothing because the game was paused (last 10 s)
int8_t g_activa = -1;

constexpr uint32_t kOffEstado = 0x14;      // SndBase::m_pStateBase
constexpr uint32_t kOffTipoEstado = 0x14;  // CSTATE_Base::m_eStateType
constexpr uint32_t kEstadoJugador = 2;     // eMM_PLAYERCAR
// g_ActiveCtlStates, one bit per sound state (eSNDCTLSTATE); SetSoundControlState, sub_821BCA38, writes it.
constexpr uint32_t kEstadosSonido = 0x82A2C034;
constexpr uint32_t kEnPausa = 1u << 1;  // SNDSTATE_PAUSE

uint32_t Leer32(const uint8_t* base, uint32_t direccion) {
  uint32_t v = 0;
  std::memcpy(&v, base + direccion, sizeof(v));
  return __builtin_bswap32(v);
}

void Escribir32(uint8_t* base, uint32_t direccion, uint32_t valor) {
  const uint32_t v = __builtin_bswap32(valor);
  std::memcpy(base + direccion, &v, sizeof(v));
}

bool EsDelJugador(const uint8_t* base, uint32_t objeto) {
  const uint32_t estado = Leer32(base, objeto + kOffEstado);
  return estado != 0 && estado < 0xE0000000u && Leer32(base, estado + kOffTipoEstado) == kEstadoJugador;
}

int64_t AhoraMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void Informe() {
  const int64_t ahora = AhoraMs();
  int64_t siguiente = g_siguiente_ms.load(std::memory_order_relaxed);
  if (ahora < siguiente || !g_siguiente_ms.compare_exchange_strong(siguiente, ahora + 10000))
    return;
  if (siguiente == 0)
    return;
  std::string texto;
  for (Objeto& o : g_objetos) {
    const uint64_t n = o.llamadas.exchange(0, std::memory_order_relaxed);
    const uint32_t dir = o.direccion.load(std::memory_order_relaxed);
    if (dir == 0 || n == 0)
      continue;
    const uint64_t suma = o.suma.exchange(0, std::memory_order_relaxed);
    texto += fmt::format(" {:08X}{}{}:{}/{}/{}x{}", dir, o.tipo.load(std::memory_order_relaxed) == 1 ? "h" : "c",
                         o.jugador.load(std::memory_order_relaxed) ? "J" : "",
                         o.minimo.exchange(0x7FFF, std::memory_order_relaxed), suma / n,
                         o.maximo.exchange(0, std::memory_order_relaxed), n);
  }
  NFSMW_INFORME_DIFERIDO("[motor mezcla] ultimos 10 s, nDMixOut por objeto (min/media/max de 32767 x llamadas; h "
                         "hibrido, c clasico, J el jugador):{}; suelo del jugador {}, {} salidas subidas, {} en pausa sin subir",
                         texto.empty() ? std::string(" ninguno") : texto, REXCVAR_GET(nfsmw_audio_motor_suelo),
                         g_subidas.exchange(0, std::memory_order_relaxed),
                         g_en_pausa.exchange(0, std::memory_order_relaxed));
}

}  // namespace

// Called by the hooks of sub_821F74B0 and sub_821F7118 in nfsmw_audio_motor_sonda.cpp (the only ones: they also carry
// the curve fix, nfsmw_audio_motor_curva_arreglo), before the original.
void Medir(uint8_t* base, uint32_t objeto, uint32_t tipo) {
  if (g_activa < 0) [[unlikely]]
    g_activa = REXCVAR_GET(nfsmw_audio_motor_medida) ? 1 : 0;
  if (g_activa == 0 || objeto == 0 || objeto >= 0xE0000000u)
    return;
  const uint32_t salidas = Leer32(base, objeto + 16);
  if (salidas == 0 || salidas >= 0xE0000000u)
    return;
  const uint32_t vol = Leer32(base, salidas + 4) & 0x7FFFu;
  Objeto* o = nullptr;
  for (Objeto& c : g_objetos) {
    uint32_t dir = c.direccion.load(std::memory_order_relaxed);
    if (dir == objeto) {
      o = &c;
      break;
    }
    if (dir == 0 && c.direccion.compare_exchange_strong(dir, objeto, std::memory_order_relaxed)) {
      c.tipo.store(tipo, std::memory_order_relaxed);
      c.jugador.store(EsDelJugador(base, objeto), std::memory_order_relaxed);
      o = &c;
      break;
    }
  }
  if (o) {
    o->llamadas.fetch_add(1, std::memory_order_relaxed);
    o->suma.fetch_add(vol, std::memory_order_relaxed);
    uint32_t v = o->minimo.load(std::memory_order_relaxed);
    while (vol < v && !o->minimo.compare_exchange_weak(v, vol, std::memory_order_relaxed)) {
    }
    v = o->maximo.load(std::memory_order_relaxed);
    while (vol > v && !o->maximo.compare_exchange_weak(v, vol, std::memory_order_relaxed)) {
    }
  }
  Informe();
}

// Called by the same hooks, after Medir (which so sees what the game leaves) and before the original.
/*
 * In the pause the game also silences the engine through the dynamic mix (SFXCTL_MasterVol: SetDMIX_Input(6, 0x7fff)
 * if g_EAXIsPaused()), and the floor raised it again; the same with a video (input 7). The pause freezes the
 * simulation: the rpm of the engine's controller ([[object+64]+184]) stay exactly the same. With 3 updates in a row
 * without a change, or in a cutscene ([0x82C5E750] != 0), there is no floor: the game rules. The same can happen at
 * a real standstill at idle, and then the game rules too.
 *
 * In split screen there are two engines: the pause is read from the game (kEstadosSonido) and the previous rpm are kept
 * for each engine. With one variable for both, the rpm of one car were compared with the other's and never matched.
 */
namespace {
struct Rpm {
  uint32_t controlador = 0;
  uint32_t previa = 0;
  int iguales = 0;
};
Rpm g_rpm[4];  // the engines of both players; with more, the oldest slot is used again
int g_rpm_siguiente = 0;

// How many updates in a row this engine has had the same rpm.
int RpmIguales(uint32_t controlador, uint32_t rpm) {
  for (Rpm& r : g_rpm) {
    if (r.controlador != controlador)
      continue;
    r.iguales = rpm == r.previa ? r.iguales + 1 : 0;
    r.previa = rpm;
    return r.iguales;
  }
  g_rpm[g_rpm_siguiente] = {controlador, rpm, 0};
  g_rpm_siguiente = (g_rpm_siguiente + 1) % int(std::size(g_rpm));
  return 0;
}
}  // namespace

void Suelo(uint8_t* base, uint32_t objeto) {
  const int32_t suelo = REXCVAR_GET(nfsmw_audio_motor_suelo);
  if (suelo <= 0 || objeto == 0 || objeto >= 0xE0000000u || !EsDelJugador(base, objeto))
    return;
  const uint32_t ctl = Leer32(base, objeto + 64);
  if (ctl == 0 || ctl >= 0xE0000000u)
    return;
  const int iguales = RpmIguales(ctl, Leer32(base, ctl + 184));
  if (Leer32(base, kEstadosSonido) & kEnPausa) {
    g_en_pausa.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (iguales >= 3 || Leer32(base, 0x82C5E750u) != 0)
    return;
  const uint32_t salidas = Leer32(base, objeto + 16);
  if (salidas == 0 || salidas >= 0xE0000000u)
    return;
  /*
   * The outputs go two by two per 32-bit word. GetDMixOutput(i) reads word i >> 1, the low half if i is even and the
   * high one if it is odd (PowerPC of sub_821F69E0 and sub_821F74B0): 0 = azimuth (low of +0), 1 = AEMS volume, the
   * main engine (high of +0), 2 = Ginsu volume (low of +4), 3 = the transmission's volume (high of +4), 4 = PITCH in
   * cents (low of +8), 5 = low pass (high of +8). Only the engine's two volumes are raised.
   */
  const uint32_t w0 = Leer32(base, salidas);
  if (((w0 >> 16) & 0x7FFFu) < uint32_t(suelo)) {  // 1: volumen AEMS
    Escribir32(base, salidas, (w0 & 0x8000FFFFu) | (uint32_t(suelo) << 16));
    g_subidas.fetch_add(1, std::memory_order_relaxed);
  }
  const uint32_t w1 = Leer32(base, salidas + 4);
  if ((w1 & 0x7FFFu) < uint32_t(suelo)) {  // 2: volumen Ginsu
    Escribir32(base, salidas + 4, (w1 & ~0x7FFFu) | uint32_t(suelo));
    g_subidas.fetch_add(1, std::memory_order_relaxed);
  }
}

}  // namespace nfsmw::audio_motor_mezcla

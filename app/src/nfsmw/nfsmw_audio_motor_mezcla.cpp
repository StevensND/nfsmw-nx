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
#include <cmath>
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

/*
 * ENGINE VOLUME IN dB, a menu option like the music one. The three engine volume outputs (1 AEMS, 2 Ginsu and
 * 3 transmission) of EVERY car are multiplied by this gain after the floor, capped at 32767 (a boost can't go past it).
 */
REXCVAR_DEFINE_DOUBLE(nfsmw_audio_motor_ganancia_db, 0.0, "Audio",
                      "Subida o bajada del sonido de los motores de los coches, en dB (0 = como el juego). La subida "
                      "tiene tope: no pasa del maximo de la mezcla del juego")
    .range(-10.0, 10.0);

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
std::atomic<uint64_t> g_en_camara_lenta{0};  // times the floor stood aside for the Speedbreaker (last 10 s)  // times the floor did nothing because the game was paused (last 10 s)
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
                         "hibrido, c clasico, J el jugador):{}; suelo del jugador {}, {} salidas subidas, {} en pausa sin subir, {} en "
                         "camara lenta sin subir; ganancia de los motores {:+.1f} dB",
                         texto.empty() ? std::string(" ninguno") : texto, REXCVAR_GET(nfsmw_audio_motor_suelo),
                         g_subidas.exchange(0, std::memory_order_relaxed),
                         g_en_pausa.exchange(0, std::memory_order_relaxed),
                         g_en_camara_lenta.exchange(0, std::memory_order_relaxed),
                         REXCVAR_GET(nfsmw_audio_motor_ganancia_db));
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

/*
 * The floor used to be applied after everything that lowers the engine through the dynamic mix, and it overrode:
 *  - the car volume bar of the game's audio options and the master volume. SFXCTL_MasterVol::UpdateParams
 *    (sub_821D3528) sets mix inputs 4 and 5 to 1 - MasterVol * CarVol * f, and the nDMixOut the floor raises comes
 *    from there. The floor is now scaled by MasterVol * CarVol: with both bars at the top it is the same as before,
 *    at half a bar it is half, and with the bar at 0 there is no floor.
 *  - the Speedbreaker. LocalPlayer::SetGameBreaker sends EPursuitBreaker, which sets the sound mode
 *    SND_PURSUITBREAKER (10), and SFXCTL_MasterVol sets input 8 to 0x7fff to lower the engine. In that mode there is
 *    no floor: the game decides, as on the Xbox.
 * g_pEAXSound is at 0x82A2BFFC (next to g_ActiveCtlStates); m_pCurAudioSettings at +36 (sub_821B7928, GetMasterVolume,
 * and sub_821D3528 read it like this): MasterVol at +0 and CarVol at +24 (AudioSettings, FEDatabase.hpp);
 * m_eSndGameMode at +112 (sub_821D3528 compares +112 and +116, the previous mode, with 10).
 */
namespace {
constexpr uint32_t kEAXSound = 0x82A2BFFC;
constexpr uint32_t kOffAjustes = 36;
constexpr uint32_t kOffModoSonido = 112;
constexpr uint32_t kModoCamaraLenta = 10;  // SND_PURSUITBREAKER

float LeerFloat(const uint8_t* base, uint32_t direccion) {
  const uint32_t v = Leer32(base, direccion);
  float f;
  std::memcpy(&f, &v, sizeof(f));
  return f;
}

// The floor's factor from the master and car volumes of the game's audio options (0-1), or -1 in the Speedbreaker.
float FactorSuelo(const uint8_t* base) {
  const uint32_t eax = Leer32(base, kEAXSound);
  if (eax == 0 || eax >= 0xE0000000u)
    return 1.0f;
  if (Leer32(base, eax + kOffModoSonido) == kModoCamaraLenta)
    return -1.0f;
  const uint32_t ajustes = Leer32(base, eax + kOffAjustes);
  if (ajustes == 0 || ajustes >= 0xE0000000u)
    return 1.0f;
  const float f = LeerFloat(base, ajustes + 0) * LeerFloat(base, ajustes + 24);
  return f >= 0.0f && f <= 1.0f ? f : (f > 1.0f ? 1.0f : 0.0f);  // NaN or negative: no floor
}

/*
 * The gain multiplies, and it isn't known whether the game writes the outputs again on every update: if it didn't,
 * multiplying what is in memory would stack the gain frame after frame. So for each output word we keep what the game
 * left and what we wrote: if our value is still there, we start again from the game's. Only the thread that updates
 * the engines comes here (like g_rpm).
 */
struct Palabra {
  uint32_t direccion = 0;
  uint32_t del_juego = 0;
  uint32_t escrita = 0;
};
Palabra g_palabras[32];
int g_palabras_siguiente = 0;

uint32_t LeerDelJuego(const uint8_t* base, uint32_t direccion, Palabra*& p) {
  const uint32_t v = Leer32(base, direccion);
  for (Palabra& c : g_palabras) {
    if (c.direccion == direccion) {
      p = &c;
      if (v != c.escrita)
        c.del_juego = v;
      return c.del_juego;
    }
  }
  p = &g_palabras[g_palabras_siguiente];
  g_palabras_siguiente = (g_palabras_siguiente + 1) % int(std::size(g_palabras));
  *p = {direccion, v, v};
  return v;
}

void EscribirPalabra(uint8_t* base, Palabra* p, uint32_t valor) {
  p->escrita = valor;
  if (valor != Leer32(base, p->direccion))
    Escribir32(base, p->direccion, valor);
}

uint32_t ConGanancia(uint32_t v, float ganancia) {
  const float r = float(v) * ganancia + 0.5f;
  return r >= 32767.0f ? 32767u : uint32_t(r);
}

int32_t SueloDelJugador(uint8_t* base, uint32_t objeto, int32_t suelo) {
  if (suelo <= 0 || !EsDelJugador(base, objeto))
    return 0;
  const uint32_t ctl = Leer32(base, objeto + 64);
  if (ctl == 0 || ctl >= 0xE0000000u)
    return 0;
  const int iguales = RpmIguales(ctl, Leer32(base, ctl + 184));
  if (Leer32(base, kEstadosSonido) & kEnPausa) {
    g_en_pausa.fetch_add(1, std::memory_order_relaxed);
    return 0;
  }
  if (iguales >= 3 || Leer32(base, 0x82C5E750u) != 0)
    return 0;
  const float factor = FactorSuelo(base);
  if (factor < 0.0f) {
    g_en_camara_lenta.fetch_add(1, std::memory_order_relaxed);
    return 0;
  }
  return int32_t(float(suelo) * factor + 0.5f);
}
}  // namespace

void Suelo(uint8_t* base, uint32_t objeto) {
  if (objeto == 0 || objeto >= 0xE0000000u)
    return;
  const double ganancia_db = REXCVAR_GET(nfsmw_audio_motor_ganancia_db);
  const int32_t suelo = SueloDelJugador(base, objeto, REXCVAR_GET(nfsmw_audio_motor_suelo));
  if (suelo <= 0 && ganancia_db == 0.0)
    return;
  const uint32_t salidas = Leer32(base, objeto + 16);
  if (salidas == 0 || salidas >= 0xE0000000u)
    return;
  const float ganancia = float(std::pow(10.0, ganancia_db / 20.0));
  /*
   * The outputs go two by two per 32-bit word. GetDMixOutput(i) reads word i >> 1, the low half if i is even and the
   * high one if it is odd (PowerPC of sub_821F69E0 and sub_821F74B0): 0 = azimuth (low of +0), 1 = AEMS volume, the
   * main engine (high of +0), 2 = Ginsu volume (low of +4), 3 = the transmission's volume (high of +4), 4 = PITCH in
   * cents (low of +8), 5 = low pass (high of +8). The floor raises the engine's two volumes; the gain also takes the
   * transmission.
   */
      Palabra* p0 = nullptr;
  Palabra* p1 = nullptr;
  const uint32_t w0 = LeerDelJuego(base, salidas, p0);
  const uint32_t w1 = LeerDelJuego(base, salidas + 4, p1);
  uint32_t aems = (w0 >> 16) & 0x7FFFu;  // 1: AEMS volume
  uint32_t ginsu = w1 & 0x7FFFu;         // 2: Ginsu volume
  uint32_t trans = (w1 >> 16) & 0x7FFFu; // 3: transmission volume
  if (aems < uint32_t(suelo)) {
    aems = uint32_t(suelo);
    g_subidas.fetch_add(1, std::memory_order_relaxed);
  }
  if (ginsu < uint32_t(suelo)) {
    ginsu = uint32_t(suelo);
    g_subidas.fetch_add(1, std::memory_order_relaxed);
  }
  if (ganancia_db != 0.0) {
    aems = ConGanancia(aems, ganancia);
    ginsu = ConGanancia(ginsu, ganancia);
    trans = ConGanancia(trans, ganancia);
  }
  EscribirPalabra(base, p0, (w0 & 0x8000FFFFu) | (aems << 16));
  EscribirPalabra(base, p1, (w1 & 0x80008000u) | (trans << 16) | ginsu);
}

}  // namespace nfsmw::audio_motor_mezcla

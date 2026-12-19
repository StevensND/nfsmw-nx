//nfsmw - the engine's acceleration sound that fades by itself: the rpm change shared out over time.
//
// WHY
//   The engine's acceleration layer ("Ac") drops out for 0.3 to 1.3 s at a time, often with steady rpm near the cut-off
//   (~6,000 rpm). At each audio update sub_821CEF88 computes the rpm change since the last one (rpm now minus the saved
//   rpm, in obj+172) and puts it in a moving average (sub_823C5EF8 adds a sample; sub_823C5FE0 resets it by filling it).
//   The engine's weights and gains come from that average (sub_821CF1D0, sub_821CF770): if it turns negative, the game
//   thinks the car decelerates, lowers Ac to 240 and raises the deceleration layer ("Dc").
//   The audio runs at 30 Hz in steps of 1/30 s of game (nfsmw_audio_motor_sonda.cpp, "even steps"), but the rpm only
//   changes once a physics frame. With hitches, a 50-70 ms frame makes 2-3 audio steps: the first sees ALL of the
//   frame's change at once and the others see zero. On the Xbox 360, at exactly 30 FPS, each step sees 1/30 s of change.
//
// WHAT IT DOES
//   Only in the calls to those two functions that come from sub_821CEF88 (by their return address) and only inside the
//   30 Hz loop with even steps, it shares the change among the steps by the game time it really spans: each step gets
//   slope x step / pending_time (at most all that is pending) and the rest goes to the next step. The sum of what enters
//   the average is exactly the sum of the real changes; at exactly 30 FPS (one step per 1/30 s frame) nothing changes.
//   The game's other 18 calls to that filter are not touched, nor what the game stores (obj+172 and obj+176 are still
//   the real change). nfsmw_audio_motor_tiempo = false turns it off.

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include <algorithm>
#include <cstdint>

#include "nfsmw_informe_diferido.h"

// OFF by default. Measured on the console it never applied (the engine is not updated inside the main thread's 30 Hz
// loop), and the theory was wrong: the game moves in fixed steps of 1/30 s a frame, so the rpm change per update is
// already that of the Xbox 360.
REXCVAR_DEFINE_BOOL(nfsmw_audio_motor_tiempo, false, "NFSMW",
                    "Motor: el cambio de revoluciones de cada fotograma se reparte entre los pasos de audio de 1/30 s "
                    "que abarca, como a 30 FPS en la 360; sin esto, a menos FPS o con tirones el sonido de aceleración "
                    "se apaga solo");

// Published by the 30 Hz loop (nfsmw_audio_motor_sonda.cpp, hook of sub_821B93A0). Main thread only.
namespace nfsmw::audio_motor_tiempo {
extern uint64_t g_fotograma;
extern double g_dt_fotograma;
extern double g_paso;
extern bool g_pasos_validos;
extern bool g_dentro;
}  // namespace nfsmw::audio_motor_tiempo

namespace {

using namespace nfsmw::audio_motor_tiempo;

// Return addresses of sub_821CEF88's calls to the filter (ctx.lr = next instruction).
constexpr uint32_t kRetornoReinicioA = 0x821CF020;  // sub_823C5FE0 with obj+172
constexpr uint32_t kRetornoReinicioB = 0x821CF068;  // sub_823C5FE0 with obj+176
constexpr uint32_t kRetornoReinicioC = 0x821CF088;  // sub_823C5FE0 with |obj+172|
constexpr uint32_t kRetornoMuestra = 0x821CF0B4;    // sub_823C5EF8 (obj+172, obj+176 o su valor absoluto)

// What is pending for each filter (one a car with engine sound). Main thread only: no lock.
struct Pendiente {
  uint32_t filtro = 0;
  uint64_t fotograma = 0;
  double cambio = 0.0;  // part of the rpm change that has not entered the average yet
  double tiempo = 0.0;  // game time that change spans and the steps have not covered yet
};
Pendiente g_pendientes[32];
uint32_t g_siguiente = 0;  // to reuse entries in order when they fill up (new cars after a load)

uint64_t g_repartidas = 0, g_llamadas = 0, g_fotograma_informe = 0;

Pendiente &De(uint32_t filtro) {
  for (Pendiente &p : g_pendientes)
    if (p.filtro == filtro)
      return p;
  Pendiente &p = g_pendientes[g_siguiente++ & 31];
  p = Pendiente{};
  p.filtro = filtro;
  return p;
}

void Repartir(PPCContext &ctx) {
  static const bool activo = REXCVAR_GET(nfsmw_audio_motor_tiempo);
  if (!activo || !g_dentro || !g_pasos_validos)
    return;
  const uint32_t retorno = uint32_t(ctx.lr);
  if (retorno != kRetornoMuestra && retorno != kRetornoReinicioA && retorno != kRetornoReinicioB &&
      retorno != kRetornoReinicioC)
    return;
  const double paso = g_paso;
  if (!(paso > 0.0))
    return;  // pause (dt 0): nothing to share
  Pendiente &p = De(ctx.r3.u32);
  if (p.fotograma != g_fotograma) {  // first audio step of this frame for this filter
    // More than ~1 s without seeing this filter (a load, a new car at the same address): carry nothing old.
    if (g_fotograma - p.fotograma > 30) {
      p.cambio = 0.0;
      p.tiempo = 0.0;
    }
    p.fotograma = g_fotograma;
    p.tiempo = std::min(p.tiempo + std::max(g_dt_fotograma, 0.0), 0.5);
  }
  // A reset (sub_823C5FE0) starts a new average in another engine state: what was pending from the old one is dropped
  // and only this step's change is shared.
  if (uint32_t(ctx.lr) != kRetornoMuestra)
    p.cambio = 0.0;
  p.cambio += ctx.f1.f64;
  const double parte = p.tiempo > paso ? paso / p.tiempo : 1.0;
  const double entra = p.cambio * parte;
  p.cambio -= entra;
  p.tiempo = std::max(0.0, p.tiempo - paso);
  if (p.tiempo == 0.0)
    p.cambio = 0.0;  // all the time is covered: carry no rounding remainder
  ++g_llamadas;
  if (parte < 1.0)
    ++g_repartidas;
  ctx.f1.f64 = double(float(entra));
  if (g_fotograma - g_fotograma_informe >= 300) {  // ~10 s at 30 FPS; the deferred report does not write from here
    if (g_fotograma_informe != 0)
      NFSMW_INFORME_DIFERIDO("[motor_tiempo] ultimos {} fotogramas: {} muestras del motor, {} repartidas en el tiempo",
                             g_fotograma - g_fotograma_informe, g_llamadas, g_repartidas);
    g_fotograma_informe = g_fotograma;
    g_llamadas = g_repartidas = 0;
  }
}

}  // namespace

REX_EXTERN(__imp__sub_823C5EF8);
REX_HOOK_RAW(sub_823C5EF8) {
  Repartir(ctx);
  __imp__sub_823C5EF8(ctx, base);
}

REX_EXTERN(__imp__sub_823C5FE0);
REX_HOOK_RAW(sub_823C5FE0) {
  Repartir(ctx);
  __imp__sub_823C5FE0(ctx, base);
}

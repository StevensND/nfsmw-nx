// nfsmw - fixes for bugs of the original game.
//
// Three bugs the Xbox 360 version already had. Other projects describe them (SpeedBreaker 0.2.8 and the patches it takes
// them from); this is written apart, over the code of the Spanish PAL disc the NRO carries.
//
//  1. The police control (sub_820EDCC8) walks a list of cars (r7: +4 start, +12 count) and calls entry +0x80 of each one's
//     virtual table (0x820EDFE8). A car already destroyed is left with the abstract class's table, with _purecall in that
//     entry: the game closes.
//  2. The notice of a screen change (sub_822AA798) walks the list of listeners 0x82C6F08C until the pointer equals the
//     end. If a listener leaves the list while it is being told, the end moves back, the pointer jumps over it and the
//     loop goes on over memory that is not the list's. Parts of the HUD come and go during pursuits.
//  3. The simulation's clock ([0x82A153B8], stepped in sub_824682B0) is a float each step is added to: the larger it
//     grows, the more the sum is rounded and the further the race timers drift in a long session.
//
// The three functions are called directly: tools/post_codegen.py gives those calls back to the hook, and
// tools/hook_bypass_check.py says if one goes round it.

#include <algorithm>
#include <cstdint>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "generated/renut_pch.h"  // REX_CALL_INDIRECT_FUNC
#include "nfsmw_audio_nativo.h"

REXCVAR_DEFINE_BOOL(nfsmw_arreglo_persecucion, true, "NFSMW",
                    "Evita dos cierres del juego original en las persecuciones: un control policial con un coche ya "
                    "destruido y una parte del HUD que desaparece mientras se la avisa. false: como el original");
REXCVAR_DEFINE_BOOL(nfsmw_arreglo_reloj, true, "NFSMW",
                    "El reloj de la simulacion no se desvia en las sesiones largas. false: como el original");

namespace {

using nfsmw::audio_nativo::Escribir32;
using nfsmw::audio_nativo::EscribirFloat;
using nfsmw::audio_nativo::Leer32;
using nfsmw::audio_nativo::LeerFloat;

constexpr uint32_t kPureCall = 0x826B89E8;       // _purecall
constexpr uint32_t kOyentes = 0x82C6F08C;        // +4 inicio, +12 cantidad
constexpr uint32_t kReloj = 0x82A153B8;          // float: seconds of simulation
constexpr uint32_t kVueltaDelPaso = 0x8246847C;  // return address of the call after the sum, in sub_824682B0

// A car of which only the abstract class is left.
bool CocheDestruido(uint8_t* base, uint32_t coche) {
  if (!coche) return true;
  const uint32_t tabla = Leer32(base, coche);
  return !tabla || Leer32(base, tabla + 0x80) == kPureCall;
}

std::vector<uint32_t> LeerLista(uint8_t* base, uint32_t lista) {
  const uint32_t inicio = Leer32(base, lista + 4), n = Leer32(base, lista + 12);
  std::vector<uint32_t> v(n);
  for (uint32_t i = 0; i < n; ++i) v[i] = Leer32(base, inicio + 4 * i);
  return v;
}

}  // namespace

// The police control. While the original runs the list has only the cars alive; on return it is as it was.
REX_EXTERN(__imp__sub_820EDCC8);
REX_HOOK_RAW(sub_820EDCC8) {
  const uint32_t lista = ctx.r7.u32;
  if (!lista || !REXCVAR_GET(nfsmw_arreglo_persecucion)) {
    __imp__sub_820EDCC8(ctx, base);
    return;
  }
  const uint32_t inicio = Leer32(base, lista + 4), n = Leer32(base, lista + 12);
  bool alguno = false;
  for (uint32_t i = 0; i < n && !alguno; ++i) alguno = CocheDestruido(base, Leer32(base, inicio + 4 * i));
  if (!alguno) {
    __imp__sub_820EDCC8(ctx, base);
    return;
  }
  const std::vector<uint32_t> todos = LeerLista(base, lista);
  uint32_t vivos = 0;
  for (uint32_t coche : todos) {
    if (!CocheDestruido(base, coche)) Escribir32(base, inicio + 4 * vivos++, coche);
  }
  Escribir32(base, lista + 12, vivos);
  REXLOG_INFO("[arreglos] control policial: {} de {} coches ya destruidos, fuera", n - vivos, n);
  __imp__sub_820EDCC8(ctx, base);
  for (uint32_t i = 0; i < n; ++i) Escribir32(base, inicio + 4 * i, todos[i]);
  Escribir32(base, lista + 12, n);
}

// The notice to the listeners. With no change in the list, the same order and the same calls as the original. If it changes
// during a call, it goes on with those in it that have not been told yet (the newly arrived too).
REX_EXTERN(__imp__sub_822AA798);
REX_HOOK_RAW(sub_822AA798) {
  if (!REXCVAR_GET(nfsmw_arreglo_persecucion)) {
    __imp__sub_822AA798(ctx, base);
    return;
  }
  const uint64_t vuelta = ctx.lr;
  std::vector<uint32_t> lista = LeerLista(base, kOyentes), avisados;
  bool cambiada = false;
  for (size_t i = 0; i < lista.size();) {
    const uint32_t oyente = lista[i];
    if (cambiada && std::find(avisados.begin(), avisados.end(), oyente) != avisados.end()) {
      ++i;
      continue;
    }
    avisados.push_back(oyente);
    ctx.r3.u64 = oyente;
    ctx.lr = 0x822AA7E0;
    const uint32_t destino = Leer32(base, Leer32(base, oyente) + 12);
    REX_CALL_INDIRECT_FUNC(destino);
    std::vector<uint32_t> ahora = LeerLista(base, kOyentes);
    if (ahora == lista) {
      ++i;
      continue;
    }
    if (ahora.size() < lista.size()) {
      REXLOG_INFO("[arreglos] aviso de pantalla: la lista pasa de {} a {} oyentes a mitad", lista.size(), ahora.size());
    }
    lista = std::move(ahora);
    cambiada = true;
    i = 0;
  }
  ctx.lr = vuelta;
}

// The first thing the simulation's step calls after adding f1 to the clock. The count is kept in double and the game gets it
// rounded. If the clock is not the last value set plus the step, the game has changed it: it goes on from the game's.
REX_EXTERN(__imp__sub_824677C0);
REX_HOOK_RAW(sub_824677C0) {
  if (uint32_t(ctx.lr) == kVueltaDelPaso && REXCVAR_GET(nfsmw_arreglo_reloj)) {
    static double exacto = 0.0;
    static float puesto = 0.0f;
    const float paso = float(ctx.f1.f64), reloj = LeerFloat(base, kReloj);
    exacto = reloj == puesto + paso ? exacto + double(paso) : double(reloj);
    puesto = float(exacto);
    if (puesto != reloj) EscribirFloat(base, kReloj, puesto);
  }
  __imp__sub_824677C0(ctx, base);
}

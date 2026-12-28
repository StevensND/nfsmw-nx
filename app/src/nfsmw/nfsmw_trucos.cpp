//nfsmw - the cheat menu (L + R + Left): heat, money, bounty, never busted, and the busted, evade and cooldown timers.
//
// The rows only ask: the game's memory is touched by the game's own thread, once per frame (EnFotograma). Nothing that
// was asked for once is remembered; never busted and the multipliers are keys of the player's file, which change nothing
// by default.
// Before the first cheat of each session the saves are copied (nfsmw_copias_partidas.h). If they cannot be, nothing is
// done.
//
// The addresses are the Spanish edition's, as everywhere here (nfsmw_ediciones.cpp puts the others in its place):
//  - money: the front end's database (0x82A2C684) -> +16, player 1's profile -> +188, a u32. It is the field the
//    Underground 2 bonus adds its 10,000 to (sub_8228A7A8). The script command AwardCash is not used: it adds to the
//    score of the event being raced.
//  - bounty: the script commands AwardPlayerBounty (sub_82366AE0) and GetPlayerBounty (sub_82366C68). The first does
//    nothing without a career car in the world.
//  - heat: the script command SetWorldHeat (sub_82367A20, f1). It is read from the car's IPerpetrator (its interface
//    id is 0x820E3E88): its GetHeat, sub_82106C70, is `lfs f1,28(r3)`.
//  - never busted: the pursuit's update (sub_82117950) adds +288 to the busted meter at +284 and compares it with its
//    limit. The script command PreventPlayerBeingBusted only sets the meter to 0 once; here it is done before every
//    update, in the pursuits whose target is a player (sub_82117860, on the interface at +64).
//  - the multipliers: the pursuit's update reads its rules from the heat level's data (the IPerpetrator's +64; its
//    record at +8), so they are changed there for the length of that call and put back:
//      record +120: how long the heat takes to go up a level (it goes up all the time, in proportion to the time);
//      record +144: how long the player has to be out of sight to get away, the evade time included;
//      BustSpeed (sub_820E2E38; km/h): the player is only being busted below this speed.
//    The busted meter's limit is 5; the task at +76 (every 4th step) works out what it goes up by (+288), the one at +80
//    (every step) adds it. Here it is scaled for the second one's call.
//  - evade: the police lose the player, and the cooldown starts, after 7 seconds unseen (+360). The 7 is a constant in
//    read-only memory, so it is the clock that is scaled: up to 7 it runs at another speed, and from there on at the
//    game's, which leaves the cooldown its own length. The update adds the time to it and then takes the shortest of
//    the cops' own clocks (sub_820E9418), so those are scaled too during that call.
//  - the heat only goes down in steps, never with time: ten functions (sub_822CE898 ...) multiply the heat of a career
//    car's record (+12) by a factor, after some events and with the changes made to the car.
#include "nfsmw_trucos.h"

#include "nfsmw_copias_partidas.h"
#if defined(NFSMW_MOTOR_BASE)
#include "../game_menu.h"
#include "../game_menu_text.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <utility>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging/macros.h>
#include <rex/ppc/context.h>

REXCVAR_DEFINE_BOOL(nfsmw_trucos_nunca_detenido, false, "NFSMW",
                    "Cheat menu (L+R+Left): the police can never bust the player");
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_tiempo_detencion, 1.0, "NFSMW",
                      "Cheat menu: the time it takes to be busted, times this (1: the game's, 5 seconds)")
    .range(0.1, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_velocidad_detencion, 1.0, "NFSMW",
                      "Cheat menu: the speed under which the player can be busted, times this (1: the game's)")
    .range(0.1, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_tiempo_huida, 1.0, "NFSMW",
                      "Cheat menu: the time unseen before the police lose the player and the cooldown starts, times this (1: "
                      "the game's, 7 seconds)")
    .range(0.1, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_tiempo_enfriamiento, 1.0, "NFSMW",
                      "Cheat menu: how long the cooldown of a pursuit lasts, times this (1: the game's)")
    .range(0.1, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_subida_calor, 1.0, "NFSMW",
                      "Cheat menu: how fast the heat goes up in a pursuit, times this (1: the game's; 0: it does not)")
    .range(0.0, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_bajada_calor, 1.0, "NFSMW",
                      "Cheat menu: how much the heat goes down each time it does, times this (1: the game's; 0: it does "
                      "not)")
    .range(0.0, 10.0);

REX_EXTERN(__imp__sub_82366AE0);  // AwardPlayerBounty(r3)
REX_EXTERN(__imp__sub_82366C68);  // GetPlayerBounty() -> r3
REX_EXTERN(__imp__sub_82367A20);  // SetWorldHeat(f1)
REX_EXTERN(__imp__sub_82366FB0);  // player r3's car -> r3
REX_EXTERN(__imp__sub_8231AF38);  // (r3: an object's interfaces, r4: an id) -> r3, the interface or 0
REX_EXTERN(__imp__sub_82117860);  // IPursuit: is its target a player? -> r3
REX_EXTERN(__imp__sub_82117950);  // the pursuit's update
REX_EXTERN(__imp__sub_820E9418);  // a cop's time since it last saw its target -> f1
REX_EXTERN(__imp__sub_820E2E38);  // (r3: a heat level's data) -> r3, where its BustSpeed is

namespace nfsmw::trucos {
namespace {

using Reloj = std::chrono::steady_clock;

constexpr uint32_t kEstadoJuego = 0x82A39AD8;
constexpr uint32_t kEstadoEnMundo = 6;  // driving: a race or the free roam
constexpr uint32_t kBaseDatos = 0x82A2C684;
constexpr uint32_t kDineroEnPerfil = 188;
constexpr uint32_t kMetricoEnPerfil = 67;  // the game's units option: 1 = km/h, 0 = mph
constexpr uint32_t kDineroMaximo = 999'999'999;
constexpr uint32_t kIdPerpetrador = 0x820E3E88;
constexpr uint32_t kLeerCalor = 0x82106C70;
constexpr uint32_t kLeerNivel = 0x820E92B0;   // IPerpetrator +16: lwz r3,64(r3)
constexpr uint32_t kSinDato = 0x82C5F590;     // the zeros the game reads when an attribute is missing
constexpr uint32_t kSubidaEnNivel = 120, kHuidaEnNivel = 144;
constexpr double kPerdido = 7.0;  // seconds unseen until the police lose the player
constexpr int kCalorMinimo = 10, kCalorMaximo = 50;  // in tenths

enum class Aviso { kNinguno, kConduciendo, kSinPartida, kSinCopia };

// What the menu asks for (0: nothing).
std::atomic<int64_t> g_mas_dinero{0};
std::atomic<int64_t> g_mas_recompensa{0};
std::atomic<int> g_calor_pedido{0};  // in tenths
// What the game has now, read while the menu is open (-1: not known).
std::atomic<int64_t> g_dinero{-1};
std::atomic<int64_t> g_recompensa{-1};
std::atomic<int> g_calor_x10{-1};
std::atomic<float> g_kmh{-1.0f};  // the heat level's BustSpeed, without the multiplier
std::atomic<bool> g_metrico{true};
std::atomic<float> g_enfriamiento{-1.0f};  // the heat level's cooldown in seconds, without the multiplier
// The evade multiplier while the player's pursuit is being updated; 1 the rest of the time.
std::atomic<double> g_escala_evasion{1.0};
std::atomic<int> g_mirando{0};  // frames left to keep reading
// The message in place of the rows' help, and until when.
std::atomic<Aviso> g_aviso{Aviso::kNinguno};
std::atomic<int64_t> g_aviso_hasta{0};

int64_t AhoraMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Reloj::now().time_since_epoch()).count();
}

void Avisar(Aviso aviso) {
  g_aviso_hasta.store(AhoraMs() + 6000, std::memory_order_relaxed);
  g_aviso.store(aviso, std::memory_order_release);
}

uint32_t Leer32(const uint8_t* base, uint32_t dir) {
  uint32_t v;
  std::memcpy(&v, base + dir, sizeof(v));
  return __builtin_bswap32(v);
}

void Escribir32(uint8_t* base, uint32_t dir, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(base + dir, &v, sizeof(v));
}

float LeerF32(const uint8_t* base, uint32_t dir) {
  const uint32_t v = Leer32(base, dir);
  float f;
  std::memcpy(&f, &v, sizeof(f));
  return f;
}

void EscribirF32(uint8_t* base, uint32_t dir, float f) {
  uint32_t v;
  std::memcpy(&v, &f, sizeof(v));
  Escribir32(base, dir, v);
}

// A number of the game's changed while this lives, and put back.
class Prestado {
 public:
  Prestado() = default;
  Prestado(const Prestado&) = delete;
  Prestado& operator=(const Prestado&) = delete;
  ~Prestado() {
    if (dir_) Escribir32(base_, dir_, antes_);
  }
  void Multiplicar(uint8_t* base, uint32_t dir, double por) {
    if (!dir || dir == kSinDato || por == 1.0) return;
    const float valor = LeerF32(base, dir);
    if (!std::isfinite(valor) || valor <= 0.0f) return;
    Poner(base, dir, double(valor) * por);
  }
  void Poner(uint8_t* base, uint32_t dir, double valor) {
    base_ = base;
    dir_ = dir;
    antes_ = Leer32(base, dir);
    EscribirF32(base, dir, float(std::min(valor, 1.0e9)));
  }

 private:
  uint8_t* base_ = nullptr;
  uint32_t dir_ = 0, antes_ = 0;
};

// Calls a game function in the middle of another one: the volatile registers that carry arguments are put back.
uint32_t Llamar(PPCContext& ctx, uint8_t* base, void (*funcion)(PPCContext&, uint8_t*), uint32_t a = 0, uint32_t b = 0,
                double f = 0.0) {
  const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64, r6 = ctx.r6.u64;
  const uint64_t r7 = ctx.r7.u64, r8 = ctx.r8.u64, r9 = ctx.r9.u64, r10 = ctx.r10.u64;
  const uint64_t lr = ctx.lr;
  const double f1 = ctx.f1.f64;
  ctx.r3.u64 = a;
  ctx.r4.u64 = b;
  ctx.f1.f64 = f;
  rex::ppc::CallGuest(funcion, ctx, base);
  const uint32_t resultado = ctx.r3.u32;
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  ctx.r5.u64 = r5;
  ctx.r6.u64 = r6;
  ctx.r7.u64 = r7;
  ctx.r8.u64 = r8;
  ctx.r9.u64 = r9;
  ctx.r10.u64 = r10;
  ctx.lr = lr;
  ctx.f1.f64 = f1;
  return resultado;
}

// A car's IPerpetrator, or 0. Only the class whose fields are known.
uint32_t Perpetrador(PPCContext& ctx, uint8_t* base, uint32_t coche) {
  const uint32_t interfaces = coche ? Leer32(base, coche + 4) : 0;
  if (!interfaces) return 0;
  const uint32_t perpetrador = Llamar(ctx, base, __imp__sub_8231AF38, interfaces, kIdPerpetrador);
  if (!perpetrador) return 0;
  const uint32_t tabla = Leer32(base, perpetrador);
  return Leer32(base, tabla + 4) == kLeerCalor && Leer32(base, tabla + 16) == kLeerNivel ? perpetrador : 0;
}

// Player 1's, or 0 without a car in the world.
uint32_t PerpetradorJugador1(PPCContext& ctx, uint8_t* base) {
  return Perpetrador(ctx, base, Llamar(ctx, base, __imp__sub_82366FB0));
}

// Player 1's heat, or a negative number without a car in the world.
float Calor(PPCContext& ctx, uint8_t* base) {
  const uint32_t perpetrador = PerpetradorJugador1(ctx, base);
  if (!perpetrador) return -1.0f;
  const float calor = LeerF32(base, perpetrador + 28);
  return std::isfinite(calor) && calor >= 0.0f && calor < 100.0f ? calor : -1.0f;
}

// The clock of +360 for t seconds unseen, and back: 7 is reached at 7 * escala, and from there on it runs as the game's.
double AReloj(double t, double escala) { return t <= kPerdido * escala ? t / escala : kPerdido + (t - kPerdido * escala); }
double DeReloj(double r, double escala) { return r <= kPerdido ? r * escala : kPerdido * escala + (r - kPerdido); }

// Where the BustSpeed of a car's heat level is, or 0.
uint32_t DireccionVelocidad(PPCContext& ctx, uint8_t* base, uint32_t perpetrador) {
  const uint32_t nivel = perpetrador ? Leer32(base, perpetrador + 64) : 0;
  const uint32_t dir = nivel ? Llamar(ctx, base, __imp__sub_820E2E38, nivel) : 0;
  return dir == kSinDato ? 0 : dir;
}

uint32_t DireccionDinero(const uint8_t* base) {
  const uint32_t datos = Leer32(base, kBaseDatos);
  const uint32_t perfil = datos ? Leer32(base, datos + 16) : 0;
  return perfil ? perfil + kDineroEnPerfil : 0;
}

}  // namespace

void EnFotograma(PPCContext& ctx, uint8_t* base) {
  const int mirando = g_mirando.load(std::memory_order_relaxed);
  if (mirando <= 0) [[likely]] return;  // a request always comes with the menu open
  g_mirando.store(mirando - 1, std::memory_order_relaxed);
  const bool en_mundo = Leer32(base, kEstadoJuego) == kEstadoEnMundo;

  const uint32_t dinero = DireccionDinero(base);
  if (const int64_t mas = g_mas_dinero.exchange(0, std::memory_order_acquire); mas > 0) {
    if (!dinero) {
      Avisar(Aviso::kSinPartida);
    } else {
      const uint32_t antes = Leer32(base, dinero);
      const uint32_t ahora = antes >= kDineroMaximo ? antes : uint32_t(std::min<int64_t>(antes + mas, kDineroMaximo));
      Escribir32(base, dinero, ahora);
      REXLOG_INFO("[cheats] money {} -> {}", antes, ahora);
    }
  }
  if (const int64_t mas = g_mas_recompensa.exchange(0, std::memory_order_acquire); mas > 0) {
    const uint32_t antes = en_mundo ? Llamar(ctx, base, __imp__sub_82366C68) : 0;
    if (en_mundo && antes < kDineroMaximo) Llamar(ctx, base, __imp__sub_82366AE0, uint32_t(mas));
    const uint32_t ahora = en_mundo ? Llamar(ctx, base, __imp__sub_82366C68) : 0;
    if (ahora == antes && antes < kDineroMaximo) Avisar(Aviso::kConduciendo);
    REXLOG_INFO("[cheats] bounty {} -> {}", antes, ahora);
  }
  if (const int nivel = g_calor_pedido.exchange(0, std::memory_order_acquire); nivel > 0) {
    const float antes = en_mundo ? Calor(ctx, base) : -1.0f;
    if (antes < 0.0f) {
      Avisar(Aviso::kConduciendo);
    } else {
      Llamar(ctx, base, __imp__sub_82367A20, 0, 0, nivel / 10.0);
      REXLOG_INFO("[cheats] heat {:.2f} -> {:.2f} (asked for {:.1f})", antes, Calor(ctx, base), nivel / 10.0);
    }
  }

  g_dinero.store(dinero ? int64_t(Leer32(base, dinero)) : -1, std::memory_order_relaxed);
  g_recompensa.store(en_mundo ? int64_t(Llamar(ctx, base, __imp__sub_82366C68)) : -1, std::memory_order_relaxed);
  const float calor = en_mundo ? Calor(ctx, base) : -1.0f;
  g_calor_x10.store(calor < 0.0f ? -1 : int(calor * 10.0f + 0.001f), std::memory_order_relaxed);
  const uint32_t perpetrador = en_mundo ? PerpetradorJugador1(ctx, base) : 0;
  const uint32_t velocidad = DireccionVelocidad(ctx, base, perpetrador);
  const float kmh = velocidad ? LeerF32(base, velocidad) : -1.0f;
  g_kmh.store(kmh > 0.0f && kmh < 1000.0f ? kmh : -1.0f, std::memory_order_relaxed);
  const uint32_t nivel = perpetrador ? Leer32(base, perpetrador + 64) : 0;
  const uint32_t ficha = nivel ? Leer32(base, nivel + 8) : 0;
  const float total = ficha ? LeerF32(base, ficha + kHuidaEnNivel) : -1.0f;
  g_enfriamiento.store(total > kPerdido && total < 10000.0f ? float(total - kPerdido) : -1.0f, std::memory_order_relaxed);
  if (dinero) g_metrico.store(base[dinero - kDineroEnPerfil + kMetricoEnPerfil] == 1, std::memory_order_relaxed);
}

// The pursuit's update (sub_82117950; r3: the pursuit, r4: which of its two tasks).
static void Persecucion(PPCContext& ctx, uint8_t* base) {
  const bool nunca = REXCVAR_GET(nfsmw_trucos_nunca_detenido);
  const double detencion = REXCVAR_GET(nfsmw_trucos_tiempo_detencion);
  const double velocidad = REXCVAR_GET(nfsmw_trucos_velocidad_detencion);
  const double evasion = std::max(REXCVAR_GET(nfsmw_trucos_tiempo_huida), 0.1);
  const double enfriamiento = REXCVAR_GET(nfsmw_trucos_tiempo_enfriamiento);
  const double subida = REXCVAR_GET(nfsmw_trucos_subida_calor);
  const uint32_t persecucion = ctx.r3.u32;
  if ((!nunca && detencion == 1.0 && velocidad == 1.0 && evasion == 1.0 && enfriamiento == 1.0 && subida == 1.0) ||
      !(Llamar(ctx, base, __imp__sub_82117860, persecucion + 64) & 0xFF)) {
    __imp__sub_82117950(ctx, base);
    return;
  }
  const uint32_t subir = persecucion + 288;  // what the busted meter goes up (or down) by
  if (nunca) {
    Escribir32(base, persecucion + 284, 0);  // the busted meter
    if (LeerF32(base, subir) > 0.0f) Escribir32(base, subir, 0);
  }
  if (ctx.r4.u32 == Leer32(base, persecucion + 80)) {  // the one that adds it to the meter
    Prestado paso;
    paso.Multiplicar(base, subir, 1.0 / std::max(detencion, 0.1));  // going down (negative) stays as it is
    __imp__sub_82117950(ctx, base);
    return;
  }
  Prestado nivel_velocidad, nivel_enfriamiento, nivel_subida;
  const uint32_t objetivo = Leer32(base, persecucion + 180);  // its target
  const uint32_t perpetrador = Perpetrador(ctx, base, objetivo ? Leer32(base, objetivo + 44) : 0);
  const uint32_t nivel = perpetrador ? Leer32(base, perpetrador + 64) : 0;
  if (const uint32_t ficha = nivel ? Leer32(base, nivel + 8) : 0) {
    nivel_velocidad.Multiplicar(base, DireccionVelocidad(ctx, base, perpetrador), velocidad);
    // It counts from the last time the player was seen: only what is left after the evade time is the cooldown.
    const float total = LeerF32(base, ficha + kHuidaEnNivel);
    if (enfriamiento != 1.0 && total > kPerdido && std::isfinite(total))
      nivel_enfriamiento.Poner(base, ficha + kHuidaEnNivel, kPerdido + (total - kPerdido) * enfriamiento);
    nivel_subida.Multiplicar(base, ficha + kSubidaEnNivel, subida > 0.0 ? 1.0 / subida : 1.0e9);
  }
  const uint32_t reloj = persecucion + 360;
  const uint32_t antes = Leer32(base, reloj);
  const double visto = LeerF32(base, reloj);
  if (evasion == 1.0 || !(visto >= 0.0 && visto < 1.0e6)) {
    __imp__sub_82117950(ctx, base);
    return;
  }
  // The update is going to add dt: it starts from what makes that the scaled clock dt later.
  const double dt = ctx.f1.f64;
  EscribirF32(base, reloj, float(AReloj(DeReloj(visto, evasion) + dt, evasion) - dt));
  const uint32_t puesto = Leer32(base, reloj);
  g_escala_evasion.store(evasion, std::memory_order_relaxed);
  __imp__sub_82117950(ctx, base);
  g_escala_evasion.store(1.0, std::memory_order_relaxed);
  if (Leer32(base, reloj) == puesto) Escribir32(base, reloj, antes);  // it returned early and added nothing
}

// A cop's time since it last saw its target.
static void TiempoSinVer(PPCContext& ctx, uint8_t* base) {
  __imp__sub_820E9418(ctx, base);
  const double escala = g_escala_evasion.load(std::memory_order_relaxed);
  if (escala != 1.0 && ctx.f1.f64 > 0.0) [[unlikely]]
    ctx.f1.f64 = double(float(AReloj(ctx.f1.f64, escala)));
}

// One of the functions that lower the heat of a career car (r3: its record).
template <typename Funcion>
static void BajadaDeCalor(PPCContext& ctx, uint8_t* base, const Funcion& original) {
  const double bajada = REXCVAR_GET(nfsmw_trucos_bajada_calor);
  const uint32_t calor = ctx.r3.u32 + 12;
  const float antes = LeerF32(base, calor);
  original(ctx, base);
  if (bajada == 1.0) [[likely]] return;
  const float despues = LeerF32(base, calor);
  // They multiply: twice as much is the same factor twice. What goes up is left alone.
  if (!(antes > 0.0f) || !(despues >= 0.0f) || despues >= antes) return;
  const float nuevo = bajada <= 0.0 ? antes : antes * float(std::pow(double(despues) / antes, bajada));
  EscribirF32(base, calor, nuevo);
  REXLOG_INFO("[cheats] heat {:.2f} -> {:.2f} (the game's: {:.2f})", antes, nuevo, despues);
}

#if defined(NFSMW_MOTOR_BASE)
namespace {

using Fila = blur::GameMenuDialog::Setting;
using Texto = const char* const[blur::kMenuLanguages];

// The order of the columns of game_menu_text.h.
Texto kTrucos = {"Cheats", "Triches", "Cheats", "Trucchi", "Trucos", "Kody", "Читы", "Trapaças", "チート", "치트", "作弊", "作弊"};
Texto kCalor = {"Heat level", "Niveau de recherche", "Fahndungslevel", "Livello di ricercato", "Nivel de búsqueda",
                "Poziom pościgu", "Уровень розыска", "Nível de procurado", "手配レベル", "수배 레벨", "通缉等级", "通緝等級"};
Texto kDinero = {"Money", "Argent", "Geld", "Denaro", "Dinero", "Pieniądze", "Деньги", "Dinheiro", "所持金", "돈", "金钱", "金錢"};
Texto kRecompensa = {"Bounty", "Prime", "Kopfgeld", "Taglia", "Recompensa", "Nagroda", "Награда", "Recompensa", "賞金",
                     "현상금", "悬赏金", "懸賞金"};
Texto kNunca = {"Never busted", "Jamais arrêté", "Nie verhaftet", "Mai arrestato", "Nunca detenido", "Nigdy złapany",
                "Без ареста", "Nunca apanhado", "逮捕されない", "체포되지 않음", "永不被捕", "永不被捕"};
Texto kAyudaCalor = {
    "The car's heat, from 1 to 5. Only while driving.",
    "Le niveau de recherche de la voiture, de 1 à 5. Seulement en conduisant.",
    "Das Fahndungslevel des Autos, von 1 bis 5. Nur während der Fahrt.",
    "Il livello di ricercato dell'auto, da 1 a 5. Solo durante la guida.",
    "El nivel de búsqueda del coche, de 1 a 5. Solo mientras conduces.",
    "Poziom pościgu samochodu, od 1 do 5. Tylko podczas jazdy.",
    "Уровень розыска машины, от 1 до 5. Только за рулём.",
    "O nível de procurado do carro, de 1 a 5. Só enquanto conduzes.",
    "車の手配レベル（1～5）。運転中のみ変更できます。",
    "차량의 수배 레벨(1~5). 운전 중에만 바꿀 수 있습니다.",
    "车辆的通缉等级（1 到 5）。只能在驾驶时更改。",
    "車輛的通緝等級（1 到 5）。只能在駕駛時更改。",
};
Texto kAyudaDinero = {
    "Adds this money to your career. It stays in your save. A backup is made before the session's first cheat.",
    "Ajoute cet argent à votre carrière. Il reste dans votre sauvegarde. Une copie est faite avant la première triche de la session.",
    "Fügt deiner Karriere dieses Geld hinzu. Es bleibt im Spielstand. Vor dem ersten Cheat der Sitzung wird eine Kopie angelegt.",
    "Aggiunge questo denaro alla carriera. Resta nel salvataggio. Prima del primo trucco della sessione viene fatta una copia.",
    "Suma este dinero a tu carrera. Se queda en tu partida. Antes del primer truco de la sesión se hace una copia.",
    "Dodaje te pieniądze do kariery. Zostają w zapisie. Przed pierwszym kodem w sesji powstaje kopia.",
    "Добавляет эти деньги в карьеру. Они остаются в сохранении. Перед первым читом за сеанс создаётся копия.",
    "Adiciona este dinheiro à carreira. Fica no teu jogo guardado. Antes da primeira trapaça da sessão é feita uma cópia.",
    "キャリアの所持金に加算します。セーブデータに残ります。起動後最初のチートの前にバックアップを作成します。",
    "커리어에 이 돈을 더합니다. 저장 데이터에 남습니다. 실행 후 첫 치트 전에 백업을 만듭니다.",
    "为生涯增加这笔钱，并会保留在存档中。每次运行首次作弊前会创建备份。",
    "為生涯增加這筆錢，並會保留在存檔中。每次執行首次作弊前會建立備份。",
};
Texto kAyudaRecompensa = {
    "Adds this bounty to the career car you are driving. It stays in your save.",
    "Ajoute cette prime à la voiture de carrière que vous conduisez. Elle reste dans votre sauvegarde.",
    "Fügt dem Karriereauto, das du fährst, dieses Kopfgeld hinzu. Es bleibt im Spielstand.",
    "Aggiunge questa taglia all'auto della carriera che stai guidando. Resta nel salvataggio.",
    "Suma esta recompensa al coche de tu carrera que conduces. Se queda en tu partida.",
    "Dodaje tę nagrodę do prowadzonego samochodu z kariery. Zostaje w zapisie.",
    "Добавляет эту награду машине карьеры, которую вы ведёте. Она остаётся в сохранении.",
    "Adiciona esta recompensa ao carro da carreira que conduzes. Fica no teu jogo guardado.",
    "運転中のキャリアの車に賞金を加算します。セーブデータに残ります。",
    "운전 중인 커리어 차량에 이 현상금을 더합니다. 저장 데이터에 남습니다.",
    "为您正在驾驶的生涯车辆增加悬赏金，并会保留在存档中。",
    "為您正在駕駛的生涯車輛增加懸賞金，並會保留在存檔中。",
};
Texto kAyudaNunca = {
    "The police can chase you but not bust you. It is remembered for the next time.",
    "La police peut vous poursuivre mais pas vous arrêter. Ce choix est conservé pour la prochaine fois.",
    "Die Polizei kann dich verfolgen, aber nicht verhaften. Das bleibt für das nächste Mal gespeichert.",
    "La polizia può inseguirti ma non arrestarti. La scelta resta per la prossima volta.",
    "La policía puede perseguirte pero no detenerte. Se recuerda para la próxima vez.",
    "Policja może cię ścigać, ale nie złapać. Ustawienie zostaje na następny raz.",
    "Полиция может преследовать вас, но не арестовать. Настройка сохраняется.",
    "A polícia pode perseguir-te mas não apanhar-te. Fica guardado para a próxima vez.",
    "警察に追跡されても逮捕されません。設定は次回も保持されます。",
    "경찰이 추격해도 체포되지 않습니다. 설정은 다음에도 유지됩니다.",
    "警察可以追逐您，但无法逮捕您。此设置会保留到下次。",
    "警察可以追逐您，但無法逮捕您。此設定會保留到下次。",
};
Texto kConduciendo = {
    "Not done: you have to be driving your career car.",
    "Rien n'a été fait : vous devez conduire votre voiture de carrière.",
    "Nicht ausgeführt: Du musst dein Karriereauto fahren.",
    "Non eseguito: devi essere alla guida della tua auto della carriera.",
    "No se ha hecho: tienes que estar conduciendo el coche de tu carrera.",
    "Nie wykonano: musisz prowadzić swój samochód z kariery.",
    "Не выполнено: нужно вести машину своей карьеры.",
    "Não foi feito: tens de estar a conduzir o carro da tua carreira.",
    "実行できません。キャリアの車を運転している必要があります。",
    "실행하지 못했습니다. 커리어 차량을 운전 중이어야 합니다.",
    "未执行：您必须正在驾驶生涯车辆。",
    "未執行：您必須正在駕駛生涯車輛。",
};
Texto kSinPartida = {
    "Not done: no career is loaded yet.",
    "Rien n'a été fait : aucune carrière n'est encore chargée.",
    "Nicht ausgeführt: Es ist noch keine Karriere geladen.",
    "Non eseguito: nessuna carriera è ancora caricata.",
    "No se ha hecho: todavía no hay ninguna carrera cargada.",
    "Nie wykonano: nie wczytano jeszcze kariery.",
    "Не выполнено: карьера ещё не загружена.",
    "Não foi feito: ainda não há nenhuma carreira carregada.",
    "実行できません。キャリアがまだ読み込まれていません。",
    "실행하지 못했습니다. 아직 커리어를 불러오지 않았습니다.",
    "未执行：尚未载入生涯。",
    "未執行：尚未載入生涯。",
};
Texto kSinCopia = {
    "Not done: your save could not be backed up. Try again in a moment.",
    "Rien n'a été fait : impossible de copier votre sauvegarde. Réessayez dans un instant.",
    "Nicht ausgeführt: Dein Spielstand konnte nicht kopiert werden. Versuche es gleich noch einmal.",
    "Non eseguito: impossibile copiare il salvataggio. Riprova tra un momento.",
    "No se ha hecho: no se ha podido copiar tu partida. Prueba otra vez en un momento.",
    "Nie wykonano: nie udało się skopiować zapisu. Spróbuj ponownie za chwilę.",
    "Не выполнено: не удалось скопировать сохранение. Повторите чуть позже.",
    "Não foi feito: não foi possível copiar o teu jogo guardado. Tenta de novo daqui a pouco.",
    "実行できません。セーブデータをバックアップできませんでした。少し待って再試行してください。",
    "실행하지 못했습니다. 저장 데이터를 백업할 수 없었습니다. 잠시 후 다시 시도하세요.",
    "未执行：无法备份您的存档。请稍后再试。",
    "未執行：無法備份您的存檔。請稍後再試。",
};

Texto kTiempoDetencion = {"Busted timer", "Délai d'arrestation", "Verhaftungszeit", "Tempo per l'arresto",
                          "Tiempo de detención", "Czas do złapania", "Время до ареста", "Tempo até à detenção",
                          "逮捕までの時間", "체포까지의 시간", "被捕计时", "被捕計時"};
Texto kVelocidadDetencion = {"Busted speed", "Vitesse d'arrestation", "Verhaftungstempo", "Velocità per l'arresto",
                             "Velocidad de detención", "Prędkość złapania", "Скорость ареста", "Velocidade de detenção",
                             "逮捕される速度", "체포 속도", "被捕速度", "被捕速度"};
Texto kTiempoHuida = {"Evade timer", "Délai de fuite", "Fluchtzeit", "Tempo di fuga", "Tiempo de huida", "Czas ucieczki",
                      "Время отрыва", "Tempo de fuga", "逃走までの時間", "도주까지의 시간", "逃脱计时", "逃脫計時"};
Texto kSubida = {"Heat rise", "Hausse du niveau", "Fahndungsanstieg", "Aumento livello", "Subida del nivel",
                 "Wzrost poziomu", "Рост розыска", "Subida do nível", "手配レベルの上昇", "수배 레벨 상승", "通缉上升", "通緝上升"};
Texto kBajada = {"Heat drop", "Baisse du niveau", "Fahndungsabfall", "Calo livello", "Bajada del nivel", "Spadek poziomu",
                 "Снижение розыска", "Descida do nível", "手配レベルの低下", "수배 레벨 하락", "通缉下降", "通緝下降"};
Texto kAyudaTiempoDetencion = {
    "The time it takes to be busted when a cop is close and you are slow. 1x is the game's: 5 seconds.",
    "Le temps qu'il faut pour être arrêté quand un policier est proche et que vous êtes lent. 1x : celui du jeu, 5 secondes.",
    "Die Zeit bis zur Verhaftung, wenn ein Polizist nah ist und du langsam bist. 1x ist die des Spiels: 5 Sekunden.",
    "Il tempo necessario per essere arrestati con un poliziotto vicino e andando piano. 1x è quello del gioco: 5 secondi.",
    "Lo que tardan en detenerte con un policía cerca y yendo despacio. 1x es lo del juego: 5 segundos.",
    "Czas do złapania, gdy policjant jest blisko, a ty jedziesz wolno. 1x to czas gry: 5 sekund.",
    "Время до ареста, когда полиция рядом, а вы едете медленно. 1x — как в игре: 5 секунд.",
    "O tempo até seres detido com um polícia perto e a andar devagar. 1x é o do jogo: 5 segundos.",
    "警察が近くにいて低速のとき、逮捕されるまでの時間です。1xはゲーム本来の5秒です。",
    "경찰이 가까이 있고 느릴 때 체포되기까지의 시간입니다. 1x는 게임 기본값인 5초입니다.",
    "警察靠近且您车速较慢时，到被捕为止的时间。1x 为游戏原值：5 秒。",
    "警察靠近且您車速較慢時，到被捕為止的時間。1x 為遊戲原值：5 秒。",
};
Texto kAyudaVelocidadDetencion = {
    "You can only be busted below this speed. Lower is easier. The game's changes with the heat level.",
    "Vous ne pouvez être arrêté qu'en dessous de cette vitesse. Plus bas : plus facile. Celle du jeu dépend du niveau de recherche.",
    "Nur unter diesem Tempo kannst du verhaftet werden. Niedriger ist leichter. Das des Spiels hängt vom Fahndungslevel ab.",
    "Puoi essere arrestato solo sotto questa velocità. Più bassa è più facile. Quella del gioco dipende dal livello di ricercato.",
    "Solo pueden detenerte por debajo de esta velocidad. Más baja es más fácil. La del juego depende del nivel de búsqueda.",
    "Można cię złapać tylko poniżej tej prędkości. Niższa jest łatwiejsza. Wartość gry zależy od poziomu pościgu.",
    "Арестовать могут только ниже этой скорости. Меньше — легче. Значение игры зависит от уровня розыска.",
    "Só podes ser detido abaixo desta velocidade. Mais baixa é mais fácil. A do jogo depende do nível de procurado.",
    "この速度より遅いときだけ逮捕されます。低いほど簡単です。本来の値は手配レベルで変わります。",
    "이 속도보다 느릴 때만 체포됩니다. 낮을수록 쉽습니다. 기본값은 수배 레벨에 따라 다릅니다.",
    "只有低于此速度时才会被捕。越低越容易。游戏原值随通缉等级变化。",
    "只有低於此速度時才會被捕。越低越容易。遊戲原值隨通緝等級變化。",
};
Texto kEnfriamiento = {"Cooldown timer", "Délai d'accalmie", "Abkühlzeit", "Tempo di raffreddamento", "Tiempo de enfriamiento",
                       "Czas ochłonięcia", "Время остывания", "Tempo de arrefecimento", "クールダウン時間", "쿨다운 시간",
                       "冷却计时", "冷卻計時"};
Texto kAyudaTiempoHuida = {
    "The time out of sight before the police lose you and the cooldown starts. Lower is easier. 1x is the game's: 7 seconds.",
    "Le temps hors de vue avant que la police vous perde et que l'accalmie commence. Plus bas : plus facile. 1x : celui du jeu, 7 secondes.",
    "Zeit außer Sicht, bis die Polizei dich verliert und die Abkühlphase beginnt. Niedriger ist leichter. 1x ist die des Spiels: 7 Sekunden.",
    "Il tempo fuori vista prima che la polizia ti perda e inizi il raffreddamento. Più basso è più facile. 1x è quello del gioco: 7 secondi.",
    "El tiempo fuera de la vista hasta que la policía te pierde y empieza el enfriamiento. Más bajo es más fácil. 1x es lo del juego: 7 segundos.",
    "Czas poza wzrokiem, po którym policja cię gubi i zaczyna się ochłonięcie. Mniej jest łatwiej. 1x to czas gry: 7 sekund.",
    "Время вне поля зрения, после которого полиция вас теряет и начинается остывание. Меньше — легче. 1x — как в игре: 7 секунд.",
    "O tempo fora de vista até a polícia te perder e começar o arrefecimento. Mais baixo é mais fácil. 1x é o do jogo: 7 segundos.",
    "警察に見失われてクールダウンが始まるまでの時間です。低いほど簡単です。1xはゲーム本来の7秒です。",
    "경찰이 나를 놓치고 쿨다운이 시작될 때까지의 시간입니다. 낮을수록 쉽습니다. 1x는 게임 기본값인 7초입니다.",
    "离开警察视线后，到警察跟丢并开始冷却的时间。越低越容易。1x 为游戏原值：7 秒。",
    "離開警察視線後，到警察跟丟並開始冷卻的時間。越低越容易。1x 為遊戲原值：7 秒。",
};
Texto kAyudaEnfriamiento = {
    "How long the cooldown lasts once the police have lost you. Lower is easier. The game's changes with the heat level.",
    "La durée de l'accalmie une fois que la police vous a perdu. Plus bas : plus facile. Celle du jeu dépend du niveau de recherche.",
    "Wie lange die Abkühlphase dauert, nachdem dich die Polizei verloren hat. Niedriger ist leichter. Die des Spiels hängt vom Fahndungslevel ab.",
    "Quanto dura il raffreddamento dopo che la polizia ti ha perso. Più basso è più facile. Quello del gioco dipende dal livello di ricercato.",
    "Lo que dura el enfriamiento cuando la policía ya te ha perdido. Más bajo es más fácil. El del juego depende del nivel de búsqueda.",
    "Jak długo trwa ochłonięcie, gdy policja już cię zgubiła. Mniej jest łatwiej. Wartość gry zależy od poziomu pościgu.",
    "Сколько длится остывание после того, как полиция вас потеряла. Меньше — легче. Значение игры зависит от уровня розыска.",
    "Quanto dura o arrefecimento depois de a polícia te perder. Mais baixo é mais fácil. O do jogo depende do nível de procurado.",
    "警察に見失われた後のクールダウンの長さです。低いほど簡単です。本来の値は手配レベルで変わります。",
    "경찰이 나를 놓친 뒤 쿨다운이 지속되는 시간입니다. 낮을수록 쉽습니다. 기본값은 수배 레벨에 따라 다릅니다.",
    "警察跟丢您之后冷却持续的时间。越低越容易。游戏原值随通缉等级变化。",
    "警察跟丟您之後冷卻持續的時間。越低越容易。遊戲原值隨通緝等級變化。",
};
Texto kAyudaSubida = {
    "How fast the heat goes up during a pursuit. 0x: it does not go up with time. 1x is the game's.",
    "La vitesse à laquelle le niveau monte pendant une poursuite. 0x : il ne monte pas avec le temps. 1x : celle du jeu.",
    "Wie schnell das Fahndungslevel bei einer Verfolgung steigt. 0x: Es steigt nicht mit der Zeit. 1x ist das des Spiels.",
    "Quanto velocemente sale il livello in un inseguimento. 0x: non sale con il tempo. 1x è quello del gioco.",
    "Lo rápido que sube el nivel en una persecución. 0x: no sube con el tiempo. 1x es lo del juego.",
    "Jak szybko rośnie poziom podczas pościgu. 0x: nie rośnie z czasem. 1x to wartość gry.",
    "Как быстро растёт розыск во время погони. 0x: не растёт со временем. 1x — как в игре.",
    "A rapidez com que o nível sobe numa perseguição. 0x: não sobe com o tempo. 1x é o do jogo.",
    "追跡中に手配レベルが上がる速さです。0xでは時間で上がりません。1xはゲーム本来の値です。",
    "추격 중 수배 레벨이 오르는 속도입니다. 0x: 시간이 지나도 오르지 않습니다. 1x는 게임 기본값입니다.",
    "追逐中通缉等级上升的速度。0x：不随时间上升。1x 为游戏原值。",
    "追逐中通緝等級上升的速度。0x：不隨時間上升。1x 為遊戲原值。",
};
Texto kAyudaBajada = {
    "How much the heat goes down after events and when you change the car. 0x: it does not go down. 1x is the game's.",
    "De combien le niveau baisse après les épreuves et quand vous modifiez la voiture. 0x : il ne baisse pas. 1x : celle du jeu.",
    "Wie stark das Fahndungslevel nach Events und bei Änderungen am Auto sinkt. 0x: Es sinkt nicht. 1x ist das des Spiels.",
    "Quanto scende il livello dopo gli eventi e quando modifichi l'auto. 0x: non scende. 1x è quello del gioco.",
    "Lo que baja el nivel tras los eventos y al cambiar el coche. 0x: no baja. 1x es lo del juego.",
    "O ile spada poziom po zawodach i po zmianach w samochodzie. 0x: nie spada. 1x to wartość gry.",
    "Насколько снижается розыск после заездов и изменений машины. 0x: не снижается. 1x — как в игре.",
    "Quanto desce o nível após os eventos e ao alterar o carro. 0x: não desce. 1x é o do jogo.",
    "イベント後や車を変更したときに手配レベルが下がる量です。0xでは下がりません。1xはゲーム本来の値です。",
    "이벤트 후나 차량을 변경할 때 수배 레벨이 내려가는 정도입니다. 0x: 내려가지 않습니다. 1x는 게임 기본값입니다.",
    "赛事结束后以及改装车辆时通缉等级下降的幅度。0x：不下降。1x 为游戏原值。",
    "賽事結束後以及改裝車輛時通緝等級下降的幅度。0x：不下降。1x 為遊戲原值。",
};

std::filesystem::path g_config;
std::function<void()> g_abrir;
bool g_copiado = false;  // the UI thread's

// The copy before the first cheat of the session.
bool Permitido() {
  if (!g_copiado) g_copiado = copias::CopiarPartidas();
  if (!g_copiado) Avisar(Aviso::kSinCopia);
  return g_copiado;
}

std::string Miles(int64_t n) {
  if (n < 0) return "-";
  std::string s = std::to_string(n);
  for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
  return s;
}

Fila NuevaFila(std::string texto, std::string valor, const char* ayuda, bool boton, std::function<void(int)> accion) {
  Fila f;
  f.label = std::move(texto);
  f.key = "#trucos";
  f.value = f.running = -1;
  f.custom = std::move(valor);
  f.help = ayuda;
  f.button = boton;
  f.act = std::move(accion);
  return f;
}

void CambiarCalor(int paso) {
  const int ahora = g_calor_x10.load(std::memory_order_relaxed);
  if (ahora < 0) {
    Avisar(Aviso::kConduciendo);
    return;
  }
  // Presses faster than the game's frames add up instead of getting lost.
  const int pedido = g_calor_pedido.load(std::memory_order_relaxed);
  const int nivel = pedido > 0 ? pedido : ahora;
  if (paso > 0 && nivel >= kCalorMaximo) return;
  if (Permitido()) g_calor_pedido.store(std::clamp(nivel + paso, kCalorMinimo, kCalorMaximo), std::memory_order_release);
}

void CambiarNunca(int) {
  if (!Permitido()) return;
  const bool ahora = !REXCVAR_GET(nfsmw_trucos_nunca_detenido);
  REXCVAR_SET(nfsmw_trucos_nunca_detenido, ahora);
  const bool escrito = blur::GameMenuWriteKey(g_config, "nfsmw_trucos_nunca_detenido", ahora ? "true" : "false");
  REXLOG_INFO("[cheats] never busted: {}{}", ahora, escrito ? "" : " (NOT written to the player's file)");
}

std::string Numero(double v) {
  char texto[16];
  std::snprintf(texto, sizeof(texto), "%.4g", v);
  return texto;
}

// A multiplier's row: Left and Right go through these values, from the row's minimum, and stop at the ends.
constexpr double kPasos[] = {0.0, 0.1, 0.25, 0.5, 0.75, 1.0, 1.5, 2.0, 3.0, 4.0};

void CambiarPor(const char* clave, double ahora, double minimo, int paso) {
  int primero = 0;
  while (kPasos[primero] < minimo) ++primero;
  int cual = primero;
  for (int k = primero + 1; k < int(std::size(kPasos)); ++k)
    if (std::fabs(kPasos[k] - ahora) < std::fabs(kPasos[cual] - ahora)) cual = k;
  const int nuevo = std::clamp(cual + paso, primero, int(std::size(kPasos)) - 1);
  if (kPasos[nuevo] == ahora || !Permitido()) return;
  const std::string valor = Numero(kPasos[nuevo]);
  const bool puesto = rex::cvar::SetFlagByName(clave, valor);
  // The file wants a decimal point in a number with decimals.
  const bool escrito = blur::GameMenuWriteKey(g_config, clave, valor.find('.') == std::string::npos ? valor + ".0" : valor);
  REXLOG_INFO("[cheats] {} = {}{}{}", clave, valor, puesto ? "" : " (NOT taken)",
              escrito ? "" : " (NOT written to the player's file)");
}

Fila FilaPor(const char* texto, const char* ayuda, const char* clave, double ahora, double minimo, std::string detalle) {
  std::string valor = Numero(ahora) + "x";
  if (!detalle.empty()) valor += " (" + detalle + ")";
  return NuevaFila(texto, std::move(valor), ayuda, false,
                   [clave, ahora, minimo](int paso) { CambiarPor(clave, ahora, minimo, paso); });
}

// The menu's rows, made again several times a second while it is open.
std::string Filas(std::vector<Fila>& filas, int idioma) {
  const int i = idioma >= 0 && idioma < blur::kMenuLanguages ? idioma : 0;
  g_mirando.store(120, std::memory_order_relaxed);
  const int calor = g_calor_x10.load(std::memory_order_relaxed);
  std::string texto_calor = "-";
  if (calor >= 0) {
    texto_calor = std::to_string(calor / 10);
    if (calor % 10) texto_calor += "." + std::to_string(calor % 10);
  }
  filas.push_back(NuevaFila(kCalor[i], std::move(texto_calor), kAyudaCalor[i], false, CambiarCalor));
  filas.push_back(FilaPor(kSubida[i], kAyudaSubida[i], "nfsmw_trucos_subida_calor", REXCVAR_GET(nfsmw_trucos_subida_calor),
                          0.0, {}));
  filas.push_back(FilaPor(kBajada[i], kAyudaBajada[i], "nfsmw_trucos_bajada_calor", REXCVAR_GET(nfsmw_trucos_bajada_calor),
                          0.0, {}));
  filas.push_back(NuevaFila(kNunca[i], blur::GameMenuText(REXCVAR_GET(nfsmw_trucos_nunca_detenido) ? blur::C_ON : blur::C_OFF),
                            kAyudaNunca[i], false, CambiarNunca));
  const double detencion = REXCVAR_GET(nfsmw_trucos_tiempo_detencion);
  filas.push_back(FilaPor(kTiempoDetencion[i], kAyudaTiempoDetencion[i], "nfsmw_trucos_tiempo_detencion", detencion, 0.25,
                          Numero(5.0 * detencion) + " s"));
  const double velocidad = REXCVAR_GET(nfsmw_trucos_velocidad_detencion);
  const float kmh = g_kmh.load(std::memory_order_relaxed);
  std::string rapidez;  // in the units of the game's own option
  if (kmh > 0.0f) {
    const bool metrico = g_metrico.load(std::memory_order_relaxed);
    rapidez = std::to_string(int(kmh * velocidad * (metrico ? 1.0 : 0.621371) + 0.5)) + (metrico ? " km/h" : " mph");
  }
  filas.push_back(FilaPor(kVelocidadDetencion[i], kAyudaVelocidadDetencion[i], "nfsmw_trucos_velocidad_detencion", velocidad,
                          0.1, std::move(rapidez)));
  const double evasion = REXCVAR_GET(nfsmw_trucos_tiempo_huida);
  filas.push_back(FilaPor(kTiempoHuida[i], kAyudaTiempoHuida[i], "nfsmw_trucos_tiempo_huida", evasion, 0.25,
                          Numero(kPerdido * evasion) + " s"));
  const double enfriamiento = REXCVAR_GET(nfsmw_trucos_tiempo_enfriamiento);
  const float dura = g_enfriamiento.load(std::memory_order_relaxed);
  filas.push_back(FilaPor(kEnfriamiento[i], kAyudaEnfriamiento[i], "nfsmw_trucos_tiempo_enfriamiento", enfriamiento, 0.25,
                          dura < 0.0f ? std::string() : Numero(std::round(dura * enfriamiento * 10.0) / 10.0) + " s"));
  for (const int64_t n : {10'000, 100'000, 1'000'000}) {
    filas.push_back(NuevaFila(std::string(kDinero[i]) + " +" + Miles(n), Miles(g_dinero.load(std::memory_order_relaxed)),
                              kAyudaDinero[i], true, [n](int) {
                                if (Permitido()) g_mas_dinero.fetch_add(n, std::memory_order_release);
                              }));
  }
  for (const int64_t n : {10'000, 100'000, 1'000'000}) {
    filas.push_back(NuevaFila(std::string(kRecompensa[i]) + " +" + Miles(n),
                              Miles(g_recompensa.load(std::memory_order_relaxed)), kAyudaRecompensa[i], true, [n](int) {
                                if (Permitido()) g_mas_recompensa.fetch_add(n, std::memory_order_release);
                              }));
  }
  // Only to measure the footer: its height does not change when a message shows.
  for (const auto* t : {&kAyudaCalor, &kAyudaNunca, &kAyudaDinero, &kAyudaRecompensa, &kConduciendo, &kSinPartida, &kSinCopia,
                        &kAyudaTiempoDetencion, &kAyudaVelocidadDetencion, &kAyudaTiempoHuida, &kEnfriamiento, &kAyudaEnfriamiento, &kAyudaSubida, &kAyudaBajada})
    filas[0].choice_help.push_back((*t)[i]);
  const Aviso aviso = g_aviso.load(std::memory_order_acquire);
  if (aviso != Aviso::kNinguno && AhoraMs() < g_aviso_hasta.load(std::memory_order_relaxed)) {
    for (Fila& f : filas) {
      f.help = aviso == Aviso::kConduciendo ? kConduciendo[i] : aviso == Aviso::kSinPartida ? kSinPartida[i] : kSinCopia[i];
      f.help_warn = true;
    }
  }
  return kTrucos[i];
}

}  // namespace

std::string Textos() {
  std::string s;
  for (const auto* t : {&kTrucos, &kCalor, &kDinero, &kRecompensa, &kNunca, &kAyudaCalor, &kAyudaDinero, &kAyudaRecompensa,
                        &kAyudaNunca, &kConduciendo, &kSinPartida, &kSinCopia, &kTiempoDetencion, &kVelocidadDetencion,
                        &kTiempoHuida, &kSubida, &kBajada, &kAyudaTiempoDetencion, &kAyudaVelocidadDetencion,
                        &kAyudaTiempoHuida, &kEnfriamiento, &kAyudaEnfriamiento, &kAyudaSubida, &kAyudaBajada})
    for (const char* texto : *t) s += texto;
  return s;
}

}  // namespace nfsmw::trucos

#ifdef __SWITCH__
extern void (*rex_switch_cheat_combo)();  // switch_input_driver.cpp
#endif

namespace nfsmw::trucos {

void Arrancar(const std::filesystem::path& config, std::function<void()> abrir) {
  g_config = config;
  g_abrir = std::move(abrir);
  blur::SetGameMenuCheatRows(Filas);
#ifdef __SWITCH__
  rex_switch_cheat_combo = [] { g_abrir(); };
#endif
}
#endif  // NFSMW_MOTOR_BASE

}  // namespace nfsmw::trucos

REX_HOOK_RAW(sub_82117950) { nfsmw::trucos::Persecucion(ctx, base); }
REX_HOOK_RAW(sub_820E9418) { nfsmw::trucos::TiempoSinVer(ctx, base); }

// The heat of a career car goes down: the first three after events, the others with the changes made to the car.
#define NFSMW_BAJADA(funcion)       \
  REX_EXTERN(__imp__##funcion);     \
  REX_HOOK_RAW(funcion) { nfsmw::trucos::BajadaDeCalor(ctx, base, __imp__##funcion); }
NFSMW_BAJADA(sub_822CE898)
NFSMW_BAJADA(sub_822CE940)
NFSMW_BAJADA(sub_822CE9E8)
NFSMW_BAJADA(sub_822CEA90)
NFSMW_BAJADA(sub_822CEB70)
NFSMW_BAJADA(sub_822CEC50)
NFSMW_BAJADA(sub_822CED30)
NFSMW_BAJADA(sub_822CEE10)
NFSMW_BAJADA(sub_822CEEF0)
NFSMW_BAJADA(sub_822CEFD0)
#undef NFSMW_BAJADA

//nfsmw - the cheat menu (L + R + Left): heat, money, bounty, never busted, and the busted, evade and cooldown rules, and
// the spike strips.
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
//  - busted distance: the update fills the meter when the nearest cop (on the ground plane, and within 1.5 m of height)
//    is closer than 15 m, a constant in read-only memory. So the rule is worked out again after it, with the same cops
//    (the list at +84, and those of the roadblock, whose own update sub_8211B260 gives the distance of), and +288 is put
//    right where the two distances disagree.
//  - reset penalty: a car reset with the button is in state 1 of the interface 0x820E44F8 for 2 seconds (sub_82430B88).
//    In it the update looks at no speed, takes a cop within 90 m, and fills the meter 4 times as fast, which is how it is
//    known here. With a cop further than what was chosen, the usual rule is worked out in its place. (The game's own
//    resets put state 2, without any of this.)
//  - spike strips: a strip's update goes through the cars that touch it and calls sub_824317A8 (r5: the car) for each,
//    which looks for wheels on it and punctures them. Nothing else calls it: for the player's car it is skipped.
//  - strips against the police: their damage behaviour (DamageCopCar) has no tires, so that function leaves them out. For
//    them the wheels (four, from +316 of their suspension, SuspensionSimple; its interface is its +80) are looked for on
//    the strip here (r4: its box). Flat tires: sub_8241B390 works out a wheel's forces (r3: the wheel; +240 its
//    grip, set again every step): a blown one keeps a tenth of it and rolls on. Wreck: the damage
//    interface's Destroy (sub_8240EA50), which is what the game does to a police car that stays upside down. Its
//    ResetDamage (sub_8240FFC0) gives the tires back.
//  - the reset repairs the tires: the button and the game's own events both reset the car with sub_82431018 (r3: an
//    interface of its behaviour, the car at -28), which returns 1 if it did. The tires are in the damage behaviour's
//    interface 0x8240EDC8: +12 four timers, +28 four bytes (0 fine, 1 punctured, 2 blown). They are set to 0 as the
//    game's own ResetDamage does (sub_8240F558), without its repairs to the rest of the car.
//  - ramming weight: two bodies that hit each other are resolved by sub_82404900, which has each fill in a sheet first
//    (a car: sub_824092B0, r6 the sheet): +128 its inertia (three), +232 its mass, +236 the inverse. They are multiplied
//    there, as the game itself does with its own collision mass, so the engine and the handling keep the real weight.
//  - flat tires: the wheel forces (sub_82417880, r4: the car's state) put the brake of every blown wheel (a bit each at
//    +206) full on and leave it 0.3 of its grip. Without those bits it works out the wheels as whole ones; the grip
//    (+248 of each wheel, their addresses from +452 of the suspension) is lowered after it.
//  - police count: a wave of cops starts with the pursuit, and another one each time the backup timer runs out, both with
//    sub_82114368 (r3: the pursuit's interface at +72): it copies from the heat level's record how many cops it has
//    (record +112 -> +324) and how many can be lost before backup is called (+156 -> +328). They are scaled after it.
//    sub_82118F80 lists the cops wanted on the road (r4: 24 bytes each, +8 the type, +16 how many; r5: how many
//    entries): with less than 1x they are fewer too. More than the game's are not put on the road at once.
//  - backup timer: with enough cops lost, the update sets +600 to 1 and +604 to the heat level's time (record +160), and
//    takes the time from it until it is below 0: then the wave comes and +600 is 0 again. The record is scaled for that
//    call; a countdown that has already started is scaled when the multiplier changes. Frozen: +604 is put back after it.
//  - unlocks: the menus ask the game's unlock system before they list a car (sub_822EA0C0) or a part (sub_822E9D98 for
//    the performance packages, sub_822E9E58 and sub_822E9F28 for the rest; r7: 1 in the shop's back room, where the
//    parts are paid for with markers and nothing is changed). With the cheat they answer yes; nothing is written. The
//    game's own byte to unlock everything (0x82A2CE00) is not used: it also opens the career's races.
//  - markers: the ones won from the Blacklist are a table of 63 at 0x82A391B0, saved with the career: type, detail (0),
//    1 if it can be used. Types 1 to 16 are the back room's parts (the names are at 0x8290D698). They are added as the
//    game does (sub_822EBDF0), in the first entry whose type is 0; a part bought there uses one up (sub_822EAEB0).
//    17, 20 and 21 are the ones about the police and the impound (get out of a bust, one more strike, release a car).
//  - rivals' cars: what a won pink slip does, sub_822CB180 (r3: the garage, the profile's +1052; r4: the hash of "BL15"
//    to "BL2", the names of the cars made for each rival). It does not look whether there is room, so that is done here:
//    the garage has 200 entries of 20 bytes (+0 the car or -1, +4 and +8 its model, +12 flags: 2 of the career, 0x40 won
//    with a pink slip), 75 sets of parts of 408 at +4000 (+404: 255 if free) and 25 career records of 56 at +34600 (+0:
//    255 if free). The first rival's car is left out: it is the story's (sub_822CB180 marks it in the profile).
//  - trucks: the rigidbodyspecs of the trucks and the trailers have byte +253 set (the cars' do not), and with it
//    sub_82404580 marks the body as one that cannot be moved, whatever hits it. With more ramming weight than the
//    game's, the mark is taken away while their sheet for a collision with the player's car is filled in.
//    Without it the sheet still came out fixed (+224 is 1) in every hit logged, so that is cleared too.
//  - nitrous: a racing car's engine works it out in sub_82424AF0 (r3: the engine): +252 is the tank, from 0 to 1, that it
//    empties or fills, and what it returns (f1, 1 without nitrous) multiplies the torque. The three are scaled after it.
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
REXCVAR_DEFINE_INT32(nfsmw_trucos_castigo_reinicio, 90, "NFSMW",
                     "Cheat menu: metres within which a cop can use the two seconds after a reset with the button, in which "
                     "the player is busted at any speed and four times as fast (90: the game's; 0: never)")
    .range(0, 90);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_distancia_detencion, 1.0, "NFSMW",
                      "Cheat menu: how close a cop has to be to bust the player, times this (1: the game's, 15 metres)")
    .range(0.1, 10.0);
REXCVAR_DEFINE_BOOL(nfsmw_trucos_sin_pinchos, false, "NFSMW",
                    "Cheat menu: spike strips do nothing to the player's tires");
REXCVAR_DEFINE_INT32(nfsmw_trucos_pinchos_policia, 0, "NFSMW",
                     "Cheat menu: what spike strips do to police cars (0: nothing, the game's; 1: flat tires; 2: they are "
                     "wrecked)")
    .range(0, 2);
REXCVAR_DEFINE_BOOL(nfsmw_trucos_reinicio_ruedas, false, "NFSMW",
                    "Cheat menu: resetting the car also repairs the player's tires");
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_tiempo_huida, 1.0, "NFSMW",
                      "Cheat menu: the time unseen before the police lose the player and the cooldown starts, times this (1: "
                      "the game's, 7 seconds)")
    .range(0.1, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_tiempo_enfriamiento, 1.0, "NFSMW",
                      "Cheat menu: how long the cooldown of a pursuit lasts, times this (1: the game's)")
    .range(0.1, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_peso_choque, 1.0, "NFSMW",
                      "Cheat menu: what the player's car weighs when it hits another one, times this (1: the game's)")
    .range(0.1, 50.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_agarre_pinchadas, 0.0, "NFSMW",
                      "Cheat menu: the player's blown tires roll with this much of their grip (0: the game's, which locks "
                      "those wheels)")
    .range(0.0, 1.0);
REXCVAR_DEFINE_BOOL(nfsmw_diag_choques, false, "NFSMW",
                    "Diagnosis only: writes to the log what the player's car hits, with the weights and the speeds before "
                    "and after");
REXCVAR_DEFINE_BOOL(nfsmw_trucos_coches, false, "NFSMW", "Cheat menu: every car is unlocked");
REXCVAR_DEFINE_BOOL(nfsmw_trucos_piezas, false, "NFSMW",
                    "Cheat menu: every part of the shops is unlocked (not those of the back room)");
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_policias, 1.0, "NFSMW",
                      "Cheat menu: how many cops each wave of a pursuit has, times this (1: the game's)")
    .range(0.1, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_tiempo_refuerzos, 1.0, "NFSMW",
                      "Cheat menu: how long backup takes to arrive in a pursuit, times this (1: the game's)")
    .range(0.1, 10.0);
REXCVAR_DEFINE_BOOL(nfsmw_trucos_refuerzos_parados, false, "NFSMW",
                    "Cheat menu: the backup timer of a pursuit does not go down");
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_subida_calor, 1.0, "NFSMW",
                      "Cheat menu: how fast the heat goes up in a pursuit, times this (1: the game's; 0: it does not)")
    .range(0.0, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_bajada_calor, 1.0, "NFSMW",
                      "Cheat menu: how much the heat goes down each time it does, times this (1: the game's; 0: it does "
                      "not)")
    .range(0.0, 10.0);

REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_gasto_nitro, 1.0, "NFSMW",
                      "Cheat menu: how fast the player's nitrous is used up, times this (1: the game's; 0: it is not)")
    .range(0.0, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_recarga_nitro, 1.0, "NFSMW",
                      "Cheat menu: how fast the player's nitrous fills up again, times this (1: the game's; 0: it does not)")
    .range(0.0, 10.0);
REXCVAR_DEFINE_DOUBLE(nfsmw_trucos_empuje_nitro, 1.0, "NFSMW",
                      "Cheat menu: how much torque the player's nitrous adds, times this (1: the game's)")
    .range(0.1, 10.0);

REX_EXTERN(__imp__sub_82366AE0);  // AwardPlayerBounty(r3)
REX_EXTERN(__imp__sub_82366C68);  // GetPlayerBounty() -> r3
REX_EXTERN(__imp__sub_82367A20);  // SetWorldHeat(f1)
REX_EXTERN(__imp__sub_82366FB0);  // player r3's car -> r3
REX_EXTERN(__imp__sub_8231AF38);  // (r3: an object's interfaces, r4: an id) -> r3, the interface or 0
REX_EXTERN(__imp__sub_82117860);  // IPursuit: is its target a player? -> r3
REX_EXTERN(__imp__sub_82117950);  // the pursuit's update
REX_EXTERN(__imp__sub_820E9418);  // a cop's time since it last saw its target -> f1
REX_EXTERN(__imp__sub_8210E438);  // (r3: a pursuit's target) -> f1, its speed in m/s
REX_EXTERN(__imp__sub_8211B260);  // a roadblock's update; r5: where it leaves the distance of its nearest cop
REX_EXTERN(__imp__sub_824317A8);  // a spike strip against a car (r5)
REX_EXTERN(__imp__sub_8241B390);  // the forces of a wheel (r3) of a police car
REX_EXTERN(__imp__sub_8240FFC0);  // ResetDamage of a police car (r3: its damage interface)
REX_EXTERN(__imp__sub_824092B0);  // a car (r3) fills in its sheet (r6) for a collision with another body
REX_EXTERN(__imp__sub_82417880);  // the wheel forces of a racing car (r3: its suspension, r4: its state)
REX_EXTERN(__imp__sub_82424AF0);  // the nitrous of a racing car's engine (r3) -> f1, what multiplies the torque
REX_EXTERN(__imp__sub_82114368);  // a pursuit (r3: its interface at +72) gets a new wave of cops
REX_EXTERN(__imp__sub_82118F80);  // the cops a pursuit (r3) wants on the road (r4: the list, r5: its length)
REX_EXTERN(__imp__sub_822CAE50);  // how many cars of the garage (r3) have these flags (r4)
REX_EXTERN(__imp__sub_822CB180);  // the garage (r3) gets a rival's car (r4: its name's hash)
REX_EXTERN(__imp__sub_824EF948);  // the car made with this name (r3: the hash), or 0
REX_EXTERN(__imp__sub_82404900);  // two bodies (r3, r4) hit each other
REX_EXTERN(__imp__sub_824027C0);  // a body's step (r3)
REX_EXTERN(__imp__sub_82431018);  // resets a car (r3: see above, r4: 1 if asked for with the button) -> r3, done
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
constexpr uint32_t kIdRuedas = 0x8240EDC8;
constexpr uint32_t kIdDanos = 0x820E88A8;       // IDamageable
constexpr uint32_t kIdSuspension = 0x820E5128;  // ISuspension
constexpr uint32_t kReponerPolicia = 0x8240FFC0;    // IDamageable +16 of a police car
constexpr uint32_t kRuedasDePolicia = 0x8241C8D8;   // ISuspension +20 of SuspensionSimple
constexpr float kVelocidadPinchazo = 5.0f;          // m/s: not the cars parked at the strip's roadblock
constexpr float kPinchada = 0.1f;                   // the grip of a police car's blown wheel
constexpr uint32_t kPinchar = 0x8240F220;  // that interface's +12: punctures a tire
constexpr uint32_t kLeerCalor = 0x82106C70;
constexpr uint32_t kLeerNivel = 0x820E92B0;   // IPerpetrator +16: lwz r3,64(r3)
constexpr uint32_t kSinDato = 0x82C5F590;     // the zeros the game reads when an attribute is missing
constexpr uint32_t kTipoHelicoptero = 0x82A2DF44;  // the type of cop that is the helicopter
constexpr uint32_t kOleadaEnNivel = 112, kSubidaEnNivel = 120, kHuidaEnNivel = 144, kRefuerzosEnNivel = 160;
constexpr double kPerdido = 7.0;  // seconds unseen until the police lose the player
constexpr double kDistancia = 15.0;  // metres: a cop closer than this can bust the player
constexpr int kCastigo = 90, kPasoCastigo = 15;  // metres: the same in the two seconds after a reset
constexpr float kAltura = 1.5f;      // and no higher or lower than this
constexpr float kLejos = 3.0e38f;
constexpr int kCalorMinimo = 10, kCalorMaximo = 50;  // in tenths

constexpr uint32_t kFichas = 0x82A391B0;  // the career's markers: 63 of type, detail, 1 if it can be used
constexpr uint32_t kCuantasFichas = 63;
constexpr int kFichasPorTipo = 3;                           // no more of each, to leave room for those that are won
constexpr uint32_t kInmovilEnDatos = 253;                   // in a body's rigidbodyspecs

constexpr uint32_t kDepositoNitro = 252;                    // in a racing car's engine: from 0 to 1
constexpr int64_t kCantidades[] = {10'000, 100'000, 1'000'000};

constexpr uint32_t kTiposDeposito[] = {17, 20, 21};
constexpr uint32_t kGarajeEnPerfil = 1052, kDeCarrera = 0xF0002, kDePapeles = 0x40;
constexpr int kPrimerRival = 15, kUltimoRival = 2;

enum class Aviso { kNinguno, kConduciendo, kSinPartida, kSinCopia, kGarajeLleno, kYaTienes, kSinMasFichas };

// What the menu asks for (0: nothing).
std::atomic<int64_t> g_mas_dinero{0};
std::atomic<int64_t> g_mas_recompensa{0};
std::atomic<int> g_ficha_pedida{0};   // the marker's type
std::atomic<int> g_ficha{0};          // the one chosen in the menu: its place in kFichasDePiezas
std::atomic<int> g_cantidad{0};       // the amount chosen in the menu: its place in kCantidades
std::atomic<int> g_mas_deposito{0};   // times
std::atomic<int> g_rival_pedido{0};   // the rival's number
std::atomic<int> g_rival{15};         // the one chosen in the menu
std::atomic<int> g_calor_pedido{0};  // in tenths
// What the game has now, read while the menu is open (-1: not known).
std::atomic<int64_t> g_dinero{-1};
std::atomic<int64_t> g_recompensa{-1};
std::atomic<int> g_fichas{-1};      // how many there are of the chosen one
std::atomic<int> g_deposito{-1};    // the impound's
std::atomic<int> g_tiene_rival{-1};  // 1: the chosen rival's car is in the garage
std::atomic<int> g_calor_x10{-1};
std::atomic<float> g_kmh{-1.0f};  // the heat level's BustSpeed, without the multiplier
std::atomic<bool> g_metrico{true};
std::atomic<float> g_enfriamiento{-1.0f};  // the heat level's cooldown in seconds, without the multiplier
std::atomic<float> g_refuerzos{-1.0f};     // the heat level's backup time in seconds, without the multiplier
std::atomic<int> g_oleada{-1};             // the heat level's cops in a wave, without the multiplier
// The evade multiplier while the player's pursuit is being updated; 1 the rest of the time.
std::atomic<double> g_escala_evasion{1.0};
// The nearest cop of the pursuit's roadblock, given by its update.
std::atomic<float> g_corte{kLejos};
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
                double f = 0.0, double* devuelto = nullptr) {
  const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64, r6 = ctx.r6.u64;
  const uint64_t r7 = ctx.r7.u64, r8 = ctx.r8.u64, r9 = ctx.r9.u64, r10 = ctx.r10.u64;
  const uint64_t lr = ctx.lr;
  const double f1 = ctx.f1.f64;
  ctx.r3.u64 = a;
  ctx.r4.u64 = b;
  ctx.f1.f64 = f;
  rex::ppc::CallGuest(funcion, ctx, base);
  const uint32_t resultado = ctx.r3.u32;
  if (devuelto) *devuelto = ctx.f1.f64;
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

// The method of an object at this place (in bytes) of its table.
uint32_t Metodo(PPCContext& ctx, uint8_t* base, uint32_t objeto, uint32_t cual) {
  return Llamar(ctx, base, rex::runtime::ResolveIndirectFunction(Leer32(base, Leer32(base, objeto) + cual)), objeto);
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

// The distance the pursuit's update compares with its 15 m: that of the nearest cop.
double PoliciaMasCerca(PPCContext& ctx, uint8_t* base, uint32_t persecucion, uint32_t objetivo) {
  double cerca = g_corte.load(std::memory_order_relaxed);
  const float x = LeerF32(base, objetivo + 32), y = LeerF32(base, objetivo + 36), z = LeerF32(base, objetivo + 40);
  const uint32_t lista = Leer32(base, persecucion + 88), cuantos = Leer32(base, persecucion + 96);
  if (!lista || cuantos > 256) return cerca;
  for (uint32_t k = 0; k < cuantos; ++k) {
    const uint32_t policia = Leer32(base, lista + 4 * k);
    if (!policia || !(Metodo(ctx, base, policia, 136) & 0xFF) || (Metodo(ctx, base, policia, 124) & 0xFF)) continue;
    const uint32_t sitio = Metodo(ctx, base, policia, 12);
    if (!sitio || !(std::fabs(LeerF32(base, sitio + 4) - y) < kAltura)) continue;
    cerca = std::min(cerca, std::hypot(double(LeerF32(base, sitio)) - x, double(LeerF32(base, sitio + 8)) - z));
  }
  return cerca;
}

// After the update worked out what the busted meter goes up (dt / 4; dt after a reset) or down (-dt / 2) by: the same with
// other distances (por: times the usual one; castigo: metres, after a reset).
void CambiarDistancia(PPCContext& ctx, uint8_t* base, uint32_t persecucion, uint32_t perpetrador, double dt, double por,
                      int castigo) {
  const uint32_t objetivo = Leer32(base, persecucion + 180);
  // +296 and +297: the states in which the update does not look at the distance.
  if ((por == 1.0 && castigo >= kCastigo) || !objetivo || !(dt > 0.0) || base[persecucion + 296] || base[persecucion + 297])
    return;
  const uint32_t subir = persecucion + 288;
  const double ahora = LeerF32(base, subir), llena = dt * 0.25, vacia = dt * -0.5;
  const auto es = [dt](double a, double b) { return std::fabs(a - b) < dt * 0.001; };
  const auto despacio = [&] {
    const uint32_t limite = DireccionVelocidad(ctx, base, perpetrador);
    double velocidad = 0.0;
    Llamar(ctx, base, __imp__sub_8210E438, objetivo, 0, 0.0, &velocidad);
    return limite && velocidad < LeerF32(base, limite) / 3.6;
  };
  if (es(ahora, dt)) {  // just reset
    if (castigo >= kCastigo) return;
    const double cerca = PoliciaMasCerca(ctx, base, persecucion, objetivo);
    if (cerca < castigo) return;
    EscribirF32(base, subir, float(cerca < kDistancia * por && despacio() ? llena : vacia));
    return;
  }
  if (por == 1.0) return;
  if (por < 1.0) {
    if (es(ahora, llena) && PoliciaMasCerca(ctx, base, persecucion, objetivo) >= kDistancia * por)
      EscribirF32(base, subir, float(vacia));
    return;
  }
  if (!es(ahora, vacia) || !base[persecucion + 340]) return;  // +340: a cop has seen the player
  if (despacio() && PoliciaMasCerca(ctx, base, persecucion, objetivo) < kDistancia * por)
    EscribirF32(base, subir, float(llena));
}

uint32_t DireccionDinero(const uint8_t* base) {
  const uint32_t datos = Leer32(base, kBaseDatos);
  const uint32_t perfil = datos ? Leer32(base, datos + 16) : 0;
  return perfil ? perfil + kDineroEnPerfil : 0;
}

// The back room's kinds of part, in the menu's order (their names: kNombresFichas).
constexpr uint32_t kFichasDePiezas[] = {2, 7, 5, 1, 6, 4, 3, 8, 10, 9, 12, 11, 16, 14, 15, 13};

// How many markers of a type can be used.
int ContarFichas(const uint8_t* base, uint32_t tipo) {
  int n = 0;
  for (uint32_t k = 0; k < kCuantasFichas; ++k) {
    const uint32_t una = kFichas + 12 * k;
    if (Leer32(base, una) == tipo && Leer32(base, una + 8) == 1) ++n;
  }
  return n;
}

template <size_t N>
int ContarFichas(const uint8_t* base, const uint32_t (&tipos)[N]) {
  int n = 0;
  for (const uint32_t tipo : tipos) n += ContarFichas(base, tipo);
  return n;
}

// One more marker of each of these types.
template <size_t N>
void SumarFichas(uint8_t* base, const uint32_t (&tipos)[N]) {
  const int antes = ContarFichas(base, tipos);
  for (const uint32_t tipo : tipos) {
    if (ContarFichas(base, tipo) >= kFichasPorTipo) continue;
    for (uint32_t k = 0; k < kCuantasFichas; ++k) {
      const uint32_t una = kFichas + 12 * k;
      if (Leer32(base, una)) continue;
      Escribir32(base, una, tipo);
      Escribir32(base, una + 4, 0);
      Escribir32(base, una + 8, 1);
      break;
    }
  }
  const int ahora = ContarFichas(base, tipos);
  if (ahora == antes) Avisar(Aviso::kSinMasFichas);
  REXLOG_INFO("[cheats] markers {} to {}: {} -> {}", tipos[0], tipos[N - 1], antes, ahora);
}

// The game's hash of a rival's car's name.
uint32_t NombreDeRival(int rival) {
  uint32_t h = 0xFFFFFFFFu;
  for (const char c : "BL" + std::to_string(rival)) h = h * 33 + uint8_t(c);
  return h;
}

// Is the car won from this rival in the garage?
bool TieneCocheDeRival(const uint8_t* base, uint32_t garaje, int rival) {
  const uint32_t nombre = NombreDeRival(rival);
  uint32_t suyo = 0;
  for (uint32_t k = 0; k < 200 && !suyo; ++k)
    if (Leer32(base, garaje + 20 * k) == nombre) suyo = garaje + 20 * k;
  if (!suyo) return false;
  for (uint32_t k = 0; k < 200; ++k) {
    const uint32_t uno = garaje + 20 * k, marcas = Leer32(base, uno + 12);
    if (uno != suyo && Leer32(base, uno) != 0xFFFFFFFFu && (marcas & kDePapeles) && (marcas & 2) &&
        Leer32(base, uno + 4) == Leer32(base, suyo + 4) && Leer32(base, uno + 8) == Leer32(base, suyo + 8))
      return true;
  }
  return false;
}

void DarCocheDeRival(PPCContext& ctx, uint8_t* base, uint32_t garaje, int rival) {
  const uint32_t nombre = NombreDeRival(rival);
  const uint32_t antes = garaje ? Llamar(ctx, base, __imp__sub_822CAE50, garaje, kDeCarrera) : 0;
  if (!antes || !Llamar(ctx, base, __imp__sub_824EF948, nombre)) {
    Avisar(Aviso::kSinPartida);
    return;
  }
  if (TieneCocheDeRival(base, garaje, rival)) {
    Avisar(Aviso::kYaTienes);
    return;
  }
  // It takes two entries and two sets of parts: the rival's car as it was made, and the player's copy.
  int entradas = 0, piezas = 0, fichas = 0;
  for (uint32_t k = 0; k < 200; ++k) entradas += Leer32(base, garaje + 20 * k) == 0xFFFFFFFFu;
  for (uint32_t k = 0; k < 75; ++k) piezas += base[garaje + 4000 + 408 * k + 404] == 255;
  for (uint32_t k = 0; k < 25; ++k) fichas += base[garaje + 34600 + 56 * k] == 255;
  if (antes >= 25 || entradas < 2 || piezas < 2 || fichas < 1) {
    Avisar(Aviso::kGarajeLleno);
    REXLOG_INFO("[cheats] no room for BL{}: {} career cars; free: {}, {}, {}", rival, antes, entradas, piezas, fichas);
    return;
  }
  Llamar(ctx, base, __imp__sub_822CB180, garaje, nombre);
  REXLOG_INFO("[cheats] BL{}'s car: {} career cars -> {}", rival, antes,
              Llamar(ctx, base, __imp__sub_822CAE50, garaje, kDeCarrera));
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
  if (const int tipo = g_ficha_pedida.exchange(0, std::memory_order_acquire); tipo > 0) {
    const uint32_t una[] = {uint32_t(tipo)};
    if (dinero)
      SumarFichas(base, una);
    else
      Avisar(Aviso::kSinPartida);
  }
  if (const int veces = g_mas_deposito.exchange(0, std::memory_order_acquire); veces > 0) {
    if (!dinero) Avisar(Aviso::kSinPartida);
    for (int k = 0; dinero && k < std::min(veces, kFichasPorTipo); ++k) SumarFichas(base, kTiposDeposito);
  }
  const uint32_t garaje = dinero ? dinero - kDineroEnPerfil + kGarajeEnPerfil : 0;
  if (const int rival = g_rival_pedido.exchange(0, std::memory_order_acquire); rival > 0)
    DarCocheDeRival(ctx, base, garaje, rival);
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
  g_fichas.store(dinero ? ContarFichas(base, kFichasDePiezas[g_ficha.load(std::memory_order_relaxed)]) : -1, std::memory_order_relaxed);
  g_deposito.store(dinero ? ContarFichas(base, kTiposDeposito) : -1, std::memory_order_relaxed);
  g_tiene_rival.store(garaje ? TieneCocheDeRival(base, garaje, g_rival.load(std::memory_order_relaxed)) : -1,
                      std::memory_order_relaxed);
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
  const uint32_t oleada = ficha ? Leer32(base, ficha + kOleadaEnNivel) : 0;
  g_oleada.store(oleada > 0 && oleada < 1000 ? int(oleada) : -1, std::memory_order_relaxed);
  g_enfriamiento.store(total > kPerdido && total < 10000.0f ? float(total - kPerdido) : -1.0f, std::memory_order_relaxed);
  const float refuerzos = ficha ? LeerF32(base, ficha + kRefuerzosEnNivel) : -1.0f;
  g_refuerzos.store(refuerzos > 0.0f && refuerzos < 10000.0f ? refuerzos : -1.0f, std::memory_order_relaxed);
  if (dinero) g_metrico.store(base[dinero - kDineroEnPerfil + kMetricoEnPerfil] == 1, std::memory_order_relaxed);
}

// The multiplier the backup countdown was made with. The simulation's thread alone uses it.
static double g_refuerzos_por = 1.0;

// The multiplier the cooldown's length was made with (the same thread's).
static double g_enfriamiento_por = 1.0;

// The game takes the cooldown's length (+324, with the evade time) from the heat level only until the cooldown starts:
// one that is running is changed here.
static void CambiarEnfriamiento(uint8_t* base, uint32_t persecucion, double por) {
  const double total = LeerF32(base, persecucion + 324);
  if (por != g_enfriamiento_por && Leer32(base, persecucion + 600) == 2 && total > kPerdido && std::isfinite(total)) {
    const double nuevo = kPerdido + (total - kPerdido) * por / g_enfriamiento_por;
    EscribirF32(base, persecucion + 324, float(nuevo));
    REXLOG_INFO("[cheats] cooldown under way: {:.1f} s -> {:.1f} s; so far {:.1f} s, and {:.1f} s for hiding", total - kPerdido,
                nuevo - kPerdido, LeerF32(base, persecucion + 360) - kPerdido, LeerF32(base, persecucion + 356));
  }
  g_enfriamiento_por = por;
}

// The countdown until backup arrives, during the pursuit's update.
class Refuerzos {
 public:
  Refuerzos(uint8_t* base, uint32_t persecucion, double por, bool parados, double dt)
      : base_(base), estado_(persecucion + 600), reloj_(persecucion + 604) {
    const bool vienen = Leer32(base, estado_) == 1;
    const float queda = LeerF32(base, reloj_);
    if (vienen && std::isfinite(queda) && queda > 0.0f) {
      if (por != g_refuerzos_por) EscribirF32(base, reloj_, float(queda * por / g_refuerzos_por));
      if (parados) {
        antes_ = Leer32(base, reloj_);
        parado_ = true;
        EscribirF32(base, reloj_, float(LeerF32(base, reloj_) + dt + 1.0));  // so that it cannot run out in this call
      }
    }
    g_refuerzos_por = por;
  }
  Refuerzos(const Refuerzos&) = delete;
  Refuerzos& operator=(const Refuerzos&) = delete;
  ~Refuerzos() {
    if (parado_ && Leer32(base_, estado_) == 1) Escribir32(base_, reloj_, antes_);
  }

 private:
  uint8_t* base_;
  uint32_t estado_, reloj_, antes_ = 0;
  bool parado_ = false;
};

// The pursuit's update (sub_82117950; r3: the pursuit, r4: which of its two tasks).
static void Persecucion(PPCContext& ctx, uint8_t* base) {
  const bool nunca = REXCVAR_GET(nfsmw_trucos_nunca_detenido);
  const double detencion = REXCVAR_GET(nfsmw_trucos_tiempo_detencion);
  const double velocidad = REXCVAR_GET(nfsmw_trucos_velocidad_detencion);
  const double distancia = REXCVAR_GET(nfsmw_trucos_distancia_detencion);
  const int castigo = REXCVAR_GET(nfsmw_trucos_castigo_reinicio);
  const double evasion = std::max(REXCVAR_GET(nfsmw_trucos_tiempo_huida), 0.1);
  const double enfriamiento = std::max(REXCVAR_GET(nfsmw_trucos_tiempo_enfriamiento), 0.1);
  const double subida = REXCVAR_GET(nfsmw_trucos_subida_calor);
  const double refuerzos = std::max(REXCVAR_GET(nfsmw_trucos_tiempo_refuerzos), 0.1);
  const bool parados = REXCVAR_GET(nfsmw_trucos_refuerzos_parados);
  const uint32_t persecucion = ctx.r3.u32;
  if ((!nunca && detencion == 1.0 && velocidad == 1.0 && distancia == 1.0 && castigo >= kCastigo && evasion == 1.0 && enfriamiento == 1.0 &&
       subida == 1.0 && refuerzos == 1.0 && g_refuerzos_por == 1.0 && g_enfriamiento_por == 1.0 && !parados) ||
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
  const Refuerzos cuenta(base, persecucion, refuerzos, parados, ctx.f1.f64);
  CambiarEnfriamiento(base, persecucion, enfriamiento);
  Prestado nivel_velocidad, nivel_enfriamiento, nivel_subida, nivel_refuerzos;
  const uint32_t objetivo = Leer32(base, persecucion + 180);  // its target
  const uint32_t perpetrador = Perpetrador(ctx, base, objetivo ? Leer32(base, objetivo + 44) : 0);
  const uint32_t nivel = perpetrador ? Leer32(base, perpetrador + 64) : 0;
  if (const uint32_t ficha = nivel ? Leer32(base, nivel + 8) : 0) {
    nivel_velocidad.Multiplicar(base, DireccionVelocidad(ctx, base, perpetrador), velocidad);
    // It counts from the last time the player was seen: only what is left after the evade time is the cooldown.
    const float total = LeerF32(base, ficha + kHuidaEnNivel);
    if (enfriamiento != 1.0 && total > kPerdido && std::isfinite(total))
      nivel_enfriamiento.Poner(base, ficha + kHuidaEnNivel, kPerdido + (total - kPerdido) * enfriamiento);
    nivel_refuerzos.Multiplicar(base, ficha + kRefuerzosEnNivel, refuerzos);
    nivel_subida.Multiplicar(base, ficha + kSubidaEnNivel, subida > 0.0 ? 1.0 / subida : 1.0e9);
  }
  const uint32_t reloj = persecucion + 360;
  const uint32_t antes = Leer32(base, reloj);
  const double visto = LeerF32(base, reloj);
  const double dt = ctx.f1.f64;
  g_corte.store(kLejos, std::memory_order_relaxed);
  if (evasion == 1.0 || !(visto >= 0.0 && visto < 1.0e6)) {
    __imp__sub_82117950(ctx, base);
    CambiarDistancia(ctx, base, persecucion, perpetrador, dt, nunca ? 1.0 : distancia, nunca ? kCastigo : castigo);
    return;
  }
  // The update is going to add dt: it starts from what makes that the scaled clock dt later.
  EscribirF32(base, reloj, float(AReloj(DeReloj(visto, evasion) + dt, evasion) - dt));
  const uint32_t puesto = Leer32(base, reloj);
  g_escala_evasion.store(evasion, std::memory_order_relaxed);
  __imp__sub_82117950(ctx, base);
  g_escala_evasion.store(1.0, std::memory_order_relaxed);
  if (Leer32(base, reloj) == puesto) Escribir32(base, reloj, antes);  // it returned early and added nothing
  CambiarDistancia(ctx, base, persecucion, perpetrador, dt, nunca ? 1.0 : distancia, nunca ? kCastigo : castigo);
}

// A roadblock's update, called by its pursuit's: how far its nearest cop is.
static void Corte(PPCContext& ctx, uint8_t* base) {
  const uint32_t donde = ctx.r5.u32;
  __imp__sub_8211B260(ctx, base);
  const float lejos = donde ? LeerF32(base, donde) : kLejos;
  g_corte.store(lejos >= 0.0f && lejos < kLejos ? lejos : kLejos, std::memory_order_relaxed);
}

// The blown wheels of the police cars. The simulation's thread alone uses them.
struct Pinchada {
  uint32_t rueda = 0, hueco = 0;    // the wheel, and where the suspension has its address
  uint32_t coche = 0, numero = 0;   // the car and its handle: another car can be given the same memory later
};
static Pinchada g_pinchadas[64];
static int g_cuantas_pinchadas = 0;  // places in use, from the first one
static int g_siguiente_pinchada = 0;

static bool Vale(const uint8_t* base, const Pinchada& p) {
  return p.rueda && Leer32(base, p.hueco) == p.rueda && Leer32(base, p.coche + 8) == p.numero;
}

static bool EstaPinchada(const uint8_t* base, uint32_t rueda) {
  for (int k = 0; k < g_cuantas_pinchadas; ++k)
    if (g_pinchadas[k].rueda == rueda) return Vale(base, g_pinchadas[k]);
  return false;
}

static void ApuntarPinchada(const uint8_t* base, const Pinchada& nueva) {
  int donde = -1;
  for (int k = 0; k < g_cuantas_pinchadas && donde < 0; ++k)
    if (g_pinchadas[k].rueda == nueva.rueda || !Vale(base, g_pinchadas[k])) donde = k;
  if (donde < 0 && g_cuantas_pinchadas < int(std::size(g_pinchadas))) donde = g_cuantas_pinchadas++;
  if (donde < 0) donde = g_siguiente_pinchada++ % int(std::size(g_pinchadas));
  g_pinchadas[donde] = nueva;
}

// Does this point, moving by `paso`, touch the box (its centre at +0, its axes at +16, +32 and +48, its halves at +144)?
static bool TocaCaja(const uint8_t* base, uint32_t caja, const float (&punto)[3], const float (&paso)[3], float radio) {
  float entra = 0.0f, sale = 1.0f;
  for (uint32_t eje = 0; eje < 3; ++eje) {
    float lejos = 0.0f, avance = 0.0f;
    for (uint32_t k = 0; k < 3; ++k) {
      const float a = LeerF32(base, caja + 16 + 16 * eje + 4 * k);
      lejos += (punto[k] - LeerF32(base, caja + 4 * k)) * a;
      avance += paso[k] * a;
    }
    const float mitad = LeerF32(base, caja + 144 + 4 * eje) + radio;
    if (std::fabs(avance) < 1.0e-6f) {
      if (!(std::fabs(lejos) <= mitad)) return false;
      continue;
    }
    const float t0 = (-mitad - lejos) / avance, t1 = (mitad - lejos) / avance;
    entra = std::max(entra, std::min(t0, t1));
    sale = std::min(sale, std::max(t0, t1));
  }
  return entra <= sale;
}

static void PinchosAPolicia(PPCContext& ctx, uint8_t* base, uint32_t caja, uint32_t cuerpo, float tiempo, int que) {
  const uint32_t interfaces = Leer32(base, cuerpo + 4);
  const uint32_t danos = Llamar(ctx, base, __imp__sub_8231AF38, interfaces, kIdDanos);
  if (!danos || Leer32(base, Leer32(base, danos) + 16) != kReponerPolicia) return;
  const uint32_t ruedas = Llamar(ctx, base, __imp__sub_8231AF38, interfaces, kIdSuspension);
  if (!ruedas || Leer32(base, Leer32(base, ruedas) + 20) != kRuedasDePolicia) return;
  const uint32_t suspension = ruedas - 80, coche = Leer32(base, suspension + 52);
  const uint32_t velocidad = Metodo(ctx, base, cuerpo, 36);
  if (!coche || !velocidad) return;
  float paso[3], rapidez = 0.0f;
  for (uint32_t k = 0; k < 3; ++k) {
    const float v = LeerF32(base, velocidad + 4 * k);
    rapidez += v * v;
    paso[k] = v * tiempo;
  }
  if (!(rapidez > kVelocidadPinchazo * kVelocidadPinchazo)) return;
  int nuevas = 0;
  for (uint32_t k = 0; k < 4; ++k) {
    const uint32_t hueco = suspension + 316 + 4 * k, rueda = Leer32(base, hueco);
    if (!rueda || !(LeerF32(base, rueda + 124) > 0.0f) || EstaPinchada(base, rueda)) continue;  // in the air, or done
    const float punto[3] = {LeerF32(base, rueda + 80), LeerF32(base, rueda + 84), LeerF32(base, rueda + 88)};
    if (!TocaCaja(base, caja, punto, paso, LeerF32(base, rueda + 208))) continue;
    ++nuevas;
    if (que == 1) ApuntarPinchada(base, {rueda, hueco, coche, Leer32(base, coche + 8)});
  }
  if (!nuevas) return;
  // Destroy does nothing to a car that already is.
  if (que == 2) Metodo(ctx, base, danos, 28);
  REXLOG_INFO("[cheats] spike strip: police car {:08X}, {} wheels on it, {:.0f} km/h, {}", coche, nuevas,
              std::sqrt(rapidez) * 3.6f, que == 2 ? "wrecked" : "flat");
}

static void RuedaSimple(PPCContext& ctx, uint8_t* base) {
  const uint32_t rueda = ctx.r3.u32;
  if (g_cuantas_pinchadas && REXCVAR_GET(nfsmw_trucos_pinchos_policia) == 1 && EstaPinchada(base, rueda)) {
    EscribirF32(base, rueda + 240, LeerF32(base, rueda + 240) * kPinchada);
  }
  __imp__sub_8241B390(ctx, base);
}

// A police car as new: the game uses them again.
static void ReponerPolicia(PPCContext& ctx, uint8_t* base) {
  if (g_cuantas_pinchadas) {
    const uint32_t coche = Leer32(base, ctx.r3.u32 - 28);
    for (Pinchada& p : g_pinchadas)
      if (p.coche == coche) p = {};
  }
  __imp__sub_8240FFC0(ctx, base);
}

// A spike strip against one of the cars that touch it.
static void Pinchos(PPCContext& ctx, uint8_t* base) {
  if (REXCVAR_GET(nfsmw_trucos_sin_pinchos) && ctx.r5.u32) {
    // Two interfaces of the same car share the list of them (+4).
    const uint32_t coche = Llamar(ctx, base, __imp__sub_82366FB0);
    if (coche && Leer32(base, coche + 4) == Leer32(base, ctx.r5.u32 + 4)) return;
  }
  const int policia = REXCVAR_GET(nfsmw_trucos_pinchos_policia);
  if ((policia == 1 || policia == 2) && ctx.r4.u32 && ctx.r5.u32)
    PinchosAPolicia(ctx, base, ctx.r4.u32, ctx.r5.u32, float(ctx.f1.f64), policia);
  __imp__sub_824317A8(ctx, base);
}

// A wave of cops with the multiplier: never empty.
static int Oleada(int cuantos, double por) { return std::max(1, int(std::lround(cuantos * por))); }

static void NuevaOleada(PPCContext& ctx, uint8_t* base) {
  const uint32_t persecucion = ctx.r3.u32;
  __imp__sub_82114368(ctx, base);
  const double por = REXCVAR_GET(nfsmw_trucos_policias);
  if (por == 1.0 || !(Llamar(ctx, base, __imp__sub_82117860, persecucion) & 0xFF)) return;
  const int cuantos = int(Leer32(base, persecucion + 324)), perdidos = int(Leer32(base, persecucion + 328));
  if (cuantos <= 0 || cuantos >= 1000) return;
  const int ahora = Oleada(cuantos, por);
  // Backup has to be called before the last one is lost, if it was.
  int limite = int(std::lround(perdidos * por));
  if (perdidos < cuantos) limite = std::min(limite, ahora - 1);
  Escribir32(base, persecucion + 324, uint32_t(ahora));
  Escribir32(base, persecucion + 328, uint32_t(limite));
  REXLOG_INFO("[cheats] a wave of {} cops instead of {} (backup after losing more than {}, not {})", ahora, cuantos, limite,
              perdidos);
}

static void PoliciasEnCalle(PPCContext& ctx, uint8_t* base) {
  const uint32_t persecucion = ctx.r3.u32, lista = ctx.r4.u32, longitud = ctx.r5.u32;
  __imp__sub_82118F80(ctx, base);
  const double por = REXCVAR_GET(nfsmw_trucos_policias);
  if (por >= 1.0 || !(Llamar(ctx, base, __imp__sub_82117860, persecucion + 72) & 0xFF)) return;
  const uint32_t n = std::min(Leer32(base, longitud), 8u);  // the callers' lists have room for eight
  const uint32_t helicoptero = Leer32(base, kTipoHelicoptero);
  int suma = 0, puestos = 0;
  for (uint32_t k = 0; k < n; ++k) {
    const uint32_t uno = lista + 24 * k;
    const int cuantos = int(Leer32(base, uno + 16));
    if (Leer32(base, uno + 8) == helicoptero || cuantos <= 0) continue;
    // Each type gets what is missing up to the scaled sum so far, so what is rounded does not pile up.
    suma += cuantos;
    const int ahora = Oleada(suma, por) - puestos;
    Escribir32(base, uno + 16, uint32_t(ahora));
    puestos += ahora;
  }
}

// The unlock system is asked about a car, or about a part.
template <typename Funcion>
static void CocheDesbloqueado(PPCContext& ctx, uint8_t* base, const Funcion& original) {
  if (REXCVAR_GET(nfsmw_trucos_coches)) {
    ctx.r3.u64 = 1;
    return;
  }
  original(ctx, base);
}

template <typename Funcion>
static void PiezaDesbloqueada(PPCContext& ctx, uint8_t* base, const Funcion& original) {
  if (REXCVAR_GET(nfsmw_trucos_piezas) && !(ctx.r7.u32 & 0xFF)) {
    ctx.r3.u64 = 1;
    return;
  }
  original(ctx, base);
}

// Is this behaviour (its car at +52) of player 1's car?
static bool EsDelJugador(PPCContext& ctx, uint8_t* base, uint32_t comportamiento) {
  const uint32_t suyo = Leer32(base, comportamiento + 52);
  const uint32_t coche = suyo ? Llamar(ctx, base, __imp__sub_82366FB0) : 0;
  return coche && Leer32(base, coche + 4) == Leer32(base, suyo + 4);
}

// nfsmw_diag_choques. The simulation's thread alone uses these.
static uint32_t g_diag_cuerpo = 0;   // the body that was hit
static int g_diag_pasos = 0;         // steps of it left to write
static bool g_diag_choque = false;   // inside a hit that is being written
static int64_t g_diag_ultimo = 0;

static uint32_t EstadoDeCuerpo(const uint8_t* base, uint32_t cuerpo) {
  const uint32_t lista = Leer32(base, cuerpo + 120);
  return lista ? Leer32(base, lista) : 0;
}

static std::string TextoDeCuerpo(const uint8_t* base, uint32_t cuerpo) {
  const uint32_t e = EstadoDeCuerpo(base, cuerpo), datos = Leer32(base, cuerpo + 132);
  if (!e) return "no state";
  char t[200];
  std::snprintf(t, sizeof(t), "table %08X mass %.0f flags %04X still %d immovable %d speed %.2f %.2f %.2f turn %.2f",
                Leer32(base, cuerpo), LeerF32(base, e + 44), Leer32(base, e + 28) >> 16, base[e + 109],
                datos ? base[datos + kInmovilEnDatos] : -1, LeerF32(base, e + 32), LeerF32(base, e + 36),
                LeerF32(base, e + 40), LeerF32(base, e + 52));
  return t;
}

static void Choque(PPCContext& ctx, uint8_t* base) {
  if (!REXCVAR_GET(nfsmw_diag_choques)) [[likely]] {
    __imp__sub_82404900(ctx, base);
    return;
  }
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32;
  const bool mio_a = EsDelJugador(ctx, base, a), mio_b = !mio_a && EsDelJugador(ctx, base, b);
  if ((!mio_a && !mio_b) || AhoraMs() - g_diag_ultimo < 400) {
    __imp__sub_82404900(ctx, base);
    return;
  }
  const uint32_t mio = mio_a ? a : b, otro = mio_a ? b : a;
  REXLOG_INFO("[hit] weight {}x; mine before: {}", REXCVAR_GET(nfsmw_trucos_peso_choque), TextoDeCuerpo(base, mio));
  REXLOG_INFO("[hit] other before: {}", TextoDeCuerpo(base, otro));
  g_diag_choque = true;
  __imp__sub_82404900(ctx, base);
  g_diag_choque = false;
  if (!(ctx.r3.u32 & 0xFF)) {
    REXLOG_INFO("[hit] no answer");
    return;
  }
  g_diag_ultimo = AhoraMs();
  g_diag_cuerpo = otro;
  g_diag_pasos = 12;
  REXLOG_INFO("[hit] mine after: {}", TextoDeCuerpo(base, mio));
  REXLOG_INFO("[hit] other after: {}", TextoDeCuerpo(base, otro));
}

static void PasoDeCuerpo(PPCContext& ctx, uint8_t* base) {
  const uint32_t cuerpo = ctx.r3.u32;
  if (g_diag_pasos <= 0 || cuerpo != g_diag_cuerpo) [[likely]] {
    __imp__sub_824027C0(ctx, base);
    return;
  }
  --g_diag_pasos;
  const std::string antes = TextoDeCuerpo(base, cuerpo);
  __imp__sub_824027C0(ctx, base);
  REXLOG_INFO("[hit] step: {} -> {}", antes, TextoDeCuerpo(base, cuerpo));
}

static void PesoEnChoque(PPCContext& ctx, uint8_t* base) {
  const uint32_t cuerpo = ctx.r3.u32, otro = ctx.r4.u32, ficha = ctx.r6.u32;
  const double por = REXCVAR_GET(nfsmw_trucos_peso_choque);
  // A truck or a trailer hit by the player's car can be moved.
  const uint32_t datos = por > 1.0 ? Leer32(base, cuerpo + 132) : 0;
  const uint8_t inmovil = datos ? base[datos + kInmovilEnDatos] : 0;
  const bool soltar = inmovil && otro && EsDelJugador(ctx, base, otro);
  if (soltar) base[datos + kInmovilEnDatos] = 0;
  __imp__sub_824092B0(ctx, base);
  const uint8_t fijo = base[ficha + 224];
  if (soltar) {
    base[datos + kInmovilEnDatos] = inmovil;
    base[ficha + 224] = 0;  // the data is not the only thing that can fix it
  }
  if (g_diag_choque) {
    REXLOG_INFO("[hit] sheet of {:08X}: freed {} fixed {} (was {}) until {:.2f} mass {:.0f} share {:.2f} no push {}", cuerpo, soltar,
                base[ficha + 224], fijo, LeerF32(base, ficha + 228), LeerF32(base, ficha + 232), LeerF32(base, ficha + 308),
                base[ficha + 312]);
  }
  if (por == 1.0 || !EsDelJugador(ctx, base, cuerpo)) return;
  const float masa = LeerF32(base, ficha + 232);
  if (!std::isfinite(masa) || masa <= 0.0f) return;
  for (uint32_t k = 128; k <= 136; k += 4) EscribirF32(base, ficha + k, float(LeerF32(base, ficha + k) * por));
  EscribirF32(base, ficha + 232, float(masa * por));
  EscribirF32(base, ficha + 236, float(1.0 / (masa * por)));
}

static void FuerzasDeRuedas(PPCContext& ctx, uint8_t* base) {
  const uint32_t suspension = ctx.r3.u32, estado = ctx.r4.u32;
  const double agarre = REXCVAR_GET(nfsmw_trucos_agarre_pinchadas);
  const uint32_t pinchadas = base[estado + 207];  // the low byte of the u16: a bit for each wheel
  if (agarre <= 0.0 || !(pinchadas & 0xF) || !EsDelJugador(ctx, base, suspension)) {
    __imp__sub_82417880(ctx, base);
    return;
  }
  base[estado + 207] = 0;
  __imp__sub_82417880(ctx, base);
  base[estado + 207] = uint8_t(pinchadas);
  for (uint32_t k = 0; k < 4; ++k) {
    const uint32_t rueda = Leer32(base, suspension + 452 + 4 * k);
    if (rueda && (pinchadas >> k & 1)) EscribirF32(base, rueda + 248, float(LeerF32(base, rueda + 248) * agarre));
  }
}

static void Nitro(PPCContext& ctx, uint8_t* base) {
  const uint32_t motor = ctx.r3.u32;
  const double gasto = REXCVAR_GET(nfsmw_trucos_gasto_nitro), recarga = REXCVAR_GET(nfsmw_trucos_recarga_nitro);
  const double empuje = REXCVAR_GET(nfsmw_trucos_empuje_nitro);
  if ((gasto == 1.0 && recarga == 1.0 && empuje == 1.0) || !EsDelJugador(ctx, base, motor)) {
    __imp__sub_82424AF0(ctx, base);
    return;
  }
  const float antes = LeerF32(base, motor + kDepositoNitro);
  __imp__sub_82424AF0(ctx, base);
  const float ahora = LeerF32(base, motor + kDepositoNitro);
  const double por = ahora < antes ? gasto : recarga;
  // A step that ends it, or fills it, still does: a part of what is left each time would never get there.
  const bool tope = ahora <= 0.0f || ahora >= 1.0f;
  if (ahora != antes && por != 1.0 && !(tope && por > 0.0))
    EscribirF32(base, motor + kDepositoNitro, float(std::clamp(antes + (double(ahora) - antes) * por, 0.0, 1.0)));
  if (ctx.f1.f64 > 1.0) ctx.f1.f64 = double(float(1.0 + (ctx.f1.f64 - 1.0) * empuje));
}

// A car is put back on the road.
static void Reinicio(PPCContext& ctx, uint8_t* base) {
  const uint32_t reiniciado = Leer32(base, ctx.r3.u32 - 28);
  __imp__sub_82431018(ctx, base);
  if (!REXCVAR_GET(nfsmw_trucos_reinicio_ruedas) || !(ctx.r3.u32 & 0xFF) || !reiniciado) return;
  const uint32_t coche = Llamar(ctx, base, __imp__sub_82366FB0);
  const uint32_t interfaces = coche ? Leer32(base, coche + 4) : 0;
  if (!interfaces || interfaces != Leer32(base, reiniciado + 4)) return;
  const uint32_t ruedas = Llamar(ctx, base, __imp__sub_8231AF38, interfaces, kIdRuedas);
  if (!ruedas || Leer32(base, Leer32(base, ruedas) + 12) != kPinchar) return;
  const uint32_t estado = Leer32(base, ruedas + 28);
  for (uint32_t k = 12; k <= 28; k += 4) Escribir32(base, ruedas + k, 0);
  REXLOG_INFO("[cheats] reset: tires {:08X} -> 0", estado);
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
// The tabs.
Texto kPersecucion = {"Pursuit", "Poursuite", "Verfolgung", "Inseguimento", "Persecución", "Pościg", "Погоня", "Perseguição",
                      "追跡", "추격", "追捕", "追捕"};
Texto kCoche = {"Car", "Voiture", "Auto", "Auto", "Coche", "Samochód", "Машина", "Carro", "車", "차량", "车辆", "車輛"};
Texto kCarrera = {"Career", "Carrière", "Karriere", "Carriera", "Carrera", "Kariera", "Карьера", "Carreira", "キャリア", "커리어",
                  "生涯", "生涯"};
Texto kCantidad = {"Amount", "Montant", "Betrag", "Importo", "Cantidad", "Kwota", "Сумма", "Quantia", "金額", "금액", "数额", "數額"};
Texto kAyudaCantidad = {
    "How much the next two rows add.",
    "Ce qu'ajoutent les deux lignes suivantes.",
    "So viel fügen die nächsten beiden Zeilen hinzu.",
    "Quanto aggiungono le due righe seguenti.",
    "Lo que suman las dos filas siguientes.",
    "Tyle dodają dwa następne wiersze.",
    "Сколько добавляют две следующие строки.",
    "Quanto adicionam as duas linhas seguintes.",
    "次の2つの項目で加算する額です。",
    "다음 두 항목이 더하는 금액입니다.",
    "下面两行所增加的数额。",
    "下面兩行所增加的數額。",
};
Texto kGastoNitro = {"Nitrous use", "Usage du nitro", "Lachgasverbrauch", "Consumo protossido", "Gasto de nitro", "Zużycie nitro",
                     "Расход нитро", "Gasto de nitro", "ナイトロ消費", "니트로 소모", "氮气消耗", "氮氣消耗"};
Texto kRecargaNitro = {"Nitrous recharge", "Recharge du nitro", "Lachgas-Aufladung", "Ricarica protossido", "Recarga de nitro",
                       "Ładowanie nitro", "Зарядка нитро", "Recarga de nitro", "ナイトロ回復", "니트로 충전", "氮气恢复",
                       "氮氣恢復"};
Texto kEmpujeNitro = {"Nitrous boost", "Poussée du nitro", "Lachgasschub", "Spinta protossido", "Empuje del nitro", "Moc nitro",
                      "Сила нитро", "Impulso do nitro", "ナイトロの加速力", "니트로 추진력", "氮气推力", "氮氣推力"};
Texto kAyudaGastoNitro = {
    "How fast your nitrous is used up. 0x: it never runs out. 1x is the game's.",
    "Vitesse à laquelle votre nitro se vide. 0x : il ne s'épuise jamais. 1x est la valeur du jeu.",
    "Wie schnell dein Lachgas verbraucht wird. 0x: Es geht nie aus. 1x ist der Wert des Spiels.",
    "Quanto in fretta si consuma il protossido. 0x: non finisce mai. 1x è quello del gioco.",
    "Lo rápido que se gasta tu nitro. 0x: no se acaba nunca. 1x es lo del juego.",
    "Jak szybko zużywa się nitro. 0x: nigdy się nie kończy. 1x to wartość gry.",
    "Как быстро расходуется нитро. 0x: не кончается. 1x — как в игре.",
    "A rapidez com que o teu nitro se gasta. 0x: nunca acaba. 1x é o do jogo.",
    "ナイトロが減る速さです。0xではなくなりません。1xはゲーム本来の値です。",
    "니트로가 줄어드는 속도입니다. 0x: 떨어지지 않습니다. 1x는 게임 기본값입니다.",
    "氮气消耗的速度。0x：永不耗尽。1x 为游戏原值。",
    "氮氣消耗的速度。0x：永不耗盡。1x 為遊戲原值。",
};
Texto kAyudaRecargaNitro = {
    "How fast your nitrous fills up again as you drive. 0x: it does not. 1x is the game's.",
    "Vitesse à laquelle votre nitro se recharge en roulant. 0x : jamais. 1x est la valeur du jeu.",
    "Wie schnell sich dein Lachgas beim Fahren auflädt. 0x: gar nicht. 1x ist der Wert des Spiels.",
    "Quanto in fretta si ricarica il protossido guidando. 0x: non si ricarica. 1x è quello del gioco.",
    "Lo rápido que se recarga tu nitro al conducir. 0x: no se recarga. 1x es lo del juego.",
    "Jak szybko nitro ładuje się podczas jazdy. 0x: wcale. 1x to wartość gry.",
    "Как быстро нитро заряжается на ходу. 0x: не заряжается. 1x — как в игре.",
    "A rapidez com que o teu nitro recarrega ao conduzir. 0x: não recarrega. 1x é o do jogo.",
    "走行中にナイトロが回復する速さです。0xでは回復しません。1xはゲーム本来の値です。",
    "주행 중 니트로가 다시 차는 속도입니다. 0x: 차지 않습니다. 1x는 게임 기본값입니다.",
    "行驶时氮气恢复的速度。0x：不恢复。1x 为游戏原值。",
    "行駛時氮氣恢復的速度。0x：不恢復。1x 為遊戲原值。",
};
Texto kAyudaEmpujeNitro = {
    "How hard your nitrous pushes the car. A lot of it can make the wheels spin. 1x is the game's.",
    "Force de poussée de votre nitro. Trop forte, elle peut faire patiner les roues. 1x est la valeur du jeu.",
    "Wie stark dein Lachgas das Auto anschiebt. Zu viel lässt die Räder durchdrehen. 1x ist der Wert des Spiels.",
    "Quanto spinge il protossido. Troppa spinta può far slittare le ruote. 1x è quello del gioco.",
    "La fuerza con la que empuja tu nitro. Si es mucha, las ruedas pueden patinar. 1x es lo del juego.",
    "Jak mocno nitro popycha samochód. Zbyt duża moc może zrywać przyczepność kół. 1x to wartość gry.",
    "Как сильно нитро толкает машину. При большой силе колёса могут буксовать. 1x — как в игре.",
    "A força com que o teu nitro empurra o carro. Se for muita, as rodas podem patinar. 1x é o do jogo.",
    "ナイトロが車を押す強さです。強すぎるとホイールスピンすることがあります。1xはゲーム本来の値です。",
    "니트로가 차를 미는 힘입니다. 너무 강하면 바퀴가 헛돌 수 있습니다. 1x는 게임 기본값입니다.",
    "氮气推动车辆的力度。力度过大可能导致车轮打滑。1x 为游戏原值。",
    "氮氣推動車輛的力度。力度過大可能導致車輪打滑。1x 為遊戲原值。",
};
Texto kCalor = {"Heat level", "Niveau de recherche", "Fahndungslevel", "Livello di ricercato", "Nivel de búsqueda",
                "Poziom pościgu", "Уровень розыска", "Nível de procurado", "手配レベル", "수배 레벨", "通缉等级", "通緝等級"};
Texto kDinero = {"Add money", "Ajouter de l'argent", "Geld hinzufügen", "Aggiungi denaro", "Sumar dinero", "Dodaj pieniądze",
                 "Добавить деньги", "Adicionar dinheiro", "所持金を加算", "돈 추가", "增加金钱", "增加金錢"};
Texto kRecompensa = {"Add bounty", "Ajouter une prime", "Kopfgeld hinzufügen", "Aggiungi taglia", "Sumar recompensa",
                     "Dodaj nagrodę", "Добавить награду", "Adicionar recompensa", "賞金を加算", "현상금 추가", "增加悬赏金",
                     "增加懸賞金"};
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
Texto kDistanciaDetencion = {"Busted distance", "Distance d'arrestation", "Verhaftungsabstand", "Distanza per l'arresto",
                             "Distancia de detención", "Odległość złapania", "Дистанция ареста", "Distância de detenção",
                             "逮捕される距離", "체포 거리", "被捕距离", "被捕距離"};
Texto kSinPinchos = {"Spike-proof tires", "Pneus anti-herses", "Nagelsichere Reifen", "Gomme antichiodo",
                     "Ruedas a prueba de pinchos", "Opony odporne na kolce", "Шины против шипов", "Pneus à prova de pregos",
                     "スパイク無効タイヤ", "스파이크 방지 타이어", "防钉刺轮胎", "防釘刺輪胎"};
Texto kReinicioRuedas = {"Reset fixes tires", "Pneus réparés au reset", "Reset repariert Reifen", "Il reset ripara le gomme",
                         "Reiniciar repara ruedas", "Reset naprawia opony", "Сброс чинит шины", "Reiniciar repara pneus",
                         "リセットでタイヤ修理", "리셋 시 타이어 수리", "重置时修复轮胎", "重置時修復輪胎"};
Texto kCoches = {"Unlock all cars", "Débloquer les voitures", "Alle Autos freischalten", "Sblocca tutte le auto",
                 "Desbloquear coches", "Odblokuj samochody", "Открыть все машины", "Desbloquear carros", "全車両を解除",
                 "모든 차량 잠금 해제", "解锁所有车辆", "解鎖所有車輛"};
Texto kPiezas = {"Unlock all parts", "Débloquer les pièces", "Alle Teile freischalten", "Sblocca tutti i pezzi",
                 "Desbloquear piezas", "Odblokuj części", "Открыть все детали", "Desbloquear peças", "全パーツを解除",
                 "모든 부품 잠금 해제", "解锁所有部件", "解鎖所有部件"};
Texto kAyudaCoches = {
    "Every car can be chosen or bought. Reopen the menu to see them. Off: as before, but you keep the cars you bought.",
    "Toutes les voitures sont disponibles. Rouvrez le menu pour les voir. Désactivé : vous gardez celles achetées.",
    "Alle Autos sind verfügbar. Öffne das Menü neu, um sie zu sehen. Aus: Gekaufte Autos behältst du.",
    "Tutte le auto sono disponibili. Riapri il menu per vederle. No: tieni quelle comprate.",
    "Se pueden elegir o comprar todos los coches. Vuelve a abrir el menú para verlos. No: conservas los comprados.",
    "Wszystkie samochody są dostępne. Otwórz menu ponownie, aby je zobaczyć. Wył.: kupione zostają.",
    "Доступны все машины. Откройте меню заново, чтобы их увидеть. Выкл.: купленные остаются.",
    "Todos os carros ficam disponíveis. Reabre o menu para os ver. Não: ficas com os que compraste.",
    "すべての車を選択・購入できます。メニューを開き直すと表示されます。オフにしても購入した車は残ります。",
    "모든 차량을 선택하거나 구입할 수 있습니다. 메뉴를 다시 열면 보입니다. 꺼도 구입한 차량은 남습니다.",
    "可选择或购买所有车辆。重新打开菜单即可看到。关闭后已购车辆仍会保留。",
    "可選擇或購買所有車輛。重新開啟選單即可看到。關閉後已購車輛仍會保留。",
};
Texto kAyudaPiezas = {
    "The shops sell every part; you still pay for them. Reopen the shop to see them. Back room parts still need markers.",
    "Les magasins vendent toutes les pièces, toujours payantes. Rouvrez le magasin. L'arrière-boutique exige des marqueurs.",
    "Die Läden verkaufen alle Teile, du zahlst weiterhin. Laden neu öffnen. Das Hinterzimmer braucht weiter Marker.",
    "I negozi vendono tutti i pezzi, sempre a pagamento. Riapri il negozio. Il retrobottega richiede ancora i gettoni.",
    "Las tiendas venden todas las piezas, pagándolas. Vuelve a abrir la tienda. La trastienda sigue pidiendo marcadores.",
    "Sklepy sprzedają wszystkie części, nadal za pieniądze. Otwórz sklep ponownie. Zaplecze wymaga znaczników.",
    "В магазинах есть все детали, но за деньги. Откройте магазин заново. Для подсобки по-прежнему нужны маркеры.",
    "As lojas vendem todas as peças, sempre pagas. Reabre a loja. A sala das traseiras ainda exige marcadores.",
    "ショップで全パーツを購入できます（有料）。開き直すと表示されます。裏部屋のパーツにはマーカーが必要です。",
    "상점에서 모든 부품을 살 수 있습니다(유료). 상점을 다시 여세요. 뒷방 부품은 여전히 마커가 필요합니다.",
    "商店出售所有部件，仍需付款。重新打开商店即可看到。密室部件仍需要标记。",
    "商店出售所有部件，仍需付款。重新開啟商店即可看到。密室部件仍需要標記。",
};
Texto kFichasTexto = {"Unique part marker", "Marqueur de pièce", "Marker für Teile", "Gettone pezzo unico",
                      "Marcador de pieza", "Znacznik części", "Маркер детали", "Marcador de peça", "パーツのマーカー",
                      "부품 마커", "独特部件标记", "獨特部件標記"};
Texto kDarFicha = {"Add this marker", "Ajouter ce marqueur", "Marker hinzufügen", "Aggiungi il gettone", "Añadir el marcador",
                   "Dodaj znacznik", "Добавить маркер", "Adicionar o marcador", "マーカーを追加", "마커 추가", "添加标记",
                   "新增標記"};
// The kinds of kFichasDePiezas, in its order.
Texto kNombresFichas[] = {
    {"Engine", "Moteur", "Motor", "Motore", "Motor", "Silnik", "Двигатель", "Motor", "エンジン", "엔진", "引擎", "引擎"},
    {"Transmission", "Transmission", "Getriebe", "Trasmissione", "Transmisión", "Skrzynia biegów", "Трансмиссия",
     "Transmissão", "トランスミッション", "변속기", "变速箱", "變速箱"},
    // The game's data calls it chassis; its shops, suspension.
    {"Suspension", "Suspension", "Fahrwerk", "Sospensioni", "Suspensión", "Zawieszenie", "Подвеска", "Suspensão",
     "サスペンション", "서스펜션", "悬挂", "懸吊"},
    {"Brakes", "Freins", "Bremsen", "Freni", "Frenos", "Hamulce", "Тормоза", "Travões", "ブレーキ", "브레이크", "刹车", "煞車"},
    {"Tires", "Pneus", "Reifen", "Pneumatici", "Neumáticos", "Opony", "Шины", "Pneus", "タイヤ", "타이어", "轮胎", "輪胎"},
    {"Turbo/supercharger", "Turbo/compresseur", "Turbo/Kompressor", "Turbo/compressore", "Turbo/compresor",
     "Turbo/kompresor", "Турбо/компрессор", "Turbo/compressor", "ターボ／過給機", "터보/슈퍼차저", "涡轮/机械增压",
     "渦輪/機械增壓"},
    {"Nitrous", "Nitro", "Lachgas", "Protossido", "Nitro", "Nitro", "Нитро", "Nitro", "ナイトロ", "니트로", "氮气", "氮氣"},
    {"Body kit", "Kit carrosserie", "Bodykit", "Kit carrozzeria", "Kit de carrocería", "Pakiet nadwozia", "Обвес",
     "Kit de carroçaria", "ボディキット", "바디 키트", "车身套件", "車身套件"},
    {"Spoiler", "Aileron", "Spoiler", "Spoiler", "Alerón", "Spoiler", "Спойлер", "Aileron", "スポイラー", "스포일러", "尾翼", "尾翼"},
    {"Hood", "Capot", "Motorhaube", "Cofano", "Capó", "Maska", "Капот", "Capô", "ボンネット", "보닛", "引擎盖", "引擎蓋"},
    {"Roof scoop", "Prise d'air de toit", "Dachlufteinlass", "Presa d'aria", "Toma de aire", "Wlot dachowy",
     "Воздухозаборник", "Entrada de ar", "ルーフスクープ", "루프 스쿠프", "车顶进气口", "車頂進氣口"},
    {"Rims", "Jantes", "Felgen", "Cerchi", "Llantas", "Felgi", "Диски", "Jantes", "ホイール", "휠", "轮毂", "輪圈"},
    {"Paint", "Peinture", "Lackierung", "Vernice", "Pintura", "Lakier", "Краска", "Pintura", "ペイント", "페인트", "喷漆", "噴漆"},
    {"Vinyls", "Vinyles", "Vinyls", "Vinili", "Vinilos", "Winyle", "Винилы", "Vinis", "バイナル", "바이닐", "车身贴花", "車身貼花"},
    {"Decals", "Autocollants", "Aufkleber", "Decalcomanie", "Calcomanías", "Naklejki", "Наклейки", "Decalques", "デカール",
     "데칼", "贴纸", "貼紙"},
    {"Gauges", "Compteurs", "Instrumente", "Strumenti", "Indicadores", "Wskaźniki", "Приборы", "Mostradores", "メーター",
     "계기판", "仪表", "儀表"},
};
static_assert(std::size(kNombresFichas) == std::size(kFichasDePiezas));
Texto kAyudaFichas = {
    "Choose a kind of unique part, then add a marker for it, up to three. Spend it in the shops' back room.",
    "Choisissez un type de pièce unique, puis ajoutez son marqueur, trois au plus. À utiliser dans l'arrière-boutique.",
    "Wähle eine Art von Einzelteil und füge ihren Marker hinzu, höchstens drei. Einlösbar im Hinterzimmer der Läden.",
    "Scegli un tipo di pezzo unico e aggiungi il suo gettone, al massimo tre. Si usa nel retrobottega.",
    "Elige un tipo de pieza única y añade su marcador, hasta tres. Se gasta en la trastienda de las tiendas.",
    "Wybierz rodzaj unikatowej części i dodaj jej znacznik, do trzech. Użyj go na zapleczu sklepu.",
    "Выберите вид уникальной детали и добавьте её маркер, не больше трёх. Тратится в подсобке магазина.",
    "Escolhe um tipo de peça única e adiciona o seu marcador, até três. Usa-se na sala das traseiras.",
    "ユニークパーツの種類を選び、マーカーを追加します（3つまで）。ショップの裏部屋で使えます。",
    "고유 부품 종류를 골라 마커를 추가합니다(3개까지). 상점 뒷방에서 사용합니다.",
    "选择一种独特部件，然后添加其标记，最多三个。在商店密室使用。",
    "選擇一種獨特部件，然後新增其標記，最多三個。在商店密室使用。",
};
Texto kSinMasFichas = {
    "Not done: no more of these markers can be added. Use one first.",
    "Rien n'a été fait : impossible d'ajouter d'autres marqueurs de ce type. Utilisez-en un d'abord.",
    "Nicht ausgeführt: Mehr von diesen Markern sind nicht möglich. Benutze zuerst einen.",
    "Non eseguito: non si possono aggiungere altri gettoni di questo tipo. Usane prima uno.",
    "No se ha hecho: no se pueden añadir más marcadores de estos. Gasta antes uno.",
    "Nie wykonano: nie można dodać więcej takich znaczników. Najpierw użyj jednego.",
    "Не выполнено: больше таких маркеров добавить нельзя. Сначала потратьте один.",
    "Não foi feito: não se podem adicionar mais marcadores destes. Usa primeiro um.",
    "実行できません。このマーカーはこれ以上追加できません。先に使ってください。",
    "실행하지 못했습니다. 이 마커는 더 추가할 수 없습니다. 먼저 하나를 사용하세요.",
    "未执行：无法再添加此类标记。请先使用一个。",
    "未執行：無法再新增此類標記。請先使用一個。",
};
Texto kTiempoRefuerzos = {"Backup timer", "Délai des renforts", "Verstärkungszeit", "Tempo dei rinforzi",
                          "Tiempo de refuerzos", "Czas do posiłków", "Время подкрепления", "Tempo dos reforços",
                          "応援までの時間", "지원 도착 시간", "增援计时", "增援計時"};
Texto kRefuerzosParados = {"Freeze backup timer", "Bloquer les renforts", "Verstärkung anhalten", "Blocca i rinforzi",
                           "Congelar refuerzos", "Zatrzymaj posiłki", "Остановить подкрепление", "Congelar reforços",
                           "応援タイマーを停止", "지원 타이머 정지", "冻结增援计时", "凍結增援計時"};
Texto kAyudaTiempoRefuerzos = {
    "How long backup takes to arrive once it is called. Higher is easier. The game's changes with the heat level.",
    "Le temps que mettent les renforts à arriver. Plus haut : plus facile. Celui du jeu dépend du niveau de recherche.",
    "Wie lange gerufene Verstärkung braucht. Höher ist leichter. Die Zeit des Spiels hängt vom Fahndungslevel ab.",
    "Quanto impiegano i rinforzi ad arrivare. Più alto è più facile. Quello del gioco dipende dal livello di ricercato.",
    "Lo que tardan en llegar los refuerzos. Más alto es más fácil. El del juego depende del nivel de búsqueda.",
    "Jak długo jadą wezwane posiłki. Więcej jest łatwiej. Wartość gry zależy od poziomu pościgu.",
    "Сколько едет вызванное подкрепление. Больше — легче. Значение игры зависит от уровня розыска.",
    "Quanto demoram os reforços a chegar. Mais alto é mais fácil. O do jogo depende do nível de procurado.",
    "応援を呼んでから到着するまでの時間です。高いほど簡単です。本来の値は手配レベルで変わります。",
    "지원 요청 후 도착까지의 시간입니다. 높을수록 쉽습니다. 기본값은 수배 레벨에 따라 다릅니다.",
    "呼叫增援后到达所需的时间。越高越容易。游戏原值随通缉等级变化。",
    "呼叫增援後到達所需的時間。越高越容易。遊戲原值隨通緝等級變化。",
};
Texto kAyudaRefuerzosParados = {
    "The countdown to backup stops, so it never arrives. Turn it off and it goes on from where it was.",
    "Le compte à rebours des renforts s'arrête : ils n'arrivent jamais. Désactivé, il reprend où il en était.",
    "Der Countdown der Verstärkung steht still, sie kommt nie an. Aus: Er läuft von dort weiter.",
    "Il conto alla rovescia dei rinforzi si ferma e non arrivano mai. No: riprende da dov'era.",
    "La cuenta atrás de los refuerzos se para y no llegan nunca. No: sigue desde donde estaba.",
    "Odliczanie do posiłków staje, więc nigdy nie dotrą. Wył.: rusza od tego samego miejsca.",
    "Отсчёт до подкрепления стоит, и оно не приезжает. Выкл.: отсчёт продолжается с того же места.",
    "A contagem dos reforços para e eles nunca chegam. Não: continua de onde estava.",
    "応援到着のカウントダウンが止まり、応援は来ません。オフにすると続きから再開します。",
    "지원 도착 카운트다운이 멈춰 지원이 오지 않습니다. 끄면 멈춘 곳부터 이어집니다.",
    "增援倒计时停止，增援永不到达。关闭后从停止处继续。",
    "增援倒數停止，增援永不到達。關閉後從停止處繼續。",
};
// From the fifteenth to the second, with the cars made for them.
constexpr const char* kRivales[] = {"Sonny (Golf GTI)",   "Taz (IS300)",       "Vic (Supra)",     "Izzy (RX-8)",
                                    "Big Lou (Eclipse)",  "Baron (Cayman S)",  "Earl (Lancer Evo)", "Jewels (Mustang GT)",
                                    "Kaze (CLK 500)",     "Ming (Gallardo)",   "Webster (Corvette)", "JV (Viper)",
                                    "Ronnie (DB9)",       "Bull (SLR)"};
Texto kDepositoTexto = {"Impound markers", "Marqueurs de fourrière", "Marker: Verwahrung", "Gettoni sequestro",
                        "Marcadores de depósito", "Znaczniki: parking", "Маркеры штрафстоянки", "Marcadores do parque",
                        "押収マーカー", "압류 마커", "扣押标记", "扣押標記"};
Texto kAyudaDeposito = {
    "Adds three markers: get out of a bust, one more impound strike and release an impounded car. Up to three of each.",
    "Ajoute trois marqueurs : éviter l'arrestation, un avertissement de plus et libérer une voiture. Trois de chaque au plus.",
    "Gibt drei Marker: Verhaftung entgehen, ein Verwarnungsfeld mehr und Auto auslösen. Höchstens drei von jedem.",
    "Aggiunge tre gettoni: evitare l'arresto, un'ammonizione in più e riscattare un'auto. Al massimo tre per tipo.",
    "Añade tres marcadores: librarse de una detención, un aviso más y sacar un coche del depósito. Hasta tres de cada uno.",
    "Dodaje trzy znaczniki: uniknięcie aresztu, dodatkowe ostrzeżenie i odzyskanie auta. Do trzech każdego.",
    "Даёт три маркера: уйти от ареста, ещё одно предупреждение и вернуть машину. Не больше трёх каждого.",
    "Adiciona três marcadores: escapar a uma detenção, mais um aviso e libertar um carro. Até três de cada.",
    "3種類のマーカーを追加します：逮捕の回避、押収までの猶予、押収車の返還（各3つまで）。",
    "마커 3종을 추가합니다: 체포 모면, 압류 경고 한도 추가, 압류 차량 회수(각 3개까지).",
    "增加三种标记：免于被捕、增加一次扣押警告、取回被扣车辆。每种最多三个。",
    "增加三種標記：免於被捕、增加一次扣押警告、取回被扣車輛。每種最多三個。",
};
Texto kRivalTexto = {"Rival", "Rival", "Rivale", "Rivale", "Rival", "Rywal", "Соперник", "Rival", "ライバル", "라이벌", "对手", "對手"};
Texto kDarRival = {"Get the rival's car", "Obtenir sa voiture", "Auto des Rivalen holen", "Ottieni la sua auto",
                   "Conseguir su coche", "Zdobądź jego auto", "Получить его машину", "Obter o carro dele", "ライバルの車を入手",
                   "라이벌 차량 받기", "获得对手的车", "獲得對手的車"};
Texto kAyudaRival = {
    "Choose a Blacklist rival, then get their car as if you had won its pink slip. Needs a free place in your garage.",
    "Choisissez un rival de la Blacklist, puis obtenez sa voiture comme si vous aviez gagné sa carte grise.",
    "Wähle einen Blacklist-Rivalen und hol dir sein Auto, als hättest du den Fahrzeugbrief gewonnen.",
    "Scegli un rivale della Blacklist e ottieni la sua auto come se avessi vinto il libretto.",
    "Elige un rival de la Blacklist y consigue su coche como si hubieras ganado sus papeles. Necesita sitio en el garaje.",
    "Wybierz rywala z Czarnej Listy i zdobądź jego auto, jakbyś wygrał dowód rejestracyjny.",
    "Выберите соперника из Чёрного списка и получите его машину, как будто выиграли её документы.",
    "Escolhe um rival da Blacklist e fica com o carro dele, como se tivesses ganho os documentos.",
    "ブラックリストのライバルを選び、その車を入手します。ガレージに空きが必要です。",
    "블랙리스트 라이벌을 골라 그 차량을 받습니다. 차고에 빈자리가 필요합니다.",
    "选择黑名单对手，获得其车辆，如同赢得车辆所有权。车库需有空位。",
    "選擇黑名單對手，獲得其車輛，如同贏得車輛所有權。車庫需有空位。",
};
Texto kGarajeLleno = {
    "Not done: there is no room in your garage. Sell a car first.",
    "Rien n'a été fait : votre garage est plein. Vendez d'abord une voiture.",
    "Nicht ausgeführt: Deine Garage ist voll. Verkaufe zuerst ein Auto.",
    "Non eseguito: il garage è pieno. Vendi prima un'auto.",
    "No se ha hecho: no queda sitio en el garaje. Vende antes un coche.",
    "Nie wykonano: garaż jest pełny. Najpierw sprzedaj samochód.",
    "Не выполнено: в гараже нет места. Сначала продайте машину.",
    "Não foi feito: a garagem está cheia. Vende primeiro um carro.",
    "実行できません。ガレージに空きがありません。先に車を売却してください。",
    "실행하지 못했습니다. 차고에 자리가 없습니다. 먼저 차량을 판매하세요.",
    "未执行：车库已满。请先出售一辆车。",
    "未執行：車庫已滿。請先出售一輛車。",
};
Texto kYaTienes = {
    "Not done: you already have this rival's car.",
    "Rien n'a été fait : vous avez déjà la voiture de ce rival.",
    "Nicht ausgeführt: Du hast das Auto dieses Rivalen schon.",
    "Non eseguito: hai già l'auto di questo rivale.",
    "No se ha hecho: ya tienes el coche de este rival.",
    "Nie wykonano: masz już samochód tego rywala.",
    "Не выполнено: машина этого соперника у вас уже есть.",
    "Não foi feito: já tens o carro deste rival.",
    "実行できません。このライバルの車はすでに持っています。",
    "실행하지 못했습니다. 이 라이벌의 차량을 이미 가지고 있습니다.",
    "未执行：您已拥有该对手的车。",
    "未執行：您已擁有該對手的車。",
};
Texto kPolicias = {"Police count", "Nombre de policiers", "Anzahl Polizisten", "Numero di poliziotti", "Cantidad de policías",
                   "Liczba policjantów", "Число полицейских", "Número de polícias", "警察の台数", "경찰 수", "警车数量", "警車數量"};
Texto kAyudaPolicias = {
    "How many police cars each wave has. It starts with the next pursuit or backup. More only makes waves last longer.",
    "Le nombre de voitures de chaque vague, dès la prochaine poursuite ou les renforts. Plus : des vagues plus longues.",
    "Wie viele Polizeiautos jede Welle hat, ab der nächsten Verfolgung oder Verstärkung. Mehr macht Wellen nur länger.",
    "Quante auto ha ogni ondata, dal prossimo inseguimento o rinforzo. Di più fa solo durare di più le ondate.",
    "Cuántos coches de policía trae cada oleada, desde la próxima persecución o refuerzo. Más solo alarga las oleadas.",
    "Ile radiowozów ma każda fala, od następnego pościgu lub posiłków. Więcej tylko wydłuża fale.",
    "Сколько машин в каждой волне, со следующей погони или подкрепления. Больше — волны лишь длиннее.",
    "Quantos carros da polícia tem cada vaga, a partir da próxima perseguição ou reforço. Mais só prolonga as vagas.",
    "1波あたりのパトカーの数です。次の追跡か応援から有効です。増やすと波が長く続くだけです。",
    "한 차례에 나오는 경찰차 수입니다. 다음 추격이나 지원부터 적용됩니다. 늘리면 더 오래 이어질 뿐입니다.",
    "每一波警车的数量，从下次追逐或增援开始生效。调高只会让每波持续更久。",
    "每一波警車的數量，從下次追逐或增援開始生效。調高只會讓每波持續更久。",
};
Texto kPesoChoque = {"Ramming weight", "Poids à l'impact", "Rammgewicht", "Peso negli urti", "Peso al embestir", "Masa przy taranowaniu",
                     "Вес при таране", "Peso ao abalroar", "体当たりの重さ", "충돌 무게", "撞击重量", "撞擊重量"};
Texto kAgarrePinchadas = {"Flat tire grip", "Adhérence à plat", "Grip mit Platten", "Aderenza a terra", "Agarre con pinchazo",
                          "Przyczepność bez opon", "Сцепление без шин", "Aderência com furo", "パンク時のグリップ",
                          "펑크 시 접지력", "爆胎抓地力", "爆胎抓地力"};
Texto kAyudaPesoChoque = {
    "How heavy your car is when it hits others. Above 1x it can move trucks too. Its speed and handling stay the same.",
    "Le poids de votre voiture lors des chocs. Au-dessus de 1x, elle déplace aussi les camions. Conduite inchangée.",
    "Wie schwer dein Auto beim Aufprall ist. Über 1x bewegt es auch Lastwagen. Das Fahrverhalten bleibt gleich.",
    "Quanto pesa la tua auto negli urti. Sopra 1x sposta anche i camion. La guida resta uguale.",
    "Lo que pesa tu coche al chocar con otros. Por encima de 1x también mueve camiones. El manejo no cambia.",
    "Ile waży twój samochód przy zderzeniu. Powyżej 1x przesuwa też ciężarówki. Prowadzenie bez zmian.",
    "Вес вашей машины при столкновении. Выше 1x она сдвигает и грузовики. Управление то же.",
    "Quanto pesa o teu carro nos choques. Acima de 1x também move camiões. A condução não muda.",
    "他の車にぶつかるときの重さです。1xより上ではトラックも動かせます。操作性は変わりません。",
    "다른 차와 부딪칠 때의 무게입니다. 1x보다 높으면 트럭도 밀 수 있습니다. 조작감은 그대로입니다.",
    "您的车撞击其他车辆时的重量。高于 1x 时也能撞动卡车。操控不变。",
    "您的車撞擊其他車輛時的重量。高於 1x 時也能撞動卡車。操控不變。",
};
Texto kAyudaAgarrePinchadas = {
    "Blown tires slide but keep rolling, with this much of their grip. Off: the game's, which locks those wheels.",
    "Les pneus crevés glissent mais roulent, avec cette part d'adhérence. Désactivé : le jeu bloque ces roues.",
    "Geplatzte Reifen rutschen, rollen aber weiter, mit so viel Grip. Aus: Das Spiel blockiert diese Räder.",
    "Le gomme scoppiate slittano ma girano, con questa parte di aderenza. No: il gioco blocca quelle ruote.",
    "Las ruedas reventadas resbalan pero siguen girando, con esta parte del agarre. No: el juego las bloquea.",
    "Przebite opony ślizgają się, ale toczą, z taką częścią przyczepności. Wył.: gra blokuje te koła.",
    "Пробитые шины скользят, но катятся с такой долей сцепления. Выкл.: игра блокирует эти колёса.",
    "Os pneus rebentados derrapam mas continuam a rodar, com esta parte da aderência. Não: o jogo bloqueia-os.",
    "パンクしたタイヤは滑りますが回り続けます。値は残るグリップです。オフ：ゲーム本来の動作で車輪がロックします。",
    "터진 타이어가 미끄러지지만 계속 굴러갑니다. 값은 남는 접지력입니다. 끔: 게임 기본값으로 바퀴가 잠깁니다.",
    "爆胎的车轮会打滑但仍能转动，数值为剩余抓地力。关闭：游戏原设定，车轮会锁死。",
    "爆胎的車輪會打滑但仍能轉動，數值為剩餘抓地力。關閉：遊戲原設定，車輪會鎖死。",
};
Texto kAyudaReinicioRuedas = {
    "Resetting the car also repairs its tires. It is remembered for the next time.",
    "Replacer la voiture sur la route répare aussi ses pneus. Ce choix est conservé pour la prochaine fois.",
    "Das Zurücksetzen des Autos repariert auch die Reifen. Das bleibt für das nächste Mal gespeichert.",
    "Riportare l'auto in strada ripara anche le gomme. La scelta resta per la prossima volta.",
    "Al reiniciar la posición del coche también se reparan las ruedas. Se recuerda para la próxima vez.",
    "Zresetowanie samochodu naprawia też opony. Ustawienie zostaje na następny raz.",
    "Возврат машины на дорогу чинит и шины. Настройка сохраняется.",
    "Repor o carro na estrada também repara os pneus. Fica guardado para a próxima vez.",
    "車をリセットするとタイヤも修理されます。設定は次回も保持されます。",
    "차량을 리셋하면 타이어도 수리됩니다. 설정은 다음에도 유지됩니다.",
    "重置车辆时也会修复轮胎。此设置会保留到下次。",
    "重置車輛時也會修復輪胎。此設定會保留到下次。",
};
Texto kAyudaDistanciaDetencion = {
    "A cop has to be this close to bust you. Lower is easier. 1x is the game's: 15 metres.",
    "Un policier doit être à cette distance pour vous arrêter. Plus bas : plus facile. 1x : celle du jeu, 15 mètres.",
    "So nah muss ein Polizist sein, um dich zu verhaften. Niedriger ist leichter. 1x ist der des Spiels: 15 Meter.",
    "Un poliziotto deve essere così vicino per arrestarti. Più bassa è più facile. 1x è quella del gioco: 15 metri.",
    "Un policía tiene que estar así de cerca para detenerte. Más baja es más fácil. 1x es la del juego: 15 metros.",
    "Tak blisko musi być policjant, aby cię złapać. Mniejsza jest łatwiejsza. 1x to wartość gry: 15 metrów.",
    "Полиция должна быть настолько близко, чтобы арестовать вас. Меньше — легче. 1x — как в игре: 15 метров.",
    "Um polícia tem de estar a esta distância para te deter. Mais baixa é mais fácil. 1x é a do jogo: 15 metros.",
    "警察がこの距離まで近づくと逮捕されます。短いほど簡単です。1xはゲーム本来の15メートルです。",
    "경찰이 이 거리 안에 있어야 체포됩니다. 짧을수록 쉽습니다. 1x는 게임 기본값인 15미터입니다.",
    "警察须在此距离内才能逮捕您。越短越容易。1x 为游戏原值：15 米。",
    "警察須在此距離內才能逮捕您。越短越容易。1x 為遊戲原值：15 公尺。",
};
Texto kCastigoReinicio = {"Reset penalty", "Pénalité de replacement", "Strafe beim Zurücksetzen", "Penalità di ripristino",
                          "Castigo por reinicio", "Kara za reset", "Штраф за сброс", "Penalidade ao reposicionar",
                          "リセットのペナルティ", "리셋 페널티", "重置惩罚", "重置懲罰"};
Texto kAyudaCastigoReinicio = {
    "For 2 seconds after you reset, a cop this close busts you at any speed, 4 times as fast. Off: only the normal rules. 90 m (295 ft) is the game's.",
    "Pendant 2 s après un replacement, un policier à cette distance vous arrête à toute vitesse, 4 fois plus vite. Désactivé : règles normales. 90 m dans le jeu.",
    "2 s nach dem Zurücksetzen verhaftet dich ein Polizist in dieser Nähe bei jedem Tempo, 4-mal so schnell. Aus: normale Regeln. Im Spiel 90 m.",
    "Per 2 s dopo un ripristino, un agente entro questa distanza ti arresta a ogni velocità, 4 volte più in fretta. No: regole normali. Nel gioco 90 m.",
    "Durante 2 s tras reiniciar, un policía a esta distancia te detiene a cualquier velocidad, 4 veces más rápido. No: reglas normales. En el juego, 90 m.",
    "Przez 2 s po resecie policjant w tej odległości łapie cię przy każdej prędkości, 4 razy szybciej. Wył.: zwykłe zasady. W grze 90 m.",
    "2 секунды после сброса полицейский на этом расстоянии арестует на любой скорости, в 4 раза быстрее. Выкл.: обычные правила. В игре 90 м.",
    "Por 2 s após reposicionar, um policial a esta distância prende você a qualquer velocidade, 4 vezes mais rápido. Não: regras normais. No jogo, 90 m.",
    "リセット後2秒間、この距離内の警察は速度に関係なく4倍の速さで逮捕します。オフ：通常のルールのみ。ゲーム本来は90 mです。",
    "리셋 후 2초 동안 이 거리 안의 경찰은 속도와 관계없이 4배 빠르게 체포합니다. 끔: 일반 규칙만 적용. 게임 기본은 90 m입니다.",
    "重置后2秒内，此距离内的警察无论车速都会以4倍速度逮捕你。关：仅普通规则。游戏原值为90米。",
    "重置後2秒內，此距離內的警察無論車速都會以4倍速度逮捕你。關：僅普通規則。遊戲原值為90公尺。",
};
Texto kPinchosPolicia = {"Strips stop police", "Herses contre la police", "Nagelsperren gegen Polizei",
                         "Chiodi contro la polizia", "Pinchos contra la policía", "Kolczatki na policję",
                         "Шипы против полиции", "Pregos contra a polícia", "警察にもスパイク有効", "경찰에도 스파이크 적용",
                         "钉刺带对警车生效", "釘刺帶對警車生效"};
Texto kReventadas = {"Flat tires", "Pneus crevés", "Platte Reifen", "Gomme a terra", "Pinchazo", "Przebite opony",
                     "Прокол шин", "Pneus furados", "パンク", "펑크", "爆胎", "爆胎"};
Texto kDestrozado = {"Wreck", "Destruction", "Totalschaden", "Distruzione", "Destrozo", "Rozbicie", "Уничтожение", "Destruição",
                     "大破", "파괴", "撞毁", "撞毀"};
Texto kAyudaPinchosPolicia = {
    "What spike strips do to police cars. Off: nothing, as in the game. Flat tires: they slide, with little grip. Wreck: taken out.",
    "Effet des herses sur la police. Désactivé : aucun, comme dans le jeu. Pneus crevés : elle glisse, avec peu d'adhérence. Destruction : hors course.",
    "Was Nagelsperren mit Polizeiautos machen. Aus: nichts, wie im Spiel. Platte Reifen: Sie rutschen, mit wenig Grip. Totalschaden: ausgeschaltet.",
    "Cosa fanno i chiodi alla polizia. No: niente, come nel gioco. Gomme a terra: slitta, con poca aderenza. Distruzione: eliminata.",
    "Lo que hacen los pinchos a la policía. No: nada, como en el juego. Pinchazo: patina, con poco agarre. Destrozo: queda fuera.",
    "Co kolczatki robią policji. Wył.: nic, jak w grze. Przebite opony: ślizga się, słaba przyczepność. Rozbicie: wypada z pościgu.",
    "Что шипы делают с полицией. Выкл.: ничего, как в игре. Прокол шин: скользит, сцепление слабое. Уничтожение: выбывает.",
    "O que os pregos fazem à polícia. Não: nada, como no jogo. Pneus furados: desliza, com pouca aderência. Destruição: fica fora.",
    "スパイクストリップが警察車両に与える効果です。オフ：なし（ゲーム本来）。パンク：グリップが落ちて滑ります。大破：走行不能になります。",
    "스파이크 스트립이 경찰차에 주는 효과입니다. 끔: 없음(게임 기본). 펑크: 접지력이 떨어져 미끄러집니다. 파괴: 즉시 제거됩니다.",
    "钉刺带对警车的效果。关：无效果，与游戏相同。爆胎：抓地力大减并打滑。撞毁：直接失去行动能力。",
    "釘刺帶對警車的效果。關：無效果，與遊戲相同。爆胎：抓地力大減並打滑。撞毀：直接失去行動能力。",
};
Texto kAyudaSinPinchos = {
    "Spike strips do nothing to your tires. It is remembered for the next time.",
    "Les herses ne font rien à vos pneus. Ce choix est conservé pour la prochaine fois.",
    "Nagelsperren schaden deinen Reifen nicht. Das bleibt für das nächste Mal gespeichert.",
    "Le strisce chiodate non danneggiano le tue gomme. La scelta resta per la prossima volta.",
    "Las bandas de pinchos no afectan a tus ruedas. Se recuerda para la próxima vez.",
    "Kolczatki nie niszczą twoich opon. Ustawienie zostaje na następny raz.",
    "Полосы с шипами не вредят вашим шинам. Настройка сохраняется.",
    "As tiras de pregos não afetam os teus pneus. Fica guardado para a próxima vez.",
    "スパイクストリップを踏んでもタイヤがパンクしません。設定は次回も保持されます。",
    "스파이크 스트립을 밟아도 타이어가 터지지 않습니다. 설정은 다음에도 유지됩니다.",
    "钉刺带不会损坏您的轮胎。此设置会保留到下次。",
    "釘刺帶不會損壞您的輪胎。此設定會保留到下次。",
};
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

// An on/off row's key.
void Alternar(const char* clave, bool ahora) {
  if (!Permitido()) return;
  const char* valor = ahora ? "false" : "true";
  const bool puesto = rex::cvar::SetFlagByName(clave, valor);
  const bool escrito = blur::GameMenuWriteKey(g_config, clave, valor);
  REXLOG_INFO("[cheats] {} = {}{}{}", clave, valor, puesto ? "" : " (NOT taken)",
              escrito ? "" : " (NOT written to the player's file)");
}

Fila FilaSiNo(const char* texto, const char* ayuda, const char* clave, bool ahora) {
  return NuevaFila(texto, blur::GameMenuText(ahora ? blur::C_ON : blur::C_OFF), ayuda, false,
                   [clave, ahora](int) { Alternar(clave, ahora); });
}

std::string Numero(double v) {
  char texto[16];
  std::snprintf(texto, sizeof(texto), "%.4g", v);
  return texto;
}

// A multiplier's row: Left and Right go through these values, between the row's ends.
constexpr double kPasos[] = {0.0, 0.1, 0.25, 0.5, 0.75, 1.0, 1.5, 2.0, 3.0, 4.0, 6.0, 10.0, 25.0, 50.0};

void CambiarPor(const char* clave, double ahora, double minimo, double maximo, int paso) {
  int primero = 0;
  while (kPasos[primero] < minimo) ++primero;
  int ultimo = int(std::size(kPasos)) - 1;
  while (kPasos[ultimo] > maximo) --ultimo;
  int cual = primero;
  for (int k = primero + 1; k <= ultimo; ++k)
    if (std::fabs(kPasos[k] - ahora) < std::fabs(kPasos[cual] - ahora)) cual = k;
  const int nuevo = std::clamp(cual + paso, primero, ultimo);
  if (kPasos[nuevo] == ahora || !Permitido()) return;
  const std::string valor = Numero(kPasos[nuevo]);
  const bool puesto = rex::cvar::SetFlagByName(clave, valor);
  // The file wants a decimal point in a number with decimals.
  const bool escrito = blur::GameMenuWriteKey(g_config, clave, valor.find('.') == std::string::npos ? valor + ".0" : valor);
  REXLOG_INFO("[cheats] {} = {}{}{}", clave, valor, puesto ? "" : " (NOT taken)",
              escrito ? "" : " (NOT written to the player's file)");
}

Fila FilaPor(const char* texto, const char* ayuda, const char* clave, double ahora, double minimo, std::string detalle,
             double maximo = 4.0) {
  std::string valor = Numero(ahora) + "x";
  if (!detalle.empty()) valor += " (" + detalle + ")";
  return NuevaFila(texto, std::move(valor), ayuda, false,
                   [clave, ahora, minimo, maximo](int paso) { CambiarPor(clave, ahora, minimo, maximo, paso); });
}

void FilasPersecucion(std::vector<Fila>& filas, int i) {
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
  const double policias = REXCVAR_GET(nfsmw_trucos_policias);
  const int oleada = g_oleada.load(std::memory_order_relaxed);
  filas.push_back(FilaPor(kPolicias[i], kAyudaPolicias[i], "nfsmw_trucos_policias", policias, 0.25,
                          oleada < 0 ? std::string() : std::to_string(Oleada(oleada, policias))));
  const double refuerzos = REXCVAR_GET(nfsmw_trucos_tiempo_refuerzos);
  const float tardan = g_refuerzos.load(std::memory_order_relaxed);
  filas.push_back(FilaPor(kTiempoRefuerzos[i], kAyudaTiempoRefuerzos[i], "nfsmw_trucos_tiempo_refuerzos", refuerzos, 0.1,
                          tardan < 0.0f ? std::string() : Numero(std::round(tardan * refuerzos * 10.0) / 10.0) + " s"));
  filas.push_back(FilaSiNo(kRefuerzosParados[i], kAyudaRefuerzosParados[i], "nfsmw_trucos_refuerzos_parados",
                           REXCVAR_GET(nfsmw_trucos_refuerzos_parados)));
  const int pinchos = REXCVAR_GET(nfsmw_trucos_pinchos_policia);
  filas.push_back(NuevaFila(kPinchosPolicia[i],
                            pinchos == 1   ? kReventadas[i]
                            : pinchos == 2 ? kDestrozado[i]
                                           : blur::GameMenuText(blur::C_OFF),
                            kAyudaPinchosPolicia[i], false, [pinchos](int paso) {
                              const int nuevo = std::clamp(pinchos + paso, 0, 2);
                              if (nuevo == pinchos || !Permitido()) return;
                              const std::string valor = std::to_string(nuevo);
                              const bool puesto = rex::cvar::SetFlagByName("nfsmw_trucos_pinchos_policia", valor);
                              const bool escrito =
                                  blur::GameMenuWriteKey(g_config, "nfsmw_trucos_pinchos_policia", valor);
                              REXLOG_INFO("[cheats] nfsmw_trucos_pinchos_policia = {}{}{}", valor, puesto ? "" : " (NOT taken)",
                                          escrito ? "" : " (NOT written to the player's file)");
                            }));
  filas.push_back(FilaSiNo(kNunca[i], kAyudaNunca[i], "nfsmw_trucos_nunca_detenido", REXCVAR_GET(nfsmw_trucos_nunca_detenido)));
  const double detencion = REXCVAR_GET(nfsmw_trucos_tiempo_detencion);
  filas.push_back(FilaPor(kTiempoDetencion[i], kAyudaTiempoDetencion[i], "nfsmw_trucos_tiempo_detencion", detencion, 0.25,
                          Numero(5.0 * detencion) + " s"));
  const double velocidad = REXCVAR_GET(nfsmw_trucos_velocidad_detencion);
  const float kmh = g_kmh.load(std::memory_order_relaxed);
  const bool metrico = g_metrico.load(std::memory_order_relaxed);  // the units of the game's own option
  std::string rapidez;
  if (kmh > 0.0f) {
    rapidez = std::to_string(int(kmh * velocidad * (metrico ? 1.0 : 0.621371) + 0.5)) + (metrico ? " km/h" : " mph");
  }
  filas.push_back(FilaPor(kVelocidadDetencion[i], kAyudaVelocidadDetencion[i], "nfsmw_trucos_velocidad_detencion", velocidad,
                          0.1, std::move(rapidez)));
  const double distancia = REXCVAR_GET(nfsmw_trucos_distancia_detencion);
  filas.push_back(FilaPor(kDistanciaDetencion[i], kAyudaDistanciaDetencion[i], "nfsmw_trucos_distancia_detencion", distancia, 0.25,
                          metrico ? Numero(kDistancia * distancia) + " m"
                                  : std::to_string(int(kDistancia * distancia * 3.28084 + 0.5)) + " ft"));
  const int castigo = REXCVAR_GET(nfsmw_trucos_castigo_reinicio);
  filas.push_back(NuevaFila(kCastigoReinicio[i],
                            castigo <= 0 ? std::string(blur::GameMenuText(blur::C_OFF))
                            : metrico    ? std::to_string(castigo) + " m"
                                         : std::to_string(int(castigo * 3.28084 + 0.5)) + " ft",
                            kAyudaCastigoReinicio[i], false, [castigo](int paso) {
                              const int nuevo =
                                  std::clamp((castigo / kPasoCastigo + (paso > 0 ? 1 : -1)) * kPasoCastigo, 0, kCastigo);
                              if (nuevo == castigo || !Permitido()) return;
                              const std::string valor = std::to_string(nuevo);
                              const bool puesto = rex::cvar::SetFlagByName("nfsmw_trucos_castigo_reinicio", valor);
                              const bool escrito =
                                  blur::GameMenuWriteKey(g_config, "nfsmw_trucos_castigo_reinicio", valor);
                              REXLOG_INFO("[cheats] nfsmw_trucos_castigo_reinicio = {}{}{}", valor, puesto ? "" : " (NOT taken)",
                                          escrito ? "" : " (NOT written to the player's file)");
                            }));
  const double evasion = REXCVAR_GET(nfsmw_trucos_tiempo_huida);
  filas.push_back(FilaPor(kTiempoHuida[i], kAyudaTiempoHuida[i], "nfsmw_trucos_tiempo_huida", evasion, 0.25,
                          Numero(kPerdido * evasion) + " s"));
  const double enfriamiento = REXCVAR_GET(nfsmw_trucos_tiempo_enfriamiento);
  const float dura = g_enfriamiento.load(std::memory_order_relaxed);
  filas.push_back(FilaPor(kEnfriamiento[i], kAyudaEnfriamiento[i], "nfsmw_trucos_tiempo_enfriamiento", enfriamiento, 0.25,
                          dura < 0.0f ? std::string() : Numero(std::round(dura * enfriamiento * 10.0) / 10.0) + " s"));
}

void FilasCoche(std::vector<Fila>& filas, int i) {
  filas.push_back(FilaPor(kGastoNitro[i], kAyudaGastoNitro[i], "nfsmw_trucos_gasto_nitro",
                          REXCVAR_GET(nfsmw_trucos_gasto_nitro), 0.0, {}));
  filas.push_back(FilaPor(kRecargaNitro[i], kAyudaRecargaNitro[i], "nfsmw_trucos_recarga_nitro",
                          REXCVAR_GET(nfsmw_trucos_recarga_nitro), 0.0, {}, 10.0));
  filas.push_back(FilaPor(kEmpujeNitro[i], kAyudaEmpujeNitro[i], "nfsmw_trucos_empuje_nitro",
                          REXCVAR_GET(nfsmw_trucos_empuje_nitro), 0.25, {}));
  filas.push_back(FilaPor(kPesoChoque[i], kAyudaPesoChoque[i], "nfsmw_trucos_peso_choque", REXCVAR_GET(nfsmw_trucos_peso_choque),
                          0.25, {}, 50.0));  // a semi weighs 10,000 kg and so does its trailer
  filas.push_back(FilaSiNo(kSinPinchos[i], kAyudaSinPinchos[i], "nfsmw_trucos_sin_pinchos",
                           REXCVAR_GET(nfsmw_trucos_sin_pinchos)));
  const double agarre = REXCVAR_GET(nfsmw_trucos_agarre_pinchadas);
  filas.push_back(FilaPor(kAgarrePinchadas[i], kAyudaAgarrePinchadas[i], "nfsmw_trucos_agarre_pinchadas", agarre, 0.0, {}, 1.0));
  if (agarre <= 0.0) filas.back().custom = blur::GameMenuText(blur::C_OFF);
  filas.push_back(FilaSiNo(kReinicioRuedas[i], kAyudaReinicioRuedas[i], "nfsmw_trucos_reinicio_ruedas",
                           REXCVAR_GET(nfsmw_trucos_reinicio_ruedas)));
}

void FilasCarrera(std::vector<Fila>& filas, int i) {
  const int cual = g_cantidad.load(std::memory_order_relaxed);
  const int64_t cantidad = kCantidades[cual];
  filas.push_back(NuevaFila(kCantidad[i], Miles(cantidad), kAyudaCantidad[i], false, [cual](int paso) {
    g_cantidad.store(std::clamp(cual + paso, 0, int(std::size(kCantidades)) - 1), std::memory_order_relaxed);
  }));
  filas.push_back(NuevaFila(kDinero[i], Miles(g_dinero.load(std::memory_order_relaxed)), kAyudaDinero[i], true,
                            [cantidad](int) {
                              if (Permitido()) g_mas_dinero.fetch_add(cantidad, std::memory_order_release);
                            }));
  filas.push_back(NuevaFila(kRecompensa[i], Miles(g_recompensa.load(std::memory_order_relaxed)), kAyudaRecompensa[i], true,
                            [cantidad](int) {
                              if (Permitido()) g_mas_recompensa.fetch_add(cantidad, std::memory_order_release);
                            }));
  filas.push_back(FilaSiNo(kCoches[i], kAyudaCoches[i], "nfsmw_trucos_coches", REXCVAR_GET(nfsmw_trucos_coches)));
  filas.push_back(FilaSiNo(kPiezas[i], kAyudaPiezas[i], "nfsmw_trucos_piezas", REXCVAR_GET(nfsmw_trucos_piezas)));
  const int cual_ficha = g_ficha.load(std::memory_order_relaxed);
  filas.push_back(NuevaFila(kFichasTexto[i], kNombresFichas[cual_ficha][i], kAyudaFichas[i], false, [](int paso) {
    const int n = g_ficha.load(std::memory_order_relaxed) + paso;
    g_ficha.store(std::clamp(n, 0, int(std::size(kFichasDePiezas)) - 1), std::memory_order_relaxed);
  }));
  filas.push_back(NuevaFila(kDarFicha[i], Miles(g_fichas.load(std::memory_order_relaxed)), kAyudaFichas[i], true,
                            [cual_ficha](int) {
                              if (Permitido())
                                g_ficha_pedida.store(int(kFichasDePiezas[cual_ficha]), std::memory_order_release);
                            }));
  filas.push_back(NuevaFila(kDepositoTexto[i], Miles(g_deposito.load(std::memory_order_relaxed)), kAyudaDeposito[i], true,
                            [](int) {
                              if (Permitido()) g_mas_deposito.fetch_add(1, std::memory_order_release);
                            }));
  const int rival = g_rival.load(std::memory_order_relaxed);
  filas.push_back(NuevaFila(kRivalTexto[i], "#" + std::to_string(rival) + " " + kRivales[kPrimerRival - rival], kAyudaRival[i],
                            false, [](int paso) {
                              const int n = g_rival.load(std::memory_order_relaxed) - paso;
                              g_rival.store(std::clamp(n, kUltimoRival, kPrimerRival), std::memory_order_relaxed);
                            }));
  const int tiene = g_tiene_rival.load(std::memory_order_relaxed);
  filas.push_back(NuevaFila(kDarRival[i], tiene < 0 ? "-" : tiene ? "1" : "0", kAyudaRival[i], true, [rival](int) {
    if (Permitido()) g_rival_pedido.store(rival, std::memory_order_release);
  }));
}

// A tab's rows, made again several times a second while it is shown. Returns its name.
std::string Filas(std::vector<Fila>& filas, int idioma, int pestana) {
  const int i = idioma >= 0 && idioma < blur::kMenuLanguages ? idioma : 0;
  g_mirando.store(120, std::memory_order_relaxed);
  if (pestana == 0)
    FilasPersecucion(filas, i);
  else if (pestana == 1)
    FilasCoche(filas, i);
  else
    FilasCarrera(filas, i);
  // Only to measure the footer: its height does not change when a message shows.
  for (const auto* t : {&kAyudaCalor, &kAyudaNunca, &kAyudaDinero, &kAyudaRecompensa, &kConduciendo, &kSinPartida, &kSinCopia,
                        &kAyudaSinPinchos, &kAyudaReinicioRuedas, &kAyudaPolicias, &kAyudaCoches, &kAyudaPiezas, &kAyudaFichas,
                        &kAyudaDeposito, &kAyudaRival, &kGarajeLleno, &kYaTienes, &kAyudaAgarrePinchadas, &kAyudaPesoChoque, &kAyudaTiempoDetencion, &kAyudaVelocidadDetencion, &kAyudaDistanciaDetencion,
                        &kAyudaTiempoHuida, &kEnfriamiento, &kAyudaEnfriamiento, &kAyudaSubida, &kAyudaBajada,
                        &kSinMasFichas, &kAyudaTiempoRefuerzos, &kAyudaRefuerzosParados, &kAyudaCantidad, &kAyudaGastoNitro,
                        &kAyudaRecargaNitro, &kAyudaEmpujeNitro, &kAyudaPinchosPolicia, &kAyudaCastigoReinicio})
    filas[0].choice_help.push_back((*t)[i]);
  const Aviso aviso = g_aviso.load(std::memory_order_acquire);
  if (aviso != Aviso::kNinguno && AhoraMs() < g_aviso_hasta.load(std::memory_order_relaxed)) {
    for (Fila& f : filas) {
      f.help = aviso == Aviso::kConduciendo   ? kConduciendo[i]
               : aviso == Aviso::kSinPartida  ? kSinPartida[i]
               : aviso == Aviso::kGarajeLleno ? kGarajeLleno[i]
               : aviso == Aviso::kYaTienes    ? kYaTienes[i]
               : aviso == Aviso::kSinMasFichas ? kSinMasFichas[i]
                                              : kSinCopia[i];
      f.help_warn = true;
    }
  }
  return pestana == 0 ? kPersecucion[i] : pestana == 1 ? kCoche[i] : kCarrera[i];
}

}  // namespace

std::string Textos() {
  std::string s;
  for (const auto* t : {&kCastigoReinicio, &kAyudaCastigoReinicio, &kPinchosPolicia, &kReventadas, &kDestrozado, &kAyudaPinchosPolicia, &kPersecucion, &kCoche, &kCarrera, &kCantidad, &kAyudaCantidad, &kGastoNitro, &kRecargaNitro,
                        &kEmpujeNitro, &kAyudaGastoNitro, &kAyudaRecargaNitro, &kAyudaEmpujeNitro, &kCalor, &kDinero, &kRecompensa, &kNunca, &kAyudaCalor, &kAyudaDinero, &kAyudaRecompensa,
                        &kAyudaNunca, &kConduciendo, &kSinPartida, &kSinCopia, &kTiempoDetencion, &kVelocidadDetencion,
                        &kTiempoHuida, &kSubida, &kBajada, &kAyudaTiempoDetencion, &kAyudaVelocidadDetencion,
                        &kAyudaTiempoHuida, &kEnfriamiento, &kAyudaEnfriamiento, &kAyudaSubida, &kAyudaBajada,
                        &kDistanciaDetencion, &kAyudaDistanciaDetencion, &kSinPinchos, &kAyudaSinPinchos,
                        &kReinicioRuedas, &kAyudaReinicioRuedas, &kPesoChoque, &kAyudaPesoChoque, &kAgarrePinchadas,
                        &kAyudaAgarrePinchadas, &kPolicias, &kAyudaPolicias, &kCoches, &kPiezas, &kAyudaCoches,
                        &kAyudaPiezas, &kFichasTexto, &kAyudaFichas, &kDepositoTexto, &kAyudaDeposito,
                        &kRivalTexto, &kDarRival, &kAyudaRival, &kGarajeLleno, &kYaTienes, &kDarFicha, &kSinMasFichas,
                        &kTiempoRefuerzos, &kRefuerzosParados, &kAyudaTiempoRefuerzos, &kAyudaRefuerzosParados})
    for (const char* texto : *t) s += texto;
  for (const auto& nombre : kNombresFichas)
    for (const char* texto : nombre) s += texto;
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
REX_HOOK_RAW(sub_8211B260) { nfsmw::trucos::Corte(ctx, base); }
REX_HOOK_RAW(sub_824317A8) { nfsmw::trucos::Pinchos(ctx, base); }
REX_HOOK_RAW(sub_8241B390) { nfsmw::trucos::RuedaSimple(ctx, base); }
REX_HOOK_RAW(sub_8240FFC0) { nfsmw::trucos::ReponerPolicia(ctx, base); }
REX_HOOK_RAW(sub_82114368) { nfsmw::trucos::NuevaOleada(ctx, base); }
REX_HOOK_RAW(sub_82118F80) { nfsmw::trucos::PoliciasEnCalle(ctx, base); }
REX_HOOK_RAW(sub_82431018) { nfsmw::trucos::Reinicio(ctx, base); }
REX_HOOK_RAW(sub_82404900) { nfsmw::trucos::Choque(ctx, base); }
REX_HOOK_RAW(sub_824027C0) { nfsmw::trucos::PasoDeCuerpo(ctx, base); }
REX_HOOK_RAW(sub_824092B0) { nfsmw::trucos::PesoEnChoque(ctx, base); }
REX_HOOK_RAW(sub_82424AF0) { nfsmw::trucos::Nitro(ctx, base); }
REX_HOOK_RAW(sub_82417880) { nfsmw::trucos::FuerzasDeRuedas(ctx, base); }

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

#define NFSMW_DESBLOQUEO(funcion, cual) \
  REX_EXTERN(__imp__##funcion);         \
  REX_HOOK_RAW(funcion) { nfsmw::trucos::cual(ctx, base, __imp__##funcion); }
NFSMW_DESBLOQUEO(sub_822EA0C0, CocheDesbloqueado)
NFSMW_DESBLOQUEO(sub_822E9D98, PiezaDesbloqueada)
NFSMW_DESBLOQUEO(sub_822E9E58, PiezaDesbloqueada)
NFSMW_DESBLOQUEO(sub_822E9F28, PiezaDesbloqueada)
#undef NFSMW_DESBLOQUEO

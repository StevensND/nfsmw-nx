//nfsmw - the cheat menu (L + R + Left): heat level, money, bounty and never busted.
//
// The rows only ask: the game's memory is touched by the game's own thread, once per frame (EnFotograma). Nothing that
// was asked for once is remembered; only "never busted" is a key of the player's file, off by default.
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
#include <cstring>
#include <utility>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging/macros.h>
#include <rex/ppc/context.h>

REXCVAR_DEFINE_BOOL(nfsmw_trucos_nunca_detenido, false, "NFSMW",
                    "Cheat menu (L+R+Left): the police can never bust the player");

REX_EXTERN(__imp__sub_82366AE0);  // AwardPlayerBounty(r3)
REX_EXTERN(__imp__sub_82366C68);  // GetPlayerBounty() -> r3
REX_EXTERN(__imp__sub_82367A20);  // SetWorldHeat(f1)
REX_EXTERN(__imp__sub_82366FB0);  // player r3's car -> r3
REX_EXTERN(__imp__sub_8231AF38);  // (r3: an object's interfaces, r4: an id) -> r3, the interface or 0
REX_EXTERN(__imp__sub_82117860);  // IPursuit: is its target a player? -> r3
REX_EXTERN(__imp__sub_82117950);  // the pursuit's update

namespace nfsmw::trucos {
namespace {

using Reloj = std::chrono::steady_clock;

constexpr uint32_t kEstadoJuego = 0x82A39AD8;
constexpr uint32_t kEstadoEnMundo = 6;  // driving: a race or the free roam
constexpr uint32_t kBaseDatos = 0x82A2C684;
constexpr uint32_t kDineroEnPerfil = 188;
constexpr uint32_t kDineroMaximo = 999'999'999;
constexpr uint32_t kIdPerpetrador = 0x820E3E88;
constexpr uint32_t kLeerCalor = 0x82106C70;
constexpr int kCalorMinimo = 1, kCalorMaximo = 5;

enum class Aviso { kNinguno, kConduciendo, kSinPartida, kSinCopia };

// What the menu asks for (0: nothing).
std::atomic<int64_t> g_mas_dinero{0};
std::atomic<int64_t> g_mas_recompensa{0};
std::atomic<int> g_calor_pedido{0};
// What the game has now, read while the menu is open (-1: not known).
std::atomic<int64_t> g_dinero{-1};
std::atomic<int64_t> g_recompensa{-1};
std::atomic<int> g_calor_x10{-1};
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

// Player 1's heat, or a negative number without a car in the world.
float Calor(PPCContext& ctx, uint8_t* base) {
  const uint32_t coche = Llamar(ctx, base, __imp__sub_82366FB0);
  if (!coche) return -1.0f;
  const uint32_t interfaces = Leer32(base, coche + 4);
  if (!interfaces) return -1.0f;
  const uint32_t perpetrador = Llamar(ctx, base, __imp__sub_8231AF38, interfaces, kIdPerpetrador);
  if (!perpetrador || Leer32(base, Leer32(base, perpetrador) + 4) != kLeerCalor) return -1.0f;
  const float calor = LeerF32(base, perpetrador + 28);
  return std::isfinite(calor) && calor >= 0.0f && calor < 100.0f ? calor : -1.0f;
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
      Llamar(ctx, base, __imp__sub_82367A20, 0, 0, double(nivel));
      REXLOG_INFO("[cheats] heat {:.2f} -> {:.2f} (asked for {})", antes, Calor(ctx, base), nivel);
    }
  }

  g_dinero.store(dinero ? int64_t(Leer32(base, dinero)) : -1, std::memory_order_relaxed);
  g_recompensa.store(en_mundo ? int64_t(Llamar(ctx, base, __imp__sub_82366C68)) : -1, std::memory_order_relaxed);
  const float calor = en_mundo ? Calor(ctx, base) : -1.0f;
  g_calor_x10.store(calor < 0.0f ? -1 : int(calor * 10.0f + 0.001f), std::memory_order_relaxed);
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
  const int nivel = ahora / 10;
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
  filas.push_back(NuevaFila(kNunca[i], blur::GameMenuText(REXCVAR_GET(nfsmw_trucos_nunca_detenido) ? blur::C_ON : blur::C_OFF),
                            kAyudaNunca[i], false, CambiarNunca));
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
  for (const auto* t : {&kAyudaCalor, &kAyudaNunca, &kAyudaDinero, &kAyudaRecompensa, &kConduciendo, &kSinPartida, &kSinCopia})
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
                        &kAyudaNunca, &kConduciendo, &kSinPartida, &kSinCopia})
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

// The pursuit's update (r3: the pursuit), called only through its table.
REX_HOOK_RAW(sub_82117950) {
  if (REXCVAR_GET(nfsmw_trucos_nunca_detenido)) [[unlikely]] {
    using namespace nfsmw::trucos;
    const uint32_t persecucion = ctx.r3.u32;
    if (Llamar(ctx, base, __imp__sub_82117860, persecucion + 64) & 0xFF) {
      Escribir32(base, persecucion + 284, 0);                                          // the busted meter
      if (LeerF32(base, persecucion + 288) > 0.0f) Escribir32(base, persecucion + 288, 0);  // what it goes up by
    }
  }
  __imp__sub_82117950(ctx, base);
}

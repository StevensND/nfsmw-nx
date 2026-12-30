// Port 1865 (2026-12-28): the game menu's tabs are categories, and each has a list on top (a page of it at a time). Which page a row is on, and the texts, in the
// menu's twelve languages (game_menu_text.h's rows). No row is made here: game_menu.cpp makes them as before, a game's hook included.
// Tested by tools/tests/game_menu_pages_test.py.
#pragma once

#include <string_view>

#include "game_menu_text.h"

namespace blur {

// In the order they are shown. A tab without a page that has rows is not shown (Game: only where a game's own rows are; Controls on the PC has
// the players alone).
// nfsmw-nx: Music and Saves are a game's own (SetGameMenuMusicRows, SetGameMenuSavesRows), as the Picture page of Graphics.
enum MenuTab : int { kTabGraphics, kTabControls, kTabGame, kTabMusic, kTabSaves, kTabSystem, kTabAchievements,
  kTabPursuit, kTabCar, kTabCareer,  // nfsmw-nx (2026-12-27): the cheats' (GameMenuDialog::OpenCheats), never beside the others
  kMenuTabs };
// The pages, each tab's together and in the list's order. Port 2078 (2026-12-29): upscaling is on the resolution's page, and System is one page.
// The names from before stand for the page that has their rows now, for a game's own rows. A tab with one page has no list on top.
enum MenuPage : int {
  kPageResolution, kPageUpscaling = kPageResolution, kPageAntiAliasing, kPageFrameGeneration, kPagePicture,
  kPagePlayer1, kPagePlayer2, kPagePlayer3, kPagePlayer4, kPageSticks, kPageRumble,
  kPageGame,
  kPageMusic,
  kPageSaves,
  kPageSystem, kPageGeneral = kPageSystem, kPageMenu = kPageSystem,
  kPageAll, kPageUnlocked, kPageLocked,
  kPagePursuit, kPageCar, kPageCareer,
  kMenuPages
};

constexpr MenuTab TabOfPage(int page) {
  return page <= kPagePicture         ? kTabGraphics
         : page <= kPageRumble        ? kTabControls
         : page <= kPageGame          ? kTabGame
         : page <= kPageMusic         ? kTabMusic
         : page <= kPageSaves         ? kTabSaves
         : page <= kPageSystem        ? kTabSystem
         : page <= kPageLocked        ? kTabAchievements
                                      : MenuTab(kTabPursuit + (page - kPagePursuit));
}
constexpr bool IsCheatTab(int tab) { return tab >= kTabPursuit; }
constexpr bool IsPlayerPage(int page) { return page >= kPagePlayer1 && page <= kPagePlayer4; }

// The page of a Settings row by its key. A key that ends in '*' stands for every key that begins so. One that is not here is a game's own.
struct KeyPage {
  std::string_view key;
  MenuPage page;
};
inline constexpr KeyPage kKeyPages[] = {
    {"frame_cap", kPageResolution},
    {"banjo_renut_render_height_*", kPageResolution},
    {"banjo_renut_dynamic_*", kPageResolution},  // (games add rows of their own for the others: the least height, one switch for both)
    {"banjo_renut_display_height_*", kPageResolution},
    {"banjo_renut_upscale_filter", kPageResolution},
    {"renut_mako_sharpness", kPageResolution},
    {"renut_fsr3_*", kPageResolution},
    {"ssasr_brightness", kPageResolution},
    {"renut_aa_*", kPageAntiAliasing},
    {"renut_taa_*", kPageAntiAliasing},
    {"banjo_renut_smaa*", kPageAntiAliasing},
    {"msaa_level*", kPageAntiAliasing},
    {"renut_lsfg_*", kPageFrameGeneration},
    {"input_left_stick_*", kPageSticks},
    {"input_right_stick_*", kPageSticks},  // (the right stick as the throttle too)
    {"input_rumble*", kPageRumble},
    {"input_xbox_layout", kPageRumble},
    {"input_joycon_*", kPageRumble},
    {"language", kPageSystem},
    {"four_core_mode", kPageSystem},
    {"input_menu_combo", kPageSystem},
    {"menu_*", kPageSystem},
};
constexpr MenuPage PageOfKey(std::string_view key) {
  for (const KeyPage &k : kKeyPages) {
    const bool open = k.key.back() == '*';
    const std::string_view name = open ? k.key.substr(0, k.key.size() - 1) : k.key;
    if (open ? key.substr(0, name.size()) == name : key == name)
      return k.page;
  }
  return kPageGame;
}

struct PagesText {
  const char *graphics, *controls, *game, *system;  // the tabs (Achievements: game_menu_text.h's)
  const char *resolution, *anti_aliasing, *frame_generation;  // (the first: with upscaling)
  const char *player;                               // %d: 1 to 4
  const char *rumble;                               // (Sticks: game_menu_sticks.h's)
  const char *all, *unlocked, *locked;              // the achievements shown
  const char *none;                                 // no achievement of this kind
  const char *help;                                 // the list's own row
  const char *keys;                                 // the footer while the list is open
};
inline const PagesText kPagesText[kMenuLanguages] = {
    {"Graphics", "Controls", "Game", "System", "Resolution and upscaling", "Anti-aliasing", "Frame generation", "Player %d", "Rumble and Joy-Con",
     "All", "Unlocked", "Locked", "None.",
     "What this tab shows. Left/Right: the next page. The confirm button opens the list.",
     "Up/Down: choose   Confirm: open the page   Cancel: back"},
    {"Graphismes", "Commandes", "Jeu", "Système", "Résolution et mise à l'échelle", "Anticrénelage", "Génération d'images", "Joueur %d", "Vibrations et Joy-Con",
     "Tous", "Déverrouillés", "Verrouillés", "Aucun.",
     "Ce que montre cet onglet. Gauche/Droite : la page suivante. Le bouton de confirmation ouvre la liste.",
     "Haut/Bas : choisir   Confirmer : ouvrir la page   Annuler : retour"},
    {"Grafik", "Steuerung", "Spiel", "System", "Auflösung und Hochskalierung", "Kantenglättung", "Zwischenbilder", "Spieler %d", "Vibration und Joy-Con",
     "Alle", "Freigeschaltet", "Gesperrt", "Keine.",
     "Was dieser Reiter zeigt. Links/Rechts: die nächste Seite. Die Bestätigungstaste öffnet die Liste.",
     "Hoch/Runter: wählen   Bestätigen: Seite öffnen   Abbrechen: zurück"},
    {"Grafica", "Comandi", "Gioco", "Sistema", "Risoluzione e ridimensionamento", "Antialiasing", "Generazione fotogrammi", "Giocatore %d", "Vibrazione e Joy-Con",
     "Tutti", "Sbloccati", "Bloccati", "Nessuno.",
     "Che cosa mostra questa scheda. Sinistra/Destra: la pagina successiva. Il pulsante di conferma apre l'elenco.",
     "Su/Giù: scegli   Conferma: apri la pagina   Annulla: indietro"},
    {"Gráficos", "Controles", "Juego", "Sistema", "Resolución y escalado", "Antialiasing", "Generación de fotogramas", "Jugador %d", "Vibración y Joy-Con",
     "Todos", "Desbloqueados", "Bloqueados", "Ninguno.",
     "Lo que muestra esta pestaña. Izquierda/Derecha: la página siguiente. El botón de confirmar abre la lista.",
     "Arriba/Abajo: elegir   Confirmar: abrir la página   Cancelar: atrás"},
    {"Grafika", "Sterowanie", "Gra", "System", "Rozdzielczość i skalowanie", "Wygładzanie krawędzi", "Generowanie klatek", "Gracz %d", "Wibracje i Joy-Con",
     "Wszystkie", "Odblokowane", "Zablokowane", "Brak.",
     "Co pokazuje ta karta. Lewo/Prawo: następna strona. Przycisk potwierdzenia otwiera listę.",
     "Góra/Dół: wybór   Potwierdź: otwórz stronę   Anuluj: wstecz"},
    {"Графика", "Управление", "Игра", "Система", "Разрешение и масштабирование", "Сглаживание", "Генерация кадров", "Игрок %d", "Вибрация и Joy-Con",
     "Все", "Открытые", "Закрытые", "Нет.",
     "Что показывает эта вкладка. Влево/Вправо: следующая страница. Кнопка подтверждения открывает список.",
     "Вверх/Вниз: выбор   Подтвердить: открыть страницу   Отмена: назад"},
    {"Gráficos", "Controles", "Jogo", "Sistema", "Resolução e ampliação", "Antisserrilhado", "Geração de quadros", "Jogador %d", "Vibração e Joy-Con",
     "Todas", "Desbloqueadas", "Bloqueadas", "Nenhuma.",
     "O que esta aba mostra. Esquerda/Direita: a próxima página. O botão de confirmar abre a lista.",
     "Cima/Baixo: escolher   Confirmar: abrir a página   Cancelar: voltar"},
    {"グラフィック", "操作", "ゲーム", "システム", "解像度とアップスケーリング", "アンチエイリアス", "フレーム生成", "プレイヤー%d", "振動とJoy-Con",
     "すべて", "解除済み", "未解除", "ありません。",
     "このタブに表示する内容です。左右：次のページ。決定ボタンで一覧を開きます。",
     "上下：選ぶ   決定：ページを開く   キャンセル：戻る"},
    {"그래픽", "조작", "게임", "시스템", "해상도 및 업스케일링", "안티앨리어싱", "프레임 생성", "플레이어 %d", "진동 및 Joy-Con",
     "전체", "잠금 해제됨", "잠김", "없습니다.",
     "이 탭에 표시할 내용입니다. 왼쪽/오른쪽: 다음 페이지. 확인 버튼으로 목록을 엽니다.",
     "위/아래: 선택   확인: 페이지 열기   취소: 뒤로"},
    {"图形", "控制", "游戏", "系统", "分辨率与放大", "抗锯齿", "帧生成", "玩家 %d", "振动与 Joy-Con",
     "全部", "已解锁", "未解锁", "没有。",
     "此选项卡显示的内容。左/右：下一页。确认键打开列表。",
     "上/下：选择   确认：打开页面   取消：返回"},
    {"圖形", "控制", "遊戲", "系統", "解析度與放大", "反鋸齒", "畫格生成", "玩家 %d", "震動與 Joy-Con",
     "全部", "已解鎖", "未解鎖", "沒有。",
     "此分頁顯示的內容。左/右：下一頁。確認鍵開啟清單。",
     "上/下：選擇   確認：開啟頁面   取消：返回"},
};

}  // namespace blur

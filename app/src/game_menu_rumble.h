// Port 1570 (2026-12-27): the game menu's "Rumble strength" row under
// "Rumble": its texts in the menu's twelve languages (game_menu_text.h's rows; each names the Rumble row and its Off as that table does), and
// its steps. The key: input_rumble_intensity, 0 to 100 % (sdk/src/input/input_system.cpp). Not above 100: a full motor is all a controller
// takes, so more would lift the light rumbles and leave the hard ones as they are.
#pragma once

#include <algorithm>

#include "game_menu_text.h"

namespace blur {

inline constexpr char kRumbleStrengthKey[] = "input_rumble_intensity";
inline constexpr int kRumbleStep = 5, kRumbleChoices = 100 / kRumbleStep + 1;

// From a number of the file's own that is no choice (37): the choice next to it that way (35 or 40).
constexpr int RumbleChoiceFrom(int percent, int step) {
  const int below = std::clamp(percent, 0, 100) / kRumbleStep;
  return std::clamp(step > 0 ? below + 1 : below, 0, kRumbleChoices - 1);
}

struct RumbleText {
  const char *label, *help;
};
inline const RumbleText kRumbleText[kMenuLanguages] = {
    {"Rumble strength",
     "How strongly the controller vibrates. 100 %: as the game has it. 0 %: not at all. The controller buzzes for a moment so that you can feel "
     "it. No effect while Rumble is off."},
    {"Intensité des vibrations",
     "La force des vibrations de la manette. 100 % : comme le jeu. 0 % : aucune. La manette vibre un instant pour la faire sentir. Sans effet "
     "quand Vibrations est désactivé."},
    {"Vibrationsstärke",
     "Wie stark der Controller vibriert. 100 %: wie im Spiel. 0 %: gar nicht. Der Controller vibriert kurz, damit man es spürt. Ohne Wirkung, "
     "solange Vibration aus ist."},
    {"Intensità della vibrazione",
     "Quanto vibra il controller. 100 %: come nel gioco. 0 %: per niente. Il controller vibra un attimo per fartela sentire. Nessun effetto se "
     "Vibrazione è su No."},
    {"Intensidad de la vibración",
     "Con qué fuerza vibra el mando. 100 %: como en el juego. 0 %: nada. El mando vibra un momento para que lo notes. Sin efecto si Vibración "
     "está en No."},
    {"Siła wibracji",
     "Jak mocno wibruje kontroler. 100 %: jak w grze. 0 %: wcale. Kontroler zawibruje przez chwilę, aby można było to poczuć. Bez wpływu, gdy "
     "Wibracje są wyłączone."},
    {"Сила вибрации",
     "Насколько сильно вибрирует контроллер. 100 %: как в игре. 0 %: совсем нет. Контроллер коротко завибрирует, чтобы вы это почувствовали. "
     "Не действует, пока вибрация выключена."},
    {"Intensidade da vibração",
     "A força com que o controle vibra. 100 %: como no jogo. 0 %: nenhuma. O controle vibra por um instante para a sentir. Sem efeito quando "
     "Vibração está em Não."},
    {"振動の強さ",
     "コントローラーの振動の強さ。100 %：ゲームのまま。0 %：振動なし。変えるとコントローラーが少しだけ振動するので、強さを確かめられます。振動がオフのときは効果がありません。"},
    {"진동 세기",
     "컨트롤러가 진동하는 세기입니다. 100 %: 게임 그대로. 0 %: 진동 없음. 세기를 느낄 수 있도록 컨트롤러가 잠깐 진동합니다. 진동이 꺼져 있으면 효과가 없습니다."},
    {"震动强度",
     "手柄震动的强弱。100 %：与游戏相同。0 %：不震动。更改时手柄会短暂震动，让您感受强度。震动关闭时无效。"},
    {"震動強度",
     "控制器震動的強弱。100 %：與遊戲相同。0 %：不震動。變更時控制器會短暫震動，讓您感受強度。震動關閉時無效。"},
};

}  // namespace blur

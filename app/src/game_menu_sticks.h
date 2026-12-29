// Port 1247 (2026-12-26): the texts of the game menu's Sticks tab, in the menu's twelve languages (game_menu_text.h's rows).
// The four settings and their names are nfsmw-nx's (StevensND; the rows by RandomTask-1); the helps are rewritten for any game and either
// stick. The keys: input_left_stick_* / input_right_stick_* (sdk/include/rex/input/stick_response_rule.h).
#pragma once

#include "game_menu_text.h"

namespace blur {

struct SticksText {
  const char *tab, *left, *right;
  const char *zone, *anti, *outer, *curve;                      // after "Left stick: "
  const char *zone_help, *anti_help, *outer_help, *curve_help;
  const char *reset, *reset_help;
};

inline const SticksText kSticksText[kMenuLanguages] = {
    {"Sticks", "Left stick", "Right stick", "dead zone", "anti dead zone", "outer dead zone", "response curve",
     "How far this stick moves before the game notices. Raise it if something moves on its own (stick drift). 0 %: as the game has it.",
     "How much the game sees as soon as the stick leaves the dead zone. Raise it if small moves do nothing: many games ignore the first 20 to "
     "25 %. 0 %: as the game has it.",
     "How far before the edge this stick already counts as fully pushed. For sticks that no longer go all the way. 0 %: as the game has it.",
     "1.00: even. Higher: finer near the centre. Lower: quicker near the centre.",
     "Reset both sticks", "Puts everything on this page back to the game's own."},
    {"Sticks", "Stick gauche", "Stick droit", "zone morte", "anti zone morte", "zone morte externe", "courbe de réponse",
     "Course de ce stick avant que le jeu ne réagisse. Augmentez-la si quelque chose bouge tout seul (drift). 0 % : comme le jeu.",
     "Ce que le jeu voit dès que le stick sort de la zone morte. Augmentez-le si les petits mouvements ne font rien : beaucoup de jeux ignorent "
     "les premiers 20 à 25 %. 0 % : comme le jeu.",
     "Distance du bord à laquelle ce stick compte déjà comme poussé à fond. Pour les sticks qui ne vont plus au bout. 0 % : comme le jeu.",
     "1.00 : régulier. Plus haut : plus fin près du centre. Plus bas : plus vif près du centre.",
     "Réinitialiser les deux sticks", "Remet tout sur cette page aux valeurs du jeu."},
    {"Sticks", "Linker Stick", "Rechter Stick", "Totzone", "Anti-Totzone", "äußere Totzone", "Reaktionskurve",
     "Wie weit sich dieser Stick bewegt, bevor das Spiel reagiert. Erhöhen, wenn sich etwas von selbst bewegt (Stick-Drift). 0 %: wie im Spiel.",
     "Was das Spiel sieht, sobald der Stick die Totzone verlässt. Erhöhen, wenn kleine Bewegungen nichts tun: Viele Spiele ignorieren die ersten "
     "20 bis 25 %. 0 %: wie im Spiel.",
     "Wie weit vor dem Rand dieser Stick schon als ganz ausgelenkt gilt. Für Sticks, die nicht mehr ganz ausschlagen. 0 %: wie im Spiel.",
     "1.00: gleichmäßig. Höher: feiner nahe der Mitte. Niedriger: direkter nahe der Mitte.",
     "Beide Sticks zurücksetzen", "Setzt alles auf dieser Seite auf die Werte des Spiels zurück."},
    {"Levette", "Levetta sinistra", "Levetta destra", "zona morta", "anti zona morta", "zona morta esterna", "curva di risposta",
     "Quanto si muove questa levetta prima che il gioco reagisca. Aumentala se qualcosa si muove da solo (drift). 0 %: come nel gioco.",
     "Quello che il gioco vede appena la levetta esce dalla zona morta. Aumentala se i piccoli movimenti non fanno nulla: molti giochi ignorano il "
     "primo 20-25 %. 0 %: come nel gioco.",
     "Quanto prima del bordo questa levetta conta già come spinta a fondo. Per levette che non arrivano più in fondo. 0 %: come nel gioco.",
     "1.00: uniforme. Più alta: più fine al centro. Più bassa: più rapida al centro.",
     "Ripristina entrambe le levette", "Riporta tutto in questa pagina ai valori del gioco."},
    {"Sticks", "Stick izquierdo", "Stick derecho", "zona muerta", "antizona muerta", "zona muerta exterior", "curva de respuesta",
     "Cuánto hay que mover este stick antes de que el juego lo note. Súbela si algo se mueve solo (drift). 0 %: como en el juego.",
     "Lo que el juego ve en cuanto el stick sale de la zona muerta. Súbela si los movimientos pequeños no hacen nada: muchos juegos ignoran el "
     "primer 20-25 %. 0 %: como en el juego.",
     "Cuánto antes del tope este stick ya cuenta como empujado del todo. Para sticks que ya no llegan al final. 0 %: como en el juego.",
     "1.00: uniforme. Más alta: más suave cerca del centro. Más baja: más rápida cerca del centro.",
     "Restablecer ambos sticks", "Devuelve todo en esta página a los valores del juego."},
    {"Gałki", "Lewa gałka", "Prawa gałka", "martwa strefa", "anty-martwa strefa", "zewn. martwa strefa", "krzywa reakcji",
     "Jak daleko trzeba ruszyć tą gałką, zanim gra zareaguje. Zwiększ, jeśli coś porusza się samo (drift). 0 %: jak w grze.",
     "Co gra widzi zaraz po wyjściu gałki z martwej strefy. Zwiększ, jeśli małe ruchy nic nie robią: wiele gier ignoruje pierwsze 20-25 %. "
     "0 %: jak w grze.",
     "Jak daleko przed krawędzią ta gałka liczy się już jako wychylona do końca. Dla gałek, które nie dochodzą do końca. 0 %: jak w grze.",
     "1.00: równo. Wyżej: łagodniej przy środku. Niżej: szybciej przy środku.",
     "Zresetuj obie gałki", "Przywraca wszystko na tej stronie do wartości gry."},
    {"Стики", "Левый стик", "Правый стик", "мёртвая зона", "анти мёртвая зона", "внешняя мёртвая зона", "кривая отклика",
     "Насколько сдвинуть этот стик, прежде чем игра отреагирует. Увеличьте, если что-то движется само (дрифт). 0 %: как в игре.",
     "Что игра видит сразу после выхода стика из мёртвой зоны. Увеличьте, если малые движения ничего не делают: многие игры не замечают первые "
     "20-25 %. 0 %: как в игре.",
     "Насколько раньше края этот стик уже считается отклонённым полностью. Для стиков, не доходящих до конца. 0 %: как в игре.",
     "1.00: равномерно. Выше: мягче у центра. Ниже: резче у центра.",
     "Сбросить оба стика", "Возвращает всё на этой странице к значениям игры."},
    {"Analógicos", "Analógico esquerdo", "Analógico direito", "zona morta", "antizona morta", "zona morta externa", "curva de resposta",
     "Quanto é preciso mover este analógico antes de o jogo reagir. Aumente se algo se mexer sozinho (drift). 0 %: como no jogo.",
     "O que o jogo vê assim que o analógico sai da zona morta. Aumente se os pequenos movimentos não fizerem nada: muitos jogos ignoram os "
     "primeiros 20 a 25 %. 0 %: como no jogo.",
     "Quanto antes do limite este analógico já conta como empurrado até ao fim. Para analógicos que já não chegam lá. 0 %: como no jogo.",
     "1.00: por igual. Mais alta: mais suave perto do centro. Mais baixa: mais rápida perto do centro.",
     "Repor ambos os analógicos", "Repõe tudo nesta página nos valores do jogo."},
    {"スティック", "左スティック", "右スティック", "デッドゾーン", "アンチデッドゾーン", "外側デッドゾーン", "応答カーブ",
     "このスティックをどれだけ倒すとゲームが反応し始めるか。勝手に動くとき（ドリフト）は上げてください。0 %：ゲームのまま。",
     "デッドゾーンを出た直後にゲームに伝わる大きさ。小さな動きが効かないときは上げてください。多くのゲームは最初の20～25 %を無視します。0 %：ゲームのまま。",
     "端のどれだけ手前で最大まで倒したことにするか。端まで倒れないスティック向けです。0 %：ゲームのまま。",
     "1.00：均等。高い：中央付近が穏やか。低い：中央付近が敏感。",
     "両方のスティックを元に戻す", "このページのすべてをゲーム本来の設定に戻します。"},
    {"스틱", "왼쪽 스틱", "오른쪽 스틱", "데드존", "안티 데드존", "외부 데드존", "반응 곡선",
     "이 스틱을 얼마나 움직여야 게임이 반응하는지입니다. 저절로 움직이면(쏠림) 올리세요. 0 %: 게임 그대로.",
     "스틱이 데드존을 벗어나자마자 게임이 받는 크기입니다. 작은 움직임이 듣지 않으면 올리세요. 많은 게임이 처음 20~25 %를 무시합니다. 0 %: 게임 그대로.",
     "끝에서 얼마나 앞에서 이미 끝까지 민 것으로 볼지입니다. 끝까지 가지 않는 스틱용입니다. 0 %: 게임 그대로.",
     "1.00: 고르게. 높음: 중앙이 부드러움. 낮음: 중앙이 민감함.",
     "두 스틱 모두 초기화", "이 페이지의 모든 설정을 게임 본래 값으로 되돌립니다."},
    {"摇杆", "左摇杆", "右摇杆", "死区", "反死区", "外侧死区", "响应曲线",
     "此摇杆移动多少后游戏才有反应。如果有东西自己移动（摇杆漂移），请调高。0 %：与游戏相同。",
     "摇杆离开死区时游戏立即收到的幅度。如果小幅移动没有反应，请调高：许多游戏会忽略最初的 20 到 25 %。0 %：与游戏相同。",
     "距边缘多远时此摇杆就算推到底。适用于无法推到底的摇杆。0 %：与游戏相同。",
     "1.00：均匀。越高：中心附近越细腻。越低：中心附近越灵敏。",
     "重置两个摇杆", "将此页的所有设置恢复为游戏原本的值。"},
    {"搖桿", "左搖桿", "右搖桿", "死區", "反死區", "外側死區", "反應曲線",
     "此搖桿移動多少後遊戲才有反應。如果有東西自己移動（搖桿飄移），請調高。0 %：與遊戲相同。",
     "搖桿離開死區時遊戲立即收到的幅度。如果小幅移動沒有反應，請調高：許多遊戲會忽略最初的 20 到 25 %。0 %：與遊戲相同。",
     "距邊緣多遠時此搖桿就算推到底。適用於無法推到底的搖桿。0 %：與遊戲相同。",
     "1.00：均勻。越高：中心附近越細膩。越低：中心附近越靈敏。",
     "重設兩個搖桿", "將此頁的所有設定恢復為遊戲原本的值。"},
};

}  // namespace blur

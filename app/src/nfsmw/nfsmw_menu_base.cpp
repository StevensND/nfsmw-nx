//nfsmw - the menu of renut_nx_ultimate_base (game_menu.cpp; A+B+X+Y+L+R) in this port. Here are only the rows that in
// the base act on keys this port does not use:
//  - the FPS limit: frame_cap belongs to Katamari's limiter; here it is nfsmw_limite_fps, read at the start;
//  - vibration: the controllers vibrate with input_rumble AND input_vibracion, and the second is the one off by default;
//  - the language: its help (the key `language` changes this menu and the game's texts, nfsmw_ediciones.cpp);
//  - frame generation: 25 x2 and 20 x2 need that limiter; 30 x2 is left.
#include "nfsmw_menu_base.h"

#include "../game_menu.h"
#include "../game_menu_text.h"
#include "nfsmw_menu_ajustes.h"

#include "nfsmw_actualizacion.h"
#include "nfsmw_musica_propia.h"
#include "nfsmw_vincular_mega.h"
#include "nfsmw_copias_partidas.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include <rex/cvar.h>

// What game_menu.cpp asks of katamari_keys.cpp, which this port does not compile. Without the frame_cap row they are
// not called.
void BlurSetFrameCapLive(int) {}
int BlurFrameCapNow() { return 0; }

namespace nfsmw::menu_base {
namespace {

using Fila = blur::GameMenuDialog::Setting;

// The order of the columns of game_menu_text.h.
const char* const kAyudaIdioma[blur::kMenuLanguages] = {
    "The language of this menu and of the game's texts. System: the console's for the menu, your disc's for the game. If your disc does not have a language, the game stays in the disc's. Applies at the next start.",
    "La langue de ce menu et des textes du jeu. Système : celle de la console pour le menu, celle de votre disque pour le jeu. Si votre disque n'a pas une langue, le jeu reste dans celle du disque. Appliqué au prochain démarrage.",
    "Die Sprache dieses Menüs und der Spieltexte. System: im Menü die der Konsole, im Spiel die deiner Disc. Fehlt eine Sprache auf deiner Disc, bleibt das Spiel in der Sprache der Disc. Gilt ab dem nächsten Start.",
    "La lingua di questo menu e dei testi del gioco. Sistema: quella della console per il menu, quella del tuo disco per il gioco. Se il disco non ha una lingua, il gioco resta in quella del disco. Si applica al prossimo avvio.",
    "El idioma de este menú y de los textos del juego. Sistema: el de la consola para el menú y el de tu disco para el juego. Si tu disco no trae un idioma, el juego sigue en el del disco. Se aplica al volver a abrir el juego.",
    "Język tego menu i tekstów gry. System: w menu język konsoli, w grze język twojej płyty. Jeśli płyta nie ma danego języka, gra pozostaje w języku płyty. Działa od następnego uruchomienia.",
    "Язык этого меню и текстов игры. «Система»: в меню — язык консоли, в игре — язык вашего диска. Если на диске нет нужного языка, игра остаётся на языке диска. Применяется при следующем запуске.",
    "O idioma deste menu e dos textos do jogo. Sistema: o do console para o menu e o do seu disco para o jogo. Se o disco não tiver um idioma, o jogo continua no do disco. Aplica-se no próximo arranque.",
    "このメニューとゲーム内テキストの言語です。「システム」では、メニューは本体の言語、ゲームはディスクの言語になります。ディスクにない言語を選ぶと、ゲームはディスクの言語のままです。次回起動時に反映されます。",
    "이 메뉴와 게임 텍스트의 언어입니다. '시스템'은 메뉴에는 본체 언어를, 게임에는 디스크 언어를 사용합니다. 디스크에 없는 언어를 고르면 게임은 디스크 언어로 유지됩니다. 다음 실행부터 적용됩니다.",
    "此菜单和游戏文字的语言。“系统”：菜单使用主机语言，游戏使用光盘语言。如果光盘没有所选语言，游戏仍使用光盘语言。下次启动时生效。",
    "此選單和遊戲文字的語言。「系統」：選單使用主機語言，遊戲使用光碟語言。如果光碟沒有所選語言，遊戲仍使用光碟語言。下次啟動時生效。",
};
const char* const kAyudaLimite[blur::kMenuLanguages] = {
    "The game's frame rate limit. Applies at the next start.",
    "La limite d'images par seconde du jeu. Appliquée au prochain démarrage.",
    "Das Bildratenlimit des Spiels. Gilt ab dem nächsten Start.",
    "Il limite di FPS del gioco. Si applica al prossimo avvio.",
    "El límite de FPS del juego. Se aplica al volver a abrir el juego.",
    "Limit klatek gry. Działa od następnego uruchomienia.",
    "Ограничение частоты кадров игры. Применяется при следующем запуске.",
    "O limite de FPS do jogo. Aplica-se no próximo arranque.",
    "ゲームのフレームレート上限です。次回起動時に反映されます。",
    "게임의 프레임 제한입니다. 다음 실행부터 적용됩니다.",
    "游戏的帧率上限。下次启动时生效。",
    "遊戲的影格率上限。下次啟動時生效。",
};
const char* const kAyudaMsaa[blur::kMenuLanguages] = {
    "The game's own edge smoothing, as on the Xbox 360 (4x). It smooths the edges of cars and scenery. Applied when this menu closes.",
    "Le lissage des bords du jeu, comme sur Xbox 360 (4x). Il lisse les bords des voitures et du décor. Appliqué à la fermeture de ce menu.",
    "Die eigene Kantenglättung des Spiels, wie auf der Xbox 360 (4x). Sie glättet Autos und Umgebung. Gilt, sobald dieses Menü schließt.",
    "La levigatura dei bordi del gioco, come su Xbox 360 (4x). Leviga i bordi di auto e scenario. Si applica alla chiusura di questo menu.",
    "El suavizado propio del juego, como en la Xbox 360 (4x). Alisa los bordes de los coches y del escenario. Se aplica al cerrar este menú.",
    "Własne wygładzanie krawędzi gry, jak na Xbox 360 (4x). Wygładza krawędzie aut i otoczenia. Działa po zamknięciu tego menu.",
    "Собственное сглаживание игры, как на Xbox 360 (4x). Сглаживает края машин и окружения. Применяется при закрытии этого меню.",
    "A suavização própria do jogo, como na Xbox 360 (4x). Alisa as margens dos carros e do cenário. Aplica-se ao fechar este menu.",
    "Xbox 360版と同じ、ゲーム本来のアンチエイリアス（4x）。車と背景の輪郭を滑らかにします。メニューを閉じると反映されます。",
    "Xbox 360와 같은 게임 자체의 안티앨리어싱(4x)입니다. 차량과 배경의 윤곽을 부드럽게 합니다. 이 메뉴를 닫으면 적용됩니다.",
    "游戏自带的抗锯齿，与 Xbox 360 相同（4x）。使车辆和场景的边缘更平滑。关闭此菜单后生效。",
    "遊戲內建的反鋸齒，與 Xbox 360 相同（4x）。使車輛和場景的邊緣更平滑。關閉此選單後生效。",
};
const char* const kAyudaLsfg[blur::kMenuLanguages] = {
    "30 x2: one generated frame between every two real ones, 60 shown from 30. It needs the shader cache made from your own Lossless.dll on the SD card. Paused while this menu is open.",
    "30 x2 : une image générée entre deux images réelles, 60 affichées à partir de 30. Nécessite sur la carte SD le cache de shaders créé avec votre Lossless.dll. En pause tant que ce menu est ouvert.",
    "30 x2: ein erzeugtes Bild zwischen je zwei echten, 60 angezeigt aus 30. Braucht auf der SD-Karte den Shader-Cache aus deiner eigenen Lossless.dll. Pausiert, solange dieses Menü offen ist.",
    "30 x2: un fotogramma generato tra ogni due reali, 60 mostrati da 30. Serve sulla scheda SD la cache di shader creata con la tua Lossless.dll. In pausa con questo menu aperto.",
    "30 x2: un fotograma generado entre cada dos reales, 60 en pantalla a partir de 30. Necesita en la SD la caché de shaders creada con tu propio Lossless.dll. En pausa mientras este menú está abierto.",
    "30 x2: jedna wygenerowana klatka między dwiema prawdziwymi, 60 widocznych z 30. Wymaga na karcie SD pamięci shaderów z twojego Lossless.dll. Wstrzymane, gdy to menu jest otwarte.",
    "30 x2: один созданный кадр между двумя настоящими, 60 на экране из 30. Нужен на SD-карте кэш шейдеров из вашего Lossless.dll. Приостановлено, пока открыто это меню.",
    "30 x2: um fotograma gerado entre cada dois reais, 60 no ecrã a partir de 30. Precisa no cartão SD da cache de shaders criada com a sua Lossless.dll. Em pausa com este menu aberto.",
    "30 x2：実フレーム2枚の間に生成フレームを1枚挟み、30から60を表示します。自分のLossless.dllから作ったシェーダーキャッシュがSDカードに必要です。このメニューを開いている間は停止します。",
    "30 x2: 실제 프레임 두 장 사이에 생성 프레임 한 장을 넣어 30에서 60을 표시합니다. 본인의 Lossless.dll로 만든 셰이더 캐시가 SD 카드에 필요합니다. 이 메뉴가 열려 있는 동안 멈춥니다.",
    "30 x2：每两个真实帧之间插入一个生成帧，由 30 显示为 60。SD 卡上需要用您自己的 Lossless.dll 制作的着色器缓存。打开此菜单时暂停。",
    "30 x2：每兩個真實幀之間插入一個生成幀，由 30 顯示為 60。SD 卡上需要用您自己的 Lossless.dll 製作的著色器快取。開啟此選單時暫停。",
};

const char* const kImagen[blur::kMenuLanguages] = {
    "Picture",
    "Image",
    "Bild",
    "Immagine",
    "Imagen",
    "Obraz",
    "Изображение",
    "Imagem",
    "画面",
    "화면",
    "画面",
    "畫面",
};
const char* const kDesenfoque[blur::kMenuLanguages] = {
    "Motion Blur",
    "Flou de mouvement",
    "Bewegungsunschärfe",
    "Sfocatura di movimento",
    "Desenfoque de movimiento",
    "Rozmycie ruchu",
    "Размытие движения",
    "Desfoque de movimento",
    "モーションブラー",
    "모션 블러",
    "动态模糊",
    "動態模糊",
};
const char* const kAyudaDesenfoque[blur::kMenuLanguages] = {
    "Blurs the screen edges at speed and with nitrous. Off gives a sharper picture.",
    "Floute les bords de l'écran à grande vitesse et avec le nitro. Désactivé, l'image est plus nette.",
    "Verwischt die Bildränder bei hohem Tempo und mit Nitro. Aus ergibt ein schärferes Bild.",
    "Sfoca i bordi dello schermo ad alta velocità e con il nitro. Disattivata, l'immagine è più nitida.",
    "Difumina los bordes de la pantalla a gran velocidad y con el nitro. Sin él, la imagen es más nítida.",
    "Rozmywa krawędzie ekranu przy dużej prędkości i z nitro. Wyłączone daje ostrzejszy obraz.",
    "Размывает края экрана на скорости и с нитро. Без него картинка чётче.",
    "Desfoca as bordas da tela em alta velocidade e com nitro. Desligado deixa a imagem mais nítida.",
    "高速走行とニトロ使用時に画面の端をぼかします。オフにすると画面がより鮮明になります。",
    "고속 주행과 니트로 사용 시 화면 가장자리를 흐리게 합니다. 끄면 화면이 더 선명합니다.",
    "高速行驶和使用氮气时模糊画面边缘。关闭后画面更清晰。",
    "高速與使用氮氣時模糊畫面邊緣。關閉後畫面更清晰。",
};
const char* const kFiltro[blur::kMenuLanguages] = {
    "Yellow Filter",
    "Filtre jaune",
    "Gelbfilter",
    "Filtro giallo",
    "Filtro amarillo",
    "Żółty filtr",
    "Жёлтый фильтр",
    "Filtro amarelo",
    "黄色フィルター",
    "노란색 필터",
    "黄色滤镜",
    "黃色濾鏡",
};
const char* const kAyudaFiltro[blur::kMenuLanguages] = {
    "The yellow tone of the original game. Off removes it.",
    "La teinte jaune du jeu original. Non la retire.",
    "Der Gelbton des Originalspiels. Aus entfernt ihn.",
    "La tonalità gialla del gioco originale. No la rimuove.",
    "El tono amarillo del juego original. Con «No» se quita.",
    "Żółty odcień oryginalnej gry. Wyłączenie go usuwa.",
    "Жёлтый оттенок оригинальной игры. «Выкл.» убирает его.",
    "O tom amarelo do jogo original. Não o remove.",
    "元のゲームの黄色い色調です。オフで取り除きます。",
    "원작의 노란 색조입니다. 끄면 사라집니다.",
    "原作的黄色色调。关闭即可移除。",
    "原作的黃色色調。關閉即可移除。",
};
const char* const kOriginal[blur::kMenuLanguages] = {
    "Original",
    "Original",
    "Original",
    "Originale",
    "Original",
    "Oryginalny",
    "Оригинал",
    "Original",
    "オリジナル",
    "원본",
    "原始",
    "原始",
};
const char* const kSuave[blur::kMenuLanguages] = {
    "Soft",
    "Doux",
    "Sanft",
    "Tenue",
    "Suave",
    "Delikatny",
    "Мягкий",
    "Suave",
    "弱め",
    "약하게",
    "柔和",
    "柔和",
};

const char* const kCielo[blur::kMenuLanguages] = {
    "Sky Glow",
    "Lueur du ciel",
    "Himmelsleuchten",
    "Bagliore del cielo",
    "Resplandor del cielo",
    "Poświata nieba",
    "Свечение неба",
    "Brilho do céu",
    "空の輝き",
    "하늘 빛 번짐",
    "天空光晕",
    "天空光暈",
};
const char* const kNatural[blur::kMenuLanguages] = {
    "Natural",
    "Naturel",
    "Natürlich",
    "Naturale",
    "Natural",
    "Naturalna",
    "Естественный",
    "Natural",
    "自然",
    "자연스럽게",
    "自然",
    "自然",
};
const char* const kAyudaCielo[blur::kMenuLanguages] = {
    "The glow of bright areas over trees and roofs. Original: as on the Xbox 360. Natural: without the blue edges. Soft: less glow.",
    "La lueur des zones claires sur les arbres et les toits. Original : comme sur Xbox 360. Naturel : sans les bords bleus. Doux : moins de lueur.",
    "Das Leuchten heller Bereiche über Bäumen und Dächern. Original: wie auf der Xbox 360. Natürlich: ohne blaue Ränder. Sanft: weniger Leuchten.",
    "Il bagliore delle zone chiare su alberi e tetti. Originale: come su Xbox 360. Naturale: senza i bordi blu. Tenue: meno bagliore.",
    "El brillo de las zonas claras sobre árboles y tejados. Original: como en la Xbox 360. Natural: sin los bordes azules. Suave: menos brillo.",
    "Blask jasnych obszarów na drzewach i dachach. Oryginalny: jak na Xbox 360. Naturalna: bez niebieskich krawędzi. Delikatny: mniej blasku.",
    "Свечение ярких участков над деревьями и крышами. Оригинал: как на Xbox 360. Естественный: без синих краёв. Мягкий: меньше свечения.",
    "O brilho das áreas claras sobre árvores e telhados. Original: como no Xbox 360. Natural: sem as bordas azuis. Suave: menos brilho.",
    "明るい部分の光が木や屋根ににじむ効果です。オリジナル: Xbox 360 と同じ。自然: 青い縁取りなし。弱め: 輝きを抑えます。",
    "밝은 부분의 빛이 나무와 지붕에 번지는 효과입니다. 원본: Xbox 360과 동일. 자연스럽게: 파란 테두리 없음. 약하게: 빛 번짐 감소.",
    "明亮区域在树木和屋顶上的光晕。原始：与 Xbox 360 相同。自然：没有蓝色边缘。柔和：光晕更弱。",
    "明亮區域在樹木和屋頂上的光暈。原始：與 Xbox 360 相同。自然：沒有藍色邊緣。柔和：光暈更弱。",
};

// The Picture tab: the engine applies the three live (nfsmw_motor/imagen.h).
std::string FilasImagen(std::vector<Fila>& filas, int idioma) {
  const int i = idioma >= 0 && idioma < blur::kMenuLanguages ? idioma : 0;
  Fila d;
  d.label = kDesenfoque[i];
  d.key = "nfsmw_nativo_sin_desenfoque";  // reversed: the key turns it off
  d.help = kAyudaDesenfoque[i];
  d.always_in_file = false;
  d.choices = {{blur::GameMenuText(blur::C_ON), "false", "false"}, {blur::GameMenuText(blur::C_OFF), "true", "true"}};
  filas.push_back(std::move(d));
  Fila f;
  f.label = kFiltro[i];
  f.key = "nfsmw_tratamiento_visual";
  f.help = kAyudaFiltro[i];
  f.always_in_file = false;
  f.choices = {{kOriginal[i], "original", "\"original\""},
               {kSuave[i], "suave", "\"suave\""},
               {blur::GameMenuText(blur::C_OFF), "apagado", "\"apagado\""}};
  filas.push_back(std::move(f));
  Fila c;
  c.label = kCielo[i];
  c.key = "nfsmw_resplandor_cielo";
  c.help = kAyudaCielo[i];
  c.always_in_file = false;
  c.choices = {{kOriginal[i], "original", "\"original\""},
               {kNatural[i], "natural", "\"natural\""},
               {kSuave[i], "suave", "\"suave\""}};
  filas.push_back(std::move(c));
  return kImagen[i];
}

const char* const kStick[blur::kMenuLanguages] = {
    "Left Stick Sensitivity",
    "Sensibilité du stick gauche",
    "Empfindlichkeit linker Stick",
    "Sensibilità stick sinistro",
    "Sensibilidad del stick izquierdo",
    "Czułość lewej gałki",
    "Чувствительность левого стика",
    "Sensibilidade do stick esquerdo",
    "左スティックの感度",
    "왼쪽 스틱 감도",
    "左摇杆灵敏度",
    "左搖桿靈敏度",
};
const char* const kAlta[blur::kMenuLanguages] = {
    "High",
    "Élevée",
    "Hoch",
    "Alta",
    "Alta",
    "Wysoka",
    "Высокая",
    "Alta",
    "高",
    "높음",
    "高",
    "高",
};
const char* const kPersonal[blur::kMenuLanguages] = {
    "Custom",
    "Personnalisée",
    "Benutzerdefiniert",
    "Personalizzata",
    "Personalizada",
    "Własna",
    "Своя",
    "Personalizada",
    "カスタム",
    "사용자 지정",
    "自定义",
    "自訂",
};
const char* const kAyudaStickOriginal[blur::kMenuLanguages] = {
    "The game's own left stick response, unchanged.",
    "La réponse du stick gauche du jeu, sans changement.",
    "Die eigene Reaktion des Spiels auf den linken Stick, unverändert.",
    "La risposta dello stick sinistro del gioco, senza modifiche.",
    "La respuesta del stick izquierdo del juego, sin cambios.",
    "Oryginalna reakcja gry na lewą gałkę, bez zmian.",
    "Отклик левого стика как в игре, без изменений.",
    "A resposta do stick esquerdo do jogo, sem alterações.",
    "ゲーム本来の左スティックの反応です。",
    "게임 본래의 왼쪽 스틱 반응 그대로입니다.",
    "游戏原本的左摇杆响应，不作更改。",
    "遊戲原本的左搖桿反應，不作更改。",
};
const char* const kAyudaStickAlta[blur::kMenuLanguages] = {
    "The car answers to small moves of the left stick.",
    "La voiture réagit aux petits mouvements du stick gauche.",
    "Das Auto reagiert auf kleine Bewegungen des linken Sticks.",
    "L'auto risponde ai piccoli movimenti dello stick sinistro.",
    "El coche responde a movimientos pequeños del stick izquierdo.",
    "Auto reaguje na małe ruchy lewej gałki.",
    "Машина реагирует на малые движения левого стика.",
    "O carro responde a pequenos movimentos do stick esquerdo.",
    "左スティックの小さな動きにも車が反応します。",
    "왼쪽 스틱을 조금만 움직여도 차가 반응합니다.",
    "左摇杆的小幅移动也会让车辆响应。",
    "左搖桿的小幅移動也會讓車輛反應。",
};
const char* const kAyudaStickPersonal[blur::kMenuLanguages] = {
    "Sets the dead zone and the response of the left stick. If the car steers on its own because of drift, raise the dead zone.",
    "Règle la zone morte (deadzone) et la réponse du stick gauche. Si la voiture tourne seule à cause du drift, augmentez la zone morte.",
    "Stellt Totzone (Deadzone) und Reaktion des linken Sticks ein. Lenkt das Auto durch Stick-Drift von selbst, erhöhe die Totzone.",
    "Regola la zona morta (deadzone) e la risposta dello stick sinistro. Se l'auto sterza da sola per il drift, aumenta la zona morta.",
    "Ajusta la zona muerta (deadzone) y la respuesta del stick izquierdo. Si el coche gira solo por el drift, sube la zona muerta.",
    "Ustawia martwą strefę (deadzone) i reakcję lewej gałki. Jeśli auto samo skręca przez drift, zwiększ martwą strefę.",
    "Настраивает мёртвую зону (deadzone) и отклик левого стика. Если машина поворачивает сама из-за дрифта, увеличьте мёртвую зону.",
    "Ajusta a zona morta (deadzone) e a resposta do stick esquerdo. Se o carro virar sozinho por causa do drift, aumente a zona morta.",
    "左スティックのデッドゾーンと反応を調整します。ドリフトで車が勝手に曲がるときはデッドゾーンを上げてください。",
    "왼쪽 스틱의 데드존과 반응을 조정합니다. 쏠림 때문에 차가 저절로 돌면 데드존을 올리세요.",
    "调整左摇杆的死区和响应。如果因摇杆漂移导致车辆自行转向，请调高死区。",
    "調整左搖桿的死區和反應。如果因搖桿飄移導致車輛自行轉向，請調高死區。",
};
const char* const kZona[blur::kMenuLanguages] = {
    "Dead Zone",
    "Zone morte",
    "Totzone",
    "Zona morta",
    "Zona muerta",
    "Martwa strefa",
    "Мёртвая зона",
    "Zona morta",
    "デッドゾーン",
    "데드존",
    "死区",
    "死區",
};
const char* const kAnti[blur::kMenuLanguages] = {
    "Anti Dead Zone",
    "Anti zone morte",
    "Anti-Totzone",
    "Anti zona morta",
    "Antizona muerta",
    "Anty-martwa strefa",
    "Анти мёртвая зона",
    "Antizona morta",
    "アンチデッドゾーン",
    "안티 데드존",
    "反死区",
    "反死區",
};
const char* const kExterior[blur::kMenuLanguages] = {
    "Outer Dead Zone",
    "Zone morte externe",
    "Äußere Totzone",
    "Zona morta esterna",
    "Zona muerta exterior",
    "Zewnętrzna martwa strefa",
    "Внешняя мёртвая зона",
    "Zona morta externa",
    "外側デッドゾーン",
    "외부 데드존",
    "外侧死区",
    "外側死區",
};
const char* const kCurva[blur::kMenuLanguages] = {
    "Response Curve",
    "Courbe de réponse",
    "Reaktionskurve",
    "Curva di risposta",
    "Curva de respuesta",
    "Krzywa reakcji",
    "Кривая отклика",
    "Curva de resposta",
    "応答カーブ",
    "반응 곡선",
    "响应曲线",
    "反應曲線",
};
const char* const kAyudaZona[blur::kMenuLanguages] = {
    "How far the left stick moves before it does anything. Raise it if the stick drifts.",
    "Course du stick gauche avant qu'il agisse. Augmentez-la en cas de drift.",
    "Wie weit sich der linke Stick bewegt, bevor er wirkt. Bei Drift erhöhen.",
    "Quanto si muove lo stick sinistro prima di agire. Aumentala in caso di drift.",
    "Cuánto hay que mover el stick izquierdo antes de que haga algo. Súbela si hay drift.",
    "Jak daleko trzeba ruszyć lewą gałką, zanim zadziała. Zwiększ przy drifcie.",
    "Насколько сдвинуть левый стик, прежде чем он сработает. Увеличьте при дрифте.",
    "Quanto é preciso mover o stick esquerdo antes de agir. Aumente se houver drift.",
    "左スティックが反応し始めるまでの動きの量。ドリフトがあるときは上げます。",
    "왼쪽 스틱이 반응하기 전까지 움직이는 정도입니다. 쏠림이 있으면 올리세요.",
    "左摇杆移动多少后才生效。有漂移时请调高。",
    "左搖桿移動多少後才生效。有飄移時請調高。",
};
const char* const kAyudaAnti[blur::kMenuLanguages] = {
    "How strongly the car steers as the stick leaves the dead zone. Higher answers sooner.",
    "Force du braquage dès la sortie de la zone morte. Plus haut, la réponse est plus rapide.",
    "Wie stark das Auto beim Verlassen der Totzone lenkt. Höher reagiert früher.",
    "Quanto sterza l'auto appena lo stick esce dalla zona morta. Più alta, risponde prima.",
    "Con cuánta fuerza gira el coche al salir de la zona muerta. Más alta, responde antes.",
    "Jak mocno auto skręca po wyjściu z martwej strefy. Wyżej: szybsza reakcja.",
    "Как сильно машина поворачивает при выходе из мёртвой зоны. Выше: отклик раньше.",
    "Com que força o carro vira ao sair da zona morta. Mais alta, responde antes.",
    "デッドゾーンを出た直後の曲がりの強さ。高いほど早く反応します。",
    "데드존을 벗어날 때 차가 도는 세기입니다. 높을수록 빨리 반응합니다.",
    "离开死区时车辆转向的力度。越高响应越早。",
    "離開死區時車輛轉向的力度。越高反應越早。",
};
const char* const kAyudaExterior[blur::kMenuLanguages] = {
    "How long before the edge full steering is reached. For sticks that no longer go all the way.",
    "Distance du bord à laquelle le braquage est maximal. Pour les sticks qui ne vont plus au bout.",
    "Wie weit vor dem Rand voll gelenkt wird. Für Sticks, die nicht mehr ganz ausschlagen.",
    "Quanto prima del bordo si raggiunge la sterzata massima. Per stick che non arrivano più a fondo.",
    "Cuánto antes del tope se llega al giro máximo. Para sticks que ya no llegan al final.",
    "Jak daleko przed krawędzią skręt jest pełny. Dla gałek, które nie dochodzą do końca.",
    "Насколько раньше края достигается полный поворот. Для стиков, не доходящих до конца.",
    "Quanto antes do limite se chega à viragem máxima. Para sticks que já não chegam ao fim.",
    "端のどれだけ手前で最大に曲がるか。端まで倒れないスティック向けです。",
    "끝에서 얼마나 앞에서 최대로 도는지 정합니다. 끝까지 가지 않는 스틱용입니다.",
    "距边缘多远即达到最大转向。适用于无法推到底的摇杆。",
    "距邊緣多遠即達到最大轉向。適用於無法推到底的搖桿。",
};
const char* const kAyudaCurva[blur::kMenuLanguages] = {
    "1.00: steering grows evenly. Higher: finer near the centre. Lower: quicker near the centre.",
    "1.00 : braquage régulier. Plus haut : plus fin près du centre. Plus bas : plus vif près du centre.",
    "1.00: Lenkung wächst gleichmäßig. Höher: feiner nahe der Mitte. Niedriger: direkter nahe der Mitte.",
    "1.00: la sterzata cresce in modo uniforme. Più alta: più fine al centro. Più bassa: più rapida al centro.",
    "1.00: el giro crece igual en todo el recorrido. Más alta: más suave cerca del centro. Más baja: más rápida.",
    "1.00: skręt rośnie równo. Wyżej: łagodniej przy środku. Niżej: szybciej przy środku.",
    "1.00: поворот растёт равномерно. Выше: мягче у центра. Ниже: резче у центра.",
    "1.00: a viragem cresce por igual. Mais alta: mais suave perto do centro. Mais baixa: mais rápida.",
    "1.00は均等。高いほど中央付近が穏やかに、低いほど敏感になります。",
    "1.00은 고르게 증가합니다. 높으면 중앙이 부드럽고, 낮으면 중앙이 민감합니다.",
    "1.00 为均匀变化。越高中心附近越细腻，越低中心附近越灵敏。",
    "1.00 為均勻變化。越高中心附近越細膩，越低中心附近越靈敏。",
};

// The left stick's sensitivity: one row with three values that moves the four input_left_stick_* keys, which show
// below with "Custom". The texts say "left" because the driver only applies them to that stick
// (switch_input_driver.cpp, ShapeStickAxis).
Fila FilaNumero(const char* texto, const char* clave, const char* ayuda, double minimo, double maximo, double paso,
                double defecto) {
  Fila f;
  f.label = std::string("    ") + texto;
  f.key = clave;
  f.help = ayuda;
  f.always_in_file = false;
  f.no_wrap = true;
  const int n = int((maximo - minimo) / paso + 0.5) + 1;
  for (int k = 0; k < n; ++k) {
    char t[16];
    std::snprintf(t, sizeof(t), "%.2f", minimo + k * paso);
    f.choices.push_back({t, t, t});
  }
  f.default_choice = int((defecto - minimo) / paso + 0.5);
  return f;
}

void PonerFilasStick(std::vector<Fila>& filas, int i) {
  if (!rex::cvar::GetFlagInfo("input_left_stick_deadzone"))
    return;
  std::vector<Fila> nuevas;
  Fila s;
  s.label = kStick[i];
  s.key = "#stick";
  s.help = kAyudaStickAlta[i];
  s.choices = {{kOriginal[i], "", ""}, {kAlta[i], "", ""}, {kPersonal[i], "", ""}};
  s.choice_help = {kAyudaStickOriginal[i], kAyudaStickAlta[i], kAyudaStickPersonal[i]};
  s.presets = {{"0.00", "0.00", "0.00", "1.00"}, {"0.06", "0.22", "0.00", "1.00"}, {}};
  s.default_choice = 1;
  nuevas.push_back(std::move(s));
  nuevas.push_back(FilaNumero(kZona[i], "input_left_stick_deadzone", kAyudaZona[i], 0.0, 0.5, 0.01, 0.06));
  nuevas.push_back(FilaNumero(kAnti[i], "input_left_stick_anti_deadzone", kAyudaAnti[i], 0.0, 0.9, 0.01, 0.22));
  nuevas.push_back(FilaNumero(kExterior[i], "input_left_stick_outer_deadzone", kAyudaExterior[i], 0.0, 0.5, 0.01, 0.0));
  nuevas.push_back(FilaNumero(kCurva[i], "input_left_stick_curve", kAyudaCurva[i], 0.2, 4.0, 0.05, 1.0));
  auto donde = std::find_if(filas.begin(), filas.end(), [](const Fila& f) { return f.key == "input_menu_combo"; });
  filas.insert(donde, std::make_move_iterator(nuevas.begin()), std::make_move_iterator(nuevas.end()));
}

const char* const kMusica[blur::kMenuLanguages] = {
    "Audio",
    "Audio",
    "Audio",
    "Audio",
    "Audio",
    "Dźwięk",
    "Звук",
    "Áudio",
    "オーディオ",
    "오디오",
    "音频",
    "音訊",
};
const char* const kCanciones[blur::kMenuLanguages] = {
    "Songs That Play",
    "Chansons jouées",
    "Gespielte Songs",
    "Canzoni riprodotte",
    "Canciones que suenan",
    "Odtwarzane utwory",
    "Какие песни звучат",
    "Músicas que tocam",
    "流れる曲",
    "재생할 노래",
    "播放的歌曲",
    "播放的歌曲",
};
const char* const kAmbas[blur::kMenuLanguages] = {
    "The game's and mine",
    "Celles du jeu et les miennes",
    "Spiel und meine",
    "Del gioco e mie",
    "Las del juego y las mías",
    "Z gry i moje",
    "Из игры и мои",
    "As do jogo e as minhas",
    "ゲームと自分の曲",
    "게임과 내 노래",
    "游戏的和我的",
    "遊戲的和我的",
};
const char* const kMias[blur::kMenuLanguages] = {
    "Only mine",
    "Seulement les miennes",
    "Nur meine",
    "Solo le mie",
    "Solo las mías",
    "Tylko moje",
    "Только мои",
    "Só as minhas",
    "自分の曲のみ",
    "내 노래만",
    "只播我的",
    "只播我的",
};
const char* const kDelJuego[blur::kMenuLanguages] = {
    "Only the game's",
    "Seulement celles du jeu",
    "Nur aus dem Spiel",
    "Solo del gioco",
    "Solo las del juego",
    "Tylko z gry",
    "Только из игры",
    "Só as do jogo",
    "ゲームの曲のみ",
    "게임 노래만",
    "只播游戏的",
    "只播遊戲的",
};
const char* const kAyudaCanciones[blur::kMenuLanguages] = {
    "Which songs play in the game. Changes from the next song. With no songs of your own, the game's play.",
    "Quelles chansons passent dans le jeu. Change à la chanson suivante. Sans chansons à vous, celles du jeu passent.",
    "Welche Songs im Spiel laufen. Gilt ab dem nächsten Song. Ohne eigene Songs laufen die des Spiels.",
    "Quali canzoni suonano nel gioco. Cambia dalla prossima canzone. Senza canzoni tue, suonano quelle del gioco.",
    "Qué canciones suenan en el juego. Cambia en la siguiente canción. Si no tienes canciones propias, suenan las del juego.",
    "Które utwory grają w grze. Zmiana od następnego utworu. Bez własnych utworów grają te z gry.",
    "Какие песни звучат в игре. Меняется со следующей песни. Если своих песен нет, звучат песни игры.",
    "Quais músicas tocam no jogo. Muda na próxima música. Sem músicas suas, tocam as do jogo.",
    "ゲーム中に流れる曲です。次の曲から変わります。自分の曲がないときはゲームの曲が流れます。",
    "게임에서 재생할 노래입니다. 다음 노래부터 바뀝니다. 내 노래가 없으면 게임 노래가 나옵니다.",
    "游戏中播放哪些歌曲。从下一首开始生效。没有自己的歌曲时播放游戏的歌曲。",
    "遊戲中播放哪些歌曲。從下一首開始生效。沒有自己的歌曲時播放遊戲的歌曲。",
};
// The player's own songs in random order (nfsmw_musica_azar), under which songs play.
const char* const kAzar[blur::kMenuLanguages] = {
    "Shuffle My Songs",
    "Mes chansons en aléatoire",
    "Meine Songs zufällig",
    "Mie canzoni in ordine casuale",
    "Mis canciones al azar",
    "Moje utwory losowo",
    "Мои песни вперемешку",
    "Minhas músicas em ordem aleatória",
    "自分の曲をシャッフル",
    "내 노래 무작위 재생",
    "随机播放我的歌曲",
    "隨機播放我的歌曲",
};
const char* const kAyudaAzarSi[blur::kMenuLanguages] = {
    "Your songs play in random order. None repeats until all have played. Changes from the next song.",
    "Vos chansons passent dans un ordre aléatoire. Aucune ne se répète avant que toutes soient passées. Change à la chanson suivante.",
    "Deine Songs laufen in zufälliger Reihenfolge. Keiner wiederholt sich, bis alle gelaufen sind. Gilt ab dem nächsten Song.",
    "Le tue canzoni suonano in ordine casuale. Nessuna si ripete finché non sono passate tutte. Cambia dalla prossima canzone.",
    "Tus canciones suenan al azar. No se repite ninguna hasta que han sonado todas. Cambia en la siguiente canción.",
    "Twoje utwory grają w losowej kolejności. Żaden się nie powtórzy, dopóki nie zagrają wszystkie. Zmiana od następnego utworu.",
    "Ваши песни звучат в случайном порядке. Ни одна не повторится, пока не прозвучат все. Меняется со следующей песни.",
    "Suas músicas tocam em ordem aleatória. Nenhuma se repete até todas tocarem. Muda na próxima música.",
    "自分の曲がランダムな順番で流れます。すべて流れるまで同じ曲は繰り返しません。次の曲から変わります。",
    "내 노래가 무작위 순서로 나옵니다. 모두 나올 때까지 같은 노래는 반복되지 않습니다. 다음 노래부터 바뀝니다.",
    "您的歌曲按随机顺序播放。全部播放完之前不会重复。从下一首开始生效。",
    "您的歌曲按隨機順序播放。全部播放完之前不會重複。從下一首開始生效。",
};
const char* const kAyudaAzarNo[blur::kMenuLanguages] = {
    "Your songs play in order by file name. Changes from the next song.",
    "Vos chansons passent dans l'ordre des noms de fichier. Change à la chanson suivante.",
    "Deine Songs laufen in der Reihenfolge der Dateinamen. Gilt ab dem nächsten Song.",
    "Le tue canzoni suonano in ordine di nome del file. Cambia dalla prossima canzone.",
    "Tus canciones suenan por orden del nombre del archivo. Cambia en la siguiente canción.",
    "Twoje utwory grają w kolejności nazw plików. Zmiana od następnego utworu.",
    "Ваши песни звучат по порядку имён файлов. Меняется со следующей песни.",
    "Suas músicas tocam na ordem do nome do arquivo. Muda na próxima música.",
    "自分の曲がファイル名の順番で流れます。次の曲から変わります。",
    "내 노래가 파일 이름 순서로 나옵니다. 다음 노래부터 바뀝니다.",
    "您的歌曲按文件名顺序播放。从下一首开始生效。",
    "您的歌曲按檔名順序播放。從下一首開始生效。",
};
const char* const kVolumen[blur::kMenuLanguages] = {
    "Race Music Volume",
    "Volume de la musique en course",
    "Musiklautstärke im Rennen",
    "Volume musica in gara",
    "Volumen de la música en carrera",
    "Głośność muzyki w wyścigu",
    "Громкость музыки в гонке",
    "Volume da música na corrida",
    "レース中の音楽の音量",
    "레이스 음악 음량",
    "比赛音乐音量",
    "比賽音樂音量",
};
const char* const kAyudaVolumen[blur::kMenuLanguages] = {
    "Raises or lowers the music in races against the engine. The game's own volume bars don't move.",
    "Monte ou baisse la musique en course par rapport au moteur. Les barres de volume du jeu ne bougent pas.",
    "Macht die Musik im Rennen gegenüber dem Motor lauter oder leiser. Die Lautstärkeregler des Spiels bleiben gleich.",
    "Alza o abbassa la musica in gara rispetto al motore. Le barre del volume del gioco non si muovono.",
    "Sube o baja la música en las carreras respecto al motor. No mueve las barras de volumen del juego.",
    "Podgłaśnia lub ścisza muzykę w wyścigach względem silnika. Nie zmienia suwaków głośności gry.",
    "Делает музыку в гонках громче или тише относительно двигателя. Ползунки громкости игры не меняются.",
    "Aumenta ou diminui a música nas corridas em relação ao motor. Não mexe nas barras de volume do jogo.",
    "エンジン音に対するレース中の音楽の音量です。ゲームの音量設定は変わりません。",
    "엔진 소리에 대한 레이스 음악의 크기입니다. 게임의 음량 설정은 바뀌지 않습니다.",
    "调整比赛中音乐相对于引擎声的音量。不会改变游戏自身的音量条。",
    "調整比賽中音樂相對於引擎聲的音量。不會改變遊戲本身的音量條。",
};

// The engine volume (nfsmw_audio_motor_ganancia_db), under the music one.
const char* const kVolumenMotor[blur::kMenuLanguages] = {
    "Car Engine Volume",
    "Volume du moteur de la voiture",
    "Lautstärke des Automotors",
    "Volume del motore dell'auto",
    "Volumen del motor del coche",
    "Głośność silnika samochodu",
    "Громкость двигателя машины",
    "Volume do motor do carro",
    "車のエンジン音の音量",
    "자동차 엔진 소리 음량",
    "汽车引擎音量",
    "汽車引擎音量",
};
const char* const kAyudaVolumenMotor[blur::kMenuLanguages] = {
    "Raises or lowers the car engine volume. The game's car engine volume bar still works.",
    "Monte ou baisse le volume du moteur de la voiture. La barre de volume du moteur des voitures du jeu marche toujours.",
    "Macht den Automotor lauter oder leiser. Der Regler für die Motorlautstärke der Autos funktioniert weiterhin.",
    "Alza o abbassa il volume del motore dell'auto. La barra del volume del motore delle auto funziona ancora.",
    "Sube o baja el volumen del motor del coche. La barra del volumen del motor de los coches sigue funcionando.",
    "Podgłaśnia lub ścisza silnik samochodu. Suwak głośności silnika samochodów nadal działa.",
    "Делает двигатель машины громче или тише. Ползунок громкости двигателя машин по-прежнему работает.",
    "Aumenta ou diminui o volume do motor do carro. A barra de volume do motor dos carros continua funcionando.",
    "車のエンジン音の音量を上げ下げします。ゲームの車のエンジン音量バーもそのまま使えます。",
    "자동차 엔진 소리를 키우거나 줄입니다. 게임의 자동차 엔진 음량 막대도 그대로 쓸 수 있습니다.",
    "调高或调低汽车引擎的音量。游戏自身的汽车引擎音量条仍然有效。",
    "調高或調低汽車引擎的音量。遊戲本身的汽車引擎音量條仍然有效。",
};

const char* const kPersecucion[blur::kMenuLanguages] = {
    "Police Chase Music",
    "Musique de poursuite",
    "Verfolgungsmusik",
    "Musica degli inseguimenti",
    "Música de persecución",
    "Muzyka pościgu",
    "Музыка погони",
    "Música de perseguição",
    "追跡中の音楽",
    "추격 음악",
    "警方追逐音乐",
    "警方追逐音樂",
};
const char* const kAyudaPersecucionSi[blur::kMenuLanguages] = {
    "When the police chase you, your songs stop and the chase music plays.",
    "Quand la police vous poursuit, vos chansons s'arrêtent et la musique de poursuite démarre.",
    "Wenn die Polizei dich verfolgt, stoppen deine Songs und die Verfolgungsmusik läuft.",
    "Quando la polizia ti insegue, le tue canzoni si fermano e parte la musica degli inseguimenti.",
    "Cuando te persigue la policía, tus canciones se paran y suena la música de persecución.",
    "Gdy ściga cię policja, twoje utwory milkną i gra muzyka pościgu.",
    "Когда за вами гонится полиция, ваши песни останавливаются и звучит музыка погони.",
    "Quando a polícia persegue você, suas músicas param e toca a música de perseguição.",
    "警察に追われると、曲が止まり追跡中の音楽が流れます。",
    "경찰에게 쫓기면 노래가 멈추고 추격 음악이 나옵니다.",
    "被警察追逐时，您的歌曲会停止，改为播放追逐音乐。",
    "被警察追逐時，您的歌曲會停止，改為播放追逐音樂。",
};
const char* const kAyudaPersecucionNo[blur::kMenuLanguages] = {
    "When the police chase you, your songs keep playing. Sirens and police radio are still heard.",
    "Quand la police vous poursuit, vos chansons continuent. Les sirènes et la radio de la police restent audibles.",
    "Wenn die Polizei dich verfolgt, laufen deine Songs weiter. Sirenen und Polizeifunk bleiben hörbar.",
    "Quando la polizia ti insegue, le tue canzoni continuano. Sirene e radio della polizia si sentono ancora.",
    "Cuando te persigue la policía, tus canciones siguen sonando. Las sirenas y la radio se oyen igual.",
    "Gdy ściga cię policja, twoje utwory grają dalej. Syreny i radio policji nadal słychać.",
    "Когда за вами гонится полиция, ваши песни продолжают играть. Сирены и рация слышны как обычно.",
    "Quando a polícia persegue você, suas músicas continuam. As sirenes e o rádio ainda são ouvidos.",
    "警察に追われても、曲はそのまま流れます。サイレンと警察無線は聞こえます。",
    "경찰에게 쫓겨도 노래가 계속 나옵니다. 사이렌과 경찰 무전은 그대로 들립니다.",
    "被警察追逐时，您的歌曲继续播放。警笛和警用电台照常可以听到。",
    "被警察追逐時，您的歌曲繼續播放。警笛和警用電台照常可以聽到。",
};

// The Music tab.
std::string FilasMusica(std::vector<Fila>& filas, int idioma) {
  const int i = idioma >= 0 && idioma < blur::kMenuLanguages ? idioma : 0;
  Fila c;
  c.label = kCanciones[i];
  c.key = "nfsmw_musica_modo";
  c.help = kAyudaCanciones[i];
  c.always_in_file = false;
  c.choices = {{kAmbas[i], "mezclar", "\"mezclar\""},
               {kMias[i], "propias", "\"propias\""},
               {kDelJuego[i], "juego", "\"juego\""}};
  filas.push_back(std::move(c));
  Fila z;
  z.label = kAzar[i];
  z.key = "nfsmw_musica_azar";
  z.help = kAyudaAzarNo[i];
  z.choice_help = {kAyudaAzarSi[i], kAyudaAzarNo[i]};
  z.always_in_file = false;
  z.choices = {{blur::GameMenuText(blur::C_ON), "true", "true"}, {blur::GameMenuText(blur::C_OFF), "false", "false"}};
  z.default_choice = 1;  // by file name, as before
  filas.push_back(std::move(z));
  Fila v;
  v.label = kVolumen[i];
  v.key = "nfsmw_musica_ganancia_db";
  v.help = kAyudaVolumen[i];
  v.always_in_file = false;
  v.no_wrap = true;
  for (int k = -20; k <= 20; ++k) {  // from -10 to +10 dB, in steps of 0.5 (the cvar's range)
    char valor[16], texto[24];
    std::snprintf(valor, sizeof(valor), "%.1f", k * 0.5);
    std::snprintf(texto, sizeof(texto), k ? "%+.1f dB" : "%.1f dB", k * 0.5);
    v.choices.push_back({texto, valor, valor});
  }
  v.default_choice = 20;  // 0 dB, the cvar's default
  filas.push_back(std::move(v));
  Fila m;
  m.label = kVolumenMotor[i];
  m.key = "nfsmw_audio_motor_ganancia_db";
  m.help = kAyudaVolumenMotor[i];
  m.always_in_file = false;
  m.no_wrap = true;
  for (int k = -20; k <= 20; ++k) {  // -10 to +10 dB in 0.5 steps (the cvar's range)
    char valor[16], texto[24];
    std::snprintf(valor, sizeof(valor), "%.1f", k * 0.5);
    std::snprintf(texto, sizeof(texto), k ? "%+.1f dB" : "%.1f dB", k * 0.5);
    m.choices.push_back({texto, valor, valor});
  }
  m.default_choice = 20;  // 0 dB, as the game
  filas.push_back(std::move(m));
  Fila p;
  p.label = kPersecucion[i];
  p.key = "nfsmw_musica_persecucion";
  p.help = kAyudaPersecucionSi[i];
  p.choice_help = {kAyudaPersecucionSi[i], kAyudaPersecucionNo[i]};  // the help says what the current value does
  p.always_in_file = false;
  p.choices = {{blur::GameMenuText(blur::C_ON), "true", "true"}, {blur::GameMenuText(blur::C_OFF), "false", "false"}};
  p.default_choice = 0;
  filas.push_back(std::move(p));
  filas.push_back(vincular::FilaDelMenu(i));
  return kMusica[i];
}

void AjustarFilas(std::vector<Fila>& filas, int idioma, const std::string&) {
  const int i = idioma >= 0 && idioma < blur::kMenuLanguages ? idioma : 0;
  std::erase_if(filas, [](const Fila& f) { return f.key == "frame_cap"; });
  size_t tras_idioma = 0;
  for (size_t n = 0; n < filas.size(); ++n) {
    Fila& f = filas[n];
    if (f.key == "language") {
      f.help = kAyudaIdioma[i];
      tras_idioma = n + 1;
    } else if (f.key == "input_rumble") {
      f.key = "input_vibracion";
      f.default_choice = 1;  // off, like its cvar
      f.always_in_file = true;
    } else if (f.key == "renut_lsfg_mode") {
      std::erase_if(f.choices, [](const blur::GameMenuDialog::Choice& c) { return c.raw == "2" || c.raw == "3"; });
      f.default_choice = int(f.choices.size()) - 1;  // Off
      f.help = kAyudaLsfg[i];
    } else if (f.key.rfind("msaa_level", 0) == 0) {
      f.help = kAyudaMsaa[i];
    }
  }
  if (rex::cvar::GetFlagInfo("nfsmw_limite_fps")) {
    Fila f;
    f.label = blur::GameMenuText(blur::T_FRAMERATE);
    f.key = "nfsmw_limite_fps";
    f.help = kAyudaLimite[i];
    f.restart = true;
    f.choices = {{"30 fps", "30", "\"30\""}, {"60 fps", "60", "\"60\""}};
    f.default_choice = 0;
    filas.insert(filas.begin() + long(tras_idioma), std::move(f));
  }
  PonerFilasStick(filas, i);
}

}  // namespace

void Preparar() {
  // These texts' characters go in the menu's font (that of Japanese, Korean and Chinese only has those it uses).
  std::string textos;
  for (int i = 0; i < blur::kMenuLanguages; ++i) {
    textos += kAyudaIdioma[i];
    textos += kAyudaLimite[i];
    textos += kAyudaMsaa[i];
    textos += kAyudaLsfg[i];
    for (const auto& t : {kMusica, kCanciones, kAmbas, kMias, kDelJuego, kAyudaCanciones, kAzar, kAyudaAzarSi, kAyudaAzarNo, kVolumen, kAyudaVolumen, kVolumenMotor, kAyudaVolumenMotor, kPersecucion, kAyudaPersecucionSi, kAyudaPersecucionNo, kStick, kAlta, kPersonal, kAyudaStickOriginal, kAyudaStickAlta, kAyudaStickPersonal, kZona, kAnti, kExterior, kCurva, kAyudaZona, kAyudaAnti, kAyudaExterior, kAyudaCurva, kImagen, kDesenfoque, kAyudaDesenfoque, kFiltro, kAyudaFiltro, kOriginal, kSuave, kCielo, kNatural, kAyudaCielo}) textos += t[i];
  }
  textos += copias::TextosDelMenu();
  textos += actualizacion::Textos();
  textos += vincular::Textos();
  blur::SetGameMenuExtraText(textos);
  blur::SetGameMenuRows(AjustarFilas);
  blur::SetGameMenuPictureRows(FilasImagen);
  blur::SetGameMenuMusicRows(FilasMusica, nfsmw::musica_propia::PedirRefresco);
}

}  // namespace nfsmw::menu_base

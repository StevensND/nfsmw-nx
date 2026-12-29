// Port 2060 (CMAA2, 2026-12-28): its sentence after the help of the two anti-aliasing rows, in the menu's twelve languages
// (game_menu_text.h's rows). The key: renut_cmaa2 (renut_engine/gpu/render/cmaa2.cpp; only the Switch's renderer has it).
#pragma once

#include "game_menu_text.h"

namespace blur {

inline const char* const kCmaa2Text[kMenuLanguages] = {
    " CMAA2: smooths only clear edges, so textures and small text stay sharp.",
    " CMAA2 : ne lisse que les contours nets ; les textures et les petits textes restent fins.",
    " CMAA2: glättet nur klare Kanten; Texturen und kleine Schrift bleiben scharf.",
    " CMAA2: leviga solo i contorni netti; texture e testi piccoli restano nitidi.",
    " CMAA2: suaviza solo los bordes claros; las texturas y los textos pequeños siguen nítidos.",
    " CMAA2: wygładza tylko wyraźne krawędzie; tekstury i drobny tekst pozostają ostre.",
    " CMAA2: сглаживает только чёткие края; текстуры и мелкий текст остаются резкими.",
    " CMAA2: suaviza só as bordas nítidas; texturas e textos pequenos continuam nítidos.",
    " CMAA2：はっきりした輪郭だけを滑らかにし、テクスチャや小さな文字は鮮明なままです。",
    " CMAA2: 뚜렷한 가장자리만 부드럽게 하고 텍스처와 작은 글자는 선명하게 둡니다.",
    " CMAA2：只平滑清晰的边缘，纹理和小字保持清晰。",
    " CMAA2：只平滑清晰的邊緣，紋理和小字保持清晰。",
};

}  // namespace blur

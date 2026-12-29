// Port 2092 (2026-12-29): whether the generated code of this build marks its pages so closely that a store reaches at most 256 bytes past a marked page.
//
// A store marks the page of its first byte, and one mark can stand for a group of stores up to 4 KB long. tools/card_spill.py and tools/card_pages.py give
// the long ones a second mark; card_pages.py then writes app/generated/card_reach.h, and tools/post_codegen.py takes it away again when a place stayed open
// or when another module of the game has none. Renut's checks that read only the head of a page behind a written one (tt_texture_page_heads,
// tt_copy_page_heads) ask for it: the compile option RENUT_RESET_GUARD alone says what was wanted, not what the tree holds (one made before those steps,
// or with RENUT_RESET_GUARD=0 / RENUT_CARD_ORDER=0). Without it they read the whole page, as before.
#pragma once

#if defined(RENUT_RESET_GUARD) && __has_include("generated/card_reach.h")
#include "generated/card_reach.h"
#endif
#if defined(REX_CARD_REACH) && REX_CARD_REACH <= 256
#define RENUT_CARD_REACH_256 1
#endif

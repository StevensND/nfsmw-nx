// banjo-nx (2026-10-22): what each shard of the bulk copies (banjo_hot_shard_<k>.cpp) includes before its copies,
// as banjo_hot_guest.cpp does for the hand-picked list: the generated code's macros (a copy is generated statements),
// the hook machinery (banjo_hot_guest.h) and the hand-written natives a copy asks first (hot/hand.txt).
// The method is bejeweled3-nx's (bulk localization, its docs/optimising-functions.md).
#pragma once

// Game-code idea 267 (rex/ppc/fixed_ctx.h): the files of the copies are game code: REX_EXTERN declares plain functions, x27 is the registers'.
#define REX_GUEST_TU 1
#include "renut_pch.h"

#include "cpu/banjo_hot_guest.h"
#if defined(RENUT_HOT_NATIVES_O3)  // (2026-12-16) the hand-written natives at -O3 whatever the hot units' options (CMake RENUT_HOT_NATIVES_O3)
#pragma GCC push_options
#pragma GCC optimize("O3", "tree-pre")
#endif
#include "cpu/hot/banjo_hand_natives.h"
#if defined(RENUT_HOT_NATIVES_O3)
#pragma GCC pop_options
#endif
// sasrt-nx (2026-11-11, port 74; its idea 39): store-card runs in the bulk copies (tools/localize_native.py,
// CARD_RUNS). A copy's function keeps the page of its run of stores (rex_card_run; 0xFFFFF: none pending) and marks a
// page's card when the run moves to another page; REX_CARD_FLUSH marks the pending one (before calls, fences and
// returns, and at the end) and clears it. A compare-and-swap marks the pending page and its own at once. With nothing
// pending a flush compiles to nothing (sasrt-nx's batch 2 audit, finding 1: a function that stores nothing marks
// nothing). Only for copies written with the runs (hot/banjo_hot_options.h: finding 2). The hand-written natives above
// keep marking at each store (their REX_CARD was expanded before this point).
#if __has_include("hot/banjo_hot_options.h")
#include "hot/banjo_hot_options.h"
#endif
#include "cpu/banjo_hot_card_runs.h"

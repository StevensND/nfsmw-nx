/**
 * @file    gpu/backend/held_push.h
 * @brief   Port 1871 (2026-12-28; renut_direct): what a held plain draw needs of the renderer's turn and of the list of held draws, for the one
 *          function that writes its record (queued.cpp QueuePlainHeld). Both belong to render_thread.cpp, whose HoldPlain does the same by a call.
 */
#pragma once

#include <algorithm>
#include <cstdint>

#include "renut_engine/gpu/backend/direct_batch.h"
#include "renut_engine/gpu/backend/direct_turn.h"
#include "renut_engine/gpu/backend/load_word.h"
#include "renut_engine/gpu/backend/push_look.h"

namespace renut::gpu::render_thread {

#if defined(__SWITCH__)  // (reached without the GOT)
#define RENUT_HELD_HERE [[gnu::visibility("hidden")]]
#else
#define RENUT_HELD_HERE
#endif
RENUT_HELD_HERE extern direct::TurnWords g_turn_words;  // the turn's line (its word is beside the drawing side's lock: direct_turn.h Door)
RENUT_HELD_HERE extern direct::HeldDraws g_held;        // port 1823, the turn's holder's
#undef RENUT_HELD_HERE

// A delta's lines as a run or a held draw keeps them (255 at most; pgr4-nx, A/B 584).
[[gnu::always_inline]] inline uint8_t RunLines(uint32_t bytes) {
  const uint64_t lines = (uint64_t(bytes) + 63u) / 64u;
  return uint8_t(lines < 255u ? lines : 255u);
}
// By whoever has the turn: a draw may go straight into the list: nothing is held back (HoldPlain's look), nothing is left before it (HoldShort's).
[[gnu::always_inline]] inline bool HeldMayFollow(const PushLook &look) { return NothingHeldBack(look) && LoadWord(g_turn_words.count) == 0; }
// Into the list. True: the row is full now, so RunFullRow is next.
// (port 1873: no image, and that is all the list wants to know of its length: AskHeld. Port 1875: 'most' is this row's: g_push_look.hold, set as the row
// before was run, or less: RowHasMuch)
[[nodiscard, gnu::always_inline]] inline bool PutHeld(const void *prefetch1, void (*fn)(void *), void *arg) {
  return g_held.Put(g_turn_words.spent.held, {fn, arg, prefetch1, 0}, g_turn_words.spent.most);
}
// Port 1875: by whoever has the turn: this row's records take more of the draw stream than 64 KB already (its writer looks for room again: DrawStreamOf
// kStep). With kMuch draws it is full now: a game whose draws bring kilobytes of constants each would write and read a long row out of memory.
// (HoldPlain's and HoldDraw's own draws, clears and resolves go by g_push_look.hold alone: their writers do not have the turn yet.)
[[gnu::always_inline]] inline void RowHasMuch() { g_turn_words.spent.most = std::min(g_turn_words.spent.most, direct::HeldDraws::kMuch); }
// Runs it, and what was left meanwhile, and gives the turn back ('me' has it, for a short hold).
void RunFullRow(direct::Key me);

}  // namespace renut::gpu::render_thread

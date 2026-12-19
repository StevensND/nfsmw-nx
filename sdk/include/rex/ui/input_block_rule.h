/**
 * @file    rex/ui/input_block_rule.h
 * @brief   Port 524 (lp3-nx, 2026-11-25): whether a menu's block of the game's controllers holds (imgui_dialog.cpp
 *          GameInputBlocked), apart so tools/tests/input_block_rule_test.cpp can check it.
 *
 * Blocked, the block holds while the menu was drawn (or opened) within 'limit_ms'; with no limit (0 or less), or before
 * any menu has reported a draw (a port's own menu that does not call NoteGameInputBlockDrawn), it holds as before. A
 * clock that went back (drawn after now) holds too.
 */
#pragma once

#include <cstdint>

namespace rex::ui {

inline bool GameInputBlockHolds(bool blocked, bool draws_reported, int64_t now_ms, int64_t drawn_ms,
                                int64_t limit_ms) {
  if (!blocked)
    return false;
  if (limit_ms <= 0 || !draws_reported || now_ms <= drawn_ms)
    return true;
  return now_ms - drawn_ms <= limit_ms;
}

}  // namespace rex::ui

// Port 934 (mua2-nx d16a208d, 2026-12-08): input_menu_combo_also, a
// second set of Switch buttons that opens the game menu too. While the whole set is held its buttons do not reach the game, and one of
// them pressed alone is held back for a few ms in case the rest follows (+ is a game's pause: pressed a frame before -, it paused the game
// as the menu opened). The state machine lives here so a host test runs it.
#pragma once

#include <cstdint>

namespace rex::input::switchpad {

struct ComboAlso {
  // 0: none of the set held; 1: part held, held back; 2: part held, the wait is over (it reaches the game); 3: the whole set was held
  // (none reaches the game until all of its buttons are up).
  uint8_t mode = 0;
  int64_t since_ms = 0;
};

// The buttons the game gets: 'held' without the set's buttons while they are held back. 'also' = 0 (key empty) or a set of fewer than two
// buttons changes nothing. wait_ms <= 0: a button pressed alone reaches the game at once.
inline uint64_t ApplyComboAlso(ComboAlso& state, uint64_t held, uint64_t also, int64_t now_ms, int32_t wait_ms) {
  if (also == 0 || (also & (also - 1)) == 0) {
    state.mode = 0;
    return held;
  }
  const uint64_t part = held & also;
  if (part == 0) {
    state.mode = 0;
  } else if (part == also) {
    state.mode = 3;
  } else if (state.mode == 0) {
    state.mode = wait_ms > 0 ? 1 : 2;
    state.since_ms = now_ms;
  } else if (state.mode == 1 && now_ms - state.since_ms >= wait_ms) {
    state.mode = 2;
  }
  return (state.mode == 1 || state.mode == 3) ? (held & ~also) : held;
}

}  // namespace rex::input::switchpad

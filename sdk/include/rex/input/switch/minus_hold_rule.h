// Port 1124 (smwos-nx, 2026-12-26): input_minus_hold_ms, the minus button held alone opens the game menu at a row of the port's choice.
// Until it is known whether a press is the hold, the game does not get it; a short press reaches the game when it is let go, for
// kMinusTapMs, long enough for a game that reads its pad once a frame. Pressed with another button (or another pressed meanwhile) it is
// the game's at once. The state machine lives here so a host test runs it.
#pragma once

#include <cstdint>

namespace rex::input::switchpad {

constexpr int64_t kMinusTapMs = 120;

struct MinusHold {
  // 0: up; 1: held alone, not known yet; 2: the menu's until it is let go; 3: the game's until it is let go.
  uint8_t mode = 0;
  int64_t since_ms = 0;
  int64_t tap_until_ms = 0;
};

// The buttons the game gets. 'others': every button but minus (not the sticks' directions). blocked: a menu has the pad. *open: set on
// the one call at which the hold is complete. hold_ms <= 0: nothing changes.
inline uint64_t ApplyMinusHold(MinusHold& state, uint64_t held, uint64_t minus, uint64_t others, int64_t now_ms, int32_t hold_ms,
                               bool blocked, bool* open) {
  *open = false;
  if (hold_ms <= 0) {
    state = {};
    return held;
  }
  if (!(held & minus)) {
    if (state.mode == 1 && !blocked)
      state.tap_until_ms = now_ms + kMinusTapMs;
    state.mode = 0;
    return now_ms < state.tap_until_ms && !blocked ? held | minus : held;
  }
  if (state.mode == 0) {
    state.mode = 1;
    state.since_ms = now_ms;
    state.tap_until_ms = 0;
  }
  if (state.mode == 1) {
    if (blocked) {
      state.mode = 2;
    } else if (held & others) {
      state.mode = 3;
    } else if (now_ms - state.since_ms >= hold_ms) {
      state.mode = 2;
      *open = true;
    }
  }
  return state.mode == 3 ? held : held & ~minus;
}

}  // namespace rex::input::switchpad

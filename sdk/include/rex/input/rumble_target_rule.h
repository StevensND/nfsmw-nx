// Port 1022 (smwos-nx; gracemeria-nx, 2026-12-26): which of a player's controllers rumble, and how strongly.
// Test: tools/tests/rumble_target_rule_test.cpp.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rex::input {

// With several real controllers on one player (input_single_player: a Pro Controller in the hands, the Joy-Cons on the
// console) only the one in hand rumbles: a console's player has one pad. `hand_known`: one of them gave input already.
constexpr bool PadRumbles(bool active_only, size_t real_pads, bool hand_known, bool in_hand) {
  return !active_only || real_pads < 2 || !hand_known || in_hand;
}

// A motor's value at a strength in percent; 100: exactly the game's value.
constexpr uint16_t ScaleMotor(uint16_t value, int32_t percent) {
  if (percent >= 100) return value;
  return uint16_t(uint32_t(value) * uint32_t(std::max(percent, 0)) / 100u);
}

}  // namespace rex::input

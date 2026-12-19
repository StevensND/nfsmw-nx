/**
 * @file    rex/input/right_stick_throttle_rule.h
 * @brief   Port 540 (pgr3-nx, its 2026-12-03 hand-off; hardened): the right stick pushed right as the right trigger
 *          (input_right_stick_throttle), apart from the Switch driver so tools/tests/right_stick_throttle_test.cpp can
 *          check it.
 */
#pragma once

#include <algorithm>
#include <cstdint>

namespace rex::input {

constexpr int32_t kThrottleDeadZone = 32767 * 6 / 100;  // 1966: the 6 % at the centre

// The trigger value (0..255) of a right stick's x (-32768..32767): 0 up to the dead zone, then linear to 255 at the
// stick's end. Left of the centre and out-of-range values give 0 and 255.
constexpr uint8_t ThrottleFromStickX(int32_t x) {
  const int32_t c = std::min<int32_t>(x, 32767);
  const int32_t t = c > kThrottleDeadZone ? (c - kThrottleDeadZone) * 255 / (32767 - kThrottleDeadZone) : 0;
  return static_cast<uint8_t>(std::clamp<int32_t>(t, 0, 255));
}

// The pad's right trigger: the larger of what ZR (or the game's own mapping) gave and the stick's.
constexpr uint8_t ThrottleTrigger(uint8_t current, int32_t stick_x) {
  return std::max<uint8_t>(current, ThrottleFromStickX(stick_x));
}

}  // namespace rex::input

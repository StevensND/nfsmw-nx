// Port 1020 (torchlight-nx, 2026-12-26): XInputGetKeystroke's auto-repeat belongs to a button that is still held. A game that
// did not ask for a while (a loading screen, a movie, a screen that reads only XInputGetState) got KEYDOWN | REPEAT first for
// a button let go meanwhile, and its KEYUP only with the next call: a menu confirmed itself, a cutscene was skipped.
// Test: tools/tests/keystroke_repeat_rule_test.cpp.
#pragma once

#include <cstdint>

namespace rex::input {

// `held`: the buttons down now, a bit each; `index`: the bit of the button that repeats.
constexpr bool RepeatButtonHeld(uint64_t held, uint32_t index) { return index < 64 && ((held >> index) & 1) != 0; }

}  // namespace rex::input

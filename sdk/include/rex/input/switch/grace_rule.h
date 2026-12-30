// Port 1023 (spongebob-nx, kanelynch-nx, 2026-12-26): what the game gets from a pad HID reports absent, before it is told the
// pad is gone (input_switch_disconnect_grace_ms, port 52). Its last state for a moment, so a Bluetooth hiccup is not felt, then
// a pad nobody touches: a stick held at the moment the pad went away kept the player walking for the whole second.
// Test: tools/tests/grace_rule_test.cpp.
#pragma once

#include <cstdint>

namespace rex::input::switchpad {

enum class Absent { kLastState, kNeutral, kGone };

// `other_pad`: another controller connected since (the player moved to it).
constexpr Absent AbsentPad(int64_t absent_ms, int64_t grace_ms, int64_t hold_ms, bool other_pad) {
  if (grace_ms <= 0 || absent_ms >= grace_ms || other_pad) return Absent::kGone;
  return absent_ms < hold_ms ? Absent::kLastState : Absent::kNeutral;
}

}  // namespace rex::input::switchpad

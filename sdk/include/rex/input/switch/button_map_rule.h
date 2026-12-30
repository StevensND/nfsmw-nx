// Port 1471 (host code round, 2026-12-27): which XInput buttons the held Switch buttons press, for the Switch driver's Poll. The player's
// map says for each XInput button which Switch buttons press it (any of them is enough); Poll asked it the other way round for all
// sixteen and both triggers at every read. Turned round once, when the map is built, a read looks only at the buttons that are down.
// Header only: tools/tests/button_map_rule_test.cpp holds it against the sixteen questions.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace rex::input::switchpad {

// HID's pseudo-buttons for the two sticks' directions (bits 16 to 23): no name of input_p1_* or input_menu_combo stands for one.
constexpr uint64_t kStickDirections = 0xFF0000;

// More than one button down (the sticks' directions are none). Every menu shortcut and every menu combo is two buttons or more, so with
// one or none held no combination can be complete.
constexpr bool SeveralHeld(uint64_t held) {
  held &= ~kStickDirections;
  return (held & (held - 1)) != 0;
}

// The game menu's buttons kept from the game (input_menu_combo): all of them while the whole combo is held (`whole_hidden`), and the others
// while its shoulders and triggers (`first`: two or more of them) are all held.
constexpr uint64_t WithoutCombo(uint64_t held, uint64_t combo, uint64_t first, bool whole_hidden) {
  if (whole_hidden && combo != 0 && (held & combo) == combo) held &= ~combo;
  if ((first & (first - 1)) != 0 && (held & first) == first) held &= ~(combo & ~first);
  return held;
}

struct ButtonMap {
  static constexpr uint32_t kLeftTrigger = 1u << 16;
  static constexpr uint32_t kRightTrigger = 1u << 17;

  uint64_t used = 0;                // the Switch buttons that press something
  std::array<uint32_t, 64> gives{};  // per Switch button (its bit): the XInput buttons it presses, kLeftTrigger, kRightTrigger
  uint64_t named = 0;               // port 1312: the buttons the player's own entries name (sideways_joycon.h: SidewaysForMap)

  // Any of `switch_buttons` presses `xinput` from now on.
  constexpr void Add(uint64_t switch_buttons, uint32_t xinput) {
    used |= switch_buttons;
    for (; switch_buttons; switch_buttons &= switch_buttons - 1) gives[size_t(std::countr_zero(switch_buttons))] |= xinput;
  }

  constexpr uint32_t Pressed(uint64_t held) const {
    uint32_t pressed = 0;
    for (held &= used; held; held &= held - 1) pressed |= gives[size_t(std::countr_zero(held))];
    return pressed;
  }
};

}  // namespace rex::input::switchpad

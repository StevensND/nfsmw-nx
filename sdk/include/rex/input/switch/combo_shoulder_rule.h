// Port 1024 (nfsmw-nx, 2026-12-26): the game menu's combo while its shoulders and triggers are held (input_menu_combo). With L
// held and R pressed for the menu, R reached the game first (it changed the camera each time the menu opened).
// Test: tools/tests/combo_shoulder_rule_test.cpp.
#pragma once

#include <bit>
#include <cstdint>

namespace rex::input::switchpad {

struct ComboShoulders {
  uint64_t given = 0;   // the combo's shoulders the game had at the last poll
  uint64_t hidden = 0;  // kept from the game until let go
};

// `first`: the combo's shoulders and triggers. The one that completes them (two or more) is kept from the game until it is
// let go; one the game already has stays. Returns what of `held` reaches the game.
constexpr uint64_t HideLastShoulder(ComboShoulders& state, uint64_t held, uint64_t first) {
  state.hidden &= held;
  if (std::popcount(first) >= 2 && (held & first) == first) state.hidden |= first & ~state.given;
  held &= ~state.hidden;
  state.given = held & first;
  return held;
}

}  // namespace rex::input::switchpad

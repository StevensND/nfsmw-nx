// Port 806 (tekken6-nx 24031519, 2026-12-12, input_handheld_player_one): the player number of a Switch pad slot (0: the
// console's own Joy-Cons, 1-4: wireless No1-No4).
//   default:        the handheld and No1 are both player 1 (0), No2 is 1, No3 is 2, No4 is 3;
//   handheld first: handheld 0, No1 1, No2 2, No3 3, and No4 has no player number (a game has four users).
#pragma once

#include <cstddef>
#include <cstdint>

namespace rex::input::switchpad {

constexpr uint32_t kNoNumber = 0xFFFFFFFFu;  // rex::input::kNoPlayerNumber (checked in the driver)

constexpr uint32_t PlayerNumberOfSlot(size_t slot, bool handheld_first) {
  const uint32_t n = slot == 0 ? 0u : uint32_t(slot - (handheld_first ? 0 : 1));
  return n < 4 ? n : kNoNumber;
}

}  // namespace rex::input::switchpad

// Ports 1291 and 2079: whether a hand native is on, as constants of the build (app/cmake/natives_fixed.cmake makes the definitions from the game's
// settings file). Any number of natives: those with a key each, then the game's own (own_natives.h). Tested by tools/tests/natives_fixed_test.py.
#pragma once

#if defined(RENUT_NATIVES_FIXED_OFF)

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace banjo::hand {

// One answer a native: `keyed` of them by the words' bits (a word that is not there: all on), the others by their addresses.
template <std::size_t N>
consteval std::array<bool, N> FixedAnswers(std::size_t keyed, std::span<const uint32_t> own) {
  constexpr uint32_t kOff[] = {RENUT_NATIVES_FIXED_OFF};
#if defined(RENUT_NATIVES_OWN_FIXED_ON)
  constexpr bool kOwnOn = RENUT_NATIVES_OWN_FIXED_ON;
  constexpr uint32_t kOwnOff[] = {RENUT_NATIVES_OWN_FIXED_OFF};
#else  // (no keys of the game's own found)
  constexpr bool kOwnOn = true;
  constexpr uint32_t kOwnOff[] = {0u};
#endif
  std::array<bool, N> on{};
  for (std::size_t k = 0; k < N; ++k) {
    if (k < keyed) {
      on[k] = k / 32 >= std::size(kOff) || ((kOff[k / 32] >> (k % 32)) & 1u) == 0;
    } else {
      on[k] = kOwnOn;
      for (const uint32_t address : kOwnOff)
        if (address != 0 && address == own[k - keyed])
          on[k] = false;
    }
  }
  return on;
}

}  // namespace banjo::hand

#endif

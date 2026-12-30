/**
 * @file    sdk/src/core/library_calls_rule.h
 * @brief   Port 1489 (host code round, 2026-12-27): the arithmetic of library_calls_switch.cpp. Pure; tools/tests/library_calls_test.cpp.
 */
#pragma once

#include <cstdint>

namespace rex::library {

/// Nanoseconds of a count of the 19.2 MHz clock: ticks * 625 / 12 rounded down, by one multiplication. kNsPerTick is 625 / 12 * 2^58 rounded
/// up; what that adds stays below the 1/12 that lies between a result and the next whole one for 2^54 ticks, 29 years.
inline constexpr uint64_t kNsPerTick = uint64_t(((__extension__ static_cast<unsigned __int128>(625) << 58) + 11) / 12);
constexpr uint64_t NsOfTicks(uint64_t ticks, uint64_t per_tick = kNsPerTick) {
  return uint64_t((__extension__ static_cast<unsigned __int128>(ticks << 6) * per_tick) >> 64);
}

}  // namespace rex::library

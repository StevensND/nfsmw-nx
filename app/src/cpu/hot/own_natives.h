// A game's own hand natives, behind the base's (banjo_hand_natives.h's enum: ids kBaseNatives and up). Port 2079 (2026-12-29); the pattern is
// pgr3-nx's and tabletennis-nx's. The base has none. A game names each one's guest address here, in the order of its ids:
//   inline constexpr uint32_t kGameAddress[] = {0x824386F0, 0x8256AA58};
//   inline constexpr std::span<const uint32_t> kOwnAddresses = kGameAddress;
// and in banjo_hot_guest.cpp defines two keys, <game>_hand_natives (a BOOL: all of them) and <game>_hand_off (a STRING: the addresses, eight digits
// each, turned off alone), which its Own() reads for these ids. The Switch build then has both as constants (RENUT_NATIVES_FIXED,
// app/cmake/natives_fixed.cmake finds the keys by their names), as it has the base's.
#pragma once

#include <cstdint>
#include <span>

namespace banjo::hand {
inline constexpr std::span<const uint32_t> kOwnAddresses{};
}  // namespace banjo::hand

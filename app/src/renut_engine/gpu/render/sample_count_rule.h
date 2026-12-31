// Port 1974 (2026-12-28): how many samples a pixel of a host target has, and
// where eight of them stand among the console's two or four. No game had eight: a game's targets of two or four samples get
// eight, and its single-sampled ones stay so.
#pragma once

#include <cstdint>

namespace renut::gpu {

// The samples of a target the game makes with 'guest' (1, 2 or 4), at the player's level 'most' (1, 2, 4 or 8).
constexpr uint32_t TargetSamples(uint32_t guest, uint32_t most) {
  return guest <= 1 ? 1u : most >= 8 ? 8u : guest < most ? guest : most;
}

// The level's place in a target's key (2 bits): a multisampled target of another level is another target.
constexpr uint32_t MsaaKeyBits(uint32_t level) { return level >= 8 ? 3u : level >= 4 ? 2u : level >= 2 ? 1u : 0u; }
// Port 1980: whether a target's key (TargetKey: the game's samples at bit 26, these bits at 56) is of the level with the bits `level`; a target
// without MSAA is of every level.
constexpr bool KeyOfLevel(uint64_t key, uint64_t level) { return (key >> 26 & 3) == 0 || key >> 56 == level; }

// The standard positions of eight samples, in sixteenths of a pixel (libdeko3d's 8x table and Vulkan's and D3D's standard
// one): (9,5) (7,11) (13,9) (5,3) (3,13) (1,7) (11,15) (15,1). Each quarter of the pixel holds two of them, each half four.
constexpr uint8_t kSample8X[8] = {9, 7, 13, 5, 3, 1, 11, 15};
constexpr uint8_t kSample8Y[8] = {5, 11, 9, 3, 13, 7, 15, 1};

// Which of the console's samples the host's sample i of eight stands for: guest 4 (2 x 2: bit 0 across, bit 1 down) or 2 (one
// above the other). shaders/host/edram_inherit.hlsli has the same as a table of nibbles (kQuarterOf8).
constexpr uint32_t GuestSampleOf8(uint32_t i, uint32_t guest) {
  const uint32_t x = kSample8X[i & 7] >= 8, y = kSample8Y[i & 7] >= 8;
  return guest >= 4 ? x | y << 1 : guest == 2 ? y : 0u;
}
constexpr uint32_t QuarterTable() {
  uint32_t t = 0;
  for (uint32_t i = 0; i < 8; ++i)
    t |= GuestSampleOf8(i, 4) << (4 * i);
  return t;
}
static_assert(QuarterTable() == 0x13020321u);

// The console's sample mask (bit i: its sample i) for eight host samples: each follows the sample it stands for.
constexpr uint32_t SampleMaskOf8(uint32_t mask, uint32_t guest) {
  uint32_t out = 0;
  for (uint32_t i = 0; i < 8; ++i)
    out |= ((mask >> GuestSampleOf8(i, guest)) & 1u) << i;
  return out;
}

}  // namespace renut::gpu

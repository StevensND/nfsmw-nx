/**
 * @file    gpu/render/sampler_key_rule.h
 * @brief   Port 1438 (host code round, 2026-12-27): everything a sampler is made from, in one 64-bit word: SamplerSlotLocked's
 *          memo compares this. The memo compared the four fetch words whole, so that each texture had an entry of its own (the
 *          mip address is in one of them). Tested by tools/tests/sampler_key_rule_test.cpp.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// Fetch constant words 0 (clamps, bits 10-18), 3 (filters and anisotropy, bits 19-27), 4 (mip levels and LOD bias, bits 2-21) and
// 5 (border colour, bits 0-1), whose bits do not meet, the scale code (bits 0-2), whether the format is a 32-bit float one
// (bit 3) and the least anisotropy (bits 54-63: 1023 at most, 16 is the most a setting asks for). Never 0 (bit 4).
constexpr uint64_t SamplerKey(uint32_t word0, uint32_t word3, uint32_t word4, uint32_t word5, uint32_t scale_code, bool float32,
                              uint32_t min_anisotropy) {
  const uint32_t low = (word0 & 0x0007FC00u) | (word3 & 0x0FF80000u) | (scale_code & 7u) | uint32_t(float32) << 3 | 0x10u;
  const uint32_t high = (word4 & 0x003FFFFCu) | (word5 & 3u) | (min_anisotropy < 1023u ? min_anisotropy : 1023u) << 22;
  return uint64_t(high) << 32 | low;
}

}  // namespace renut::gpu

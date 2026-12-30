/**
 * @file    gpu/render/swizzle_mapping_rule.h
 * @brief   Port 1436 (host code round, 2026-12-27): render/textures.cpp SwizzleMapping without its four switches: which
 *          stored component each fetch swizzle value reads, as a table of eight 4-bit entries worked out once a call.
 *          tools/tests/swizzle_mapping_rule_test.cpp compares it with the old form for every input.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// The entries are plume::RenderSwizzle's values (checked where they are used): ZERO 1, ONE 2, R 3, G 4, B 5, A 6. A fetch
// swizzle value names a component (0-3 XYZW), zero (4) or one (5; 6 and 7 as one).
constexpr uint32_t kSwizzleSources = 0x22216543u;

// 'single', 'two': the format stores one component (read in every place), two (the second in Z and W as well);
// 'swap_red_blue': X and Z are stored exchanged; 'x_source': the stored component that stands for X, or 0.
constexpr uint32_t SwizzleSources(bool single, bool two, bool swap_red_blue, uint32_t x_source) {
  if (single)
    return 0x22213333u;
  uint32_t sources = two ? 0x22214443u : kSwizzleSources;
  if (swap_red_blue)
    sources = two ? 0x22214445u : 0x22216345u;
  if (x_source)
    sources = (sources & ~0xFu) | ((kSwizzleSources >> (4 * (x_source & 7))) & 0xFu);
  return sources;
}
// Shader component 'c' of the fetch swizzle: the RenderSwizzle's value.
constexpr uint32_t SwizzleSourceOf(uint32_t sources, uint32_t swizzle, uint32_t c) {
  return (sources >> (4 * ((swizzle >> (3 * c)) & 7))) & 0xFu;
}

}  // namespace renut::gpu

/**
 * @file    gpu/occlusion_count_rule.h
 * @brief   Port 550 (fnxf_xiii-2, 2026-11-26; hardened): a real occlusion query's count with the renderer's own draws taken
 *          off (port 395's renut_occlusion_real, d3d/hooks/state.cpp). Checked by tools/tests/occlusion_count_rule_test.cpp.
 *
 * The GPU's samples-passed counter runs on: a query's count is its END report less its BEGIN. The renderer's own draws
 * made while a game query is open (port 550's stencil passes, eight full-screen draws) are bracketed by a pair of reports
 * of their own, and their difference taken off: on the console those draws do not exist.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// The game's samples between its BEGIN (a) and END (b) less the renderer's own (own); never below 0 (a counter gone
// back, more own than counted).
constexpr uint64_t OcclusionGameSamples(uint64_t a, uint64_t b, uint64_t own) {
  const uint64_t all = b >= a ? b - a : 0;
  return all >= own ? all - own : 0;
}

// One exclusion's samples (its two reports' difference; 0 when the counter went back).
constexpr uint64_t OcclusionOwnSamples(uint64_t begin, uint64_t end) { return end >= begin ? end - begin : 0; }

}  // namespace renut::gpu

/**
 * @file    gpu/d3d/late_xdk_rule.h
 * @brief   Port 1273 (MPayne3-nx, maafeu, 2026-12-26): what a late XDK's Direct3D (2.0.21076) frees that the older ones do
 *          not know (tools/tests/late_xdk_rule_test.cpp). With the base's constant (d3d.h kLateDestroyTypes) nothing.
 */
#pragma once

#include <cstdint>

namespace renut::gpu::d3d::late {

// D3DResource_Destroy's three more types (2.0.5632's jump table ends at 9), each freed after its fence: 10 an async command
// buffer call, its physical part at +108 and a second header at +132; 11 a perf counter batch, +44; 12 an occlusion query
// batch, +40. The offsets of the words that hold the addresses; 0: none.
struct DestroyWords {
  uint32_t physical = 0;
  uint32_t header = 0;
};
constexpr DestroyWords DestroyWordsOf(uint32_t type, bool late) {
  if (!late)
    return {};
  switch (type) {
    case 10: return {108, 132};
    case 11: return {44, 0};
    case 12: return {40, 0};
    default: return {};
  }
}

}  // namespace renut::gpu::d3d::late

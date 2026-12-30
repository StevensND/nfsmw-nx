/**
 * @file    gpu/render/clear_cover_rule.h
 * @brief   Port 1305 (PES18-NX, JohnJames29, 2026-12-27): how much of a target a clear fills (render/draw.cpp
 *          HandOverBeforeColorClearLocked). Tested by tools/tests/clear_cover_rule_test.cpp.
 */
#pragma once

#include <algorithm>
#include <cstdint>

namespace renut::gpu {

enum class ClearCover {
  Little,  // nothing of it, or under three quarters: copying the rest costs about what copying all of it does
  Most,    // at least three quarters, not all
  Whole,
};

// 'left'..'bottom': the clear's rect in the target's guest pixels, as the game gave it (it may reach past the target).
constexpr ClearCover ClearCoverOf(int32_t left, int32_t top, int32_t right, int32_t bottom, uint32_t width, uint32_t height) {
  if (width == 0 || height == 0 || width > 0x4000 || height > 0x4000) return ClearCover::Little;
  const int64_t w = std::min<int64_t>(right, width) - std::max(left, 0), h = std::min<int64_t>(bottom, height) - std::max(top, 0);
  if (w <= 0 || h <= 0) return ClearCover::Little;
  if (w == int64_t(width) && h == int64_t(height)) return ClearCover::Whole;
  return w * h * 4 >= int64_t(width) * height * 3 ? ClearCover::Most : ClearCover::Little;
}

}  // namespace renut::gpu

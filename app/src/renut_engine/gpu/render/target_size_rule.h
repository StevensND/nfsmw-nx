/**
 * @file    renut_engine/gpu/render/target_size_rule.h
 * @brief   Ports 1070-1071 (smwos-nx, 2026-12-26; reworked): which target's size bounds a clear or a draw.
 *
 * GatherTargetsWords sizes every pass by its first colour target. A game that leaves the 1280x720 scene target bound while it
 * works on a 1024x1024 shadow map had the depth-only clear cut to rows 0-719: the rows below kept the frame before's shadows.
 * On the console neither target cuts the other: only the viewport, the scissor and each target's own memory do.
 * draw.cpp's ClearTargetsLocked and DropSmallerColours ask these; tools/tests/target_size_rule_test.cpp checks them.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// Port 1070: a clear of depth or stencil alone is bounded by the depth target, not by a smaller colour target bound with it.
// D3D's clear flags: bits 0-3 the colour targets, bit 4 depth, bit 5 stencil. A depth target no larger than the colour
// target clears the same pixels either way and is left as it was.
constexpr bool ClearTakesDepthSize(bool key_on, uint32_t flags, uint32_t color_count, bool depth, uint32_t color_w,
                                   uint32_t color_h, uint32_t depth_w, uint32_t depth_h) {
  return key_on && depth && color_count != 0 && (flags & 0xFu) == 0 && (flags & 0x30u) != 0 &&
         (depth_w > color_w || depth_h > color_h);
}

// Whether RB_COLOR_MASK (4 bits a target) writes none of the bound colour targets.
constexpr bool ColoursUnwritten(uint32_t color_mask, uint32_t color_count) {
  const uint32_t bits = color_count >= 4 ? 0xFFFFu : (1u << (4 * color_count)) - 1u;
  return (color_mask & bits) == 0;
}

// Port 1071: a draw that may be drawn with its depth target alone: it writes no colour, and the depth target, of the same
// scale, is larger one way and no smaller the other. (Sizes in the same pixels.)
constexpr bool DepthLargerThanColour(uint32_t color_w, uint32_t color_h, uint32_t depth_w, uint32_t depth_h) {
  return depth_w >= color_w && depth_h >= color_h && (depth_w > color_w || depth_h > color_h);
}

// ... and it is only when its own scissor, worked out against the depth target, reaches past the colour target: every other
// draw keeps the targets (and the pipelines) it had.
constexpr bool ScissorPastColour(int32_t right, int32_t bottom, uint32_t color_w, uint32_t color_h) {
  return right > int32_t(color_w) || bottom > int32_t(color_h);
}

} // namespace renut::gpu

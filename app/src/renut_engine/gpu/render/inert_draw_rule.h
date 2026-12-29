/**
 * @file    gpu/render/inert_draw_rule.h
 * @brief   Port 1304 (PES18-NX, JohnJames29, 2026-12-27): whether a draw's render state lets it write its targets at all
 *          (render/draw.cpp SasrtInertDrawLocked, which leaves such a draw out). Tested by tools/tests/inert_draw_rule_test.cpp.
 *
 * Two things the base's first rule did not know, and PES 2018's crowd pass has both in one draw (a full-screen one that made the
 * renderer copy the pass's image out each frame): the back faces' stencil function (RB_DEPTHCONTROL bits 20-22, ALWAYS as a rule)
 * is no operation, the operations are bits 23-31 and count only with bit 7 (separate back faces); and a draw without a pixel
 * shader has no colour to write, whatever the colour mask says.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// The stencil test on (bit 0) with an operation other than KEEP: front bits 11-19, back 23-31 with bit 7.
constexpr bool StencilOperates(uint32_t depth_control) {
  return (depth_control & 1u) &&
         (((depth_control >> 11) & 0x1FFu) != 0 || ((depth_control & 0x80u) && ((depth_control >> 23) & 0x1FFu) != 0));
}

// The depth tested and written: Z_ENABLE and Z_WRITE_ENABLE.
constexpr bool DepthWrites(uint32_t depth_control) { return (depth_control & 6u) == 6u; }

// No depth, no stencil and no colour written. need_pixel_shader (renut_inert_no_pixel_shader): a draw without one writes no colour.
constexpr bool StateWritesNothing(uint32_t depth_control, uint32_t color_mask, bool has_pixel_shader, bool need_pixel_shader) {
  if (DepthWrites(depth_control) || StencilOperates(depth_control)) return false;
  return (color_mask & 0xFFFFu) == 0 || (need_pixel_shader && !has_pixel_shader);
}

}  // namespace renut::gpu

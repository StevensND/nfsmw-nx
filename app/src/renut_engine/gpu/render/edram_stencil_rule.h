/**
 * @file    gpu/render/edram_stencil_rule.h
 * @brief   Port 550 (fnxf_xiii-2, 2026-11-26; hardened): when a depth target's stencil is taken from the colour drawn over
 *          the same EDRAM (render/draw.cpp EdramStencilFromColourLocked). Checked by tools/tests/edram_stencil_rule_test.cpp.
 *
 * On the 360 a D24S8 word keeps its stencil in its low byte, where a k_8_8_8_8 colour word holds its red: a game that
 * draws a colour target and then sets the same EDRAM as a depth-stencil target reads that red as the stencil (FF XIII-2's
 * brightness histogram: 16 stencil-tested quads counted by occlusion queries). On the host the two are separate images
 * and that stencil was 0. Every EDRAM write is numbered in order (draws and clears); the stencil is taken when the colour
 * over the depth target's EDRAM base was written after the depth target's stencil last was.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// A draw that writes its depth target's stencil: the stencil test on (RB_DEPTHCONTROL bit 0), an operation other than
// KEEP on the front faces (bits 11-19) or, with back faces on (bit 7), on the back (bits 23-31), and a write mask
// (RB_STENCILREFMASK bits 16-23).
constexpr bool DrawWritesStencil(uint32_t depth_control, uint32_t stencil_ref_mask) {
  const bool ops = ((depth_control >> 11) & 0x1FFu) != 0 || ((depth_control & 0x80u) && ((depth_control >> 23) & 0x1FFu) != 0);
  return (depth_control & 1u) && ops && ((stencil_ref_mask >> 16) & 0xFFu) != 0;
}

// A draw the stencil may be taken before: a depth target, the stencil test on, no colour target.
constexpr bool StencilFromColourWanted(bool has_depth, uint32_t depth_control, uint32_t colour_count) {
  return has_depth && (depth_control & 1u) && colour_count == 0;
}

// Due: the colour over the EDRAM was written after the depth target's stencil last was (orders count from 1).
constexpr bool StencilFromColourDue(uint64_t colour_order, uint64_t depth_order) {
  return colour_order != 0 && colour_order > depth_order;
}

// The case taken (the one seen): the colour another target than the depth one, the same guest width, scale and host
// size, single-sampled, 8 bits a channel (R8G8B8A8 or B8G8R8A8), the depth target with 8 stencil bits.
struct StencilFromColourShapes {
  bool other_target, same_width, same_scale, same_host_size, colour_single_sample, colour_rgba8, depth_with_stencil;
};
constexpr bool StencilFromColourFits(const StencilFromColourShapes &s) {
  return s.other_target && s.same_width && s.same_scale && s.same_host_size && s.colour_single_sample &&
         s.colour_rgba8 && s.depth_with_stencil;
}

}  // namespace renut::gpu

/**
 * @file    gpu/render/blend_constant_rule.h
 * @brief   Port 1104 (gracemeria-nx, 2026-12-26): the blend constant a draw gives the host, from its RB_BLENDCONTROL words.
 *          Checked by tools/tests/blend_constant_rule_test.cpp; render/draw.cpp DrawBlendConstant calls it.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// The Xenos has factors for the constant's colour (12, 13) and for its alpha (14, 15). A host without the second pair reads
// the colour for both, so a draw whose colour factors read the alpha alone gets the alpha in rgb; one that reads both
// cannot be right that way. With the pair (deko3d, Vulkan) the constant goes over as it is.
struct BlendConstantUse {
  bool used = false;         // a factor of any render target reads the constant
  bool color_color = false;  // a colour factor reads its colour
  bool color_alpha = false;  // a colour factor reads its alpha
};
inline BlendConstantUse BlendConstantUseOf(const uint32_t *controls, uint32_t count) {
  BlendConstantUse use;
  for (uint32_t i = 0; i < count; ++i) {
    // Colour source at bit 0, colour destination 8, alpha source 16, alpha destination 24.
    for (uint32_t shift = 0; shift < 32; shift += 8) {
      const uint32_t factor = (controls[i] >> shift) & 0x1Fu;
      if (factor < 12 || factor > 15)
        continue;
      use.used = true;
      if (shift < 16)
        (factor >= 14 ? use.color_alpha : use.color_color) = true;
    }
  }
  return use;
}
// Whether rgb gets the alpha, and whether the host cannot do what the draw asks (the colour is used for both).
constexpr bool BlendConstantReplicates(const BlendConstantUse &use, bool separate_alpha) {
  return !separate_alpha && use.color_alpha && !use.color_color;
}
constexpr bool BlendConstantUnmet(const BlendConstantUse &use, bool separate_alpha) {
  return !separate_alpha && use.color_alpha && use.color_color;
}

}  // namespace renut::gpu

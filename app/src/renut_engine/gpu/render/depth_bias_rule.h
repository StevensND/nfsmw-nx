/**
 * @file    renut_engine/gpu/render/depth_bias_rule.h
 * @brief   Port 1073 (nfsmw-nx, from Deko3D-NFSMW; 2026-12-26): the slope term of a draw's polygon offset at a render scale.
 *
 * The GPU's offset is slope factor x the polygon's largest depth change from one pixel to the next + constant. At a render scale
 * of s the host's pixels are 1/s of the guest's, so the same polygon's depth changes 1/s as much a pixel and the bias is that
 * much too small: shadow acne and decals that z-fight at 1080 lines and not at 720. The factor is multiplied by s (Xenia's
 * pipeline cache does the same with its resolution scale). The constant is in the depth format's units and stays.
 *
 * Port 1254 (nfsmw-nx, 2026-12-26; reworked): which of the two faces' words a draw takes, as the SDK's draw_util has it
 * (GetPreferredFacePolygonOffset). The renderer took the front's for either enable bit and for every primitive.
 * tools/tests/depth_bias_rule_test.cpp checks both.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// PA_SU_POLY_OFFSET_*_SCALE is in 1/16 subpixels.
constexpr float DepthBiasSlope(float register_scale, float render_scale) {
  return register_scale * (render_scale * (1.0f / 16.0f));
}

// The render scale used: 1 with the key off, or for a value no render scale has (the bias as before).
constexpr float DepthBiasRenderScale(bool key_on, float render_scale) {
  return key_on && render_scale > 0.0f && render_scale <= 8.0f ? render_scale : 1.0f;
}

// Port 1254: the kinds of primitives the rule tells apart (xenos::PrimitiveType's numbers).
enum class DepthBiasKind : uint8_t { Polygon, LineOrPoint, Rectangle };
constexpr DepthBiasKind DepthBiasKindOf(uint32_t primitive) {
  return (primitive >= 1 && primitive <= 3) || primitive == 12 ? DepthBiasKind::LineOrPoint  // point list, line list and strip, loop
         : primitive == 8                                      ? DepthBiasKind::Rectangle
                                                               : DepthBiasKind::Polygon;
}

struct DepthBiasWords {
  uint32_t scale = 0, offset = 0;
  constexpr bool operator==(const DepthBiasWords &) const = default;
};

// 'mode': PA_SU_SC_MODE_CNTL (cull front bit 0, back bit 1; polygon offset for the front bit 11, the back bit 12, for lines and
// points bit 13). 'front', 'back': PA_SU_POLY_OFFSET_FRONT_ and _BACK_ (the scale and offset registers' words).
// Polygons: the front's words when enabled and the front is drawn, else (or when those are 0) the back's. Lines and points: the
// front's by their own bit. Rectangles as before the port: the SDK takes them for no polygons, but says it is not certain.
constexpr DepthBiasWords DepthBiasFaceWords(bool key_on, DepthBiasKind kind, uint32_t mode, DepthBiasWords front,
                                            DepthBiasWords back) {
  if (!key_on || kind == DepthBiasKind::Rectangle)
    return mode & 0x1800u ? front : DepthBiasWords{};
  if (kind == DepthBiasKind::LineOrPoint)
    return mode & 0x2000u ? front : DepthBiasWords{};
  const auto zero = [](DepthBiasWords w) { return !(w.scale & 0x7FFFFFFFu) && !(w.offset & 0x7FFFFFFFu); };  // (-0.0 is 0)
  DepthBiasWords words;
  if ((mode & 0x800u) && !(mode & 1u))
    words = front;
  if ((mode & 0x1000u) && !(mode & 2u) && zero(words))
    words = back;
  return words;
}

} // namespace renut::gpu

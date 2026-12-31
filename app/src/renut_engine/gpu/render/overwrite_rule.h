/**
 * @file    renut_engine/gpu/render/overwrite_rule.h
 * @brief   Port 1076 (Enslaved-NX, 2026-12-24; reworked): whether a draw writes every pixel of its colour target.
 *
 * With asura_renut_view_sync_32bpp a target takes what another 32bpp view of its EDRAM wrote (a full-screen draw) before each
 * draw into it. A draw that then writes every pixel over it wasted that carry: Unreal's post passes, 0.76-1.1 ms of GPU a frame
 * on Enslaved's console. Three proofs, all needed: the state drops, blends and masks nothing (OverwriteStateOk), the
 * triangles are one whole rectangle (WholeRectangle), and that rectangle holds every pixel's centre (CoversPixels).
 * draw.cpp's ViewSyncOverwrittenLocked reads the draw; tools/tests/overwrite_rule_test.cpp checks these.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

struct OverwriteState {
  uint32_t mode_control = 0;   // PA_SU_SC_MODE_CNTL: bits 0-1 the culled faces
  uint32_t clip_control = 0;   // PA_CL_CLIP_CNTL: bits 0-5 the user clip planes
  uint32_t color_control = 0;  // RB_COLORCONTROL: bits 0-2 the alpha test, 3 its enable, 4 alpha to coverage
  uint32_t depth_control = 0;  // RB_DEPTHCONTROL: bit 0 stencil, 1 the depth test, 4-6 its function (7 always)
  uint32_t blend_control = 0;  // RB_BLENDCONTROL0: 0x00010001 is source * 1 + destination * 0
  uint32_t color_mask = 0;     // RB_COLOR_MASK: bits 0-3 the first target's channels
  bool depth_bound = false;    // a depth target is bound
  bool shader_kills = false;   // the pixel shader may drop pixels
};

constexpr bool OverwriteStateOk(const OverwriteState &s) {
  if (s.shader_kills || (s.mode_control & 3u) || (s.clip_control & 0x3Fu))
    return false;
  if (((s.color_control & 8u) && (s.color_control & 7u) != 7u) || ((s.color_control >> 4) & 1u))
    return false;
  if (s.depth_bound && ((s.depth_control & 1u) || ((s.depth_control & 2u) && ((s.depth_control >> 4) & 7u) != 7u)))
    return false;
  return (s.blend_control & 0x1FFF1FFFu) == 0x00010001u && (s.color_mask & 0xFu) == 0xFu;
}

struct Rectangle {
  float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
};

// Two triangles (six corners in the order drawn) that make one axis-aligned rectangle: each holds three of its corners, and
// the corners the two leave out face each other (they then share the diagonal between the others). Compared exactly: corners
// a bit apart are no rectangle. False for anything else, a NaN among them too.
constexpr bool WholeRectangle(const float (&x)[6], const float (&y)[6], Rectangle &out) {
  Rectangle r{x[0], y[0], x[0], y[0]};
  for (uint32_t i = 0; i < 6; ++i) {
    if (!(x[i] > -16.0f && x[i] < 16.0f && y[i] > -16.0f && y[i] < 16.0f))
      return false;
    r.x0 = x[i] < r.x0 ? x[i] : r.x0;
    r.x1 = x[i] > r.x1 ? x[i] : r.x1;
    r.y0 = y[i] < r.y0 ? y[i] : r.y0;
    r.y1 = y[i] > r.y1 ? y[i] : r.y1;
  }
  if (r.x0 == r.x1 || r.y0 == r.y1)
    return false;
  uint32_t left_out[2] = {};
  for (uint32_t k = 0; k < 2; ++k) {
    uint32_t seen = 0;
    for (uint32_t i = k * 3; i < k * 3 + 3; ++i) {
      if ((x[i] != r.x0 && x[i] != r.x1) || (y[i] != r.y0 && y[i] != r.y1))
        return false;
      seen |= 1u << (uint32_t(x[i] == r.x1) | uint32_t(y[i] == r.y1) << 1);
    }
    const uint32_t missing = 0xFu & ~seen;
    if (missing == 0 || (missing & (missing - 1)))  // three different corners: exactly one is missing
      return false;
    left_out[k] = missing == 1u ? 0u : missing == 2u ? 1u : missing == 4u ? 2u : 3u;
  }
  if ((left_out[0] ^ left_out[1]) != 3u)
    return false;
  out = r;
  return true;
}

// Whether window edges hold the centres of all width x height pixels, with a sixteenth of a pixel to spare: the GPU's own sums
// and its 1/256 steps move an edge by less.
constexpr bool CoversPixels(float left, float top, float right, float bottom, int32_t width, int32_t height) {
  constexpr float kIn = 1.0f / 16.0f;
  return width > 0 && height > 0 && left + kIn <= 0.5f && top + kIn <= 0.5f && right - kIn >= float(width) - 0.5f &&
         bottom - kIn >= float(height) - 0.5f;
}

} // namespace renut::gpu

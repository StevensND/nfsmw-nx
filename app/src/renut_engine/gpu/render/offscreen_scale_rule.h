// Port 835 (pes13-nx f44d36ae, 2026-12-11, GPL-3.0): which render targets are "shaped like the screen". No project
// headers, so tools/tests/offscreen_scale_rule_test.cpp builds it alone (render/graphics_options.cpp uses it).
//
// PES 2013 draws its shadow pass into a square colour target beside the D24S8 shadow depth (1024x1024) and uses the same
// EDRAM views (1024x1024, 512x512, 512x128 ...) for the crowd's atlases. The depth is a shadow map (1x on deko3d); the
// colour views took the 3D's scale, so the shadow draws were cut to the depth's size and the atlases' resolves mixed 1x
// and 1.5x sources (their destinations made again twice a frame). A target that is not shaped like the screen now takes
// the shadow maps' scale when that is not the resolution's.
#pragma once

#include <cstdint>

namespace renut::gpu {

// 16:9 within 1/16 of the width's worth of height, and at least 640x360 (the tiles' 1280x736 is one). 64-bit products:
// no overflow for any size a surface descriptor can hold.
constexpr bool IsScreenShaped(uint32_t width, uint32_t height) {
  if (width < 640 || height < 360)
    return false;
  const uint64_t a = uint64_t(width) * 9, b = uint64_t(height) * 16;
  const uint64_t diff = a > b ? a - b : b - a;
  return diff <= a / 16;
}

}  // namespace renut::gpu

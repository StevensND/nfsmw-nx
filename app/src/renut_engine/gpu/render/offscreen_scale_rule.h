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

// Port 2025 (juiced2-nx, EN07Z, 2026-12-28; pes13_offscreen_scale): the same for a multisampled target, which kept the 3D's scale: a
// cube face's 256x256 at 4x beside its levels' 128x128 and 64x64 without. The destination was made again at each change, 170 times
// a second docked, and lost its other faces. A target as wide as the screen is a band of it (1280x384 of 1280x720), whatever its shape.
constexpr bool IsOffscreenMultisampled(uint32_t width, uint32_t height, uint32_t screen_width) {
  return width < screen_width && !IsScreenShaped(width, height);
}

// Port 1068 (BAO-NX, for the wide shape; asura-nx for the tall one; 2026-12-26; renut_lut_strips_1x): a colour-grading table drawn
// as a strip of slices, 512x16 or 1024x32 across, 16x512 or 32x1024 down. Each slice is copied out texel by texel (UE3 resolves the
// tiles into a volume's slices): at another scale than 1x a slice's first texels are the slice's before it, and dark areas turned
// red. A target no more than 32 pixels one way and at least 256 the other.
constexpr bool IsLutStrip(uint32_t width, uint32_t height) {
  return (width != 0 && width <= 32 && height >= 256) || (height != 0 && height <= 32 && width >= 256);
}

// Port 1069 (Street12-NX, 2026-12-26; renut_shadow_follows_scene): the scale of a shadow map on deko3d: the 3D's, but never less
// than the console's own size.
constexpr bool ShadowTakesSceneScale(bool key_on, uint32_t numerator, uint32_t denominator) {
  return key_on && numerator > denominator;
}

// Port 1270 (MPayne3-nx, maafeu, 2026-12-26; renut_square_depth_1x): a square depth target is a shadow map, whatever its
// format and size (Max Payne 3's are 800x800 D24FS8, which the known list, D24S8 at 512, 768 and 1024, has not).
constexpr bool IsSquareDepth(bool key_on, bool depth_format, uint32_t width, uint32_t height) {
  return key_on && depth_format && width != 0 && width == height;
}

}  // namespace renut::gpu

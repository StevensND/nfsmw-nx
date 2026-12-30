/**
 * @file    gpu/render/resolve_readback_rule.h
 * @brief   Port 1721 (speed round, 2026-12-27): whether a resolve is sure to be none that is read back into guest memory, from its
 *          destination's header alone. detail::ClaimResolveReadback (render/draw.cpp, port 1251) answers that for every resolve;
 *          nearly all of them write a whole picture, far more than the 16 KB that are read back, and the answer cost a call of
 *          code that nothing else in a frame has in the cache. A pure rule, tested against that function's own text by
 *          tools/tests/resolve_readback_rule_test.py.
 */
#pragma once

#include <algorithm>
#include <cstdint>

#include "renut_engine/gpu/render/lut_shape.h"

namespace renut::gpu {

constexpr uint32_t kResolveReadbackMostBytes = 16 * 1024;  // (draw.cpp's kLevelReadbackGuestBytes)

// 'w1', 'w2', 'w3', 'w5': the header's fetch words in host order. The rect is asked for only with 'has_rect'. True: no claim, whatever
// the rest. False: ClaimResolveReadback has to look (a small destination, a LUT's shape, a mip level).
constexpr bool ResolveReadbackNever(uint32_t w1, uint32_t w2, uint32_t w3, uint32_t w5, uint32_t level, bool has_rect, int32_t x1, int32_t y1,
                                    int32_t x2, int32_t y2, int32_t dest_x, int32_t dest_y) {
  if ((w5 >> 9 & 3) != 1 || (w1 >> 10 & 1))  // not one 2D picture
    return true;
  const uint32_t add = (w3 >> 31) * 2 + 1;  // (the border's two)
  const uint32_t width = (w2 & 0x1FFF) + add, height = (w2 >> 13 & 0x1FFF) + add;
  if (level || (width <= 1024 && height <= 64) || LutTallShape(width, height))
    return false;
  if ((w1 & 0x3F) != 6)  // (8_8_8_8; the texel of 1 x 1 that may have another format is small, above)
    return true;
  if (!has_rect)
    return uint64_t(width) * height * 4 > kResolveReadbackMostBytes;
  if (x2 <= x1 || y2 <= y1 || dest_x < 0 || dest_y < 0 || uint32_t(dest_x) >= width || uint32_t(dest_y) >= height)
    return true;
  return uint64_t(std::min(width - uint32_t(dest_x), uint32_t(x2) - uint32_t(x1))) *
             std::min(height - uint32_t(dest_y), uint32_t(y2) - uint32_t(y1)) * 4 > kResolveReadbackMostBytes;
}

}  // namespace renut::gpu

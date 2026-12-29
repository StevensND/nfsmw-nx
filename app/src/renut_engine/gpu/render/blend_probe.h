/**
 * @file    gpu/render/blend_probe.h
 * @brief   Port 1543 (renut_diag_blend_exact): whether this GPU writes the same bits with and without blending when the source's alpha
 *          is exactly 1 (source alpha, inverse source alpha), and what the blending costs a full-screen draw. Once, at start.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace renut::gpu {

struct VideoState;
bool BlendProbeWanted();
void BlendProbe(VideoState &s);  // before the first command list: it uses the queue itself and waits

struct BlendDifference {
  size_t pixels = 0, first = 0;  // how many differ, and the first of them
};
constexpr size_t kBlendProbeOutside = 4096;  // the first pixels: red is any float (blend_probe_ps.hlsl)
inline BlendDifference CompareBlendProbe(const uint8_t *plain, const uint8_t *blended, size_t pixels, size_t bytes) {
  BlendDifference d;
  for (size_t i = 0; i < pixels; ++i)
    if (std::memcmp(plain + i * bytes, blended + i * bytes, bytes) != 0 && !d.pixels++)
      d.first = i;
  return d;
}

}  // namespace renut::gpu

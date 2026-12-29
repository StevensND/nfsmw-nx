/**
 * @file    gpu/render/edram_depth_word.h
 * @brief   Port 1062 (clos2-nx, jetstrike94, from its Dragon Age II work; 2026-12-26): a depth as the 24 bits of a D24S8 EDRAM word.
 *          The CPU's twin of EncodeUnorm24 in shaders/host/depth_resolve.hlsli. Checked by tools/tests/edram_depth_word_test.cpp.
 *
 * depth * (2^24 - 1) rounded to the nearest whole number. A float holds whole numbers only from 2^23 on, so the product is
 * rounded already there and adding 0.5 rounded it once more, to the even neighbour: a depth of 1 (the sky, a cleared pixel) gave
 * 2^24, whose word is 0 (the nearest depth there is), and every second word above the middle was one step too far. The half is
 * added only below 2^23.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr uint32_t EncodeUnorm24(float depth) {
  const float d = !(depth > 0.0f) ? 0.0f : depth < 1.0f ? depth : 1.0f;  // (a NaN is 0, as saturate has it)
  const float scaled = d * 16777215.0f;
  return scaled < 8388608.0f ? uint32_t(scaled + 0.5f) : uint32_t(scaled);
}
static_assert(EncodeUnorm24(1.0f) == 0xFFFFFFu && EncodeUnorm24(0.0f) == 0u && EncodeUnorm24(2.0f) == 0xFFFFFFu);

}  // namespace renut::gpu

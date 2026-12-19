/**
 * @file    renut_engine/gpu/render/lut_shape.h
 * @brief   Port 971 (spacemarine-nx 5b0e4333, a colour-grading LUT drawn as a tall strip; hardened): which resolve
 *          destinations the LUT copy-back (port 937, mua2_renut_lut_readback) takes.
 *
 * Port 937 copies a 2D resolve destination whose memory the game then samples as a 3D texture back to guest memory, where the
 * 3D texture's normal upload reads it. It took the strips MUA2 draws, at most 1024 wide and 64 high (1024x32). Space Marine's
 * 32x32x32 LUT is a 32x1024 strip (the slices one above the other): the same thing turned on its side. LutTallShape says
 * which sizes the second rule (spacemarine_renut_lut_tall) adds: at most 64 wide, more than 64 and at most 1024 high. Only a
 * destination a 3D fetch has been noted over (NoteLutAliasPage) is ever asked, so nothing else changes. At 64 x 1024 a copy
 * takes 256 KB of the 1 MB readback buffer (rows of 256 bytes), and QueueSmallReadbackLocked refuses an entry past the buffer.
 * tools/tests/lut_shape_test.cpp checks it.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr uint32_t kLutTallMaxWidth = 64, kLutTallMaxHeight = 1024, kLutWideMaxHeight = 64;

// A strip taller than port 937's (its height is over kLutWideMaxHeight) and still small: width 1..64, height 65..1024.
constexpr bool LutTallShape(uint32_t width, uint32_t height) {
  return width != 0 && width <= kLutTallMaxWidth && height > kLutWideMaxHeight && height <= kLutTallMaxHeight;
}

// The bytes one entry takes in the readback buffer: rows of 256 bytes at least (the buffer's alignment).
constexpr uint64_t LutReadbackBytes(uint32_t width, uint32_t height) {
  return uint64_t((width * 4u + 255u) & ~255u) * height;
}

static_assert(LutTallShape(32, 1024) && LutTallShape(64, 1024) && LutTallShape(1, 65));
static_assert(!LutTallShape(32, 64) && !LutTallShape(32, 1025) && !LutTallShape(65, 1024) && !LutTallShape(0, 1024));
static_assert(!LutTallShape(1024, 32));  // port 937's own strip stays with port 937
static_assert(LutReadbackBytes(32, 1024) == 256 * 1024 && LutReadbackBytes(64, 1024) == 256 * 1024);
static_assert(LutReadbackBytes(32, 1024) * 4 <= (1u << 20));

}  // namespace renut::gpu

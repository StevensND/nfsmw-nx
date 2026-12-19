/**
 * @file    renut_engine/gpu/render/untile_row.h
 * @brief   Port 530 (mw3-nx v1.0.1, its Round 8; hardened): a row of a 2D tiled texture untiled and byte-swapped in one
 *          pass, for blocks the upload keeps as they are (ReadLevel's 'direct' case).
 *
 * ReadLevel copied a row in runs (TiledOffset2D for each 16 bytes), then swapped the row in place: two passes, and the
 * whole address computed per run. Here the row's part of TiledOffset2D is worked out once (TiledRow2D) and each 16
 * bytes is one load, one byte reverse and one store (NEON on the Switch; a portable swap elsewhere). The same bytes in
 * the same places: tools/tests/untile_row_test.cpp compares TiledRow2D::Offset with TiledOffset2D for every block of
 * several pitches and block sizes, and the row with the run-and-swap path.
 *
 * Only for the swaps the Xbox 360's textures use with these sizes: 4-byte blocks 8in32 (A8R8G8B8 and the like), 8- and
 * 16-byte blocks 8in16 (DXT1 / DXT5 / DXN): 16 bytes then hold whole blocks that are contiguous in the tiled layout
 * when the row starts on a multiple of 16 / block bytes.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace renut::gpu {

// TiledOffset2D (texture_layout.cpp) with the parts that depend on the row only taken out.
struct TiledRow2D {
  uint32_t shift = 0, log2 = 0, tiles_per_row = 0;
  uint32_t y_tile = 0, y_micro = 0, y_a_extra = 0, y_b_lo = 0, y_b_hi = 0;

  TiledRow2D(uint32_t pitch_blocks, uint32_t y, uint32_t log2_block_bytes)
      : shift(log2_block_bytes + 6), log2(log2_block_bytes),
        tiles_per_row(((pitch_blocks + 31u) & ~31u) >> 5) {
    y_tile = (y >> 5) * tiles_per_row;
    y_micro = ((y << 2) & 0x18u) << log2;
    y_a_extra = (((y >> 3) & 1u) << shift) + ((y & 1u) << 4);
    y_b_lo = ((y >> 4) & 1u) << 11;
    y_b_hi = (y >> 2) & 2u;
  }

  uint32_t Offset(uint32_t x) const {
    const uint32_t tile = (((x >> 5) + y_tile) << shift) & 0x1FFFFFFFu;
    const uint32_t micro = y_micro + ((x & 7u) << log2);
    const uint32_t a = 2u * (tile + (micro & ~0xFu)) + (micro & 0xFu) + y_a_extra;
    const uint32_t b_hi = (2u * ((x >> 3) + y_b_hi)) & 6u;
    return y_b_lo + (((a >> 6) & 7u) << 8) + (b_hi << 5) + ((a & ~0x1FFu) << 3) + (a & 0x3Fu);
  }
};

// Whether a level's rows can go through UntileSwapRow2D: its block size and swap, and its rows' first block on a
// 16-byte group (x_blocks a multiple of 16 / block bytes).
inline bool UntileRowFits(uint32_t block_bytes, uint32_t endian, uint32_t x_blocks) {
  const bool sizes = (block_bytes == 4 && (endian & 3) == 2) || ((block_bytes == 8 || block_bytes == 16) && (endian & 3) == 1);
  return sizes && (x_blocks & ((16u / block_bytes) - 1u)) == 0;
}

// 16 bytes swapped as 'endian' says (1: 8in16, 2: 8in32).
inline void Swap16Bytes(uint32_t endian, const uint8_t *in, uint8_t *out) {
#if defined(__aarch64__)
  const uint8x16_t v = vld1q_u8(in);
  vst1q_u8(out, (endian & 3) == 1 ? vrev16q_u8(v) : vrev32q_u8(v));
#else
  uint8_t t[16];
  std::memcpy(t, in, 16);
  if ((endian & 3) == 1) {
    for (int i = 0; i < 16; i += 2) {
      out[i] = t[i + 1];
      out[i + 1] = t[i];
    }
  } else {
    for (int i = 0; i < 16; i += 4) {
      out[i] = t[i + 3];
      out[i + 1] = t[i + 2];
      out[i + 2] = t[i + 1];
      out[i + 3] = t[i];
    }
  }
#endif
}

// One block swapped (the row's tail past the last whole 16 bytes): 'block_bytes' a multiple of the swap's unit.
inline void SwapBlock(uint32_t endian, const uint8_t *in, uint8_t *out, uint32_t block_bytes) {
  const uint32_t unit = (endian & 3) == 1 ? 2u : 4u;
  for (uint32_t i = 0; i < block_bytes; i += unit)
    for (uint32_t k = 0; k < unit; ++k)
      out[i + k] = in[i + unit - 1 - k];
}

// Row 'y' of the level (blocks x0 .. x0 + count - 1 of the tiled source at 'base', pitch 'pitch_blocks') into 'out',
// swapped. The caller checked UntileRowFits(block_bytes, endian, x0).
inline void UntileSwapRow2D(const uint8_t *base, uint32_t pitch_blocks, uint32_t x0, uint32_t y, uint32_t block_bytes,
                            uint32_t log2_block_bytes, uint32_t endian, uint32_t count, uint8_t *out) {
  const TiledRow2D row(pitch_blocks, y, log2_block_bytes);
  const uint32_t step = 16u / block_bytes;
  const uint32_t whole = count & ~(step - 1u);
  uint32_t x = 0;
  for (; x < whole; x += step)
    Swap16Bytes(endian, base + row.Offset(x0 + x), out + size_t(x) * block_bytes);
  for (; x < count; ++x)
    SwapBlock(endian, base + row.Offset(x0 + x), out + size_t(x) * block_bytes, block_bytes);
}

}  // namespace renut::gpu

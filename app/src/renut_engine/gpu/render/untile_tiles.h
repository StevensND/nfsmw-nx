/**
 * @file    renut_engine/gpu/render/untile_tiles.h
 * @brief   Port 1265 (MPayne3-nx, maafeu, 2026-12-26; reworked): whole tiles of a 2D tiled texture level untiled in the
 *          order they lie in memory, and the rows of a linear one copied with their lines asked for ahead.
 *
 * ReadLevel goes along the picture's rows: 16 bytes here, the next 16 somewhere else in the tile, so nearly every 64 bytes
 * wait for memory. The Xbox 360's tiles are 32x32 blocks in one piece of memory (4, 8 or 16 KB for blocks of 4, 8 or 16
 * bytes) and a row of tiles lies one after the other. 64 bytes of a tile are two pieces of 32 bytes in two rows of the
 * picture, one under the other: bytes 0-15 and 32-47 at (x, y), 16-31 and 48-63 at (x, y + 1). Here a tile is read from its
 * first byte to its last, swapped on the way, with the lines asked for ahead. The same bytes in the same places:
 * tools/tests/untile_row_test.cpp. The places come from TiledRow2D (untile_row.h), turned round once and checked for every
 * block of a tile: a size whose check fails is never copied this way.
 */
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "renut_engine/gpu/render/untile_row.h"

namespace renut::gpu {

inline constexpr uint32_t kTileBlocks = 32;

struct TileOrder {
  bool ok = false;
  uint32_t lines = 0;    // 64-byte pieces of a tile
  uint8_t y[256] = {};   // a piece's upper row
  uint16_t x[256] = {};  // its first byte in that row
};

// (port 1437: one copy, called three times in a program's life; it was made once for each size)
[[gnu::noinline, gnu::noclone]] inline TileOrder BuildTileOrder(uint32_t log2_block_bytes) {
  TileOrder t;
  if (log2_block_bytes < 2 || log2_block_bytes > 4)
    return t;
  const uint32_t block = 1u << log2_block_bytes, half = 16u / block;
  t.lines = kTileBlocks * kTileBlocks * block / 64;
  bool seen[256] = {};
  for (uint32_t y = 0; y < kTileBlocks; y += 2) {
    const TiledRow2D upper(kTileBlocks, y, log2_block_bytes), lower(kTileBlocks, y + 1, log2_block_bytes);
    for (uint32_t x = 0; x < kTileBlocks; x += 2 * half) {
      const uint32_t at = upper.Offset(x), line = at / 64;
      if (at % 64 != 0 || line >= t.lines || seen[line])
        return t;
      for (uint32_t b = 0; b < 2 * half; ++b) {
        const uint32_t in = at + (b / half) * 32 + (b % half) * block;
        if (upper.Offset(x + b) != in || lower.Offset(x + b) != in + 16)
          return t;
      }
      seen[line] = true;
      t.y[line] = uint8_t(y);
      t.x[line] = uint16_t(x * block);
    }
  }
  t.ok = true;  // (16 * 32 / (2 * half) pieces, all different: every line of the tile)
  return t;
}

inline const TileOrder &TileOrderOf(uint32_t log2_block_bytes) {
  static const TileOrder orders[4] = {{}, BuildTileOrder(2), BuildTileOrder(3), BuildTileOrder(4)};
  return orders[log2_block_bytes >= 2 && log2_block_bytes <= 4 ? log2_block_bytes - 1 : 0];
}

// Whether a level (or a band of one) has whole tiles to copy: its first block on a tile, a tile at least each way.
inline bool UntileTilesFit(uint32_t log2_block_bytes, uint32_t x_blocks, uint32_t y_blocks, uint32_t blocks_w,
                           uint32_t blocks_h) {
  return blocks_w >= kTileBlocks && blocks_h >= kTileBlocks && (x_blocks | y_blocks) % kTileBlocks == 0 &&
         TileOrderOf(log2_block_bytes).ok;
}

// The first byte of the tile that holds block (x_blocks, y_blocks), both on a tile.
inline size_t TileOffset(uint32_t pitch_blocks, uint32_t x_blocks, uint32_t y_blocks, uint32_t log2_block_bytes) {
  const size_t tiles_per_row = (pitch_blocks + kTileBlocks - 1) / kTileBlocks;
  return (size_t(y_blocks / kTileBlocks) * tiles_per_row + x_blocks / kTileBlocks)
         << (10 + log2_block_bytes);
}

inline void PrefetchRead(const uint8_t *at) {
#if defined(__aarch64__)  // (1,280 bytes ahead into the second level, 256 into the first; a prefetch never faults)
  __asm__ volatile("prfm pldl2strm, [%0, #1280]\n\tprfm pldl1strm, [%0, #256]" : : "r"(at));
#else
  (void)at;
#endif
}

template <uint32_t kEndian>
inline void SwapTo(const uint8_t *in, uint8_t *out) {  // 16 bytes, as SwapEndian (format.cpp)
#if defined(__aarch64__)
  uint8x16_t v = vld1q_u8(in);
  if constexpr (kEndian == 1)
    v = vrev16q_u8(v);
  else if constexpr (kEndian == 2)
    v = vrev32q_u8(v);
  else if constexpr (kEndian == 3)
    v = vreinterpretq_u8_u16(vrev32q_u16(vreinterpretq_u16_u8(v)));
  vst1q_u8(out, v);
#else
  constexpr uint32_t flip = kEndian == 1 ? 1 : kEndian == 2 ? 3 : kEndian == 3 ? 2 : 0;
  for (uint32_t i = 0; i < 16; ++i)
    out[i] = in[i ^ flip];
#endif
}

template <uint32_t kEndian>
inline void UntileTileRowAs(const uint8_t *in, uint32_t tiles, const TileOrder &order, uint32_t tile_row_bytes, uint8_t *out,
                            uint32_t out_pitch) {
  uint32_t at[256];
  for (uint32_t i = 0; i < order.lines; ++i)
    at[i] = uint32_t(order.y[i]) * out_pitch + order.x[i];
  for (uint32_t t = 0; t < tiles; ++t, out += tile_row_bytes) {
    for (uint32_t i = 0; i < order.lines; ++i, in += 64) {
      uint8_t *const a = out + at[i], *const b = a + out_pitch;
      PrefetchRead(in);
#if defined(__aarch64__)
      if (t + 1 < tiles)  // the lines of the tile to the right
        __asm__ volatile("prfm pstl1keep, [%0]\n\tprfm pstl1keep, [%1]" : : "r"(a + tile_row_bytes), "r"(b + tile_row_bytes));
#endif
      SwapTo<kEndian>(in, a);
      SwapTo<kEndian>(in + 32, a + 16);
      SwapTo<kEndian>(in + 16, b);
      SwapTo<kEndian>(in + 48, b + 16);
    }
  }
}

// 'tiles' whole tiles, one after the other from 'in', to the picture's 32 rows at 'out'. The caller checked UntileTilesFit.
inline void UntileTileRow(const uint8_t *in, uint32_t tiles, uint32_t log2_block_bytes, uint32_t endian, uint8_t *out,
                          uint32_t out_pitch) {
  const TileOrder &order = TileOrderOf(log2_block_bytes);
  const uint32_t tile_row_bytes = kTileBlocks << log2_block_bytes;
  switch (endian & 3) {
  case 1:
    return UntileTileRowAs<1>(in, tiles, order, tile_row_bytes, out, out_pitch);
  case 2:
    return UntileTileRowAs<2>(in, tiles, order, tile_row_bytes, out, out_pitch);
  case 3:
    return UntileTileRowAs<3>(in, tiles, order, tile_row_bytes, out, out_pitch);
  default:
    return UntileTileRowAs<0>(in, tiles, order, tile_row_bytes, out, out_pitch);
  }
}

// memcpy of a linear level's row, its lines asked for ahead (a 1024x1024 video 30 times a second: 64 % of the copy was
// one load a line).
inline void CopyRowAhead(uint8_t *out, const uint8_t *in, size_t bytes) {
#if defined(__aarch64__)
  for (; bytes >= 64; bytes -= 64, in += 64, out += 64) {
    PrefetchRead(in);
    const uint8x16_t a = vld1q_u8(in), b = vld1q_u8(in + 16), c = vld1q_u8(in + 32), d = vld1q_u8(in + 48);
    vst1q_u8(out, a);
    vst1q_u8(out + 16, b);
    vst1q_u8(out + 32, c);
    vst1q_u8(out + 48, d);
  }
#endif
  if (bytes)
    std::memcpy(out, in, bytes);
}

}  // namespace renut::gpu

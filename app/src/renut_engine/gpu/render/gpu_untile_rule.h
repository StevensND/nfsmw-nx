/**
 * @file    gpu/render/gpu_untile_rule.h
 * @brief   Port 1187 (mf2_nx, MasaGratoR): which tiled levels the GPU may untile, and how much of their storage it needs.
 *
 * Pure rules, tested by tools/tests/guest_untile_test.cpp.
 */
#pragma once

#include <algorithm>
#include <cstdint>

namespace renut::gpu {

// A level's blocks in its tiled storage (LevelSource and the level's size in blocks).
struct GpuUntileLevel {
  uint32_t pitch_blocks = 0;             // the tiling pitch
  uint32_t x_blocks = 0, y_blocks = 0;   // the level's first block (a packed tail's level)
  uint32_t blocks_w = 0, blocks_h = 0;
  uint32_t log2_block_bytes = 0;
};

constexpr uint64_t kGpuUntileMinBytes = 64u << 10;  // smaller levels: the CPU's untile costs less than a dispatch
constexpr uint64_t kGpuUntileMaxBytes = 64u << 20;  // a level's storage (offsets in the shader are 32-bit)

// The bytes of the storage from its start to the end of the last block the level uses: what the CPU's untile reads at
// most, so that a raw copy reads nothing beyond it (the rest of the last row of tiles need not be the game's memory).
// 'offset' is TiledOffset2D. The storage is a sequence of 32x32-block tiles, row by row: the end is in the last one.
template <typename Offset>
uint64_t GpuUntileExtent(const GpuUntileLevel &l, const Offset &offset) {
  const uint32_t x_end = l.x_blocks + l.blocks_w, y_end = l.y_blocks + l.blocks_h;
  if (!l.blocks_w || !l.blocks_h)
    return 0;
  uint64_t last = 0;
  for (uint32_t y = std::max(l.y_blocks, (y_end - 1) & ~31u); y < y_end; ++y)
    for (uint32_t x = std::max(l.x_blocks, (x_end - 1) & ~31u); x < x_end; ++x)
      last = std::max<uint64_t>(last, offset(x, y, l.pitch_blocks, l.log2_block_bytes));
  return last + (uint64_t(1) << l.log2_block_bytes);
}

// Whether the level is one for the GPU: blocks of 4, 8 or 16 bytes, at least kGpuUntileMinBytes of them, inside the
// pitch and not a narrow strip of a wide storage (more would be copied than untiled).
inline bool GpuUntileFits(const GpuUntileLevel &l) {
  if (l.log2_block_bytes < 2 || l.log2_block_bytes > 4 || !l.blocks_w || !l.blocks_h)
    return false;
  if (l.blocks_w > 8192 || l.blocks_h > 8192 || l.pitch_blocks > 8192 || l.x_blocks > 8192 || l.y_blocks > 8192)
    return false;
  const uint64_t pitch = (uint64_t(l.pitch_blocks) + 31) & ~uint64_t(31);
  const uint64_t used = (uint64_t(l.blocks_w) * l.blocks_h) << l.log2_block_bytes;
  const uint64_t storage = (pitch * ((uint64_t(l.y_blocks) + l.blocks_h + 31) & ~uint64_t(31))) << l.log2_block_bytes;
  return used >= kGpuUntileMinBytes && uint64_t(l.x_blocks) + l.blocks_w <= pitch && storage <= kGpuUntileMaxBytes &&
         storage <= used * 2;
}

// The rows buffer of a slot: 'have' bytes, 'used' of them by this frame, 'need' more wanted, 'cap' at most. The new size
// (have: it fits as it is; 0: no room, the CPU untiles).
inline uint64_t GpuUntileBufferSize(uint64_t have, uint64_t used, uint64_t need, uint64_t cap) {
  if (used <= have && need <= have - used)
    return have;
  if (need > cap)
    return 0;
  // A new buffer starts empty (the frame's earlier rows stay in the old one, retired with the slot), so it holds 'need';
  // it doubles so that the next frame's uploads fit. At its cap already: full for this frame.
  if (have >= cap)
    return 0;
  uint64_t size = std::max<uint64_t>(have * 2, uint64_t(4) << 20);
  while (size < need)
    size *= 2;
  return std::min(size, cap);
}

}  // namespace renut::gpu

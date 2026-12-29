// Port 1427 (host code round, 2026-12-27): the one tile a draw is predicated to.
#pragma once

#include <bit>
#include <cstdint>

namespace renut::gpu {

// 'mask': two bits a tile (either: the draw runs in it); 'count': the tiles, at most 16. The tile, or -1 when the mask names none
// of them or more than one.
constexpr int32_t OnlyTile(uint32_t mask, uint32_t count) {
  const uint64_t tiles = uint64_t((mask | mask >> 1) & 0x55555555u) & ((uint64_t(1) << (2 * count)) - 1);
  return tiles == 0 || (tiles & (tiles - 1)) != 0 ? -1 : int32_t(std::countr_zero(tiles) / 2);
}

}  // namespace renut::gpu

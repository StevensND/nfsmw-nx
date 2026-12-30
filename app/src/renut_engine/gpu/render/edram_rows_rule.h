/**
 * @file    renut_engine/gpu/render/edram_rows_rule.h
 * @brief   Port 1074 (nfsmw-nx, from Deko3D-NFSMW; 2026-12-26): two EDRAM views of one pitch that lie whole tile rows apart.
 *
 * A surface's tiles (80x16 samples of 32 bits) run row by row from its base tile, 'columns' a row (its pitch's). Two views of the
 * same pitch and sample count whose bases differ by a multiple of 'columns' are the same memory, one some tile rows further
 * down: pixel (x, y) of the first is pixel (x, y - shift) of the second. Need for Speed: Most Wanted has its scene's depth
 * (1280x736 at base 1312) and another of 1280x720 at base 1328, 16 rows lower: the end-of-frame clear through the second clears
 * the first. As two host textures the first kept the frame before's depth, and the race was drawn black.
 * tools/tests/edram_rows_rule_test.cpp checks it against a model of the tiles.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr int32_t kEdramTiles = 2048;

struct EdramRowShift {
  bool same_memory = false;  // the views share memory row for row, at another base
  int32_t rows = 0;          // pixel rows: y of the view at 'base' is y - rows of the one at 'other_base'
};

// Both views: 'pitch' pixels, 'msaa' of RB_SURFACE_INFO (0 none, 1 2x, 2 4x), 32 bits a sample (every depth format). Whether the
// two really overlap is the callers' rectangles': rows past either surface's height are cut there. A base past the EDRAM, or a
// pitch of 0, is no view; views that wrap past the last tile are left out (the shift would not be the same for all rows).
constexpr EdramRowShift EdramRowShiftOf(uint32_t pitch, uint32_t msaa, int32_t base, int32_t other_base) {
  if (pitch == 0 || msaa > 2 || base < 0 || other_base < 0 || base >= kEdramTiles || other_base >= kEdramTiles ||
      base == other_base)
    return {};
  const uint32_t samples_x = msaa == 2 ? 2u : 1u, samples_y = msaa >= 1 ? 2u : 1u;
  const int32_t columns = int32_t((pitch * samples_x + 79u) / 80u);
  const int32_t tiles = other_base - base;
  if (tiles % columns != 0)
    return {};
  return {true, tiles / columns * int32_t(16u / samples_y)};
}

// Whether a surface of 'height' rows at 'base' stays inside the EDRAM (no wrap).
constexpr bool EdramViewFits(uint32_t pitch, uint32_t msaa, int32_t base, uint32_t height) {
  const uint32_t samples_x = msaa == 2 ? 2u : 1u, samples_y = msaa >= 1 ? 2u : 1u;
  const uint64_t columns = (uint64_t(pitch) * samples_x + 79u) / 80u, rows = (uint64_t(height) * samples_y + 15u) / 16u;
  return msaa <= 2 && base >= 0 && uint64_t(base) + columns * rows <= uint64_t(kEdramTiles);
}

} // namespace renut::gpu

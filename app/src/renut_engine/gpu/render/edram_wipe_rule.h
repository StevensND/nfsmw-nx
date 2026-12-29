/**
 * @file    gpu/render/edram_wipe_rule.h
 * @brief   The EDRAM tiles of a colour target, and which targets a clear wipes whole (render/surfaces.cpp
 *          ColorEdramWipedLocked; blur-nx's keys 218 and 220, port 76). In a header of its own since port 1439 (host code
 *          round, 2026-12-27): tools/tests/edram_wipe_rule_test.cpp compares both rules with the forms they replace.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// The EDRAM tiles of a colour target, exactly. A tile is 80x16 samples of 32 bits (40x16 of the 64-bit formats:
// 16_16_16_16, 16_16_16_16_FLOAT, 32_32_FLOAT); a pixel's samples are 2x2 at 4x and 1x2 at 2x (the SDK's EDRAM layout); a
// surface's tiles run row by row from its base tile, 'columns' a row (its pitch's), modulo the 2048 tiles.
struct EdramSpan {
  uint32_t base = 0, columns = 0, rows = 0, samples_x = 1, samples_y = 1, tile_samples_x = 80;
  constexpr uint32_t count() const { return columns * rows; }
};
// 'info' and 'color_info': RB_SURFACE_INFO and RB_COLOR_INFO; 'height': the target's, in pixels.
constexpr EdramSpan EdramSpanFor(uint32_t info, uint32_t color_info, uint32_t height) {
  EdramSpan e;
  const uint32_t msaa = (info >> 16) & 3;
  e.samples_x = msaa >= 2 ? 2 : 1;
  e.samples_y = msaa >= 1 ? 2 : 1;
  const uint32_t format = (color_info >> 16) & 0xF;
  const bool wide = format == 5 || format == 7 || format == 15;
  e.tile_samples_x = wide ? 40 : 80;
  e.base = color_info & 0xFFF;
  // (x / 80 is x / 40 / 2: one division by a constant for the two)
  e.columns = ((info & 0x3FFF) * e.samples_x + e.tile_samples_x - 1) / 40 >> (wide ? 0 : 1);
  e.rows = (height * e.samples_y + 15) / 16;
  return e;
}
constexpr bool EdramSpansIntersect(const EdramSpan &a, const EdramSpan &b) {
  return a.count() && b.count() && (((b.base - a.base) & 2047u) < a.count() || ((a.base - b.base) & 2047u) < b.count());
}
// Whether every tile of 't' is one of tile columns c0..c1 (not c1) and rows r0..r1 of 'c' (c0 < c1 <= c.columns, r0 < r1).
// By runs of tiles in a row of 'c' (rows filled whole: by the whole rows), where each tile was asked with a division.
constexpr bool EdramTilesInside(const EdramSpan &c, const EdramSpan &t, uint32_t c0, uint32_t c1, uint32_t r0, uint32_t r1) {
  const bool whole_rows = c0 == 0 && c1 == c.columns;
  uint32_t offset = (t.base - c.base) & 2047u;
  for (uint32_t left = t.count(); left;) {
    uint32_t run;
    if (whole_rows) {
      if (offset < r0 * c.columns || offset >= r1 * c.columns)
        return false;
      run = r1 * c.columns - offset;
    } else {
      const uint32_t row = offset / c.columns, column = offset - row * c.columns;
      if (row < r0 || row >= r1 || column < c0 || column >= c1)
        return false;
      run = c1 - column;
    }
    if (run > 2048u - offset)
      run = 2048u - offset;
    if (run >= left)
      return true;
    left -= run;
    offset = (offset + run) & 2047u;
  }
  return true;
}

}  // namespace renut::gpu

// Port 2020 (juiced2-nx, EN07Z, 2026-12-28): when the resolve of a 4x or 2x view reads the single-sampled target that lies over
// its samples (blur_renut_sample_grid_resolve, port 76). No project headers: tools/tests/sample_grid_rule_test.py builds it alone.
//
// Port 76 asked for the same base, format, scale and sample pitch, and for a draw into that target after the last one into the
// view. Two cases it took wrongly, both seen in Juiced 2 (vertical stripes over a menu's wipe):
//  - the target need not hold the view's samples. A 1280x720 scene at 2x has 1,440 rows of them, the 1280x720 target of the
//    menus at the same base has 720: the resolve read past its lower edge. The console finds whatever else wrote those tiles;
//    here the view's own target is the best there is;
//  - the view may have been cleared, whole, after the last draw into that target. Its samples are then that clear's.
#pragma once

#include <cstdint>

namespace renut::gpu {

// The samples of a view of view_width x view_height pixels, 'across' (4x: 2, 2x: 1) by two a pixel, lie in a single-sampled
// target of grid_width x grid_height. An EDRAM tile (80x16 samples) may be missing at the right and lower edges: sizes are often
// rounded up to one (640x368 over 1280x720), and what lies there is seldom shown. 64-bit: no overflow.
constexpr bool SampleGridHoldsView(uint32_t view_width, uint32_t view_height, uint32_t across, uint32_t grid_width, uint32_t grid_height) {
  return grid_width != 0 && grid_height != 0 && uint64_t(view_width) * across <= uint64_t(grid_width) + 80 &&
         uint64_t(view_height) * 2 <= uint64_t(grid_height) + 16;
}

// The write order (g_surface_write_seq) of the last draws into the target over the samples and into the view, and of the last
// write of the view; 'view_holds_clear': that last write was a clear of all of it. (A clear of a part after one of all of it: as
// port 76 had it.)
constexpr bool SampleGridIsNewer(uint64_t grid_drawn, uint64_t view_drawn, uint64_t view_written, bool view_holds_clear) {
  return grid_drawn > view_drawn && !(view_holds_clear && view_written > grid_drawn);
}

}  // namespace renut::gpu

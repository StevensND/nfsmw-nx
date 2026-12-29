// renut-ultimate: how many display refreshes a frame cap's frame takes on the refresh grid (display_sync.cpp), alone so
// that tools/tests/frame_cap_grid_test.cpp can check it.
// Port 741 (blacklight_reswitch, lemasterxar5, GPL-3.0; its 50 fps cap of 2026-12-08): the grid holds a frame a whole
// number of refreshes, so it can hold only the caps that divide the refresh rate (60, 30, 20, 15 at 60 Hz). Every other
// cap was rounded to the nearest of those: 35 and 40 ran at 30 frames a second, 45, 50 and 55 at 60.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace banjo::display_sync {

// The refreshes a frame of 'frame_ns' takes at a refresh of 'period_ns' (both above 0), at least 1; 0 when the cap is
// between two whole numbers of refreshes and 'timed' (display_sync_timed_caps): the caller's own timer paces it. A cap
// faster than the display keeps the grid (one refresh). 5 % of a refresh allows for a display at 59.94 Hz and for the
// period's measurement.
inline uint64_t CapRefreshes(uint64_t frame_ns, uint64_t period_ns, bool timed) {
  const double ratio = double(frame_ns) / double(period_ns);
  const uint64_t refreshes = std::max<uint64_t>(1, uint64_t(std::llround(ratio)));
  if (timed && ratio > 1.0 && std::abs(ratio - double(refreshes)) > 0.05)
    return 0;
  return refreshes;
}

// The frames a second of a game that presents every 'interval' (D3DPRESENT_INTERVAL_*: 1 one refresh, 2 two, 4 three, 8 four; anything
// else: at once) on the Xbox 360's 60 Hz; 0: nothing to pace. Port 1761 (svr2007-nx): 'one_refresh': one refresh is 60 too, for a
// display that need not be a 60 Hz one (a PC's). The Switch's is, and paces that itself.
constexpr int IntervalFps(uint32_t interval, bool one_refresh) {
  switch (interval) {
  case 1: return one_refresh ? 60 : 0;
  case 2: return 30;
  case 4: return 20;
  case 8: return 15;
  default: return 0;
  }
}

}  // namespace banjo::display_sync

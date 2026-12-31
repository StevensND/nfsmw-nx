// Port 1121 (Enslaved-NX's frame schedule, 2026-12-25, and Street12-NX's frame debt, 2026-12-24; both GPL-3.0; made one
// form here 2026-12-26): the frame cap's frames keep places on the refresh grid (display_sync.cpp, NextRelease).
//
// The limiter times each frame from the release before it, so a frame 4 ms late moves every later one 4 ms back and the time is
// never made up: frames of 33.3 ms on average showed 29.7 fps at a 30 cap (Enslaved), and at 57 fps a game still waited
// 97 ms a second in a 60 cap's limiter (Street12). The Switch's display shows the images in order, one a refresh: frames that
// catch up are all shown. Here every frame has a place, the one before it plus the cap's refreshes, on the grid: a frame up to
// 'catch_up' after its place goes at once and the next keeps its own; a later one gives up whole refreshes, no more than it must.
//
// Enslaved's form is for caps of two refreshes or more; Street12's for a cap of one, as a sum of time off the grid. This is
// Enslaved's rule for every cap. In a simulated game it repeats as few images as Enslaved's, and as Street12's but for a game
// over the cap's time (29.4 against 28.8 in 10 s; today's rule 37.1): tools/tests/frame_schedule_test.cpp.
#pragma once

#include <algorithm>
#include <cstdint>

namespace banjo::display_sync {

class FrameSchedule {
 public:
  struct Grid {
    uint64_t point = 0;   // a refresh plus the phase
    uint64_t period = 0;  // above 0
  };

  // The release of a frame that ended at 'now' (ns), 'refreshes' (1 or more) after the one before it. 'previous': the
  // caller's last release, 0 when it had none (the cap was off, or its own timer paced it). *late: it goes at once, after
  // its place. Never before 'now', never more than a frame and a refresh after it.
  uint64_t Next(uint64_t now, uint64_t previous, uint64_t refreshes, uint64_t catch_up, const Grid &grid, bool *late) {
    *late = false;
    const uint64_t frame = refreshes * grid.period;
    if (!previous || !due_ || refreshes != refreshes_) {
      due_ = Nearest(now, grid);
    } else {
      // The caller released later than told (the queue drain's one refresh more): the places move with it.
      const uint64_t moved = previous > released_ ? previous - released_ : 0;
      due_ = Nearest(due_ + moved + frame, grid);
    }
    refreshes_ = refreshes;
    if (due_ > now + frame + grid.period)
      due_ = Nearest(now, grid);  // a grid that jumped must not hold the game
    if (now > due_ + catch_up) {
      // Too late to make up: the first place that is not, but never one still to come (it would wait for a refresh it has
      // just missed: 20 fps at a 30 cap).
      const uint64_t behind = now - due_;
      due_ += std::min((behind - catch_up + grid.period - 1) / grid.period, behind / grid.period) * grid.period;
    }
    if (now > due_) {
      *late = true;
      return released_ = now;
    }
    return released_ = due_;
  }
  void Reset() { due_ = 0; }

 private:
  static uint64_t Nearest(uint64_t t, const Grid &grid) {
    const int64_t from = int64_t(t) - int64_t(grid.point), period = int64_t(grid.period), half = period / 2;
    return uint64_t(int64_t(grid.point) + (from >= 0 ? from + half : from - half) / period * period);
  }
  uint64_t due_ = 0;       // the last frame's place
  uint64_t released_ = 0;  // what Next gave last
  uint64_t refreshes_ = 0;
};

// The refreshes that repeated an image, with the images shown in order, one a refresh, as the Switch's display takes them
// (Street12-NX): the finished images not shown yet, and the refreshes that found none. The [display] line's older counts take the
// newest image ready as the one shown.
struct InOrderCount {
  uint64_t waiting = 0, repeats = 0, deepest = 0;
  void Refresh(uint64_t finished) {
    waiting = std::min<uint64_t>(waiting + finished, 3);  // (the swapchain's images)
    deepest = std::max(deepest, waiting);
    if (waiting)
      --waiting;
    else
      ++repeats;
  }
  void NewReport() { repeats = deepest = 0; }
};

}  // namespace banjo::display_sync

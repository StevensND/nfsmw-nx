/**
 * @file    renut_engine/pacing_margin.h
 * @brief   Port 1311 (PES18-NX's pes18_pacing_margin, JohnJames29, 2026-12-23): at a cap of one refresh (60 fps at 60 Hz) the releases
 *          are steered until the images are ready a given time before the display's refresh (display_sync.cpp, NextRelease).
 *
 * A late frame leaves the refresh grid, and each release after it is the one before plus a refresh (banjo_display_sync_no_late_snap). When
 * it ended in the second half of a refresh the releases never find the grid again: they stay at the place where the late frame ended.
 * Where that puts the images just at the refresh, a little jitter makes two of them ready in one refresh and none in the next: PES18-NX
 * counted 80 to 147 of 600 images a 10 s never shown, for minutes, at a full 60 fps.
 *
 * The margin is a place on a circle (the refresh), and averaged as one. The releases only ever move later, past the refresh when need be
 * (one image twice, once): sooner does nothing while the display's queue is full. A move of two refreshes that does not get there ends, and
 * the place it stands at is the target from then on.
 *
 * Tested by tools/tests/pacing_margin_test.cpp.
 */
#pragma once

#include <cmath>
#include <cstdint>

namespace banjo::display_sync {

class PacingMargin {
 public:
  static constexpr int64_t kStepNs = 100'000;     // a frame
  static constexpr double kStartMs = 4.5, kStopMs = 0.5;
  static constexpr uint32_t kOutFrames = 30;      // off for this long before a move: a wobble is left alone

  // An image shown at a refresh 'margin_ms' after its present, the refresh 'period_ms' long. The next releases are to be this much
  // later (ns, a frame).
  int64_t AtRefresh(double margin_ms, double period_ms, double target_ms) {
    if (!(period_ms > 1.0) || !std::isfinite(margin_ms) || !(target_ms >= 0))
      return 0;
    if (target_ms != asked_ms_)
      asked_ms_ = target_ms_ = target_ms;
    const double turn = 2.0 * 3.14159265358979 / period_ms;
    x_ += (std::cos(margin_ms * turn) - x_) / 8.0;
    y_ += (std::sin(margin_ms * turn) - y_) / 8.0;
    ms_ = std::atan2(y_, x_) / turn;
    if (ms_ < 0)
      ms_ += period_ms;
    const double off = std::remainder(ms_ - target_ms_, period_ms);
    out_ = std::abs(off) > kStartMs ? out_ + 1 : 0;
    if (std::hypot(x_, y_) < 0.5) {
      moving_ = false;  // scattered: frames slower than the display, nothing to steer
      target_ms_ = asked_ms_;
    } else if (!moving_) {
      if (out_ >= kOutFrames) {
        moving_ = true;
        steps_ = 0;
        ++moves_;
      }
    } else if (std::abs(off) < kStopMs) {
      moving_ = false;
    } else if (double(++steps_) * double(kStepNs) / 1e6 > 2 * period_ms) {
      moving_ = false;
      target_ms_ = ms_;
    }
    return moving_ ? kStepNs : 0;
  }
  double ms() const { return ms_; }
  bool moving() const { return moving_; }
  uint64_t moves() const { return moves_; }

 private:
  double x_ = 0, y_ = 0, ms_ = 0, asked_ms_ = -1, target_ms_ = 0;
  uint32_t out_ = 0, steps_ = 0;
  uint64_t moves_ = 0;
  bool moving_ = false;
};

}  // namespace banjo::display_sync

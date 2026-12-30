// Port 1765 (svr2007-nx, seaman-271, 2026-12-27; its svr_keep_speed, made general): a game that moves a fixed step a frame is slower when
// its frames are late. This keeps count of how far it is behind the clock, lets it go on without the limiter's wait until it has
// caught up, and once it is a whole step behind has a step played without its picture, never two in a row. A hitch
// (loading) is not made up for, and for a while after one every step is shown. The rule alone, without a clock:
// tools/tests/step_keeper_rule_test.cpp. Used by d3d/hooks/device.cpp (renut_keep_speed).
#pragma once

#include <algorithm>

namespace renut {

class StepKeeper {
public:
  static constexpr double kHitchSteps = 3.6;  // a step this long is a hitch (60 ms at 60 steps a second)
  static constexpr int kCalmSteps = 30;       // steps shown for certain after one, and at the start
  static constexpr double kSlackMs = 0.05;    // a step: a display a little slower than its name (59.94 Hz) is no debt
  static constexpr double kMostSteps = 3.0;   // no more is made up for

  // Before the limiter: whether its wait is left out, 'since_ms' after the last release.
  bool Late(double since_ms, double step_ms) const { return behind_ms_ + since_ms - step_ms >= 1.0; }
  // At a release, 'took_ms' after the one before: whether the step that begins goes without its picture.
  bool Release(double took_ms, double step_ms) {
    if (!(took_ms >= 0.0) || took_ms > kHitchSteps * step_ms)
      behind_ms_ = 0.0, calm_ = kCalmSteps;
    else
      behind_ms_ = std::clamp(behind_ms_ + took_ms - step_ms - kSlackMs, 0.0, kMostSteps * step_ms);
    if (calm_ > 0)
      --calm_;
    unseen_ = !unseen_ && calm_ == 0 && behind_ms_ >= step_ms;
    return unseen_;
  }
  void Reset() { *this = StepKeeper(); }
  double behind_ms() const { return behind_ms_; }

private:
  double behind_ms_ = 0.0;
  int calm_ = kCalmSteps;
  bool unseen_ = false;
};

}  // namespace renut

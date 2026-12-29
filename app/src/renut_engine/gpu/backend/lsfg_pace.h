// Port 2006 (scconv-nx, 2026-12-26, "make it a dynamic generator that does not depend on a fixed base"; splatterhouse-nx, youlaX, its hold;
// GPL-3.0): which images a real frame's job shows with renut_lsfg_mode 4, from how long the game's real frames take now, whatever that is.
//
// The display takes an image every refresh (60 a second). A real frame's job covers the span from the real frame before
// it (0) to itself (1), 'd' refreshes long. The refreshes that fall into the span are filled one by one: a refresh at
// 'o' refreshes into it shows the generated picture of time o / d, or the real frame at its end. What the span has over
// after its last refresh is carried into the next one, so the pictures' times advance evenly at any rate of the game:
// at 30 real frames a second one generated picture at 1/2 and the real frame (30 x2's own two images), at 24 pictures at
// 0.4, 0.8 | 0.2, 0.6, 1.0, at 20 two generated ones at 1/3 and 2/3 and the real frame. No rate is held.
//
// No deko3d here: tools/tests/lsfg_pace_test.cpp builds it on the PC.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace renut::gpu::lsfg_pace {

inline constexpr uint32_t kMaxGenerated = 3;
inline constexpr double kRefreshNs = 1e9 / 60.0;

struct Plan {
  uint32_t generated = 0;            // pictures to generate, shown in order
  float time[kMaxGenerated] = {};    // each one's time between the real frame before (0) and this one (1)
  bool real = true;                  // the real frame shown after them
  double step_ns = kRefreshNs;       // from one image to the next
};

class Pacer {
 public:
  void Reset() { ema_ns_ = 0; carry_ = 0; }
  double IntervalNs() const { return ema_ns_; }

  // One real frame: 'interval_ns' since the one before, of which 'waited_ns' went by waiting for the presents (time the
  // game did not need: without this a rate held down by the presents would be taken for the game's own, and kept).
  // 'floor_ns': the shortest the game's frame can be (its frame cap; 0: none). 'max_generated': 1 to kMaxGenerated.
  // 'held_refreshes' (splatterhouse-nx): the refreshes a frame takes at the rate the game is held to (2: 30; 0: not
  // held). Within 12 % of it the plan is that rate's own, so one late frame never drops a real picture.
  Plan Next(double interval_ns, double waited_ns, double floor_ns, uint32_t max_generated, uint32_t held_refreshes = 0) {
    max_generated = std::clamp(max_generated, 1u, kMaxGenerated);
    floor_ns = std::min(floor_ns, 250e6);
    const double own = std::clamp(interval_ns - std::max(0.0, waited_ns), std::max(floor_ns, 1e6), 250e6);
    // An average that follows a lasting change in a few frames and one odd frame only a little.
    ema_ns_ = ema_ns_ > 0 ? ema_ns_ * 0.8 + std::clamp(own, ema_ns_ * 0.5, ema_ns_ * 2.0) * 0.2 : own;

    Plan plan;
    double d = ema_ns_ / kRefreshNs;
    if (d < 1.2) {  // about the display's own rate: nothing fits between
      carry_ = 0;
      return plan;
    }
    // A whole number of refreshes, nearly: taken as that, so that a steady 30 or 20 keeps the same places.
    const bool at_held = held_refreshes > 1 && std::abs(d - held_refreshes) < 0.12 * held_refreshes;
    const double whole = at_held ? double(held_refreshes) : std::round(d);
    if (at_held || std::abs(d - whole) < 0.08 * whole) {
      d = whole;
      // and a place left over from another rate is let go in small steps, to the nearer end
      carry_ = carry_ < 0.5 ? std::max(0.0, carry_ - 0.08) : carry_ + 0.08;
      if (carry_ >= 1.0)
        carry_ = 0;
    }
    // Slower than the images there are: they share the span evenly, each longer than a refresh.
    const double most = double(max_generated + 1);
    double unit = 1.0;
    if (d > most) {
      unit = d / most;
      carry_ = 0;
      plan.step_ns = unit * kRefreshNs;
    }
    double at = unit - carry_;  // the first refresh of this span, in (0, unit]
    plan.real = false;
    uint32_t images = 0;
    while (at <= d + 1e-6 && images <= max_generated) {
      const bool last = at + unit > d + 1e-6 || images == max_generated;
      // The span's last refresh within a third of one of its end shows the real frame: sharper, and nothing to generate.
      if (last && (d - at < 0.34 || images == max_generated)) {
        plan.real = true;
      } else {
        plan.time[plan.generated++] = float(std::clamp(at / d, 0.02, 0.98));
      }
      ++images;
      at += unit;
    }
    carry_ = std::clamp(d - (at - unit), 0.0, 0.999);
    if (images == 0) {  // (a span shorter than what was carried: not with d >= 1.2, but the job must show something)
      plan.real = true;
      carry_ = 0;
    }
    return plan;
  }

 private:
  double ema_ns_ = 0;  // the game's own frame time
  double carry_ = 0;   // refreshes from the last image shown to the end of its span, in [0, 1)
};

}  // namespace renut::gpu::lsfg_pace

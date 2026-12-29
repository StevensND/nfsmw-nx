/**
 * @file    renut_engine/gpu/render/dynamic_spike_rule.h
 * @brief   Port 1072 (smwos-nx, 2026-12-26; its smwos_dynamic_spike_ms): the spike watch of dynamic resolution.
 *
 * The controller steps down on a moving average, seconds after the last change: a scene whose GPU time doubles at once (an
 * explosion, a cut) drops frames until the average gets there. With renut_dynamic_spike_ms two frames in a row over it (one
 * alone is a hitch, not a scene) take the height to the lowest step, and no step goes up until renut_dynamic_spike_hold_s after
 * the last such pair. The state is the caller's and starts again with the controller (a change of mode, dynamic resolution
 * switched on): the peer's was kept across them. tools/tests/dynamic_spike_rule_test.cpp checks it.
 */
#pragma once

#include <algorithm>

namespace renut::gpu {

// The least time at a height before a spike changes it: the frames measured are then that height's own.
constexpr double kSpikeStepSeconds = 0.25;

struct SpikeWatch {
  double last_ms = 0.0;      // the frame before's GPU time, 0 for none
  double last_spike_s = 0.0;  // when the last spike was seen
  bool seen = false;         // whether there was one since the last reset

  void Reset() { *this = SpikeWatch{}; }

  // One frame of 'gpu_ms' at 'now_s': whether it makes a spike. 'limit_ms' 0: off (nothing is kept). A frame time under
  // 'budget_ms' (the CPU side's when that is longer) is no spike: fewer pixels would not make that frame shorter.
  bool Note(double limit_ms, double gpu_ms, double budget_ms, double now_s) {
    if (!(limit_ms > 0.0)) {
      Reset();
      return false;
    }
    const bool spike = std::min(gpu_ms, last_ms) > std::max(limit_ms, budget_ms);
    last_ms = gpu_ms;
    if (spike) {
      last_spike_s = now_s;
      seen = true;
    }
    return spike;
  }
  // Whether a step up waits.
  bool Held(double hold_s, double now_s) const { return seen && now_s - last_spike_s < hold_s; }
};

} // namespace renut::gpu

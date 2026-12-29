/**
 * @file    renut_engine/gpu/render/dynamic_steps_rule.h
 * @brief   Dynamic resolution's heights between a range's ends (banjo-nx, sasrt-nx), and port 1077 (Enslaved-NX, 2026-12-26;
 *          renut_dynamic_code_per_step): no more of them than there are scale codes to hold them.
 *
 * A render target belongs to a scale code. 720 lines are code 0 and 1080 code 2; every other height takes one of the two
 * settable codes (4 and 6), and a height that takes a code from another has the other's targets made again (CodeForHeightLocked):
 * 45-106 ms a time on Enslaved's console, once a second in a fight, with seven heights in the range. With at most two heights
 * that are neither 720 nor 1080 each keeps its code and its targets (port 593, renut_dynamic_keep_sets), and a step is free
 * after the first time. tools/tests/dynamic_steps_rule_test.cpp checks it.
 */
#pragma once

#include <algorithm>
#include <cstdint>

namespace renut::gpu {

constexpr int kSettableScaleCodes = 2;

// Whether a height needs a settable code.
constexpr bool NeedsSettableCode(int32_t height) { return height != 720 && height != 1080; }

// The heights of a range (low < high), lowest first, into out[max]: the ends and up to 'between' heights between them, evenly
// spaced and rounded to 'grid' lines. 'code_per_step': only as many as leave each height a code of its own; 720 is one of them
// when it lies inside the range (it needs none). Returns how many (2 at least, max at most).
constexpr int DynamicStepHeights(int32_t low, int32_t high, int between, int32_t grid, bool code_per_step, int32_t *out,
                                 int max) {
  int n = 0;
  out[n++] = low;
  const bool holds_720 = low < 720 && 720 < high;
  if (code_per_step) {
    const int free_codes =
        std::max(0, kSettableScaleCodes - int(NeedsSettableCode(low)) - int(NeedsSettableCode(high)));
    between = std::min(between, free_codes + int(holds_720));
  }
  // The evenly spaced height nearest to 720 becomes 720.
  int at_720 = 0;
  if (code_per_step && holds_720) {
    int32_t best = INT32_MAX;
    for (int i = 1; i <= between; ++i) {
      const int32_t h = low + (high - low) * i / (between + 1);
      const int32_t off = h > 720 ? h - 720 : 720 - h;
      if (off < best) {
        best = off;
        at_720 = i;
      }
    }
  }
  for (int i = 1; i <= between && n < max - 1; ++i) {
    const int32_t h = i == at_720 ? 720 : (low + (high - low) * i / (between + 1) + grid / 2) / grid * grid;
    if (h > out[n - 1] && h < high)
      out[n++] = h;
  }
  out[n++] = high;
  return n;
}

} // namespace renut::gpu

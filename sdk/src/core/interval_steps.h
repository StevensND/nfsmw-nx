/**
 * Port 1673 (2026-12-27; idea 7741): when an interval's next call is due, in the counter's ticks: the interval after the one before,
 * whatever that one's lateness; more than a second behind, the first of the same steps that lies ahead (timer_queue.cpp's
 * rule for a repeating timer: the console slept). tools/tests/interval_steps_test.cpp.
 */
#pragma once

#include <cstdint>

namespace rex::thread::detail {

struct IntervalSteps {
  uint64_t interval;  // ticks, more than 0
  uint64_t second;    // ticks
  constexpr uint64_t Next(uint64_t due, uint64_t now) const {
    due += interval;
    if (int64_t(now - due) > int64_t(second)) [[unlikely]]
      due += ((now - due) / interval + 1) * interval;
    return due;
  }
};

}  // namespace rex::thread::detail

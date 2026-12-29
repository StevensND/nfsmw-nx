/**
 * @file    gpu/stage_late.h
 * @brief   Port 1310 (PES18-NX, JohnJames29, 2026-12-27): how late the deko3d command stage's thread gets its core back after a
 *          sleep (banjo_renut_record.cpp Worker). PES 2018's freezes of 200 to 800 ms were the render thread waiting for a present the
 *          stage had not made: its thread slept 200 us and then did not run, with next to no CPU time of the game's own on that core.
 *          Tested by tools/tests/stage_late_test.cpp.
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace banjo::renut_gpu {

// Written by the stage's thread, taken by the one that logs.
struct StageLate {
  struct Counts {
    uint64_t sleeps = 0, over_2ms = 0, over_16ms = 0, over_100ms = 0, late_us = 0, worst_us = 0;
  };

  // A sleep of 'asked_us' that took 'took_us'. The kernel's own lateness (tens of microseconds) is not counted.
  void Note(int64_t asked_us, int64_t took_us) {
    sleeps_.fetch_add(1, std::memory_order_relaxed);
    const int64_t late = took_us - asked_us;
    if (late < 2000) [[likely]]
      return;
    over_2ms_.fetch_add(1, std::memory_order_relaxed);
    if (late >= 16000) over_16ms_.fetch_add(1, std::memory_order_relaxed);
    if (late >= 100000) over_100ms_.fetch_add(1, std::memory_order_relaxed);
    late_us_.fetch_add(uint64_t(late), std::memory_order_relaxed);
    uint64_t worst = worst_us_.load(std::memory_order_relaxed);
    while (uint64_t(late) > worst && !worst_us_.compare_exchange_weak(worst, uint64_t(late), std::memory_order_relaxed)) {
    }
  }

  // What there was since the last take.
  Counts Take() {
    Counts c;
    c.sleeps = sleeps_.exchange(0, std::memory_order_relaxed);
    c.over_2ms = over_2ms_.exchange(0, std::memory_order_relaxed);
    c.over_16ms = over_16ms_.exchange(0, std::memory_order_relaxed);
    c.over_100ms = over_100ms_.exchange(0, std::memory_order_relaxed);
    c.late_us = late_us_.exchange(0, std::memory_order_relaxed);
    c.worst_us = worst_us_.exchange(0, std::memory_order_relaxed);
    return c;
  }

 private:
  std::atomic<uint64_t> sleeps_{0}, over_2ms_{0}, over_16ms_{0}, over_100ms_{0}, late_us_{0}, worst_us_{0};
};

}  // namespace banjo::renut_gpu

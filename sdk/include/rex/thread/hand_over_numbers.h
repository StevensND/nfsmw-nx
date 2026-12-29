/**
 * @file        rex/thread/hand_over_numbers.h
 *
 * @brief       The numbers of the convoy meter (port 1170, rex/system/barging_lock.h) for one critical section. Port 1913 (host code
 *              round, 2026-12-28): a struct of its own, because they stand in the word of the event the section's threads sleep on
 *              (rex/thread/event_word.h), on the cache line both threads of a hand-over need anyway. In a table of their own they were one
 *              more line that went from core to core at every hand-over, there and back.
 *              Written by the section's owner of the moment: the time before the wake, the rest after it.
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace rex::thread {

struct HandOverReport {
  uint32_t count = 0;
  int64_t lost_ns = 0, worst_ns = 0;
};

struct HandOverNumbers {
  static constexpr int64_t kWindowNs = 10'000'000'000;
  static constexpr int64_t kConvoyNs = 500'000'000;  // in one window
  static constexpr uint32_t kConvoyCount = 50;

  std::atomic<int64_t> handed_at{0}, opened{0}, lost_ns{0}, worst_ns{0};
  std::atomic<uint32_t> count{0};
  std::atomic<bool> told{false};

  void Handed(int64_t now) {
    if (opened.load(std::memory_order_relaxed) == 0) [[unlikely]]  // the first one: its window begins here
      opened.store(now, std::memory_order_relaxed);
    handed_at.store(now, std::memory_order_relaxed);
  }
  void Open(int64_t now) {
    opened.store(now, std::memory_order_relaxed);
    count.store(0, std::memory_order_relaxed);
    lost_ns.store(0, std::memory_order_relaxed);
    worst_ns.store(0, std::memory_order_relaxed);
  }
  // True once: the section has a convoy; `out` says what the window showed (and is left alone otherwise).
  [[gnu::always_inline]] inline bool Taken(int64_t now, HandOverReport& out) {
    const int64_t at = handed_at.load(std::memory_order_relaxed);
    if (at == 0 || now < at) return false;
    handed_at.store(0, std::memory_order_relaxed);
    if (now - opened.load(std::memory_order_relaxed) > kWindowNs) [[unlikely]]
      Open(now);
    const int64_t lost = now - at;
    const uint32_t times = count.load(std::memory_order_relaxed) + 1;
    const int64_t sum = lost_ns.load(std::memory_order_relaxed) + lost;
    if (lost > worst_ns.load(std::memory_order_relaxed)) worst_ns.store(lost, std::memory_order_relaxed);
    count.store(times, std::memory_order_relaxed);
    lost_ns.store(sum, std::memory_order_relaxed);
    if (times < kConvoyCount || sum < kConvoyNs) [[likely]]
      return false;
    return Convoy(out);
  }
  [[gnu::cold, gnu::noinline]] bool Convoy(HandOverReport& out) {
    if (told.exchange(true, std::memory_order_relaxed)) return false;
    out = {count.load(std::memory_order_relaxed), lost_ns.load(std::memory_order_relaxed), worst_ns.load(std::memory_order_relaxed)};
    return true;
  }
};

}  // namespace rex::thread

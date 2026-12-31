// Port 1243 (nfsmw-nx, StevensND, 2026-12-26): the presents of the last second, counted up to now.
// Status Monitor showed the presents of a whole second that had passed, and an average of ten single present intervals: presents
// come in bursts, so it read 30 in a slow stretch, 16 in a fast one, and up to a second late. One writer (the ring thread, at each
// present) and any reader (the profiler or overlay thread); a slot written while it is read is off by one present at most.
// Header only: tools/tests/present_window_test.cpp checks it on the host.
#pragma once

#include <atomic>
#include <cstdint>

namespace rex::ui {

class PresentWindow {
 public:
  static constexpr uint32_t kSlots = 256;  // more than the overlay's 255 frames a second

  void Add(uint64_t now) {
    const uint32_t n = count_.load(std::memory_order_relaxed);
    ticks_[n % kSlots].store(now, std::memory_order_relaxed);
    count_.store(n + 1, std::memory_order_release);
  }

  // Presents in (now - freq, now], at most 255.
  uint32_t LastSecond(uint64_t now, uint64_t freq) const {
    const uint32_t n = count_.load(std::memory_order_acquire);
    const uint32_t have = n < kSlots ? n : kSlots;
    uint32_t in = 0;
    for (uint32_t k = 1; k <= have; ++k) {  // newest first
      const uint64_t t = ticks_[(n - k) % kSlots].load(std::memory_order_relaxed);
      if (now > t && now - t >= freq) break;
      ++in;
    }
    return in < 255 ? in : 255;
  }

 private:
  std::atomic<uint64_t> ticks_[kSlots]{};
  std::atomic<uint32_t> count_{0};
};

}  // namespace rex::ui

#pragma once
// Port 1213 (fh1-nx, KazekiKitten, GPL-3.0-or-later, 2026-12-26; its Reintento): when frame generation is tried again after
// its memory could not be had. Pure: tools/tests/lsfg_retry_test.cpp.
#include <algorithm>
#include <atomic>
#include <cstdint>

namespace renut::gpu::lsfg_retry {

// 5 seconds after the first shortage, then 10, 20, 40, and every 60 from there: memory comes back when a race or a level
// ends, and a try costs a few hundred milliseconds of the shader cache. Two minutes without one start again at 5.
// Short comes from the thread that makes the frames; Waiting and Forget from the one that plans them.
class Retry {
 public:
  static constexpr uint64_t kSecond = 1'000'000'000ull, kCalm = 120 * kSecond;

  // A try found no memory at 'now' (ns): the seconds until the next.
  uint32_t Short(uint64_t now) {
    const uint64_t last = until_.load(std::memory_order_relaxed);
    uint32_t times = times_.load(std::memory_order_relaxed);
    times = last && now < last + kCalm ? std::min(times + 1, kMost) : 1u;
    const uint32_t seconds = std::min(60u, 5u << (times - 1));
    times_.store(times, std::memory_order_relaxed);
    until_.store(now + seconds * kSecond, std::memory_order_release);
    return seconds;
  }
  bool Waiting(uint64_t now) const {
    const uint64_t until = until_.load(std::memory_order_acquire);
    return until && now < until;
  }
  // Frame generation was turned off: turned on again, it is tried at once.
  void Forget() {
    if (until_.load(std::memory_order_relaxed))
      until_.store(0, std::memory_order_release);
  }

 private:
  static constexpr uint32_t kMost = 5;  // 5 << 4 is past the 60 already
  std::atomic<uint64_t> until_{0};
  std::atomic<uint32_t> times_{0};
};

}  // namespace renut::gpu::lsfg_retry

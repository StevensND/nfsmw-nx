// Port 1695 (host code round, 2026-12-27): clock.cpp's divisions by a number that is known long before (port 48's, idea 6646's), where a
// test can reach them (tools/tests/clock_divide_test.cpp).
#pragma once

#include <cstdint>
#include <limits>

#include <rex/math.h>

namespace rex::chrono {

// rr6-nx (2026-11-08): floor(x / den) by a multiply. The A57's 64-bit divide (up to about 40 cycles) sat on the
// chain every time-base read waits on (125/48 here: 50 MHz guest, 19.2 MHz host). With r = floor(2^64 / den),
// floor(x * r / 2^64) is floor(x / den) or one less (x < 2^64): one compare of the remainder fixes it. Exact.
[[gnu::always_inline]] inline uint64_t DivideBy(uint64_t den, [[maybe_unused]] uint64_t recip, uint64_t x) {
#if defined(__SIZEOF_INT128__)
  if (recip) [[likely]] {
    uint64_t q = uint64_t((static_cast<unsigned __int128>(x) * recip) >> 64);
    if (x - q * den >= den) ++q;
    return q;
  }
#endif
  return x / den;
}
// floor(2^64 / den) in 64-bit arithmetic: 2^64 = (2^64 - 1) + 1. (A 128-bit divide needs __udivti3, which the PC
// build's clang on Windows does not link.)
inline uint64_t ReciprocalOf(uint64_t den) {
#if defined(__SIZEOF_INT128__)
  if (den < 2) return 0;
  const uint64_t all = std::numeric_limits<uint64_t>::max();
  return all / den + (all % den == den - 1 ? 1 : 0);
#else
  (void)den;
  return 0;
#endif
}

// Port 1465 (idea 6646): guest ticks to the guest's 100 ns, 10000000 / guest_tick_frequency_ in lowest terms: a loop of
// divisions at every read, now once a frequency (set at start, before the guest runs).
// Port 1695 (host code round, 2026-12-27): and with the reciprocals (DivideByDen's): the 1 ms timer behind the guest's tick count divided
// twice at each of its 1,000 ticks a second, by the ratio and then by 10,000. floor(floor(x / a) / b) is floor(x / (a * b)): one multiply.
struct SystemTimeRatio {
  uint64_t numerator = 10000000;  // 100ns/10MHz resolution
  uint64_t denominator = 1;
  uint64_t recip = 0;
  uint64_t ms_denominator = 0, ms_recip = 0;  // (0: two divisions)
  explicit SystemTimeRatio(uint64_t frequency) : denominator(frequency) {
    reduce_fraction(numerator, denominator);
    recip = ReciprocalOf(denominator);
    if (denominator <= std::numeric_limits<uint64_t>::max() / 10000) {
      ms_denominator = denominator * 10000;
      ms_recip = ReciprocalOf(ms_denominator);
    }
  }
  uint64_t Offset(uint64_t ticks) const { return DivideBy(denominator, recip, ticks * numerator); }
  uint64_t Millis(uint64_t ticks) const {
    return ms_denominator ? DivideBy(ms_denominator, ms_recip, ticks * numerator) : Offset(ticks) / 10000;
  }
};

}  // namespace rex::chrono

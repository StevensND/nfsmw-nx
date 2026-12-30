// Port 1851 (memory round 3, 2026-12-28): the clock of the core that asks, in MHz, by the core itself: 16,384 additions that hang on each other, one a cycle, by the
// system's counter. 16 us at 1020 MHz, 8 at 1963; nothing makes the chain faster and an interrupt or another thread makes it slower, so the best of two tries
// counts. No service is asked and nothing is set.
#pragma once
#include <cstdint>

namespace rex {
#if defined(__aarch64__)
[[gnu::noinline]] inline uint32_t CoreMhz() {
  uint64_t best = ~0ull, freq;
  __asm__("mrs %0, cntfrq_el0" : "=r"(freq));
  for (int k = 0; k < 2; ++k) {
    uint64_t from, to, turns = 1024, sum = 0;
    __asm__ __volatile__(
        "isb\n\tmrs %0, cntpct_el0\n\tisb\n"
        "1:\n\t.rept 16\n\tadd %3, %3, #1\n\t.endr\n\tsubs %2, %2, #1\n\tb.ne 1b\n\t"
        "add %3, %3, %2\n\tisb\n\tmrs %1, cntpct_el0"
        : "=&r"(from), "=&r"(to), "+&r"(turns), "+&r"(sum)
        :
        : "cc");
    if (to - from < best) best = to - from;
  }
  return best ? uint32_t(16384 * freq / best / 1000000) : 0;
}
#else
extern uint32_t g_core_mhz;  // (the tests')
inline uint32_t CoreMhz() { return g_core_mhz; }
#endif
}  // namespace rex

/**
 * Port 1694 (host code round, 2026-12-27): a clock for "has this much time gone by?", asked often and answered by a difference: the
 * counter as the hardware has it. On the Switch one register read (19.2 MHz; libnx's armGetSystemTick) where std::chrono's clock is a
 * call, a multiplication and an addition more; steady_clock's nanoseconds elsewhere. Not a time to print, to keep or to compare with another
 * clock's.
 */
#pragma once

#include <cstdint>

#include <rex/platform.h>

#if !(REX_PLATFORM_SWITCH && defined(__aarch64__))
#include <chrono>
#endif

namespace rex::chrono {

#if REX_PLATFORM_SWITCH && defined(__aarch64__)
[[gnu::always_inline]] inline uint64_t RawTicks() {
  uint64_t ticks;
  __asm__ __volatile__("mrs %0, cntpct_el0" : "=r"(ticks));
  return ticks;
}
constexpr uint64_t RawTicksOfMs(uint64_t ms) { return ms * 19200; }
#else
inline uint64_t RawTicks() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
constexpr uint64_t RawTicksOfMs(uint64_t ms) { return ms * 1000000; }
#endif

}  // namespace rex::chrono

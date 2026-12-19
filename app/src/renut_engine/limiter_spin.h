// Port 698 (Street12-NX v0.91.0, commit 0981a6ca, GPL-3.0; "cut 65k/s frame-limiter spin yields"): the frame limiter's last
// stretch before its release. The base sleeps to 400 us before the release and then calls std::this_thread::yield() in a loop:
// on Horizon each yield is a kernel call (svcSleepThread(-1)), 65,000 a second at a 30 fps cap. With renut_limiter_spin_hint
// the stretch is 50 us and a spin is the CPU's own yield hint (ARM `yield`), no kernel call. Off: as before (the sleeps'
// overshoot on Horizon can be over 50 us, so a release can come later than the base's: measured on one game only).
#pragma once

#include <chrono>
#include <thread>

#include <rex/cvar.h>

REXCVAR_DECLARE(bool, renut_limiter_spin_hint);  // katamari_keys.cpp

namespace renut::limiter {

// Read once.
inline bool SpinHintOn() {
  static const bool on = REXCVAR_GET(renut_limiter_spin_hint);
  return on;
}
// How far before the release the limiter stops sleeping.
inline std::chrono::microseconds Tail(bool hint) {
  return std::chrono::microseconds(hint ? 50 : 400);
}
// One spin step of the tail.
inline void SpinPause(bool hint) {
  if (hint) {
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(_M_X64)
    __builtin_ia32_pause();
#else
    std::this_thread::yield();
#endif
  } else {
    std::this_thread::yield();
  }
}

}  // namespace renut::limiter

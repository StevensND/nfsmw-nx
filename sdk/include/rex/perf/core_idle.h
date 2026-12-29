#pragma once
// Port 1223 (the idea of fh1-nx, KazekiKitten, 832b3e78, 2026-12-26): how much of a core nobody used, from two readings of
// the kernel's idle counter. A core that is full and threads that wait for each other look the same in the threads' CPU
// times; this tells them apart.
#include <cstdint>

namespace rex {

struct CoreIdle {
  uint64_t idle = 0, at = 0;  // the last reading: idle ticks, and when

  // The share in per cent since the last reading, and keeps this one. Negative: no interval yet, or no new reading.
  double Take(uint64_t idle_now, uint64_t at_now) {
    const uint64_t idle_was = idle, at_was = at;
    if (at_now <= at_was) return -1.0;
    idle = idle_now;
    at = at_now;
    if (at_was == 0 || idle_now < idle_was) return -1.0;
    const double share = 100.0 * double(idle_now - idle_was) / double(at_now - at_was);
    return share > 100.0 ? 100.0 : share;  // (the two are not read in the same instant)
  }
};

}  // namespace rex

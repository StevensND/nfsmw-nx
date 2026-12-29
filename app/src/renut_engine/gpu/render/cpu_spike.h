// Port 1190 (mf2_nx, MasaGratoR, 2026-12-10; taken 2026-12-26): renut_diag_cpu_spike_ms, a CPU stall made on demand, to look at
// what a real one (a shader compile, a load) does to the picture and to the dynamic resolution; the 12 frames after each logged.
#pragma once

#include <atomic>
#include <cstdint>

namespace renut::gpu::cpu_spike {

extern std::atomic<int8_t> g_on;  // LatchedFlag's slot
bool OnFirst();
inline bool On() {  // (port 1429: the slot's test in line, -1: the key was read and is 0)
  return g_on.load(std::memory_order_relaxed) != -1 && OnFirst();
}
void AtSwapSlow();
void InFrameSlow();
void AfterPresentSlow(uint64_t swap);

inline void AtSwap() {  // the game thread, at its Swap
  if (On()) [[unlikely]]
    AtSwapSlow();
}
inline void InFrame() {  // the render thread, at a resolve: in the middle of a frame
  if (On()) [[unlikely]]
    InFrameSlow();
}
inline void AfterPresent(uint64_t swap) {  // the render thread, a frame's end
  if (On()) [[unlikely]]
    AfterPresentSlow(swap);
}

// The next spike's time: the first is a whole interval after the start.
struct Timer {
  std::atomic<int64_t> next{0};
  bool Due(int64_t now, int64_t every) {
    int64_t n = next.load(std::memory_order_relaxed);
    if (!n) {
      next.store(now + every, std::memory_order_relaxed);
      return false;
    }
    return now >= n && next.compare_exchange_strong(n, now + every, std::memory_order_relaxed);
  }
};

}  // namespace renut::gpu::cpu_spike

// Port 1190 (mf2_nx, MasaGratoR, 2026-12-10): see cpu_spike.h.
#include "renut_engine/gpu/render/cpu_spike.h"

#include <algorithm>
#include <chrono>

#include <rex/cvar.h>
#include <rex/latched_switch.h>

#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/surfaces.h"

REXCVAR_DEFINE_INT32(renut_diag_cpu_spike_ms, 0, "Renut/Diagnostics",
                     "Diagnostic (mf2_nx): this many ms of busy work on a thread every renut_diag_cpu_spike_every seconds, as "
                     "a shader compile or a load makes; the 12 frames after each are logged ([spike]). 0: none. Read at start")
    .range(0, 2000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_diag_cpu_spike_every, 5, "Renut/Diagnostics",
                     "renut_diag_cpu_spike_ms: the seconds between two spikes. Read at start")
    .range(1, 600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_diag_cpu_spike_thread, 1, "Renut/Diagnostics",
                     "renut_diag_cpu_spike_ms: where. 0 the game's thread at its Swap, 1 the render thread in the middle of a "
                     "frame (at a resolve). Read at start")
    .range(0, 1)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu::cpu_spike {

std::atomic<int8_t> g_on{0};

namespace {
using Clock = std::chrono::steady_clock;
Timer g_timer;
std::atomic<int> g_frames_left{0};
std::atomic<uint32_t> g_count{0};

void Run(int thread, const char *where) {
  static const int ms = REXCVAR_GET(renut_diag_cpu_spike_ms);
  static const int on_thread = REXCVAR_GET(renut_diag_cpu_spike_thread);
  static const int64_t every = int64_t(std::max(1, int(REXCVAR_GET(renut_diag_cpu_spike_every)))) * 1000;
  if (thread != on_thread ||
      !g_timer.Due(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(), every))
    return;
  RGPU_INFO("[spike] {}: {} ms of busy work on {}", g_count.fetch_add(1, std::memory_order_relaxed) + 1, ms, where);
  g_frames_left.store(12, std::memory_order_relaxed);
  const auto until = Clock::now() + std::chrono::milliseconds(ms);
  while (Clock::now() < until) {
  }
}
}  // namespace

[[gnu::cold]] bool OnFirst() {
  return ::rex::LatchedFlag(g_on, [] { return REXCVAR_GET(renut_diag_cpu_spike_ms) > 0; });
}

void AtSwapSlow() { Run(0, "the game's thread, at its Swap"); }
void InFrameSlow() { Run(1, "the render thread, in a frame"); }

void AfterPresentSlow(uint64_t swap) {
  static Clock::time_point last;
  const auto now = Clock::now();
  if (const int left = g_frames_left.load(std::memory_order_relaxed); left > 0) {
    g_frames_left.store(left - 1, std::memory_order_relaxed);
    RGPU_INFO("[spike] swap {} presented, {:.1f} ms after the one before; the 3D at {:.3f}x", swap,
              std::chrono::duration<double, std::milli>(now - last).count(), ResolutionScale().Factor());
  }
  last = now;
}

}  // namespace renut::gpu::cpu_spike

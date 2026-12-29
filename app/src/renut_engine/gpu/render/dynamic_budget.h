#pragma once
// Port 1215 (fh1-nx, KazekiKitten, 2026-12-26; its EstimatedGpuOverheadMs in GobernarResolucion): frame generation's
// part of the GPU's frame, for dynamic resolution. The governor's time a frame is the game's own lists'; the generator's
// chain follows them on the same queue and the generated frame goes out on the present queue (2.5 to 6 ms a real frame),
// and the governor never saw them: at a budget of a whole 30 fps frame it kept a height whose frame no longer fitted, and
// the real frames fell under the pace the generated ones stand on.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>

namespace renut::dynamic_budget {

// lsfg_present.cpp writes it (the queue's thread the chain's time, the present thread the shown pictures'); one reader.
struct FrameGeneration {
  std::atomic<float> chain_ms{0.0f}, shown_ms{0.0f};  // moving averages; 0: none measured yet
  std::atomic<int32_t> pace_fps{0};                   // the real frames a second it holds the game at
  std::atomic<int64_t> last_ns{0};                    // steady_clock at its last real frame
};
inline FrameGeneration g_frame_generation;

inline int64_t SteadyNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// One measured time into its moving average. A time that cannot be one of these (the reports of two jobs mixed, or none
// written) is left out.
inline float Smooth(float was, double ms) {
  if (!(ms > 0.0) || !(ms < 50.0))
    return was;
  return was > 0.0f ? was * 0.85f + float(ms) * 0.15f : float(ms);
}

// Its GPU time a real frame, or 0 when it has not run for a quarter of a second (off, its menu open, a shortage) or is
// not measured yet.
inline double RunningMs(const FrameGeneration &g, int64_t now_ns) {
  const int64_t last = g.last_ns.load(std::memory_order_relaxed);
  if (last == 0 || now_ns - last > 250'000'000)
    return 0.0;
  const float chain = g.chain_ms.load(std::memory_order_relaxed);
  return chain > 0.0f ? double(chain) + double(g.shown_ms.load(std::memory_order_relaxed)) : 0.0;
}

// The game's part of a real frame: the budget, or the frame the generator holds the game at when that is longer (a 60 fps
// game held at 30, the 25 and 20 fps modes), less the generator's time. Never under 10 ms (the key's own low end) unless
// the budget itself is.
inline double BudgetLess(double budget_ms, int32_t pace_fps, double generation_ms) {
  if (!(generation_ms > 0.0))
    return budget_ms;
  const double frame_ms = pace_fps > 0 ? 1000.0 / double(pace_fps) : 0.0;
  return std::max(std::max(budget_ms, frame_ms) - std::min(generation_ms, 20.0), std::min(budget_ms, 10.0));
}

// Port 1224 (fh1-nx, KazekiKitten, 2026-12-26; fh1_dk_dr.h's Prevision, PresupuestoEfectivo and NuevaEspera): two things its
// console logs showed about a governor of this kind (both off until a game's own numbers are known).

// 1. How much of the GPU's time follows the pixels (renut_dynamic_pixel_share, 1 here = all of it, as before). In its races it
// was 35 %: a height predicted by the pixels alone to fit did not, and the next step down came 2 to 5 s later.
inline double Predicted(double now_ms, double height_ratio, double share) {
  if (!(share < 1.0))
    return now_ms * height_ratio * height_ratio;
  return now_ms * ((1.0 - std::max(share, 0.0)) + std::max(share, 0.0) * height_ratio * height_ratio);
}

// The share that one change of height showed (the time before it and after, the new height by the old), for the log: a game's
// key is the middle of a few of these. Negative: the change was too small to tell, or the scene changed more than it.
inline double MeasuredShare(double before_ms, double after_ms, double height_ratio) {
  const double pixels = 1.0 - height_ratio * height_ratio;
  if (!(before_ms > 0.0) || !(after_ms > 0.0) || std::fabs(pixels) < 0.05)
    return -1.0;
  const double share = (1.0 - after_ms / before_ms) / pixels;
  return share >= 0.0 && share <= 1.0 ? share : -1.0;
}

// 2. The frame can miss its refresh with the GPU inside its budget (renut_dynamic_frame_aware): between two works the GPU waits
// for the next one, and a frame lasts its busy time plus those gaps (31.7 + 5.8 = 37.7 ms against a budget of 32).
// The frame that a GPU budget stands for: whole refreshes of 60 Hz, or the frame that frame generation holds the game at.
inline double TargetFrameMs(double budget_ms, int32_t pace_fps, bool generation) {
  if (generation && pace_fps > 0)
    return 1000.0 / double(pace_fps);
  return std::max(1.0, std::floor(budget_ms * 60.0 / 1000.0 + 0.5)) * 1000.0 / 60.0;
}

// The budget a frame that misses its target leaves the GPU: the target less the gap (at most 15 ms of it, never under 54 % of
// the target), taken up gradually while the miss grows (theirs: between 34.5 and 37 ms of 33.3; at once it swung every 2 s).
// A CPU side that does not fit the target itself (cpu_ms), or a frame time from a loading screen: the budget as it is, fewer
// pixels would not help.
inline double FrameAwareBudget(double budget_ms, double target_ms, double frame_ms, double gpu_ms, double cpu_ms) {
  const double unit = target_ms / (1000.0 / 30.0);
  const double over = frame_ms - target_ms;
  if (!(over > 1.2 * unit) || !(frame_ms < 120.0) || !(gpu_ms > 0.0) || cpu_ms > target_ms - unit)
    return budget_ms;
  const double gap = std::clamp(frame_ms - gpu_ms, 0.0, 15.0 * unit);
  const double least = std::min(budget_ms, std::max(0.54 * target_ms, target_ms - 0.3 * unit - gap));
  const double t = std::min((over - 1.2 * unit) / (2.5 * unit), 1.0);
  return budget_ms + (least - budget_ms) * t;
}

// The wait before a step up that follows such a step down: 30 s, twice as long each time (240 s at most) when that step down
// came within 20 s of a step up, which was then wrong.
struct StepUpWait {
  double wait_s = 0.0, up_at_s = -1e9;
  void WentUp(double now_s) { up_at_s = now_s; }
  void WentDown(double now_s) { wait_s = now_s - up_at_s < 20.0 ? std::clamp(wait_s * 2.0, 30.0, 240.0) : 30.0; }
};

// Port 1766 (svr2007-nx, seaman-271, 2026-12-27): a game that runs at 60 frames a second in one part and at 30 in another (SmackDown vs.
// Raw 2007: menus and matches, and entrances) has two frames for one budget: at 60 a budget of 34.5 ms never lowered the height.
// The game's presentation interval as it last gave it (D3DPRESENT_INTERVAL_*: 1 one refresh, 2 two; 0: not given), by
// katamari_keys.cpp's renutSetPresentationInterval: a game that changes its pace by a function of its own calls that there.
inline std::atomic<uint32_t> g_present_interval{0};
// The key's budget at this pace: 'one_refresh_ms' (renut_dynamic_gpu_ms_one_refresh; 0: none of its own) while the game presents at
// every refresh.
inline double KeyBudget(double budget_ms, double one_refresh_ms, uint32_t interval) {
  return interval == 1 && one_refresh_ms > 0.0 ? one_refresh_ms : budget_ms;
}

}  // namespace renut::dynamic_budget

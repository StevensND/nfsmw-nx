/**
 * @file    gpu/render/pass_counts.h
 * @brief   Port 1620 (host code round, 2026-12-27): how often the kept answers of a pass (its surfaces, its clear, its resolve) hold,
 *          for the 10 s report. Written under the renderer's lock, read and emptied by the report.
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace renut::gpu {

enum PassCount : uint32_t {
  kPassLookups,        // surfaces looked up whole (render/surfaces.cpp GetHostSurfaceKept)
  kPassClears,         // clears by the usual way (render/draw.cpp ClearTargets, port 1621)
  kPassClearsWhole,    // and by the whole one
  kPassHandOvers,      // hand-overs before a bind for the one texture that waits (render/draw.cpp DepthHandOverBeforeBindLocked, port 1622)
  kPassHandOversWhole, // and HandOverManyLocked's
  kPassDestsWhole,     // resolve destinations looked up whole (render/textures.cpp ResolveTarget, port 1624)
  kPassBindsWhole,     // binds of targets whose framebuffer was not kept (render/draw.cpp FindBoundFramebufferLocked, port 1627)
  kPassResolves,       // resolves by the usual instance (render/draw.cpp ResolveTargetsLockedImpl<true>, port 1626)
  kPassResolvesWhole,  // and by the whole one
  kPassLeavesUsual,    // of the usual ones, those left in the target's image at once (render/draw.cpp LeaveUsualLocked, port 1629)
  kPassCounts
};
// Port 1888 (2026-12-28): the counts of 4 bytes, with what a clear knows beside its arguments, on one line: they were on three, each fetched
// from the memory at nearly every pass (the draws between two passes push it out).
struct ClearRect;
// Port 1063 (clos2-nx, 2026-12-26, renut_surface_trim_width / _height): the right and bottom edges of the clear being made as they
// are in the D3D surface, for the EDRAM tiles it fills: the target it is cut to can be smaller. 0 (no trim): as the rect.
struct ClearFrom {
  int32_t d3d_right = 0, d3d_bottom = 0;
  const ClearRect *strips = nullptr;  // port 1061 (render/draw.cpp SetClearStripsLocked)
  uint32_t strip_count = 0;
};
struct alignas(64) PassLine {
  std::atomic<uint32_t> counts[kPassCounts]{};
  ClearFrom clear_from;
};
static_assert(sizeof(PassLine) == 64);
#if defined(__SWITCH__)
[[gnu::visibility("hidden")]]  // (reached without the GOT)
#endif
inline constinit PassLine g_pass_line;
[[gnu::always_inline]] inline void CountPass(PassCount what) {
  std::atomic<uint32_t> &count = g_pass_line.counts[what];
  count.store(count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
inline uint32_t TakePassCount(PassCount what) { return g_pass_line.counts[what].exchange(0, std::memory_order_relaxed); }

}  // namespace renut::gpu

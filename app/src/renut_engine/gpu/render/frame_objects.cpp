// Port 1563 (memory round 3, 2026-12-27): see frame_objects.h and frame_objects_rule.h.
#include "renut_engine/gpu/render/frame_objects.h"

#include <algorithm>

#include <fmt/format.h>
#include <rex/cvar.h>

#include "renut_engine/gpu/banjo_renut_tuning.h"

// Port 1592 (2026-12-27): off (12 was measured). Console (Katamari's hub, HC15, 24 halves of 4 s, the reports' time taken out by a fit): the
// render thread +0.026 +- 0.020 ms a frame, main and all threads unchanged.
REXCVAR_DEFINE_INT32(renut_frame_objects_ahead, 0, "Renut",
                     "Renut's render thread: the records a frame's draws use (meshes, textures, shaders, targets, pipelines) are "
                     "kept in their order, and the next frame asks for the ones this many places ahead of the one it uses: they "
                     "have left the caches since. Prefetches only. 0: off. In-run A/B 658")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu::frame_objects {

uint32_t g_ahead = 0;

void CountedList::Used(const void *object, uint32_t lines, uint32_t ahead) {
  list_.Used(reinterpret_cast<uintptr_t>(object), lines, ahead, [](uintptr_t line) {
    __builtin_prefetch(reinterpret_cast<const void *>(line), 0, 2);  // into the L2: some of them wait a while for their use
  });
}

void CountedList::NextFrame(bool counted) {
  if (counted) {
    const uint64_t add[5] = {1, list_.count(), list_.asked_lines_, list_.found_again_, list_.not_found_};
    for (int i = 0; i < 5; ++i)
      sums_[i].store(sums_[i].load(std::memory_order_relaxed) + add[i], std::memory_order_relaxed);
  }
  list_.asked_lines_ = list_.found_again_ = list_.not_found_ = 0;
  list_.NextFrame();
}

std::string CountedList::Said() {
  uint64_t d[5];
  for (int i = 0; i < 5; ++i) {
    const uint64_t now = sums_[i].load(std::memory_order_relaxed);
    d[i] = now - was_[i];
    was_[i] = now;
  }
  if (!d[0])
    return {};
  const double frames = double(d[0]);
  return fmt::format("a frame uses {:.1f} and asks for {:.1f} lines; {:.1f} found further on, {:.1f} not in the last frame's list near its "
                     "place",
                     double(d[1]) / frames, double(d[2]) / frames, double(d[3]) / frames, double(d[4]) / frames);
}

namespace {
CountedList g_list;
}  // namespace

void UsedNow(const void *object, uint32_t lines) { g_list.Used(object, lines, g_ahead); }

void NextFrame() {
  static const uint32_t ahead = uint32_t(std::clamp(int32_t(REXCVAR_GET(renut_frame_objects_ahead)), 0, 256));
  if (!ahead)
    return;
  g_list.NextFrame(g_ahead != 0);  // (also in the test's half without it: the lists go empty, and nothing old is asked for after it)
  g_ahead = banjo::renut_gpu::g_ab_off_plain == 658 ? 0u : ahead;
}

std::string Report() {
  std::string said = g_list.Said();
  return said.empty() ? said : "a frame's objects asked for ahead (renut_frame_objects_ahead, A/B 658): " + said;
}

}  // namespace renut::gpu::frame_objects

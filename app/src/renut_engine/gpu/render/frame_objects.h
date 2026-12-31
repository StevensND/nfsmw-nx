// Port 1563 (memory round 3, 2026-12-27; renut_frame_objects_ahead, A/B 658): the render thread's list of a frame's objects.
// render/frame_objects_rule.h says why and holds the rule. Port 1564 (A/B 659): the command stage's thread has one of its own
// (backend/stage_ahead.h).
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "renut_engine/gpu/render/frame_objects_rule.h"

namespace renut::gpu::frame_objects {

// A thread's list with its sums for the report's. All but Said() on that thread.
class CountedList {
 public:
  void Used(const void *object, uint32_t lines, uint32_t ahead);
  void NextFrame(bool counted);  // 'counted': the frame that ends kept its objects
  std::string Said();            // since the last time, the report's thread: "a frame uses 1.0 and asks..."; empty without a frame

 private:
  ObjectList list_;
  std::atomic<uint64_t> sums_[5]{};  // frames, objects, lines, found again, not found: since the start
  uint64_t was_[5]{};
};

extern uint32_t g_ahead;  // how many objects ahead (render thread; 0: off, then nothing is kept either)
void UsedNow(const void *object, uint32_t lines);
// The render thread: an object's first 'lines' lines from 'object' on are used now, for the first time in this frame or since
// another was. Prefetches only, of other objects' lines.
[[gnu::always_inline]] inline void Used(const void *object, uint32_t lines) {
  if (g_ahead) [[unlikely]]  // (off by default since port 1592)
    UsedNow(object, lines);
}
void NextFrame();      // the render thread, once a frame
std::string Report();  // the 10 s line; empty with the key off

}  // namespace renut::gpu::frame_objects

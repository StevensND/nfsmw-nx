// Port 1564 (memory round 3, 2026-12-27; renut_stage_objects_ahead, A/B 659): the command stage's list of a frame's objects.
//
// The stage looks eight commands ahead in its stream and asks for the pipelines, framebuffers and buffers they name. What those name in
// turn it cannot ask for that way: their addresses lie in lines that are only on their way then. A target's texture (the line its binds and
// barriers read and mark), the clears held for it and the words that bind a framebuffer came one by one from the memory, once a frame each:
// they are kept in the order of their use and asked for in the next frame, as the render thread's are (render/frame_objects_rule.h).
//
// Everything here runs on the stage's thread but Report().
#pragma once

#include <cstdint>
#include <string>

#include <plume_render_interface.h>

namespace renut::gpu::stage_ahead {

extern uint32_t g_ahead;  // how many objects ahead (0: off, then nothing is kept either)
void FramebufferNow(const plume::RenderFramebuffer *framebuffer);
void BarriersNow(const plume::RenderTextureBarrier *barriers, uint32_t count);

// After the stage has bound a framebuffer or made a barrier: what they read is in the caches and alive. Prefetches of other objects' lines only.
[[gnu::always_inline]] inline void Framebuffer(const plume::RenderFramebuffer *framebuffer) {
  if (g_ahead && framebuffer) [[likely]]
    FramebufferNow(framebuffer);
}
[[gnu::always_inline]] inline void Barriers(const plume::RenderTextureBarrier *barriers, uint32_t count) {
  if (g_ahead && count) [[likely]]
    BarriersNow(barriers, count);
}
void NextFrame();      // the stage has submitted a frame
std::string Report();  // the 10 s line; empty with the key off

}  // namespace renut::gpu::stage_ahead

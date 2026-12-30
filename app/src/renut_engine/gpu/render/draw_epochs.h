// Port 1600 (host code speed round, 2026-12-27): the counters a draw compares to know that what it kept still holds, on one
// line. They lay on four (render/surfaces.cpp, render/textures.cpp, backend/video.cpp, render/draw.cpp), each loaded and
// compared at every draw; the fast draw keeps their values in the same order on its state's first line, so "none of them
// moved" is one compare of two lines. The same counters under the same names, raised where they were.
#pragma once

#include <cstddef>
#include <cstdint>

namespace renut::gpu {

struct alignas(64) DrawEpochs {
  uint64_t surface = 1;        // g_surface_epoch: a target built, retired, unused or rebound
  uint64_t framebuffer = 1;    // g_framebuffer_epoch: a framebuffer retired
  uint64_t texture = 1;        // g_texture_epoch: what changes a texture's binding
  uint64_t depth = 1;          // g_depth_epoch: a depth resolve
  uint64_t layout = 1;         // g_layout_epoch: a texture's or target's layout changed
  uint64_t handed = 1;         // g_handed_gen: a surface's count of hand-overs moved
  uint64_t texture_frame = 1;  // g_texture_frame: the frame
  uint64_t slot_dims = 0;      // g_texture_slot_dims_epoch: a texture slot's size
};
static_assert(sizeof(DrawEpochs) == 64);
extern DrawEpochs g_draw_epochs;  // render/draw.cpp

// (Bound to a static object's members: the compiler reads the counters themselves, not through a pointer.)
inline constexpr uint64_t &g_surface_epoch = g_draw_epochs.surface;
inline constexpr uint64_t &g_framebuffer_epoch = g_draw_epochs.framebuffer;
inline constexpr uint64_t &g_texture_epoch = g_draw_epochs.texture;
inline constexpr uint64_t &g_depth_epoch = g_draw_epochs.depth;
inline constexpr uint64_t &g_layout_epoch = g_draw_epochs.layout;
inline constexpr uint64_t &g_handed_gen = g_draw_epochs.handed;
inline constexpr uint64_t &g_texture_frame = g_draw_epochs.texture_frame;
inline constexpr uint64_t &g_texture_slot_dims_epoch = g_draw_epochs.slot_dims;

// Something other than a draw changed what the next draw's kept state was made from and that no counter above names (an occlusion
// query's begin or end, the tiles, the predication of a replay, FSR 3.1 switched): that draw looks at all of it (render/draw.cpp
// SteadyDrawLocked).
void SteadyOffLocked();
void SteadyPassedLocked();  // port 1892: the same, for what a pass between two draws moves
// The steady draws counted so far added to the counters FastDrawLocked keeps (once a frame, before anything reads them).
void SteadyFoldLocked();

}  // namespace renut::gpu

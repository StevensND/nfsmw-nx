// Port 1767 (svr2007-nx, seaman-271, 2026-12-27): blended layers at half the resolution each way, laid over the scene in one pass
// (renut_half_size_layers; half_layer_rule.h has the idea). render/draw.cpp decides which draws go there and binds what they
// need; this is the small target, the scene's depth copied for it, and the pass that lays it over. All on the render thread.
#pragma once

#include <cstdint>

namespace plume {
struct RenderFramebuffer;
}
namespace renut::gpu {
struct HostSurface;
namespace half_layers {

bool Enabled();               // the list is not empty
bool Listed(uint64_t hash);   // a pixel shader of the list
extern HostSurface *g_scene;  // the colour target whose layers wait in the small target; null: none

// A listed layer is about to be drawn: whether it may go to the small target now (one waits, or a pass is worth it).
bool WantedLocked();
// Whether the small target can stand in for these (format, size, samples).
bool FitsLocked(const HostSurface *colour, const HostSurface *depth);
// Opens a pass for the scene's two targets, which are bound: the depth copied at half size, the colour empty. The small target is
// left bound; everything else of the state is lost. False: nothing opened (and the state is lost too).
bool OpenLocked(HostSurface *colour, HostSurface *depth);
bool IsOpenFor(const HostSurface *colour, const HostSurface *depth);
plume::RenderFramebuffer *Framebuffer();
// The layers over the scene; none wait after it. False: nothing was recorded. (draw.cpp's EndLocked calls it.)
bool CompositeLocked();
// draw.cpp: CompositeLocked, and the state it lost. Before anything else draws into, clears, resolves or reads the scene.
void EndLocked();
// The target goes: what waits for it goes too.
void ForgetLocked(const HostSurface *surface);

}  // namespace half_layers
}  // namespace renut::gpu

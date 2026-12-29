// Port 1866 (2026-12-28):
// temporal anti-aliasing of the scene, a choice beside SMAA and FXAA (renut_aa_handheld / _docked "TAA"). At the scene's own size, right after
// the composite and before the upscale, so every upscale (bilinear, FSR 1, MAKO) can follow it. What it knows of a frame (the jitter, the
// camera's motion, the things that move by themselves, where the depth is) is FSR 3.1's (render/fsr3_scene.h); FSR 3.1 is its own
// anti-aliasing, and rules where it is chosen. deko3d only: elsewhere, and in a frame whose scene is not understood, SMAA stands in.
#pragma once

#include <cstdint>

namespace renut::gpu {

struct HostSurface;

// Whether TAA can be the anti-aliasing here (the back end; not with FSR 3.1).
bool TaaPossible();
// The scene in 'surface' (the frame's composite just drawn into it) smoothed over the frames, back into it. True when it was. False: nothing of
// the picture was changed, and SMAA may stand in (the reason is logged when it changes); the layouts of its textures may be others. 'other': this is
// not the frame's main scene but one drawn after or before it, in 'area' (left, top, right, bottom; empty: nothing to smooth): a second pass of
// SMAA over the whole picture would soften what TAA made of the main one.
// Port 1867 (2026-12-28): each
// scene of a frame has its own jitter, camera, vectors and history (up to fsr3::kTracks). One laid over the main one (Beautiful Katamari's portrait of
// the King) is smoothed only where its own depth is, so nothing beside it changes; 'other' is for one that is not understood.
struct TaaOther {
  bool other = false;
  int32_t area[4] = {};
};
bool TaaRunLocked(HostSurface *surface, TaaOther &other);
// Another anti-aliasing is chosen: its textures go, and the draws are looked at no longer.
void TaaLeaveSlowLocked();
extern bool g_taa_entered;
inline void TaaLeaveLocked() {
  if (g_taa_entered) [[unlikely]]
    TaaLeaveSlowLocked();
}

}  // namespace renut::gpu

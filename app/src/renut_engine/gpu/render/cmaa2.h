// Port 2060 (2026-12-28, of github.com/GameTechDev/CMAA2):
// Conservative Morphological Anti-Aliasing 2 on the frame's final composite, a choice beside SMAA, FXAA and TAA (renut_aa_handheld / _docked "CMAA2"),
// in SMAA's place and by its rules (cmaa2.cpp). deko3d only: elsewhere, and where it cannot run, SMAA stands in.
#pragma once

#include <cstdint>

namespace renut::gpu {

struct HostSurface;

// Whether CMAA2 can be the anti-aliasing here.
bool Cmaa2Possible();
// Smooths 'surface' (a colour target with one sample a pixel) in place, its alpha kept, once a frame.
//   kRan      it recorded its passes: the caller binds its targets, pipeline, layout and viewport again.
//   kDone     a second composite of the frame: nothing recorded, and SMAA must not smooth it either.
//   kCannot   nothing recorded: SMAA may stand in.
enum class Cmaa2Result : uint8_t { kRan, kDone, kCannot };
Cmaa2Result Cmaa2RunLocked(HostSurface *surface);
// Port 2081: the next run is a second one of this frame that is wanted (the last copy, after a scene that was smoothed and then scaled).
void Cmaa2AgainLocked();
// Another anti-aliasing is chosen: its textures and buffer go.
void Cmaa2LeaveSlowLocked();
extern bool g_cmaa2_entered;
inline void Cmaa2LeaveLocked() {
  if (g_cmaa2_entered) [[unlikely]]
    Cmaa2LeaveSlowLocked();
}

}  // namespace renut::gpu

// Ports 1340-1341 (FSR 3.1, 2026-12-27): AMD FidelityFX Super Resolution 3.1 as one more way from the scene's size to the
// display's (banjo_renut_upscale_filter 7), beside FSR 1, MAKO and the rest: a temporal one, so it takes frames before into
// account and is the anti-aliasing too. render/fsr3_scene.h finds out what it must know of a frame.
//
// Two chains: ours (eight pixel shaders and one compute pass, shaders/host/fsr3_*) and the original
// (renut_fsr3_original, the compute passes of mf2_nx and tw2de_nx as they are: render/fsr3_original.cpp), which is the
// reference its picture and its cost are held against (A/B 666).
#pragma once

#include <cstdint>

namespace renut::gpu {

struct HostSurface;

// Whether FSR 3.1 is the upscale chosen, on this back end (deko3d; the PC's take renut_fsr3_fallback's).
bool Fsr3Chosen();
// The upscale taken where FSR 3.1 cannot run (renut_fsr3_fallback; 0-6).
int Fsr3Fallback();
// The scene in 'surface' into its UI target, and the frame redirected there: all of UiScaleAfterCompositeLocked's work. With
// the scene drawn at the display's size already: back into 'surface' (anti-aliasing alone). False, and nothing recorded, when
// it cannot be done this frame (the reason is logged when it changes).
bool Fsr3UpscaleLocked(HostSurface *surface);
// Another upscale is chosen: the draws are looked at no longer, the passes' textures go.
void Fsr3LeaveSlowLocked();
extern bool g_fsr3_entered;
inline void Fsr3LeaveLocked() {
  if (g_fsr3_entered) [[unlikely]]
    Fsr3LeaveSlowLocked();
}

}  // namespace renut::gpu

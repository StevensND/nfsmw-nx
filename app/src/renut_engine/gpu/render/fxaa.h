// pgr4-nx (2026-12-11, the user: FXAA as an anti-aliasing option, cheaper than SMAA): FXAA on the frame's final
// composite, before the HUD (fxaa.cpp).
#pragma once

#include <cstdint>

#include <plume_render_interface.h>

namespace renut::gpu {

struct HostSurface;

// Whether a draw with this pixel shader is the frame's final composite (the composites SMAA runs on), with FXAA the
// console mode's anti-aliasing (renut_aa_handheld / _docked).
bool FxaaAfterPs(uint64_t ps_hash);

// Records FXAA on 'surface' (an 8-bit colour target, single-sampled) on the render thread's command list.
// into_texture: the result into a texture of FXAA's own at the surface's size, every pixel (for the upscale that follows,
//   which reads it instead of the surface: its bindless slot in *slot, in the shader-read layout);
// else: back into the surface (a copy of it first; only the pixels FXAA changes are written, red, green and blue).
// True when it recorded the pass: the caller binds its targets, pipeline, layout and viewport again.
bool FxaaRunLocked(HostSurface *surface, bool into_texture, uint32_t *slot);

// pgr4-nx (2026-12-11, renut_fxaa_copy 3): the cvar, and FXAA's pass that writes every pixel (its pass into a texture)
// for a target of 'format' (render/ui_scale.cpp's FxaaToUiLocked draws it into the UI target), or nullptr.
int FxaaCopyMode();
// pgr4-nx (2026-12-11, renut_fxaa_copy 4): FXAA into the UI target in two passes (the copy with the edges marked, then
// the edge path where marked); the caller (FxaaToUiLocked) transitions and books the target. False: nothing recorded.
bool FxaaMaskedLocked(HostSurface *ui, uint32_t source_slot);
plume::RenderPipeline *FxaaFullPipelineLocked(plume::RenderFormat format);

}  // namespace renut::gpu

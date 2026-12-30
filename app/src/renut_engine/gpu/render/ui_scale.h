// banjo-nx (2026-10-21, internal resolution, the user's request): the 3D image at the internal resolution, the HUD at the
// display's (ui_scale.cpp).
#pragma once

#include <cstdint>

namespace renut::gpu {

struct HostSurface;
}  // namespace renut::gpu
namespace plume {
struct RenderRect;
struct RenderFramebuffer;
enum class RenderFormat;
}
namespace renut::gpu {

// Right after the frame's final composite into 'surface' (and SMAA): notes the composite (gameplay frames draw the 3D
// image at the internal resolution) and, when the surface is at another scale than the display's, scales its image into
// its UI target (surfaces.h, UiSurfaceLocked) and redirects the rest of the frame there. True when it recorded the pass:
// the caller binds its targets, pipeline, layout and viewport again.
// pgr4-nx (2026-12-11): source_slot, when given, is the image to scale instead of the surface's (FXAA's texture, at the
// surface's size, already in the shader-read layout).
// pgr4-nx (2026-12-11, renut_fxaa_fused): 'fxaa', FXAA folded into the bilinear upscale (one pass, no FXAA texture).
// pgr4-nx (2026-12-11, renut_smaa_fused): 'smaa_weights', SMAA's weights texture (SmaaRunLocked fused): its blend folded
// into the bilinear upscale.
bool UiScaleAfterCompositeLocked(HostSurface *surface, uint32_t source_slot = UINT32_MAX, bool fxaa = false,
                                 uint32_t smaa_weights = UINT32_MAX);
// pgr4-nx (2026-12-11): whether UiScaleAfterCompositeLocked would scale this surface now (its own tests), so FXAA can
// write the upscale's source instead of the surface.
bool UiScaleWillRunLocked(const HostSurface *surface);
// pgr4-nx (2026-12-11, renut_fxaa_copy 3): at the display's resolution, FXAA from the surface into its UI target and the
// frame redirected there, as after the upscale: no copy of the target first or back. True when it recorded the pass
// (the caller binds its state again); false and nothing recorded otherwise.
bool FxaaToUiLocked(HostSurface *surface);

// After that, the first draw of the frame that tests depth (or stencil) with the scene's depth target bound (the menus'
// 3D icons on their item bars, drawn after the composite): fills the UI depth target at the display's resolution from
// it (nearest texel; the stencil 0) and redirects the rest of the frame's lookups of it there. The UI depth target, or
// nullptr (no redirect this frame, a multisampled depth target, ...). The caller binds its state again.
HostSurface *UiDepthAfterCompositeLocked(HostSurface *depth);
// ssasr-nx (2026-12-01, ssasr_ui_depth_partial): the same pass in parts (ui_scale.cpp).
HostSurface *UiDepthPassLocked(HostSurface *depth, bool begin, const plume::RenderRect *rects, uint32_t rect_count);
// ssasr-nx (2026-12-01, ssasr_cascade_layers): the pass one to one into 'fb' from the float texture in 'source_slot'.
// Port 1767: or from a texture of source_w x source_h (0: the same size): the nearest texel.
bool UiDepthCopyLocked(plume::RenderFramebuffer *fb, plume::RenderFormat depth_format, uint32_t source_slot, uint32_t w,
                       uint32_t h, uint32_t source_w = 0, uint32_t source_h = 0);

}  // namespace renut::gpu

// banjo-nx (2026-10-21, banjo_renut_smaa): SMAA 1x on the frame's final composite, before the HUD (smaa.cpp).
#pragma once

#include <cstdint>

#include "renut_engine/gpu/render/whole_picture_rule.h"  // port 2081

namespace renut::gpu {

struct HostSurface;

// Whether a draw with this pixel shader is the frame's final composite (banjo_renut_smaa_after_ps), with
// banjo_renut_smaa on.
bool SmaaAfterPs(uint64_t ps_hash);
// banjo-nx (2026-10-21): whether it is the frame's final composite (banjo_renut_smaa_after_ps), SMAA on or not (the
// internal resolution's upscale follows it: render/ui_scale.cpp).
bool CompositePs(uint64_t ps_hash);
// Port 821 (tekken6-nx): a composite draw counts only into a target as wide as banjo_renut_composite_min_width.
bool CompositeTarget(const HostSurface *surface);
// The user (2026-12-18, Katamari; banjo_renut_composite_after_ps): whether this pixel shader is a pair's earlier one; its
// draw noted (the frame); whether a composite counts in this frame (true when it has no pair).
bool CompositeEarlierPs(uint64_t ps_hash);
void NoteCompositeEarlierLocked(uint64_t ps_hash);
bool CompositeAfterOkLocked(uint64_t ps_hash);
// Port 2081 (renut_aa_whole_picture; whole_picture_rule.h): what the anti-aliasing does at this composite's draw, asked once for each of them.
// 'scene': CompositeAfterOkLocked's answer.
banjo::renut_gpu::AaTurn AaTurnLocked(uint64_t ps_hash, bool scene, const HostSurface *target);
// The user (2026-12-18, Katamari): a final copy's pixel shader (banjo_renut_ui_follow_ps; surfaces.h FollowUiLocked).
bool UiFollowPs(uint64_t ps_hash);
// ssasr-nx (2026-12-01): whether it is a composite SMAA alone follows (banjo_renut_smaa_also_after_ps: the menus'), not
// counted as gameplay.
bool SmaaOnlyCompositePs(uint64_t ps_hash);

// Records SMAA on 'surface' (an 8-bit RGBA colour target, single-sampled) on the render thread's command list: a copy
// of the image, edge detection, blending weights, neighbourhood blending written back into the surface (its alpha
// kept). Once a frame (TextureFrameLocked). True when it recorded the passes: the caller binds its targets, pipeline,
// layout and viewport again (they are the passes' now).
// pgr4-nx (2026-12-11, renut_smaa_fused): 'fused', edges (no colour copy) and weights only: the upscale blends
// (render/ui_scale.cpp, shaders/host/smaa_upscale_ps.hlsl); *weights_slot the weights texture, in the shader-read layout.
// Port 1866: 'area', only that part of the picture (left, top, right, bottom): a portrait drawn after the scene that TAA has smoothed.
bool SmaaRunLocked(HostSurface *surface, bool fused = false, uint32_t *weights_slot = nullptr, const int32_t *area = nullptr);

}  // namespace renut::gpu

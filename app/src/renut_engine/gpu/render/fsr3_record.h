// Port 1346 (FSR 3.1, 2026-12-27; a diagnostic, renut_fsr3_record): the upscaler's frames written to the card, one after the other,
// to look at what a single picture does not show (shaking, smears, double edges) and to put real frames through the offline
// harness. Both chains by turns: a still picture with each first, then one that moves with each. Every function on the render
// thread with State().mutex held.
#pragma once

#include <cstddef>
#include <initializer_list>

#include <plume_render_interface.h>

namespace renut::gpu::fsr3 {

struct Scene;

// The chain it wants this frame drawn with: 0 ours, 1 the original, -1: no say (it is off, or done).
int RecordChainLocked();
// An in-run A/B's off half for a part of FSR 3.1; never while recordings are to be made: they show what the keys say. (The first
// ones of the running Prince were made in A/B 667's off half: without his vectors.)
bool AbOffLocked(int target);

struct RecordImage {
  plume::RenderTexture *texture = nullptr;  // null: none this frame
  plume::RenderTextureLayout *layout = nullptr;
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
  uint32_t width = 0, height = 0;
};
// After a frame's passes, while RecordChainLocked has a say: what they made and what of, and their constants.
void RecordFrameLocked(std::initializer_list<RecordImage> images, const void *constants, size_t bytes, const Scene &scene, bool original);

}  // namespace renut::gpu::fsr3

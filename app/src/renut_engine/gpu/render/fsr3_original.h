// Port 1340 (from mf2_nx and tw2de_nx, FSR 3.1; 2026-12-27): AMD's passes as those ports have them (compute shaders with
// deko3d's own bindings), behind renut_fsr3_original: the reference the chain of render/fsr3.cpp is held against, in its
// picture and in its cost. deko3d only.
#pragma once

#include <cstdint>

#include <plume_render_interface.h>

#include "renut_engine/gpu/backend/video.h"  // kInvalidDescriptor
#include "renut_engine/gpu/render/fsr3_scene.h"

namespace renut::gpu::fsr3 {

struct OriginalFrame {
  uint32_t objects_slot = kInvalidDescriptor;  // the vectors of draws that move by themselves (fsr3_objects.h)
  uint32_t color_slot = 0, depth_slot = 0;  // bindless, both readable
  uint32_t width = 0, height = 0, out_width = 0, out_height = 0;
  const Scene *scene = nullptr;
  float sharpness = 1.0f;  // RCAS's, 2 ^ -stops
  HostSurface *target = nullptr;
};
// 'size' bytes (at most 1024) as a constant buffer of this frame; 0: no memory for it.
uint64_t ConstantsLocked(const void *data, uint32_t size);
// Records the passes and the copy into the target. False: a pass or a texture could not be made (said once in the log).
bool OriginalLocked(const OriginalFrame &frame);
// The upscale was not the original's this frame: its history has ended.
void OriginalLeftLocked();
// Its textures given back.
void OriginalDropLocked();

}  // namespace renut::gpu::fsr3

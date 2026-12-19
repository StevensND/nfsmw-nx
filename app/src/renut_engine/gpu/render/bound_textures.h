// pgr4-nx (2026-12-11, SMAA cheaper at the same quality): the utility shaders tools/deko3d_host_shader.py compiles with
// --bound (the list in gpu.cmake: SMAA's passes, FXAA) read their push's textures as BOUND ones on the deko3d back end:
// dk_b0 from texture_index, dk_b1 from param0, dk_b2 from param1, each with the push's sampler. uam then emits the short
// texture forms (TEXS, TLDS, TLD4S) where each bindless one wanted moves first: the same samples, so the same pixels,
// 15-18 % fewer instructions and 3-5 fewer registers in those shaders. The draw binds them: BindUtilityTextures before
// it, with how many of the three its shader reads (binding a slot a shader does not read binds nothing it uses).
#pragma once

#include <cstdint>
#include <cstring>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/video.h"
#if defined(PLUME_DEKO3D)
#include "renut_engine/gpu/banjo_renut_record.h"
#endif

namespace renut::gpu {

inline void BindUtilityTextures(plume::RenderCommandList *cmd, const UtilityPush &push, uint32_t count) {
#if defined(PLUME_DEKO3D)
  if (count == 0 || count > 3 || !IsDeko3D())
    return;
  // plume::Deko3DBindFragmentTextures: a slot's sampler in bits 20 up.
  const uint32_t sampler = push.sampler_index << 20;
  uint32_t slots[3] = {push.texture_index, 0, 0};
  std::memcpy(&slots[1], &push.param0, 4);
  std::memcpy(&slots[2], &push.param1, 4);
  for (uint32_t k = 0; k < count; ++k)
    slots[k] |= sampler;
  ::banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, slots, count);
#else
  (void)cmd;
  (void)push;
  (void)count;
#endif
}

}  // namespace renut::gpu

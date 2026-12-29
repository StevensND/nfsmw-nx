// Port 1345 (FSR 3.1 with dynamic resolution, 2026-12-27): memory for the largest size of the range, taken once, in which the
// textures of the size in use are laid anew at each step. A texture of its own is a memory block of deko3d's, 5-10 ms each on
// the console (renut_dynamic_keep_sets), and a set of them for every height would be some hundred megabytes.
#pragma once

#if defined(PLUME_DEKO3D)

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <memory>

#include <plume_deko3d.h>

#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/render/fsr3_rules.h"
#include "renut_engine/gpu/render/surfaces.h"

namespace renut::gpu::fsr3 {

// The largest size this target has in this mode's range of heights; {0, 0}: dynamic resolution is off, one size.
inline Extent MostSizeLocked(const HostSurface &surface) {
  return MostSize(surface.scale.Size(surface.width), surface.scale.Size(surface.height), surface.scale.Size(720),
                  DynamicTopHeightLocked());
}

struct Arena {
  std::unique_ptr<plume::RenderTexture> memory;
  uint64_t used = 0;

  void DropLocked() {
    if (memory)
      Video::RetireLocked(std::move(memory));
    used = 0;
  }
  // Room for these textures, one after the other.
  bool ReserveLocked(VideoState &s, std::initializer_list<plume::RenderTextureDesc> list) {
    DropLocked();
    uint64_t end = 0;
    for (const plume::RenderTextureDesc &d : list)
      if ((end = plume::Deko3DPlacedEnd(end, d)) == ~uint64_t(0))
        return false;
    constexpr uint32_t kWidth = 4096, kRow = kWidth * 4;  // (rgba8; rows by the 128 of a block)
    const uint64_t rows = ((end + 0x20000 + kRow - 1) / kRow + 127) / 128 * 128;
    if (rows > 16384)
      return false;
    memory = s.device->createTexture(plume::RenderTextureDesc::ColorTarget(
        kWidth, uint32_t(rows), plume::RenderFormat::R8G8B8A8_UNORM, plume::RenderMultisampling(), nullptr,
        plume::RenderTextureFlag::NO_COMPRESSION));
    if (memory)
      memory->setName("renut FSR 3.1 memory");
    return memory != nullptr;
  }
  std::unique_ptr<plume::RenderTexture> Lay(const plume::RenderTextureDesc &d) {
    return memory ? plume::Deko3DPlacedTexture(memory.get(), used, d) : nullptr;
  }
};

}  // namespace renut::gpu::fsr3

#endif

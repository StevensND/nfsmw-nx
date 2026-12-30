//
// plume: compute work with deko3d's own bindings
//
// Port 1340 (from mf2_nx / tw2de_nx, FSR 3.1; 2026-12-27): what RenderPipelineLayout does not offer: storage images of one
// mip level, textures by handle, uniform and storage buffers by address, at bindings 0.. of the compute stage. plume's own
// compute bindings are bound again at its next dispatch.
//
#pragma once

#include <cstdint>
#include <type_traits>

#include "plume_render_interface.h"

namespace plume {
    struct Deko3DRawBinds {
        uint64_t uboAddress[4] = {};
        uint64_t ssboAddress[1] = {};
        uint32_t uboSize[4] = {};
        uint32_t ssboSize[1] = {};
        uint32_t textures[8] = {};  // image id | sampler id << 20
        uint32_t images[8] = {};    // image ids of descriptors for loads and stores (Deko3DWriteStorageDescriptor)
        uint8_t uboCount = 0, ssboCount = 0, textureCount = 0, imageCount = 0;
    };
    static_assert(std::is_trivially_copyable_v<Deko3DRawBinds>);

    // The dispatch with these bindings, then a barrier: what it wrote is what the work after it reads (deko3d's Primitives
    // barrier with the texture, image and shader caches dropped, as NVN's between the passes of AMD's port).
    bool Deko3DDispatchRaw(RenderCommandList *commandList, const RenderPipeline *computePipeline, const Deko3DRawBinds &binds,
                           uint32_t x, uint32_t y, uint32_t z);
    // Port 1345: before the first write of images laid over others in the same memory (Deko3DPlacedTexture): all work before
    // is done, and nothing of the old images stays in the texture cache.
    void Deko3DAliasBarrier(RenderCommandList *commandList);
    // The image descriptor at 'descriptorIndex' of the set, for loads and stores (the texture needs
    // RenderTextureFlag::STORAGE, the view may be of one level); its image id, or ~0u.
    uint32_t Deko3DWriteStorageDescriptor(RenderDescriptorSet *set, uint32_t descriptorIndex, const RenderTexture *texture,
                                          const RenderTextureView *textureView);
    // The image id and the sampler id of descriptor indices of the set (~0u when not one of its images / samplers).
    uint32_t Deko3DImageId(const RenderDescriptorSet *set, uint32_t descriptorIndex);
    uint32_t Deko3DSamplerId(const RenderDescriptorSet *set, uint32_t descriptorIndex);
}

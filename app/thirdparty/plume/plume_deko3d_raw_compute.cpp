//
// plume: compute work with deko3d's own bindings (plume_deko3d_raw_compute.h; port 1340, from mf2_nx / tw2de_nx)
//
#include "plume_deko3d_raw_compute.h"

#include <algorithm>
#include <cstring>

#include "plume_deko3d.h"

namespace plume {
    bool Deko3DDispatchRaw(RenderCommandList *commandList, const RenderPipeline *computePipeline, const Deko3DRawBinds &b,
                           uint32_t x, uint32_t y, uint32_t z) {
        auto *cl = static_cast<Deko3DCommandList *>(commandList);
        const auto *base = static_cast<const Deko3DPipeline *>(computePipeline);
        if (!cl || !base || base->type != Deko3DPipeline::Type::Compute)
            return false;
        const auto *p = static_cast<const Deko3DComputePipeline *>(base);
        if (!p->valid || b.uboCount > std::size(b.uboAddress) || b.ssboCount > std::size(b.ssboAddress) ||
            b.textureCount > std::size(b.textures) || b.imageCount > std::size(b.images))
            return false;
        cl->setPipeline(computePipeline);
        Deko3DFlushDescriptorInvalidate(*cl);
        if (b.uboCount) {
            DkBufExtents e[std::size(b.uboAddress)];
            for (uint32_t i = 0; i < b.uboCount; i++)
                e[i] = {b.uboAddress[i], (b.uboSize[i] + DK_UNIFORM_BUF_ALIGNMENT - 1) & ~uint32_t(DK_UNIFORM_BUF_ALIGNMENT - 1)};
            dkCmdBufBindUniformBuffers(cl->cmd, DkStage_Compute, 0, e, b.uboCount);
        }
        if (b.textureCount)
            dkCmdBufBindTextures(cl->cmd, DkStage_Compute, 0, b.textures, b.textureCount);
        if (b.imageCount)
            dkCmdBufBindImages(cl->cmd, DkStage_Compute, 0, b.images, b.imageCount);
        if (b.ssboCount) {
            DkBufExtents e[std::size(b.ssboAddress)];
            for (uint32_t i = 0; i < b.ssboCount; i++)
                e[i] = {b.ssboAddress[i], std::max<uint32_t>((b.ssboSize[i] + 15) & ~15u, 16)};
            dkCmdBufBindStorageBuffers(cl->cmd, DkStage_Compute, 0, e, b.ssboCount);
        }
        // plume's own compute bindings again at its next dispatch (these replaced some of them)
        cl->computeUboDirty = cl->computeSsboDirty = true;
        cl->flushBarriers();
        cl->dispatchSinceIdle = true;
        cl->workSinceFragmentWait = true;
        dkCmdBufDispatchCompute(cl->cmd, std::max(x, 1u), std::max(y, 1u), std::max(z, 1u));
        cl->emitBarrier(DkBarrier_Primitives, DkInvalidateFlags_Image | DkInvalidateFlags_Shader);
        return true;
    }

    void Deko3DAliasBarrier(RenderCommandList *commandList) {
        auto *cl = static_cast<Deko3DCommandList *>(commandList);
        cl->flushBarriers();
        cl->emitBarrier(DkBarrier_Full, DkInvalidateFlags_Image);
    }

    uint32_t Deko3DWriteStorageDescriptor(RenderDescriptorSet *setBase, uint32_t descriptorIndex, const RenderTexture *texture,
                                          const RenderTextureView *textureView) {
        auto *set = static_cast<Deko3DDescriptorSet *>(setBase);
        const auto *t = static_cast<const Deko3DTexture *>(texture);
        const uint32_t id = Deko3DImageId(setBase, descriptorIndex);
        if (id == ~0u || !set->imageBlock || !t || !t->valid)
            return ~0u;
        const DkImageView view = textureView ? static_cast<const Deko3DTextureView *>(textureView)->view : t->defaultView();
        DkImageDescriptor local;
        dkImageDescriptorInitialize(&local, &view, true, false);
        memcpy(static_cast<DkImageDescriptor *>(dkMemBlockGetCpuAddr(set->imageBlock)) + id, &local, sizeof(local));
        set->device->descriptorEpoch.fetch_add(1, std::memory_order_release);
        return id;
    }

    uint32_t Deko3DImageId(const RenderDescriptorSet *setBase, uint32_t descriptorIndex) {
        const auto *set = static_cast<const Deko3DDescriptorSet *>(setBase);
        if (!set || descriptorIndex < set->imageFirst || descriptorIndex - set->imageFirst >= set->imageCount)
            return ~0u;
        return descriptorIndex - set->imageFirst;
    }

    uint32_t Deko3DSamplerId(const RenderDescriptorSet *setBase, uint32_t descriptorIndex) {
        const auto *set = static_cast<const Deko3DDescriptorSet *>(setBase);
        if (!set || descriptorIndex < set->samplerFirst || descriptorIndex - set->samplerFirst >= set->samplerCount)
            return ~0u;
        return descriptorIndex - set->samplerFirst;
    }
}

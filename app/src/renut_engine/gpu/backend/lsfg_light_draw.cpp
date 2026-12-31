// Port 1210 (fh1-nx, KazekiKitten, GPL-3.0-or-later, 2026-12-26): see lsfg_light_draw.h.
#include "renut_engine/gpu/backend/lsfg_light_draw.h"

#include <plume_deko3d.h>  // Deko3DShaderBlob

#include "renut_engine/gpu/backend/host_shader_blob.h"  // port 1920

#include "host_shaders/lsfg_light_ps.deko3d.h"
#include "host_shaders/smaa_vs.deko3d.h"

#include <algorithm>
#include <cstring>
#include <lsfg/common/dksh.hpp>
#include <span>
#include <string>
#include <vector>

namespace renut::gpu::lsfg_light {
namespace {

constexpr uint32_t kImages = 3;  // before, now, motion
constexpr uint32_t kDescriptor = sizeof(DkImageDescriptor);
static_assert(kDescriptor == sizeof(DkSamplerDescriptor));
// A slot: its image descriptors, then its constants. The one sampler after the slots.
constexpr uint32_t kSlotStride = 2 * DK_UNIFORM_BUF_ALIGNMENT, kConstantsAt = DK_UNIFORM_BUF_ALIGNMENT;
constexpr uint32_t kSamplerAt = Draw::kSlots * kSlotStride;
constexpr uint32_t kDataSize = kSamplerAt + DK_UNIFORM_BUF_ALIGNMENT;
static_assert(kImages * kDescriptor <= kConstantsAt);
static_assert(DK_UNIFORM_BUF_ALIGNMENT % DK_IMAGE_DESCRIPTOR_ALIGNMENT == 0);
static_assert(DK_UNIFORM_BUF_ALIGNMENT % DK_SAMPLER_DESCRIPTOR_ALIGNMENT == 0);

// The DKSH in one of tools/deko3d_host_shader.py's blobs (empty: not one).
std::span<const uint8_t> DkshOf(std::span<const uint8_t> blob) {
  plume::Deko3DShaderBlob header;
  if (blob.size() < sizeof(header))
    return {};
  std::memcpy(&header, blob.data(), sizeof(header));
  const uint64_t at = sizeof(header) + uint64_t(header.glslSize);
  if (header.magic != plume::Deko3DShaderBlob::Magic || header.dkshSize < sizeof(::lsfg::dksh::FileHeader) ||
      at + header.dkshSize > blob.size())
    return {};
  return blob.subspan(size_t(at), header.dkshSize);
}

}  // namespace

[[gnu::cold]] std::unique_ptr<Draw> Draw::Make(DkDevice device, const Blocks &blocks, std::string &why) {
  std::unique_ptr<Draw> draw(new Draw());
  draw->blocks_ = blocks;
  // Port 1920: stored packed; dkShaderInitialize copies what it reads of the control part, so the bytes need live no longer than this.
  const std::span<const uint8_t> stored[2] = {g_smaa_vs_deko3d, g_lsfg_light_ps_deko3d};
  std::vector<uint8_t> unpacked[2];
  std::span<const uint8_t> dksh[2];
  for (uint32_t i = 0; i < 2; ++i) {
    if (HostShaderPacked(stored[i])) {
      const char *reason = "";
      unpacked[i] = UnpackHostShader(stored[i], &reason);
      if (unpacked[i].empty()) {
        why = std::string("a shader of it does not unpack: ") + reason;
        return nullptr;
      }
    }
    dksh[i] = DkshOf(unpacked[i].empty() ? stored[i] : std::span<const uint8_t>(unpacked[i]));
  }
  ::lsfg::dksh::FileHeader header[2];
  uint32_t offset[2] = {}, size = 0;
  for (uint32_t i = 0; i < 2; ++i) {
    if (dksh[i].empty()) {
      why = "its shaders were built without their code";
      return nullptr;
    }
    std::memcpy(&header[i], dksh[i].data(), sizeof(header[i]));
    if (header[i].magic != ::lsfg::dksh::magic ||
        uint64_t(header[i].control_size) + header[i].code_size > dksh[i].size()) {
      why = "its shaders are not DKSH";
      return nullptr;
    }
    offset[i] = size;
    size += (header[i].code_size + DK_SHADER_CODE_ALIGNMENT - 1) & ~uint32_t(DK_SHADER_CODE_ALIGNMENT - 1);
  }
  draw->code_ = blocks.make(device, size + DK_SHADER_CODE_UNUSABLE_SIZE,
                            DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
  draw->data_ = blocks.make(device, kDataSize, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
  if (!draw->code_ || !draw->data_) {
    why = "out of memory";
    return nullptr;
  }
  DkShader *shaders[2] = {&draw->vertex_, &draw->fragment_};
  for (uint32_t i = 0; i < 2; ++i) {
    std::memcpy(static_cast<uint8_t *>(dkMemBlockGetCpuAddr(draw->code_)) + offset[i],
                dksh[i].data() + header[i].control_size, header[i].code_size);
    DkShaderMaker maker;
    dkShaderMakerDefaults(&maker, draw->code_, offset[i]);
    maker.control = dksh[i].data();
    dkShaderInitialize(shaders[i], &maker);
    if (!dkShaderIsValid(shaders[i])) {
      why = "one of its shaders would not load";
      return nullptr;
    }
  }
  DkSampler sampler;
  dkSamplerDefaults(&sampler);
  sampler.minFilter = sampler.magFilter = DkFilter_Linear;
  sampler.wrapMode[0] = sampler.wrapMode[1] = sampler.wrapMode[2] = DkWrapMode_ClampToEdge;
  auto *data = static_cast<uint8_t *>(dkMemBlockGetCpuAddr(draw->data_));
  std::memset(data, 0, kDataSize);
  dkSamplerDescriptorInitialize(reinterpret_cast<DkSamplerDescriptor *>(data + kSamplerAt), &sampler);
  return draw;
}

Draw::~Draw() {
  if (code_)
    blocks_.destroy(code_);
  if (data_)
    blocks_.destroy(data_);
}

void Draw::Record(DkCmdBuf cmd, uint32_t slot, const Sources &from, const DkImage &target, uint32_t w, uint32_t h,
                  const std::array<float, 4> &constants, float time) {
  const DkGpuAddr base = dkMemBlockGetGpuAddr(data_), at = base + uint64_t(slot % kSlots) * kSlotStride;
  DkImageDescriptor table[kImages];
  const DkImage *images[kImages] = {from.before, from.now, from.motion};
  DkResHandle textures[kImages];
  for (uint32_t i = 0; i < kImages; ++i) {
    DkImageView view;
    dkImageViewDefaults(&view, images[i]);
    dkImageDescriptorInitialize(&table[i], &view, false, false);
    textures[i] = dkMakeTextureHandle(i, 0);
  }
  dkCmdBufPushData(cmd, at, table, sizeof(table));
  const float all[8] = {constants[0], constants[1], constants[2], constants[3], 1.0f - time, time, 0.0f, 0.0f};  // port 2006: the two weights
  dkCmdBufPushConstants(cmd, at + kConstantsAt, DK_UNIFORM_BUF_ALIGNMENT, 0, sizeof(all), all);
  dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors |
                                           (drawn_ ? 0u : uint32_t(DkInvalidateFlags_Shader)));
  drawn_ = true;

  DkImageView view;
  dkImageViewDefaults(&view, &target);
  dkCmdBufBindRenderTarget(cmd, &view, nullptr);
  const DkViewport viewport{0.0f, 0.0f, float(w), float(h), 0.0f, 1.0f};
  const DkScissor scissor{0, 0, w, h};
  dkCmdBufSetViewports(cmd, 0, &viewport, 1);
  dkCmdBufSetScissors(cmd, 0, &scissor, 1);
  DkRasterizerState raster;
  dkRasterizerStateDefaults(&raster);
  raster.cullMode = DkFace_None;
  DkColorState color;
  dkColorStateDefaults(&color);
  DkColorWriteState write;
  dkColorWriteStateDefaults(&write);
  DkDepthStencilState depth;
  dkDepthStencilStateDefaults(&depth);
  depth.depthTestEnable = depth.depthWriteEnable = false;
  dkCmdBufBindRasterizerState(cmd, &raster);
  dkCmdBufBindColorState(cmd, &color);
  dkCmdBufBindColorWriteState(cmd, &write);
  dkCmdBufBindDepthStencilState(cmd, &depth);
  dkCmdBufBindVtxAttribState(cmd, nullptr, 0);
  dkCmdBufBindVtxBufferState(cmd, nullptr, 0);
  const DkShader *shaders[2] = {&vertex_, &fragment_};
  dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);
  dkCmdBufBindImageDescriptorSet(cmd, at, kImages);
  dkCmdBufBindSamplerDescriptorSet(cmd, base + kSamplerAt, 1);
  dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 0, at + kConstantsAt, DK_UNIFORM_BUF_ALIGNMENT);
  dkCmdBufBindTextures(cmd, DkStage_Fragment, 0, textures, kImages);
  dkCmdBufDraw(cmd, DkPrimitive_Triangles, 3, 1, 0, 0);
}

}  // namespace renut::gpu::lsfg_light

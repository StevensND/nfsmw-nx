// Port 1340 (from mf2_nx and tw2de_nx, FSR 3.1; 2026-12-27): see fsr3_original.h.
//
// The passes are the FidelityFX SDK 1.1.4's shaders as those ports have them (shaders/host/fsr3_original_*_cs.deko3d.glsl;
// prepare_inputs is tw2de_nx's, which takes a reversed depth too), driven as their render/fsr3.cpp drives them, in the form
// both run by default (their adaptive sharpening). Different here: the motion is the camera's, out of the depth, in a pass of
// its own (theirs: a second run of every scene vertex shader), and the dispatches go through the command recorder.
//
// Known, and left as it is: both ports send the shading change pyramid out over half the scene's size (its shader takes the
// whole), so that three quarters of the picture have none. Our chain looks at all of it.
#include "renut_engine/gpu/render/fsr3_original.h"

#if defined(PLUME_DEKO3D)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>

#include <plume_deko3d.h>
#include <plume_deko3d_raw_compute.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_record.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/upload_ring.h"

#include "host_shaders/fsr3_motion_ps.deko3d.h"
#include "host_shaders/fsr3_original_accumulate_li_bil_sharp_cs.deko3d.h"
#include "host_shaders/fsr3_original_accumulate_sharp_cs.deko3d.h"
#include "host_shaders/fsr3_original_clear_buffer_cs.deko3d.h"
#include "host_shaders/fsr3_original_clear_cs.deko3d.h"
#include "host_shaders/fsr3_original_luma_instability_cs.deko3d.h"
#include "host_shaders/fsr3_original_prepare_inputs_cs.deko3d.h"
#include "host_shaders/fsr3_original_prepare_reactivity_cs.deko3d.h"
#include "host_shaders/fsr3_original_rcas_adapt_cs.deko3d.h"
#include "host_shaders/fsr3_original_shading_change_cs.deko3d.h"
#include "host_shaders/fsr3_original_shading_change_pyramid_cs.deko3d.h"
#include "host_shaders/smaa_vs.deko3d.h"

namespace renut::gpu::fsr3 {
namespace {

using F = plume::RenderFormat;
constexpr uint32_t kMaxLevels = 12;
constexpr uint32_t kStrips = 16;  // the strips prepare_inputs, prepare_reactivity and rcas are built for

// Their own textures. Those with two halves (the frame's and the frame before's) come in pairs.
enum Res : uint8_t {
  kAcc0, kAcc1, kLuma0, kLuma1, kUp0, kUp1, kHist0, kHist1, kInstability, kShadingChange, kLocks, kSpd, kFarthest, kReactive,
  kMotion, kDilatedDepth, kOutput, kResCount,
  // as the frame has them: r of before, w of now
  kAccR, kAccW, kLumaR, kLumaW, kUpR, kUpW, kHistR, kHistW,
  kColorIn, kDepthIn, kMotionIn, kSpd1, kSpd2, kNone
};
struct Texture {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view, level_views[kMaxLevels];
  uint32_t slot = kInvalidDescriptor, id = ~0u, width = 0, height = 0, levels = 0;
  uint32_t level_slots[kMaxLevels], level_ids[kMaxLevels];
};

enum PassId : uint8_t { kClear, kClearBuffer, kPrepareInputs, kPyramid, kShading, kReactivity, kLumaInstability, kAccumulate,
                        kAccumulateNative, kRcas, kPassCount };
struct PassDef {
  const char *name;
  const uint8_t *blob;
  size_t size;
  Res textures[8], images[4];
  bool recon;
};
#define RENUT_FSR3_PASS(stem) "FSR 3.1 original " #stem, g_fsr3_original_##stem##_cs_deko3d, sizeof(g_fsr3_original_##stem##_cs_deko3d)
const PassDef kPasses[kPassCount] = {
    {RENUT_FSR3_PASS(clear), {kNone}, {kNone}, false},
    {RENUT_FSR3_PASS(clear_buffer), {kNone}, {kNone}, true},
    {RENUT_FSR3_PASS(prepare_inputs), {kDepthIn, kColorIn, kMotionIn, kNone}, {kFarthest, kLumaW, kDilatedDepth, kMotion}, true},
    {RENUT_FSR3_PASS(shading_change_pyramid), {kLumaW, kLumaR, kMotion, kNone}, {kSpd, kSpd1, kSpd2, kNone}, false},
    {RENUT_FSR3_PASS(shading_change), {kSpd, kNone}, {kShadingChange, kNone}, false},
    {RENUT_FSR3_PASS(prepare_reactivity), {kAccR, kShadingChange, kLumaW, kMotion, kDilatedDepth, kNone},
     {kAccW, kLocks, kReactive, kNone}, true},
    {RENUT_FSR3_PASS(luma_instability), {kHistR, kLumaW, kMotion, kReactive, kNone}, {kHistW, kInstability, kNone}, false},
    {RENUT_FSR3_PASS(accumulate_sharp), {kColorIn, kUpR, kFarthest, kInstability, kMotion, kReactive, kNone},
     {kUpW, kLocks, kNone}, false},
    {RENUT_FSR3_PASS(accumulate_li_bil_sharp), {kColorIn, kUpR, kHistR, kFarthest, kLumaW, kMotion, kReactive, kNone},
     {kHistW, kUpW, kLocks, kNone}, false},
    {RENUT_FSR3_PASS(rcas_adapt), {kUpW, kNone}, {kOutput, kNone}, false},
};
#undef RENUT_FSR3_PASS

// The constant buffers as the shaders lay them out (std140).
struct alignas(16) FsrConstants {
  int32_t iRenderSize[2], iPreviousFrameRenderSize[2], iUpscaleSize[2], iPreviousFrameUpscaleSize[2], iMaxRenderSize[2],
      iMaxUpscaleSize[2];
  float fDeviceToViewDepth[4];
  float fJitter[2], fPreviousFrameJitter[2], fMotionVectorScale[2], fDownscaleFactor[2], fMotionVectorJitterCancellation[2];
  float fTanHalfFOV, fJitterSequenceLength, fDeltaTime, fDeltaPreExposure, fViewSpaceToMetersFactor, fFrameIndex,
      fVelocityFactor, fReactivenessScale, fShadingChangeScale, fAccumulationAddedPerFrame, fMinDisocclusionAccumulation;
};
static_assert(offsetof(FsrConstants, fDeviceToViewDepth) == 48 && offsetof(FsrConstants, fTanHalfFOV) == 104);
struct SpdConstants {
  uint32_t mips, numWorkGroups, workGroupOffset[2], renderSize[2];
};
struct NvnDims {
  int32_t spdMipDims[3][4], maskDims[4], farthestDims[4];
  float mvDecode[4], mvEncoding[4];
  int32_t depthDims[4];
  float nativeOffSq[12], nativeBoxW[12], nativeLanczosW[12], u[24], xc2Tmaa[12];
};
struct ClearConstants {
  uint32_t value[4], size[4];
};

struct Original {
  bool failed = false;
  std::unique_ptr<plume::RenderShader> shaders[kPassCount], vs, motion_ps;
  std::unique_ptr<plume::RenderPipeline> pipelines[kPassCount], motion_pipeline;
  Texture textures[kResCount];
  uint32_t width = 0, height = 0, out_width = 0, out_height = 0;
  F out_format = F::UNKNOWN;
  std::unique_ptr<plume::RenderBuffer> recon;  // the frame before's depth, scattered to where the motion leads
  uint64_t recon_address = 0;
  std::unique_ptr<plume::RenderTexture> motion;  // the motion input
  std::unique_ptr<plume::RenderTextureView> motion_view;
  std::unique_ptr<plume::RenderFramebuffer> motion_fb;
  uint32_t motion_slot = kInvalidDescriptor;
  plume::RenderTextureLayout motion_layout = plume::RenderTextureLayout::UNKNOWN;
  bool odd = false, history = false;
  float frame_index = 0.0f;
  std::chrono::steady_clock::time_point last{};
} g_o;

bool Fail(const char *what) {
  g_o.failed = true;
  RGPU_WARN("[renut] FSR 3.1's original passes: {} could not be made", what);
  return false;
}

void Drop(Texture &t) {
  if (!t.texture)
    return;
  if (t.slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(t.slot);
  for (uint32_t l = 0; l < t.levels; ++l) {
    if (t.level_slots[l] != kInvalidDescriptor)
      Video::FreeTextureSlotLocked(t.level_slots[l]);
    if (t.level_views[l])
      Video::RetireLocked(std::move(t.level_views[l]));
  }
  if (t.view)
    Video::RetireLocked(std::move(t.view));
  Video::RetireLocked(std::move(t.texture));
  t = Texture();
}

bool Make(VideoState &s, Texture &t, F format, uint32_t w, uint32_t h, uint32_t levels) {
  Drop(t);
  std::fill(std::begin(t.level_slots), std::end(t.level_slots), kInvalidDescriptor);
  t.texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(w, h, levels, format, plume::RenderTextureFlag::STORAGE));
  if (!t.texture)
    return false;
  t.width = w, t.height = h, t.levels = levels;
  t.texture->setName("renut FSR 3.1 original");
  t.view = t.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(format));
  t.slot = t.view ? Video::AllocateTextureSlotLocked() : kInvalidDescriptor;
  if (t.slot == kInvalidDescriptor)
    return false;
  Video::SetTextureSlotLocked(t.slot, t.texture.get(), t.view.get());
  t.id = plume::Deko3DImageId(s.texture_set.get(), t.slot);
  for (uint32_t l = 0; l < levels; ++l) {
    plume::RenderTextureViewDesc d = plume::RenderTextureViewDesc::Texture2D(format);
    d.mipSlice = l;
    d.mipLevels = 1;
    t.level_views[l] = t.texture->createTextureView(d);
    t.level_slots[l] = t.level_views[l] ? Video::AllocateTextureSlotLocked() : kInvalidDescriptor;
    if (t.level_slots[l] == kInvalidDescriptor)
      return false;
    t.level_ids[l] =
        plume::Deko3DWriteStorageDescriptor(s.texture_set.get(), t.level_slots[l], t.texture.get(), t.level_views[l].get());
    if (t.level_ids[l] == ~0u)
      return false;
  }
  return t.id != ~0u;
}

bool Pipelines(VideoState &s) {
  Original &o = g_o;
  if (o.motion_pipeline)
    return true;
  const auto blob = [](const uint8_t *bytes, size_t size) { return HostShaderBlob{nullptr, 0, nullptr, 0, bytes, size}; };
  if (!s.stream_convert_layout)
    return Fail("the compute layout");
  for (uint32_t i = 0; i < kPassCount; ++i) {
    o.shaders[i] = CreateHostShader(s.device.get(), blob(kPasses[i].blob, kPasses[i].size), kPasses[i].name);
    if (!o.shaders[i])
      return Fail(kPasses[i].name);
    o.pipelines[i] = s.device->createComputePipeline(
        plume::RenderComputePipelineDesc(s.stream_convert_layout.get(), o.shaders[i].get(), 8, 8, 1));
    if (!o.pipelines[i])
      return Fail(kPasses[i].name);
    o.pipelines[i]->setName(kPasses[i].name);
  }
  o.vs = CreateHostShader(s.device.get(), blob(g_smaa_vs_deko3d, sizeof(g_smaa_vs_deko3d)), "smaa_vs");
  o.motion_ps = CreateHostShader(s.device.get(), blob(g_fsr3_motion_ps_deko3d, sizeof(g_fsr3_motion_ps_deko3d)), "fsr3_motion_ps");
  if (!o.vs || !o.motion_ps)
    return Fail("the motion pass");
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = o.vs.get();
  desc.pixelShader = o.motion_ps.get();
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.renderTargetFormat[0] = F::R16G16_FLOAT;
  desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
  desc.renderTargetCount = 1;
  desc.depthTargetFormat = F::UNKNOWN;
  o.motion_pipeline = s.device->createGraphicsPipeline(desc);
  return o.motion_pipeline ? true : Fail("the motion pass");
}

bool Textures(VideoState &s, const OriginalFrame &f) {
  Original &o = g_o;
  if (o.width == f.width && o.height == f.height && o.out_width == f.out_width && o.out_height == f.out_height &&
      o.out_format == f.target->format)
    return true;
  o.width = 0;
  o.history = false;
  const uint32_t w = f.width, h = f.height, w2 = std::max(w / 2, 1u), h2 = std::max(h / 2, 1u), uw = f.out_width, uh = f.out_height;
  uint32_t levels = 1;
  for (uint32_t a = w2, b = h2; (a > 1 || b > 1) && levels < kMaxLevels; a = std::max(a / 2, 1u), b = std::max(b / 2, 1u))
    ++levels;
  const struct {
    Res r;
    F f;
    uint32_t w, h, levels;
  } list[] = {{kAcc0, F::R8_UNORM, w, h, 1},          {kAcc1, F::R8_UNORM, w, h, 1},
              {kLuma0, F::R16_FLOAT, w, h, 1},        {kLuma1, F::R16_FLOAT, w, h, 1},
              {kUp0, F::R16G16B16A16_FLOAT, uw, uh, 1}, {kUp1, F::R16G16B16A16_FLOAT, uw, uh, 1},
              {kHist0, F::R8G8B8A8_UNORM, w, h, 1},   {kHist1, F::R8G8B8A8_UNORM, w, h, 1},
              {kInstability, F::R16_FLOAT, w, h, 1},  {kShadingChange, F::R8_UNORM, w2, h2, 1},
              {kLocks, F::R8_UNORM, uw, uh, 1},       {kSpd, F::R16G16_FLOAT, w2, h2, levels},
              {kFarthest, F::R16_FLOAT, w2, h2, 1},   {kReactive, F::R8G8B8A8_UNORM, w, h, 1},
              {kMotion, F::R16G16_FLOAT, w, h, 1},    {kDilatedDepth, F::R32_FLOAT, w, h, 1},
              {kOutput, f.target->format, uw, uh, 1}};
  for (const auto &x : list)
    if (!Make(s, o.textures[x.r], x.f, x.w, x.h, x.levels))
      return Fail("a texture");
  if (o.recon)
    Video::RetireLocked(std::move(o.recon));
  o.recon = s.device->createBuffer(plume::RenderBufferDesc::DefaultBuffer(uint64_t(w) * h * 4, plume::RenderBufferFlag::STORAGE));
  o.recon_address = o.recon ? o.recon->getDeviceAddress() : 0;
  Video::DropFramebufferLocked(o.motion_fb);
  if (o.motion_view)
    Video::RetireLocked(std::move(o.motion_view));
  if (o.motion)
    Video::RetireLocked(std::move(o.motion));
  o.motion = s.device->createTexture(plume::RenderTextureDesc::ColorTarget(w, h, F::R16G16_FLOAT));
  o.motion_layout = plume::RenderTextureLayout::UNKNOWN;
  o.motion_view = o.motion ? o.motion->createTextureView(plume::RenderTextureViewDesc::Texture2D(F::R16G16_FLOAT)) : nullptr;
  if (o.motion_slot == kInvalidDescriptor)
    o.motion_slot = Video::AllocateTextureSlotLocked();
  if (!o.recon_address || !o.motion_view || o.motion_slot == kInvalidDescriptor)
    return Fail("a buffer or the motion's target");
  Video::SetTextureSlotLocked(o.motion_slot, o.motion.get(), o.motion_view.get());
  const plume::RenderTexture *colors[1] = {o.motion.get()};
  o.motion_fb = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
  if (!o.motion_fb)
    return Fail("the motion's framebuffer");
  o.width = w, o.height = h, o.out_width = uw, o.out_height = uh, o.out_format = f.target->format;
  RGPU_INFO("[renut] FSR 3.1's original passes: {}x{} to {}x{}", w, h, uw, uh);
  return true;
}

uint64_t Upload(const void *data, uint32_t size) {
  // (made here and copied whole, in lines: the ring may be memory the caches do not hold, where memset's line zeroing and
  // memcpy's unaligned ends are to be kept away)
  alignas(64) uint8_t block[1024];
  const uint32_t bytes = (size + 255u) & ~255u;
  if (size > sizeof(block))
    return 0;
  std::memset(block, 0, bytes);
  std::memcpy(block, data, size);
  UploadAllocation a = Video::UploadsLocked().Allocate(bytes, 256);
  if (!a)
    return 0;
  std::memcpy(a.cpu, block, bytes);
  return a.gpu_address;
}

struct Buffers {
  uint64_t address[2] = {};
  uint32_t size[2] = {};
};

bool Dispatch(VideoState &s, const OriginalFrame &f, PassId id, const Buffers &buffers, uint32_t gx, uint32_t gy, bool strips = false,
              uint32_t image = ~0u) {
  Original &o = g_o;
  const PassDef &p = kPasses[id];
  static uint32_t labels[kPassCount] = {};
  if (gpu_profile::Timed()) {
    if (!labels[id])
      labels[id] = gpu_profile::Label(p.name);
    gpu_profile::Mark(s, labels[id]);
  }
  static const uint32_t linear = plume::Deko3DSamplerId(s.sampler_set.get(), kLinearClampSamplerSlot),
                        point = plume::Deko3DSamplerId(s.sampler_set.get(), kPointClampSamplerSlot);
  const auto own = [&](Res r) -> Res {
    const uint32_t before = o.odd ? 1 : 0, now = 1 - before;
    switch (r) {
    case kAccR: return Res(kAcc0 + before);
    case kAccW: return Res(kAcc0 + now);
    case kLumaR: return Res(kLuma0 + before);
    case kLumaW: return Res(kLuma0 + now);
    case kUpR: return Res(kUp0 + before);
    case kUpW: return Res(kUp0 + now);
    case kHistR: return Res(kHist0 + before);
    case kHistW: return Res(kHist0 + now);
    default: return r;
    }
  };
  plume::Deko3DRawBinds b;
  for (; b.uboCount < 2 && buffers.address[b.uboCount]; ++b.uboCount) {
    b.uboAddress[b.uboCount] = buffers.address[b.uboCount];
    b.uboSize[b.uboCount] = buffers.size[b.uboCount];
  }
  if (!b.uboCount)
    return false;
  if (p.recon) {
    b.ssboAddress[0] = o.recon_address;
    b.ssboSize[0] = o.width * o.height * 4;
    b.ssboCount = 1;
  }
  for (Res r : p.textures) {
    if (r == kNone)
      break;
    uint32_t image_id, sampler = r == kDepthIn || r == kMotionIn || r == kDilatedDepth ? point : linear;
    if (r == kColorIn || r == kDepthIn || r == kMotionIn)
      image_id = plume::Deko3DImageId(s.texture_set.get(), r == kColorIn ? f.color_slot : r == kDepthIn ? f.depth_slot : o.motion_slot);
    else
      image_id = o.textures[own(r)].id;
    if (image_id == ~0u || sampler == ~0u)
      return false;
    b.textures[b.textureCount++] = (image_id & 0xFFFFFu) | sampler << 20;
  }
  if (image != ~0u)
    b.images[b.imageCount++] = image;
  for (Res r : p.images) {
    if (r == kNone)
      break;
    const Texture &spd = o.textures[kSpd];
    b.images[b.imageCount++] = r == kSpd1   ? spd.level_ids[std::min(1u, spd.levels - 1)]
                               : r == kSpd2 ? spd.level_ids[std::min(2u, spd.levels - 1)]
                                            : o.textures[own(r)].level_ids[0];
  }
  gx = std::max(gx, 1u), gy = std::max(gy, 1u);
  strips = strips && gx > kStrips;
  banjo::renut_gpu::record::DispatchRaw(s.command_list, o.pipelines[id].get(), b, strips ? kStrips : gx, gy,
                                        strips ? (gx + kStrips - 1) / kStrips : 1);
  return true;
}

bool ClearTexture(VideoState &s, const OriginalFrame &f, Res r) {
  const Texture &t = g_o.textures[r];
  for (uint32_t l = 0; l < t.levels; ++l) {
    ClearConstants c{};
    c.size[0] = std::max(t.width >> l, 1u);
    c.size[1] = std::max(t.height >> l, 1u);
    const Buffers b{{Upload(&c, sizeof(c))}, {sizeof(c)}};
    if (!Dispatch(s, f, kClear, b, (c.size[0] + 7) / 8, (c.size[1] + 7) / 8, false, t.level_ids[l]))
      return false;
  }
  return true;
}

void NativeUpsampleConstants(const float jitter[2], float off_sq[12], float box_w[12], float lanczos_w[12]) {
  const float bx = -jitter[0], by = -jitter[1];
  const bool flip_col = bx > 0.0f, flip_row = by > 0.0f;
  const float x0 = bx + (flip_col ? 1.0f : -1.0f), x2 = bx + (flip_col ? -1.0f : 1.0f);
  const float y0 = by + (flip_row ? 1.0f : -1.0f), y2 = by + (flip_row ? -1.0f : 1.0f);
  const float xs0 = x0 * x0, xs2 = x2 * x2, ys0 = y0 * y0, ys2 = y2 * y2, bxs = bx * bx, bys = by * by;
  const float v[9] = {bxs + bys, xs0 + ys0, xs2 + ys0, xs0 + ys2, xs2 + ys2, xs0 + bys, xs2 + bys, bxs + ys0, bxs + ys2};
  for (int i = 0; i < 12; i++) {
    off_sq[i] = i < 9 ? v[i] : 0.0f;
    box_w[i] = i < 9 ? std::exp(-2.3f * v[i]) : 0.0f;
    const float x = i < 9 ? std::min(v[i], 4.0f) : 4.0f, b = 0.25f * x - 1.0f;
    lanczos_w[i] = i < 9 ? (b * b) * (b * x - b) : 0.0f;
  }
}

}  // namespace

void OriginalLeftLocked() { g_o.history = false; }

void OriginalDropLocked() {
  Original &o = g_o;
  o.history = false;
  o.width = 0;
  for (Texture &t : o.textures)
    Drop(t);
  Video::DropFramebufferLocked(o.motion_fb);
  if (o.recon)
    Video::RetireLocked(std::move(o.recon));
  if (o.motion_view)
    Video::RetireLocked(std::move(o.motion_view));
  if (o.motion)
    Video::RetireLocked(std::move(o.motion));
}

uint64_t ConstantsLocked(const void *data, uint32_t size) { return Upload(data, size); }

bool OriginalLocked(const OriginalFrame &f) {
  Original &o = g_o;
  VideoState &s = State();
  if (o.failed || !Pipelines(s) || !Textures(s, f))
    return false;
  plume::RenderCommandList *cmd = s.command_list;
  const Scene &scene = *f.scene;
  const uint32_t w = f.width, h = f.height, uw = f.out_width, uh = f.out_height;
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);

  // The motion input.
  {
    static const uint32_t label = gpu_profile::Label("FSR 3.1 original motion (theirs: with the scene)");
    gpu_profile::Mark(s, label);
    struct {
      float lr[4], hr[4], jit[4], dep[4], k0[4], k1[4], k2[4], cam[12];
    } k{};  // (fsr3_common.glsli)
    k.lr[0] = float(w), k.lr[1] = float(h), k.lr[2] = 1.0f / float(w), k.lr[3] = 1.0f / float(h);
    k.jit[0] = scene.jitter[0], k.jit[1] = scene.jitter[1];
    std::memcpy(k.cam, scene.rows, sizeof(k.cam));
    const bool objects = f.objects_slot != kInvalidDescriptor;
    k.dep[3] = objects ? 1.0f : 0.0f;
    const plume::RenderTextureBarrier write(o.motion.get(), plume::RenderTextureLayout::COLOR_WRITE);
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &write, 1);
    cmd->setFramebuffer(o.motion_fb.get());
    cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(w), float(h)));
    cmd->setScissors(plume::RenderRect(0, 0, int32_t(w), int32_t(h)));
    cmd->setPipeline(o.motion_pipeline.get());
    const uint32_t slots[2] = {f.depth_slot | kPointClampSamplerSlot << 20,
                               (objects ? f.objects_slot : f.depth_slot) | kPointClampSamplerSlot << 20};
    banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, slots, 2);
    cmd->setGraphicsPushConstants(0, &k, 0, sizeof(k));
    cmd->drawInstanced(3, 1, 0, 0);
    const plume::RenderTextureBarrier read(o.motion.get(), plume::RenderTextureLayout::SHADER_READ);
    cmd->barriers(plume::RenderBarrierStage::COMPUTE, nullptr, 0, &read, 1);
  }

  const bool reset = !o.history || scene.fresh;
  FsrConstants c{};
  const auto two = [](int32_t (&to)[2], uint32_t a, uint32_t b) { to[0] = int32_t(a), to[1] = int32_t(b); };
  two(c.iRenderSize, w, h), two(c.iPreviousFrameRenderSize, w, h), two(c.iMaxRenderSize, w, h);
  two(c.iUpscaleSize, uw, uh), two(c.iPreviousFrameUpscaleSize, uw, uh), two(c.iMaxUpscaleSize, uw, uh);
  // Their depth is 0 at the near plane to 1 at the far one; the view depth in the game's units (metres, when known).
  const bool reversed = scene.terms.y > 0.0f;
  c.fDeviceToViewDepth[0] = reversed ? 1.0f - scene.terms.x : scene.terms.x;
  c.fDeviceToViewDepth[1] = (reversed ? -scene.terms.y : scene.terms.y) * scene.terms.near_plane;
  c.fDeviceToViewDepth[2] = c.fDeviceToViewDepth[3] = 0.5f;  // (no pass reads them, nor the field of view)
  c.fJitter[0] = scene.jitter[0], c.fJitter[1] = scene.jitter[1];
  c.fPreviousFrameJitter[0] = scene.jitter_before[0], c.fPreviousFrameJitter[1] = scene.jitter_before[1];
  c.fMotionVectorScale[0] = c.fMotionVectorScale[1] = 1.0f;  // (in uv already)
  c.fDownscaleFactor[0] = float(w) / float(uw), c.fDownscaleFactor[1] = float(h) / float(uh);
  c.fTanHalfFOV = 0.5f;
  c.fJitterSequenceLength = float(scene.phases);
  const auto now = std::chrono::steady_clock::now();
  c.fDeltaTime = o.last == std::chrono::steady_clock::time_point{}
                     ? 1.0f / 30.0f
                     : std::clamp(std::chrono::duration<float>(now - o.last).count(), 0.0f, 1.0f);
  o.last = now;
  c.fDeltaPreExposure = 1.0f;
  c.fViewSpaceToMetersFactor = scene.terms.z < 1e5f ? 0.05f / (scene.terms.z * scene.terms.near_plane) : 1.0f;
  o.frame_index = reset ? 0.0f : o.frame_index + 1.0f;
  c.fFrameIndex = o.frame_index;
  c.fVelocityFactor = c.fReactivenessScale = c.fShadingChangeScale = 1.0f;
  c.fAccumulationAddedPerFrame = 1.0f / 3.0f;
  c.fMinDisocclusionAccumulation = -1.0f / 3.0f;

  const uint32_t w2 = std::max(w / 2, 1u), h2 = std::max(h / 2, 1u);
  SpdConstants spd{};
  spd.numWorkGroups = ((w2 - 1) / 64 + 1) * ((h2 - 1) / 64 + 1);
  spd.mips = std::min(uint32_t(std::floor(std::log2(float(std::max(w2, h2))))), 12u);
  spd.renderSize[0] = w, spd.renderSize[1] = h;
  NvnDims dims{};
  for (uint32_t l = 0; l < 6; ++l) {
    dims.spdMipDims[l / 2][(l & 1) * 2] = int32_t(std::max(w2 >> l, 1u));
    dims.spdMipDims[l / 2][(l & 1) * 2 + 1] = int32_t(std::max(h2 >> l, 1u));
  }
  std::fill(std::begin(dims.maskDims), std::end(dims.maskDims), 1);
  dims.farthestDims[0] = int32_t(w), dims.farthestDims[1] = int32_t(h), dims.farthestDims[2] = int32_t(w2), dims.farthestDims[3] = int32_t(h2);
  dims.mvDecode[0] = dims.mvDecode[1] = 1.0f;
  dims.mvEncoding[2] = reversed ? -1.0f : 1.0f, dims.mvEncoding[3] = reversed ? 1.0f : 0.0f;
  dims.depthDims[0] = int32_t(scene.depth->scale.Size(scene.depth->width));
  dims.depthDims[1] = int32_t(scene.depth->scale.Size(scene.depth->height));
  NativeUpsampleConstants(scene.jitter, dims.nativeOffSq, dims.nativeBoxW, dims.nativeLanczosW);
  const float rw = float(w), rh = float(h);
  const float u[24] = {1.0f / float(uw), 1.0f / float(uh), scene.jitter[0] / rw, scene.jitter[1] / rh, rw, rh, 1.0f / rw, 1.0f / rh,
                       float(w2), float(h2), 1.0f / float(w2), 1.0f / float(h2), rw, rh, scene.jitter_before[0] / rw,
                       scene.jitter_before[1] / rh, 1.0f / rw, 1.0f / rh, float(uw), float(uh), 1.0f / float(uw), 1.0f / float(uh),
                       0.1f / c.fJitterSequenceLength, 0.0f};
  std::memcpy(dims.u, u, sizeof(u));
  ClearConstants recon{};
  recon.value[0] = 0x3F800000u;
  recon.size[0] = w * h;
  const float rcas[4] = {f.sharpness, 0.0f, 0.0f, 0.0f};
  Buffers fsr{{Upload(&c, sizeof(c)), Upload(&dims, sizeof(dims))}, {sizeof(c), sizeof(dims)}};
  Buffers pyramid{{fsr.address[0], Upload(&spd, sizeof(spd))}, {sizeof(c), sizeof(spd)}};
  Buffers clear{{Upload(&recon, sizeof(recon))}, {sizeof(recon)}}, sharpen{{Upload(rcas, sizeof(rcas))}, {sizeof(rcas)}};
  if (!fsr.address[0] || !fsr.address[1] || !pyramid.address[1])
    return false;

  bool ok = true;
  if (reset)
    for (Res r : {kAcc0, kAcc1, kLuma0, kLuma1, kHist0, kHist1, kUp0, kUp1, kSpd, kLocks, kShadingChange})
      ok = ok && ClearTexture(s, f, r);
  const bool native = w == uw && h == uh;
  const uint32_t gx = (w + 7) / 8, gy = (h + 7) / 8;
  ok = ok && Dispatch(s, f, kClearBuffer, clear, (w * h + 63) / 64, 1) && Dispatch(s, f, kPrepareInputs, fsr, gx, gy, true) &&
       Dispatch(s, f, kPyramid, pyramid, (w2 - 1) / 64 + 1, (h2 - 1) / 64 + 1) &&
       Dispatch(s, f, kShading, fsr, (w2 + 7) / 8, (h2 + 7) / 8) && Dispatch(s, f, kReactivity, fsr, gx, gy, true) &&
       (native || Dispatch(s, f, kLumaInstability, fsr, gx, gy)) &&
       Dispatch(s, f, native ? kAccumulateNative : kAccumulate, fsr, (uw + 7) / 8, (uh + 7) / 8) &&
       Dispatch(s, f, kRcas, sharpen, (uw + 15) / 16, (uh + 15) / 16, true);
  if (!ok)
    return Fail("a pass");

  // The output into the display's target.
  static const uint32_t copy_label = gpu_profile::Label("FSR 3.1 original copy to target");
  gpu_profile::Mark(s, copy_label);
  plume::RenderTexture *out = o.textures[kOutput].texture.get();
  const plume::RenderTextureBarrier copy[2] = {
      plume::RenderTextureBarrier(out, plume::RenderTextureLayout::COPY_SOURCE),
      plume::RenderTextureBarrier(f.target->texture.get(), plume::RenderTextureLayout::COPY_DEST)};
  cmd->barriers(plume::RenderBarrierStage::COPY, nullptr, 0, copy, 2);
  f.target->layout = plume::RenderTextureLayout::COPY_DEST;
  const plume::RenderBox box(0, 0, int32_t(uw), int32_t(uh));
  cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(f.target->texture.get()),
                         plume::RenderTextureCopyLocation::Subresource(out), 0, 0, 0, &box);
  const plume::RenderTextureBarrier back(out, plume::RenderTextureLayout::GENERAL);
  cmd->barriers(plume::RenderBarrierStage::COMPUTE, nullptr, 0, &back, 1);
  TransitionSurfaceLocked(f.target, plume::RenderTextureLayout::COLOR_WRITE);
  o.odd = !o.odd;
  o.history = true;
  return true;
}

}  // namespace renut::gpu::fsr3

#endif

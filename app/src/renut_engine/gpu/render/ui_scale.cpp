// banjo-nx (2026-10-21, internal resolution, the user's request: 648p handheld, 900p docked, the HUD at the display's
// resolution; sa2-nx and Peggle 2 switch their resolution by the console's mode too).
//
// An emulator trace of a gameplay frame: the 3D scene into a 1280x720 target, depth of field into a second one, the bloom
// chain, the final composite (pixel shader 981A6A58F2ABFA42) into that second target, then the HUD over it (alpha-blended
// quads without the depth or stencil test) and its resolve to the front buffer. Every target of the frame is drawn at the
// internal resolution (surfaces.cpp, LatchResolutionScaleLocked; the post-processing buffers and shadow maps keep the
// console's sizes); right after the composite and SMAA (render/smaa.cpp) one full-screen pass scales the composite's
// target into its UI target at the display's resolution (shaders/host/ui_upscale_ps.hlsl: bilinear, one sample a pixel,
// the user's choice in every config; ui_upscale_bicubic_ps.hlsl with banjo_renut_upscale_filter 1), and the rest of the
// frame's lookups of that target answer the UI target
// (RedirectToUiSurfaceLocked): the HUD, its clears and the resolve to the front buffer, which the present shows as it is.
// Recorded like render/smaa.cpp: the utility layout, its bindless tables and push block.
#include "renut_engine/gpu/render/ui_scale.h"

#include <memory>
#include <unordered_map>

#include <plume_render_interface.h>
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>  // pgr4-nx (2026-12-11): Deko3DBlitScaled (banjo_renut_upscale_filter 4)

#include "renut_engine/gpu/banjo_renut_record.h"  // pgr4-nx (2026-12-11): BindFragmentTextures (FSR's bound source)
#endif

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/bound_textures.h"  // pgr4-nx (2026-12-11): FXAA's bound source
#include "renut_engine/gpu/render/fsr3.h"            // port 1341
#include "renut_engine/gpu/render/fxaa.h"            // pgr4-nx (2026-12-11): FxaaToUiLocked
#include "renut_engine/gpu/render/surfaces.h"

#include "host_shaders/fsr_easu_ps.spirv.h"
#include "host_shaders/fsr_flat_ps.spirv.h"
#include "host_shaders/fsr_rcas_ps.spirv.h"
#include "host_shaders/smaa_vs.spirv.h"
#include "host_shaders/ui_depth_upscale_ps.spirv.h"
#include "host_shaders/fxaa_upscale_ps.spirv.h"
#include "host_shaders/smaa_upscale_ps.spirv.h"
#include "host_shaders/ui_upscale_bicubic_ps.spirv.h"
#include "host_shaders/ui_upscale_mako_ps.spirv.h"
#include "host_shaders/ui_upscale_mako_fast_ps.spirv.h"
#include "host_shaders/ui_upscale_mako_fp16_ps.spirv.h"
#include "host_shaders/ui_upscale_ps.spirv.h"
#if defined(PLUME_DEKO3D)
#include "host_shaders/fsr_easu_ps.deko3d.h"
#include "host_shaders/fsr_flat_ps.deko3d.h"
#include "host_shaders/fsr_rcas_ps.deko3d.h"
#include "host_shaders/smaa_vs.deko3d.h"
#include "host_shaders/ui_depth_upscale_ps.deko3d.h"
#include "host_shaders/fxaa_upscale_ps.deko3d.h"
#include "host_shaders/smaa_upscale_ps.deko3d.h"
#include "host_shaders/ui_upscale_bicubic_ps.deko3d.h"
#include "host_shaders/ui_upscale_mako_ps.deko3d.h"
#include "host_shaders/ui_upscale_mako_fast_ps.deko3d.h"
#include "host_shaders/ui_upscale_mako_fp16_ps.deko3d.h"
#include "host_shaders/ui_upscale_ps.deko3d.h"
#endif
#if defined(_WIN32)
#include "host_shaders/fsr_easu_ps.dxil.h"
#include "host_shaders/fsr_flat_ps.dxil.h"
#include "host_shaders/fsr_rcas_ps.dxil.h"
#include "host_shaders/smaa_vs.dxil.h"
#include "host_shaders/ui_depth_upscale_ps.dxil.h"
#include "host_shaders/fxaa_upscale_ps.dxil.h"
#include "host_shaders/smaa_upscale_ps.dxil.h"
#include "host_shaders/ui_upscale_bicubic_ps.dxil.h"
#include "host_shaders/ui_upscale_mako_ps.dxil.h"
#include "host_shaders/ui_upscale_mako_fast_ps.dxil.h"
#include "host_shaders/ui_upscale_mako_fp16_ps.dxil.h"
#include "host_shaders/ui_upscale_ps.dxil.h"
#endif

namespace renut::gpu {
// render/draw.cpp (banjo-nx 2026-11-24): a resolve left in the target's image, settled as at a whole clear.
void HandOverBeforeWholeWriteLocked(HostSurface *surface);
namespace {

struct UiScalePass {
  bool failed = false;  // a shader could not be made: the HUD stays at the internal resolution
  // bilinear, bicubic (banjo_renut_upscale_filter); pgr4-nx (2026-12-11): [2] FXAA and the bilinear upscale in one pass,
  // [3] SMAA's blend and the bilinear upscale in one pass
  std::unique_ptr<plume::RenderShader> vs, ps[4];
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> pipelines;  // by the target's format and filter
  // The user (2026-12-18): MAKO Scaler (banjo_renut_upscale_filter 6, shaders/host/ui_upscale_mako_ps.hlsl) as filter
  // kMakoFilter. Made when first asked for; failing its shader or a pipeline, the bilinear pass (said once), and the other
  // filters go on as before (not 'failed').
  std::unique_ptr<plume::RenderShader> mako_ps;
  bool mako_failed = false;
  // (the user, 2026-12-18: its fast form, renut_mako_fast, as kMakoFastFilter; failing it, the plain form)
  std::unique_ptr<plume::RenderShader> mako_fast_ps;
  bool mako_fast_failed = false;
  // (and its FP16 sum, renut_mako_fp16, as kMakoFp16Filter; failing it, the FP32 fast form)
  std::unique_ptr<plume::RenderShader> mako_fp16_ps;
  bool mako_fp16_failed = false;
  // The UI target's framebuffer, for the surface and generation it was made for.
  // pgr3-nx (2026-12-14): a replaced one (here and below) is retired with the frame, not destroyed where the next is made: a
  // destructor on the render thread waits until the command stage has played everything recorded. HandOverBeforeWholeWriteLocked
  // gives the UI target another image every frame in a game that resolves its front buffer (PGR3), so that was one wait a frame
  // (the record worker's line: "before an object went 232 ... framebuffers 232" a 10 s at 23 fps).
  const HostSurface *target = nullptr;
  uint64_t target_generation = 0;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  // The depth pass (UiDepthAfterCompositeLocked): its shader, pipelines by the depth format, framebuffer.
  std::unique_ptr<plume::RenderShader> depth_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> depth_pipelines;
  const HostSurface *depth_target = nullptr;
  uint64_t depth_generation = 0;
  std::unique_ptr<plume::RenderFramebuffer> depth_framebuffer;
  bool depth_failed = false;
  // pgr4-nx (2026-12-11, banjo_renut_upscale_filter 2): FSR 1. EASU into 'fsr' (at the UI target's size and format),
  // then RCAS from it into the UI target. Failed: the bilinear filter instead.
  bool fsr_failed = false;
  std::unique_ptr<plume::RenderShader> easu_ps, rcas_ps, flat_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> fsr_pipelines;  // by format << 3 | FsrKind
  uint32_t fsr_width = 0, fsr_height = 0;
  plume::RenderFormat fsr_format = plume::RenderFormat::UNKNOWN;
  std::unique_ptr<plume::RenderTexture> fsr;
  std::unique_ptr<plume::RenderTextureView> fsr_view;
  uint32_t fsr_slot = kInvalidDescriptor;
  plume::RenderTextureLayout fsr_layout = plume::RenderTextureLayout::UNKNOWN;
  std::unique_ptr<plume::RenderFramebuffer> fsr_framebuffer;
  // pgr4-nx (2026-12-11, renut_fsr_masked): the mask (D16 at the UI target's size: 1 EASU and RCAS, 0.5 RCAS, 0 none),
  // EASU's texture with it; the UI target with it and with both (for the target and generation they were made for).
  std::unique_ptr<plume::RenderTexture> fsr_mask;
  plume::RenderTextureLayout fsr_mask_layout = plume::RenderTextureLayout::UNKNOWN;
  std::unique_ptr<plume::RenderFramebuffer> fsr_mask_framebuffer, fsr_ui_mask_framebuffer, fsr_both_framebuffer;
  const HostSurface *fsr_ui_target = nullptr;
  uint64_t fsr_ui_generation = 0;
};
UiScalePass g_pass;
constexpr uint32_t kMakoFilter = 4;      // Pipeline's filter for MAKO Scaler (after the four of ps[])
constexpr uint32_t kMakoFastFilter = 5;  // and for its fast form (the user, 2026-12-18; renut_mako_fast)
constexpr uint32_t kMakoFp16Filter = 6;  // and for the fast form's FP16 sum (renut_mako_fp16; the key's three bits hold 0-7)

plume::RenderPipeline *Pipeline(VideoState &s, plume::RenderFormat format, uint32_t filter) {
  UiScalePass &p = g_pass;
  if (filter > kMakoFp16Filter)
    return nullptr;
  // Port 740 (Project G.E.C.K., 2026-12): all five were made only while the vertex shader was missing, but DepthPipeline
  // and FsrPipeline make that one too: when either came first, the pixel shaders stayed null for the rest of the run and
  // the upscaled picture was black. Now each missing one is made.
  if (!p.vs || !p.ps[0]) {
    if (!p.vs)
      p.vs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(smaa_vs), "smaa_vs");
    p.ps[0] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(ui_upscale_ps), "ui_upscale_ps");
    p.ps[1] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(ui_upscale_bicubic_ps), "ui_upscale_bicubic_ps");
    p.ps[2] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fxaa_upscale_ps), "fxaa_upscale_ps");
    p.ps[3] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(smaa_upscale_ps), "smaa_upscale_ps");
    if (!p.vs || !p.ps[0] || !p.ps[1] || !p.ps[2] || !p.ps[3]) {
      p.failed = true;
      RGPU_WARN("[renut] the upscale's shaders could not be made: the HUD stays at the internal resolution");
      return nullptr;
    }
  }
  if (filter == kMakoFilter) {
    if (p.mako_failed)
      return nullptr;
    if (!p.mako_ps) {
      p.mako_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(ui_upscale_mako_ps), "ui_upscale_mako_ps");
      if (!p.mako_ps) {
        p.mako_failed = true;
        RGPU_WARN("[renut] MAKO Scaler's shader could not be made: the bilinear upscale instead");
        return nullptr;
      }
    }
  }
  if (filter == kMakoFp16Filter) {
    if (p.mako_fp16_failed)
      return nullptr;
    if (!p.mako_fp16_ps) {
      p.mako_fp16_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(ui_upscale_mako_fp16_ps), "ui_upscale_mako_fp16_ps");
      if (!p.mako_fp16_ps) {
        p.mako_fp16_failed = true;
        RGPU_WARN("[renut] MAKO Scaler's FP16 shader could not be made: its FP32 fast form instead");
        return nullptr;
      }
    }
  }
  if (filter == kMakoFastFilter) {
    if (p.mako_fast_failed)
      return nullptr;
    if (!p.mako_fast_ps) {
      p.mako_fast_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(ui_upscale_mako_fast_ps), "ui_upscale_mako_fast_ps");
      if (!p.mako_fast_ps) {
        p.mako_fast_failed = true;
        RGPU_WARN("[renut] MAKO Scaler's fast shader could not be made: its plain form instead");
        return nullptr;
      }
    }
  }
  // (the user, 2026-12-18: five filters with MAKO's, so three bits; four took two)
  auto &pipeline = p.pipelines[uint32_t(format) << 3 | filter];
  if (!pipeline) {
    plume::RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = s.utility_layout.get();
    desc.vertexShader = p.vs.get();
    desc.pixelShader = filter == kMakoFp16Filter   ? p.mako_fp16_ps.get()
                       : filter == kMakoFastFilter ? p.mako_fast_ps.get()
                       : filter == kMakoFilter     ? p.mako_ps.get()
                                                   : p.ps[filter].get();
    desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
    desc.cullMode = plume::RenderCullMode::NONE;
    desc.renderTargetCount = 1;
    desc.renderTargetFormat[0] = format;
    desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
    desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
    pipeline = s.device->createGraphicsPipeline(desc);
    if (!pipeline && filter == kMakoFilter) {
      p.mako_failed = true;
      RGPU_WARN("[renut] MAKO Scaler's pipeline could not be made: the bilinear upscale instead");
      return nullptr;
    }
    if (!pipeline && filter == kMakoFp16Filter) {
      p.mako_fp16_failed = true;
      RGPU_WARN("[renut] MAKO Scaler's FP16 pipeline could not be made: its FP32 fast form instead");
      return nullptr;
    }
    if (!pipeline && filter == kMakoFastFilter) {
      p.mako_fast_failed = true;
      RGPU_WARN("[renut] MAKO Scaler's fast pipeline could not be made: its plain form instead");
      return nullptr;
    }
    if (!pipeline) {
      p.failed = true;
      RGPU_WARN("[renut] the upscale's pipeline could not be made: the HUD stays at the internal resolution");
      return nullptr;
    }
    pipeline->setName(filter == kMakoFp16Filter   ? "renut UI upscale (MAKO FP16)"
                      : filter == kMakoFastFilter ? "renut UI upscale (MAKO fast)"
                      : filter == kMakoFilter   ? "renut UI upscale (MAKO)"
                                                : "renut UI upscale");
  }
  return pipeline.get();
}

// pgr4-nx (2026-12-11): FSR 1's pipelines for the UI target's format, or nullptr (FSR off for the run): EASU, RCAS; and
// renut_fsr_masked's: EASU and RCAS tested against the mask (LESS, at 0.75 and 0.25), the flat pass (two targets, the
// mask written from the shader).
enum FsrKind : uint32_t { kFsrEasu, kFsrRcas, kFsrEasuMasked, kFsrRcasMasked, kFsrFlat };
constexpr plume::RenderFormat kFsrMaskFormat = plume::RenderFormat::D16_UNORM;  // renut_fsr_masked's mask
plume::RenderPipeline *FsrPipeline(VideoState &s, plume::RenderFormat format, uint32_t kind) {
  UiScalePass &p = g_pass;
  if (p.fsr_failed)
    return nullptr;
  if (!p.easu_ps) {
    if (!p.vs)
      p.vs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(smaa_vs), "smaa_vs");
    p.easu_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fsr_easu_ps), "fsr_easu_ps");
    p.rcas_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fsr_rcas_ps), "fsr_rcas_ps");
    p.flat_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fsr_flat_ps), "fsr_flat_ps");
    if (!p.vs || !p.easu_ps || !p.rcas_ps || !p.flat_ps) {
      p.fsr_failed = true;
      RGPU_WARN("[renut] FSR 1's shaders could not be made: the bilinear upscale instead");
      return nullptr;
    }
  }
  auto &pipeline = p.fsr_pipelines[uint32_t(format) << 3 | kind];
  if (!pipeline) {
    const bool rcas = kind == kFsrRcas || kind == kFsrRcasMasked;
    plume::RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = s.utility_layout.get();
    desc.vertexShader = p.vs.get();
    desc.pixelShader = kind == kFsrFlat ? p.flat_ps.get() : rcas ? p.rcas_ps.get() : p.easu_ps.get();
    desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
    desc.cullMode = plume::RenderCullMode::NONE;
    desc.renderTargetCount = kind == kFsrFlat ? 2 : 1;
    for (uint32_t i = 0; i < desc.renderTargetCount; ++i) {
      desc.renderTargetFormat[i] = format;
      desc.renderTargetBlend[i] = plume::RenderBlendDesc::Copy();
    }
    desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
    if (kind >= kFsrEasuMasked) {  // renut_fsr_masked
      desc.depthTargetFormat = kFsrMaskFormat;
      desc.depthEnabled = true;
      desc.depthWriteEnabled = kind == kFsrFlat;
      desc.depthFunction = kind == kFsrFlat ? plume::RenderComparisonFunction::ALWAYS : plume::RenderComparisonFunction::LESS;
    }
    pipeline = s.device->createGraphicsPipeline(desc);
    if (!pipeline) {
      p.fsr_failed = true;
      RGPU_WARN("[renut] FSR 1's pipeline could not be made: the bilinear upscale instead");
      return nullptr;
    }
    pipeline->setName(kind == kFsrFlat ? "renut FSR 1 flat" : rcas ? "renut FSR 1 RCAS" : "renut FSR 1 EASU");
  }
  return pipeline.get();
}

// pgr4-nx (2026-12-11): EASU's texture at the UI target's size and format (made again when those change).
bool FsrTexture(VideoState &s, uint32_t width, uint32_t height, plume::RenderFormat format) {
  UiScalePass &p = g_pass;
  if (p.fsr && p.fsr_width == width && p.fsr_height == height && p.fsr_format == format)
    return true;
  Video::DropFramebufferLocked(p.fsr_framebuffer);
  if (p.fsr_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(p.fsr_slot);
  p.fsr_slot = kInvalidDescriptor;
  p.fsr_view.reset();
  p.fsr.reset();
  p.fsr_layout = plume::RenderTextureLayout::UNKNOWN;
  p.fsr_width = p.fsr_height = 0;
  p.fsr = s.device->createTexture(plume::RenderTextureDesc::ColorTarget(width, height, format));
  if (!p.fsr)
    return false;
  p.fsr->setName("renut FSR 1 EASU");
  p.fsr_view = p.fsr->createTextureView(plume::RenderTextureViewDesc::Texture2D(format));
  if (!p.fsr_view)
    return false;
  p.fsr_slot = Video::AllocateTextureSlotLocked();
  if (p.fsr_slot == kInvalidDescriptor)
    return false;
  Video::SetTextureSlotLocked(p.fsr_slot, p.fsr.get(), p.fsr_view.get());
  const plume::RenderTexture *colors[1] = {p.fsr.get()};
  Video::DropFramebufferLocked(p.fsr_framebuffer);
  p.fsr_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
  if (!p.fsr_framebuffer)
    return false;
  // renut_fsr_masked: the mask and EASU's texture with it (the UI target's framebuffers with it are made at their use).
  Video::DropFramebufferLocked(p.fsr_mask_framebuffer);
  Video::DropFramebufferLocked(p.fsr_ui_mask_framebuffer);
  Video::DropFramebufferLocked(p.fsr_both_framebuffer);
  p.fsr_ui_target = nullptr;
  p.fsr_mask = s.device->createTexture(plume::RenderTextureDesc::DepthTarget(width, height, kFsrMaskFormat));
  p.fsr_mask_layout = plume::RenderTextureLayout::UNKNOWN;
  if (p.fsr_mask) {
    p.fsr_mask->setName("renut FSR 1 mask");
    Video::DropFramebufferLocked(p.fsr_mask_framebuffer);
    p.fsr_mask_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, p.fsr_mask.get()));
  }
  p.fsr_width = width;
  p.fsr_height = height;
  p.fsr_format = format;
  return true;
}

plume::RenderPipeline *DepthPipeline(VideoState &s, plume::RenderFormat format) {
  UiScalePass &p = g_pass;
  if (!p.depth_ps) {
    if (!p.vs)
      p.vs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(smaa_vs), "smaa_vs");
    p.depth_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(ui_depth_upscale_ps), "ui_depth_upscale_ps");
    if (!p.vs || !p.depth_ps) {
      p.depth_failed = true;
      RGPU_WARN("[renut] the UI depth pass's shaders could not be made");
      return nullptr;
    }
  }
  auto &pipeline = p.depth_pipelines[uint32_t(format)];
  if (!pipeline) {
    plume::RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = s.utility_layout.get();
    desc.vertexShader = p.vs.get();
    desc.pixelShader = p.depth_ps.get();
    desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
    desc.cullMode = plume::RenderCullMode::NONE;
    desc.renderTargetCount = 0;
    desc.depthTargetFormat = format;
    desc.depthEnabled = true;
    desc.depthWriteEnabled = true;
    desc.depthFunction = plume::RenderComparisonFunction::ALWAYS;
    pipeline = s.device->createGraphicsPipeline(desc);
    if (!pipeline) {
      p.depth_failed = true;
      RGPU_WARN("[renut] the UI depth pass's pipeline could not be made");
      return nullptr;
    }
    pipeline->setName("renut UI depth upscale");
  }
  return pipeline.get();
}

}  // namespace

// ssasr-nx (2026-12-01, ssasr_ui_depth_partial; A/B 319): the pass, in parts. 'begin': the frame's first (the UI target's
// stencil cleared, the rest of the frame's lookups redirected to it). 'rects' / 'rect_count': the parts of the UI target
// (host pixels) to fill from the scene's depth; rects null: all of it. Each pixel is the same nearest texel whichever
// part writes it.
HostSurface *UiDepthPassLocked(HostSurface *depth, bool begin, const plume::RenderRect *rects, uint32_t rect_count);

HostSurface *UiDepthAfterCompositeLocked(HostSurface *depth) {
  return UiDepthPassLocked(depth, true, nullptr, 0);
}

// ssasr-nx (2026-12-01, ssasr_cascade_layers): the same pass one to one: 'fb' (a depth target of 'depth_format', w x h)
// takes the float texture in 'source_slot' (the same size) as its depth, texel for texel.
bool UiDepthCopyLocked(plume::RenderFramebuffer *fb, plume::RenderFormat depth_format, uint32_t source_slot, uint32_t w,
                       uint32_t h, uint32_t source_w, uint32_t source_h) {
  VideoState &s = State();
  if (!fb || source_slot == kInvalidDescriptor || !s.command_list)
    return false;
  plume::RenderPipeline *pipeline = DepthPipeline(s, depth_format);
  if (!pipeline)
    return false;
  plume::RenderCommandList *cmd = s.command_list;
  if (!source_w || !source_h)
    source_w = w, source_h = h;
  UtilityPush push{};
  push.scale[0] = 1.0f / float(source_w);
  push.scale[1] = 1.0f / float(source_h);
  push.translate[0] = float(source_w);
  push.translate[1] = float(source_h);
  push.texture_index = source_slot;
  push.sampler_index = kPointClampSamplerSlot;
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  cmd->setFramebuffer(fb);
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(w), float(h)));
  cmd->setScissors(plume::RenderRect(0, 0, int32_t(w), int32_t(h)));
  cmd->setPipeline(pipeline);
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  cmd->drawInstanced(3, 1, 0, 0);
  return true;
}

HostSurface *UiDepthPassLocked(HostSurface *depth, bool begin, const plume::RenderRect *rects, uint32_t rect_count) {
  VideoState &s = State();
  UiScalePass &p = g_pass;
  if (p.depth_failed || !UiRedirectedLocked() || !depth || !depth->depth || !depth->texture ||
      depth->samples != plume::RenderSampleCount::COUNT_1 || depth->scale == UiScale() || !s.command_list)
    return nullptr;
  plume::RenderPipeline *pipeline = DepthPipeline(s, depth->format);
  if (!pipeline)
    return nullptr;
  HostSurface *ui = UiDepthSurfaceLocked(depth);
  const uint32_t source_slot = SurfaceSampleSlotLocked(depth);
  if (!ui || source_slot == kInvalidDescriptor)
    return nullptr;
  if (p.depth_target != ui || p.depth_generation != ui->generation || !p.depth_framebuffer) {
    Video::DropFramebufferLocked(p.depth_framebuffer);
    p.depth_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(nullptr, 0, ui->texture.get()));
    p.depth_target = ui;
    p.depth_generation = ui->generation;
    if (!p.depth_framebuffer)
      return nullptr;
  }
  static const uint32_t kLabel = gpu_profile::Label("UI depth upscale");
  gpu_profile::Mark(s, kLabel);
  plume::RenderCommandList *cmd = s.command_list;
  plume::RenderTextureBarrier barriers[2];
  uint32_t count = 0;
  if (depth->layout != plume::RenderTextureLayout::SHADER_READ) {
    barriers[count++] = plume::RenderTextureBarrier(depth->texture.get(), plume::RenderTextureLayout::SHADER_READ);
    depth->layout = plume::RenderTextureLayout::SHADER_READ;
  }
  if (ui->layout != plume::RenderTextureLayout::DEPTH_WRITE) {
    barriers[count++] = plume::RenderTextureBarrier(ui->texture.get(), plume::RenderTextureLayout::DEPTH_WRITE);
    ui->layout = plume::RenderTextureLayout::DEPTH_WRITE;
  }
  if (count)
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, barriers, count);
  const uint32_t source_width = depth->scale.Size(depth->width);
  const uint32_t source_height = depth->scale.Size(depth->height);
  const uint32_t width = ui->scale.Size(ui->width);
  const uint32_t height = ui->scale.Size(ui->height);
  UtilityPush push{};
  push.scale[0] = 1.0f / float(source_width);
  push.scale[1] = 1.0f / float(source_height);
  push.translate[0] = float(source_width);
  push.translate[1] = float(source_height);
  push.texture_index = source_slot;
  push.sampler_index = kPointClampSamplerSlot;
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  cmd->setFramebuffer(p.depth_framebuffer.get());
  // The stencil is not the scene's (a shader cannot write it): 0, as cleared.
  if (begin && plume::RenderFormatIsStencil(ui->format))
    cmd->clearDepthStencil(false, true, 0.0f, 0);
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
  cmd->setPipeline(pipeline);
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  if (!rects) {
    cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
    cmd->drawInstanced(3, 1, 0, 0);
  }
  for (uint32_t i = 0; rects && i < rect_count; ++i) {  // ssasr-nx (2026-12-01, ssasr_ui_depth_partial)
    cmd->setScissors(rects[i]);
    cmd->drawInstanced(3, 1, 0, 0);
  }
  ++ui->writes;
  ui->write_seq = ++g_surface_write_seq;  // blur-nx (2026-11-18): written whole now (as the colour pass below)
  if (begin) {
    RedirectDepthToUiLocked();
    banjo::renut_gpu::CountUiDepth(true);
  }
  return ui;
}

bool UiScaleWillRunLocked(const HostSurface *surface) {
  return !g_pass.failed && surface && !surface->depth && surface->texture &&
         surface->samples == plume::RenderSampleCount::COUNT_1 && !(surface->scale == UiScale()) && !UiRedirectedLocked() &&
         State().command_list;
}

bool UiScaleAfterCompositeLocked(HostSurface *surface, uint32_t source_override, bool fxaa, uint32_t smaa_weights) {
  NoteCompositeLocked();
  VideoState &s = State();
  if (Fsr3Chosen()) [[unlikely]] {  // port 1341 (FSR 3.1; render/fsr3.cpp): failing it, the upscale of renut_fsr3_fallback
    if (surface && surface->texture && !UiRedirectedLocked() && s.command_list && Fsr3UpscaleLocked(surface))
      return true;
  } else {
    Fsr3LeaveLocked();
  }
  if (g_pass.failed || !surface || surface->depth || !surface->texture ||
      surface->samples != plume::RenderSampleCount::COUNT_1 || surface->scale == UiScale() || UiRedirectedLocked() ||
      !s.command_list) {
    if (surface && surface->scale == UiScale())
      banjo::renut_gpu::CountUiUpscale(false);
    return false;
  }
  // 0 bilinear, 1 bicubic, 2 FSR 1 (pgr4-nx, 2026-12-11: its EASU and RCAS pipelines; failing those, bilinear), 5 FSR 1
  // Lite (EASU alone, straight into the UI target; failing its pipeline, bilinear),
  // 3 nearest (the bilinear pass with the point sampler), 4 the 2D engine's linear blit (deko3d; elsewhere, or with
  // FXAA's texture as the source, the bilinear pass).
  // pgr4-nx (2026-12-11, renut_fxaa_fused): 'fxaa', FXAA folded into the bilinear pass (fxaa_upscale_ps.hlsl), as filter 0.
  // (renut_smaa_fused: 'smaa_weights', SMAA's weights texture: its blend folded in, smaa_upscale_ps.hlsl, as filter 0)
  const bool smaa = smaa_weights != kInvalidDescriptor;
  int filter_key = fxaa || smaa ? 0 : banjo::renut_gpu::UpscaleFilter();
  if (filter_key == 7) [[unlikely]]
    filter_key = Fsr3Fallback();  // port 1341
  if ((filter_key == 2 || filter_key >= 5) &&
      banjo::renut_gpu::ShrinksPlain(int32_t(surface->scale.Size(surface->height)), int32_t(UiScale().Size(surface->height)))) [[unlikely]]
    filter_key = 0;  // port 1997
  // The user (2026-12-18): 6, MAKO Scaler, its fast form unless renut_mako_fast is off (failing the fast form's shader or
  // pipeline, the plain form; failing that, the bilinear pass).
  uint32_t filter = fxaa ? 2u : smaa ? 3u : filter_key == 1 ? 1u
                    : filter_key == 6   ? (!banjo::renut_gpu::MakoFastOn() ? kMakoFilter
                                           : banjo::renut_gpu::MakoFp16On() ? kMakoFp16Filter
                                                                            : kMakoFastFilter)
                                        : 0u;
  plume::RenderPipeline *pipeline = Pipeline(s, surface->format, filter);
  if (!pipeline && filter == kMakoFp16Filter) {
    filter = kMakoFastFilter;
    pipeline = Pipeline(s, surface->format, filter);
  }
  if (!pipeline && filter == kMakoFastFilter) {
    filter = kMakoFilter;
    pipeline = Pipeline(s, surface->format, filter);
  }
  if (!pipeline && filter == kMakoFilter) {
    filter = 0u;
    pipeline = Pipeline(s, surface->format, filter);
  }
  if (!pipeline)
    return false;
  HostSurface *ui = UiSurfaceLocked(surface);
  const uint32_t source_slot = source_override != kInvalidDescriptor ? source_override : SurfaceSampleSlotLocked(surface);
  if (!ui || source_slot == kInvalidDescriptor)
    return false;
  plume::RenderPipeline *easu = nullptr, *rcas = nullptr;
  // pgr4-nx (2026-12-11): FSR 1 Lite (filter 5) draws EASU straight into the UI target: no EASU texture, no RCAS pass
  // (e174: EASU 2.61 ms of FSR 1's 3.92 at 612p to 720p).
  const bool fsr_lite = filter_key == 5;
  if (filter_key == 2 || fsr_lite) {
    easu = FsrPipeline(s, ui->format, kFsrEasu);
    rcas = easu && !fsr_lite ? FsrPipeline(s, ui->format, kFsrRcas) : nullptr;
    if (rcas && !FsrTexture(s, ui->scale.Size(ui->width), ui->scale.Size(ui->height), ui->format)) {
      RGPU_WARN("[renut] FSR 1's texture could not be made: the bilinear upscale this frame");
      rcas = nullptr;
    }
    if (!rcas && !fsr_lite)
      easu = nullptr;
  }
  // banjo-nx (2026-11-24, banjo_renut_ui_scale_handover): the pass writes every pixel of the UI target, so a resolve
  // left in its image (the front buffer) takes that image first, as at a whole clear. Before the framebuffer's check:
  // the target then has another image (and generation).
  HandOverBeforeWholeWriteLocked(ui);
  UiScalePass &p = g_pass;
  if (p.target != ui || p.target_generation != ui->generation || !p.framebuffer) {
    const plume::RenderTexture *colors[1] = {ui->texture.get()};
    Video::DropFramebufferLocked(p.framebuffer);
    p.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
    p.target = ui;
    p.target_generation = ui->generation;
    if (!p.framebuffer)
      return false;
  }
  static const uint32_t kLabel = gpu_profile::Label("UI upscale");
  gpu_profile::Mark(s, kLabel);
  plume::RenderCommandList *cmd = s.command_list;
  // One barrier for both (plume's deko3d back end merges a call's transitions). The UI target is not cleared: the pass
  // writes every pixel, without blending and with the whole write mask (a partial one would read the target back).
#if defined(PLUME_DEKO3D)
  if (filter_key == 4 && source_override == kInvalidDescriptor) {
    // pgr4-nx (2026-12-11, the user: the bilinear upscale's cost halved if it can be): the 2D engine scales the image
    // into the UI target, filtered linearly: no shader, no pipeline.
    static const uint32_t kBlitLabel = gpu_profile::Label("UI upscale (blit)");
    gpu_profile::Mark(s, kBlitLabel);
    plume::RenderCommandList *bcmd = s.command_list;
    plume::RenderTextureBarrier blit_barriers[2];
    uint32_t blit_count = 0;
    if (surface->layout != plume::RenderTextureLayout::COPY_SOURCE) {
      blit_barriers[blit_count++] = plume::RenderTextureBarrier(surface->texture.get(), plume::RenderTextureLayout::COPY_SOURCE);
      surface->layout = plume::RenderTextureLayout::COPY_SOURCE;
    }
    if (ui->layout != plume::RenderTextureLayout::COPY_DEST) {
      blit_barriers[blit_count++] = plume::RenderTextureBarrier(ui->texture.get(), plume::RenderTextureLayout::COPY_DEST);
      ui->layout = plume::RenderTextureLayout::COPY_DEST;
    }
    if (blit_count)
      bcmd->barriers(plume::RenderBarrierStage::COPY, nullptr, 0, blit_barriers, blit_count);
    // (pgr4-nx, 2026-12-11: through record::, as every plume deko3d call on the list: e163 called plume with the proxy)
    banjo::renut_gpu::record::BlitScaled(bcmd, ui->texture.get(), surface->texture.get(),
                                         surface->scale.Size(surface->width), surface->scale.Size(surface->height),
                                         ui->scale.Size(ui->width), ui->scale.Size(ui->height), true);
    ++ui->writes;
    ui->write_seq = ++g_surface_write_seq;
    g_blur_color_write_last = ui->write_seq;
    ui->blur_inherit_checked = g_blur_color_write_last;
    RedirectToUiSurfaceLocked();
    banjo::renut_gpu::CountUiUpscale(true);
    return true;
  }
#endif
  plume::RenderTextureBarrier barriers[3];
  uint32_t count = 0;
  // (pgr4-nx, 2026-12-11: an override, FXAA's texture, is in the shader-read layout already; the surface is not read)
  if (source_override == kInvalidDescriptor && surface->layout != plume::RenderTextureLayout::SHADER_READ) {
    barriers[count++] = plume::RenderTextureBarrier(surface->texture.get(), plume::RenderTextureLayout::SHADER_READ);
    surface->layout = plume::RenderTextureLayout::SHADER_READ;
  }
  if (ui->layout != plume::RenderTextureLayout::COLOR_WRITE) {
    barriers[count++] = plume::RenderTextureBarrier(ui->texture.get(), plume::RenderTextureLayout::COLOR_WRITE);
    ui->layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  if (rcas && g_pass.fsr_layout != plume::RenderTextureLayout::COLOR_WRITE) {  // (FSR 1 Lite has no EASU texture)
    barriers[count++] = plume::RenderTextureBarrier(g_pass.fsr.get(), plume::RenderTextureLayout::COLOR_WRITE);
    g_pass.fsr_layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  if (count)
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, barriers, count);
  // pgr4-nx (2026-12-11, the upscale's cost: nearest and bilinear came to the same 0.69 ms in e163): the transitions above
  // (the composite's target to a texture: its writes flushed, the caches invalidated) under "UI upscale", the pass's own
  // draws under "UI upscale (draws)" (FSR's labels below take theirs).
  static const uint32_t kDrawsLabel = gpu_profile::Label("UI upscale (draws)");
  static const uint32_t kFxaaLabel = gpu_profile::Label("FXAA + upscale");  // pgr4-nx (renut_fxaa_fused)
  static const uint32_t kSmaaLabel = gpu_profile::Label("SMAA blend + upscale");  // pgr4-nx (renut_smaa_fused)
  static const uint32_t kMakoLabel = gpu_profile::Label("MAKO upscale");  // the user (2026-12-18): its own time
  static const uint32_t kMakoFastLabel = gpu_profile::Label("MAKO upscale (fast)");
  static const uint32_t kMakoFp16Label = gpu_profile::Label("MAKO upscale (FP16)");
  // (the user, 2026-12-18: each pass counted too, the report's "draws a frame": the GPU time of one pass is the label's
  // ms a frame over its passes a frame, MAKO's against FSR 1's EASU and RCAS)
  const uint32_t plain_label = fxaa                        ? kFxaaLabel
                               : smaa                      ? kSmaaLabel
                               : filter == kMakoFp16Filter ? kMakoFp16Label
                               : filter == kMakoFastFilter ? kMakoFastLabel
                               : filter == kMakoFilter     ? kMakoLabel
                                                           : kDrawsLabel;
  if (!easu)
    gpu_profile::Mark(s, plain_label), gpu_profile::CountDraw(s, plain_label);

  const uint32_t source_width = surface->scale.Size(surface->width);
  const uint32_t source_height = surface->scale.Size(surface->height);
  const uint32_t width = ui->scale.Size(ui->width);
  const uint32_t height = ui->scale.Size(ui->height);
  UtilityPush push{};
  push.scale[0] = 1.0f / float(source_width);
  push.scale[1] = 1.0f / float(source_height);
  push.translate[0] = float(source_width);
  push.translate[1] = float(source_height);
  push.texture_index = source_slot;
  push.sampler_index = filter_key == 3 ? kPointClampSamplerSlot : kLinearClampSamplerSlot;  // (3: nearest)
  if (smaa)
    std::memcpy(&push.param0, &smaa_weights, 4);  // smaa_upscale_ps.hlsl: the weights texture
  if (filter == kMakoFilter || filter == kMakoFastFilter || filter == kMakoFp16Filter)
    push.param0 = banjo::renut_gpu::MakoSharpness();  // ui_upscale_mako_ps.hlsl: 0 to 1
  if (filter == kMakoFastFilter || filter == kMakoFp16Filter)
    push.param1 = banjo::renut_gpu::MakoFlat();  // ui_upscale_mako_fast_ps: the flat threshold (0 none)
  if (fxaa) {  // FXAA's thresholds (fxaa.hlsli's)
    push.param0 = banjo::renut_gpu::FxaaThreshold();
    push.param1 = banjo::renut_gpu::FxaaThresholdMin();
  }
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  if (easu) {
    // pgr4-nx (2026-12-11, FSR 1): EASU from the source into its texture at the display's size, then RCAS from that into
    // the UI target. EASU's push block (fsr_easu_ps.hlsl): 1 / the source's size, the source's size over the output's
    // (FsrEasuCon's con0.xy), the flat threshold (renut_fsr_flat); RCAS's: its sharpness and the same threshold.
    static const uint32_t kEasuLabel = gpu_profile::Label("FSR 1 EASU");
    static const uint32_t kRcasLabel = gpu_profile::Label("FSR 1 RCAS");
    static const uint32_t kFlatLabel = gpu_profile::Label("FSR 1 flat");
    UtilityPush easu_push{};
    easu_push.scale[0] = 1.0f / float(source_width);
    easu_push.scale[1] = 1.0f / float(source_height);
    easu_push.translate[0] = float(source_width) / float(width);
    easu_push.translate[1] = float(source_height) / float(height);
    easu_push.param0 = banjo::renut_gpu::FsrFlat();  // (the shader works con0.zw out from translate)
    easu_push.texture_index = source_slot;
    easu_push.sampler_index = kLinearClampSamplerSlot;  // (the gathers filter nothing; the flat pixels' sample)
    UtilityPush rcas_push{};
    rcas_push.texture_index = p.fsr_slot;
    rcas_push.sampler_index = kPointClampSamplerSlot;
    rcas_push.param0 = banjo::renut_gpu::FsrSharpnessLinear();
    rcas_push.param1 = banjo::renut_gpu::FsrFlat();
    // pgr4-nx (2026-12-11, renut_fsr_masked): the flat pass (shaders/host/fsr_flat_ps.hlsl: the bilinear sample into
    // EASU's texture and the UI target, the mask), then EASU and RCAS where the mask says; failing its pipelines or
    // framebuffers, the two passes below.
    plume::RenderPipeline *flat = nullptr, *easu_masked = nullptr, *rcas_masked = nullptr;
    // (At an upscale only: fsr_flat_ps.hlsl's RCAS test needs each neighbour's taps among the pixel's 12.)
    if (!fsr_lite && banjo::renut_gpu::FsrMaskedOn() && p.fsr_mask && p.fsr_mask_framebuffer && source_width <= width &&
        source_height <= height) {
      flat = FsrPipeline(s, ui->format, kFsrFlat);
      easu_masked = flat ? FsrPipeline(s, ui->format, kFsrEasuMasked) : nullptr;
      rcas_masked = easu_masked ? FsrPipeline(s, ui->format, kFsrRcasMasked) : nullptr;
      if (rcas_masked && (p.fsr_ui_target != ui || p.fsr_ui_generation != ui->generation || !p.fsr_both_framebuffer ||
                          !p.fsr_ui_mask_framebuffer)) {
        const plume::RenderTexture *both[2] = {p.fsr.get(), ui->texture.get()};
        Video::DropFramebufferLocked(p.fsr_both_framebuffer);
        p.fsr_both_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(both, 2, p.fsr_mask.get()));
        const plume::RenderTexture *one[1] = {ui->texture.get()};
        Video::DropFramebufferLocked(p.fsr_ui_mask_framebuffer);
        p.fsr_ui_mask_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(one, 1, p.fsr_mask.get()));
        p.fsr_ui_target = ui;
        p.fsr_ui_generation = ui->generation;
      }
      if (!p.fsr_both_framebuffer || !p.fsr_ui_mask_framebuffer)
        rcas_masked = nullptr;
    }
    if (fsr_lite) {
      // FSR 1 Lite: EASU into the UI target, as FSR 1 draws it into its texture.
      gpu_profile::Mark(s, kEasuLabel), gpu_profile::CountDraw(s, kEasuLabel);
      cmd->setFramebuffer(p.framebuffer.get());
      cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
      cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
      cmd->setPipeline(easu);
#if defined(PLUME_DEKO3D)
      if (IsDeko3D())
        banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, &source_slot, 1);
#endif
      cmd->setGraphicsPushConstants(0, &easu_push, 0, sizeof(easu_push));
      cmd->drawInstanced(3, 1, 0, 0);
    } else if (rcas_masked) {
      gpu_profile::Mark(s, kFlatLabel), gpu_profile::CountDraw(s, kFlatLabel);
      if (p.fsr_mask_layout != plume::RenderTextureLayout::DEPTH_WRITE) {
        const plume::RenderTextureBarrier to_depth(p.fsr_mask.get(), plume::RenderTextureLayout::DEPTH_WRITE);
        cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &to_depth, 1);
        p.fsr_mask_layout = plume::RenderTextureLayout::DEPTH_WRITE;
      }
      cmd->setFramebuffer(p.fsr_both_framebuffer.get());
      cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
      cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
      cmd->setPipeline(flat);
      BindUtilityTextures(cmd, easu_push, 1);  // (its deko3d form reads the source bound)
      cmd->setGraphicsPushConstants(0, &easu_push, 0, sizeof(easu_push));
      cmd->drawInstanced(3, 1, 0, 0);
      gpu_profile::Mark(s, kEasuLabel), gpu_profile::CountDraw(s, kEasuLabel);  // where the mask is 1 (drawn at 0.75, LESS)
      cmd->setFramebuffer(p.fsr_mask_framebuffer.get());
      cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height), 0.75f, 0.75f));
      cmd->setPipeline(easu_masked);
#if defined(PLUME_DEKO3D)
      if (IsDeko3D())
        banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, &source_slot, 1);
#endif
      cmd->setGraphicsPushConstants(0, &easu_push, 0, sizeof(easu_push));
      cmd->drawInstanced(3, 1, 0, 0);
      gpu_profile::Mark(s, kRcasLabel), gpu_profile::CountDraw(s, kRcasLabel);  // where it is 0.5 or 1 (drawn at 0.25, LESS)
      const plume::RenderTextureBarrier fsr_to_read(p.fsr.get(), plume::RenderTextureLayout::SHADER_READ);
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &fsr_to_read, 1);
      p.fsr_layout = plume::RenderTextureLayout::SHADER_READ;
      cmd->setFramebuffer(p.fsr_ui_mask_framebuffer.get());
      cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height), 0.25f, 0.25f));
      cmd->setPipeline(rcas_masked);
#if defined(PLUME_DEKO3D)
      if (IsDeko3D()) {
        const uint32_t fsr_slot = p.fsr_slot;
        banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, &fsr_slot, 1);
      }
#endif
      cmd->setGraphicsPushConstants(0, &rcas_push, 0, sizeof(rcas_push));
      cmd->drawInstanced(3, 1, 0, 0);
    } else {
      gpu_profile::Mark(s, kEasuLabel), gpu_profile::CountDraw(s, kEasuLabel);
      cmd->setFramebuffer(p.fsr_framebuffer.get());
      cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
      cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
      cmd->setPipeline(easu);
#if defined(PLUME_DEKO3D)
      // pgr4-nx (2026-12-11, uam's packed halves): the deko3d forms (shaders/host/fsr_*_ps.deko3d.glsl) read their source
      // as a BOUND texture, binding 0 (its handle with sampler 0, the linear clamp one): uam's short gathers and loads
      // (TLD4S, TLDS) where the bindless ones wanted three moves each.
      if (IsDeko3D())
        banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, &source_slot, 1);
#endif
      cmd->setGraphicsPushConstants(0, &easu_push, 0, sizeof(easu_push));
      cmd->drawInstanced(3, 1, 0, 0);
      gpu_profile::Mark(s, kRcasLabel), gpu_profile::CountDraw(s, kRcasLabel);
      const plume::RenderTextureBarrier to_read(p.fsr.get(), plume::RenderTextureLayout::SHADER_READ);
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &to_read, 1);
      p.fsr_layout = plume::RenderTextureLayout::SHADER_READ;
      cmd->setFramebuffer(p.framebuffer.get());
      cmd->setPipeline(rcas);
#if defined(PLUME_DEKO3D)
      if (IsDeko3D()) {
        const uint32_t fsr_slot = p.fsr_slot;
        banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, &fsr_slot, 1);
      }
#endif
      cmd->setGraphicsPushConstants(0, &rcas_push, 0, sizeof(rcas_push));
      cmd->drawInstanced(3, 1, 0, 0);
    }
  } else {
    cmd->setFramebuffer(p.framebuffer.get());
    cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
    cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
    cmd->setPipeline(pipeline);
    // (the user, 2026-12-18: MAKO's fast form too: its deko3d form reads the source bound)
    if (fxaa || smaa || filter == kMakoFastFilter || filter == kMakoFp16Filter)
      BindUtilityTextures(cmd, push, smaa ? 2 : 1);  // the deko3d forms read the source (and weights) bound
    cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    cmd->drawInstanced(3, 1, 0, 0);
  }

  ++ui->writes;  // banjo_renut_resolve_skip: the target changed
  // blur-nx (2026-11-18, the band at the top of the race at any internal height but the display's): the pass writes the
  // whole UI target, so it is written now, after every other view of its EDRAM. Without this its write_seq stayed at the
  // last frame's HUD, and the HUD's first blended draw (InheritEdramBeforeDrawLocked, blur_renut_edram_inherit) took the
  // post-processing buffers drawn over the same tiles earlier in the frame (1024x512, 512x256, 320x180 at base 000; at
  // the console's scale, as the UI target is in handheld mode) over its top rows. On the console the composite is the
  // newest write there. At the display's height no UI target is used, so 720 showed nothing.
  ui->write_seq = ++g_surface_write_seq;
  g_blur_color_write_last = ui->write_seq;
  ui->blur_inherit_checked = g_blur_color_write_last;
  RedirectToUiSurfaceLocked();
  banjo::renut_gpu::CountUiUpscale(true);
  return true;
}

// pgr4-nx (2026-12-11, FXAA without its copy: renut_fxaa_copy 3): at the display's resolution (no upscale after it) FXAA
// draws the composite's target into the UI target, every pixel (render/fxaa.cpp's pass into a texture), and the rest of
// the frame goes there (RedirectToUiSurfaceLocked), as after the upscale: FXAA reads a target it does not write, so it
// needs no copy of it first and none back (e163's console runs: the copy 0.42 to 0.73 ms of FXAA's 1.76 to 2.12). The
// HUD keeps the scene's depth target: at the display's resolution it is the UI target's size (UiDepthAfterCompositeLocked
// leaves it).
bool FxaaToUiLocked(HostSurface *surface) {
  VideoState &s = State();
  if (g_pass.failed || !surface || surface->depth || !surface->texture ||
      surface->samples != plume::RenderSampleCount::COUNT_1 || !(surface->scale == UiScale()) || UiRedirectedLocked() ||
      !s.command_list)
    return false;
  plume::RenderPipeline *pipeline = FxaaFullPipelineLocked(surface->format);
  HostSurface *ui = pipeline ? UiSurfaceLocked(surface) : nullptr;
  const uint32_t source_slot = SurfaceSampleSlotLocked(surface);
  if (!ui || source_slot == kInvalidDescriptor)
    return false;
  // As the upscale: the pass writes every pixel of the UI target (a resolve left in its image takes it first).
  HandOverBeforeWholeWriteLocked(ui);
  UiScalePass &p = g_pass;
  if (p.target != ui || p.target_generation != ui->generation || !p.framebuffer) {
    const plume::RenderTexture *colors[1] = {ui->texture.get()};
    Video::DropFramebufferLocked(p.framebuffer);
    p.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
    p.target = ui;
    p.target_generation = ui->generation;
    if (!p.framebuffer)
      return false;
  }
  static const uint32_t kLabel = gpu_profile::Label("FXAA");
  gpu_profile::Mark(s, kLabel);
  plume::RenderCommandList *cmd = s.command_list;
  plume::RenderTextureBarrier barriers[2];
  uint32_t count = 0;
  if (surface->layout != plume::RenderTextureLayout::SHADER_READ) {
    barriers[count++] = plume::RenderTextureBarrier(surface->texture.get(), plume::RenderTextureLayout::SHADER_READ);
    surface->layout = plume::RenderTextureLayout::SHADER_READ;
  }
  if (ui->layout != plume::RenderTextureLayout::COLOR_WRITE) {
    barriers[count++] = plume::RenderTextureBarrier(ui->texture.get(), plume::RenderTextureLayout::COLOR_WRITE);
    ui->layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  if (count)
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, barriers, count);
  // pgr4-nx (2026-12-11, renut_fxaa_copy 4): the copy with the edges marked, then FXAA where marked (render/fxaa.cpp);
  // failing that, the one pass below.
  if (!(FxaaCopyMode() == 4 && FxaaMaskedLocked(ui, source_slot))) {
    const uint32_t width = ui->scale.Size(ui->width), height = ui->scale.Size(ui->height);
    UtilityPush push{};
    push.scale[0] = 1.0f / float(width);
    push.scale[1] = 1.0f / float(height);
    push.translate[0] = float(width);
    push.translate[1] = float(height);
    push.texture_index = source_slot;
    push.sampler_index = kLinearClampSamplerSlot;
    push.param0 = banjo::renut_gpu::FxaaThreshold();
    push.param1 = banjo::renut_gpu::FxaaThresholdMin();
    cmd->setGraphicsPipelineLayout(s.utility_layout.get());
    cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
    cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
    cmd->setFramebuffer(p.framebuffer.get());
    cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
    cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
    cmd->setPipeline(pipeline);
    BindUtilityTextures(cmd, push, 1);
    cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    cmd->drawInstanced(3, 1, 0, 0);
  }
  ++ui->writes;  // banjo_renut_resolve_skip: the target changed
  ui->write_seq = ++g_surface_write_seq;  // blur-nx (2026-11-18): written whole now (UiScaleAfterCompositeLocked says why)
  g_blur_color_write_last = ui->write_seq;
  ui->blur_inherit_checked = g_blur_color_write_last;
  RedirectToUiSurfaceLocked();
  return true;
}

}  // namespace renut::gpu

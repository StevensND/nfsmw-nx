// Port 1767: half_layers.h.
#include "renut_engine/gpu/render/half_layers.h"

#include <algorithm>
#include <bit>
#include <memory>
#include <utility>
#include <vector>

#include <plume_render_interface.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/composite_after_rule.h"  // ParseHashList
#include "renut_engine/gpu/render/half_layer_rule.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/render/ui_scale.h"  // UiDepthCopyLocked

#include <rex/cvar.h>

#include "host_shaders/smaa_vs.spirv.h"
#include "host_shaders/ui_upscale_ps.spirv.h"
#if defined(PLUME_DEKO3D)
#include "host_shaders/smaa_vs.deko3d.h"
#include "host_shaders/ui_upscale_ps.deko3d.h"
#endif
#if defined(_WIN32)
#include "host_shaders/smaa_vs.dxil.h"
#include "host_shaders/ui_upscale_ps.dxil.h"
#endif

REXCVAR_DEFINE_STRING(renut_half_size_layers, "", "Renut",
                      "NOT the same picture (softer): pixel shaders (16 hex digits, commas between) whose blended draws that write no "
                      "depth (smoke, fire, pyro) are drawn at half the resolution each way and laid over the scene in one pass, a "
                      "quarter of the pixels. Only triangles, only into one target of 8 or 16 bits a channel without MSAA, and only "
                      "while a frame has many of them (renut_half_size_layers_from). Not for a shader that reads its place on the "
                      "screen (soft particles). The scene's own alpha is left as it was. Look at fog and smoke in motion: the game this "
                      "came from gave it up, because its fog blinked (port 1953 is for that). Empty (the default): none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_half_size_layers_from, 8, "Renut",
                     "renut_half_size_layers: how many such draws a frame must have before the next ones go to the small target (and "
                     "for 90 frames after). 0: always")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu::half_layers {
HostSurface *g_scene = nullptr;

namespace {
struct Pass {
  std::unique_ptr<plume::RenderShader> vs, ps;
  std::unique_ptr<plume::RenderPipeline> composite;
  plume::RenderFormat composite_format = plume::RenderFormat::UNKNOWN;
  std::unique_ptr<plume::RenderTexture> colour, depth;
  std::unique_ptr<plume::RenderTextureView> colour_view;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer, depth_framebuffer;
  uint32_t slot = kInvalidDescriptor;
  uint32_t width = 0, height = 0;  // the small target's
  plume::RenderFormat colour_format = plume::RenderFormat::UNKNOWN, depth_format = plume::RenderFormat::UNKNOWN;
  plume::RenderTextureLayout colour_layout = plume::RenderTextureLayout::UNKNOWN;
  plume::RenderTextureLayout depth_layout = plume::RenderTextureLayout::UNKNOWN;
  HostSurface *scene_depth = nullptr;
  Gate gate;
  uint64_t passes = 0;
  bool failed = false;
} g_pass;

const std::vector<uint64_t> &List() {
  static const std::vector<uint64_t> list = [] {
    size_t bad = 0;
    std::vector<uint64_t> l = banjo::renut_gpu::ParseHashList(REXCVAR_GET(renut_half_size_layers), &bad);
    if (bad)
      RGPU_WARN("[renut] renut_half_size_layers: {} entries are no 16 digit hashes, left out", bad);
    return l;
  }();
  return list;
}

void Fail(const char *what) {
  g_pass.failed = true;
  RGPU_WARN("[renut] renut_half_size_layers: {} could not be made: the layers are drawn whole", what);
}

void MoveLocked(plume::RenderTexture *texture, plume::RenderTextureLayout &now, plume::RenderTextureLayout layout) {
  if (now == layout)
    return;
  const plume::RenderTextureBarrier barrier(texture, layout);
  State().command_list->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &barrier, 1);
  now = layout;
}

bool MakeCompositeLocked(VideoState &s, plume::RenderFormat format) {
  Pass &p = g_pass;
  if (!p.vs) {
    p.vs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(smaa_vs), "smaa_vs");
    p.ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(ui_upscale_ps), "ui_upscale_ps");
    if (!p.vs || !p.ps)
      return false;
  }
  if (p.composite && p.composite_format == format)
    return true;
  if (p.composite)
    return false;  // (one format a run: the pipeline in use cannot be freed here, and no game has shown two)
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = p.vs.get();
  desc.pixelShader = p.ps.get();
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.renderTargetCount = 1;
  desc.renderTargetFormat[0] = format;
  plume::RenderBlendDesc blend = plume::RenderBlendDesc::Copy();  // (its source factor ONE, its operation ADD)
  blend.blendEnabled = true;
  blend.dstBlend = plume::RenderBlend::SRC_ALPHA;  // scene * alpha + colour
  blend.renderTargetWriteMask = uint8_t(plume::RenderColorWriteEnable::RED) | uint8_t(plume::RenderColorWriteEnable::GREEN) |
                                uint8_t(plume::RenderColorWriteEnable::BLUE);
  desc.renderTargetBlend[0] = blend;
  desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
  p.composite = s.device->createGraphicsPipeline(desc);
  if (!p.composite)
    return false;
  p.composite->setName("renut half-size layers");
  p.composite_format = format;
  return true;
}

bool MakeTargetsLocked(VideoState &s, uint32_t width, uint32_t height, plume::RenderFormat colour, plume::RenderFormat depth) {
  Pass &p = g_pass;
  if (p.framebuffer && p.width == width && p.height == height && p.colour_format == colour && p.depth_format == depth)
    return true;
  Video::DropFramebufferLocked(p.framebuffer);  // (lists in flight may still use the old ones)
  Video::DropFramebufferLocked(p.depth_framebuffer);
  if (p.colour_view)
    Video::RetireLocked(std::move(p.colour_view));
  if (p.colour)
    Video::RetireLocked(std::move(p.colour));
  if (p.depth)
    Video::RetireLocked(std::move(p.depth));
  if (p.slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(p.slot);
  p.slot = kInvalidDescriptor;
  p.colour_layout = p.depth_layout = plume::RenderTextureLayout::UNKNOWN;
  p.colour = s.device->createTexture(plume::RenderTextureDesc::ColorTarget(width, height, colour));
  p.depth = s.device->createTexture(plume::RenderTextureDesc::DepthTarget(width, height, depth));
  if (!p.colour || !p.depth)
    return false;
  p.colour->setName("renut half-size layers");
  p.depth->setName("renut half-size layers' depth");
  p.colour_view = p.colour->createTextureView(plume::RenderTextureViewDesc::Texture2D(colour));
  p.slot = Video::AllocateTextureSlotLocked();
  if (!p.colour_view || p.slot == kInvalidDescriptor)
    return false;
  Video::SetTextureSlotLocked(p.slot, p.colour.get(), p.colour_view.get());
  const plume::RenderTexture *colours[] = {p.colour.get()};
  p.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colours, 1, p.depth.get()));
  p.depth_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(nullptr, 0, p.depth.get()));
  if (!p.framebuffer || !p.depth_framebuffer)
    return false;
  p.width = width, p.height = height, p.colour_format = colour, p.depth_format = depth;
  RGPU_INFO("[renut] renut_half_size_layers: a target of {}x{}", width, height);
  return true;
}
}  // namespace

bool Enabled() { return !List().empty(); }
bool Listed(uint64_t hash) { return std::find(List().begin(), List().end(), hash) != List().end(); }

bool WantedLocked() {
  Pass &p = g_pass;
  static const uint32_t many = uint32_t(std::max(0, int(REXCVAR_GET(renut_half_size_layers_from))));
  p.gate.Layer(TextureFrameLocked(), many);
  return !p.failed && (g_scene || p.gate.MayOpen());
}

bool FitsLocked(const HostSurface *colour, const HostSurface *depth) {
  if (!colour || !depth || !colour->texture || !depth->texture)
    return false;
  // (the alpha holds what is left of the scene: two bits, or none, are not enough)
  switch (colour->format) {
  case plume::RenderFormat::R8G8B8A8_UNORM:
  case plume::RenderFormat::B8G8R8A8_UNORM:
  case plume::RenderFormat::R16G16B16A16_FLOAT:
  case plume::RenderFormat::R16G16B16A16_UNORM: break;
  default: return false;
  }
  if (g_pass.composite && g_pass.composite_format != colour->format)
    return false;
  return colour->samples == plume::RenderSampleCount::COUNT_1 && depth->samples == plume::RenderSampleCount::COUNT_1 &&
         colour->width == depth->width && colour->height == depth->height && colour->scale == depth->scale &&
         colour->scale.Size(colour->width) >= 640 && colour->scale.Size(colour->height) >= 360;
}

bool IsOpenFor(const HostSurface *colour, const HostSurface *depth) {
  return g_scene && g_scene == colour && g_pass.scene_depth == depth;
}

plume::RenderFramebuffer *Framebuffer() { return g_pass.framebuffer.get(); }

bool OpenLocked(HostSurface *colour, HostSurface *depth) {
  Pass &p = g_pass;
  VideoState &s = State();
  const uint32_t width = colour->scale.Size(colour->width), height = colour->scale.Size(colour->height);
  if (!s.command_list || !MakeCompositeLocked(s, colour->format)) {
    Fail("the pass");
    return false;
  }
  if (!MakeTargetsLocked(s, Half(width), Half(height), colour->format, depth->format)) {
    Fail("the small target");
    return false;
  }
  const uint32_t depth_slot = SurfaceSampleSlotLocked(depth);
  if (depth_slot == kInvalidDescriptor)
    return false;
  static const uint32_t kLabel = gpu_profile::Label("Half-size layers");
  gpu_profile::Mark(s, kLabel);
  TransitionSurfaceLocked(depth, plume::RenderTextureLayout::SHADER_READ);
  MoveLocked(p.colour.get(), p.colour_layout, plume::RenderTextureLayout::COLOR_WRITE);
  MoveLocked(p.depth.get(), p.depth_layout, plume::RenderTextureLayout::DEPTH_WRITE);
  // (one texel of the scene's four, unfiltered: a depth between two surfaces would be on neither)
  if (!UiDepthCopyLocked(p.depth_framebuffer.get(), p.depth_format, depth_slot, p.width, p.height, width, height)) {
    Fail("the depth's copy");
    return false;
  }
  s.command_list->setFramebuffer(p.framebuffer.get());
  s.command_list->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 1.0f));
  g_scene = colour;
  p.scene_depth = depth;
  p.gate.Opened();
  return true;
}

bool CompositeLocked() {
  Pass &p = g_pass;
  HostSurface *const scene = std::exchange(g_scene, nullptr);
  p.scene_depth = nullptr;
  if (!scene || !scene->texture || !Video::EnsureCommandListLocked())
    return false;
  VideoState &s = State();
  HostSurface *const colours[] = {scene};
  plume::RenderFramebuffer *framebuffer = GetFramebufferLocked(colours, 1, nullptr);
  if (!framebuffer)
    return false;
  static const uint32_t kLabel = gpu_profile::Label("Half-size layers over the scene");
  gpu_profile::Mark(s, kLabel);
  TransitionSurfaceLocked(scene, plume::RenderTextureLayout::COLOR_WRITE);
  MoveLocked(p.colour.get(), p.colour_layout, plume::RenderTextureLayout::SHADER_READ);
  const uint32_t width = scene->scale.Size(scene->width), height = scene->scale.Size(scene->height);
  UtilityPush push{};
  push.scale[0] = 1.0f / float(p.width);
  push.scale[1] = 1.0f / float(p.height);
  push.translate[0] = float(p.width);
  push.translate[1] = float(p.height);
  push.texture_index = p.slot;
  push.sampler_index = kLinearClampSamplerSlot;
  plume::RenderCommandList *cmd = s.command_list;
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  cmd->setFramebuffer(framebuffer);
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(width), float(height)));
  cmd->setScissors(plume::RenderRect(0, 0, int32_t(width), int32_t(height)));
  cmd->setPipeline(p.composite.get());
  cmd->setGraphicsPushConstants(0, &push, 0, sizeof(push));
  cmd->drawInstanced(3, 1, 0, 0);
  if (std::has_single_bit(++p.passes))
    RGPU_INFO("[renut] renut_half_size_layers: {} passes so far", p.passes);
  return true;
}

void ForgetLocked(const HostSurface *surface) {
  if (surface == g_scene || surface == g_pass.scene_depth) {
    g_scene = nullptr;
    g_pass.scene_depth = nullptr;
  }
}

}  // namespace renut::gpu::half_layers

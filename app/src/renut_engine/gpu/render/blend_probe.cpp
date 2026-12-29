/**
 * @file    gpu/render/blend_probe.cpp
 * @brief   Port 1543 (2026-12-27, renut_diag_blend_exact): see blend_probe.h.
 *
 * Many games leave "source alpha, inverse source alpha" on for what is opaque (Beautiful Katamari: its whole scene and its depth of
 * field's mix). At an alpha of 1 the sum is the source, but a pixel that is blended is read before it is written, and nothing says
 * that the hardware rounds it as it rounds a plain write: its blender may work with fewer bits than the shader's float has. Only
 * when it gives the same bits may a renderer leave the blending out. Asked of the GPU here, for the formats games draw into.
 */
#include "renut_engine/gpu/render/blend_probe.h"

#include <array>
#include <memory>

#include <plume_render_interface.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/log.h"

#include <rex/cvar.h>

#include "host_shaders/blend_probe_ps.spirv.h"
#if defined(PLUME_DEKO3D)
#include "host_shaders/blend_probe_ps.deko3d.h"
#endif
#if defined(_WIN32)
#include "host_shaders/blend_probe_ps.dxil.h"
#endif

REXCVAR_DEFINE_BOOL(renut_diag_blend_exact, false, "Renut",
                    "Diagnostic, any renderer: at start, whether this GPU writes the same pixels with and without blending when the "
                    "source's alpha is 1, and how long full-screen draws take either way, in the log. The game is drawn as always")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

bool BlendProbeWanted() { return REXCVAR_GET(renut_diag_blend_exact); }

namespace {

using plume::RenderFormat;

struct ProbeTarget {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
};

ProbeTarget MakeTarget(VideoState &s, uint32_t w, uint32_t h, RenderFormat format, plume::RenderSampleCounts samples) {
  ProbeTarget t;
  t.texture = s.device->createTexture(plume::RenderTextureDesc::ColorTarget(w, h, format, plume::RenderMultisampling(samples)));
  const plume::RenderTexture *attachment = t.texture.get();
  if (attachment)
    t.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(&attachment, 1));
  return t;
}

std::unique_ptr<plume::RenderPipeline> MakePipeline(VideoState &s, const plume::RenderShader *ps, RenderFormat format,
                                                    plume::RenderSampleCounts samples, bool blended) {
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = s.present_vs.get();
  desc.pixelShader = ps;
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.multisampling.sampleCount = samples;
  desc.renderTargetCount = 1;
  desc.renderTargetFormat[0] = format;
  desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
  if (blended) {  // as the games' 07060706: the alpha too
    desc.renderTargetBlend[0] = plume::RenderBlendDesc::AlphaBlend();
    desc.renderTargetBlend[0].srcBlendAlpha = plume::RenderBlend::SRC_ALPHA;
  }
  return s.device->createGraphicsPipeline(desc);
}

struct ProbeList {
  VideoState &s;
  std::unique_ptr<plume::RenderCommandList> list;
  std::unique_ptr<plume::RenderCommandFence> fence;

  explicit ProbeList(VideoState &state) : s(state), list(state.queue->createCommandList()), fence(state.device->createCommandFence()) {}
  bool ok() const { return list && fence; }
  void Begin(const ProbeTarget &t, uint32_t w, uint32_t h) {
    list->begin();
    Bind(t, w, h);
  }
  void Bind(const ProbeTarget &t, uint32_t w, uint32_t h) {
    list->barriers(plume::RenderBarrierStage::GRAPHICS, plume::RenderTextureBarrier(t.texture.get(), plume::RenderTextureLayout::COLOR_WRITE));
    list->setFramebuffer(t.framebuffer.get());
    list->setViewports(plume::RenderViewport(0.0f, 0.0f, float(w), float(h)));
    list->setScissors(plume::RenderRect(0, 0, int32_t(w), int32_t(h)));
    list->setGraphicsPipelineLayout(s.utility_layout.get());
    list->setGraphicsDescriptorSet(s.texture_set.get(), 0);
    list->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  }
  void Draw(const plume::RenderPipeline *pipeline, float colours) {
    UtilityPush push{};
    push.scale[0] = push.scale[1] = 1.0f;
    push.param0 = colours;
    list->setPipeline(pipeline);
    list->setGraphicsPushConstants(0, &push, 0, sizeof(push));
    list->drawInstanced(3, 1, 0, 0);
  }
  void Run() {
    list->end();
    s.queue->executeCommandLists(list.get(), fence.get());
    s.queue->waitForCommandFence(fence.get());
  }
};

struct ProbeFormat {
  const char *name;
  RenderFormat format;
  uint32_t bytes;
};
constexpr ProbeFormat kFormats[] = {{"8 bits a channel", RenderFormat::R8G8B8A8_UNORM, 4},
                                    {"10 bits a channel", RenderFormat::R10G10B10A2_UNORM, 4},
                                    {"16 bits a channel", RenderFormat::R16G16B16A16_UNORM, 8},
                                    {"16-bit floats", RenderFormat::R16G16B16A16_FLOAT, 8}};

void ProbeBits(VideoState &s, const plume::RenderShader *ps, ProbeList &run) {
  constexpr uint32_t kSide = 1024;
  for (const ProbeFormat &f : kFormats) {
    constexpr auto k1x = plume::RenderSampleCount::COUNT_1;
    const auto plain = MakePipeline(s, ps, f.format, k1x, false), blended = MakePipeline(s, ps, f.format, k1x, true);
    ProbeTarget t[2] = {MakeTarget(s, kSide, kSide, f.format, k1x), MakeTarget(s, kSide, kSide, f.format, k1x)};
    std::unique_ptr<plume::RenderBuffer> read[2];
    for (auto &r : read)
      r = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(kSide) * kSide * f.bytes));
    if (!plain || !blended || !t[0].framebuffer || !t[1].framebuffer || !read[0] || !read[1]) {
      RGPU_INFO("[blend probe] {}: not made", f.name);
      continue;
    }
    run.Begin(t[0], kSide, kSide);
    for (int i = 0; i < 2; ++i) {
      if (i)
        run.Bind(t[i], kSide, kSide);
      run.Draw(plain.get(), 1.0f);  // other colours first: what a blended pixel reads
      run.Draw(i ? blended.get() : plain.get(), 0.0f);
      run.list->setFramebuffer(nullptr);
      run.list->barriers(plume::RenderBarrierStage::COPY,
                         plume::RenderTextureBarrier(t[i].texture.get(), plume::RenderTextureLayout::COPY_SOURCE));
      run.list->copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(read[i].get(), f.format, kSide, kSide, 1, kSide),
                                  plume::RenderTextureCopyLocation::Subresource(t[i].texture.get()));
    }
    run.Run();
    const plume::RenderRange range(0, uint64_t(kSide) * kSide * f.bytes);
    const auto *a = static_cast<const uint8_t *>(read[0]->map(0, &range)), *b = static_cast<const uint8_t *>(read[1]->map(0, &range));
    if (a && b) {
      const size_t in = (size_t(kSide) * kSide - kBlendProbeOutside), skip = kBlendProbeOutside * f.bytes;
      const BlendDifference out = CompareBlendProbe(a, b, kBlendProbeOutside, f.bytes), d = CompareBlendProbe(a + skip, b + skip, in, f.bytes);
      const size_t first = d.pixels ? kBlendProbeOutside + d.first : out.first;
      uint64_t x = 0, y = 0, some = 0;
      std::memcpy(&x, a + first * f.bytes, f.bytes);
      std::memcpy(&y, b + first * f.bytes, f.bytes);
      for (size_t i = kBlendProbeOutside; i < size_t(kSide) * kSide; i += 4099)  // (an empty picture would agree with itself)
        some += std::memcmp(a + i * f.bytes, a + skip, f.bytes) != 0;
      RGPU_INFO("[blend probe] {}: {} of {} colours from 0 to 1 and {} of {} of any size differ between a plain write and one blended at "
                "an alpha of 1{}{}",
                f.name, d.pixels, in, out.pixels, kBlendProbeOutside,
                d.pixels || out.pixels ? fmt::format(" (the first, {}: {:X}, blended {:X})", first, x, y) : "",
                some ? "" : " (NOT VALID: the picture is empty)");
    }
    if (a)
      read[0]->unmap();
    if (b)
      read[1]->unmap();
  }
}

void ProbeCost(VideoState &s, const plume::RenderShader *ps, ProbeList &run) {
  if (!s.device->getCapabilities().queryPools)
    return;
  constexpr uint32_t kW = 1280, kH = 720, kDraws = 32;
  const auto pool = s.device->createQueryPool(2);
  for (const auto samples : {plume::RenderSampleCount::COUNT_1, plume::RenderSampleCount::COUNT_4}) {
    constexpr RenderFormat kFormat = RenderFormat::R8G8B8A8_UNORM;
    const auto plain = MakePipeline(s, ps, kFormat, samples, false), blended = MakePipeline(s, ps, kFormat, samples, true);
    const ProbeTarget t = MakeTarget(s, kW, kH, kFormat, samples);
    if (!pool || !plain || !blended || !t.framebuffer)
      return;
    for (const float colours : {0.0f, 2.0f}) {
      double us[2] = {};
      for (int i = 0; i < 2; ++i) {
        run.Begin(t, kW, kH);
        run.list->resetQueryPool(pool.get(), 0, 2);
        run.Draw(plain.get(), colours);
        run.list->writeTimestamp(pool.get(), 0);
        for (uint32_t n = 0; n < kDraws; ++n)
          run.Draw(i ? blended.get() : plain.get(), colours);
        run.list->writeTimestamp(pool.get(), 1);
        run.Run();
        pool->queryResults();
        us[i] = double(pool->getResults()[1] - pool->getResults()[0]) / 1000.0 / kDraws;
      }
      RGPU_INFO("[blend probe] a 1280x720 draw at {}x, {}: {:.1f} us plain, {:.1f} us blended at an alpha of 1", int(samples),
                colours == 0.0f ? "every pixel another colour" : "one colour", us[0], us[1]);
    }
  }
}

}  // namespace

[[gnu::cold]] void BlendProbe(VideoState &s) {
  const auto ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(blend_probe_ps), "blend_probe_ps");
  ProbeList run(s);
  if (!ps || !s.present_vs || !run.ok()) {
    RGPU_WARN("[blend probe] not run: its shader or its list could not be made (renut_diag_blend_exact)");
    return;
  }
  ProbeBits(s, ps.get(), run);
  ProbeCost(s, ps.get(), run);
}

}  // namespace renut::gpu

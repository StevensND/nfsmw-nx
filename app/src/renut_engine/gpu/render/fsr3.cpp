// Ports 1340-1341 (FSR 3.1, 2026-12-27): see fsr3.h. The algorithm is AMD's FidelityFX Super Resolution 3.1 (MIT, Copyright
// (C) 2024 Advanced Micro Devices, Inc.: THIRD_PARTY_NOTICES.md); the passes here are our own form of it.
#include "renut_engine/gpu/render/fsr3.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>

#include <plume_render_interface.h>
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#include <plume_deko3d_raw_compute.h>
#endif

#include <rex/cvar.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_record.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/fsr3_memory.h"
#include "renut_engine/gpu/render/fsr3_objects.h"
#include "renut_engine/gpu/render/fsr3_original.h"
#include "renut_engine/gpu/render/fsr3_record.h"  // port 1346
#include "renut_engine/gpu/render/fsr3_scene.h"
#include "renut_engine/gpu/render/surfaces.h"

#if defined(PLUME_DEKO3D)
#include "host_shaders/fsr3_accumulate_ps.deko3d.h"
#include "host_shaders/fsr3_change2_ps.deko3d.h"
#include "host_shaders/fsr3_change_half_ps.deko3d.h"
#include "host_shaders/fsr3_change_ps.deko3d.h"
#include "host_shaders/fsr3_instability_ps.deko3d.h"
#include "host_shaders/fsr3_mip_ps.deko3d.h"
#include "host_shaders/fsr3_moved_cs.deko3d.h"
#include "host_shaders/fsr3_original_clear_buffer_cs.deko3d.h"
#include "host_shaders/fsr3_prepare_ps.deko3d.h"
#include "host_shaders/fsr3_prepare_tone_ps.deko3d.h"
#include "host_shaders/fsr3_sharpen_half_ps.deko3d.h"
#include "host_shaders/fsr3_sharpen_ps.deko3d.h"
#include "host_shaders/fsr3_state_half_ps.deko3d.h"
#include "host_shaders/fsr3_state_ps.deko3d.h"
#include "host_shaders/smaa_vs.deko3d.h"
#endif

REXCVAR_DEFINE_INT32(renut_fsr3_fallback, 6, "Renut",
                     "Port 1341: the upscale taken where FSR 3.1 (banjo_renut_upscale_filter 7) cannot run: the PC's back ends, a "
                     "frame whose scene is not understood (the log says why, once): banjo_renut_upscale_filter's 0 to 6, 6 = "
                     "MAKO")
    .range(0, 6);
REXCVAR_DEFINE_DOUBLE(renut_fsr3_sharpness, -0.25, "Renut",
                      "Port 1341: FSR 3.1's sharpening in stops, as FSR 1's: 0 = AMD's strongest, each stop halves it, below 0 "
                      "stronger; -0.25 = the peers' (their adaptive form, which spares what is sharp already)")
    .range(-1.0, 4.0);
REXCVAR_DEFINE_BOOL(renut_fsr3_original, false, "Renut",
                    "Port 1340: FSR 3.1's original passes (AMD's compute shaders as mf2_nx and tw2de_nx have them) in place of the "
                    "chain of port 1341. A reference for its picture and its cost; about twice the GPU time. In-run "
                    "A/B 666: the original in the off half");
REXCVAR_DEFINE_BOOL(renut_fsr3_dynamic, true, "Renut",
                    "Port 1345: FSR 3.1 with dynamic resolution (banjo_renut_dynamic_resolution_*): its history goes on over a "
                    "change of the render size, and the memory for the range's largest size is taken once. Off: with dynamic "
                    "resolution on, the upscale of renut_fsr3_fallback instead");
REXCVAR_DEFINE_BOOL(renut_fsr3_sharpen_half, true, "Renut",
                    "Port 1989: FSR 3.1's sharpening works out the neighbours' colours and the noise in 16-bit numbers, two an "
                    "instruction. In-run A/B 1330: the off half in 32 bits (1333: all three of ports 1989 to 1991)");
REXCVAR_DEFINE_BOOL(renut_fsr3_change_half, true, "Renut",
                    "Port 1990: FSR 3.1's change of light (each pixel's luma and its neighbours' against those of the frame before) "
                    "in 16-bit numbers, two pixels an instruction, from logarithms its first pass writes beside the luma (a texture of "
                    "16 bits a pixel of the scene, for two frames). In-run A/B 1331: the off half in 32 bits, without that texture");
REXCVAR_DEFINE_BOOL(renut_fsr3_state_half, true, "Renut",
                    "Port 1991: the range of the nine colours around a pixel, in FSR 3.1's state pass, in 16-bit numbers. In-run A/B "
                    "1332: the off half in 32 bits");

namespace renut::gpu {

void HandOverBeforeWholeWriteLocked(HostSurface *surface);  // render/draw.cpp

namespace {

fsr3::StateLine g_state_line;

// Whether to log that the upscaler does not run (why), or runs again (null). The clock is read only when that is news.
bool TellState(const char *why) {
  return g_state_line.Changed(why) &&
         g_state_line.Tell(why, std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool No(const char *why) {
  if (TellState(why)) {
    RGPU_WARN("[renut] FSR 3.1 does not run: {}. The upscale of renut_fsr3_fallback ({}) instead", why, Fsr3Fallback());
  }
  return false;
}

#if defined(PLUME_DEKO3D)

using plume::RenderFormat;
using plume::RenderTextureLayout;

// The passes' constants (shaders/host/fsr3_common.glsli).
struct Fsr3Constants {
  float lr[4], hr[4], jit[4], dep[4], k0[4], k1[4], k2[4], cam[12], acc0[4], acc1[4], acc2[4];
};
static_assert(sizeof(Fsr3Constants) == 208 && sizeof(Fsr3Constants) <= 256);  // (plume's push block)

enum Pass : uint32_t {
  kPrepare, kChange, kMip, kChange2, kState, kInstability, kAccumulate, kSharpen,
  // Ports 1989-1991: these four in 16-bit numbers (the first: with the luma's logarithm, which kChangeHalf reads).
  kPrepareTone, kChangeHalf, kStateHalf, kSharpenHalf, kPasses
};

struct Image {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  uint32_t slot = kInvalidDescriptor;
  RenderTextureLayout layout = RenderTextureLayout::UNKNOWN;
};

struct Chain {
  bool failed = false;
  std::unique_ptr<plume::RenderShader> vs, ps[kPasses];
  std::unique_ptr<plume::RenderPipeline> pipelines[kPasses];
  std::unique_ptr<plume::RenderPipeline> other_formats[2][4];  // the sharpening's (both forms) for targets of another format than the last
  RenderFormat target_format = RenderFormat::UNKNOWN;       // the last one's
  RenderFormat other_format[4] = {};
  uint32_t hr_w = 0, hr_h = 0;
  uint32_t side_w[2] = {}, side_h[2] = {}, single_w = 0, single_h = 0;  // what the pairs' halves and the others are of now
  // Port 1345: with dynamic resolution, the memory of the pairs' halves and of the others, for the size 'most' ({0, 0}: one
  // size, each texture its own memory).
  fsr3::Arena side_memory[2], single_memory;
  fsr3::Extent most;
  bool overlaid = false;  // new textures lie over old ones: a barrier before the first write
  Image tone[2];             // port 1990: the lumas' logarithms
  fsr3::ToneHalves tones;    // which of the two were written
  Image luma[2], acc[2], kept[2], history[2], held[2], mvz, ycc, state, lock, range[2], instability, gap, change, gap4, gap8;
  std::unique_ptr<plume::RenderFramebuffer> prepare_fb[2], prepare_tone_fb[2], change_fb, mip_fb[2], change2_fb, state_fb[2], instability_fb[2], accumulate_fb[2],
      target_fb;
  // The end of pass 1, a compute pass (fsr3_moved_cs): the nearest depths where their surfaces were, and what clears them.
  std::unique_ptr<plume::RenderShader> moved_cs[2];
  std::unique_ptr<plume::RenderPipeline> moved_pipelines[2];
  std::unique_ptr<plume::RenderBuffer> moved;
  uint64_t moved_address = 0;
  uint32_t moved_pixels = 0;
  fsr3::MovedFrame moved_frame;
  const HostSurface *target = nullptr;
  uint64_t target_generation = 0;
  uint32_t side = 0;   // which of the pairs the last frame wrote
  bool history_ok = false;
  float rounding = 0.0f;
} g_chain;

void DropLocked(Image &i) {
  if (i.slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(i.slot);
  i.slot = kInvalidDescriptor;
  if (i.view)
    Video::RetireLocked(std::move(i.view));
  if (i.texture)
    Video::RetireLocked(std::move(i.texture));
  i.layout = RenderTextureLayout::UNKNOWN;
}

bool MakeLocked(VideoState &s, Image &i, uint32_t w, uint32_t h, RenderFormat format, const char *name,
                fsr3::Arena *memory = nullptr) {
  DropLocked(i);
  const plume::RenderTextureDesc desc = plume::RenderTextureDesc::ColorTarget(w, h, format);
  i.texture = memory && memory->memory ? memory->Lay(desc) : s.device->createTexture(desc);
  if (!i.texture)
    return false;
  i.texture->setName(name);
  i.view = i.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(format));
  if (!i.view)
    return false;
  i.slot = Video::AllocateTextureSlotLocked();
  if (i.slot == kInvalidDescriptor)
    return false;
  Video::SetTextureSlotLocked(i.slot, i.texture.get(), i.view.get());
  return true;
}

// Port 1864 (2026-12-28): room for all the targets there can be (tools/tests/pass_lists_test.py counts). It had room for four, and the state pass has
// five: the graphics layer took an address on the stack for the fifth texture, and the GPU drew into whatever that named. In Katamari's hub nothing was
// seen of it; at the first level the whole console stopped.
std::unique_ptr<plume::RenderFramebuffer> Framebuffer(VideoState &s, std::initializer_list<const Image *> images) {
  const plume::RenderTexture *colors[8] = {};
  if (images.size() > std::size(colors))
    return nullptr;  // (the passes cannot be made: renut_fsr3_fallback's upscale)
  uint32_t n = 0;
  for (const Image *i : images)
    colors[n++] = i->texture.get();
  return s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, n, nullptr));
}

void DropFramebuffersLocked() {
  Chain &c = g_chain;
  for (auto *fb : {&c.prepare_fb[0], &c.prepare_fb[1], &c.prepare_tone_fb[0], &c.prepare_tone_fb[1], &c.change_fb, &c.mip_fb[0], &c.mip_fb[1], &c.change2_fb, &c.state_fb[0],
                   &c.state_fb[1], &c.instability_fb[0], &c.instability_fb[1]})
    Video::DropFramebufferLocked(*fb);
}

constexpr RenderFormat kMvz = RenderFormat::R16G16B16A16_FLOAT, kYcc = RenderFormat::R10G10B10A2_UNORM, kLuma = RenderFormat::R16_FLOAT,
                       kAcc = RenderFormat::R8_UNORM, kKept = RenderFormat::R8G8B8A8_UNORM, kGap = RenderFormat::R16G16_FLOAT,
                       kChanged = RenderFormat::R16G16_FLOAT, kStates = RenderFormat::R8G8B8A8_UNORM, kLock = RenderFormat::R8_UNORM,
                       kInstable = RenderFormat::R8_UNORM, kHistory = RenderFormat::R10G10B10A2_UNORM,
                       kHeld = RenderFormat::R16_UNORM;

// Everything of the render size gone, and its memory with it.
void DropRenderSizeLocked() {
  Chain &c = g_chain;
  DropFramebuffersLocked();
  for (Image *i : {&c.luma[0], &c.luma[1], &c.tone[0], &c.tone[1], &c.acc[0], &c.acc[1], &c.kept[0], &c.kept[1], &c.mvz, &c.ycc, &c.state, &c.lock,
                   &c.range[0], &c.range[1], &c.instability, &c.gap, &c.change, &c.gap4, &c.gap8})
    DropLocked(*i);
  for (fsr3::Arena *a : {&c.side_memory[0], &c.side_memory[1], &c.single_memory})
    a->DropLocked();
  if (c.moved)
    Video::RetireLocked(std::move(c.moved));
  c.moved_address = 0;
  c.moved_pixels = 0;
  c.side_w[0] = c.side_w[1] = c.side_h[0] = c.side_h[1] = c.single_w = c.single_h = 0;
  c.most = {};
  c.history_ok = false;
}

// One half of the pairs, at this size.
bool SideLocked(VideoState &s, uint32_t i, uint32_t w, uint32_t h) {
  Chain &c = g_chain;
  if (c.side_w[i] == w && c.side_h[i] == h)
    return true;
  fsr3::Arena *m = &c.side_memory[i];
  m->used = 0;
  c.overlaid = c.overlaid || m->memory;
  for (auto *fb : {&c.prepare_fb[i], &c.prepare_tone_fb[i], &c.state_fb[i], &c.instability_fb[i]})
    Video::DropFramebufferLocked(*fb);
  c.side_w[i] = c.side_h[i] = 0;
  if (!MakeLocked(s, c.luma[i], w, h, kLuma, "renut FSR 3.1 luma", m) ||
      !MakeLocked(s, c.acc[i], w, h, kAcc, "renut FSR 3.1 accumulation", m) ||
      !MakeLocked(s, c.kept[i], w, h, kKept, "renut FSR 3.1 lumas of the last frames", m) ||
      !MakeLocked(s, c.tone[i], w, h, kLuma, "renut FSR 3.1 tone", m))
    return false;
  c.side_w[i] = w, c.side_h[i] = h;
  return true;
}

// The passes' textures at these sizes ('most': port 1345, the largest render size there will be; {0, 0}: this one). The history
// is over when the output's size changes, or the render size without 'most'; with it, the half the last frame wrote stays as it
// is (the passes read it by its place in the picture) and only the one this frame writes is of the new size.
bool TexturesLocked(VideoState &s, uint32_t lw, uint32_t lh, uint32_t hw, uint32_t hh, fsr3::Extent most) {
  Chain &c = g_chain;
  const bool output = c.hr_w != hw || c.hr_h != hh;
  const bool memory = most.width ? !c.most.width || lw > c.most.width || lh > c.most.height : c.most.width != 0;
  const bool size = c.single_w != lw || c.single_h != lh;
  if (output || memory || size) {
    static uint32_t told = 0;
    if (told < 16) {
      ++told;
      RGPU_INFO("[renut] FSR 3.1: {}x{} to {}x{}{}{}", lw, lh, hw, hh, most.width ? ", of dynamic resolution's range" : "",
                told == 16 ? " (its last line of this kind)" : "");
    }
  }
  if (output || memory || (size && !most.width))
    DropRenderSizeLocked();
  bool ok = true;
  if (output) {
    c.hr_w = c.hr_h = 0;
    for (uint32_t i = 0; i < 2 && ok; ++i) {
      Video::DropFramebufferLocked(c.accumulate_fb[i]);
      ok = MakeLocked(s, c.history[i], hw, hh, kHistory, "renut FSR 3.1 history") && MakeLocked(s, c.held[i], hw, hh, kHeld, "renut FSR 3.1 locks");
    }
  }
  const auto half = [](uint32_t n) { return (n + 1) / 2; };
  if (ok && most.width && !c.most.width) {
    const auto d = [](uint32_t w, uint32_t h, RenderFormat f) { return plume::RenderTextureDesc::ColorTarget(w, h, f); };
    const uint32_t w = most.width, h = most.height, w2 = half(w), h2 = half(h), w4 = half(w2), h4 = half(h2);
    for (uint32_t i = 0; i < 2 && ok; ++i)
      ok = c.side_memory[i].ReserveLocked(s, {d(w, h, kLuma), d(w, h, kAcc), d(w, h, kKept), d(w, h, kLuma)});
    ok = ok && c.single_memory.ReserveLocked(s, {d(w, h, kMvz), d(w, h, kYcc), d(w, h, kStates), d(w, h, kLock), d(w, h, kYcc), d(w, h, kYcc),
                                                 d(w, h, kInstable),
                                                 d(w2, h2, kGap), d(w2, h2, kChanged), d(w4, h4, kGap), d(half(w4), half(h4), kGap)});
    c.most = most;
  }
  if (ok && !c.moved) {
    c.moved_pixels = std::max(lw, most.width) * std::max(lh, most.height);
    c.moved = s.device->createBuffer(plume::RenderBufferDesc::DefaultBuffer(uint64_t(c.moved_pixels) * 4, plume::RenderBufferFlag::STORAGE));
    c.moved_address = c.moved ? c.moved->getDeviceAddress() : 0;
    c.moved_frame = {};
    ok = c.moved_address != 0;
  }
  if (ok && (c.single_w != lw || c.single_h != lh)) {
    fsr3::Arena *m = &c.single_memory;
    m->used = 0;
    c.overlaid = c.overlaid || m->memory;
    DropFramebuffersLocked();
    const uint32_t w2 = half(lw), h2 = half(lh), w4 = half(w2), h4 = half(h2);
    // (in the order of the memory's list)
    ok = MakeLocked(s, c.mvz, lw, lh, kMvz, "renut FSR 3.1 motion", m) && MakeLocked(s, c.ycc, lw, lh, kYcc, "renut FSR 3.1 colour", m) &&
         MakeLocked(s, c.state, lw, lh, kStates, "renut FSR 3.1 state", m) && MakeLocked(s, c.lock, lw, lh, kLock, "renut FSR 3.1 lock", m) &&
         MakeLocked(s, c.range[0], lw, lh, kYcc, "renut FSR 3.1 least colour", m) &&
         MakeLocked(s, c.range[1], lw, lh, kYcc, "renut FSR 3.1 greatest colour", m) &&
         MakeLocked(s, c.instability, lw, lh, kInstable, "renut FSR 3.1 instability", m) &&
         MakeLocked(s, c.gap, w2, h2, kGap, "renut FSR 3.1 gap", m) && MakeLocked(s, c.change, w2, h2, kChanged, "renut FSR 3.1 change", m) &&
         MakeLocked(s, c.gap4, w4, h4, kGap, "renut FSR 3.1 gap / 2", m) &&
         MakeLocked(s, c.gap8, half(w4), half(h4), kGap, "renut FSR 3.1 gap / 4", m);
    if (ok) {
      c.change_fb = Framebuffer(s, {&c.gap});
      c.mip_fb[0] = Framebuffer(s, {&c.gap4});
      c.mip_fb[1] = Framebuffer(s, {&c.gap8});
      c.change2_fb = Framebuffer(s, {&c.change});
      ok = c.change_fb && c.mip_fb[0] && c.mip_fb[1] && c.change2_fb;
      c.single_w = lw, c.single_h = lh;
    }
  }
  for (uint32_t i = 0; i < 2 && ok; ++i) {
    if (!c.accumulate_fb[i])
      c.accumulate_fb[i] = Framebuffer(s, {&c.history[i], &c.held[i]});
    ok = c.accumulate_fb[i] != nullptr;
    if (!ok || (i == c.side && c.history_ok))
      continue;  // (the last frame's: read only)
    ok = SideLocked(s, i, lw, lh);
    if (ok && !c.prepare_fb[i]) {
      c.prepare_fb[i] = Framebuffer(s, {&c.mvz, &c.ycc, &c.luma[i]});
      c.prepare_tone_fb[i] = Framebuffer(s, {&c.mvz, &c.ycc, &c.luma[i], &c.tone[i]});
      c.state_fb[i] = Framebuffer(s, {&c.state, &c.acc[i], &c.lock, &c.range[0], &c.range[1]});
      c.instability_fb[i] = Framebuffer(s, {&c.instability, &c.kept[i]});
    }
    ok = ok && c.prepare_fb[i] && c.prepare_tone_fb[i] && c.state_fb[i] && c.instability_fb[i];
  }
  if (!ok) {
    c.failed = true;
    return false;
  }
  c.hr_w = hw, c.hr_h = hh;
  return true;
}

bool PipelinesLocked(VideoState &s, RenderFormat target_format) {
  Chain &c = g_chain;
  const auto blob = [](const uint8_t *bytes, size_t size) { return HostShaderBlob{nullptr, 0, nullptr, 0, bytes, size}; };
#define RENUT_FSR3_SHADER(stem) CreateHostShader(s.device.get(), blob(g_##stem##_deko3d, sizeof(g_##stem##_deko3d)), #stem)
  if (!c.vs) {
    c.vs = RENUT_FSR3_SHADER(smaa_vs);
    c.ps[kPrepare] = RENUT_FSR3_SHADER(fsr3_prepare_ps);
    c.ps[kChange] = RENUT_FSR3_SHADER(fsr3_change_ps);
    c.ps[kMip] = RENUT_FSR3_SHADER(fsr3_mip_ps);
    c.ps[kChange2] = RENUT_FSR3_SHADER(fsr3_change2_ps);
    c.ps[kState] = RENUT_FSR3_SHADER(fsr3_state_ps);
    c.ps[kInstability] = RENUT_FSR3_SHADER(fsr3_instability_ps);
    c.ps[kAccumulate] = RENUT_FSR3_SHADER(fsr3_accumulate_ps);
    c.ps[kSharpen] = RENUT_FSR3_SHADER(fsr3_sharpen_ps);
    c.ps[kPrepareTone] = RENUT_FSR3_SHADER(fsr3_prepare_tone_ps);
    c.ps[kChangeHalf] = RENUT_FSR3_SHADER(fsr3_change_half_ps);
    c.ps[kStateHalf] = RENUT_FSR3_SHADER(fsr3_state_half_ps);
    c.ps[kSharpenHalf] = RENUT_FSR3_SHADER(fsr3_sharpen_half_ps);
  }
  if (!c.moved_pipelines[1]) {
    if (!s.stream_convert_layout)
      return !(c.failed = true);
    c.moved_cs[0] = RENUT_FSR3_SHADER(fsr3_moved_cs);
    c.moved_cs[1] = RENUT_FSR3_SHADER(fsr3_original_clear_buffer_cs);
    for (uint32_t i = 0; i < 2; ++i) {
      if (c.moved_cs[i])
        c.moved_pipelines[i] = s.device->createComputePipeline(
            plume::RenderComputePipelineDesc(s.stream_convert_layout.get(), c.moved_cs[i].get(), i ? 64 : 8, i ? 1 : 8, 1));
      if (!c.moved_pipelines[i])
        return !(c.failed = true);
      c.moved_pipelines[i]->setName("renut FSR 3.1 moved depths");
    }
  }
#undef RENUT_FSR3_SHADER
  const std::initializer_list<RenderFormat> formats[kPasses] = {
      {kMvz, kYcc, kLuma},
      {kGap},
      {kGap},
      {kChanged},
      {kStates, kAcc, kLock, kYcc, kYcc},
      {kInstable, kKept},
      {kHistory, kHeld},
      {target_format},
      {kMvz, kYcc, kLuma, kLuma},
      {kGap},
      {kStates, kAcc, kLock, kYcc, kYcc},
      {target_format}};
  if (c.target_format != target_format) {
    // (three formats at most: PlainColour)
    uint32_t i = 0;
    while (i < 3 && c.other_format[i] != target_format && c.other_formats[0][i])
      ++i;
    std::swap(c.pipelines[kSharpen], c.other_formats[0][i]);
    std::swap(c.pipelines[kSharpenHalf], c.other_formats[1][i]);
    c.other_format[i] = c.target_format;
    c.target_format = target_format;
  }
  for (uint32_t i = 0; i < kPasses; ++i) {
    if (c.pipelines[i])
      continue;
    if (!c.vs || !c.ps[i]) {
      c.failed = true;
      return false;
    }
    plume::RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = s.utility_layout.get();
    desc.vertexShader = c.vs.get();
    desc.pixelShader = c.ps[i].get();
    desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
    desc.cullMode = plume::RenderCullMode::NONE;
    for (RenderFormat f : formats[i]) {
      desc.renderTargetFormat[desc.renderTargetCount] = f;
      desc.renderTargetBlend[desc.renderTargetCount++] = plume::RenderBlendDesc::Copy();
    }
    desc.depthTargetFormat = RenderFormat::UNKNOWN;
    c.pipelines[i] = s.device->createGraphicsPipeline(desc);
    if (!c.pipelines[i]) {
      c.failed = true;
      return false;
    }
    c.pipelines[i]->setName("renut FSR 3.1");
  }
  return true;
}

// The transitions of one step, in one barrier.
// (Port 1864: the first frame has ten, and there was room for eight. One that is full is recorded and goes on empty.)
struct Transitions {
  plume::RenderTextureBarrier list[16];
  uint32_t count = 0;
  plume::RenderCommandList *cmd;
  explicit Transitions(plume::RenderCommandList *c) : cmd(c) {}
  void To(plume::RenderTexture *texture, RenderTextureLayout &layout, RenderTextureLayout to) {
    if (layout == to)
      return;
    if (count == std::size(list)) [[unlikely]]
      Record(cmd);
    list[count++] = plume::RenderTextureBarrier(texture, to);
    layout = to;
  }
  void Read(Image &i) { To(i.texture.get(), i.layout, RenderTextureLayout::SHADER_READ); }
  void Write(Image &i) { To(i.texture.get(), i.layout, RenderTextureLayout::COLOR_WRITE); }
  void Record(plume::RenderCommandList *cmd, plume::RenderBarrierStages stage = plume::RenderBarrierStage::GRAPHICS) {
    if (count)
      cmd->barriers(stage, nullptr, 0, list, count);
    count = 0;
  }
};

constexpr uint32_t kLinear = kLinearClampSamplerSlot << 20, kPoint = kPointClampSamplerSlot << 20,
                   kBorder = kLinearBorderSamplerSlot << 20;  // (0 outside the picture)

void DrawPassLocked(VideoState &s, Pass pass, const plume::RenderFramebuffer *fb, uint32_t w, uint32_t h,
                    std::initializer_list<uint32_t> textures) {
  static const uint32_t kLabels[kPasses] = {
      gpu_profile::Label("FSR 3.1 prepare"),  gpu_profile::Label("FSR 3.1 change"),      gpu_profile::Label("FSR 3.1 change, less"),
      gpu_profile::Label("FSR 3.1 change 2"), gpu_profile::Label("FSR 3.1 state"),       gpu_profile::Label("FSR 3.1 instability"),
      gpu_profile::Label("FSR 3.1 accumulate"), gpu_profile::Label("FSR 3.1 sharpen"),
      // (the same names: an A/B run shows both halves of a pass in one line)
      gpu_profile::Label("FSR 3.1 prepare"), gpu_profile::Label("FSR 3.1 change"), gpu_profile::Label("FSR 3.1 state"),
      gpu_profile::Label("FSR 3.1 sharpen")};
  gpu_profile::Mark(s, kLabels[pass]);
  gpu_profile::CountDraw(s, kLabels[pass]);
  plume::RenderCommandList *cmd = s.command_list;
  cmd->setFramebuffer(fb);
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(w), float(h)));
  cmd->setScissors(plume::RenderRect(0, 0, int32_t(w), int32_t(h)));
  cmd->setPipeline(g_chain.pipelines[pass].get());
  banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, textures.begin(), uint32_t(textures.size()));
  cmd->drawInstanced(3, 1, 0, 0);
}

// Pass 1's depths carried to where their surfaces were the frame before (fsr3_moved_cs; 'constants': its size and the frame's
// number), after the buffer is cleared when 'clear' is given. Each dispatch ends in a barrier for all that reads what it wrote.
void MovedLocked(VideoState &s, uint64_t constants, uint64_t clear, uint32_t w, uint32_t h) {
  static const uint32_t kLabel = gpu_profile::Label("FSR 3.1 moved depths");
  gpu_profile::Mark(s, kLabel);
  Chain &c = g_chain;
  plume::Deko3DRawBinds b;
  b.uboCount = b.ssboCount = 1;
  b.uboSize[0] = 32;
  b.ssboAddress[0] = c.moved_address;
  b.ssboSize[0] = c.moved_pixels * 4;
  if (clear) {
    b.uboAddress[0] = clear;
    banjo::renut_gpu::record::DispatchRaw(s.command_list, c.moved_pipelines[1].get(), b, (c.moved_pixels + 63) / 64, 1, 1);
  }
  b.uboAddress[0] = constants;
  b.textures[0] = (plume::Deko3DImageId(s.texture_set.get(), c.mvz.slot) & 0xFFFFFu) |
                  plume::Deko3DSamplerId(s.sampler_set.get(), kPointClampSamplerSlot) << 20;
  b.textureCount = 1;
  banjo::renut_gpu::record::DispatchRaw(s.command_list, c.moved_pipelines[0].get(), b, (w + 7) / 8, (h + 7) / 8, 1);
}

bool PlainColour(RenderFormat f) {
  return f == RenderFormat::R8G8B8A8_UNORM || f == RenderFormat::B8G8R8A8_UNORM || f == RenderFormat::R10G10B10A2_UNORM;
}

#endif

}  // namespace

bool Fsr3Chosen() {
#if defined(PLUME_DEKO3D)
  return banjo::renut_gpu::UpscaleFilter() == 7 && IsDeko3D() && !banjo::renut_gpu::PictureShrinksPlain();  // (port 1997)
#else
  return false;
#endif
}

bool g_fsr3_entered = false;

void Fsr3LeaveSlowLocked() {
  g_fsr3_entered = false;
#if defined(PLUME_DEKO3D)
  fsr3::SetLiveLocked(false);
  Chain &c = g_chain;
  DropRenderSizeLocked();
  for (uint32_t i = 0; i < 2; ++i) {
    Video::DropFramebufferLocked(c.accumulate_fb[i]);
    DropLocked(c.history[i]);
    DropLocked(c.held[i]);
  }
  c.hr_w = c.hr_h = 0;
  Video::DropFramebufferLocked(c.target_fb);
  c.target = nullptr;
  fsr3::OriginalDropLocked();
  fsr3::ObjectsDropLocked();
#endif
}

int Fsr3Fallback() { return std::clamp<int>(REXCVAR_GET(renut_fsr3_fallback), 0, 6); }

bool Fsr3UpscaleLocked(HostSurface *surface) {
#if defined(PLUME_DEKO3D)
  if (!Fsr3Chosen())
    return No("this back end has no passes for it");
  fsr3::SetLiveLocked(true);
  g_fsr3_entered = true;
  Chain &c = g_chain;
  if (c.failed)
    return No("its passes could not be made");
  if (!PlainColour(surface->format))
    return No("the picture is not in 8 or 10 bits a channel");
  const fsr3::Extent most = fsr3::MostSizeLocked(*surface);  // port 1345
  if (most.width && !REXCVAR_GET(renut_fsr3_dynamic))
    return No("dynamic resolution is on for this mode (banjo_renut_dynamic_resolution_*): it wants one size");
  VideoState &s = State();
  const uint32_t lw = surface->scale.Size(surface->width), lh = surface->scale.Size(surface->height);
  const RenderScale ui_scale = UiScale();
  const uint32_t hw = ui_scale.Size(surface->width), hh = ui_scale.Size(surface->height);
  if (lw < 64 || lh < 64 || hw < lw || hh < lh || hw > lw * 3)
    return No("the picture is made smaller, or more than three times as wide");
  const bool native = surface->scale == ui_scale;  // (the scene at the display's size: anti-aliasing alone, back into it)
  const fsr3::Scene scene = fsr3::TakeSceneLocked(surface, lw, lh, hw, hh, most.width != 0);
  if (scene.other)
    return false;  // (the frame's main scene has the upscaler: counted in the 10 s line)
  if (scene.why)
    return No(scene.why);
  HostSurface *ui = native ? surface : UiSurfaceLocked(surface);
  if (!ui || ui->scale.Size(ui->width) != hw || ui->scale.Size(ui->height) != hh)
    return No("the display's target could not be made");
  if (!scene.taken && scene.depth->restore_held)  // (port 1262: what it is to hold is put there at its first use)
    DepthRestoreHeldEndLocked(scene.depth, false);
  const uint32_t color_slot = SurfaceSampleSlotLocked(surface);
  const uint32_t depth_slot = scene.taken ? DepthImageViewSlotLocked(scene.taken->texture.get(), scene.taken->format, scene.taken->views, {})
                                          : SurfaceSampleSlotLocked(scene.depth);
  if (color_slot == kInvalidDescriptor || depth_slot == kInvalidDescriptor)
    return No("a target cannot be read");
  if (scene.fresh)
    c.history_ok = false;  // (a cut)
  if (!PipelinesLocked(s, ui->format) || !TexturesLocked(s, lw, lh, hw, hh, most))
    return No("its passes could not be made");
  if (!native)  // (a texture that shares the scene's own image was settled by draw.cpp before this)
    HandOverBeforeWholeWriteLocked(ui);
  if (c.target != ui || c.target_generation != ui->generation || !c.target_fb) {
    const plume::RenderTexture *colors[1] = {ui->texture.get()};
    Video::DropFramebufferLocked(c.target_fb);
    c.target_fb = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
    c.target = ui;
    c.target_generation = ui->generation;
    if (!c.target_fb)
      return No("the display's target could not be bound");
  }

  Fsr3Constants k{};
  const float lwf = float(lw), lhf = float(lh), hwf = float(hw), hhf = float(hh);
  const bool fresh = !c.history_ok;
  const auto put = [](float (&to)[4], float x, float y, float z, float w) { to[0] = x, to[1] = y, to[2] = z, to[3] = w; };
  put(k.lr, lwf, lhf, 1.0f / lwf, 1.0f / lhf);
  put(k.hr, hwf, hhf, 1.0f / hwf, 1.0f / hhf);
  put(k.jit, scene.jitter[0], scene.jitter[1], scene.jitter_before[0], scene.jitter_before[1]);
  const uint32_t objects_slot = fsr3::ObjectMotionSlotLocked(scene.depth, scene.serial);  // port 1344
  put(k.dep, scene.terms.x, scene.terms.y, scene.terms.z, objects_slot != kInvalidDescriptor ? 1.0f : 0.0f);
  // (z: where this frame's rounding of the history begins; its 10 bits are right on average over the frames)
  c.rounding += 0.61803398875f;
  c.rounding -= std::floor(c.rounding);
  put(k.k0, fresh ? 1.0f : 0.0f, 0.1f / float(scene.phases), c.rounding, 0.0f);  // (w: the frame's number, below)
  const double stops = REXCVAR_GET(renut_fsr3_sharpness);
  const uint32_t w2 = (lw + 1) / 2, h2 = (lh + 1) / 2, w4 = (w2 + 1) / 2, h4 = (h2 + 1) / 2, w8 = (w4 + 1) / 2, h8 = (h4 + 1) / 2;
  put(k.k1, 1.0f / float(w8), fsr3::SharpenWeight(stops, fsr3::kMovingShare), 1.0f / float(h8),
      1.37e-5f * 0.5f * std::sqrt(lwf * lwf + lhf * lhf));
  put(k.k2, 1.0f / float(w2), 1.0f / float(h2), 1.0f / float(w4), 1.0f / float(h4));
  std::memcpy(k.cam, scene.rows, sizeof(k.cam));
  // (what the accumulation would work out anew in every pixel)
  put(k.acc0, scene.jitter[0] - 0.5f, scene.jitter[1] - 0.5f, -0.5f * lwf / hwf, -0.5f * lhf / hhf);
  put(k.acc1, scene.jitter[0] / lwf, scene.jitter[1] / lhf, std::min(hwf / lwf, 1.99f) - 1.0f, 0.0f);
  put(k.acc2, lwf / hwf, lhf / hhf, 0.0f, 0.0f);

  static const uint32_t kLabel = gpu_profile::Label("FSR 3.1 (targets to textures)");
  gpu_profile::Mark(s, kLabel);
  plume::RenderCommandList *cmd = s.command_list;
  Transitions t(cmd);
  t.To(surface->texture.get(), surface->layout, RenderTextureLayout::SHADER_READ);
  if (scene.taken)
    t.To(scene.taken->texture.get(), scene.taken->layout, RenderTextureLayout::SHADER_READ);
  else
    t.To(scene.depth->texture.get(), scene.depth->layout, RenderTextureLayout::SHADER_READ);

  const int recorded = fsr3::RecordChainLocked();  // port 1346: the recorder's say, while it runs
  const bool original = recorded >= 0 ? recorded == 1 : REXCVAR_GET(renut_fsr3_original) != (banjo::renut_gpu::g_ab_off_plain == 666);
  if (original) {
    // (our chain's history ends here; it starts anew when it is back)
    c.history_ok = false;
    t.Record(cmd);
    fsr3::OriginalFrame f;
    f.color_slot = color_slot;
    f.depth_slot = depth_slot;
    f.objects_slot = objects_slot;
    f.width = lw, f.height = lh, f.out_width = hw, f.out_height = hh;
    f.scene = &scene;
    f.sharpness = fsr3::SharpenWeight(stops, 1.0f, 1.2f);  // (the peers' setting is 1.19)
    f.target = ui;
    if (!fsr3::OriginalLocked(f))
      return No("the original's passes could not be made");
  } else {
    fsr3::OriginalLeftLocked();
    const uint32_t r = c.side, w = 1 - r;
    // Ports 1989-1991: which passes work in 16-bit numbers. (1990 needs what it reads of the frame before: where that frame was
    // made without, this one's change comes from the lumas once more.)
    const int ab = banjo::renut_gpu::g_ab_off_plain;
    const bool sharpen_half = REXCVAR_GET(renut_fsr3_sharpen_half) && ab != 1330 && ab != 1333;
    const bool state_half = REXCVAR_GET(renut_fsr3_state_half) && ab != 1332 && ab != 1333;
    const bool tone = REXCVAR_GET(renut_fsr3_change_half) && ab != 1331 && ab != 1333;
    const bool change_half = c.tones.Frame(w, tone, fresh);
    const bool clear = c.moved_frame.Next();  // (the buffer is new, or half an hour old)
    k.k0[3] = float(c.moved_frame.number);
    const uint32_t moved_size[8] = {lw, lh, c.moved_frame.number, 0}, cleared[8] = {~0u, 0, 0, 0, c.moved_pixels};
    const uint64_t moved_constants = fsr3::ConstantsLocked(moved_size, sizeof(moved_size)),
                   clear_constants = clear ? fsr3::ConstantsLocked(cleared, sizeof(cleared)) : 0;
    if (!moved_constants || (clear && !clear_constants)) {
      c.moved_frame = {};  // (cleared the next time)
      c.history_ok = false;
      t.Record(cmd);
      return No("no memory for its constants");
    }
    if (c.overlaid) {
      t.Record(cmd);
      banjo::renut_gpu::record::AliasBarrier(cmd);
      c.overlaid = false;
    }
    cmd->setGraphicsPipelineLayout(s.utility_layout.get());
    cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
    cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
    // (In the first frame at this size or after a cut the passes read the other halves too, and take nothing from them: k0.x.)
    for (Image *i : {&c.luma[r], &c.acc[r], &c.kept[r], &c.history[r], &c.held[r]})
      t.Read(*i);
    if (change_half)
      t.Read(c.tone[r]);
    t.Write(c.mvz), t.Write(c.ycc), t.Write(c.luma[w]);
    if (tone)
      t.Write(c.tone[w]);
    t.Record(cmd);
    // (no draw moved by itself: dep.w is 0, and the third texture any)
    const uint32_t objects = (objects_slot != kInvalidDescriptor ? objects_slot : color_slot) | kPoint;
    cmd->setGraphicsPushConstants(0, &k, 0, sizeof(k));
    if (tone)
      DrawPassLocked(s, kPrepareTone, c.prepare_tone_fb[w].get(), lw, lh, {depth_slot | kPoint, color_slot | kPoint, objects});
    else
      DrawPassLocked(s, kPrepare, c.prepare_fb[w].get(), lw, lh, {depth_slot | kPoint, color_slot | kPoint, objects});
    t.Read(c.mvz), t.Read(c.ycc), t.Read(c.luma[w]);
    if (tone)
      t.Read(c.tone[w]);
    t.Record(cmd, plume::RenderBarrierStage::COMPUTE);
    MovedLocked(s, moved_constants, clear_constants, lw, lh);
    t.Write(c.gap);
    t.Record(cmd);
    if (change_half)
      DrawPassLocked(s, kChangeHalf, c.change_fb.get(), w2, h2, {c.tone[w].slot | kLinear, c.tone[r].slot | kLinear, c.mvz.slot | kPoint});
    else
      DrawPassLocked(s, kChange, c.change_fb.get(), w2, h2, {c.luma[w].slot | kLinear, c.luma[r].slot | kLinear, c.mvz.slot | kPoint});
    t.Read(c.gap), t.Write(c.gap4);
    t.Record(cmd);
    DrawPassLocked(s, kMip, c.mip_fb[0].get(), w4, h4, {c.gap.slot | kLinear});
    t.Read(c.gap4), t.Write(c.gap8);
    t.Record(cmd);
    DrawPassLocked(s, kMip, c.mip_fb[1].get(), w8, h8, {c.gap4.slot | kLinear});
    t.Read(c.gap8), t.Write(c.change);
    t.Record(cmd);
    DrawPassLocked(s, kChange2, c.change2_fb.get(), w2, h2, {c.gap.slot | kLinear, c.gap4.slot | kLinear, c.gap8.slot | kLinear, c.mvz.slot | kPoint});
    t.Read(c.change), t.Write(c.state), t.Write(c.acc[w]), t.Write(c.lock), t.Write(c.range[0]), t.Write(c.range[1]);
    t.Record(cmd);
    constexpr uint32_t kMovedSlot = 12;  // (the shader's binding; no other shader has it)
    banjo::renut_gpu::record::BindStorage(cmd, kMovedSlot, c.moved_address, c.moved_pixels * 4);
    DrawPassLocked(s, state_half ? kStateHalf : kState, c.state_fb[w].get(), lw, lh,
                   {c.mvz.slot | kPoint, c.luma[w].slot | kLinear, c.change.slot | kLinear, c.acc[r].slot | kLinear, c.ycc.slot | kLinear});
    t.Read(c.state), t.Read(c.acc[w]), t.Read(c.lock), t.Read(c.range[0]), t.Read(c.range[1]), t.Write(c.instability), t.Write(c.kept[w]);
    t.Record(cmd);
    DrawPassLocked(s, kInstability, c.instability_fb[w].get(), lw, lh,
                   {c.mvz.slot | kPoint, c.state.slot | kLinear, c.luma[w].slot | kLinear, c.kept[r].slot | kLinear});
    t.Read(c.instability), t.Read(c.kept[w]), t.Write(c.history[w]), t.Write(c.held[w]);
    t.Record(cmd);
    DrawPassLocked(s, kAccumulate, c.accumulate_fb[w].get(), hw, hh,
                   {c.ycc.slot | kLinear, c.history[r].slot | kLinear, c.mvz.slot | kPoint, c.state.slot | kLinear, c.instability.slot | kLinear,
                    c.lock.slot | kPoint, c.held[r].slot | kLinear, c.change.slot | kLinear, c.range[0].slot | kPoint, c.range[1].slot | kPoint});
    t.Read(c.history[w]);
    t.To(ui->texture.get(), ui->layout, RenderTextureLayout::COLOR_WRITE);
    t.Record(cmd);
    if (sharpen_half)
      DrawPassLocked(s, kSharpenHalf, c.target_fb.get(), hw, hh, {c.history[w].slot | kBorder});
    else
      DrawPassLocked(s, kSharpen, c.target_fb.get(), hw, hh, {c.history[w].slot | kPoint});
    c.side = w;
    c.history_ok = true;
  }
  if (recorded >= 0) [[unlikely]] {
    fsr3::RecordFrameLocked({{ui->texture.get(), &ui->layout, ui->format, hw, hh},
                             {surface->texture.get(), &surface->layout, surface->format, lw, lh},
                             {original ? nullptr : c.mvz.texture.get(), original ? nullptr : &c.mvz.layout, kMvz, lw, lh}},
                            &k, sizeof(k), scene, original);
  }
  fsr3::RanLocked();
  if (TellState(nullptr))
    RGPU_INFO("[renut] FSR 3.1 runs");

  // As UiScaleAfterCompositeLocked's end: the UI target is written whole now, and the frame goes on there.
  ++ui->writes;
  ui->write_seq = ++g_surface_write_seq;
  g_blur_color_write_last = ui->write_seq;
  ui->blur_inherit_checked = g_blur_color_write_last;
  if (!native)
    RedirectToUiSurfaceLocked();
  banjo::renut_gpu::CountUiUpscale(!native);
  return true;
#else
  (void)surface;
  return No("this back end has no passes for it");
#endif
}

}  // namespace renut::gpu

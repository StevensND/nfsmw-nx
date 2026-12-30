// Port 2060 (CMAA2, 2026-12-28): Conservative Morphological Anti-Aliasing 2, by Filip Strugar, Intel (github.com/GameTechDev/CMAA2, Apache 2.0:
// THIRD_PARTY_NOTICES.md), in a form of its own for the Tegra X1. The same edges, the same shapes and the same blends as Intel's four compute passes (its "high"
// quality), told apart by nothing but rounding: tools/tests/cmaa2_test.py. What is different is how they are come by:
//   1. "CMAA2 edges": a pixel for each block of 4 x 4 of the picture, with its 32 edges as bits. (Intel's: 2 x 2 pixels a turn, 4 bits a pixel, a list of the
//      pixels with a corner of edges.) 27 gathers for sixteen pixels, and most blocks have no step in them and are done after that.
//   2. "CMAA2 shapes": a pixel for each cell of 4 x 4, half a block off, so that one gather has all the edges that the shapes in it ask for: the corners and
//      the four Zs are found sixteen pixels at a time, by shifts. Cells with corners, and Zs with the length of their arms (counted a block a step), go into a
//      buffer behind the numbers of the two draws that follow.
//   3. "CMAA2 blend": what was found is drawn as small rectangles and added up in a target of its own: colour times weight, and the weight. (Intel's: a linked
//      list of blended colours for each 2 x 2 pixels, with atomics.) The hardware's blending does what the lists were for.
//   4. "CMAA2 apply": the same rectangles once more: the sum over its weight, into the picture. Pixels that got nothing are neither read again nor written.
// Port 2065 does 1 and 2 by compute passes and draws each pixel with a corner of edges as a point: the same bits. The pixel
// passes are what is left where the others cannot be made, or with renut_cmaa2_compute off.
// What the edges cost is their reads (C216 on the Switch, ms: the pass 0.89, its reads alone 1.47, its arithmetic alone 0.13, one read a block 0.09; a second run of
// it as much as the first, an uncompressed picture no less): threads side by side read four pixels apart. With fewer registers, so more threads at a
// time, it took 1.48 (port 2066, gone). Port 2068 reads each pixel once, 2 x 2 of them by threads side by side, for a group: 0.69. All of CMAA2: +1.42 ms (SMAA 1.31).
// The colours are blended as they are stored, as SMAA here does it, not in linear light as Intel's: the one difference that can be seen (4 % of a
// frame's pixels by more than 1 level of 255). Neither is nearer the truth: against a picture with 64 samples a pixel averaged as stored this one is (33.45 dB
// for 33.09), against one averaged in linear light Intel's is (32.70 for 32.47). It needs no conversions.

#include "renut_engine/gpu/render/cmaa2.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <utility>

#include <rex/cvar.h>
#include <rex/filesystem.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_record.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/cmaa2_rules.h"
#include "renut_engine/gpu/render/compare_tga.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/textures.h"

#if defined(PLUME_DEKO3D)
#include "host_shaders/cmaa2_apply_ps.deko3d.h"
#include "host_shaders/cmaa2_blocks_vs.deko3d.h"
#include "host_shaders/cmaa2_colours_cs.deko3d.h"
#include "host_shaders/cmaa2_corner_ps.deko3d.h"
#include "host_shaders/cmaa2_corner_vs.deko3d.h"
#include "host_shaders/cmaa2_edges_cs.deko3d.h"
#include "host_shaders/cmaa2_edges_no_blue_ps.deko3d.h"
#include "host_shaders/cmaa2_edges_ps.deko3d.h"
#include "host_shaders/cmaa2_edges_shared_cs.deko3d.h"
#include "host_shaders/cmaa2_line_ps.deko3d.h"
#include "host_shaders/cmaa2_lines_vs.deko3d.h"
#include "host_shaders/cmaa2_ready_ps.deko3d.h"
#include "host_shaders/cmaa2_ready_vs.deko3d.h"
#include "host_shaders/cmaa2_shapes_cs.deko3d.h"
#include "host_shaders/cmaa2_shapes_ps.deko3d.h"
#include "host_shaders/cmaa2_simple_ps.deko3d.h"
#include "host_shaders/cmaa2_whole_vs.deko3d.h"
#include "host_shaders/cmaa2_zs_cs.deko3d.h"

REXCVAR_DEFINE_BOOL(renut_cmaa2, true, "Renut",
                    "Port 2060: CMAA2 may be chosen as the anti-aliasing (renut_aa_handheld / _docked = \"CMAA2\"; it is no default). Off: SMAA stands in for "
                    "it, and its shaders are never made. Only the Switch's renderer has it");
REXCVAR_DEFINE_BOOL(renut_cmaa2_edges_without_blue, false, "Renut",
                    "Port 2063: CMAA2 finds its edges by red and green alone: a third fewer reads in that pass. Not the same picture: other edges are "
                    "smoothed here and there (0.2 to 0.6 % of Katamari's pixels differ by more than 4 levels of 255). Off: Intel's brightness, red, green and blue");
REXCVAR_DEFINE_BOOL(renut_cmaa2_compute, true, "Renut",
                    "Port 2065: CMAA2 finds its edges and shapes by compute passes, and draws the pixels at corners of edges as points. Off: by pixel passes, and "
                    "as rectangles, as in port 2060. The same bits either way");
REXCVAR_DEFINE_BOOL(renut_cmaa2_edges_shared, true, "Renut",
                    "Port 2068: CMAA2's compute pass of the edges reads each pixel once for a group of 32 blocks, whose threads share it. The same bits either way");
REXCVAR_DEFINE_BOOL(renut_cmaa2_corner_colours, true, "Renut",
                    "Port 2067: CMAA2 works out what the pixels at corners of edges take of their neighbours in a compute pass, and draws them once, not twice. "
                    "Where a line of an edge goes over such a pixel the sum is rounded once less (one level of 255 at most)");
#endif

namespace renut::gpu {

bool g_cmaa2_entered = false;

#if defined(PLUME_DEKO3D)
namespace {

using plume::RenderFormat;
using plume::RenderTextureLayout;

constexpr RenderFormat kEdges = RenderFormat::R32_UINT, kSum = RenderFormat::R16G16B16A16_FLOAT;
constexpr uint32_t kFormats = 3;
constexpr uint32_t kFoundSlot = 12;  // (of the storage buffers: the passes bind what they read)
constexpr uint8_t kColour = uint8_t(plume::RenderColorWriteEnable::RED) | uint8_t(plume::RenderColorWriteEnable::GREEN) |
                            uint8_t(plume::RenderColorWriteEnable::BLUE);  // (the target's alpha stays the game's)
constexpr uint8_t kAll = uint8_t(plume::RenderColorWriteEnable::ALL);

struct Picture {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  uint32_t slot = kInvalidDescriptor, store_slot = kInvalidDescriptor, stored = ~0u;  // (stored: its image id for a compute pass to write)
  RenderTextureLayout layout = RenderTextureLayout::UNKNOWN;
};
struct Cmaa2 {
  bool failed = false;
  uint64_t retry_frame = 0, last_frame = UINT64_MAX;
  std::unique_ptr<plume::RenderShader> whole_vs, edges_ps[2], shapes_ps, blocks_vs, simple_ps, lines_vs, line_ps, apply_ps;
  // Port 2065: the compute passes (the edges, the shapes, the Zs) and the corners as points.
  bool no_compute = false;
  std::unique_ptr<plume::RenderShader> compute_cs[3], corner_vs, corner_ps;
  std::unique_ptr<plume::RenderPipeline> compute_pass[3], corner_pass, corner_apply[kFormats];
  // Port 2067: the corners' colours, and their only draw.
  bool no_ready = false;
  std::unique_ptr<plume::RenderShader> colours_cs, ready_vs, ready_ps;
  std::unique_ptr<plume::RenderPipeline> colours_pass, ready_apply[kFormats];
  // Port 2068: the edges with each pixel read once.
  bool no_shared = false;
  std::unique_ptr<plume::RenderShader> shared_cs;
  std::unique_ptr<plume::RenderPipeline> shared_pass;
  std::unique_ptr<plume::RenderPipeline> edges_pass[2], shapes_pass, simple_pass, line_pass, apply_pass[kFormats][2];  // (edges: 1 without blue; apply: the cells, the lines)
  cmaa2::Room room;    // what these are made for (port 2061)
  cmaa2::Sizes sizes;  // the picture's, the last time
  Picture edges, sum;
  bool edges_empty = false;  // all blocks beside the picture's are 0: no pass draws there, so once for a size
  std::unique_ptr<plume::RenderBuffer> found;
  uint64_t found_address = 0;
  // The game's target, for the last four of them (as SMAA's: renut_smaa_target_framebuffers).
  struct Target {
    const HostSurface *surface = nullptr;
    uint64_t generation = 0, used = 0;
    std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  } targets[4];
  uint64_t target_uses = 0;
} g_cmaa2;

int FormatIndex(RenderFormat f) {
  return f == RenderFormat::R8G8B8A8_UNORM ? 0 : f == RenderFormat::B8G8R8A8_UNORM ? 1 : f == RenderFormat::R16G16B16A16_FLOAT ? 2 : -1;
}

void DropLocked(Picture &p) {
  Video::DropFramebufferLocked(p.framebuffer);
  if (p.slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(p.slot);
  if (p.store_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(p.store_slot);
  p.slot = p.store_slot = kInvalidDescriptor, p.stored = ~0u;
  if (p.view)
    Video::RetireLocked(std::move(p.view));
  if (p.texture)
    Video::RetireLocked(std::move(p.texture));
  p.layout = RenderTextureLayout::UNKNOWN;
}

void DropAllLocked() {
  Cmaa2 &m = g_cmaa2;
  DropLocked(m.edges);
  DropLocked(m.sum);
  if (m.found)
    Video::RetireLocked(std::move(m.found));
  m.found_address = 0;
  m.sizes = {}, m.room = {};
  for (Cmaa2::Target &t : m.targets) {
    Video::DropFramebufferLocked(t.framebuffer);
    t.surface = nullptr;
  }
}

bool PictureLocked(VideoState &s, Picture &p, uint32_t w, uint32_t h, RenderFormat format, const char *name, bool store = false) {
  // (one that a compute pass writes too is not compressed: a store writes plain words)
  p.texture = s.device->createTexture(plume::RenderTextureDesc::ColorTarget(
      w, h, format, plume::RenderMultisampling(), nullptr,
      store ? plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::NO_COMPRESSION : plume::RenderTextureFlags(plume::RenderTextureFlag::NONE)));
  if (!p.texture)
    return false;
  p.texture->setName(name);
  p.view = p.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(format));
  p.slot = p.view ? Video::AllocateTextureSlotLocked() : kInvalidDescriptor;
  if (p.slot == kInvalidDescriptor)
    return false;
  Video::SetTextureSlotLocked(p.slot, p.texture.get(), p.view.get());
  if (store) {
    p.store_slot = Video::AllocateTextureSlotLocked();
    if (p.store_slot != kInvalidDescriptor)
      p.stored = plume::Deko3DWriteStorageDescriptor(s.texture_set.get(), p.store_slot, p.texture.get(), p.view.get());
    if (p.stored == ~0u)
      return false;
  }
  const plume::RenderTexture *colors[1] = {p.texture.get()};
  p.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
  return p.framebuffer != nullptr;
}

std::unique_ptr<plume::RenderPipeline> PipelineLocked(VideoState &s, const plume::RenderShader *vs, const plume::RenderShader *ps, RenderFormat format,
                                                      uint8_t mask, bool add, const char *name, bool points = false) {
  if (!vs || !ps)
    return nullptr;
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = vs;
  desc.pixelShader = ps;
  desc.primitiveTopology = points ? plume::RenderPrimitiveTopology::POINT_LIST : plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.renderTargetCount = 1;
  desc.renderTargetFormat[0] = format;
  desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
  if (add) {
    desc.renderTargetBlend[0].blendEnabled = true;
    desc.renderTargetBlend[0].dstBlend = plume::RenderBlend::ONE;
    desc.renderTargetBlend[0].dstBlendAlpha = plume::RenderBlend::ONE;
  }
  desc.renderTargetBlend[0].renderTargetWriteMask = mask;
  desc.depthTargetFormat = RenderFormat::UNKNOWN;
  auto pipeline = s.device->createGraphicsPipeline(desc);
  if (!pipeline || !plume::Deko3DPipelineValid(pipeline.get()))  // (one whose shaders did not load is made all the same, and its draws are left out)
    return nullptr;
  pipeline->setName(name);
  return pipeline;
}

bool Fail(const char *what) {
  g_cmaa2.failed = true;
  RGPU_WARN("[renut] CMAA2 does not run: {} could not be made. SMAA instead", what);
  return false;
}

// 'points': the corners and the passes before them are port 2065's (ComputePassesLocked); else the pixel passes of ports 2060 and 2063.
bool PassesLocked(VideoState &s, RenderFormat target, bool points, bool no_blue) {
  Cmaa2 &m = g_cmaa2;
  const auto shader = [&s](std::unique_ptr<plume::RenderShader> &to, const uint8_t *bytes, size_t size, const char *name) {
    if (!to)
      to = CreateHostShader(s.device.get(), HostShaderBlob{nullptr, 0, nullptr, 0, bytes, size}, name);
  };
  if (!m.line_pass) {
    shader(m.lines_vs, g_cmaa2_lines_vs_deko3d, sizeof(g_cmaa2_lines_vs_deko3d), "cmaa2_lines_vs");
    shader(m.line_ps, g_cmaa2_line_ps_deko3d, sizeof(g_cmaa2_line_ps_deko3d), "cmaa2_line_ps");
    shader(m.apply_ps, g_cmaa2_apply_ps_deko3d, sizeof(g_cmaa2_apply_ps_deko3d), "cmaa2_apply_ps");
    m.line_pass = PipelineLocked(s, m.lines_vs.get(), m.line_ps.get(), kSum, kAll, true, "renut CMAA2 lines");
    if (!m.line_pass)
      return Fail("the pass of its lines");
  }
  auto &apply = m.apply_pass[FormatIndex(target)];
  if (!apply[1]) {
    apply[1] = PipelineLocked(s, m.lines_vs.get(), m.apply_ps.get(), target, kColour, false, "renut CMAA2 apply lines");
    if (!apply[1])
      return Fail("its last pass");
  }
  if (points)
    return true;
  if (auto &edges = m.edges_pass[no_blue]; !edges) {
    shader(m.whole_vs, g_cmaa2_whole_vs_deko3d, sizeof(g_cmaa2_whole_vs_deko3d), "cmaa2_whole_vs");
    if (no_blue)
      shader(m.edges_ps[1], g_cmaa2_edges_no_blue_ps_deko3d, sizeof(g_cmaa2_edges_no_blue_ps_deko3d), "cmaa2_edges_no_blue_ps");
    else
      shader(m.edges_ps[0], g_cmaa2_edges_ps_deko3d, sizeof(g_cmaa2_edges_ps_deko3d), "cmaa2_edges_ps");
    shader(m.shapes_ps, g_cmaa2_shapes_ps_deko3d, sizeof(g_cmaa2_shapes_ps_deko3d), "cmaa2_shapes_ps");
    shader(m.blocks_vs, g_cmaa2_blocks_vs_deko3d, sizeof(g_cmaa2_blocks_vs_deko3d), "cmaa2_blocks_vs");
    shader(m.simple_ps, g_cmaa2_simple_ps_deko3d, sizeof(g_cmaa2_simple_ps_deko3d), "cmaa2_simple_ps");
    // (the shapes' pass is drawn while the sum's target is bound, and writes nothing into it: no change of targets)
    if (!m.shapes_pass)
      m.shapes_pass = PipelineLocked(s, m.whole_vs.get(), m.shapes_ps.get(), kSum, 0, false, "renut CMAA2 shapes");
    if (!m.simple_pass)
      m.simple_pass = PipelineLocked(s, m.blocks_vs.get(), m.simple_ps.get(), kSum, kAll, true, "renut CMAA2 corners");
    if (!m.shapes_pass || !m.simple_pass)
      return Fail("its shaders or passes");
    edges = PipelineLocked(s, m.whole_vs.get(), m.edges_ps[no_blue].get(), kEdges, kAll, false, "renut CMAA2 edges");
    if (!edges)
      return Fail("the pass of its edges");
  }
  if (!apply[0])
    apply[0] = PipelineLocked(s, m.blocks_vs.get(), m.apply_ps.get(), target, kColour, false, "renut CMAA2 apply corners");
  return apply[0] || Fail("its last pass");
}

// Port 2065. False: by the pixel passes.
bool ComputePassesLocked(VideoState &s, RenderFormat target) {
  Cmaa2 &m = g_cmaa2;
  if (m.no_compute)
    return false;
  const auto cannot = [&m](const char *what) {
    m.no_compute = true;
    RGPU_WARN("[renut] CMAA2 runs without its compute passes: {} could not be made", what);
    return false;
  };
  const auto shader = [&s](const uint8_t *bytes, size_t size, const char *name) { return CreateHostShader(s.device.get(), HostShaderBlob{nullptr, 0, nullptr, 0, bytes, size}, name); };
  if (!m.compute_pass[2]) {
    if (!s.stream_convert_layout)
      return cannot("the layout");
    m.compute_cs[0] = shader(g_cmaa2_edges_cs_deko3d, sizeof(g_cmaa2_edges_cs_deko3d), "cmaa2_edges_cs");
    m.compute_cs[1] = shader(g_cmaa2_shapes_cs_deko3d, sizeof(g_cmaa2_shapes_cs_deko3d), "cmaa2_shapes_cs");
    m.compute_cs[2] = shader(g_cmaa2_zs_cs_deko3d, sizeof(g_cmaa2_zs_cs_deko3d), "cmaa2_zs_cs");
    static constexpr const char *kNames[3] = {"renut CMAA2 edges, compute", "renut CMAA2 shapes, compute", "renut CMAA2 Zs, compute"};
    for (uint32_t i = 0; i < 3; ++i) {
      if (m.compute_cs[i])
        m.compute_pass[i] = s.device->createComputePipeline(
            plume::RenderComputePipelineDesc(s.stream_convert_layout.get(), m.compute_cs[i].get(), i == 2 ? 64 : 8, i == 2 ? 1 : 4, 1));
      if (!m.compute_pass[i] || !plume::Deko3DPipelineValid(m.compute_pass[i].get())) {
        m.compute_pass[2].reset();
        return cannot(kNames[i]);
      }
      m.compute_pass[i]->setName(kNames[i]);
    }
  }
  if (!m.corner_pass) {
    m.corner_vs = shader(g_cmaa2_corner_vs_deko3d, sizeof(g_cmaa2_corner_vs_deko3d), "cmaa2_corner_vs");
    m.corner_ps = shader(g_cmaa2_corner_ps_deko3d, sizeof(g_cmaa2_corner_ps_deko3d), "cmaa2_corner_ps");
    m.corner_pass = PipelineLocked(s, m.corner_vs.get(), m.corner_ps.get(), kSum, kAll, true, "renut CMAA2 corners, points", true);
    if (!m.corner_pass)
      return cannot("the pass of the corners");
  }
  auto &apply = m.corner_apply[FormatIndex(target)];
  if (!apply)
    apply = PipelineLocked(s, m.corner_vs.get(), m.apply_ps.get(), target, kColour, false, "renut CMAA2 apply corners, points", true);
  return apply || cannot("the corners' last pass");
}

// Port 2067. False: the corners are drawn into the sum (port 2065).
bool ReadyLocked(VideoState &s, RenderFormat target) {
  Cmaa2 &m = g_cmaa2;
  if (m.no_ready)
    return false;
  const auto shader = [&s](const uint8_t *bytes, size_t size, const char *name) {
    return CreateHostShader(s.device.get(), HostShaderBlob{nullptr, 0, nullptr, 0, bytes, size}, name);
  };
  if (!m.colours_pass) {
    m.colours_cs = shader(g_cmaa2_colours_cs_deko3d, sizeof(g_cmaa2_colours_cs_deko3d), "cmaa2_colours_cs");
    m.ready_vs = shader(g_cmaa2_ready_vs_deko3d, sizeof(g_cmaa2_ready_vs_deko3d), "cmaa2_ready_vs");
    m.ready_ps = shader(g_cmaa2_ready_ps_deko3d, sizeof(g_cmaa2_ready_ps_deko3d), "cmaa2_ready_ps");
    if (m.colours_cs)
      m.colours_pass = s.device->createComputePipeline(plume::RenderComputePipelineDesc(s.stream_convert_layout.get(), m.colours_cs.get(), 64, 1, 1));
  }
  auto &apply = m.ready_apply[FormatIndex(target)];
  if (!apply && m.colours_pass && plume::Deko3DPipelineValid(m.colours_pass.get()))
    apply = PipelineLocked(s, m.ready_vs.get(), m.ready_ps.get(), target, kColour, false, "renut CMAA2 corners, their only draw", true);
  if (!apply) {
    m.no_ready = true;
    RGPU_WARN("[renut] CMAA2 draws its corners twice: the pass of their colours or their draw could not be made");
  }
  return !m.no_ready;
}

// Port 2068. The first form (compute_pass[0]) where it cannot be made.
const plume::RenderPipeline *EdgesLocked(VideoState &s) {
  Cmaa2 &m = g_cmaa2;
  if (!REXCVAR_GET(renut_cmaa2_edges_shared) || banjo::renut_gpu::g_ab_off_plain == 1365 || m.no_shared)
    return m.compute_pass[0].get();
  if (!m.shared_pass) {
    m.shared_cs = CreateHostShader(s.device.get(), HostShaderBlob{nullptr, 0, nullptr, 0, g_cmaa2_edges_shared_cs_deko3d, sizeof(g_cmaa2_edges_shared_cs_deko3d)}, "cmaa2_edges_shared_cs");
    if (m.shared_cs)
      m.shared_pass = s.device->createComputePipeline(plume::RenderComputePipelineDesc(s.stream_convert_layout.get(), m.shared_cs.get(), 8, 4, 1));
    if (!m.shared_pass || !plume::Deko3DPipelineValid(m.shared_pass.get())) {
      m.no_shared = true, m.shared_pass.reset();
      RGPU_WARN("[renut] CMAA2 reads its edges block by block: the pass that shares the reads could not be made");
      return m.compute_pass[0].get();
    }
    m.shared_pass->setName("renut CMAA2 edges, shared reads");
  }
  return m.shared_pass.get();
}

bool TexturesLocked(VideoState &s, const cmaa2::Sizes &sizes) {
  Cmaa2 &m = g_cmaa2;
  if (m.sizes.width != sizes.width || m.sizes.height != sizes.height)
    m.edges_empty = false;  // (what is beside the picture's blocks now were blocks of the last one)
  m.sizes = sizes;
  cmaa2::Room room = m.room;
  const bool anew = room.MadeAnew(sizes);
  if (!anew) {
    m.room = room;
    return true;
  }
  DropAllLocked();
  const cmaa2::Sizes &all = room.sizes;
  const bool made = PictureLocked(s, m.edges, all.EdgesWidth(), all.EdgesHeight(), kEdges, "renut CMAA2 edges", true) &&
                    PictureLocked(s, m.sum, all.width, all.height, kSum, "renut CMAA2 sum");
  if (made) {
    m.found = s.device->createBuffer(plume::RenderBufferDesc::DefaultBuffer(all.BufferBytes(), plume::RenderBufferFlag::STORAGE));
    m.found_address = m.found ? m.found->getDeviceAddress() : 0;
  }
  if (!m.found_address) {  // out of memory for a moment, most likely: tried again later, as SMAA does
    DropAllLocked();
    m.retry_frame = TextureFrameLocked() + 60;
    static uint32_t logged = 0;
    if (logged++ < 16)
      RGPU_WARN("[renut] CMAA2: its textures could not be made ({}x{}): SMAA for 60 frames, then tried again", all.width, all.height);
    return false;
  }
  m.sizes = sizes, m.room = room;
  m.edges_empty = false;
  RGPU_INFO("[renut] CMAA2 runs, {}x{} (textures for {}x{}, {} KB for what it finds)", sizes.width, sizes.height, all.width, all.height, all.BufferBytes() / 1024);
  return true;
}

plume::RenderFramebuffer *TargetLocked(VideoState &s, const HostSurface *surface) {
  Cmaa2 &m = g_cmaa2;
  Cmaa2::Target *oldest = &m.targets[0];
  for (Cmaa2::Target &t : m.targets) {
    if (t.framebuffer && t.surface == surface && t.generation == surface->generation) {
      t.used = ++m.target_uses;
      return t.framebuffer.get();
    }
    if (!t.framebuffer || t.used < oldest->used)
      oldest = &t;
  }
  Video::DropFramebufferLocked(oldest->framebuffer);
  const plume::RenderTexture *colors[1] = {surface->texture.get()};
  oldest->framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
  oldest->surface = surface;
  oldest->generation = surface->generation;
  oldest->used = ++m.target_uses;
  return oldest->framebuffer.get();
}

void To(plume::RenderTextureBarrier *list, uint32_t &count, plume::RenderTexture *texture, RenderTextureLayout &layout, RenderTextureLayout to) {
  if (layout == to)
    return;
  list[count++] = plume::RenderTextureBarrier(texture, to);
  layout = to;
}

// Port 2062 (2026-12-28): banjo_renut_diag_smaa_compare_s, as for SMAA: every N seconds the picture before the first
// pass and after the last one, of one frame, read back and written three frames later (its fence has been waited for by then) as capturas/cmaa2_NNN_off.tga
// and _on.tga: for running Intel's own passes on the first and comparing. With them the counts the two draws took from the buffer.
struct Compare {
  std::unique_ptr<plume::RenderBuffer> before, after, counts;
  uint32_t width = 0, height = 0, row_texels = 0;
  RenderFormat format = RenderFormat::UNKNOWN;
  uint64_t frame = 0;  // that of the copies; 0: none waiting
  uint32_t room = 0;
  bool points = false;  // (port 2065)
  std::chrono::steady_clock::time_point last{};
  uint32_t written = 0;
} g_compare;

[[gnu::cold, gnu::noinline]] bool CompareWanted(VideoState &s, const cmaa2::Sizes &sizes, RenderFormat format, int32_t every) {
  Compare &c = g_compare;
  if (c.frame || FormatIndex(format) > 1)  // (8 bits a channel only)
    return false;
  const auto now = std::chrono::steady_clock::now();
  if (c.last != std::chrono::steady_clock::time_point{} && now - c.last < std::chrono::seconds(every))
    return false;
  if (!c.counts || c.width != sizes.width || c.height != sizes.height) {
    c.row_texels = (sizes.width + 63) & ~63u;
    const uint64_t bytes = uint64_t(c.row_texels) * sizes.height * 4;
    c.before = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(bytes));
    c.after = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(bytes));
    c.counts = c.before && c.after ? s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(256)) : nullptr;
    if (!c.counts)
      return false;
    c.width = sizes.width, c.height = sizes.height;
  }
  c.format = format, c.room = sizes.Lines(), c.last = now;
  return true;
}

[[gnu::cold, gnu::noinline]] void CompareCopy(plume::RenderCommandList *cmd, HostSurface *surface, plume::RenderBuffer *to) {
  const Compare &c = g_compare;
  cmd->setFramebuffer(nullptr);
  const plume::RenderTextureBarrier barrier(surface->texture.get(), RenderTextureLayout::COPY_SOURCE);
  cmd->barriers(plume::RenderBarrierStage::COPY, nullptr, 0, &barrier, 1);
  surface->layout = RenderTextureLayout::COPY_SOURCE;
  const plume::RenderBox box(0, 0, int32_t(c.width), int32_t(c.height));
  cmd->copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(to, c.format, c.width, c.height, 1, c.row_texels),
                         plume::RenderTextureCopyLocation::Subresource(surface->texture.get()), 0, 0, 0, &box);
}

[[gnu::cold, gnu::noinline]] void CompareWrite() {
  Compare &c = g_compare;
  c.frame = 0;
  const auto folder = rex::filesystem::GetExecutableFolder() / "capturas";
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  uint32_t counts[8] = {};
  if (const void *p = c.counts->map())
    std::memcpy(counts, p, sizeof(counts)), c.counts->unmap();
  const auto *before = static_cast<const uint8_t *>(c.before->map());
  const auto *after = before ? static_cast<const uint8_t *>(c.after->map()) : nullptr;
  if (after) {
    uint32_t changed = 0;
    for (uint32_t y = 0; y < c.height; ++y)
      for (size_t at = size_t(y) * c.row_texels * 4, end = at + size_t(c.width) * 4; at < end; at += 4)
        changed += std::memcmp(before + at, after + at, 3) != 0;
    bool whole = true;
    for (int on = 0; on < 2; ++on) {
      char name[64];
      std::snprintf(name, sizeof(name), "cmaa2_%03u_%s.tga", c.written, on ? "on" : "off");
      whole &= WriteTga(folder / name, on ? after : before, c.row_texels, c.width, c.height, c.format == RenderFormat::R8G8B8A8_UNORM);
    }
    constexpr uint32_t kCorners = cmaa2::kCorners;
    RGPU_INFO("[renut] CMAA2 comparison {} {} (capturas/cmaa2_{:03}_off.tga and _on.tga, {}x{}): {} pixels changed; {} {}, {} Zs (room for {}); the draws' "
              "other numbers {} {} {}, {} {} {}",
              c.written, whole ? "written" : "NOT WRITTEN", c.written, c.width, c.height, changed, c.points ? counts[0] : counts[0] / kCorners,
              c.points ? "pixels with a corner" : "cells", counts[4] / kCorners, c.room, counts[1], counts[2], counts[3], counts[5], counts[6], counts[7]);
    ++c.written;
    c.after->unmap();
  }
  if (before)
    c.before->unmap();
}

}  // namespace
#endif

bool Cmaa2Possible() {
#if defined(PLUME_DEKO3D)
  return REXCVAR_GET(renut_cmaa2) && IsDeko3D() && !g_cmaa2.failed;
#else
  return false;
#endif
}

void Cmaa2AgainLocked() {  // port 2081
#if defined(PLUME_DEKO3D)
  g_cmaa2.last_frame = UINT64_MAX;
#endif
}

void Cmaa2LeaveSlowLocked() {
  g_cmaa2_entered = false;
#if defined(PLUME_DEKO3D)
  DropAllLocked();
#endif
}

Cmaa2Result Cmaa2RunLocked(HostSurface *surface) {
#if defined(PLUME_DEKO3D)
  VideoState &s = State();
  Cmaa2 &m = g_cmaa2;
  if (!Cmaa2Possible() || !surface || surface->depth || !surface->texture || surface->samples != plume::RenderSampleCount::COUNT_1 ||
      FormatIndex(surface->format) < 0 || !s.command_list)
    return Cmaa2Result::kCannot;
  const uint64_t frame = TextureFrameLocked();
  if (g_compare.frame && frame >= g_compare.frame + 3) [[unlikely]]
    CompareWrite();  // port 2062
  // Once a frame, as SMAA: a second composite would be smoothed twice.
  if (m.last_frame == frame)
    return Cmaa2Result::kDone;
  if (frame < m.retry_frame)
    return Cmaa2Result::kCannot;
  const bool no_blue = REXCVAR_GET(renut_cmaa2_edges_without_blue) || banjo::renut_gpu::g_ab_off_plain == 1361;
  bool points = REXCVAR_GET(renut_cmaa2_compute) && banjo::renut_gpu::g_ab_off_plain != 1362 && !no_blue && !g_cmaa2.no_compute;  // port 2065
  cmaa2::Sizes sizes;
  if (!cmaa2::SizesOf(uint32_t(surface->scale.Coord(int32_t(surface->width))), uint32_t(surface->scale.Coord(int32_t(surface->height))), sizes) ||
      !PassesLocked(s, surface->format, points, no_blue))
    return Cmaa2Result::kCannot;
  if (points && !ComputePassesLocked(s, surface->format)) {  // (after the passes both forms have)
    points = false;
    if (!PassesLocked(s, surface->format, false, no_blue))
      return Cmaa2Result::kCannot;
  }
  g_cmaa2_entered = true;
  if (!TexturesLocked(s, sizes))
    return Cmaa2Result::kCannot;
  const uint32_t surface_slot = SurfaceSampleSlotLocked(surface);
  // Port 2065: what the compute passes bind (without it: SMAA for this frame).
  uint64_t constants = 0;
  static const uint32_t point_id = plume::Deko3DSamplerId(s.sampler_set.get(), kPointClampSamplerSlot);
  const uint32_t colour_id = surface_slot != kInvalidDescriptor ? plume::Deko3DImageId(s.texture_set.get(), surface_slot) : ~0u,
                 edges_id = plume::Deko3DImageId(s.texture_set.get(), m.edges.slot);
  if (points) {
    alignas(64) uint8_t block[256] = {};
    const cmaa2::Constants c = cmaa2::ConstantsOf(sizes, m.room.sizes, true);
    std::memcpy(block, &c, sizeof(c));
    if (const UploadAllocation a = colour_id != ~0u && edges_id != ~0u && point_id != ~0u ? Video::UploadsLocked().Allocate(sizeof(block), 256) : UploadAllocation()) {
      std::memcpy(a.cpu, block, sizeof(block));
      constants = a.gpu_address;
    }
    if (!constants)
      return Cmaa2Result::kCannot;
  }
  const bool ready = points && REXCVAR_GET(renut_cmaa2_corner_colours) && banjo::renut_gpu::g_ab_off_plain != 1364 && ReadyLocked(s, surface->format);  // port 2067
  const plume::RenderPipeline *const edges_pass = points ? EdgesLocked(s) : nullptr;
  plume::RenderFramebuffer *const target = surface_slot != kInvalidDescriptor ? TargetLocked(s, surface) : nullptr;
  if (!target)
    return Cmaa2Result::kCannot;
  m.last_frame = frame;
  static const uint32_t kEdgesLabel = gpu_profile::Label("CMAA2 edges"), kShapesLabel = gpu_profile::Label("CMAA2 shapes"),
                        kBlendLabel = gpu_profile::Label("CMAA2 blend"), kApplyLabel = gpu_profile::Label("CMAA2 apply"),
                        kClearLabel = gpu_profile::Label("CMAA2 clear"), kLinesLabel = gpu_profile::Label("CMAA2 blend, Zs");
  constexpr uint32_t kPoint = kPointClampSamplerSlot << 20, kLinear = kLinearClampSamplerSlot << 20;
  plume::RenderCommandList *cmd = s.command_list;
  plume::RenderTextureBarrier moves[4];
  uint32_t count = 0;
  const auto move = [&] {
    if (count)
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, moves, count);
    count = 0;
  };
  const auto view = [&](float x, float y, uint32_t w, uint32_t h) {
    cmd->setViewports(plume::RenderViewport(x, y, float(w), float(h)));
    cmd->setScissors(plume::RenderRect(int32_t(x), int32_t(y), int32_t(x) + int32_t(w), int32_t(y) + int32_t(h)));
  };
  const auto pass = [&](const plume::RenderPipeline *pipeline, uint32_t texture) {
    cmd->setPipeline(pipeline);
    banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, &texture, 1);
  };
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);

  const int32_t compare_s = banjo::renut_gpu::SmaaCompareSeconds();
  const bool compare = compare_s > 0 && CompareWanted(s, sizes, surface->format, compare_s);
  if (compare) [[unlikely]]
    CompareCopy(cmd, surface, g_compare.before.get());

  const cmaa2::Constants k = cmaa2::ConstantsOf(sizes, m.room.sizes, points);
  const uint32_t found_bytes = m.room.sizes.BufferBytes();
  const auto draw = [&](uint32_t which) {
    banjo::renut_gpu::record::NextDrawIndirect(cmd, m.found_address + which * 16);
    cmd->drawInstanced(3, 1, 0, 0);
  };
  if (points) {
    // Port 2065: 1 and 2 by compute passes, each of which ends in a barrier for what reads its words. The sum's target is bound and cleared before them: no
    // draw writes into the picture while they read it.
    static const uint32_t kFollowLabel = gpu_profile::Label("CMAA2 shapes, Zs");
    gpu_profile::Mark(s, kClearLabel);
    To(moves, count, surface->texture.get(), surface->layout, RenderTextureLayout::SHADER_READ);
    To(moves, count, m.edges.texture.get(), m.edges.layout, RenderTextureLayout::GENERAL);
    To(moves, count, m.sum.texture.get(), m.sum.layout, RenderTextureLayout::COLOR_WRITE);
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS | plume::RenderBarrierStage::COMPUTE, nullptr, 0, moves, count);
    count = 0;
    cmd->setFramebuffer(m.sum.framebuffer.get());
    cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
    plume::Deko3DRawBinds b;
    b.uboCount = b.ssboCount = b.textureCount = b.imageCount = 1;
    b.uboAddress[0] = constants, b.uboSize[0] = sizeof(k);
    b.ssboAddress[0] = m.found_address, b.ssboSize[0] = found_bytes;
    b.textures[0] = colour_id | point_id << 20;
    b.images[0] = m.edges.stored;
    const auto run = [&](const plume::RenderPipeline *pipeline, uint32_t label, uint32_t x, uint32_t y) {
      gpu_profile::Mark(s, label);
      gpu_profile::CountDraw(s, label);
      banjo::renut_gpu::record::DispatchRaw(cmd, pipeline, b, x, y, 1);
    };
    run(edges_pass, kEdgesLabel, (sizes.EdgesWidth() + 7) / 8, (sizes.EdgesHeight() + 3) / 4);
    b.textures[0] = edges_id | point_id << 20;
    b.imageCount = 0;
    run(m.compute_pass[1].get(), kShapesLabel, (sizes.CellsAcross() + 7) / 8, (sizes.CellsDown() + 3) / 4);
    run(m.compute_pass[2].get(), kFollowLabel, cmaa2::kZThreads / 64, 1);
    if (ready) {
      static const uint32_t kColoursLabel = gpu_profile::Label("CMAA2 corners' colours");
      static const uint32_t linear_id = plume::Deko3DSamplerId(s.sampler_set.get(), kLinearClampSamplerSlot);
      b.textures[0] = colour_id | linear_id << 20;
      run(m.colours_pass.get(), kColoursLabel, cmaa2::kColourThreads / 64, 1);
    }
    m.edges_empty = false;  // (the pixel pass must clear it again)
  } else {
    // 1. The edges.
    gpu_profile::Mark(s, kEdgesLabel);
    gpu_profile::CountDraw(s, kEdgesLabel);
    To(moves, count, surface->texture.get(), surface->layout, RenderTextureLayout::SHADER_READ);
    To(moves, count, m.edges.texture.get(), m.edges.layout, RenderTextureLayout::COLOR_WRITE);
    move();
    cmd->setFramebuffer(m.edges.framebuffer.get());
    if (!std::exchange(m.edges_empty, true))
      cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
    cmd->setGraphicsPushConstants(0, &k, 0, sizeof(k));
    banjo::renut_gpu::record::BindStorage(cmd, kFoundSlot, m.found_address, found_bytes);
    view(1.0f, 1.0f, sizes.blocks_across, sizes.blocks_down);
    pass(m.edges_pass[no_blue].get(), surface_slot | kPoint);
    cmd->drawInstanced(3, 1, 0, 0);

    // 2. The shapes, into the buffer.
    gpu_profile::Mark(s, kClearLabel);
    To(moves, count, m.edges.texture.get(), m.edges.layout, RenderTextureLayout::SHADER_READ);
    To(moves, count, m.sum.texture.get(), m.sum.layout, RenderTextureLayout::COLOR_WRITE);
    // (the buffer too: the edges' pass has set the counts to 0)
    const plume::RenderBufferBarrier counted(m.found.get(), plume::RenderBufferAccess::READ | plume::RenderBufferAccess::WRITE);
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS, &counted, 1, moves, count);
    count = 0;
    cmd->setFramebuffer(m.sum.framebuffer.get());
    cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
    gpu_profile::Mark(s, kShapesLabel);
    gpu_profile::CountDraw(s, kShapesLabel);
    view(0.0f, 0.0f, sizes.CellsAcross(), sizes.CellsDown());
    pass(m.shapes_pass.get(), m.edges.slot | kPoint);
    cmd->drawInstanced(3, 1, 0, 0);
  }

  // 3. What they blend, added up. The draws take their counts from the buffer, which the GPU's front end reads: it waits for all before (the copy stage).
  gpu_profile::Mark(s, kBlendLabel);
  gpu_profile::CountDraw(s, kBlendLabel);
  const plume::RenderBufferBarrier found(m.found.get(), plume::RenderBufferAccess::READ);
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS | plume::RenderBarrierStage::COPY, &found, 1, nullptr, 0);
  if (points) {
    cmd->setGraphicsPushConstants(0, &k, 0, sizeof(k));
    banjo::renut_gpu::record::BindStorage(cmd, kFoundSlot, m.found_address, found_bytes);
  }
  view(0.0f, 0.0f, sizes.width, sizes.height);
  if (!ready) {
    pass(points ? m.corner_pass.get() : m.simple_pass.get(), surface_slot | kLinear);
    draw(0);
  }
  gpu_profile::Mark(s, kLinesLabel);
  gpu_profile::CountDraw(s, kLinesLabel);
  pass(m.line_pass.get(), surface_slot | kLinear);
  draw(1);

  // 4. The sum into the picture.
  gpu_profile::Mark(s, kApplyLabel);
  gpu_profile::CountDraw(s, kApplyLabel);
  To(moves, count, m.sum.texture.get(), m.sum.layout, RenderTextureLayout::SHADER_READ);
  To(moves, count, surface->texture.get(), surface->layout, RenderTextureLayout::COLOR_WRITE);
  move();
  cmd->setFramebuffer(target);
  view(0.0f, 0.0f, sizes.width, sizes.height);
  const auto &apply = m.apply_pass[FormatIndex(surface->format)];
  if (ready) {
    // Port 2067: the lines, then the corners over them, which have what the lines gave them in their own sum.
    pass(apply[1].get(), m.sum.slot | kPoint);
    draw(1);
    pass(m.ready_apply[FormatIndex(surface->format)].get(), m.sum.slot | kPoint);
    draw(0);
  }
  for (uint32_t which = 0; which < 2 && !ready; ++which) {
    pass(points && !which ? m.corner_apply[FormatIndex(surface->format)].get() : apply[which].get(), m.sum.slot | kPoint);
    draw(which);
  }
  if (compare) [[unlikely]] {
    CompareCopy(cmd, surface, g_compare.after.get());
    const plume::RenderBufferBarrier counts(m.found.get(), plume::RenderBufferAccess::READ);
    cmd->barriers(plume::RenderBarrierStage::COPY, &counts, 1, nullptr, 0);
    cmd->copyBufferRegion(g_compare.counts->at(0), m.found->at(0), cmaa2::kHeadWords * 4);
    g_compare.frame = frame, g_compare.points = points;
  }
  ++surface->writes;  // banjo_renut_resolve_skip: the target changed
  return Cmaa2Result::kRan;
#else
  (void)surface;
  return Cmaa2Result::kCannot;
#endif
}

}  // namespace renut::gpu

// Port 1344 (FSR 3.1, 2026-12-27): see fsr3_objects.h.
#include "renut_engine/gpu/render/fsr3_objects.h"

#include <array>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif

#include <rex/cvar.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_record.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/fsr3_memory.h"
#include "renut_engine/gpu/render/fsr3_record.h"
#include "renut_engine/gpu/render/fsr3_scene.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/textures.h"

#if defined(PLUME_DEKO3D)
#include "host_shaders/fsr3_object1_ps.deko3d.h"
#include "host_shaders/fsr3_object_ps.deko3d.h"
#endif

REXCVAR_DEFINE_INT32(renut_fsr3_objects_most, 192, "Renut",
                     "Port 1344: at most so many draws a frame are drawn once more for their motion vectors (renut_fsr3_objects); "
                     "those after them get the camera's motion")
    .range(0, 4096);
REXCVAR_DEFINE_BOOL(renut_fsr3_objects_wide, true, "Renut",
                    "Port 1344: the motion vectors are one more colour target beside the scene's (which its other draws do not write), so "
                    "a draw made once more changes its pipeline alone. Off: each changes the targets, and back (the form until "
                    "2026-12-27; also where a draw has no or several colour targets). In-run A/B 668");

REXCVAR_DEFINE_BOOL(renut_own_motion_clear_part, true, "Renut",
                    "Port 1973: with TAA, the target of motion vectors is cleared for a scene laid over another (a portrait) only where that scene can have a "
                    "pixel. Off: all of it, for each scene. In-run A/B 1319");

namespace renut::gpu::native {
extern bool g_occlusion_query_open;  // d3d/hooks/state.cpp
}
namespace renut::gpu::fsr3 {

#if defined(PLUME_DEKO3D)
namespace {

constexpr plume::RenderFormat kFormat = plume::RenderFormat::R16G16B16A16_FLOAT;

struct Built {
  PipelineKey key;
  std::unique_ptr<plume::RenderPipeline> pipeline;
};
// A scene's framebuffer with the vectors as its second colour target.
struct Wide {
  const HostSurface *color = nullptr;  // (compared, never read)
  uint64_t generation = 0;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
};
struct Objects {
  bool failed = false;
  std::unique_ptr<plume::RenderShader> ps, ps1;  // the vectors as the first, as the second target
  std::array<Wide, 4> wide;
  uint32_t wide_next = 0;
  std::unordered_map<uint64_t, std::vector<Built>> pipelines;
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  uint32_t slot = kInvalidDescriptor;
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  uint32_t width = 0, height = 0;
  Arena arena;   // port 1345: with dynamic resolution, the texture's memory, for the size 'most'
  Extent most;
  const HostSurface *depth = nullptr;  // what the framebuffer is made with (compared, never read)
  uint64_t generation = 0;
  uint64_t serial = kNoSerial;  // the last scene with vectors in it (g_serial: port 1867, a frame may have several)
  uint32_t draws = 0;             // in it
  // Port 1973: where nothing is left of the scene before; and whether the texture was cleared whole since it was made (never in parts before that).
  Emptied cleared;
  bool begun = false;
} g_objects;

bool Failed(const char *what) {
  if (!g_objects.failed)
    RGPU_WARN("[renut] FSR 3.1: no motion vectors for things that move by themselves: {}", what);
  g_objects.failed = true;
  return false;
}

void DropFramebuffersLocked() {
  Video::DropFramebufferLocked(g_objects.framebuffer);
  for (Wide &w : g_objects.wide) {
    Video::DropFramebufferLocked(w.framebuffer);
    w.color = nullptr;
  }
}

void DropTargetLocked() {
  Objects &o = g_objects;
  DropFramebuffersLocked();
  if (o.view)
    Video::RetireLocked(std::move(o.view));
  if (o.texture)
    Video::RetireLocked(std::move(o.texture));
  if (o.slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(o.slot);  // (a new one for the next: a frame on its way may still read this one)
  o.slot = kInvalidDescriptor;
  o.layout = plume::RenderTextureLayout::UNKNOWN;
  o.width = o.height = 0;
  o.depth = nullptr;
  o.serial = kNoSerial;
  o.cleared = {};
  o.begun = false;
}

// Port 1973: the parts to clear so that nothing of another scene is left in 'want'.
uint32_t ToClearLocked(const Bounds::Rect &want, plume::RenderRect (&to)[4]) {
  Bounds::Rect parts[4];
  const uint32_t n = g_objects.cleared.Also(want, parts);
  for (uint32_t i = 0; i < n; ++i)
    to[i] = plume::RenderRect(parts[i].left, parts[i].top, parts[i].right, parts[i].bottom);
  return n;
}

bool TargetLocked(VideoState &s, const HostSurface *depth) {
  Objects &o = g_objects;
  const uint32_t w = depth->scale.Size(depth->width), h = depth->scale.Size(depth->height);
  if (o.framebuffer && o.depth == depth && o.generation == depth->generation && o.width == w && o.height == h)
    return true;
  if (o.width != w || o.height != h) {
    DropTargetLocked();
    if (const Extent most = MostSizeLocked(*depth); most.width) {  // port 1345
      if (!o.arena.memory || w > o.most.width || h > o.most.height) {
        if (!o.arena.ReserveLocked(s, {plume::RenderTextureDesc::ColorTarget(most.width, most.height, kFormat)}))
          return Failed("their memory");
        o.most = most;
      }
      o.arena.used = 0;
      o.texture = o.arena.Lay(plume::RenderTextureDesc::ColorTarget(w, h, kFormat));
      banjo::renut_gpu::record::AliasBarrier(s.command_list);
    } else {
      o.arena.DropLocked();
      o.texture = s.device->createTexture(plume::RenderTextureDesc::ColorTarget(w, h, kFormat));
    }
    o.view = o.texture ? o.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat)) : nullptr;
    o.slot = Video::AllocateTextureSlotLocked();
    if (!o.view || o.slot == kInvalidDescriptor)
      return Failed("their target");
    o.texture->setName("renut FSR 3.1 vectors");
    Video::SetTextureSlotLocked(o.slot, o.texture.get(), o.view.get());
    o.width = w, o.height = h;
  }
  DropFramebuffersLocked();
  const plume::RenderTexture *colors[1] = {o.texture.get()};
  o.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, depth->texture.get()));
  if (!o.framebuffer)
    return Failed("their framebuffer");
  o.depth = depth;
  o.generation = depth->generation;
  return true;
}

// The draw's framebuffer with the vectors beside its colour (TargetLocked made them for this depth); null: none.
const plume::RenderFramebuffer *WideLocked(VideoState &s, const HostSurface *color, const HostSurface *depth) {
  Objects &o = g_objects;
  for (const Wide &w : o.wide)
    if (w.framebuffer && w.color == color && w.generation == color->generation)
      return w.framebuffer.get();
  Wide &w = o.wide[o.wide_next++ % o.wide.size()];
  Video::DropFramebufferLocked(w.framebuffer);
  const plume::RenderTexture *colors[2] = {color->texture.get(), o.texture.get()};
  w.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 2, depth->texture.get()));
  w.color = color;
  w.generation = color->generation;
  return w.framebuffer.get();
}

// The draw's key as its vectors want it: its vertices, culling and depth bias; one target of ours, written whole where the
// depth is the draw's own ('wide': the second one, and the draw's colour left as it is).
PipelineKey KeyOf(const PipelineKey &draw, bool wide) {
  PipelineKey k;
  std::memcpy(&k, &draw, sizeof(k));  // (compared as bytes: the padding too)
  k.pixel_shader = nullptr;
  for (auto &f : k.color_formats)
    f = plume::RenderFormat::UNKNOWN;
  k.color_formats[0] = wide ? draw.color_formats[0] : kFormat;
  if (wide)
    k.color_formats[1] = kFormat;
  k.color_count = wide ? 2 : 1;
  k.color_mask = wide ? 0xF0u : 0xFu;
  std::memset(k.blend_control, 0, sizeof(k.blend_control));
  k.blend_control[0] = k.blend_control[wide] = 0x00010001u;  // the source as it is
  k.depth_control = 2u | 2u << 4;    // RB_DEPTHCONTROL: Z_ENABLE, no write, ZFUNC equal; no stencil
  k.stencil_ref_mask = k.stencil_ref_mask_bf = 0;
  k.alpha_to_coverage = 0;
  k.blend_skip = k.output_trim = k.alpha_func = k.fetch_pad = 0;
  k.reserved &= 0xFu;  // (the clip distance's bit; no target's gamma or bias)
  return k;
}

plume::RenderPipeline *PipelineLocked(VideoState &s, const PipelineKey &draw, const PipelineInputs &inputs, bool wide) {
  Objects &o = g_objects;
  auto &ps = wide ? o.ps1 : o.ps;
  if (!ps) {
    ps = wide ? CreateHostShader(s.device.get(),
                                 {nullptr, 0, nullptr, 0, g_fsr3_object1_ps_deko3d, sizeof(g_fsr3_object1_ps_deko3d)}, "fsr3_object1_ps")
              : CreateHostShader(s.device.get(), {nullptr, 0, nullptr, 0, g_fsr3_object_ps_deko3d, sizeof(g_fsr3_object_ps_deko3d)},
                                 "fsr3_object_ps");
    if (!ps) {
      Failed("their shader");
      return nullptr;
    }
  }
  const PipelineKey key = KeyOf(draw, wide);
  uint64_t hash = 0;
  static_assert(sizeof(PipelineKey) % 8 == 0);
  for (size_t i = 0; i < sizeof(PipelineKey); i += 8) {
    uint64_t w;
    std::memcpy(&w, reinterpret_cast<const char *>(&key) + i, 8);
    hash = (hash ^ w) * 0x9E3779B97F4A7C15ull;
    hash ^= hash >> 32;
  }
  auto &bucket = o.pipelines[hash];
  for (Built &b : bucket)
    if (!std::memcmp(&b.key, &key, sizeof(key)))
      return b.pipeline.get();
  PipelineInputs own = inputs;
  own.pixel_shader = ps.get();
  bucket.push_back({key, BuildPipelineLocked(key, own)});
  if (bucket.back().pipeline)
    bucket.back().pipeline->setName("renut FSR 3.1 vectors");
  return bucket.back().pipeline.get();  // (none: asked for once, and the draw goes without)
}

}  // namespace

bool DrawAgainLocked(const PipelineKey &key, const PipelineInputs &inputs, const HostSurface *color, const HostSurface *depth,
                     DrawAgain &out) {
  Objects &o = g_objects;
  if (!g_moves || o.failed || !depth || !depth->texture || depth->samples != plume::RenderSampleCount::COUNT_1)
    return false;
  // A picture's own surface: colour written, depth tested, and not something laid over it (blended, without its depth).
  const bool tests = key.depth_control & 2u, writes = tests && (key.depth_control & 4u);
  if (!key.color_count || !(key.color_mask & 0x7u) || !tests || key.rectangle_list || key.point_sprite ||
      (!writes && (key.blend_control[0] & 0x1FFF1FFFu) != 0x00010001u))
    return false;
  const uint64_t serial = g_serial;
  if (o.serial == serial && o.draws >= uint32_t(REXCVAR_GET(renut_fsr3_objects_most)))
    return false;
  VideoState &s = State();
  if (!TargetLocked(s, depth))
    return false;
  const bool wide = color && color->texture && key.color_count == 1 && color->samples == depth->samples &&
                    REXCVAR_GET(renut_fsr3_objects_wide) != AbOffLocked(668);
  out.framebuffer = wide ? WideLocked(s, color, depth) : nullptr;
  out.wide = out.framebuffer != nullptr;
  if (!out.wide)
    out.framebuffer = o.framebuffer.get();
  out.pipeline = PipelineLocked(s, key, inputs, out.wide);
  if (!out.pipeline)
    return false;
  // (the vertex shader in the form the draw has it: another one's depth differs in the last bits, and nothing is written)
  plume::Deko3DRefreshPipeline(out.pipeline);
  out.clear = o.serial != serial;
  if (out.clear) {
    o.serial = serial;
    o.draws = 0;
    if (o.layout != plume::RenderTextureLayout::COLOR_WRITE) {
      const plume::RenderTextureBarrier write(o.texture.get(), plume::RenderTextureLayout::COLOR_WRITE);
      s.command_list->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &write, 1);
      o.layout = plume::RenderTextureLayout::COLOR_WRITE;
    }
    if (o.begun && !g_move_in.Empty() && REXCVAR_GET(renut_own_motion_clear_part) && banjo::renut_gpu::g_ab_off_plain != 1319) {
      o.cleared = {};
      out.clears = ToClearLocked(g_move_in, out.clear_in);
    } else {
      o.cleared.in = {0, 0, int32_t(o.width), int32_t(o.height)};
      o.begun = true;
    }
  } else if (!g_move_in.Empty()) {
    out.clears = ToClearLocked(g_move_in, out.clear_in);
    out.clear = out.clears != 0;
  }
  ++o.draws;
  float *c = out.constants;
  c[0] = 1.0f / float(o.width), c[1] = 1.0f / float(o.height);
  c[2] = -g_jitter_x * c[0], c[3] = -g_jitter_y * c[1];
  std::memcpy(c + 4, g_move_rows, sizeof(g_move_rows));
  return true;
}

uint32_t ObjectMotionSlotLocked(const HostSurface *depth, uint64_t serial) {
  Objects &o = g_objects;
  if (o.serial != serial || o.depth != depth || !o.draws || !o.texture)
    return kInvalidDescriptor;
  if (o.layout != plume::RenderTextureLayout::SHADER_READ) {
    const plume::RenderTextureBarrier read(o.texture.get(), plume::RenderTextureLayout::SHADER_READ);
    State().command_list->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &read, 1);
    o.layout = plume::RenderTextureLayout::SHADER_READ;
  }
  return o.slot;
}

void ObjectMotionCoverLocked(const Bounds::Rect &area) {
  Objects &o = g_objects;
  plume::RenderRect rects[4];
  const uint32_t n = ToClearLocked(area, rects);
  if (!n) [[likely]]
    return;
  // (a draw behind the last one that moved wrote depth past where those were)
  plume::RenderCommandList *cmd = State().command_list;
  const plume::RenderTextureBarrier write(o.texture.get(), plume::RenderTextureLayout::COLOR_WRITE), read(o.texture.get(), plume::RenderTextureLayout::SHADER_READ);
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &write, 1);
  cmd->setFramebuffer(o.framebuffer.get());
  cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f), rects, n);
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &read, 1);
}

namespace {
// Port 1976.
struct Marked {
  bool failed = false;
  std::unique_ptr<plume::RenderBuffer> buffer;  // the rows, for the pass that reads them; one for all scenes: it is written in the order of the GPU's work
  uint64_t address = 0;
  uint32_t sent = 0;                            // the number of the draw before
  Things things;
  std::array<uint64_t, kTracks> said{};         // plume::g_deko3dMarks as it was last looked at
} g_marked;
static_assert(kTracks <= std::size(plume::g_deko3dMarks) && Things::kMost <= plume::Deko3DDepthMarks::kMost);

bool MarksReadyLocked(VideoState &s) {
  Marked &k = g_marked;
  if (k.address || k.failed)
    return !k.failed;
  k.buffer = s.device->createBuffer(plume::RenderBufferDesc::UploadBuffer((uint64_t(kMarksUniformBytes) + 255) & ~uint64_t(255)));
  k.address = k.buffer ? k.buffer->getDeviceAddress() : 0;
  k.failed = !k.address;
  if (k.failed)
    RGPU_WARN("[renut] the things that move are drawn once more for their motion: no memory for the table of their marks");
  return !k.failed;
}

// Port 1978: what takes the marks out of a stencil that has the game's counts too, when somebody else looks at it (plume::Deko3DTakesMarksOut).
bool MarksOutReadyLocked(VideoState &s, plume::RenderFormat format) {
  static std::unique_ptr<plume::RenderPipeline> low, high;
  static bool asked = false;
  if (std::exchange(asked, true))
    return low && high;
  if (!s.present_vs || !s.utility_layout)
    return false;
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = s.present_vs.get();
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.renderTargetCount = 0;
  desc.depthTargetFormat = format;
  // (no sample passes: they fail the depth test, and that is where they do their work. A query of the game may be open, whose count they are none of)
  desc.depthEnabled = true;
  desc.depthFunction = plume::RenderComparisonFunction::NEVER;
  desc.depthWriteEnabled = false;
  desc.stencilEnabled = true;
  desc.stencilReadMask = 0xFF;
  desc.stencilWriteMask = 0xFF;
  desc.stencilReference = plume::Deko3DMarkCounts::kBase;
  plume::RenderStencilFaceDesc &face = desc.stencilFrontFace;
  face.compareFunction = plume::RenderComparisonFunction::GREATER;
  face.depthFailOp = plume::RenderStencilOp::ZERO;
  face.failOp = face.passOp = plume::RenderStencilOp::KEEP;
  desc.stencilBackFace = face;
  low = s.device->createGraphicsPipeline(desc);
  desc.stencilWriteMask = plume::Deko3DMarkCounts::kBase;
  face.compareFunction = plume::RenderComparisonFunction::ALWAYS;
  desc.stencilBackFace = face;
  high = s.device->createGraphicsPipeline(desc);
  if (!low || !high) {
    RGPU_WARN("[renut] the marks of the things that move cannot stand beside the game's counts in the stencil: no pipelines to take them out again");
    return false;
  }
  low->setName("renut marks out (low)");
  high->setName("renut marks out (high)");
  plume::Deko3DTakesMarksOut(low.get(), high.get());
  return true;
}
}  // namespace

void MarkDrawLocked(const HostSurface *depth, bool plain, bool writes_depth) {
  Marked &k = g_marked;
  Marks &m = g_marks;
  VideoState &s = State();
  if (!m.begun) {
    for (uint32_t i = 0; i < kTracks; ++i)
      if (const uint64_t now = plume::g_deko3dMarks[i].load(std::memory_order_acquire); now != k.said[i]) {
        const uint64_t news = now - std::exchange(k.said[i], now);
        if (const uint32_t kept = uint32_t(news))
          MarksSaidLocked(i, kept);
        if (news >> 32) {
          char why[256] = "";
          plume::Deko3DMarksLoss::Tell(plume::g_deko3dMarksWhy[i].load(std::memory_order_relaxed), depth && depth->texture ? depth->scale.Size(depth->width) : 0,
                                      depth && depth->texture ? depth->scale.Size(depth->height) : 0, why, sizeof(why));
          MarksSaidLocked(i, 0, why);
        }
      }
    if (m.way == MarksTrial::Way::kDraws || !depth || !depth->texture || depth->samples != plume::RenderSampleCount::COUNT_1 || !plume::RenderFormatIsStencil(depth->format) ||
        !MarksReadyLocked(s)) {
      m.way = MarksTrial::Way::kDraws;
      m.now = false;
      return;
    }
    m.shared = m.shared && MarksOutReadyLocked(s, depth->format);
    banjo::renut_gpu::record::DepthMarksBegin(s.command_list, depth->texture.get(), m.shared);
    m.begun = true;
    k.things.Begin(m.shared ? plume::Deko3DMarkCounts::kMostMarks : Things::kMost);
    k.sent = 0;
    g_stencil_draws[m.track] = {};
  }
  g_stencil_draws[m.track].Drawn(writes_depth, g_moves);
  // (a depth that is only read may be sampled by the draw itself: nothing is written into its tiles)
  const uint32_t had = k.things.count;
  const uint32_t number = !g_moves || !plain || depth->layout != plume::RenderTextureLayout::DEPTH_WRITE ? 0
                          : g_move_as        ? g_move_as
                                             : k.things.Of(Things::RowsOf(g_move_rows, g_jitter_x / float(depth->scale.Size(depth->width)),
                                                                          g_jitter_y / float(depth->scale.Size(depth->height))));
  if (k.things.count != had && g_move_shares)
    g_same.Add(g_move_clip, number);
  const uint32_t said = number | (writes_depth && native::g_occlusion_query_open ? plume::Deko3DDepthMarks::kAlone : 0u);  // (port 1998)
  if (said | k.sent)  // (said again for each draw that moves: a bind of targets puts it back to 0)
    banjo::renut_gpu::record::DepthMark(s.command_list, said);
  k.sent = said;
  if (m.way == MarksTrial::Way::kMarks)
    g_moves = false;
}

MarksRead MarksReadLocked(const Scene &scene) {
  MarksRead to;
  if (scene.marks == MarksTrial::Way::kDraws)
    return to;
  Marked &k = g_marked;
  const uint32_t slot = scene.taken ? DepthMarksSlotLocked(scene.taken->texture.get(), scene.taken->views)
                                    : DepthMarksSlotLocked(scene.depth->texture.get(), scene.depth->handover_views);
  if (slot == kInvalidDescriptor && !k.failed) {
    k.failed = true;
    RGPU_WARN("[renut] the things that move are drawn once more for their motion: their marks cannot be read");
  }
  if ((scene.marks == MarksTrial::Way::kMarks || g_marks_and_draws) && !k.failed)
    to = {slot, k.things.count, k.address, g_marks.cleared_to};
  return to;
}

void MarksEndLocked(const Scene &scene, const MarksRead &marks) {
  if (scene.marks == MarksTrial::Way::kDraws)
    return;
  const Marked &k = g_marked;
  plume::RenderCommandList *cmd = State().command_list;
  static_assert(sizeof(k.things.rows) == Things::kMost * 48);
  constexpr uint32_t kPiece = 21 * 48;
  const uint8_t *const rows = reinterpret_cast<const uint8_t *>(k.things.rows.data());
  for (uint32_t at = 0, end = marks.things * 48; at < end; at += kPiece)
    banjo::renut_gpu::record::PushUniform(cmd, k.address, kMarksUniformBytes, 48 + at, rows + at, std::min(kPiece, end - at));
  banjo::renut_gpu::record::DepthMarksEnd(cmd, k.address, kMarksUniformBytes, marks.things, g_marks.track);
  MarksNumbersLocked(g_marks.track, k.things.count, k.things.most, k.things.full);
}

void ObjectsDropLocked() {
  Objects &o = g_objects;
  DropTargetLocked();  // (the pipelines stay, as every pipeline does)
  o.arena.DropLocked();
}

#else

bool DrawAgainLocked(const PipelineKey &, const PipelineInputs &, const HostSurface *, const HostSurface *, DrawAgain &) { return false; }
uint32_t ObjectMotionSlotLocked(const HostSurface *, uint64_t) { return kInvalidDescriptor; }
void ObjectMotionCoverLocked(const Bounds::Rect &) {}
void MarkDrawLocked(const HostSurface *, bool, bool) {}
MarksRead MarksReadLocked(const Scene &) { return {}; }
void MarksEndLocked(const Scene &, const MarksRead &) {}
void ObjectsDropLocked() {}

#endif

}  // namespace renut::gpu::fsr3

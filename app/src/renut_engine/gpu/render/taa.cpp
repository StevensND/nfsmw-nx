// Port 1866 (TAA, 2026-12-28): see taa.h. Two passes a scene: taa_resolve_ps or one of its kin makes the new history (10 bits a channel, its size the
// scene's), and taa_copy_ps puts it back into the scene's target; for a scene laid over another (port 1867) taa_over_ps and taa_over_copy_ps, which
// leave every pixel alone that is not the scene's; port 1971 (off): only in the tiles it has drawn in (taa_tiles_ps, taa_tiles_vs).
#include "renut_engine/gpu/render/taa.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>

#include <plume_render_interface.h>

#include <rex/cvar.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/stage_round.h"
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_record.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/fsr3.h"
#include "renut_engine/gpu/render/fsr3_memory.h"
#include "renut_engine/gpu/render/fsr3_objects.h"
#include "renut_engine/gpu/render/fsr3_scene.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/taa_rules.h"
#include "renut_engine/gpu/render/textures.h"

#if defined(PLUME_DEKO3D)
#include "host_shaders/taa_copy_ps.deko3d.h"
#include "host_shaders/taa_copy_vs.deko3d.h"
#include "host_shaders/taa_marks_check_ps.deko3d.h"
#include "host_shaders/taa_marks_over_ps.deko3d.h"
#include "host_shaders/taa_marks_over_rev_ps.deko3d.h"
#include "host_shaders/taa_marks_part_ps.deko3d.h"
#include "host_shaders/taa_marks_part_rev_ps.deko3d.h"
#include "host_shaders/taa_marks_ps.deko3d.h"
#include "host_shaders/taa_marks_rev_ps.deko3d.h"
#include "host_shaders/taa_over_copy_ps.deko3d.h"
#include "host_shaders/taa_over_ps.deko3d.h"
#include "host_shaders/taa_over_rev_ps.deko3d.h"
#include "host_shaders/taa_part_ps.deko3d.h"
#include "host_shaders/taa_part_rev_ps.deko3d.h"
#include "host_shaders/taa_resolve_own_ps.deko3d.h"
#include "host_shaders/taa_resolve_ps.deko3d.h"
#include "host_shaders/taa_resolve_rev_own_ps.deko3d.h"
#include "host_shaders/taa_resolve_rev_ps.deko3d.h"
#include "host_shaders/taa_resolve_vs.deko3d.h"
#include "host_shaders/taa_tiles_ps.deko3d.h"
#include "host_shaders/taa_tiles_vs.deko3d.h"
#endif

REXCVAR_DEFINE_INT32(renut_taa_frames, 8, "Renut",
                     "Port 1866: how many frames TAA makes a still picture of (the new one's share is 1 / this). More: smoother and "
                     "steadier; fewer: less can lag or smear")
    .range(2, 32);
REXCVAR_DEFINE_INT32(renut_taa_motion, 80, "Renut",
                     "Port 1866: TAA, in per cent, how much faster the picture is renewed where it moves (100: two or three frames where it "
                     "moves 2 pixels a frame). Higher: sharper in motion, less smooth")
    .range(0, 100);
REXCVAR_DEFINE_INT32(renut_taa_ghost_removal, 70, "Renut",
                     "Port 1866: TAA, in per cent, how strictly the frames before are held to the colours of the new one. Higher: no trails "
                     "behind what moves; lower: smoother, and fine detail flickers less")
    .range(0, 100);
REXCVAR_DEFINE_INT32(renut_taa_flicker, 50, "Renut",
                     "Port 1866: TAA, in per cent, how much of that strictness is given up where nothing moves, so that thin lines there do not "
                     "flicker")
    .range(0, 100);
REXCVAR_DEFINE_INT32(renut_taa_sharpness, 40, "Renut",
                     "Port 1866: how much TAA sharpens, in per cent; 0: not at all")
    .range(0, 100);
REXCVAR_DEFINE_INT32(renut_taa_jitter, 100, "Renut",
                     "Port 1866: TAA, in per cent, how far the scene is shifted from frame to frame (100: over a whole pixel, what smooths the "
                     "edges; 0: not at all, only flicker is smoothed)")
    .range(0, 100);
REXCVAR_DEFINE_BOOL(renut_taa_objects, true, "Renut",
                    "Port 1866: TAA with the motion of the things that move by themselves (each is drawn once more, for its vectors: port 1344). "
                    "Off: they get the camera's motion, and are less smooth or leave a short trail; a little cheaper");
REXCVAR_DEFINE_BOOL(renut_taa_every_scene, true, "Renut",
                    "Port 1867: with TAA, every 3D scene of a frame is smoothed over the frames, a portrait or a menu's model over the finished picture "
                    "too, each with its own history (7 MB at 720p) and only where it was drawn: the interface around it stays as it is. Off: the scene with "
                    "the most draws alone, and SMAA for another in a part of the picture");
REXCVAR_DEFINE_BOOL(renut_taa_over_tiles, true, "Renut",
                    "Port 1971: a scene laid over another is smoothed only in the tiles of 16 x 16 pixels it has drawn in, which a small pass finds first. "
                    "0.16 ms less of the Switch's GPU in Katamari's hub. Off: the whole part of the picture its viewport has is gone through "
                    "(the same pixels come out). In-run A/B 1318");
REXCVAR_DEFINE_BOOL(renut_taa_marks, true, "Renut",
                    "Port 1976: with TAA, the things that move by themselves are not drawn once more for their motion: the draws themselves write a number "
                    "for each into the stencil of their depth target, and the pass looks its motion up. Only while the game's own clear of that stencil is "
                    "held back (renut_deko3d_sunk_stencil), so that no draw of the game can see it; else, and where a depth target has none, they are drawn "
                    "once more as before. Off: always. In-run A/B 1321");
REXCVAR_DEFINE_BOOL(renut_taa_marks_shadows, true, "Renut",
                    "Port 1978: the marks of the things that move (renut_taa_marks) stay in a scene that counts in its stencil itself, as for a stencil shadow: "
                    "the values up to 127 are marks, those from 128 on the game's counts, and its draws are made with a stencil test that says the same of them. "
                    "Off: such a scene has no marks, the things are drawn once more. In-run A/B 1323");
REXCVAR_DEFINE_BOOL(renut_taa_marks_together, true, "Renut",
                    "Port 1978: things that move together, as all that sticks to one ball, have one mark (renut_taa_marks), to 0.04 of a pixel: there are 255 of them, and "
                    "127 beside the game's own counts. false: only the pieces of one thing, drawn one after the other. In-run A/B 1324")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(renut_taa_marks_out, false, "Renut",
                    "Port 1978, a diagnostic: the marks are taken out of the stencil before each draw that asks for a count, as for a draw that cannot be made "
                    "beside them; the picture is to stay the same, shadows too");
REXCVAR_DEFINE_BOOL(renut_taa_marks_check, false, "Renut",
                    "Port 1976, a diagnostic: both the marks and the second draws, compared, in the place of the picture. Green: they agree; red: they do "
                    "not; blue: only the marks say that a thing moves; yellow: only the second draws do; grey: nothing moves by itself");
REXCVAR_DEFINE_BOOL(renut_taa_no_copy, true, "Renut",
                    "Port 1977: with TAA, the pass that makes the new history draws the scene's new picture beside it, into another image of its target's "
                    "size, and the target has that image from then on; the one it had is the next frame's. Off, for a scene laid over another, a split "
                    "screen and dynamic resolution: the picture is copied back out of the history by a pass of its own. In-run A/B 1322");
REXCVAR_DEFINE_BOOL(renut_taa_smaa_else, true, "Renut",
                    "Port 1866: SMAA in the frames TAA cannot run in (a menu, a loading screen, a scene that is not understood: the log says why, "
                    "once). Off: no anti-aliasing in those");

namespace renut::gpu {

bool g_taa_entered = false;

namespace {

fsr3::StateLine g_state_line;

bool TellState(const char *why) {
  return g_state_line.Changed(why) &&
         g_state_line.Tell(why, std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

bool No(const char *why) {
  if (TellState(why))
    RGPU_WARN("[renut] TAA does not run: {}. {} instead", why, REXCVAR_GET(renut_taa_smaa_else) ? "SMAA" : "No anti-aliasing");
  return false;
}

#if defined(PLUME_DEKO3D)

using plume::RenderFormat;
using plume::RenderTextureLayout;

// shaders/host/taa_common.glsli.
struct TaaConstants {
  float lr[4], jit[4], cam[12], dz[4], fil[4], keep[4], his[4], part[4];
  uint32_t til[4];
};
static_assert(sizeof(TaaConstants) == 176 && sizeof(TaaConstants) <= 256);  // (plume's push block)

constexpr RenderFormat kHistory = RenderFormat::R10G10B10A2_UNORM;
constexpr uint32_t kFormats = 3;  // (PlainColour's)
constexpr uint64_t kUnusedFrames = 300;
constexpr uint8_t kAll = uint8_t(plume::RenderColorWriteEnable::ALL);
constexpr uint8_t kColour = uint8_t(plume::RenderColorWriteEnable::RED) | uint8_t(plume::RenderColorWriteEnable::GREEN) |
                            uint8_t(plume::RenderColorWriteEnable::BLUE);  // (the target's alpha stays the game's)

// The passes that make the picture (shaders/host/taa_resolve.glsli).
// Port 1976: from kOwnMarks on the same with marks in the vectors' place.
enum Kind : uint32_t {
  kPlain, kOwn, kReversed, kReversedOwn, kPart, kPartReversed, kOver, kOverReversed,
  kOwnMarks, kReversedOwnMarks, kPartMarks, kPartReversedMarks, kOverMarks, kOverReversedMarks, kKinds
};
constexpr bool IsOver(Kind k) { return k == kOver || k == kOverReversed || k == kOverMarks || k == kOverReversedMarks; }

// A scene's (port 1867).
struct History {
  std::unique_ptr<plume::RenderTexture> texture[2];
  std::unique_ptr<plume::RenderTextureView> view[2];
  std::unique_ptr<plume::RenderFramebuffer> framebuffer[2], target_framebuffer;
  uint32_t slot[2] = {kInvalidDescriptor, kInvalidDescriptor};
  RenderTextureLayout layout[2] = {RenderTextureLayout::UNKNOWN, RenderTextureLayout::UNKNOWN};
  uint32_t width = 0, height = 0;          // the textures' (with dynamic resolution the range's largest)
  uint32_t old_width = 0, old_height = 0;  // the part of them the last frame drew
  float old_area[4] = {0, 0, 1, 1};        // and where in it, of a scene over another (port 1867): elsewhere older frames lie. In parts of the picture
  const HostSurface *target = nullptr;
  uint64_t target_generation = 0;
  uint64_t frame = 0;  // the last it was used in
  uint32_t side = 0;   // the one the last frame wrote
  bool there = false;
  uint64_t made = 0;  // port 1977: another number for each pair of textures, an even one
};
// Port 1971: where the scene laid over another has drawn, a word a tile: the number of the pass that found it there. One for all scenes: each is read
// before the next is written. Whatever a new one has in it does no harm: a tile too many changes no pixel.
struct TileWords {
  std::unique_ptr<plume::RenderBuffer> buffer;
  uint64_t address = 0;
  uint32_t count = 0, pass = 0;
};
constexpr uint32_t kThingsSlot = 6;  // (of the uniform buffers: port 1976, TaaThings)
constexpr uint32_t kTilesSlot = 12;  // (of the storage buffers: fsr3.cpp's; the passes bind what they read)
struct Taa {
  bool failed = false, tiles_failed = false;
  std::unique_ptr<plume::RenderShader> resolve_vs, resolve_ps[kKinds], copy_vs, copy_ps[2], tiles_vs, tiles_ps;
  std::unique_ptr<plume::RenderPipeline> resolve[kKinds], copy[2][kFormats];  // (copy: [1] for a scene laid over another)
  std::unique_ptr<plume::RenderPipeline> tiles, tiles_resolve[kKinds], tiles_copy[kFormats];  // (tiles_resolve: those of a scene laid over another)
  // Port 1977: the image the scene's target gets next (the one it had before), and what draws into it beside a history.
  struct Next {
    bool failed = false;
    DepthImage image;
    struct Into {
      uint64_t image = 0, history = 0;  // DepthImage::generation, History::made (and its side, the lowest bit)
      std::unique_ptr<plume::RenderFramebuffer> framebuffer;
    } into[8];  // (a target whose images go round among its textures has some three; two sides of a history)
    uint32_t last = 0;
  } next;
  std::unique_ptr<plume::RenderPipeline> both[kKinds][kFormats];
  std::unique_ptr<plume::RenderShader> check_ps;            // port 1976, a diagnostic
  std::unique_ptr<plume::RenderPipeline> check[kFormats];
  TileWords tile_words;
  History histories[fsr3::kTracks];
  float rounding = 0.0f;
} g_taa;

int FormatIndex(RenderFormat f) {
  return f == RenderFormat::R8G8B8A8_UNORM ? 0 : f == RenderFormat::B8G8R8A8_UNORM ? 1 : f == RenderFormat::R10G10B10A2_UNORM ? 2 : -1;
}

void DropNextLocked() {
  Taa::Next &x = g_taa.next;
  for (Taa::Next::Into &i : x.into)
    Video::DropFramebufferLocked(i.framebuffer);
  if (x.image.texture)
    RetireDepthImageLocked(x.image);
  x.image = {};
}

void DropLocked(History &t) {
  for (uint32_t i = 0; i < 2; ++i) {
    Video::DropFramebufferLocked(t.framebuffer[i]);
    if (t.slot[i] != kInvalidDescriptor)
      Video::FreeTextureSlotLocked(t.slot[i]);
    t.slot[i] = kInvalidDescriptor;
    if (t.view[i])
      Video::RetireLocked(std::move(t.view[i]));
    if (t.texture[i])
      Video::RetireLocked(std::move(t.texture[i]));
    t.layout[i] = RenderTextureLayout::UNKNOWN;
  }
  Video::DropFramebufferLocked(t.target_framebuffer);
  t.target = nullptr;
  t.width = t.height = 0;
  t.there = false;
}

bool TexturesLocked(VideoState &s, History &t, uint32_t w, uint32_t h) {
  if (t.width == w && t.height == h)
    return true;
  DropLocked(t);
  for (uint32_t i = 0; i < 2; ++i) {
    t.texture[i] = s.device->createTexture(plume::RenderTextureDesc::ColorTarget(w, h, kHistory));
    if (!t.texture[i])
      return false;
    t.texture[i]->setName("renut TAA history");
    t.view[i] = t.texture[i]->createTextureView(plume::RenderTextureViewDesc::Texture2D(kHistory));
    t.slot[i] = t.view[i] ? Video::AllocateTextureSlotLocked() : kInvalidDescriptor;
    if (t.slot[i] == kInvalidDescriptor)
      return false;
    Video::SetTextureSlotLocked(t.slot[i], t.texture[i].get(), t.view[i].get());
    const plume::RenderTexture *colors[1] = {t.texture[i].get()};
    t.framebuffer[i] = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
    if (!t.framebuffer[i])
      return false;
  }
  t.width = w, t.height = h;
  static uint64_t made = 0;
  t.made = made += 2;
  return true;
}

void DropTilesLocked() {
  TileWords &t = g_taa.tile_words;
  if (t.buffer)
    Video::RetireLocked(std::move(t.buffer));
  t.address = t.count = 0;
}

// Those of scenes that are drawn no more (a portrait's, once the talk is over).
void DropUnusedLocked(uint64_t frame) {
  for (History &t : g_taa.histories)
    if (t.width && frame - t.frame > kUnusedFrames) [[unlikely]]
      DropLocked(t);
}

std::unique_ptr<plume::RenderPipeline> PipelineLocked(VideoState &s, const plume::RenderShader *vs, const plume::RenderShader *ps, RenderFormat format,
                                                      uint8_t mask, const char *name, RenderFormat second = RenderFormat::UNKNOWN) {
  if (!vs || !ps)
    return nullptr;
  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = vs;
  desc.pixelShader = ps;
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.renderTargetFormat[0] = format;
  desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
  desc.renderTargetBlend[0].renderTargetWriteMask = mask;
  desc.renderTargetCount = 1;
  if (second != RenderFormat::UNKNOWN) {  // port 1977
    desc.renderTargetFormat[1] = second;
    desc.renderTargetBlend[1] = plume::RenderBlendDesc::Copy();
    desc.renderTargetBlend[1].renderTargetWriteMask = kAll;
    desc.renderTargetCount = 2;
  }
  desc.depthTargetFormat = RenderFormat::UNKNOWN;
  auto pipeline = s.device->createGraphicsPipeline(desc);
  if (pipeline)
    pipeline->setName(name);
  return pipeline;
}

void ShaderLocked(VideoState &s, std::unique_ptr<plume::RenderShader> &to, const uint8_t *bytes, size_t size, const char *name) {
  if (!to)
    to = CreateHostShader(s.device.get(), HostShaderBlob{nullptr, 0, nullptr, 0, bytes, size}, name);
}

bool PipelinesLocked(VideoState &s, Kind kind, RenderFormat target_format) {
  Taa &t = g_taa;
  const auto shader = [&](std::unique_ptr<plume::RenderShader> &to, const uint8_t *bytes, size_t size, const char *name) { ShaderLocked(s, to, bytes, size, name); };
  const bool over = IsOver(kind);
  shader(t.resolve_vs, g_taa_resolve_vs_deko3d, sizeof(g_taa_resolve_vs_deko3d), "taa_resolve_vs");
  shader(t.copy_vs, g_taa_copy_vs_deko3d, sizeof(g_taa_copy_vs_deko3d), "taa_copy_vs");
  if (!t.resolve[kind]) {
    auto &ps = t.resolve_ps[kind];
    switch (kind) {
      case kPlain: shader(ps, g_taa_resolve_ps_deko3d, sizeof(g_taa_resolve_ps_deko3d), "taa_resolve_ps"); break;
      case kOwn: shader(ps, g_taa_resolve_own_ps_deko3d, sizeof(g_taa_resolve_own_ps_deko3d), "taa_resolve_own_ps"); break;
      case kReversed: shader(ps, g_taa_resolve_rev_ps_deko3d, sizeof(g_taa_resolve_rev_ps_deko3d), "taa_resolve_rev_ps"); break;
      case kReversedOwn: shader(ps, g_taa_resolve_rev_own_ps_deko3d, sizeof(g_taa_resolve_rev_own_ps_deko3d), "taa_resolve_rev_own_ps"); break;
      case kPart: shader(ps, g_taa_part_ps_deko3d, sizeof(g_taa_part_ps_deko3d), "taa_part_ps"); break;
      case kPartReversed: shader(ps, g_taa_part_rev_ps_deko3d, sizeof(g_taa_part_rev_ps_deko3d), "taa_part_rev_ps"); break;
      case kOver: shader(ps, g_taa_over_ps_deko3d, sizeof(g_taa_over_ps_deko3d), "taa_over_ps"); break;
      case kOwnMarks: shader(ps, g_taa_marks_ps_deko3d, sizeof(g_taa_marks_ps_deko3d), "taa_marks_ps"); break;
      case kReversedOwnMarks: shader(ps, g_taa_marks_rev_ps_deko3d, sizeof(g_taa_marks_rev_ps_deko3d), "taa_marks_rev_ps"); break;
      case kPartMarks: shader(ps, g_taa_marks_part_ps_deko3d, sizeof(g_taa_marks_part_ps_deko3d), "taa_marks_part_ps"); break;
      case kPartReversedMarks: shader(ps, g_taa_marks_part_rev_ps_deko3d, sizeof(g_taa_marks_part_rev_ps_deko3d), "taa_marks_part_rev_ps"); break;
      case kOverMarks: shader(ps, g_taa_marks_over_ps_deko3d, sizeof(g_taa_marks_over_ps_deko3d), "taa_marks_over_ps"); break;
      case kOverReversedMarks: shader(ps, g_taa_marks_over_rev_ps_deko3d, sizeof(g_taa_marks_over_rev_ps_deko3d), "taa_marks_over_rev_ps"); break;
      default: shader(ps, g_taa_over_rev_ps_deko3d, sizeof(g_taa_over_rev_ps_deko3d), "taa_over_rev_ps"); break;
    }
    t.resolve[kind] = PipelineLocked(s, t.resolve_vs.get(), ps.get(), kHistory, kAll, "renut TAA");
  }
  auto &copy = t.copy[over][FormatIndex(target_format)];
  if (!copy) {
    if (over)
      shader(t.copy_ps[1], g_taa_over_copy_ps_deko3d, sizeof(g_taa_over_copy_ps_deko3d), "taa_over_copy_ps");
    else
      shader(t.copy_ps[0], g_taa_copy_ps_deko3d, sizeof(g_taa_copy_ps_deko3d), "taa_copy_ps");
    copy = PipelineLocked(s, t.copy_vs.get(), t.copy_ps[over].get(), target_format, kColour, "renut TAA copy");
  }
  return t.resolve[kind] && copy;
}

// Port 1977: history 'n' and the target's next image, to be drawn into together; null: the picture is copied back. Nobody else may have to do with the image the
// target has now: no texture that was left in it, and not the display's.
plume::RenderFramebuffer *NextLocked(VideoState &s, Kind kind, const History &h, uint32_t n, const HostSurface &surface) {
  Taa::Next &x = g_taa.next;
  if (x.failed || surface.handed || surface.swap_index >= 0 || &surface == g_pgr3_pending_surface)
    return nullptr;
  const auto no = [&x](const char *what) {
    DropNextLocked();
    x.failed = true;
    RGPU_WARN("[renut] TAA copies the picture back out of its history: {} could not be made", what);
    return nullptr;
  };
  auto &pipeline = g_taa.both[kind][FormatIndex(surface.format)];
  if (!pipeline)
    pipeline = PipelineLocked(s, g_taa.resolve_vs.get(), g_taa.resolve_ps[kind].get(), kHistory, kAll, "renut TAA, both", surface.format);
  if (!pipeline)
    return no("the pass for both");
  DepthImage &image = x.image;
  if (image.texture && (image.host_width != h.width || image.host_height != h.height || image.format != surface.format || image.samples != surface.samples))
    DropNextLocked();
  if (!image.texture && !MakeDepthImageLocked(surface, image))
    return no("the image");
  image.format_word = surface.format_word;
  const uint64_t history = h.made | n;
  for (Taa::Next::Into &i : x.into)
    if (i.framebuffer && i.image == image.generation && i.history == history)
      return i.framebuffer.get();
  Taa::Next::Into &i = x.into[x.last++ % std::size(x.into)];
  Video::DropFramebufferLocked(i.framebuffer);
  const plume::RenderTexture *colors[2] = {h.texture[n].get(), image.texture.get()};
  i.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 2, nullptr));
  i.image = image.generation;
  i.history = history;
  return i.framebuffer ? i.framebuffer.get() : no("their target");
}

// Port 1971: what the tiles take: the passes and a word for each tile of a picture of w x h. False: the scene's whole part it is.
bool TilesLocked(VideoState &s, Kind kind, RenderFormat target_format, uint32_t w, uint32_t h) {
  Taa &t = g_taa;
  if (t.tiles_failed)
    return false;
  const auto no = [&t](const char *what) {
    t.tiles_failed = true;
    RGPU_WARN("[renut] TAA of a scene laid over another goes through its whole part of the picture: {} could not be made", what);
    return false;
  };
  ShaderLocked(s, t.tiles_vs, g_taa_tiles_vs_deko3d, sizeof(g_taa_tiles_vs_deko3d), "taa_tiles_vs");
  ShaderLocked(s, t.tiles_ps, g_taa_tiles_ps_deko3d, sizeof(g_taa_tiles_ps_deko3d), "taa_tiles_ps");
  if (!t.tiles)
    t.tiles = PipelineLocked(s, t.copy_vs.get(), t.tiles_ps.get(), kHistory, 0, "renut TAA tiles");  // (in the history's target: no switch; it writes no colour)
  auto &resolve = t.tiles_resolve[kind];
  if (!resolve)
    resolve = PipelineLocked(s, t.tiles_vs.get(), t.resolve_ps[kind].get(), kHistory, kAll, "renut TAA in tiles");
  auto &copy = t.tiles_copy[FormatIndex(target_format)];
  if (!copy)
    copy = PipelineLocked(s, t.tiles_vs.get(), t.copy_ps[1].get(), target_format, kColour, "renut TAA copy in tiles");
  if (!t.tiles || !resolve || !copy)
    return no("the passes of its tiles");
  TileWords &to = t.tile_words;
  const taa::Tiles all = taa::TilesOf(0, 0, int32_t(w), int32_t(h));
  const uint32_t count = uint32_t(all.Wide()) * uint32_t(all.down);
  if (to.count < count) {
    DropTilesLocked();
    to.buffer = s.device->createBuffer(plume::RenderBufferDesc::DefaultBuffer(uint64_t(count) * 4, plume::RenderBufferFlag::STORAGE));
    to.address = to.buffer ? to.buffer->getDeviceAddress() : 0;
    if (!to.address)
      return no("the tiles' buffer");
    to.count = count;
  }
  return true;
}

// (at most four before the first pass: the scene, its depth, the two histories. One that is full is recorded and goes on empty)
struct Layouts {
  plume::RenderTextureBarrier list[8];
  uint32_t count = 0;
  void To(plume::RenderCommandList *cmd, plume::RenderTexture *texture, RenderTextureLayout &layout, RenderTextureLayout to) {
    if (layout == to)
      return;
    if (count == std::size(list)) [[unlikely]]
      Record(cmd);
    list[count++] = plume::RenderTextureBarrier(texture, to);
    layout = to;
  }
  void Record(plume::RenderCommandList *cmd) {
    if (count)
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, list, count);
    count = 0;
  }
};

constexpr uint32_t kLinearInside = kLinearBorderSamplerSlot << 20, kPoint = kPointClampSamplerSlot << 20;

// 'rows': of tiles (taa_tiles_vs), 0: a triangle over all; 'empty': 'part' is cleared to 0 first.
void PassLocked(VideoState &s, uint32_t label, const plume::RenderPipeline *pipeline, const plume::RenderFramebuffer *fb, uint32_t w, uint32_t h,
                const plume::RenderRect &part, std::initializer_list<uint32_t> textures, uint32_t rows = 0, bool empty = false) {
  gpu_profile::Mark(s, label);
  gpu_profile::CountDraw(s, label);
  plume::RenderCommandList *cmd = s.command_list;
  cmd->setFramebuffer(fb);
  if (empty)
    cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f), &part, 1);
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(w), float(h)));
  cmd->setScissors(part);
  cmd->setPipeline(pipeline);
  banjo::renut_gpu::record::BindFragmentTextures(cmd, 0, textures.begin(), uint32_t(textures.size()));
  cmd->drawInstanced(rows ? rows * 6 : 3, 1, 0, 0);
}

// Port 1976, renut_taa_marks_check: over what the passes made (whose constants are still bound).
[[gnu::cold]] void CheckMarksLocked(VideoState &s, RenderFormat format, const plume::RenderFramebuffer *fb, uint32_t w, uint32_t h, const plume::RenderRect &part,
                                    std::initializer_list<uint32_t> textures) {
  Taa &t = g_taa;
  ShaderLocked(s, t.check_ps, g_taa_marks_check_ps_deko3d, sizeof(g_taa_marks_check_ps_deko3d), "taa_marks_check_ps");
  auto &pipeline = t.check[FormatIndex(format)];
  if (!pipeline)
    pipeline = PipelineLocked(s, t.copy_vs.get(), t.check_ps.get(), format, kColour, "renut TAA marks check");
  static const uint32_t kCheck = gpu_profile::Label("TAA marks check");
  if (pipeline)
    PassLocked(s, kCheck, pipeline.get(), fb, w, h, part, textures);
}

#endif

}  // namespace

bool TaaPossible() {
#if defined(PLUME_DEKO3D)
  return IsDeko3D() && !Fsr3Chosen();
#else
  return false;
#endif
}

void TaaLeaveSlowLocked() {
  g_taa_entered = false;
#if defined(PLUME_DEKO3D)
  fsr3::SetUseLocked({});
  if (!Fsr3Chosen()) {
    fsr3::SetLiveLocked(false);
    fsr3::ObjectsDropLocked();
  }
  for (History &t : g_taa.histories)
    DropLocked(t);
  DropNextLocked();
  DropTilesLocked();
#endif
}

bool TaaRunLocked(HostSurface *surface, TaaOther &other) {
#if defined(PLUME_DEKO3D)
  VideoState &s = State();
  Taa &t = g_taa;
  if (!TaaPossible() || !surface || surface->depth || !surface->texture || !s.command_list)
    return No("this back end has no passes for it");
  taa::Settings settings;
  settings.frames = REXCVAR_GET(renut_taa_frames);
  settings.motion = REXCVAR_GET(renut_taa_motion);
  settings.ghosting = REXCVAR_GET(renut_taa_ghost_removal);
  settings.flicker = REXCVAR_GET(renut_taa_flicker);
  settings.sharpness = REXCVAR_GET(renut_taa_sharpness);
  settings.jitter = REXCVAR_GET(renut_taa_jitter);
  const taa::Shares shares = taa::SharesOf(settings);
  g_taa_entered = true;
  renut::gpu::stage_round::ApplyMarks();
  const bool check = REXCVAR_GET(renut_taa_marks_check);
  fsr3::SetUseLocked({"TAA", shares.jitter, REXCVAR_GET(renut_taa_objects), REXCVAR_GET(renut_taa_every_scene),
                      check || (REXCVAR_GET(renut_taa_marks) && banjo::renut_gpu::g_ab_off_plain != 1321), check,
                      REXCVAR_GET(renut_taa_marks_shadows) && banjo::renut_gpu::g_ab_off_plain != 1323, REXCVAR_GET(renut_taa_marks_out),
                      REXCVAR_GET(renut_taa_marks_together) && banjo::renut_gpu::g_ab_off_plain != 1324});
  fsr3::SetLiveLocked(true);
  if (t.failed)
    return No("its passes could not be made");
  if (surface->samples != plume::RenderSampleCount::COUNT_1)
    return No("the picture is multisampled");
  if (FormatIndex(surface->format) < 0)
    return No("the picture is not in 8 or 10 bits a channel");
  const uint32_t w = surface->scale.Size(surface->width), hh = surface->scale.Size(surface->height);
  if (w < 64 || hh < 64)
    return No("the picture is too small");
  // With dynamic resolution the textures have the size of the range's largest picture, and each frame draws into a part of them.
  const fsr3::Extent most = fsr3::MostSizeLocked(*surface);
  const uint32_t tw = std::max(w, most.width), th = std::max(hh, most.height);
  const fsr3::Scene scene = most.width ? fsr3::TakeSceneLocked(surface, w, hh, tw, th, true) : fsr3::TakeSceneLocked(surface, w, hh, w, hh, false);
  if (scene.other) {  // (the frame's main scene has the history: counted in the 10 s line)
    other.other = true;
    if (scene.area.Texels() * 2 < int64_t(w) * hh) {  // (a part of the picture, a portrait's; a whole second scene would be the main one's double)
      other.area[0] = scene.area.left, other.area[1] = scene.area.top;
      other.area[2] = scene.area.right, other.area[3] = scene.area.bottom;
    }
    return false;
  }
  if (scene.why)
    return No(scene.why);
  const uint64_t frame = TextureFrameLocked();
  History &h = t.histories[scene.track];
  const bool reversed = scene.terms.y > 0.0f;
  const uint32_t objects_slot = REXCVAR_GET(renut_taa_objects) ? fsr3::ObjectMotionSlotLocked(scene.depth, scene.serial) : kInvalidDescriptor;  // port 1344
  const fsr3::MarksRead marks = fsr3::MarksReadLocked(scene);  // port 1976
  const bool marked = marks.slot != kInvalidDescriptor && marks.things && scene.marks == fsr3::MarksTrial::Way::kMarks;
  const bool own = marked || objects_slot != kInvalidDescriptor;
  // (the cheap ones: one camera, and the history fills its texture)
  const bool whole = scene.part_count == 1 && w == tw && hh == th && h.old_width == (h.there ? w : h.old_width) && h.old_height == (h.there ? hh : h.old_height);
  const Kind kind = marked       ? scene.over ? reversed ? kOverReversedMarks : kOverMarks
                                   : !whole   ? reversed ? kPartReversedMarks : kPartMarks
                                   : reversed ? kReversedOwnMarks
                                              : kOwnMarks
                    : scene.over ? reversed ? kOverReversed : kOver
                    : !whole   ? reversed ? kPartReversed : kPart
                    : reversed ? own ? kReversedOwn : kReversed
                               : own ? kOwn : kPlain;
  if (!PipelinesLocked(s, kind, surface->format) || !TexturesLocked(s, h, tw, th)) {
    t.failed = true;
    return No("its passes could not be made");
  }
  h.frame = frame;
  DropUnusedLocked(frame);
  if (!scene.taken && scene.depth->restore_held)  // (port 1262: what it is to hold is put there at its first use)
    DepthRestoreHeldEndLocked(scene.depth, false);
  const uint32_t color_slot = SurfaceSampleSlotLocked(surface);
  const uint32_t depth_slot = scene.taken ? DepthImageViewSlotLocked(scene.taken->texture.get(), scene.taken->format, scene.taken->views, {})
                                          : SurfaceSampleSlotLocked(scene.depth);
  if (color_slot == kInvalidDescriptor || depth_slot == kInvalidDescriptor)
    return No("a target cannot be read");
  const uint32_t r = h.side, n = 1 - r;
  plume::RenderFramebuffer *const both = whole && !scene.over && !check && REXCVAR_GET(renut_taa_no_copy) && banjo::renut_gpu::g_ab_off_plain != 1322
                                             ? NextLocked(s, kind, h, n, *surface) : nullptr;  // port 1977
  if (!both && (h.target != surface || h.target_generation != surface->generation || !h.target_framebuffer)) {
    const plume::RenderTexture *colors[1] = {surface->texture.get()};
    Video::DropFramebufferLocked(h.target_framebuffer);
    h.target_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(colors, 1, nullptr));
    h.target = surface;
    h.target_generation = surface->generation;
    if (!h.target_framebuffer)
      return No("the scene's target could not be bound");
  }

  const auto put = [](float (&to)[4], float x, float y, float z, float u) { to[0] = x, to[1] = y, to[2] = z, to[3] = u; };
  t.rounding += 0.61803398875f;
  t.rounding -= std::floor(t.rounding);
  const bool by_area = scene.over && scene.part_count == 1;
  const bool by_tiles = by_area && taa::TilesPay(scene.area.Texels()) && REXCVAR_GET(renut_taa_over_tiles) && banjo::renut_gpu::g_ab_off_plain != 1318 &&
                        TilesLocked(s, kind, surface->format, tw, th);  // port 1971
  const taa::Tiles tiles = by_tiles ? taa::TilesOf(scene.area.left, scene.area.top, scene.area.right, scene.area.bottom) : taa::Tiles{};
  t.tile_words.pass += by_tiles;
  const float jx = scene.jitter[0] / float(w), jy = scene.jitter[1] / float(hh);
  const auto constants_of = [&](const fsr3::Scene::Part &part) {  // (one, or each of a split screen's: port 1867)
    const bool fresh = part.fresh || !h.there;                    // (a cut, the first frame: nothing is taken from the history)
    static constexpr float kNowhere[12] = {0, 0, 0, -9, 0, 0, 0, -9, 0, 0, 0, 1};
    TaaConstants k{};
    put(k.lr, float(w) / float(tw), float(hh) / float(th), 1.0f / float(w), 1.0f / float(hh));
    put(k.jit, jx, jy, scene.over ? scene.far_depth : marks.cleared_to, 0.0f);
    std::memcpy(k.cam, fresh ? kNowhere : part.rows, sizeof(k.cam));
    const float wide = shares.box * 0.31622777f;  // (the pass has ten times the variance: sqrt(1 / 10))
    put(k.dz, k.cam[2] + jx * k.cam[10], k.cam[6] + jy * k.cam[10], k.cam[10], wide * (1.0f + shares.still_box));
    const std::array<float, 5> f = taa::Filter(scene.jitter[0], scene.jitter[1], taa::SharpenOf(shares, part.motion));
    put(k.fil, (f[1] + f[2] + f[3] + f[4]) * 0.25f - 0.2f, (f[1] - f[2]) * 0.5f, (f[3] - f[4]) * 0.5f, (t.rounding - 0.5f) / 1023.0f);
    put(k.keep, 0.5f * float(w), fresh ? 0.0f : 1.0f - shares.still, fresh ? 0.0f : shares.moving - shares.still, wide * shares.still_box);
    const float ow = float(fresh ? w : h.old_width), oh = float(fresh ? hh : h.old_height);
    put(k.his, ow / float(tw), oh / float(th), (ow - 0.5f) / float(tw), (oh - 0.5f) / float(th));
    float a[4] = {float(part.left) / float(w), float(part.top) / float(hh), float(part.right) / float(w), float(part.bottom) / float(hh)};
    if (by_area && !fresh)
      std::copy(std::begin(h.old_area), std::end(h.old_area), a);
    const float across = 1.0f / (a[2] - a[0]), down = 1.0f / (a[3] - a[1]);
    put(k.part, across, down, across * 0.5f * (a[0] + a[2]), down * 0.5f * (a[1] + a[3]));
    k.til[0] = uint32_t(tiles.x), k.til[1] = uint32_t(tiles.y), k.til[2] = uint32_t(tiles.Wide()) | uint32_t(tiles.down) << 16;
    k.til[3] = t.tile_words.pass;
    return k;
  };

  static const uint32_t kResolve = gpu_profile::Label("TAA"), kCopy = gpu_profile::Label("TAA copy"),
                        kOverResolve = gpu_profile::Label("TAA of a scene over it"), kOverCopy = gpu_profile::Label("TAA of a scene over it, copy"),
                        kOverTiles = gpu_profile::Label("TAA of a scene over it, tiles");
  const uint32_t resolve_label = scene.over ? kOverResolve : kResolve;
  gpu_profile::Mark(s, by_tiles ? kOverTiles : resolve_label);
  if (own && !marked && scene.over)
    fsr3::ObjectMotionCoverLocked(scene.area);  // port 1973
  plume::RenderCommandList *cmd = s.command_list;
  Layouts l;
  l.To(cmd, surface->texture.get(), surface->layout, RenderTextureLayout::SHADER_READ);
  if (scene.taken)
    l.To(cmd, scene.taken->texture.get(), scene.taken->layout, RenderTextureLayout::SHADER_READ);
  else
    l.To(cmd, scene.depth->texture.get(), scene.depth->layout, RenderTextureLayout::SHADER_READ);
  // (In the first frame or after a cut the pass reads the old history too, beside the picture: kNowhere.)
  l.To(cmd, h.texture[r].get(), h.layout[r], RenderTextureLayout::SHADER_READ);
  l.To(cmd, h.texture[n].get(), h.layout[n], RenderTextureLayout::COLOR_WRITE);
  if (both)
    l.To(cmd, t.next.image.texture.get(), t.next.image.layout, RenderTextureLayout::COLOR_WRITE);
  l.Record(cmd);
  fsr3::MarksEndLocked(scene, marks);
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  const auto rect_of = [&](const fsr3::Scene::Part &part) {
    return by_area ? plume::RenderRect(scene.area.left, scene.area.top, scene.area.right, scene.area.bottom)
                   : plume::RenderRect(part.left, part.top, part.right, part.bottom);
  };
  if (marks.slot != kInvalidDescriptor)
    banjo::renut_gpu::record::BindUniform(cmd, kThingsSlot, marks.address, fsr3::kMarksUniformBytes);
  const uint32_t fourth = (marked ? marks.slot : own ? objects_slot : kNullTextureSlot) | kPoint;
  // (no draw moved by itself: the fourth texture is read by taa_part_ps and taa_over_ps alone then, and says of no pixel that it did: 0)
  for (uint32_t i = 0; i < scene.part_count; ++i) {
    const TaaConstants k = constants_of(scene.parts[i]);
    cmd->setGraphicsPushConstants(0, &k, 0, sizeof(k));
    if (by_tiles) {  // port 1971 (one part: by_area)
      const taa::Halves look = taa::HalvesOf(scene.area.left, scene.area.top, scene.area.right, scene.area.bottom);
      banjo::renut_gpu::record::BindStorage(cmd, kTilesSlot, t.tile_words.address, t.tile_words.count * 4);
      PassLocked(s, kOverTiles, t.tiles.get(), h.framebuffer[n].get(), w, hh, plume::RenderRect(look.left, look.top, look.right, look.bottom),
                 {depth_slot | kPoint});
      // (a buffer's: it holds back the vertices too, which are to read it)
      const plume::RenderBufferBarrier found(t.tile_words.buffer.get(), plume::RenderBufferAccess::READ);
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, &found, 1, nullptr, 0);
    }
    PassLocked(s, resolve_label, by_tiles ? t.tiles_resolve[kind].get() : both ? t.both[kind][FormatIndex(surface->format)].get() : t.resolve[kind].get(),
               both ? both : h.framebuffer[n].get(), w, hh, rect_of(scene.parts[i]),
               {color_slot | kPoint, depth_slot | kPoint, h.slot[r] | kLinearInside, fourth}, uint32_t(tiles.down),
               by_tiles);
  }
  if (both) {  // (the history is asked for by the next frame's pass)
    SwapDepthImageLocked(*surface, t.next.image);
    surface->pp_strip = t.next.image.pp_strip = 0;  // (ssasr_handover_pingpong: no part of either is known)
  } else {
    l.To(cmd, h.texture[n].get(), h.layout[n], RenderTextureLayout::SHADER_READ);
    l.To(cmd, surface->texture.get(), surface->layout, RenderTextureLayout::COLOR_WRITE);
    l.Record(cmd);
  }
  for (uint32_t i = 0; !both && i < scene.part_count; ++i)
    PassLocked(s, scene.over ? kOverCopy : kCopy, (by_tiles ? t.tiles_copy[FormatIndex(surface->format)] : t.copy[scene.over][FormatIndex(surface->format)]).get(),
               h.target_framebuffer.get(), w, hh, rect_of(scene.parts[i]), {h.slot[n] | kPoint}, uint32_t(tiles.down));
  if (check && marks.slot != kInvalidDescriptor && objects_slot != kInvalidDescriptor)
    CheckMarksLocked(s, surface->format, h.target_framebuffer.get(), w, hh, rect_of(scene.parts[0]),
                     {h.slot[n] | kPoint, depth_slot | kPoint, objects_slot | kPoint, marks.slot | kPoint});
  h.side = n;
  h.there = true;
  h.old_width = w, h.old_height = hh;
  if (by_area) {
    const float area[4] = {float(scene.area.left) / float(w), float(scene.area.top) / float(hh), float(scene.area.right) / float(w),
                           float(scene.area.bottom) / float(hh)};
    std::copy(std::begin(area), std::end(area), h.old_area);
  }
  fsr3::RanLocked();
  ++surface->writes;  // banjo_renut_resolve_skip: the target changed
  if (scene.over)
    return true;
  if (TellState(nullptr))
    RGPU_INFO("[renut] TAA runs, {}x{}{}: {} frames, motion {} %, ghost removal {} %, flicker {} %, sharpness {} %, jitter {} %", w, hh,
              most.width ? " of dynamic resolution's range" : "", settings.frames, settings.motion, settings.ghosting, settings.flicker,
              settings.sharpness, settings.jitter);
  return true;
#else
  (void)surface;
  (void)other;
  return No("this back end has no passes for it");
#endif
}

}  // namespace renut::gpu

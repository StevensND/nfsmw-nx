/**
 * @file    gpu/render/graphics_options.cpp
 */
#include "renut_engine/gpu/render/graphics_options.h"

#include <atomic>
#include <cstdlib>
#include <string>

#include <rex/cvar.h>
#include <rex/latched_switch.h>
#include <rex/types.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/guest/widescreen.h"
#include "renut_engine/gpu/render/format.h"
#include "renut_engine/gpu/render/half_target_rule.h"  // port 1190
#include "renut_engine/gpu/render/offscreen_scale_rule.h"  // port 835
#include "renut_engine/gpu/render/surfaces.h"  // port 1190: GameFrameLines
#include "renut_engine/gpu/log.h"

REXCVAR_DEFINE_STRING(renut_shadow_resolution, "Resolution", "Nuts&Bolts/Graphics",
                      "Shadow map resolution, as a multiple of the console's: Resolution follows "
                      "renut_resolution; 1x is the console's; 2x, 3x and 4x are sharper.")
    .allowed({"Resolution", "1x", "2x", "3x", "4x"});

REXCVAR_DEFINE_STRING(renut_ambient_occlusion, "Half", "Nuts&Bolts/Graphics",
                      "Ambient occlusion (SSAO) resolution: Half the screen's, as on the console, "
                      "or Full.")
    .allowed({"Half", "Full"});

// rr6-nx (2026-11-22): one switch for each mode
// (banjo_renut_dynamic_resolution_handheld / _docked, the game menu's rows); this one, the switch for both before, still
// sets both when a toml sets it and they are not set themselves (DynamicModeOn).
REXCVAR_DEFINE_BOOL(banjo_renut_dynamic_resolution, false, "Nuts&Bolts/Graphics",
                    "Dynamic resolution for both modes (2026-10-28, the user's request), the switch before "
                    "banjo_renut_dynamic_resolution_handheld / _docked (2026-11-22): set in a toml, it sets both of "
                    "them, unless the toml sets them too. Not set: they decide")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_dynamic_resolution_handheld, false, "Nuts&Bolts/Graphics",
                    "Dynamic resolution in handheld mode (not pixel-identical while it acts; off by default, the "
                    "user's choice of 2026-11-22): the 3D image between banjo_renut_dynamic_handheld_low and _high (in "
                    "place of banjo_renut_render_height_handheld, the fixed handheld resolution): lower while the "
                    "GPU's time a frame is above banjo_renut_dynamic_gpu_ms, higher again when the next height would "
                    "fit. On deko3d from the next frame (the game menu's row); on the PC's back ends read at start, and "
                    "one end of the range must be 720 lines there");
REXCVAR_DEFINE_BOOL(banjo_renut_dynamic_resolution_docked, true, "Nuts&Bolts/Graphics",
                    "Dynamic resolution in docked mode (not pixel-identical while it acts; on by default, 972 to 1080 "
                    "lines, the user's choice of 2026-11-22): the 3D image between banjo_renut_dynamic_docked_low and "
                    "_high (in place of banjo_renut_render_height_docked, the fixed docked resolution), as "
                    "banjo_renut_dynamic_resolution_handheld does in handheld mode");
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_handheld_low, 540, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution_handheld: the handheld range's low height (a multiple of 9)")
    .range(360, 1080)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_handheld_high, 720, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution_handheld: the handheld range's high height")
    .range(360, 1080)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_docked_low, 972, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution_docked: the docked range's low height (972 = 1728x972 by default, "
                     "the user's choice of 2026-11-22; 720 before)")
    .range(360, 1080)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_docked_high, 1080, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution_docked: the docked range's high height (a multiple of 9; 1080 is the "
                     "docked display's own size, 900 before night_gpu5)")
    .range(360, 1080)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_steps, 4, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution (night_gpu5, the user's request): heights between each range's low "
                     "and high, evenly spaced (multiples of 36: 576 612 648 684 handheld 540-720; 1008 1044 docked "
                     "972-1080); the "
                     "GPU's time picks the highest that fits. 0: only the two ends")
    .range(0, 8)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx (2026-11-09): each mode's grid of heights (a multiple of 9:
// whole host pixels across the 1280-wide screen). 36 (banjo's) is whole pixels at 320x180 too; 18 at 640x360, and a
// quarter-size target's edge then rounds to the nearest pixel (RenderScale::Coord), half a pixel off at most.
// vivapinata-nx (2026-11-12, the owner: 6 steps, then "Yes, port the grid"): 540-720 has room for only 4 heights on 36
// lines; Viva's built-in settings take 18 handheld (app/vivapinata_switch_defaults.toml).
REXCVAR_DEFINE_INT32(sasrt_dynamic_lines_handheld, 36, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution: the handheld steps are multiples of this many lines (9 to 72, a "
                     "multiple of 9; 36 banjo's; from sasrt-nx)")
    .range(9, 72)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_dynamic_lines_docked, 36, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution: the docked steps are multiples of this many lines (9 to 72, a "
                     "multiple of 9; 36 banjo's; from sasrt-nx)")
    .range(9, 72)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(banjo_renut_dynamic_up_s, 1.0, "Nuts&Bolts/Graphics",
                      "banjo_renut_dynamic_resolution: seconds in a row the high height must be predicted to fit (and "
                      "since the last change) before it is taken again (0.1 to 600; 1 = quick, the user's choice)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-10-28): 34.5 (the user's choice; a decimal key since then), 40 before.
REXCVAR_DEFINE_DOUBLE(banjo_renut_dynamic_gpu_ms, 34.5, "Nuts&Bolts/Graphics",
                      "banjo_renut_dynamic_resolution: the GPU's time a frame (ms, a moving average) above which the low "
                      "height is taken (10 to 200)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_dynamic_test_s, 0, "Nuts&Bolts/Graphics",
                     "banjo_renut_dynamic_resolution test: alternate the two heights every N seconds whatever the load "
                     "(0: by the GPU's time)")
    .range(0, 600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_anisotropy_cap, 0, "Nuts&Bolts/Graphics",
                     "NOT pixel-identical (2026-10-28, GPU block, the user's call): the most anisotropic filtering any "
                     "texture gets: 0 the game's own (as on the Xbox 360), 1 none, 2/4/8 at most that ratio. The "
                     "heaviest shaders read 14-21 textures a pixel; a high ratio multiplies each read. Compare runs "
                     "with and without it (the renderer's GPU ms)")
    .range(0, 16)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(renut_anisotropic_filtering, "Game", "Nuts&Bolts/Graphics",
                      "Anisotropic texture filtering: the game's own, or at least 2x, 4x, 8x or "
                      "16x.")
    .allowed({"Game", "2x", "4x", "8x", "16x"});

#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09): Game in NFSMW, the console's 8 bits (Deko3D-NFSMW never used 16: the Xbox 360's picture).
REXCVAR_DEFINE_STRING(renut_post_process_precision, "Game", "Nuts&Bolts/Graphics",
#else
REXCVAR_DEFINE_STRING(renut_post_process_precision, "High", "Nuts&Bolts/Graphics",
#endif
                      "Precision of the bloom, depth of field and SSAO buffers: Game keeps the "
                      "console's 8 bits (faint glow shows as blobs sliding over dark areas), High "
                      "uses 16 bits.")
    .allowed({"Game", "High"});

// Port 598 (BigTheftNX-4 beta 2, its LU1, U51; console-proven there: the measured luminance 1.0-7.0 at 540/648 lines
// where it was 0): see SurfaceRenderScale.
REXCVAR_DEFINE_BOOL(renut_msaa_view_grid_scale, true, "Renut",
                    "A 4x (2x) colour surface whose sample grid (2x2 / 1x2 pixels a pixel: port 76's sample-grid alias) "
                    "is a post-processing buffer takes that buffer's scale (1x) instead of the scene's, so the alias is "
                    "found at any render scale: below 720 lines (dynamic resolution) or at a docked internal height GTA "
                    "IV's luminance views were resolved from images nothing draws, its measured luminance read 0 and the "
                    "picture washed out white. false: the scene's scale, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 835 (pes13-nx f44d36ae, 2026-12-11, GPL-3.0; sw12's log: "depth target smaller than its colour target (1024x1024 at
// 1.5x, depth 1024x1024 at 1x)" at docked 1080): see offscreen_scale_rule.h. Off by default: it changes the scale of
// targets a game draws (PES 2013: shadows cut and the crowd missing at docked 1080 without it; a game's toml turns it on).
REXCVAR_DEFINE_BOOL(pes13_offscreen_scale, false, "PES13",
                    "A target that is not shaped like the screen (16:9, at least 640x360) takes the shadow maps' scale "
                    "when that is not the resolution's (deko3d: 1x, the console's): the shadow pass's colour target and "
                    "the crowd's atlases; also a multisampled one narrower than the screen (port 2025: a cube face "
                    "beside its levels). false: the 3D's scale, as before. Read at each frame's latch, its targets "
                    "made again when it changes");

// Port 1068 (BAO-NX; asura-nx's tall shape, 2026-12-26): offscreen_scale_rule.h IsLutStrip.
REXCVAR_DEFINE_BOOL(renut_lut_strips_1x, true, "Renut",
                    "Port 1068: a colour target shaped like a strip of colour-grading slices (512x16, 1024x32, 16x512, 32x1024: at "
                    "most 32 pixels one way, at least 256 the other) is drawn at the console's size at any render height: scaled, a "
                    "slice's edge took texels of the one beside it (dark areas turned red below 720 lines). Nothing changes at 720. "
                    "false: the 3D's scale (the tall shape alone at 1x with asura_renut_stacked_resolve_alias), as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1069 (Street12-NX v1.0.0, 2026-12-26): offscreen_scale_rule.h ShadowTakesSceneScale.
REXCVAR_DEFINE_BOOL(renut_shadow_follows_scene, false, "Renut",
                    "Port 1069, deko3d: the shadow maps (512, 768 or 1024 square D24S8, and the 512 square 16_16_FLOAT ones made "
                    "from them) are drawn at the 3D's scale where that is above 720 lines, at the console's size below. Off: not the "
                    "game's picture and more GPU time; for a game that draws a shadow map or probe with a colour target of the "
                    "same size, which takes the 3D's scale and was cut to the depth's (FIFA Street docked). pes13_offscreen_scale is "
                    "the other answer to that: the colour target at 1x. false: 1x, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1190 (mf2_nx, MasaGratoR, 2026-12-19, its mf2_drs_half_buffers_full; 2026-12-26).
REXCVAR_DEFINE_BOOL(renut_half_targets_full, false, "Renut",
                    "While the 3D is drawn below the console's own resolution (dynamic resolution, a low internal height), "
                    "the targets of half its size, colour and depth (640x360 of a 720p game: ambient occlusion, blurs, "
                    "half-size lights), stay at the console's size, as the smaller post-processing buffers already do: "
                    "shaders that step a fixed number of their texels leave noise and a grid of squares when they are drawn "
                    "smaller (Mafia II). Off: it costs GPU time, and only a game with such a pass needs it. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1270 (MPayne3-nx, maafeu, 2026-12-26): offscreen_scale_rule.h IsSquareDepth.
REXCVAR_DEFINE_BOOL(renut_square_depth_1x, false, "Renut",
                    "Port 1270, deko3d: every square depth target is drawn at the console's size at any render height, not only the "
                    "shadow maps the list knows (D24S8 at 512, 768 or 1024): Max Payne 3's 800x800 D24FS8 maps, and its 512x512 one "
                    "under a 16_16_FLOAT target of that size that stays at 1x (scaled, that pass was cut to the depth's size). Off: a "
                    "game that draws a square colour target at the 3D's scale with such a depth would have it cut above 720 lines. "
                    "Nothing changes at 720. false: the 3D's scale, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

namespace {

// D3DFORMAT low bits of D3DFMT_D24S8 (the shadow maps; the scene's depth is
// D24FS8).
constexpr u32 kFormatD24S8 = 22;
// The SSAO targets' EDRAM base (sub_8232E488).
constexpr u32 kAmbientOcclusionEdramBase = 1864;
// The game's screen height (widescreen.h).
constexpr u32 kGuestScreenHeight = 720;

bool IsShadowMap(const d3d::SurfaceDesc &desc, u32 width, u32 height) {
  if (width != height)
    return false;
  if ((u32(desc.Format) & 0x3F) == kFormatD24S8)
    return width == 512 || width == 768 || width == 1024;
  // The local lights' depth, converted for their atlas.
  return !d3d::IsDepthFormat(desc.Format) && width == 512 &&
         GpuColorFormat((u32(desc.ColorInfo) >> 16) & 0xF) == GpuColorFormat::Fmt16_16_Float;
}

bool IsAmbientOcclusion(const d3d::SurfaceDesc &desc, u32 width, u32 height) {
  return !d3d::IsDepthFormat(desc.Format) && width == 640 && height == 360 &&
         (u32(desc.ColorInfo) & 0xFFF) == kAmbientOcclusionEdramBase;
}

// A quarter of the screen or less: the post-processing buffers (depth of
// field and bloom, 320x180 down to 20x11 at 1280x720). Their blurs average a
// few taps 2 of their own texels apart, made for buffers box-downsampled from
// the screen; rendered at a higher scale, the buffers keep detail those taps
// step over, so edges come out as ghost copies rather than blurred.
bool IsPostProcessBuffer(const d3d::SurfaceDesc &desc, u32 width, u32 height) {
  return height * 4 <= kGuestScreenHeight && !d3d::IsDepthFormat(desc.Format) && width * 4 <= GuestScreenWidth();
}

// Half the screen or less, single-sampled, 8_8_8_8: the bloom's bright pass
// (640x360) and the post-processing buffers below it, and the SSAO targets.
bool IsLowPrecisionPostTarget(const d3d::SurfaceDesc &desc) {
  const u32 width = d3d::SurfaceWidth(desc.Size);
  const u32 height = d3d::SurfaceHeight(desc.Size);
  return height * 2 <= kGuestScreenHeight && !d3d::IsDepthFormat(desc.Format) && ((u32(desc.SurfaceInfo) >> 16) & 3) == 0 &&
         GpuColorFormat((u32(desc.ColorInfo) >> 16) & 0xF) == GpuColorFormat::Fmt8_8_8_8 && width * 2 <= GuestScreenWidth();
}

// The options as LatchGraphicsOptionsLocked last read them: the draw path
// asks for every target and sampler of every draw, too often for the
// settings' strings.
struct Latched {
  bool shadow_follows_resolution = true;
  RenderScale shadow_scale;
  bool full_ambient_occlusion = false;
  uint32_t min_anisotropy = 1;
  bool high_precision_post = true;
  bool offscreen_scale = false;  // port 835: pes13_offscreen_scale
};
Latched g_latched;

// Port 1439 (host code round, 2026-12-27): SurfaceRenderScale's own keys, all read at start only: together at its first call
// (each was a static with a guard of its own, five of them on the way of every surface looked up). Under the video lock.
struct ScaleKeys {
  bool read = false;
  bool grid_scale = false, shadow_follows_scene = false, half_targets_full = false;
  bool lut_targets_1x = false, lut_strips_1x = false, square_depth_1x = false;
};
ScaleKeys g_scale_keys;
[[gnu::noinline, gnu::cold]] void ReadScaleKeys() {
  g_scale_keys.grid_scale = REXCVAR_GET(renut_msaa_view_grid_scale);
  g_scale_keys.shadow_follows_scene = REXCVAR_GET(renut_shadow_follows_scene);
  g_scale_keys.half_targets_full = REXCVAR_GET(renut_half_targets_full);
  g_scale_keys.lut_targets_1x = REXCVAR_QUERY(bool, asura_renut_stacked_resolve_alias);
  g_scale_keys.lut_strips_1x = REXCVAR_GET(renut_lut_strips_1x);
  g_scale_keys.square_depth_1x = REXCVAR_GET(renut_square_depth_1x);
  g_scale_keys.read = true;
}
[[gnu::noinline, gnu::cold]] RenderScale OffscreenAtShadowScale(u32 width, u32 height, bool depth) {
  static uint32_t logged = 0;
  if (logged++ < 32)
    RGPU_INFO("[pes13] target {}x{} ({}) at the shadow maps' scale {:.3g}x (pes13_offscreen_scale)", width, height,
              depth ? "depth" : "colour", g_latched.shadow_scale.Factor());
  return g_latched.shadow_scale;
}

} // namespace

uint32_t g_min_anisotropy = 1;

// Port 1699 (host code round, 2026-12-27): atoi, for a text of one or two digits ("4", "16") without the C library's strtol, once a frame.
[[gnu::always_inline]] static inline int SmallNumber(const std::string &text) {
  const size_t n = text.size();
  const uint32_t a = n ? uint32_t(uint8_t(text[0])) - '0' : 10, b = n == 2 ? uint32_t(uint8_t(text[1])) - '0' : 10;
  if (n == 1 && a < 10)
    return int(a);
  if (n == 2 && a < 10 && b < 10)
    return int(a * 10 + b);
  return std::atoi(text.c_str());
}

bool LatchGraphicsOptionsLocked() {
  static bool latched_once = false;  // port 458: the first latch is not a change
  const Latched before = g_latched;
  // banjo-nx (2026-10-18): deko3d draws every target at the console's scale (its shaders are made for 1x, pass scale1
  // of tools/deko3d_glsl_opt.py): shadow maps follow the resolution (1x) and the ambient occlusion is the game's.
  // banjo-nx (2026-10-21, internal resolution): the 3D image at 648p or 900p (and the menus at 1080p docked): the shadow
  // maps stay at the console's size (1x, the game's shadows; not 0.9x), the ambient occlusion the game's.
  if (IsDeko3D()) {
    g_latched.shadow_follows_resolution = false;
    g_latched.shadow_scale = {};
    g_latched.full_ambient_occlusion = false;
  } else {  // (port 1699: the two texts are read where they count)
    const std::string &shadows = REXCVAR_GET(renut_shadow_resolution);
    g_latched.shadow_follows_resolution = shadows == "Resolution" || shadows.empty();
    g_latched.shadow_scale = {};
    if (!g_latched.shadow_follows_resolution)
      RenderScale::FromRatio(uint32_t(std::atoi(shadows.c_str())), 1, g_latched.shadow_scale);
    g_latched.full_ambient_occlusion = REXCVAR_GET(renut_ambient_occlusion) == "Full";
  }
  const int anisotropy = SmallNumber(REXCVAR_GET(renut_anisotropic_filtering));
  g_latched.min_anisotropy = anisotropy >= 2 ? uint32_t(anisotropy) : 1;
  g_min_anisotropy = g_latched.min_anisotropy;  // port 1438: read in line (graphics_options.h)
  g_latched.high_precision_post = REXCVAR_GET(renut_post_process_precision) != "Game";
  g_latched.offscreen_scale = REXCVAR_GET(pes13_offscreen_scale);
  if (latched_once && before.offscreen_scale != g_latched.offscreen_scale)
    RGPU_INFO("[pes13] pes13_offscreen_scale {} from this frame (the targets made again)", g_latched.offscreen_scale);
  const bool changed = latched_once &&
                       (before.offscreen_scale != g_latched.offscreen_scale ||
                        before.shadow_follows_resolution != g_latched.shadow_follows_resolution ||
                        !(before.shadow_scale == g_latched.shadow_scale) ||
                        before.full_ambient_occlusion != g_latched.full_ambient_occlusion ||
                        before.min_anisotropy != g_latched.min_anisotropy ||
                        before.high_precision_post != g_latched.high_precision_post);
  latched_once = true;
  return changed;
}

// Port 1429 (host code round, 2026-12-27): the one use of Times out of line.
[[gnu::cold, gnu::noinline]] static RenderScale TwiceScale(RenderScale scale) { return scale.Times(2); }

RenderScale SurfaceRenderScale(const d3d::SurfaceDesc &desc, RenderScale resolution) {
  const u32 width = d3d::SurfaceWidth(desc.Size);
  const u32 height = d3d::SurfaceHeight(desc.Size);
  if (!g_scale_keys.read) [[unlikely]]
    ReadScaleKeys();
  const ScaleKeys &keys = g_scale_keys;
  if (const u32 msaa = (u32(desc.SurfaceInfo) >> 16) & 3) {
    // Port 598 (BigTheftNX-4's LU1): SampleGridAliasLocked keys the grid's single-sampled target on the scale code, and
    // the post-processing buffers stay at 1x: a view over one (GTA IV's 160x90 and 20x20 luminance views over its
    // 320x180 and 80x45 targets) at the scene's code (4 or 6 below / above 720 lines) never found it. The grid: 2x2
    // pixels a pixel at 4x (msaa 2), 1x2 at 2x (msaa 1), as SampleGridAliasLocked reads the pitch. At code 0 a no-op.
    if (keys.grid_scale && msaa <= 2 && IsPostProcessBuffer(desc, msaa == 2 ? width * 2 : width, height * 2))
      return {};
    if (g_latched.offscreen_scale && !g_latched.shadow_follows_resolution && IsOffscreenMultisampled(width, height, GuestScreenWidth()) &&
        !(IsDeko3D() && ShadowTakesSceneScale(keys.shadow_follows_scene, RenderScale::kNumerators[resolution.code],
                                              RenderScale::kDenominators[resolution.code]))) [[unlikely]]  // port 2025
      return OffscreenAtShadowScale(width, height, d3d::IsDepthFormat(desc.Format));
    return resolution;  // multisampled: the scene's
  }
  const bool depth = d3d::IsDepthFormat(desc.Format);
  // Port 1069 (Street12-NX, 2026-12-26, renut_shadow_follows_scene): with the scene at more than 1x, the shadow maps too.
  const bool shadow_at_scene = IsDeko3D() && ShadowTakesSceneScale(keys.shadow_follows_scene, RenderScale::kNumerators[resolution.code],
                                                                   RenderScale::kDenominators[resolution.code]);
  if (IsShadowMap(desc, width, height))
    return g_latched.shadow_follows_resolution || shadow_at_scene ? resolution : g_latched.shadow_scale;
  // Port 835 (pes13-nx, 2026-12-11): targets not shaped like the screen (pes13_offscreen_scale above).
  if (g_latched.offscreen_scale && !shadow_at_scene && !g_latched.shadow_follows_resolution && !IsScreenShaped(width, height)) [[unlikely]]
    return OffscreenAtShadowScale(width, height, depth);
  if (g_latched.full_ambient_occlusion && IsAmbientOcclusion(desc, width, height)) [[unlikely]]
    return TwiceScale(resolution);
  // A quarter of the screen or less: IsPostProcessBuffer (colour), the console's; and on deko3d a depth target of that size too
  // (banjo-nx, 2026-10-21, package 36z2: a 128x128 one at 0.9x under its 128x128 colour target at 1x cut its draws to 115x115,
  // console log of 36z: ten draws a frame).
  if (height * 4 <= kGuestScreenHeight && (!depth || IsDeko3D()) && width * 4 <= GuestScreenWidth())
    return {};
  // Port 1190 (mf2_nx, renut_half_targets_full above).
  if (keys.half_targets_full && resolution.Factor() < 1.0f && IsHalfFrameTarget(width, height, uint32_t(GameFrameLines())))
    return {};
  // asura-nx (asura_renut_stacked_resolve_alias, textures.cpp): colour-grading LUT targets (e.g. UE3 16x512 tiled
  // stacked-slice resolve target) kept at exact 1x guest texels so the stacked 2D array slice copies align 1:1.
  if (!depth && ((keys.lut_targets_1x && width <= 32 && height >= 256) || (keys.lut_strips_1x && IsLutStrip(width, height))))
    return {};
  // Port 1270 (MPayne3-nx, 2026-12-26): unless the shadow maps go with the scene (port 1069 and the latch above).
  if (IsDeko3D() && !shadow_at_scene && !g_latched.shadow_follows_resolution && IsSquareDepth(keys.square_depth_1x, depth, width, height))
    return {};
  return resolution;
}

plume::RenderFormat SurfaceColorFormat(const d3d::SurfaceDesc &desc) {
  // 16-bit unorm keeps 8-bit's clamping to [0, 1], which the game's blends
  // and shaders were made for.
  if (g_latched.high_precision_post && IsLowPrecisionPostTarget(desc))
    return plume::RenderFormat::R16G16B16A16_UNORM;
  return ColorTargetFormat(GpuColorFormat((u32(desc.ColorInfo) >> 16) & 0xF));
}

// rr6-nx (2026-11-22): banjo_renut_dynamic_resolution, set in a toml, sets both modes' keys that the toml does not set
// (once, at the first call: the renderer's first latch).
// (port 1439: the test in line, the work apart)
static bool g_dynamic_legacy_done = false;
[[gnu::noinline, gnu::cold]] static void TakeDynamicLegacy() {
  g_dynamic_legacy_done = true;
  if (rex::cvar::GetFlagSource("banjo_renut_dynamic_resolution") == rex::cvar::Source::kDefault)
    return;
  const char *on = REXCVAR_GET(banjo_renut_dynamic_resolution) ? "true" : "false";
  for (const char *key : {"banjo_renut_dynamic_resolution_handheld", "banjo_renut_dynamic_resolution_docked"}) {
    if (rex::cvar::GetFlagSource(key) == rex::cvar::Source::kDefault)
      rex::cvar::SetFlagByName(key, on);
  }
}
bool DynamicModeOn(bool docked) {
  if (!g_dynamic_legacy_done) [[unlikely]]
    TakeDynamicLegacy();
  return docked ? REXCVAR_GET(banjo_renut_dynamic_resolution_docked)
                : REXCVAR_GET(banjo_renut_dynamic_resolution_handheld);
}
bool DynamicResolutionOn() { return DynamicModeOn(false) || DynamicModeOn(true); }
int32_t DynamicHeight(bool docked, bool high) {
  static const int32_t v[4] = {int32_t(REXCVAR_GET(banjo_renut_dynamic_handheld_low)),
                               int32_t(REXCVAR_GET(banjo_renut_dynamic_handheld_high)),
                               int32_t(REXCVAR_GET(banjo_renut_dynamic_docked_low)),
                               int32_t(REXCVAR_GET(banjo_renut_dynamic_docked_high))};
  return v[(docked ? 2 : 0) + (high ? 1 : 0)];
}
double DynamicUpSeconds() {
  static const double set = double(REXCVAR_GET(banjo_renut_dynamic_up_s));
  static const double v = set < 0.1 ? 0.1 : set > 600.0 ? 600.0 : set;
  return v;
}
double DynamicGpuMs() {
  static const double set = double(REXCVAR_GET(banjo_renut_dynamic_gpu_ms));
  static const double v = set < 10.0 ? 10.0 : set > 200.0 ? 200.0 : set;
  return v;
}
int32_t DynamicTestSeconds() {
  static const int32_t v = int32_t(REXCVAR_GET(banjo_renut_dynamic_test_s));
  return v;
}
int32_t DynamicSteps() {
  static const int32_t v = int32_t(REXCVAR_GET(banjo_renut_dynamic_steps));
  return v < 0 ? 0 : v > 8 ? 8 : v;
}
int32_t DynamicStepLines(bool docked) {  // sasrt-nx (2026-11-09): sasrt_dynamic_lines_handheld / _docked
  static const int32_t h = int32_t(REXCVAR_GET(sasrt_dynamic_lines_handheld));
  static const int32_t d = int32_t(REXCVAR_GET(sasrt_dynamic_lines_docked));
  const int32_t v = (docked ? d : h) / 9 * 9;
  return v < 9 ? 9 : v > 72 ? 72 : v;
}

uint32_t AnisotropyCap() {
  static const int value = int(REXCVAR_GET(banjo_renut_anisotropy_cap));
  return value > 0 ? uint32_t(value) : 0u;
}

} // namespace renut::gpu

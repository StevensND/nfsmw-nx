/**
 * @file    gpu/render/surfaces.cpp
 */
#include "renut_engine/gpu/ssasr_host50.h"  // ssasr-nx (2026-11-26, batch 4)
#include <rex/latched_switch.h>  // port 459
#include "renut_engine/gpu/render/surfaces.h"

#include <algorithm>
#include <atomic>
#include <chrono>  // banjo-nx (2026-10-28): dynamic resolution
#include <cmath>  // port 719: std::isfinite
#include <numeric>
#include <string>
#include "renut_engine/gpu/render/noted_headers.h"  // port 1264 (tested: tools/tests/noted_headers_test.cpp)
#include <unordered_map>
#include <vector>

#include <rex/cvar.h>

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/ultimate.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/render/ask_ahead.h"  // port 1887
#include "renut_engine/gpu/render/dynamic_budget.h"  // port 1215
#include "renut_engine/gpu/render/format.h"
#include "renut_engine/gpu/render/graphics_options.h"
#include "renut_engine/gpu/render/dynamic_spike_rule.h"  // port 1072
#include "renut_engine/gpu/render/dynamic_steps_rule.h"  // port 1077
#include "renut_engine/gpu/render/edram_rows_rule.h"  // port 1074
#include "renut_engine/gpu/render/edram_wipe_rule.h"  // port 1439 (tested: tools/tests/edram_wipe_rule_test.cpp)
#include "renut_engine/gpu/render/surface_trim.h"  // port 1063 (tested: tools/tests/surface_trim_test.cpp)
#include "renut_engine/gpu/render/half_layers.h"       // port 1767
#include "renut_engine/gpu/render/half_target_rule.h"  // port 1190
#include "renut_engine/gpu/render/memo_check.h"  // port 1439 (its counts tested: tools/tests/memo_check_test.cpp)
#include "renut_engine/gpu/render/pass_counts.h"  // port 1620
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/guest/widescreen.h"
#include "renut_engine/gpu/banjo_renut_record.h"  // port 1979
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/sample_grid_rule.h"  // port 2020 (tested: tools/tests/sample_grid_rule_test.py)
#include "renut_engine/gpu/render/sample_count_rule.h"  // port 1974 (tested: tools/tests/sample_count_rule_test.cpp)
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/perf/frame_stats.h"  // sasrt-nx (2026-11-09, sasrt_dynamic_cpu_aware; port 52)
#include "renut_engine/gpu/sasrt_gpu_round.h"  // sasrt-nx (2026-11-09, sasrt_rt_restore_candidates; port 54)
#include <rex/filesystem/devices/host_path_file.h>  // sasrt-nx (2026-11-09; port 58): TrimRangeCache (the governor)
#include <rex/audio/xma/context.h>  // blur-nx 1.0.2 (issue #9): LimitXmaFrameCache (the governor)
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>  // banjo-nx (2026-10-21, from sa2-nx 1.0.3.1): Deko3DSetSwapChainSize
#endif
#if defined(__SWITCH__)
#include <switch.h>
#include <rex/ui/switch_saltynx.h>  // banjo-nx (2026-10-21): the console's mode, Reverse-NX obeyed
#include <threading_switch.h>  // sasrt-nx (2026-11-09; port 58): RexSwitchReleaseSpareStacks (the governor)
#endif

// renut-ultimate (2026-11-16, port 145; tw2de_nx's of 2026-10-22, ON at the user's word: "port the speed ups as on by default").
// Port 174 (from rehatched-nx): see CapturedHeaderVa. Accuracy, so off by default; a game that re-points headers turns it
// on in its toml, with banjo_renut_chain_reuse and banjo_deko3d_scanout_handover off (both read the live header:
// rehatched-nx turned them off for Angry Birds).
// Port 395 (Gears-NX): see MakeUiTarget.
REXCVAR_DEFINE_BOOL(renut_ui_target_keep, true, "Banjo/Renut",
                    "The UI target (the HUD drawn at the display's resolution) kept across the composite target's new "
                    "images while its size, format and samples match (Gears-NX: one made a frame in its cutscenes). "
                    "false: made again for a new image, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_all_surface_headers, false, "Banjo/Renut",
                    "From rehatched-nx: the header of every bound surface (not only those on the stack, "
                    "blur_renut_stack_surface_headers) is kept as the game bound it, with each draw, clear and resolve, "
                    "and the render thread reads that (a game that re-points a heap header between EDRAM views drew to "
                    "the wrong view). Pair it with banjo_renut_chain_reuse and banjo_deko3d_scanout_handover off. "
                    "false: a heap header is read as it is when the render thread gets to it, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_keep_unused_targets, true, "Banjo/Renut",
                    "tw2de_nx: a render target no surface uses any more is kept for 250 ms for a surface that takes the "
                    "same EDRAM view again, instead of being destroyed and made anew (a game that switches one surface "
                    "between two views every frame: tw2de_nx made 8 images a frame, 4 % of a core in the kernel's "
                    "mapping calls). false: retired at once, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1063 (clos2-nx, jetstrike94, 2026-12-26): see SurfaceTrimsLocked below.
REXCVAR_DEFINE_STRING(renut_surface_trim_width, "", "Renut",
                      "Port 1063: render targets made at the width the game uses instead of the width D3D rounded up to whole EDRAM "
                      "tiles (80 pixels at 1x): a list of from:to, as 1040:1024. A resolve of the whole texture is then one of the "
                      "whole target, which the colour and depth hand-overs need to leave out its copy. Only for a size whose extra "
                      "columns nothing reads: a resolve that asks for them ends the trim of that size for the run (a warning in the "
                      "log). Off (empty): a game's own sizes, which renut_diag_formats lists. In-run A/B 863")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(renut_surface_trim_height, "", "Renut",
                      "Port 1063: as renut_surface_trim_width for the height (whole EDRAM tiles of 16 rows): a list of from:to, as "
                      "368:360. Off (empty): the D3D height, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_renut_kept_targets, 24, "Banjo/Renut",
                     "With banjo_renut_keep_unused_targets: how many unused targets are kept at most (the oldest goes)");
// Port 1190 (mf2_nx, MasaGratoR, 2026-12-10, its mf2_kept_targets_by_frame, off there too; 2026-12-26).
REXCVAR_DEFINE_INT32(renut_kept_targets_frames, 0, "Renut",
                     "With banjo_renut_keep_unused_targets: an unused target is kept for this many of the game's frames (8: "
                     "mf2_nx's) instead of 250 ms, which a single stall (a shader compile, a load) outlasts: every kept "
                     "target then went, with what the console's EDRAM would still hold. 0: 250 ms, as before. Off: while a "
                     "game shows no frames nothing is given back. Read at start")
    .range(0, 600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr3-nx (2026-12-03): the internal resolution's heights are for the 3D frame a game draws at 720 lines; a game whose own 3D frame
// is shorter (PGR3: 1024x600, upscaled to 720 like the Xbox 360's scaler) sets its height here, and a chosen height h
// then scales its targets by h / that height, so the menu's 1280x720 gives PGR3 720 lines of 3D (its targets x1.2).
// pgr3-nx (2026-12-03): the 360-1080 limit is on the 3D frame's lines, not on the scale's height (that capped PGR3 at
// x1.5, 900 lines: docked 936 to 1080 all gave 900), and such a game's heights are not rounded to a multiple of 9 (that
// gave 1024x576 578 lines, 1408x792 795): each of the menu's rows is the 3D frame's own lines (1080: PGR3's 1024x600
// targets at 1843x1080, x1.8).
REXCVAR_DEFINE_INT32(banjo_renut_game_3d_height, 720, "Banjo/Renut",
                     "The height of the 3D frame the game draws on the Xbox 360 (720: a 720p game; PGR3: 600): "
                     "banjo_renut_render_height_* (and the dynamic resolution's heights) are the 3D frame's heights "
                     "in lines, its targets scaled by height / this. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
static int32_t Game3DHeight() {
  static std::atomic<int64_t> base_slot{std::numeric_limits<int64_t>::min()};  // port 1178
  const int32_t base = ::rex::LatchedInt(base_slot, [] {
    return std::clamp(int32_t(REXCVAR_GET(banjo_renut_game_3d_height)), 360, 1080);
  });
  return base;
}
// The height the internal resolution scales by (h / 720: render_scale.h's settable codes, the shaders' factor) for a
// chosen 3D height 'want' in lines (the menu's rows, the dynamic resolution's ends), 360 to 1080. A game drawing its 3D
// at 720: a multiple of 9, as before (package 36z2: whole host pixels at every 16:9 size the game uses). Another
// (PGR3, 600): want x 720 / its height to the nearest (a half at most from it, so its frame is want lines exactly:
// RenderScale::Coord); its frame's sizes are not all whole at any of the menu's heights (1024 x 1.2 = 1228.8).
static int32_t ScaleHeightForLines(int32_t want) {
  const int32_t base = Game3DHeight();
  const int32_t lines = std::clamp(want, 360, 1080);
  if (base == 720)
    return std::clamp((lines + 4) / 9 * 9, 360, 1080);
  return int32_t((int64_t(lines) * 720 + base / 2) / base);
}
// The game's 3D frame's lines at scale height h (the logs).
static int32_t LinesForScaleHeight(int32_t h) {
  const int32_t base = Game3DHeight();
  return base == 720 ? h : int32_t((int64_t(h) * base + 360) / 720);
}
REXCVAR_DEFINE_STRING(renut_resolution, "720p", "Nuts&Bolts/Graphics",
                      "Internal render resolution, by its height: 480p, 720p (the game's own), "
                      "1080p, 1440p or 4K (2160 lines). Applies from the next frame.")
    .allowed({"480p", "720p", "1080p", "1440p", "4K"});

// ssasr-nx (2026-11-26, batch 4 #17): CaptureStackHeaders latches it (banjo_renut_tuning.cpp defines it).
REXCVAR_DECLARE(bool, blur_renut_stack_surface_headers);  // banjo_renut_tuning.cpp

// Port 2020 (juiced2-nx, EN07Z, 2026-12-28; render/sample_grid_rule.h): off, the two tests are not made.
REXCVAR_DEFINE_BOOL(renut_sample_grid_checked, true, "Renut",
                    "blur_renut_sample_grid_resolve only where the single-sampled target holds all the samples of the view, "
                    "and not when the view was cleared whole after the last draw into that target (juiced2-nx: vertical "
                    "stripes over a menu's wipe). Closer to the 360. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 429 (Theft4-NX's U18 MAX): a surface rebound with another RB_COLOR_INFO raises the surface epoch.
REXCVAR_DEFINE_BOOL(renut_color_info_epoch, true, "Renut",
                    "A render target bound again with another RB_COLOR_INFO (gamma, colour exponent bias) counts as a "
                    "new surface for the fast draw path's kept answers (Theft4-NX). Exact: only caches are dropped. "
                    "false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 449 (2026-11-30): port 429 raised the surface epoch, which drops
// the kept answers of every surface, at any other RB_COLOR_INFO; what they read of it is the format (bits 16-19: the
// gamma form, the 7e3 and 16-bit fixed-point kinds) and the exponent bias (bits 20-25). A new EDRAM base (bits 0-11)
// alone now keeps them. Counted, the count logged at each power of two and every 65,536.
REXCVAR_DEFINE_BOOL(renut_color_info_epoch_bits, true, "Renut",
                    "renut_color_info_epoch: only a change of the format or exponent bias bits of RB_COLOR_INFO (what "
                    "the fast path's kept answers read) raises the surface epoch, not a new EDRAM base alone. false: "
                    "any change, as port 429")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {
namespace {
uint64_t g_color_info_epoch_bumps = 0;  // port 449 (render thread)
// Port 429 / 449: whether binding 'now' over a surface last bound with 'was' raises the surface epoch (counted).
[[gnu::always_inline]] inline bool ColorInfoEpochChange(u32 was, u32 now) {
  static std::atomic<int8_t> on_latch{0};  // port 459: latched without a guard
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(renut_color_info_epoch)); });
  static std::atomic<int64_t> bits_latch{std::numeric_limits<int64_t>::min()};  // port 459
  const u32 bits = u32(::rex::LatchedInt(bits_latch, [&] { return int32_t(REXCVAR_GET(renut_color_info_epoch_bits) ? 0x03FF0000u : 0xFFFFFFFFu); }));
  if (!on || ((was ^ now) & bits) == 0) [[likely]]
    return false;
  const uint64_t n = ++g_color_info_epoch_bumps;
  if ((n & (n - 1)) == 0 || (n & 0xFFFFu) == 0)
    RGPU_INFO("[renut] renut_color_info_epoch: {} surface epoch raises (a target bound again with another format or "
              "exponent bias; each drops the fast path's kept answers)", n);
  return true;
}
}  // namespace

void ForgetBoundTargetsLocked();  // sasrt-nx (2026-10-20): render/draw.cpp
// (g_surface_epoch, g_framebuffer_epoch: render/draw_epochs.h since port 1600)
// Port 1620 (host code round, 2026-12-27): the kept surfaces' own epoch (SurfaceMemo). g_surface_epoch says that something a draw
// keeps of its targets may be another: an image exchanged (each picture taken at a clear, some six a frame), another gamma bit, the
// frame's end of the redirect to the UI target. None of them changes which target a surface's address and words mean, which is all
// a kept surface answers (the redirect and the RB_COLOR_INFO come after it), but each emptied them all: nearly every bind, clear and
// resolve behind a hand-over looked its surface up again (GetHostSurfaceSlow and four functions under it). This one moves where a
// look-up reads: a target made, retired, unused or grown, a surface's other key, the scale, the options, the tiles' extent, the trims.
constexpr uint64_t &g_lookup_epoch = g_pass_state.lookup_epoch;  // (port 1628: pass_state.h, as the others so written below)
[[gnu::noinline]] static void LookupsChangedLocked() {  // (seldom)
  ++g_surface_epoch;
  ++g_lookup_epoch;
}
// What a draw keeps of its targets may have changed, no look-up's answer.
[[gnu::always_inline]] static inline void TargetsStateChangedLocked() {
  ++g_surface_epoch;
  if (banjo::renut_gpu::g_ab_off_plain == 1120) [[unlikely]]  // A/B 1120
    ++g_lookup_epoch;
}
// (read in line since port 1439, surfaces.h: ResolutionScale, UiScale, InternalHeightsWord)
RenderScale g_resolution_scale;
RenderScale g_ui_scale;
uint32_t g_internal_heights = 720u | 720u << 16;

// Port 1439 (host code round, 2026-12-27): see memo_check.h.
REXCVAR_DEFINE_INT32(renut_memo_check, 0, "Renut",
                     "Test runs: the kept answers for framebuffers, surfaces, resolve destinations, texture slots and samplers "
                     "compared with the whole look-ups they stand for, at each n-th use of a kind (1: at every one). One that "
                     "is not the same is logged once a kind with DIFFERENCE in its line and counted, and the whole look-up's "
                     "answer is used. 0: off. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
uint64_t g_memo_mark = kMemoUnread;
static MemoCounts g_memo_counts;
[[gnu::noinline, gnu::cold]] uint64_t LatchMemoMark() {
  g_memo_counts.every = uint32_t(std::max<int32_t>(REXCVAR_GET(renut_memo_check), 0));
  return g_memo_mark = g_memo_counts.every ? kMemoMark : 0;
}
[[gnu::noinline, gnu::cold]] bool MemoCheckDue(MemoKind kind) { return g_memo_counts.Due(kind); }
[[gnu::noinline, gnu::cold]] void MemoCompare(MemoKind kind, bool same, uint64_t what, uint64_t kept, uint64_t looked_up) {
  char line[kMemoLine];
  const char *const text = line;  // (both lines through one form of the logger)
  if (g_memo_counts.Note(kind, same)) {
    MemoDifferenceText(line, sizeof(line), kind, what, kept, looked_up);
    RGPU_WARN("{}", text);
  }
  if (g_memo_counts.ReportDue()) {
    MemoReportText(line, sizeof(line), g_memo_counts);
    RGPU_INFO("{}", text);
  }
}

namespace {

// Whether ResolutionScale has been latched.
constexpr bool &g_resolution_latched = g_pass_state.resolution_latched;
// sasrt-nx (2026-11-09 night, sasrt_retire_stale_sets; port 58): the 3D's scale before its last change, and the MB of
// render targets at the 3D's own scale (RetireIdleTargetsLocked's walk, every 10 frames; sasrt_dynamic_up_memory).
RenderScale g_prev_resolution_scale;
std::atomic<uint32_t> g_current_set_mb{0};

// banjo-nx (2026-10-21, internal resolution): UiScale, the composite's UI target and this frame's redirect to it, and how
// many frames in a row have had no composite (kMenuFrames of them: menus or loading, drawn at the display's resolution
// whole; from the start too, so the boot logos and title are).
constexpr uint32_t kMenuFrames = 30;
// banjo-nx (2026-10-28, GPU block, banjo_renut_dynamic_resolution): each mode's heights, lowest first (night_gpu5: the
// range's ends and banjo_renut_dynamic_steps between them), how many (0: no range for that mode; set once by
// LatchResolutionScaleLocked), the one in use (an index into the mode's) and the mode it is for.
constexpr int kMaxDynamicSteps = 10;
int32_t g_dynamic_steps[2][kMaxDynamicSteps] = {};
int g_dynamic_count[2] = {0, 0};
std::atomic<int> g_dynamic_step{0};
// rr6-nx (2026-11-22): the in-use mode's step count while its switch is on, 0 while it is off (the latch's, for
// NoteGpuFrameForDynamicResolution).
std::atomic<int> g_dynamic_active{0};
std::atomic<bool> g_dynamic_docked{false};
// banjo-nx (2026-10-28, night_gpu5): the heights render_scale.h's settable codes 4 and 6 hold now ([0] code 4, [1] code
// 6; the shaders read them from InternalHeightsWord), and the frame each was last the render scale. A height other than
// 720 (code 0) and 1080 (code 2) takes the code that holds it, or else the other code than the one in use, whose targets
// go first (CodeForHeightLocked): a range's steps take turns on the two codes.
int32_t g_code_height[2] = {0, 0};
uint64_t g_code_used[2] = {0, 0};
uint64_t g_latches = 0;
struct UiTarget {
  HostSurface *scene = nullptr;  // the composite's target it was made for, and that target's generation then
  uint64_t scene_generation = 0;
  std::unique_ptr<HostSurface> surface;
  bool redirect = false;
};
// The composite's target's, and (made when a draw after the composite tests depth: the menus' 3D icons) the depth
// target's bound with it.
UiTarget g_ui, g_ui_depth;
// 2026-12-18, Katamari; banjo_renut_ui_follow_ps: a final copy's target after the redirect (FollowUiLocked).
UiTarget g_ui_follow;
uint64_t g_ui_follows = 0;
constexpr bool &g_ui_redirects = g_pass_state.ui_redirects;  // port 1439: whether one of the three has its redirect on (one flag for each surface looked up)
void NoteUiRedirects() { g_ui_redirects = g_ui.redirect || g_ui_depth.redirect || g_ui_follow.redirect; }
// (diagnostic, banjo_renut_ui_follow_ps's refusals: how the frame's redirect ended before a final copy, 1 its composite
// target retired, 2 the Swap; and the guest address of the retired one)
uint32_t g_ui_redirect_end = 0;
uint32_t g_ui_redirect_end_va = 0;
}  // namespace
bool DrawLogFrameLocked(uint64_t frame);  // render/draw.cpp (banjo_renut_diag_draw_log_s)
namespace {
// The draw log's frames also log the UI redirect's start, end and banjo_renut_ui_follow_ps's every decision, in order.
bool UiTraceLocked() { return DrawLogFrameLocked(TextureFrameLocked()); }
bool g_composite_seen = false;
uint32_t g_frames_without_composite = kMenuFrames;

struct FramebufferKey {
  const HostSurface *colors[d3d::kMaxRenderTargets] = {};
  uint64_t color_generations[d3d::kMaxRenderTargets] = {};
  const HostSurface *depth = nullptr;
  uint64_t depth_generation = 0;

  bool operator==(const FramebufferKey &o) const {
    uint64_t differ = uint64_t(uintptr_t(depth) ^ uintptr_t(o.depth)) | (depth_generation ^ o.depth_generation);
    for (uint32_t i = 0; i < d3d::kMaxRenderTargets; ++i)
      differ |= uint64_t(uintptr_t(colors[i]) ^ uintptr_t(o.colors[i])) | (color_generations[i] ^ o.color_generations[i]);
    return !differ;
  }
};

struct CachedFramebuffer {
  FramebufferKey key;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
};

// A D3DSurface is a view of EDRAM: its base tile (RB_COLOR_INFO /
// RB_DEPTH_INFO bits 0-11), pitch (RB_SURFACE_INFO bits 0-13) and sample
// count. Surface objects over the same EDRAM with the same layout see the same
// pixels on the GPU, and N&B relies on it: the depth surface its after-effects
// pass binds is a second object over the scene's depth buffer (the character
// holograms test against it), and each hologram renders through surfaces of
// its own at the same EDRAM bases. So host targets belong to the EDRAM view,
// shared by every surface object over it, as long as they also agree on the
// host format and render scale: graphics_options renders some surfaces at
// another scale (the post-processing buffers at 1x), and a view used by
// surfaces of both kinds would otherwise be rebuilt at every switch.
// blur-nx (2026-11-18, the game menu: MSAA at once): msaa_level as taken at this frame's latch (0 before the first);
// part of an MSAA target's key, so a change makes those targets anew at their next use.
constexpr uint32_t &g_msaa_latched = g_pass_state.msaa_latched;

uint64_t TargetKey(const d3d::SurfaceDesc &desc, bool depth, plume::RenderFormat format,
                   RenderScale scale) {
  const u32 info = desc.SurfaceInfo;
  const uint64_t msaa = ((info >> 16) & 3) == 0 ? 0 : ::renut::gpu::MsaaKeyBits(g_msaa_latched);
  return uint64_t(u32(desc.ColorInfo) & 0xFFF) | uint64_t(info & 0x3FFF) << 12 |
         uint64_t((info >> 16) & 3) << 26 | uint64_t(depth) << 28 |
         uint64_t(scale.code & 7) << 29 | uint64_t(u32(format) & 0xFFFFFF) << 32 | msaa << 56;
}

std::unordered_map<uint64_t, std::unique_ptr<HostSurface>> g_targets;
// Port 1439 (host code round, 2026-12-27): the table's targets one after the other, in its order, for the searches of all of
// them (each went from node to node of the table). Made again after an entry has come (GetHostSurfaceSlow) or gone
// (DropTarget).
struct TargetRef {
  uint64_t key;
  HostSurface *target;
};
enum : uint8_t { kListNew, kListOld, kListInCheck };  // (in check: new, and compared at each use, renut_memo_check)
uint8_t g_target_list_old = kListOld;
// One more at each entry that comes to the table or leaves it: what a kept answer of FindTargetLocked is of.
constexpr uint64_t &g_targets_version = g_pass_state.targets_version;
void TargetsChangedLocked() {
  g_target_list_old = kListOld;
  ++g_targets_version;
}
// The table's target of 'key' (null: none, or an entry without one), the last answers kept, "none" too: the table's search divides
// twice and reads four lines.
struct alignas(32) TargetMemo {
  uint64_t key = 0, version = 0;
  HostSurface *target = nullptr;
};
TargetMemo g_target_memo[64];
[[gnu::noinline]] HostSurface *FindTargetInTableLocked(uint64_t key, TargetMemo &memo) {
  const uint64_t mark = MemoMark();
  const bool kept = mark && memo.key == key && memo.version == (g_targets_version ^ mark);  // (renut_memo_check)
  if (kept && !MemoCheckDue(kMemoTarget)) [[unlikely]]
    return memo.target;
  const auto it = g_targets.find(key);
  HostSurface *const target = it != g_targets.end() ? it->second.get() : nullptr;
  if (kept) [[unlikely]]
    MemoCompare(kMemoTarget, memo.target == target, key, MemoWord(memo.target), MemoWord(target));
  memo = {key, g_targets_version ^ mark, target};
  return target;
}
inline HostSurface *FindTargetLocked(uint64_t key) {
  TargetMemo &memo = g_target_memo[(key * 0x9E3779B97F4A7C15ull) >> 58];
  if (memo.key == key && memo.version == g_targets_version) [[likely]]
    return memo.target;
  return FindTargetInTableLocked(key, memo);
}
std::vector<TargetRef> g_target_list;  // (not a static of the function: each reader's code had its guard and what it saves)
// (renut_memo_check) Whether the list is the table's targets, in its order.
[[gnu::noinline, gnu::cold]] bool TargetListSameLocked() {
  size_t n = 0;
  bool same = true;
  for (const auto &[key, target] : g_targets) {
    if (!target)
      continue;
    same = same && n < g_target_list.size() && g_target_list[n].key == key && g_target_list[n].target == target.get();
    ++n;
  }
  same = same && n == g_target_list.size();
  MemoCompare(kMemoTargetList, same, g_targets_version, g_target_list.size(), n);
  return same;
}
[[gnu::noinline]] void MakeTargetListLocked() {
  if (g_target_list_old == kListInCheck && (!MemoCheckDue(kMemoTargetList) || TargetListSameLocked())) [[unlikely]]
    return;
  g_target_list.clear();
  for (const auto &[key, target] : g_targets)
    if (target)
      g_target_list.push_back({key, target.get()});
  g_target_list_old = MemoMark() ? kListInCheck : kListNew;
}
inline const std::vector<TargetRef> &TargetListLocked() {
  if (g_target_list_old) [[unlikely]]
    MakeTargetListLocked();
  return g_target_list;
}
// Surface VA -> its target's key, and how many surfaces use each target.
std::unordered_map<u32, uint64_t> g_surface_keys;
constexpr uint64_t &g_surface_keys_version = g_pass_state.surface_keys_version;  // port 1439: one more at each change of it (SurfaceMemo::keys_version)
std::unordered_map<uint64_t, uint32_t> g_target_users;
// renut-ultimate (2026-11-16, port 145; tw2de_nx's of 2026-10-22, banjo_renut_keep_unused_targets, on by default):
// targets no surface uses any more, kept (by key, with when the last user left) for a surface that takes the same
// view again. tw2de_nx's game rewrote one surface object between two views every frame: each switch retired one
// target and made the other anew, about 8 image creations a frame (250 GPU mappings a second, 4 % of a core in the
// kernel's mapping calls). The console's EDRAM keeps what each view held, so a kept target is also closer to it.
std::unordered_map<uint64_t, int64_t> g_unused_targets;
std::vector<CachedFramebuffer> g_framebuffers;
// banjo-nx (2026-10-19, render-thread proposal 8): the last framebuffers looked up, checked before the search of every
// framebuffer made (a linear search with an 80-byte compare at every draw's BindTargets); emptied whenever a cached
// framebuffer is retired (g_framebuffer_epoch).
struct RecentFramebuffer {
  FramebufferKey key;
  plume::RenderFramebuffer *framebuffer = nullptr;
  uint64_t epoch = 0;
};
// Port 1439 (host code round, 2026-12-27): 64, each key in its own place, where the last four were kept in order (moved at
// each hit, 96 bytes an entry) and a frame of more passes than that searched every framebuffer at each of its changes.
constexpr uint32_t kRecentFramebufferBits = 6;
RecentFramebuffer g_recent_framebuffers[1u << kRecentFramebufferBits];
uint64_t g_next_generation = 1;
// banjo-nx (2026-10-19, banjo_deko3d_depth24): the D3D depth formats each EDRAM depth view has been bound as (1 D24S8,
// 2 D24FS8). The host format is part of a target's key, so a view used as both would get two targets where the console
// has one memory: once a view has been bound as D24FS8, every surface over it takes the 32-bit float format.
std::unordered_map<uint64_t, uint8_t> g_depth_view_formats;
// SetTilingExtentLocked; 0 x 0 when not tiling.
constexpr uint32_t &g_tiling_width = g_pass_state.tiling_width, &g_tiling_height = g_pass_state.tiling_height, &g_tiling_extent = g_pass_state.tiling_extent;

// Port 1063 (clos2-nx, jetstrike94, 2026-12-26; renut_surface_trim_width / _height): a D3D surface's size is its size in the
// EDRAM. Lords of Shadow 2 draws 1024x720 into 1040x720 surfaces and resolves them into 1024x720 textures: nothing reads the 16
// columns past 1024, but no resolve and no clear of the used part was ever a whole one, so none was left in its target's image
// (banjo_deko3d_color_handover, banjo_deko3d_depth_handover) and each was drawn: 7.8 of 32.5 ms of its GPU frame. The host target
// of a listed size is made at the size used. Draws are only cut (a viewport keeps its transform), clears still wipe the EDRAM
// tiles of the D3D rect (draw.cpp ClearD3DExtent), and a target is read by resolves: one that asks for a column or row the trim
// took away ends the trim of that size (SurfaceTrimRefuseLocked). A tiled frame's extent is trimmed by the same lists, its tile
// rects being as wide as the D3D surface. Not guarded, and why the lists are empty by default: a view of another layout over the
// same EDRAM (banjo_renut_edram_carry, blur_renut_edram_inherit, the view carries) that reads those columns.
std::vector<SurfaceTrim> &SurfaceTrimsLocked(bool rows) {
  static const auto parse = [](const std::string &text, uint32_t tile, const char *key) __attribute__((noinline, cold)) {
    std::vector<std::string> rejected;
    std::vector<SurfaceTrim> trims = ParseSurfaceTrims(text, tile, &rejected);
    for (const std::string &r : rejected)
      RGPU_WARN("[renut] {}: '{}' not taken (from:to, less than {} apart, each size once)", key, r, tile);
    for (const SurfaceTrim &t : trims)
      RGPU_INFO("[renut] {}: targets of {} made {}", key, t.from, t.to);
    return trims;
  };
  static std::vector<SurfaceTrim> widths = parse(REXCVAR_GET(renut_surface_trim_width), kSurfaceTrimTileWidth,
                                                 "renut_surface_trim_width");
  static std::vector<SurfaceTrim> heights = parse(REXCVAR_GET(renut_surface_trim_height), kSurfaceTrimTileRows,
                                                  "renut_surface_trim_height");
  return rows ? heights : widths;
}
bool g_surface_trim_on = true;  // (the in-run A/B 863, taken once a frame: its off half has D3D's sizes)
// Port 1439: whether either list has an entry (none by default), -1 before they are read: a size is itself then.
constexpr int8_t &g_surface_trims_any = g_pass_state.surface_trims_any;
[[gnu::noinline]] uint32_t TrimListedSizeLocked(uint32_t size, bool rows) {
  if (g_surface_trims_any < 0)
    g_surface_trims_any = !SurfaceTrimsLocked(false).empty() || !SurfaceTrimsLocked(true).empty();
  return g_surface_trim_on ? TrimmedSurfaceSize(SurfaceTrimsLocked(rows), size) : size;
}
[[gnu::always_inline]] inline uint32_t TrimSurfaceSizeLocked(uint32_t size, bool rows) {
  return g_surface_trims_any == 0 ? size : TrimListedSizeLocked(size, rows);
}

// Drops cached framebuffers that reference 'surface'.
void ForgetFramebuffers(const HostSurface *surface) {
  for (size_t i = 0; i < g_framebuffers.size();) {
    const FramebufferKey &key = g_framebuffers[i].key;
    bool uses = key.depth == surface;
    for (const HostSurface *color : key.colors)
      uses = uses || color == surface;
    if (uses) {
      Video::RetireLocked(std::move(g_framebuffers[i].framebuffer));
      g_framebuffers[i] = std::move(g_framebuffers.back());
      g_framebuffers.pop_back();
      ++g_framebuffer_epoch;
    } else {
      ++i;
    }
  }
}

// Retires the target and everything made over it (deferred past in-flight
// frames).
// banjo-nx (2026-10-19, CPU proposal 8, banjo_renut_cpu_memos): GetHostSurfaceLocked's result per surface VA and the
// three descriptor words it reads, valid while nothing it reads has changed (g_lookup_epoch: bumped by every target
// built, retired, unused or rebound, the resolution scale latched and the tiling extent set).
// The four words of a surface's header its target depends on, two in each register, their bytes as in guest memory: a kept
// answer's test compares them so (it turned each of the four round first).
struct HeaderWords {
  uint64_t info_color = 0, size_format = 0;
  static HeaderWords Of(const d3d::SurfaceDesc *desc) {
    static_assert(offsetof(d3d::SurfaceDesc, SurfaceInfo) == 0 && offsetof(d3d::SurfaceDesc, ColorInfo) == 4 &&
                  offsetof(d3d::SurfaceDesc, Size) == 12 && offsetof(d3d::SurfaceDesc, Format) == 16);
    HeaderWords w;
    std::memcpy(&w.info_color, reinterpret_cast<const u8 *>(desc), 8);
    std::memcpy(&w.size_format, reinterpret_cast<const u8 *>(desc) + 12, 8);
    return w;
  }
};
struct alignas(64) SurfaceMemo {  // (port 1439: one line each)
  // Port 161 (from fnxf_xiii, its note of 2026-11-11 from FNXF XIII-LR): color_info (the EDRAM base) too. A surface
  // object pointed, the same size, pitch and format, at another EDRAM base gave the memo's target of the old base
  // (LR at 1600x900: the scene's tile colour, then its depth's EDRAM for the per-tile depth restore), where the slow
  // path's TargetKey keys on ColorInfo.
  // Port 1439: the header's words two at a time, as they stand in guest memory (HeaderWords).
  HeaderWords words;
  uint64_t epoch = 0;
  HostSurface *surface = nullptr;
  // Port 1439: the key g_surface_keys had for 'va' at that version of it.
  uint64_t key = 0, keys_version = 0;
  u32 va = 0;
  uint32_t size = 0;  // the target's, ExtentWord

  // Second part of port 1620 (host code round, 2026-12-27): the tiles' extent asks one thing of a look-up, that the target covers
  // it (GetHostSurfaceSlow's min_width and min_height). It is another at each BeginTiling and EndTiling, which emptied the memo each
  // time: in a game that draws its scene in tiles every surface was looked up whole two or more times a frame. Asked of the kept
  // answer here; a target too small for the tiles is grown by the whole look-up, as before.
  static uint32_t ExtentWord(uint32_t width, uint32_t height) { return std::min(width, 0x7FFFu) | std::min(height, 0x7FFFu) << 16; }
  [[gnu::always_inline]] bool Holds(u32 surface_va, const HeaderWords &w) const {
    return epoch == g_lookup_epoch && va == surface_va &&
           ((words.info_color ^ w.info_color) | (words.size_format ^ w.size_format)) == 0 &&
           (((size | 0x80008000u) - g_tiling_extent) & 0x80008000u) == 0x80008000u;  // (each half at least the extent's)
  }
};
// banjo-nx (2026-10-19, render-thread proposal 8): 64, indexed by a hash of the VA. sasrt-nx (2026-11-20,
// sasrt_rt3_surface_memo_256; the third render-thread round's #24): 256 (Sonic Transformed's four views' targets and
// resolves, their EDRAM views and the stack headers conflicted in 64); the first 64 alone with the key off.

void FreeDepthViews(std::vector<DepthImage::View> &views) {
  for (DepthImage::View &v : views) {
    if (v.slot != UINT32_MAX && v.slot != kInvalidDescriptor)
      Video::FreeTextureSlotLocked(v.slot);
    Video::RetireLocked(std::move(v.view));
  }
  views.clear();
}

// sasrt-nx (2026-11-09, sasrt_rt_restore_candidates; port 54): moves when a target is built, retired or leaves the table
// (DepthRestoreSourceLocked's candidate lists). An epoch of its own: the surface epoch moves with every re-pointed surface
// and override change. (g_sasrt_table_epoch, defined above the namespace: surfaces.h reads it since port 1439)

}  // namespace
struct SurfaceMemoLines {  // (port 1887: under a name the setters can ask for a line of it by, render/ask_ahead.h)
  SurfaceMemo of[256];
};
static_assert(sizeof(SurfaceMemo) == 64);
SurfaceMemoLines g_surface_memo_lines;
constexpr SurfaceMemo (&g_surface_memo)[256] = g_surface_memo_lines.of;
void SmaaStripsForget(const HostSurface *surface);  // draw.cpp (port 1571)
[[gnu::cold]] HostSurface::~HostSurface() { SmaaStripsForget(this); }
namespace {

// (port 1439: this and the others that run once a target, or when the memory is short, are cold: made for size)
[[gnu::cold]] void RetireTarget(HostSurface &surface) {
  ++g_sasrt_table_epoch;  // sasrt-nx (2026-11-09, sasrt_rt_restore_candidates; port 54)
  // Port 1262 (MPayne3-nx, renut_restore_lazy): a depth target going has no more use for its held restore; a colour
  // target's words are taken by the depth targets that still wait for them.
  if (g_depth_restores_held) [[unlikely]] {
    if (surface.depth) {
      DepthRestoreHeldEndLocked(&surface, true);
    } else {
      for (const auto &[key, target] : g_targets)
        if (target && target->restore_held == &surface)
          DepthRestoreHeldEndLocked(target.get(), !surface.texture || !target->texture);
    }
  }
  // banjo-nx (2026-10-21, internal resolution): the composite's target goes, and its UI target with it.
  for (UiTarget *u : {&g_ui, &g_ui_depth, &g_ui_follow}) {
    if (&surface == u->scene) {
      if (u == &g_ui && u->redirect) {
        g_ui_redirect_end = 1;
        g_ui_redirect_end_va = surface.guest_va;
        if (UiTraceLocked())
          RGPU_INFO("[drawlog] UI redirect off: the composite's target {:08X} retired", surface.guest_va);
      }
      u->scene = nullptr;
      u->redirect = false;
      NoteUiRedirects();
      if (u->surface && u->surface->texture)
        RetireTarget(*u->surface);
    }
  }
  if (half_layers::g_scene) [[unlikely]]
    half_layers::ForgetLocked(&surface);  // port 1767
  if (surface.handed)  // kameo-nx (2026-11-03): colour targets too (banjo_deko3d_color_handover)
    DepthHandOverBeforeRetireLocked(&surface);  // banjo-nx (2026-10-19, banjo_deko3d_depth_handover)
  if (surface.depth) {
    UiDepthPartialBeforeRetireLocked(&surface);  // ssasr-nx (2026-12-01, ssasr_ui_depth_partial)
    CascadeLayersForgetSurfaceLocked(&surface);  // ssasr-nx (2026-12-01, ssasr_cascade_layers)
  }
  if (surface.swap_index >= 0) [[unlikely]]  // port 1546: the swap chain's image stays, the target's own goes
    SwapDepthImageLocked(surface, g_swap_aliases.home[surface.swap_index]);
  FreeDepthViews(surface.handover_views);
  FreeDepthViews(surface.handover_row_views);  // ssasr-nx (2026-11-28, ssasr_handover_pingpong)
  surface.stencil_used = false;
  LookupsChangedLocked();
  ForgetFramebuffers(&surface);
  if (surface.sample_slot != UINT32_MAX)
    Video::FreeTextureSlotLocked(surface.sample_slot);
  surface.sample_slot = UINT32_MAX;
  Video::RetireLocked(std::move(surface.sample_view));
  if (surface.texel_slot != UINT32_MAX && surface.texel_slot != kInvalidDescriptor)  // port 1982
    Video::FreeTextureSlotLocked(surface.texel_slot);
  surface.texel_slot = UINT32_MAX;
  Video::RetireLocked(std::move(surface.texel_view));
  if (surface.stencil_slot != UINT32_MAX && surface.stencil_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(surface.stencil_slot);
  surface.stencil_slot = UINT32_MAX;
  Video::RetireLocked(std::move(surface.stencil_view));
  Video::RetireLocked(std::move(surface.texture));
}

plume::RenderSampleCounts SampleCount(u32 info_word) {
  switch ((info_word >> 16) & 3) {
  case 1:
    return plume::RenderSampleCount::COUNT_2;
  case 2:
    return plume::RenderSampleCount::COUNT_4;
  default:
    return plume::RenderSampleCount::COUNT_1;
  }
}

// Port 1545 (renut_covered_clears): the clears of a colour target without multisampling may wait for its next use: every use of a
// surface's image comes after its move to that layout (TransitionSurfaceLocked, TransitionDepthImageLocked; a row alias: its owner's),
// or is a copy.
[[gnu::cold]] static void HoldColourClears([[maybe_unused]] const HostSurface &surface, [[maybe_unused]] const plume::RenderTexture &image) {
#if defined(PLUME_DEKO3D)
  if (IsDeko3D() && !surface.depth && surface.samples == plume::RenderSampleCount::COUNT_1 && banjo::renut_gpu::Deko3DCoveredClearsOn())
    plume::Deko3DHoldColourClears(&image);
#endif
}

// Port 1974 (8x MSAA): the level 'asked', but 4 where the device has no eight samples (a PC's; the Switch has them), and after a
// target of eight could not be made (their memory: 1920x1080 is 66 MB a colour target and as much or twice that for the depth),
// until the player's level is another one.
bool g_msaa8_refused = false;
[[gnu::cold, gnu::noinline]] static bool EightSamplesHereLocked() {
  static const bool has = [] {
    plume::RenderDevice *device = Video::Device();
    if (!device)
      return false;
    const auto counts = device->getSampleCountsSupported(plume::RenderFormat::R8G8B8A8_UNORM) &
                        device->getSampleCountsSupported(plume::RenderFormat::D32_FLOAT_S8_UINT);
    const bool both = (counts & plume::RenderSampleCount::COUNT_8) != 0;
    RGPU_INFO("[renut] 8x MSAA: {}", both ? "the device has it" : "not on this device: 4x");
    return both;
  }();
  return has;
}
static uint32_t MostSamplesLocked(uint32_t asked) {
  if (asked < 8) [[likely]] {
    g_msaa8_refused = false;
    return asked;
  }
  return g_msaa8_refused || !EightSamplesHereLocked() ? 4u : 8u;
}

// At least 'min_width' x 'min_height' (see SetTilingExtentLocked), at 'scale'.
[[gnu::cold]] bool BuildTarget(HostSurface &surface, const d3d::SurfaceDesc &desc, uint32_t min_width,
                 uint32_t min_height, RenderScale scale) {
  surface.size_word = desc.Size;
  surface.info_word = desc.SurfaceInfo;
  surface.format_word = desc.Format;
  surface.color_info_word = desc.ColorInfo;  // halo3-nx
  surface.width = std::max(TrimSurfaceSizeLocked(d3d::SurfaceWidth(surface.size_word), false), min_width);  // port 1063
  surface.height = std::max(TrimSurfaceSizeLocked(d3d::SurfaceHeight(surface.size_word), true), min_height);
  surface.scale = scale;
  surface.rr_open = surface.rr_live;  // pgr4-nx (A/B 509): a whole union of the old size is not one of this size
  std::fill(std::begin(surface.profile_labels), std::end(surface.profile_labels), UINT32_MAX);
  const uint32_t host_width = surface.scale.Size(surface.width);
  const uint32_t host_height = surface.scale.Size(surface.height);
  surface.depth = d3d::IsDepthFormat(surface.format_word);
  surface.sasrt_fixed16 = !surface.depth && (((u32(desc.ColorInfo) >> 16) & 0xF) == 4u ||
                                             ((u32(desc.ColorInfo) >> 16) & 0xF) == 5u);  // sasrt-nx (2026-10-20)
  surface.samples = SampleCount(surface.info_word);
  bool lowered = false;
  // banjo-nx (2026-10-21, banjo_renut_portrait_msaa_samples, NOT exact, 's call): the small targets the game makes
  // with MSAA (the dialogue portrait's 96 x 96 box, 4x; colour and depth alike, so a framebuffer's attachments still
  // match) with fewer samples: 2 for 2x, 1 single-sampled. The pipelines take the target's sample count; single-sampled,
  // its resolves become copies.
  if (const uint32_t want = banjo::renut_gpu::PortraitMsaaSamples();
      want && uint32_t(surface.samples) > want && surface.width <= 128 && surface.height <= 128) {
    static uint32_t logged = 0;
    if (logged++ < 8)
      RGPU_INFO("Surface {:08X}: {}x{} {} with x{} MSAA made x{} (banjo_renut_portrait_msaa_samples)", surface.guest_va,
                surface.width, surface.height, surface.depth ? "depth" : "colour", u32(surface.samples), want);
    surface.samples = want == 2 ? plume::RenderSampleCount::COUNT_2 : plume::RenderSampleCount::COUNT_1;
    lowered = true;
  }
  // katamari-nx (2026-11-02, msaa_level, the player's setting): the same for every target the game makes with MSAA.
  // 4 is the game's own (nothing changes); 1 and 2 lower a count. Port 1974: 8 raises it, but not one lowered above.
  {
    const uint32_t level = g_msaa_latched ? g_msaa_latched : MostSamplesLocked(banjo::renut_gpu::MsaaLevel());
    const uint32_t made = ::renut::gpu::TargetSamples(uint32_t(surface.samples), lowered ? std::min(level, 4u) : level);
    surface.samples = made == 8   ? plume::RenderSampleCount::COUNT_8
                      : made == 4 ? plume::RenderSampleCount::COUNT_4
                      : made == 2 ? plume::RenderSampleCount::COUNT_2
                                  : plume::RenderSampleCount::COUNT_1;
  }
  if (surface.depth) {
    surface.format = DepthTargetFormat(surface.format_word);  // banjo-nx (2026-10-19, banjo_deko3d_depth24)
    if (banjo::renut_gpu::Depth24On()) {
      // As GetHostSurfaceSlow keys it: a view ever bound as D24FS8 is 32-bit float for every surface over it.
      const auto it = g_depth_view_formats.find(TargetKey(desc, true, plume::RenderFormat::UNKNOWN, scale));
      if (it != g_depth_view_formats.end() && (it->second & 2))
        surface.format = DepthTargetFormat();
    }
    // sasrt-nx (2026-11-11, port 75; its formats batch, row 26: renut_depth_float_no_stencil, a speed trade, off): any
    // float depth target (D24FS8) without a stencil plane, half the bytes. Stencil on it then does nothing (its uses
    // are logged: renut_diag_formats, and draw.cpp's SasrtWarnStencilOnD32f).
    if (banjo::renut_gpu::DepthFloatNoStencilOn() && surface.format == plume::RenderFormat::D32_FLOAT_S8_UINT &&
        (surface.format_word & 0x3F) == u32(GpuTextureFormat::Fmt24_8_Float)) {
      surface.format = plume::RenderFormat::D32_FLOAT;
      static uint32_t logged = 0;
      if (logged++ < 8)
        RGPU_INFO("[formats] depth target {:08X} {}x{} made D32F without stencil (renut_depth_float_no_stencil)",
                  surface.guest_va, surface.width, surface.height);
    }
    // sasrt-nx (2026-11-11, port 75; its formats batch, row 26): only that format's line (D32F is not the depth
    // format either).
    if (surface.format == plume::RenderFormat::D24_UNORM_S8_UINT) {
      static uint32_t logged = 0;
      if (logged++ < 16)
        RGPU_INFO("Depth target {:08X}: {}x{} x{} samples, 24-bit unorm depth with stencil (banjo_deko3d_depth24)",
                  surface.guest_va, surface.width, surface.height, u32(surface.samples));
    }
  } else {
    surface.format = SurfaceColorFormat(desc);
  }
  // sasrt-nx (2026-11-11, port 75; its formats batch, the diagnostic: renut_diag_formats): the first target of each
  // guest format / EDRAM colour format / host format (its size logged, not in the key: its audit's finding 8).
  if (banjo::renut_gpu::DiagFormatsOn()) {
    static std::vector<uint64_t> seen;
    const uint32_t colour_format = (u32(desc.ColorInfo) >> 16) & 0xF;
    const uint64_t key = uint64_t(surface.depth) << 63 | uint64_t(surface.format_word & 0x3F) << 50 |
                         uint64_t(colour_format) << 46 | uint64_t(surface.format) << 32;
    if (seen.size() < 96 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
      seen.push_back(key);
      RGPU_INFO("[formats] {} target {}x{}: guest format {} ({}), EDRAM colour format {}, host format {}",
                surface.depth ? "depth" : "colour", surface.width, surface.height, surface.format_word & 0x3F,
                GpuTextureFormatName(surface.format_word), surface.depth ? -1 : int(colour_format),
                int(surface.format));
    }
  }

  plume::RenderDevice *device = Video::Device();
  const plume::RenderMultisampling multisampling(surface.samples);
  // Sampled too: resolves read them, and so does scan-out of a bound target.
  if (surface.depth) {
    surface.texture = device->createTexture(plume::RenderTextureDesc::DepthTarget(
        host_width, host_height, surface.format, multisampling));
  } else {
    surface.texture = device->createTexture(plume::RenderTextureDesc::ColorTarget(
        host_width, host_height, surface.format, multisampling));
  }
  surface.layout = plume::RenderTextureLayout::UNKNOWN;
  surface.generation = g_next_generation++;
  if (!TextureCreated(surface.texture.get())) {
    surface.texture.reset();
    if (!ReportDeviceLost(device)) {
      RGPU_ERROR("Surface {:08X}: {}x{} {} target creation failed", surface.guest_va,
                 host_width, host_height, surface.depth ? "depth" : "color");
      if (surface.samples == plume::RenderSampleCount::COUNT_8)
        g_msaa8_refused = true;  // port 1974: 4x from the next frame's latch
    }
    return false;
  }
  surface.texture->setName(surface.depth ? "renut depth surface" : "renut color surface");
  HoldColourClears(surface, *surface.texture);  // port 1545
  RGPU_DEBUG("Surface {:08X}: {}x{} (x{:.3g} scale) {} format {} x{} samples", surface.guest_va,
             surface.width, surface.height, surface.scale.Factor(), surface.depth ? "depth" : "color",
             u32(surface.format), u32(surface.samples));
  // sasrt-nx (2026-10-20, sasrt_renut_deko3d_clear_new): a new colour target starts at 0 on deko3d too.
  if (IsDeko3D() && !surface.depth && banjo::renut_gpu::Deko3DClearNewOn()) {
    if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
      HostSurface *self = &surface;
      if (plume::RenderFramebuffer *fb = GetFramebufferLocked(&self, 1, nullptr)) {
        TransitionSurfaceLocked(self, plume::RenderTextureLayout::COLOR_WRITE);
        cmd->setFramebuffer(fb);
        cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
        ForgetBoundTargetsLocked();  // the draw binds its own targets again
      }
    }
  }
  return true;
}

#if defined(PLUME_DEKO3D)
// banjo-nx (2026-10-28, night_gpu5, dynamic resolution steps): the scale of 'height' lines. 720 is code 0 and 1080 code
// 2 (fixed factors); any other height takes the settable code (4 or 6) that holds it, or else the one that is not the
// render scale now (the less recently used when neither is), set to the height here. That code's targets are retired
// first, their size being the old height's: each is built again at the new one at its next use (GetHostSurfaceSlow), as
// a target that grows is. Resolve destinations of the code are made again at their next resolve (textures.cpp, by
// their size). Between two such changes of a code the frame has drawn at the other one, so a resolve texture still of
// the old height and sampled after it has gone two changes without a resolve into it.
RenderScale CodeForHeightLocked(int32_t height) {
  if (height == 720)
    return RenderScale{};
  if (height == 1080)
    return RenderScale{2};
  constexpr uint32_t kCodes[2] = {RenderScale::kHandheldCode, RenderScale::kDockedCode};
  for (int i = 0; i < 2; ++i) {
    if (g_code_height[i] == height) {
      g_code_used[i] = g_latches;
      return RenderScale{kCodes[i]};
    }
  }
  int pick;
  if (g_resolution_scale.code == kCodes[0])
    pick = 1;
  else if (g_resolution_scale.code == kCodes[1])
    pick = 0;
  else
    pick = g_code_used[0] <= g_code_used[1] ? 0 : 1;
  const uint32_t code = kCodes[pick];
  uint32_t retired = 0;
  for (auto &[key, surface] : g_targets) {
    if (surface && surface->texture && surface->scale.code == code) {
      RetireTarget(*surface);
      ++retired;
    }
  }
  const uint32_t g = std::gcd(uint32_t(height), 720u);
  // sasrt-nx (2026-11-12, batch C/D, item C13; port 93): with its factor
  RenderScale::SetRatio(code, uint32_t(height) / g, 720u / g);
  ++g_texture_table_epoch;  // port 1624: a kept resolve destination of the code has the old size
  const int32_t old_height = g_code_height[pick];
  g_code_height[pick] = height;
  g_code_used[pick] = g_latches;
  g_internal_heights = pick == 0 ? (g_internal_heights & 0xFFFF0000u) | uint32_t(height)
                                 : (g_internal_heights & 0xFFFFu) | uint32_t(height) << 16;
  LookupsChangedLocked();
  RGPU_INFO("[renut] dynamic resolution: code {} now {} lines ({} targets of its {} lines made again at their next use)",
            code, height, retired, old_height);
  return RenderScale{code};
}
#endif

} // namespace

// sasrt-nx (2026-11-09; port 58; SASRT: "feel free to improve our memory management ... 4 player mode will probably be
// memory intensive"; its docked race kept 278 MB of render targets after it went back to handheld at 1x, and a test at
// 1.5x in handheld ran the heap out at 35 MB free): a target is keyed by its scale too (TargetKey), so every scale the
// game has drawn at keeps its own set (the 1x one, 1080's, and the settable codes' heights) until its code is
// re-pointed. Now a target of neither the 3D's scale nor the HUD's, not looked up (GetHostSurfaceLocked,
// FindHostSurfaceLocked) for sasrt_retire_idle_targets_frames frames, is released: made again at its next use as a
// re-pointed code's targets are (GetHostSurfaceSlow builds a slot whose texture is gone; what it held then is what a
// scale change gives anyway: the other scale's set never carried the frame's content). Targets the frame uses at another
// scale (post-processing buffers at 1x) are looked up every frame and stay. A released target is no generation's
// (SurfaceByGenerationLocked), so an alias or a restore candidate of it lapses as for any retired one.
REXCVAR_DEFINE_BOOL(sasrt_memory_emergency, true, "SASRT/Graphics",
                    "When plume could not make a texture or a memory block, the next frame frees what it can at once "
                    "(other scales' targets unused for 4 frames, the governor's critical actions for its next three "
                    "looks, dynamic resolution a step down) instead of waiting for the governor's next look")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
std::atomic<bool> g_dynamic_emergency_step{false};
REXCVAR_DEFINE_INT32(sasrt_spare_stacks_idle_s, 60, "SASRT/Graphics",
                     "The guest thread stacks kept for the next threads (switch_thread_stack_pool) go back to the heap "
                     "once no guest thread has been made for this many seconds; 0 keeps them unless memory is low")
    .range(0, 3600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_retire_idle_targets_frames, 300, "SASRT/Graphics",
                     "Render targets of another scale than the 3D's and the HUD's not used for this many frames (300: "
                     "10 s at 30 fps) are released (made again if that scale comes back); 0 keeps them as before")
    .range(0, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr uint64_t &g_sasrt_frames = g_pass_state.frames;

// sasrt-nx (2026-11-09 night; port 58; SASRT's run mem12: at a race's results screen dynamic resolution stepped 972 ->
// 1008 -> 1044 -> 1080 in three seconds; each step made a set of targets and the sets of the steps before stayed for
// sasrt_retire_idle_targets_frames, four sets at once, and the heap went to 35 MB free). Only the 3D's set before its
// last change is kept that long (a step back finds it); a set of any other scale (neither the 3D's, its previous one,
// nor the HUD's) goes after sasrt_retire_stale_frames unused. In an emergency every set but the 3D's and the HUD's goes
// after 4 frames unused.
REXCVAR_DEFINE_BOOL(sasrt_retire_stale_sets, true, "SASRT/Graphics",
                    "Render targets of a scale that is neither the 3D's, the 3D's previous one, nor the HUD's go after "
                    "sasrt_retire_stale_frames unused (sasrt_retire_idle_targets_frames otherwise): at most two 3D sets")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_retire_stale_frames, 8, "SASRT/Graphics",
                     "sasrt_retire_stale_sets: frames unused before a stale set's target goes (more than the frames in "
                     "flight)")
    .range(4, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_retire_current_idle_frames, 1800, "SASRT/Graphics",
                     "Render targets of the 3D's or the HUD's own scale unused for this many frames (1800: a minute at "
                     "30 fps) are released too (a menu's or a cutscene's targets during a race; made again at their "
                     "next use); 0 keeps them unless memory is low")
    .range(0, 1000000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 593 (Theft4-NX U44, fa808f3, its t4_drs_keep_sets): Theft4's console run had 46 height changes in ~5 minutes,
// and each move to a height whose set was gone made its targets again on the render thread (deko3d memory blocks of 5-10
// ms each, once 242 ms): a set that was neither the 3D's nor its previous one went sasrt_retire_stale_frames (8) frames
// after the move. With this on, while dynamic resolution acts and memory is not low, the sets of the codes the range
// uses (2, 4, 6) are kept as the 3D's own set is (sasrt_retire_current_idle_frames). A code given another height
// releases its targets there and then (CodeForHeightLocked), so a kept set is always at its code's current height.
REXCVAR_DEFINE_BOOL(renut_dynamic_keep_sets, true, "Renut",
                    "banjo_renut_dynamic_resolution: keep the render targets of the range's heights (scale codes 2, 4, "
                    "6) while memory is not low, as the 3D's own set is, instead of releasing a set 8 frames after the "
                    "height moves on (each return then made it again on the render thread). false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1077 (Enslaved-NX, 2026-12-26: 14 of its 16 frames over 45 ms on the console came with a change of height that made
// targets again; its toml went to one height between the ends): render/dynamic_steps_rule.h.
REXCVAR_DEFINE_BOOL(renut_dynamic_code_per_step, false, "Renut",
                    "banjo_renut_dynamic_resolution: no more heights in a range than have a scale code of their own (720, "
                    "1080 and two others), so a change of height finds its render targets instead of making them again "
                    "(45-106 ms a time in Enslaved; with renut_dynamic_keep_sets): 540 648 720 instead of 540 576 612 648 "
                    "684 720. Off: fewer heights than banjo_renut_dynamic_steps asks for, a coarser choice, and all their "
                    "targets stay in memory. For a game whose log shows \"dynamic resolution: code\" lines during play")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sasrt-nx 1.0.1 (2026-11-24): see the dynamic resolution's start in the latch below. Off in the base (on in SASRT,
// where it does nothing now: SASRT 1.0.1's docked range ends at 720, where the climb starts anyway).
REXCVAR_DEFINE_BOOL(sasrt_dynamic_docked_start_top, false, "SASRT/Graphics",
                    "banjo_renut_dynamic_resolution: a game started in docked mode begins at the docked range's top, not "
                    "its 720 end (the climb made a set of targets at each step and left the GPU region's free space in "
                    "pieces); a change of mode still starts at 720")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool DockedStartTop() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(sasrt_dynamic_docked_start_top)); });
  return on;
}

[[gnu::noinline]] void RetireIdleTargetsNowLocked(bool emergency, int32_t set) {
  // sooner with memory short (sasrt_memory_governor)
  const int32_t idle = banjo::renut_gpu::MemoryLow() ? std::min(set, 60) : set;
  static std::atomic<int8_t> stale_sets_slot{0};  // port 1178
  const bool stale_sets =
      ::rex::LatchedFlag(stale_sets_slot, [] { return bool(REXCVAR_GET(sasrt_retire_stale_sets)); });
  static std::atomic<int64_t> stale_slot{std::numeric_limits<int64_t>::min()};  // port 1178
  const int32_t stale = ::rex::LatchedInt(stale_slot, [] { return REXCVAR_GET(sasrt_retire_stale_frames); });
  static std::atomic<int64_t> current_idle_slot{std::numeric_limits<int64_t>::min()};  // port 1178
  const int32_t current_idle =
      ::rex::LatchedInt(current_idle_slot, [] { return REXCVAR_GET(sasrt_retire_current_idle_frames); });
  uint32_t count = 0;
  uint64_t bytes = 0, current_bytes = 0;
  // while memory is low, targets of the 3D's or the HUD's own scale go too after 900 frames (30 s) unused (a menu's or a
  // cutscene's targets during a race); made again at their next use.
  const bool low = banjo::renut_gpu::MemoryLow();
  // Port 593 (renut_dynamic_keep_sets): the range's sets kept while dynamic resolution acts (not when memory is low or in
  // an emergency: those release them as before).
  static std::atomic<int8_t> keep_drs_slot{0};  // port 1178
  const bool keep_drs = ::rex::LatchedFlag(keep_drs_slot, [] { return bool(REXCVAR_GET(renut_dynamic_keep_sets)); });
  const bool drs_keep_on = keep_drs && !low && !emergency && g_dynamic_active.load(std::memory_order_relaxed) > 0;
  // Second part of port 1620 (host code round, 2026-12-27): every tenth frame's walk over the targets (three lines of memory each) found
  // nothing in a steady scene. It notes the first frame a target could be due in; until then, with the same targets, scales and
  // limits, there is nothing to find (a target used since is due later still), and g_current_set_mb is what it was.
  struct Decided {
    uint64_t targets = 0, images = 0, ratios = 0;  // g_sasrt_table_epoch, g_lookup_epoch (a target got or lost its image),
                                                   // g_texture_table_epoch (a scale got another ratio)
    uint32_t scale = 0, ui = 0, previous = 0;
    int32_t idle = 0, stale = 0, current_idle = 0;
    bool stale_sets = false, low = false, drs_keep_on = false;
    bool operator==(const Decided &) const = default;
  };
  static Decided last;
  static uint64_t next_due = 0;
  const Decided now{g_sasrt_table_epoch, g_lookup_epoch, g_texture_table_epoch, g_resolution_scale.code, g_ui_scale.code, g_prev_resolution_scale.code,
                    idle, stale, current_idle, stale_sets, low, drs_keep_on};
  if (!emergency && g_sasrt_frames < next_due && now == last) [[likely]]
    return;
  uint64_t due = UINT64_MAX;
  for (auto &[key, surface] : g_targets) {
    if (!surface || !surface->texture)
      continue;
    const uint64_t target_bytes = uint64_t(surface->scale.Size(surface->width)) * surface->scale.Size(surface->height) *
                                  plume::RenderFormatSize(surface->format) * surface->samples;
    if (surface->scale == g_resolution_scale)
      current_bytes += target_bytes;  // sasrt_dynamic_up_memory's figure
    const bool current = surface->scale == g_resolution_scale || surface->scale == g_ui_scale;
    const uint32_t code = surface->scale.code;  // port 593
    const bool drs_set = drs_keep_on && !current &&
                         (code == 2u || code == RenderScale::kHandheldCode || code == RenderScale::kDockedCode);
    // sasrt_retire_current_idle_frames: the 3D's and the HUD's own scale's targets too after that long unused whatever
    // memory says (900 frames when low); port 593: the range's kept sets the same
    if ((current || drs_set) && !low && current_idle <= 0)
      continue;
    // sasrt_retire_stale_sets: the 3D's previous set keeps 'idle' (not in an emergency, nor while memory is low); any
    // other set 'stale'
    int32_t limit = current ? (low ? std::max(idle, 900) : current_idle) : drs_set ? std::max(idle, current_idle) : idle;
    if (!current && !drs_set && stale_sets && (emergency || low || !(surface->scale == g_prev_resolution_scale)))
      limit = emergency ? 4 : stale;
    if (g_sasrt_frames - surface->sasrt_used_frame < uint64_t(limit)) {
      due = std::min(due, surface->sasrt_used_frame + uint64_t(limit));
      continue;
    }
    if (surface.get() == g_ui.scene || surface.get() == g_ui_depth.scene || surface.get() == g_ui_follow.scene) {
      due = 0;  // (as soon as it is no longer that one)
      continue;
    }
    bytes += target_bytes;
    RetireTarget(*surface);
    ++count;
  }
  g_current_set_mb.store(uint32_t(current_bytes >> 20), std::memory_order_relaxed);
  last = now;  // (one released: g_sasrt_table_epoch is another, the next walk is whole)
  next_due = emergency ? 0 : due;
  static uint32_t logged = 0;
  if (count && logged++ < 64)
    RGPU_INFO("[renut] {} idle render targets released (the 3D at {}x, the HUD at {}x; unused for {} frames, {} for a "
              "stale set{}): {:.1f} MB (sasrt_retire_idle_targets_frames, sasrt_retire_stale_sets)",
              count, g_resolution_scale.Factor(), g_ui_scale.Factor(), idle, emergency ? 4 : stale,
              emergency ? ", an emergency" : "", double(bytes) / 1048576.0);
}
inline void RetireIdleTargetsLocked(bool emergency = false) {
  // every 10 frames, and at once in an emergency
  if (!emergency && g_sasrt_frames % 10 != 0)
    return;
  static std::atomic<int64_t> set_slot{std::numeric_limits<int64_t>::min()};  // port 1178
  const int32_t set = ::rex::LatchedInt(set_slot, [] { return REXCVAR_GET(sasrt_retire_idle_targets_frames); });
  if (set > 0)
    RetireIdleTargetsNowLocked(emergency, set);
}


// asura-nx (v1.0.0): a game with no composite list (banjo_renut_smaa_after_ps empty) draws at the render scale always.
// Off: with nothing to detect the composite by, every frame counts as a menu after kMenuFrames and is drawn at the
// display scale (the render height does nothing in such a game), as before.
REXCVAR_DEFINE_BOOL(asura_renut_scale_without_composite_list, false, "Banjo/Renut",
                    "From asura-nx: with banjo_renut_smaa_after_ps empty, the render height applies to every frame "
                    "(menus included). false: such a game draws at the display scale, as before. Read at start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);

#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09, docs/motor-base-plan.md; Deko3D-NFSMW's of 2026-11-05): the game menu's output, 720p or 1080p,
// live (src/nfsmw/nfsmw_render_targets.cpp): -1 until the menu asks, then the display's and the 3D image's height in
// both modes. Its query (FijarConsultaSalida) runs first at each latch, so a change starts with the next frame.
static std::atomic<int> g_salida_1080p{-1};
static std::atomic<void (*)()> g_consulta_salida{nullptr};
void PedirSalida1080p(bool quiero) { g_salida_1080p.store(quiero ? 1 : 0, std::memory_order_release); }
void FijarConsultaSalida(void (*consulta)()) { g_consulta_salida.store(consulta, std::memory_order_release); }
#endif

// Port 1063: a change of the A/B's half makes the targets of the listed sizes anew at their next use (what they held is lost, as
// at a change of scale: only the frame of the change can show it). Nothing listed: nothing to do.
static void LatchSurfaceTrimLocked() {
  const bool on = banjo::renut_gpu::g_ab_off_plain != 863;
  if (on == g_surface_trim_on) [[likely]]
    return;
  g_surface_trim_on = on;
  const auto listed = [](uint32_t size, bool rows) {
    const std::vector<SurfaceTrim> &trims = SurfaceTrimsLocked(rows);
    return std::any_of(trims.begin(), trims.end(),
                       [size](const SurfaceTrim &t) { return !t.refused && (size == t.from || size == t.to); });
  };
  for (auto &[key, surface] : g_targets)
    if (surface && surface->texture && (listed(surface->width, false) || listed(surface->height, true)))
      RetireTarget(*surface);
  LookupsChangedLocked();
}
int32_t GameFrameLines() { return Game3DHeight(); }  // port 1190 (graphics_options.cpp's half-frame targets)

#if defined(PLUME_DEKO3D)
// sasrt_memory_governor's look at the memory left, and what it gives back (every 10th frame's; LatchResolutionScaleLocked).
// Out of line since port 1439.
[[gnu::noinline, gnu::cold]] static void GovernMemoryLocked(bool emergency) {
  // What a GPU block or a CPU allocation can still have: the heap's free memory and the GPU region's (carved from the
  // heap's top: SASRT's run docked_gov held 834 MB free in it while the heap alone read 105 MB); the heap alone when
  // it is nearly gone (the CPU side needs it).
  plume::Deko3DGpuRegionInfo region{};
  plume::Deko3DGpuRegionFigures(region);
  // the heap's room (what sbrk can still give), O(1): Deko3DHeapFreeBytes adds malloc's free pieces through mallinfo,
  // 7-21 ms under malloc's lock in SASRT's run mem12 (pieces of a few KB that a block or a big allocation cannot use)
  const uint64_t heap = plume::Deko3DHeapRoomBytes();
  uint64_t room = heap + (region.on ? uint64_t(region.freeBytes) : 0);
  {  // sasrt-nx (2026-11-11, sasrt_target_block_cache_mb): the kept target blocks are given back at the low mark
    plume::Deko3DTargetCacheInfo cache;
    plume::Deko3DTargetCacheFigures(cache);
    room += cache.bytes;
  }
  if ((heap >> 20) < 48)
    room = std::min(room, heap);
  const uint32_t mb = uint32_t(std::min<uint64_t>(room >> 20, 0xFFFFFFF0ull));
  // sasrt-nx 1.0.1 (2026-11-24, sasrt_memory_cpu_governor; banjo_renut_tuning.cpp has the docked bad_alloc): the CPU
  // side's own room, the heap's and the region's free bottom (newlib can have that back; the free space inside the
  // region it cannot). UINT32_MAX with the watch off, so its marks never trip.
  const bool cpu_watch = banjo::renut_gpu::CpuGovernorOn();
  const uint64_t cpu_room = heap + (region.on ? uint64_t(region.freeBottom) : 0);
  const uint32_t cpu_mb = cpu_watch ? uint32_t(std::min<uint64_t>(cpu_room >> 20, 0xFFFFFFF0ull)) : UINT32_MAX;
  const bool was_low = banjo::renut_gpu::MemoryLow(), was_critical = banjo::renut_gpu::MemoryCritical();
  banjo::renut_gpu::g_heap_free_mb.store(mb, std::memory_order_relaxed);
  banjo::renut_gpu::g_cpu_free_mb.store(cpu_mb, std::memory_order_relaxed);
  const bool low = banjo::renut_gpu::MemoryLow(), critical = banjo::renut_gpu::MemoryCritical();
  if (!emergency && banjo::renut_gpu::g_memory_emergency_looks.load(std::memory_order_relaxed))
    banjo::renut_gpu::g_memory_emergency_looks.fetch_sub(1, std::memory_order_relaxed);
  // the GPU region's free bottom back to the heap while the heap itself (the CPU side's) is short: SASRT's docked race
  // crashed with the command buffers' arena out of heap and 500-700 MB free in the region. sasrt-nx 1.0.1: also from
  // the CPU side's low mark (sasrt_memory_cpu_low_mb), whichever is higher.
  const uint64_t give_back_under =
      std::max<uint64_t>(192, cpu_watch ? uint64_t(banjo::renut_gpu::CpuLowMarkMb()) : 0);
  if ((heap >> 20) < give_back_under) {
    const uint64_t given = plume::Deko3DRegionGiveBack();
    static uint32_t given_logged = 0;
    if (given && given_logged++ < 32)
      RGPU_INFO("[renut] heap {} MB free: {} MB of the GPU region's free bottom given back to it "
                "(sasrt_memory_governor)", heap >> 20, given >> 20);
  }
  if (low) {
    // the I/O range cache's entries (heap; a range is read again)
    const uint64_t dropped = rex::filesystem::TrimRangeCache(0);
    static uint32_t dropped_logged = 0;
    if (dropped && dropped_logged++ < 32)
      RGPU_INFO("[renut] {} MB free: the I/O range cache's {} MB dropped (sasrt_memory_governor)", mb,
                dropped >> 20);
    // the image heap's empty chunks back to the GPU region (for buffers too)
    const uint64_t freed = plume::Deko3DReleaseEmptyImageChunks();
    static uint32_t freed_logged = 0;
    if (freed && freed_logged++ < 32)
      RGPU_INFO("[renut] {} MB free: {} MB of empty image chunks given back (sasrt_memory_governor)", mb,
                freed >> 20);
#if defined(__SWITCH__)
    // the guest thread stacks kept for the next threads (up to switch_thread_stack_pool of them)
    const size_t stacks = RexSwitchReleaseSpareStacks();
    static uint32_t stacks_logged = 0;
    if (stacks && stacks_logged++ < 32)
      RGPU_INFO("[renut] {} MB free: {} MB of kept thread stacks given back to the heap (sasrt_memory_governor)", mb,
                stacks >> 20);
#endif
  }
  // blur-nx 1.0.2 (2026-11-26, GitHub issue #9): the XMA frame cache (Blur's holds up to 384 MB, filled over a session
  // of races: 178 MB after five on 11-26, the heap's room 1210 -> 263 MB) gives memory back at the marks: half its
  // size while memory is low, a quarter while critical; with twice the low marks free again it may grow back whole.
  if (banjo::renut_gpu::XmaCacheGovernorOn()) {  // renut-ultimate port 329: blur_xma_cache_governor
    static uint32_t xma_percent = 100;
    const bool plenty = mb >= 2 * banjo::renut_gpu::MemoryLowMarkMb() &&
                        (!cpu_watch || cpu_mb >= 2 * banjo::renut_gpu::CpuLowMarkMb());
    const uint32_t want = critical ? 25u : low ? std::min(xma_percent, 50u) : plenty ? 100u : xma_percent;
    if (want != xma_percent) {
      const uint64_t freed = rex::audio::LimitXmaFrameCache(want);
      static uint32_t xma_logged = 0;
      if (xma_logged++ < 32)
        RGPU_INFO("[renut] {} MB free, the CPU side {} MB: the XMA frame cache held at {} % of "
                  "banjo_xma_frame_cache_mb ({} MB given back; sasrt_memory_governor)",
                  mb, cpu_room >> 20, want, freed >> 20);
      xma_percent = want;
    }
  }
#if defined(__SWITCH__)
  // sasrt-nx (2026-11-09 night, sasrt_spare_stacks_idle_s; port 58): the kept guest thread stacks back to the heap once
  // no thread has been made for that long (SASRT's race makes none), whatever memory says
  {
    static std::atomic<int64_t> idle_s_slot{std::numeric_limits<int64_t>::min()};  // port 1178
    const int32_t idle_s = ::rex::LatchedInt(idle_s_slot, [] { return REXCVAR_GET(sasrt_spare_stacks_idle_s); });
    static uint64_t last_taken = UINT64_MAX;
    static std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
    const uint64_t taken = RexSwitchStacksTaken();
    const auto now = std::chrono::steady_clock::now();
    if (taken != last_taken) {
      last_taken = taken;
      since = now;
    } else if (idle_s > 0 && now - since >= std::chrono::seconds(idle_s)) {
      since = now;
      const size_t given = RexSwitchReleaseSpareStacks();
      static uint32_t idle_logged = 0;
      if (given && idle_logged++ < 16)
        RGPU_INFO("[renut] no guest thread made for {} s: {} MB of kept thread stacks given back to the heap "
                  "(sasrt_spare_stacks_idle_s)", idle_s, given >> 20);
    }
  }
#endif
  static uint32_t logged = 0;
  if ((low != was_low || critical != was_critical) && logged++ < 64)
    RGPU_INFO("[renut] {} MB free (heap and GPU region), the CPU side {} MB (heap {} MB, the region's free bottom {} "
              "MB): {} (sasrt_memory_governor)", mb, cpu_room >> 20, heap >> 20,
              region.on ? uint64_t(region.freeBottom) >> 20 : 0,
              critical ? "critical: dynamic resolution steps down, the stream cache at 48 MB"
              : low    ? "low: no dynamic resolution step up, the stream cache at 96 MB, idle targets after 60 frames"
                       : "enough again");
}
#endif

// Port 1980: the level is part of an MSAA target's key, so a target of a level before is found no more; the walk above keeps it for a minute
// (sasrt_retire_current_idle_frames: it is of the 3D's own scale). In the menu a player goes through the levels one after the other: four
// sets at once, 8x alone 66 MB a target at 1080 lines. Ten frames after a change (its first frames may still take what an old one held), and at
// once in a shortage.
static uint64_t g_other_levels_due = 0;
[[gnu::cold, gnu::noinline]] static void RetireOtherLevelsLocked() {
  g_other_levels_due = 0;
  const uint64_t level = ::renut::gpu::MsaaKeyBits(g_msaa_latched);
  uint32_t count = 0;
  for (auto &[key, surface] : g_targets) {
    if (!surface || !surface->texture || ::renut::gpu::KeyOfLevel(key, level) || surface.get() == g_ui.scene ||
        surface.get() == g_ui_depth.scene || surface.get() == g_ui_follow.scene)
      continue;
    RetireTarget(*surface);
    ++count;
  }
  if (count)
    RGPU_INFO("[renut] {} render targets of another MSAA level released", count);
}

void LatchResolutionScaleLocked() {
#if defined(NFSMW_MOTOR_BASE)
  if (auto *consulta = g_consulta_salida.load(std::memory_order_acquire))
    consulta();
#endif
  LatchSurfaceTrimLocked();
  // Port 458 (2026-11-30; the cache-key audit): options the game menu changes while the game runs (the anisotropy, the
  // post-process precision): the surface memo's and the texture slots' kept answers (a target's format, a sampler
  // index) made again, as for an MSAA change below.
  if (LatchGraphicsOptionsLocked()) [[unlikely]] {
    LookupsChangedLocked();
    ++g_texture_epoch;
  }
  // blur-nx (2026-11-18, the game menu: MSAA at once): the level once a frame; a change makes the MSAA targets anew (their
  // key has it), the old ones retired as idle targets are.
  // Port 540: the console's mode once a frame, before the level (which may be per mode): a dock or an undock then
  // changes the level at this frame, and the MSAA targets are made anew as for a menu change.
  const bool console_docked = ConsoleDocked();  // (port 1699: asked once a latch)
  banjo::renut_gpu::NoteConsoleMode(console_docked);
  if (const uint32_t level = MostSamplesLocked(banjo::renut_gpu::MsaaLevel()); level != g_msaa_latched) {
    if (g_msaa_latched != 0)
      RGPU_INFO("[renut] MSAA {}x from this frame (msaa_level, per mode with msaa_level_handheld / _docked; the MSAA targets made again)", level);
    if (g_msaa_latched != 0)
      g_other_levels_due = g_sasrt_frames + 10;
    g_msaa_latched = level;
    LookupsChangedLocked();
  }
  if (g_other_levels_due && g_sasrt_frames >= g_other_levels_due) [[unlikely]]
    RetireOtherLevelsLocked();
  // Port 1439: renut_resolution only where it is taken (a copy of its text and four compares a frame; on deko3d both scales
  // are set below, whatever it says).
  RenderScale scale;
  if (!IsDeko3D()) {
    const std::string resolution = REXCVAR_GET(renut_resolution);
    // Codes of RenderScale.
    scale = RenderScale{resolution == "480p"    ? 1u
                        : resolution == "1080p" ? 2u
                        : resolution == "1440p" ? 3u
                        : resolution == "4K"    ? 4u
                                                : 0u};
  }
  RenderScale ui = scale;
  // banjo-nx (2026-10-18): the deko3d renderer drew at the console's resolution only (tools/deko3d_glsl_opt.py, pass
  // scale1). banjo-nx (2026-10-21, internal resolution, 's request; the docked 1920x1080 swapchain from sa2-nx
  // 1.0.3.1): its package is made without scale1 and fragscale now (with scalecodes: codes 4 and 6 are 9/10 and 5/4,
  // render_scale.h), and the console's mode picks the heights: the display's (720 handheld, banjo_renut_display_height_
  // docked docked) for the HUD and the swapchain, banjo_renut_render_height_handheld / _docked for the 3D image of
  // gameplay frames (those with the final composite within the last kMenuFrames frames). renut_resolution is not taken.
  if (IsDeko3D()) {
    const bool docked = console_docked;
#if defined(NFSMW_MOTOR_BASE)
    const int salida = g_salida_1080p.load(std::memory_order_acquire);  // nfsmw-nx: the game menu's, when it asked
    const int32_t display = salida >= 0 ? (salida ? 1080 : 720) : docked ? banjo::renut_gpu::DisplayHeightDocked() : 720;
    const int32_t render = salida >= 0 ? display
                                       : docked ? banjo::renut_gpu::RenderHeightDocked()
                                                : banjo::renut_gpu::RenderHeightHandheld();
#else
    const int32_t display = docked ? banjo::renut_gpu::DisplayHeightDocked() : 720;
    const int32_t render =
        docked ? banjo::renut_gpu::RenderHeightDocked() : banjo::renut_gpu::RenderHeightHandheld();
#endif
    RenderScale display_scale, render_scale;
    if (!RenderScale::FromRatio(uint32_t(std::max(display, 1)), 720, display_scale) ||
        (display_scale.code != 0 && display_scale.code != 2)) {
      static bool logged = false;
      if (!logged) {
        logged = true;
        RGPU_WARN("banjo_renut_display_height_docked = {} is not 720 or 1080: 720", display);
      }
      display_scale = {};
    }
    // banjo-nx (2026-10-21, package 36z2, 's request): any height of 360 to 1080 for either mode, read once
    // (the keys are the config's): codes 4 (handheld) and 6 (docked) of render_scale.h get height / 720, rounded to a
    // multiple of 9 so every 16:9 size the game uses (1280x720, 640x360, 320x180) is whole host pixels at it, and the
    // shaders the same heights. 720 is 1x (code 0); 1080 is code 2 (1.5x, the docked display's: no upscale then).
    static const struct Heights {
      int32_t handheld, docked;
      bool dynamic[2];  // banjo-nx (2026-10-28): banjo_renut_dynamic_resolution's range for [handheld, docked]
    } heights = []() __attribute__((noinline, cold)) {  // (once a run: made for size)
      // pgr3-nx (2026-12-03): the chosen heights are the game's 3D frame's lines (banjo_renut_game_3d_height); h is the
      // scale's height (ScaleHeightForLines)
      auto pick = [](int32_t want, const char *name) {
        const int32_t h = ::ScaleHeightForLines(want);
        if (::LinesForScaleHeight(h) != want)
          RGPU_INFO("banjo_renut_render_height_{} = {}: {} ({} from 360 to 1080)", name, want,
                    ::LinesForScaleHeight(h), ::Game3DHeight() == 720 ? "a multiple of 9" : "lines");
        return h;
      };
      int32_t hh = pick(banjo::renut_gpu::RenderHeightHandheld(), "handheld");
      int32_t dh = pick(banjo::renut_gpu::RenderHeightDocked(), "docked");
      // banjo-nx (2026-10-28, GPU block, 's ranges): each mode's range has 720 (1x, code 0) at one end; the
      // other end takes the mode's code (4 handheld, 6 docked) for the session. 2026-10-28 (night_gpu5, the user's
      // request: docked 720 to 1080): an end of 1080 is code 2 (1.5x, the docked display's own size: the HUD is drawn
      // into the scene without the upscale), as a fixed height of 1080 always was (render_scale below).
      bool dynamic[2] = {false, false};
      // rr6-nx (2026-11-22): each mode's range
      // is made whenever it has one; banjo_renut_dynamic_resolution_handheld / _docked turn it on or off for that mode,
      // at every latch on deko3d (the game menu's rows), at start on the other back ends (their codes are fixed).
      {
        for (int m = 0; m < 2; ++m) {
          const bool docked_mode = m == 1;
          const bool on_now = DynamicModeOn(docked_mode);
#if !defined(PLUME_DEKO3D)
          if (!on_now)
            continue;
#endif
          const int32_t low = pick(DynamicHeight(docked_mode, false),
                                   docked_mode ? "dynamic docked low" : "dynamic handheld low");
          const int32_t high = pick(DynamicHeight(docked_mode, true),
                                    docked_mode ? "dynamic docked high" : "dynamic handheld high");
          // sasrt-nx (2026-11-09, the user's ranges: handheld 480-720, docked 540-1080; port 52): on deko3d a range need
          // not have 720 at one end (CodeForHeightLocked gives any height a code); a mode then starts at its step nearest
          // below 720 (the 720 end where it has one, as before).
#if defined(PLUME_DEKO3D)
          const bool needs_720 = false;
#else
          const bool needs_720 = true;
#endif
          // rr6-nx (2026-11-09): low = high, no range: that mode keeps its fixed height (banjo_renut_render_height_*).
          if (low == high) {
            RGPU_INFO("[renut] dynamic resolution, {} mode: no range (low = high = {}): the fixed {} lines",
                      docked_mode ? "docked" : "handheld", ::LinesForScaleHeight(low),
                      ::LinesForScaleHeight(docked_mode ? dh : hh));
            continue;
          }
          if (low >= high || (needs_720 && low != 720 && high != 720)) {
            RGPU_WARN("[renut] dynamic resolution, {} mode: {} to {} lines is not a range with 720 at one end: the "
                      "fixed height", docked_mode ? "docked" : "handheld", low, high);
            continue;
          }
          if (on_now)
            (docked_mode ? dh : hh) = low == 720 ? high : low;
          dynamic[m] = true;
          // banjo-nx (2026-10-28, night_gpu5, banjo_renut_dynamic_steps): the ends and the heights between them, evenly
          // spaced and rounded to a multiple of 36 (whole host pixels at 320x180 too). Deko3d only: the other back ends'
          // codes 4 and 6 are fixed factors (the ends alone there).
#if defined(PLUME_DEKO3D)
          const int between = DynamicSteps();
          const bool per_code = REXCVAR_GET(renut_dynamic_code_per_step);  // port 1077
#else
          const int between = 0;
          const bool per_code = false;
#endif
          const int32_t grid = DynamicStepLines(docked_mode);  // sasrt-nx (2026-11-09): each mode's grid, 36 before
          const int n = DynamicStepHeights(low, high, between, grid, per_code, g_dynamic_steps[m], kMaxDynamicSteps);
          g_dynamic_count[m] = n;
          std::string list;
          for (int i = 0; i < n; ++i)
            list += fmt::format("{}{}", i ? " " : "", ::LinesForScaleHeight(g_dynamic_steps[m][i]));  // pgr3-nx: the 3D's
          RGPU_INFO("[renut] dynamic resolution, {} mode: 3D at {} lines, by the GPU's time a frame against {} ms "
                    "({} now: banjo_renut_dynamic_resolution_{}){}",
                    docked_mode ? "docked" : "handheld", list, DynamicGpuMs(), on_now ? "on" : "off",
                    docked_mode ? "docked" : "handheld",
                    DynamicTestSeconds() > 0 ? fmt::format("; test: a step every {} s", DynamicTestSeconds())
                                             : std::string());
        }
      }
#if defined(PLUME_DEKO3D)
      auto set = [](uint32_t code, int32_t h) {
        const uint32_t g = std::gcd(uint32_t(h), 720u);
        RenderScale::SetRatio(code, uint32_t(h) / g, 720u / g);  // sasrt-nx (2026-11-12, batch C/D, item C13; port 93)
        ++g_texture_table_epoch;  // port 1624
      };
      set(RenderScale::kHandheldCode, hh);
      set(RenderScale::kDockedCode, dh);
      g_code_height[0] = hh;  // banjo-nx (2026-10-28, night_gpu5): CodeForHeightLocked's
      g_code_height[1] = dh;
#endif
      g_internal_heights = uint32_t(hh) | uint32_t(dh) << 16;
      RGPU_INFO("Internal heights: handheld {}x{}, docked {}x{}{}", RenderScale{RenderScale::kHandheldCode}.Size(1280),
                hh, RenderScale{RenderScale::kDockedCode}.Size(1280), dh,
                ::Game3DHeight() == 720
                    ? std::string()
                    : fmt::format(" (the game's {}-line 3D frame at {} lines handheld, {} docked)", ::Game3DHeight(),
                                  RenderScale{RenderScale::kHandheldCode}.Size(uint32_t(::Game3DHeight())),
                                  RenderScale{RenderScale::kDockedCode}.Size(uint32_t(::Game3DHeight()))));
      return Heights{hh, dh, {dynamic[0], dynamic[1]}};
    }();
    // banjo-nx (2026-10-28, GPU block, banjo_renut_dynamic_resolution): the mode's range by the GPU's time; a change of
    // mode starts it at its 720 end (night_gpu2 console run: docking at 900 made the docked set of targets with the heap
    // at its end; 720 is the smaller set, at the 1x code both modes use).
    const int mode = docked ? 1 : 0;
#if defined(PLUME_DEKO3D)
    const bool mode_on = heights.dynamic[mode] && DynamicModeOn(docked);  // rr6-nx (2026-11-22): the mode's switch, now
#else
    const bool mode_on = heights.dynamic[mode];
#endif
    const int count = mode_on ? g_dynamic_count[mode] : 0;
    static bool dynamic_started = false;
    static bool was_on[2] = {false, false}, seen[2] = {false, false};
    const bool mode_changed = g_dynamic_docked.exchange(docked) != docked;
    const bool switched_on = mode_on && !was_on[mode];
    if (heights.dynamic[mode] && seen[mode] && mode_on != was_on[mode])
      RGPU_INFO("[renut] dynamic resolution, {} mode: {}", docked ? "docked" : "handheld",
                mode_on ? "on" : "off: the fixed resolution");
    seen[mode] = true;
    was_on[mode] = mode_on;
    g_dynamic_active.store(count, std::memory_order_relaxed);
    if ((mode_changed || !dynamic_started || switched_on) && count) {
      const bool first_start = !dynamic_started;
      dynamic_started = true;
      // the 720 end, or (sasrt-nx, 2026-11-09; port 52) the step nearest below 720 for a range without it
      int start = 0;
      for (int i = 0; i < count; ++i)
        if (g_dynamic_steps[mode][i] <= 720)
          start = i;
      // sasrt-nx 1.0.1 (2026-11-24, sasrt_dynamic_docked_start_top): a game started docked begins at the range's top.
      // From 720 SASRT climbed to 1080 in ten steps over 10 s at the menus, each step's targets larger than any range
      // the last ones left free, so the GPU region grew 158 times to a peak of 1,372 MB in use and kept 567 MB free in
      // 48 ranges that only the GPU could use (SASRT's docked bad_alloc). Steps down from the top fit where the bigger
      // targets were. A change of mode keeps the 720 start (night_gpu2: docking mid-game with the heap at its end).
      if (first_start && docked && DockedStartTop())
        start = count - 1;
      g_dynamic_step = start;
    }
    ++g_latches;
#if defined(PLUME_DEKO3D)
    // blur-nx (2026-11-18, the game menu: the resolutions at once): the configured heights read at every latch, rounded
    // as at start; CodeForHeightLocked gives a new one a code (the dynamic resolution's way), its targets made anew.
    const int32_t configured = docked ? ::ScaleHeightForLines(banjo::renut_gpu::RenderHeightDocked())
                                      : ::ScaleHeightForLines(banjo::renut_gpu::RenderHeightHandheld());
#else
    const int32_t configured = docked ? heights.docked : heights.handheld;
#endif
    const int32_t chosen = count ? g_dynamic_steps[mode][std::clamp(g_dynamic_step.load(), 0, count - 1)] : configured;
#if defined(PLUME_DEKO3D)
    render_scale = CodeForHeightLocked(chosen);  // banjo-nx (2026-10-28, night_gpu5): the steps take turns on codes 4 and 6
#else
    render_scale = chosen == 720    ? RenderScale{}
                   : chosen == 1080 ? RenderScale{2}
                                    : RenderScale{docked ? RenderScale::kDockedCode : RenderScale::kHandheldCode};
#endif
    (void)render;
    g_frames_without_composite = g_composite_seen ? 0 : std::min(g_frames_without_composite + 1, kMenuFrames);
    g_composite_seen = false;
    ui = display_scale;
    static const bool without_list = REXCVAR_GET(asura_renut_scale_without_composite_list) &&  // asura-nx
                                     banjo::renut_gpu::SmaaAfterPsList().empty();
    scale = (without_list || g_frames_without_composite < kMenuFrames) ? render_scale : display_scale;
#if defined(PLUME_DEKO3D)
    // The swapchain at the display's size (from sa2-nx 1.0.3.1): the present scales the frame to it.
    static int32_t last_display = 0;
    if (last_display != display) {
      last_display = display;
      plume::Deko3DSetSwapChainSize(display == 1080 ? 1920u : 1280u, display == 1080 ? 1080u : 720u);
      RGPU_INFO("[renut] {} mode: the swapchain at {}", docked ? "docked" : "handheld",
                display == 1080 ? "1920x1080" : "1280x720");
    }
#endif
  }
  // The frame's redirect to the UI target ends with it.
  g_ui_redirect_end = g_ui.redirect ? 2u : 0u;
  if (g_ui.redirect && UiTraceLocked())
    RGPU_INFO("[drawlog] UI redirect off at the Swap");
  for (UiTarget *u : {&g_ui, &g_ui_depth, &g_ui_follow}) {
    if (u->redirect) {
      u->redirect = false;
      TargetsStateChangedLocked();
    }
  }
  NoteUiRedirects();
  if (ui != g_ui_scale) {
    g_ui_scale = ui;
    LookupsChangedLocked();
    RGPU_INFO("HUD resolution {}x{} ({:.3g}x)", ui.Size(GuestScreenWidth()), ui.Size(720), ui.Factor());
  }
  if (!g_resolution_latched || scale != g_resolution_scale) {
    RGPU_INFO("Render resolution {}x{} ({:.3g}x){}", scale.Size(GuestScreenWidth()), scale.Size(720), scale.Factor(),
              ::Game3DHeight() == 720 ? std::string()
                                      : fmt::format("; the game's {}-line 3D frame at {} lines", ::Game3DHeight(),
                                                    scale.Size(uint32_t(::Game3DHeight()))));
    if (g_resolution_latched)
      g_prev_resolution_scale = g_resolution_scale;  // sasrt-nx (2026-11-09 night; port 58)
    g_resolution_scale = scale;
    LookupsChangedLocked();
    g_resolution_latched = true;
  }
  ++g_sasrt_frames;  // sasrt-nx (2026-11-09; port 58): once a frame (the Swap's latch)
#if defined(PLUME_DEKO3D)
  // sasrt-nx (2026-11-09 night, sasrt_memory_emergency; port 58): a texture or a block plume could not make since the
  // last frame
  static std::atomic<int8_t> emergencies_slot{0};  // port 1178
  const bool emergencies =
      ::rex::LatchedFlag(emergencies_slot, [] { return bool(REXCVAR_GET(sasrt_memory_emergency)); });
  const bool emergency = plume::Deko3DTakeMemoryEmergency() && emergencies;
  if (emergency) {
    banjo::renut_gpu::g_memory_emergency_looks.store(3, std::memory_order_relaxed);
    g_dynamic_emergency_step.store(true, std::memory_order_relaxed);
    RetireIdleTargetsLocked(true);
    if (g_other_levels_due)
      RetireOtherLevelsLocked();
    static uint32_t emergency_logged = 0;
    if (emergency_logged++ < 32)
      RGPU_INFO("[renut] memory emergency (a texture or a memory block could not be made): sets of other scales unused "
                "for 4 frames released, dynamic resolution a step down, the governor's critical actions now "
                "(sasrt_memory_emergency)");
  }
  // sasrt-nx (2026-11-09, sasrt_memory_governor; port 58): every 10 frames (its figures are O(1)), and at once in an
  // emergency
  if (emergency || g_sasrt_frames % 10 == 1)
    GovernMemoryLocked(emergency);
#endif
  RetireIdleTargetsLocked();
}

// banjo-nx (2026-10-28, GPU block): see render/surfaces.h. A moving average of the GPU's time a frame (about 16
// frames); down above the budget, up when the next height's predicted time (the current one times the pixel ratio, an
// overestimate) has been under 85 % of it for banjo_renut_dynamic_up_s in a row (and that long since the last change);
// down 5 s at least after a change. night_gpu5 (the user's request, banjo_renut_dynamic_steps): with heights between the
// ends, down goes to the highest step predicted to fit the budget (the lowest if none) and up to the highest predicted
// under 85 % of it, in one change each.
// sasrt-nx (2026-11-09; their handheld race: render thread 33-50 ms a frame,
// GPU 28-30 ms at 612 lines, 37 at 720; port 52): dynamic resolution gives up lines only where the GPU is what holds the
// frame.
REXCVAR_DEFINE_BOOL(sasrt_dynamic_cpu_aware, true, "Nuts&Bolts/Graphics",
                    "banjo_renut_dynamic_resolution's budget (banjo_renut_dynamic_gpu_ms) raised to the CPU side's time a "
                    "frame when that is longer (the render thread's busy time or the game thread's, the larger: moving "
                    "averages): a frame the CPU holds is not made faster by fewer pixels, so the height steps down only "
                    "when the GPU's time is above both, and up while the next step is predicted under 85 % of the larger "
                    "(from sasrt-nx). Off: the budget alone, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx (2026-11-09): the next step is taken when its
// predicted time is at least this far under the budget for banjo_renut_dynamic_up_s in a row (in place of "under 85 %
// of the budget": 29.3 ms at 34.5, which held the handheld race at 612 lines with the GPU at 27-30 ms there). 0: the
// 85 % rule. The prediction (the time now times the pixel ratio) is an overestimate, so a step taken by it fits.
// vivapinata-nx (2026-11-12, the owner: "copy sonic racing it fixed the issue"): run c28 held 576 lines at 26.96 ms GPU
// against a 32 ms budget (612 predicted 30.4 ms, over the 85 % rule's 27.2; under this rule's 31.0).
REXCVAR_DEFINE_DOUBLE(sasrt_dynamic_up_room_ms, 1.0, "Nuts&Bolts/Graphics",
                      "banjo_renut_dynamic_resolution: step up when the next height's predicted GPU time a frame has "
                      "been this many ms under the budget for banjo_renut_dynamic_up_s (0: under 85 % of the budget; "
                      "from sasrt-nx)");

// sasrt-nx (2026-11-09; console run steps_race, handheld 540-720 every
// 18 lines): a step up went to the highest step predicted with room, often two at once (666 -> 702), onto a height
// neither settable code held: 14 targets made again each time (17 such changes in the race against 2 with 6 steps).
// One step at a time, the moves stay between the heights the codes hold (and 720, code 0) unless the band moves.
REXCVAR_DEFINE_BOOL(sasrt_dynamic_up_one_step, true, "Nuts&Bolts/Graphics",
                    "banjo_renut_dynamic_resolution: a step up goes one step (when the next has the room), not to the "
                    "highest step with room: fewer changes of a settable code's height (each makes its targets again; "
                    "from sasrt-nx)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 593 (Theft4-NX U45, 93e5710, its t4_drs_game_frames_only): see NoteGpuFrameForDynamicResolution.
REXCVAR_DEFINE_BOOL(renut_dynamic_game_frames_only, true, "Renut",
                    "banjo_renut_dynamic_resolution averages only the GPU frames that carry a new game frame (a "
                    "D3DDevice_Swap since the last): while the game stalls, the renderer's repeated presents (~1 ms of "
                    "GPU each) took the average down and the height to the range's top, where the GPU then cost 41-43 ms "
                    "a frame for seconds after the stall (Theft4-NX's console). false: every GPU frame, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 593 (Theft4-NX U40, 06ef979, its t4_drs_cpu_mode): Theft4's GTA IV waits 37-40 % of its game-thread frame on
// its own render thread and workers, and the game thread's time leaves out only its fence waits: the CPU-aware budget
// became ~55 ms against a 49 ms GPU and the height never stepped down (with the render thread's time alone it went to
// 540 lines, GPU 48.8 -> 43.2 ms, the frame 9.6 % shorter). Read once a frame (the game menu may change it).
REXCVAR_DEFINE_INT32(renut_dynamic_cpu_side, -1, "Renut",
                     "banjo_renut_dynamic_resolution's CPU side: -1 sasrt_dynamic_cpu_aware's (the larger of the render "
                     "thread's busy time and the game thread's frame less its fence waits), 0 none (the GPU budget "
                     "alone), 1 the render thread's busy time only (a game whose own thread waits on its workers)")
    .range(-1, 1);
// sasrt-nx (2026-11-09 night, SASRT's run mem12; port 58): see the step-up branch below.
REXCVAR_DEFINE_BOOL(sasrt_dynamic_up_memory, true, "SASRT/Graphics",
                    "banjo_renut_dynamic_resolution: a step up only when the heap and the GPU region have its set of "
                    "targets free above sasrt_memory_low_mb (the 3D's set now times the pixel ratio)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 617 (f3-nx v1.0.1 / v1.0.2, YottaImoto/F3NX 5c276b60, its surfaces.cpp; its player: "fps rises slowly, as if the
// resolution changes slowly"): a frame over the budget waited 5 s after the last change before the height went down, and
// went down only to the height predicted to just fit (the pixel ratio's prediction is optimistic: often over again,
// another 5 s), and the moving average took about half a second to follow a change of scene. All three settable; the
// defaults are the behaviour before (F3NX sets 0.5 s, true and 0.15).
REXCVAR_DEFINE_DOUBLE(banjo_renut_dynamic_down_s, 5.0, "Nuts&Bolts/Graphics",
                      "banjo_renut_dynamic_resolution: seconds since the last change before a frame time over the "
                      "budget takes the height down (0.5 to 60)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_dynamic_down_to_room, false, "Nuts&Bolts/Graphics",
                    "banjo_renut_dynamic_resolution: a step down goes to the highest height predicted under the step-up "
                    "limit (the budget less sasrt_dynamic_up_room_ms), not under the budget itself: one step down "
                    "instead of two, and no step straight back up")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(banjo_renut_dynamic_average_weight, 0.06, "Nuts&Bolts/Graphics",
                      "banjo_renut_dynamic_resolution: the weight of each frame's GPU time in the moving average the "
                      "height is chosen by (0.01 to 0.5; 0.06 follows a change of scene in about half a second at 30 "
                      "fps, 0.15 in about a fifth)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 719 (FNV-NX v1.1, its 6b932cf, from F3NX 1.0.1's controller): the controller starts again when dynamic resolution
// comes back on (rr6-nx's menu switch, a port's own) and at a change of mode (docked, handheld): the moving average
// (GPU and CPU side) restarts at the frame, and the hold before a change counts from then. Before, the average carried
// the other mode's frames, or those from before the switch went off, for seconds. false: as before (the mode change
// only restarts the hold before a step up).
REXCVAR_DEFINE_BOOL(renut_dynamic_restart, true, "Renut",
                    "banjo_renut_dynamic_resolution: the moving average and the hold start again when dynamic "
                    "resolution comes back on and at a change of mode. false: they carry on from before, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1072 (smwos-nx, 2026-12-26, its smwos_dynamic_spike_ms; its console: GPU frames over 50 ms from ~4.4 to ~1.6 a
// minute, the longest 107 to 81 ms, with 42 ms and 2 s): render/dynamic_spike_rule.h.
REXCVAR_DEFINE_DOUBLE(renut_dynamic_spike_ms, 0.0, "Renut",
                      "banjo_renut_dynamic_resolution: two GPU frames in a row longer than this (and than the CPU side's "
                      "time) take the height straight to the lowest step, without waiting for the moving average or "
                      "banjo_renut_dynamic_down_s. 0: off, as before (the resolution drops visibly at a short spike, so a "
                      "game asks for it: about 1.3 times its frame's budget)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(renut_dynamic_spike_hold_s, 2.0, "Renut",
                      "renut_dynamic_spike_ms: seconds after the last such pair of frames in which no height is taken as "
                      "fitting: banjo_renut_dynamic_up_s counts from their end (0 to 60)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1215 (fh1-nx, KazekiKitten, 2026-12-26): render/dynamic_budget.h.
REXCVAR_DEFINE_BOOL(renut_dynamic_lsfg_time, true, "Renut",
                    "banjo_renut_dynamic_resolution with frame generation running: the budget is less by the generator's "
                    "measured GPU time a real frame, which the frame's own time does not have (and at least the real frame "
                    "its mode holds: 33, 40 or 50 ms). Nothing changes while frame generation is off. false: the budget "
                    "alone, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1224 (fh1-nx, KazekiKitten, 2026-12-26): render/dynamic_budget.h.
REXCVAR_DEFINE_INT32(renut_dynamic_pixel_share, 100, "Renut",
                     "banjo_renut_dynamic_resolution: how much of the GPU's time a frame follows the number of pixels, in per "
                     "cent (the rest is the same at every height). 100: all of it, as before. A game with much geometry has "
                     "less (fh1-nx's races: 35), and a height predicted to fit then does not. The log's lines about a change "
                     "of height say what the last change showed: take the middle of a few")
    .range(5, 100)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_dynamic_frame_aware, false, "Renut",
                    "banjo_renut_dynamic_resolution: when frames miss their refresh although the GPU's time is inside its "
                    "budget, the time it waits between two works counts too, and the height goes down (at most two steps at a "
                    "time when none is predicted to fit; back up after 30 s, later each time that was wrong). Off: a game "
                    "that waits for something else would lose lines for nothing (the CPU side's time is looked at, a disk's "
                    "is not)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1766 (svr2007-nx, seaman-271, 2026-12-27): render/dynamic_budget.h.
REXCVAR_DEFINE_DOUBLE(renut_dynamic_gpu_ms_one_refresh, 0.0, "Renut",
                      "banjo_renut_dynamic_resolution: the budget (ms) while the game presents at every refresh, for a game that "
                      "runs at 60 frames a second in one part and at 30 in another (svr2007-nx: 15.4, with "
                      "banjo_renut_dynamic_gpu_ms 31). 0 (the default): banjo_renut_dynamic_gpu_ms at both, as before")
    .range(0.0, 200.0)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

static bool g_dynamic_was_active = false;  // (port 719: as of the last GPU frame)
[[gnu::noinline]] static void NoteDynamicFrame(double gpu_ms, int count);
void NoteGpuFrameForDynamicResolution(double gpu_ms) {
  const int count = g_dynamic_active.load(std::memory_order_relaxed);  // rr6-nx (2026-11-22): 0 while its switch is off
  if (count < 2)  // (port 1439: this answer without the frame and the latches of the other)
    g_dynamic_was_active = false;
  else
    NoteDynamicFrame(gpu_ms, count);
}
static void NoteDynamicFrame(double gpu_ms, int count) {
  const int mode = g_dynamic_docked ? 1 : 0;
  // port 719
  static std::atomic<int8_t> restart_slot{0};  // port 1178
  const bool restart = ::rex::LatchedFlag(restart_slot, [] { return bool(REXCVAR_GET(renut_dynamic_restart)); });
  // Port 719: a time that is not a number would stay in the average for good.
  if (!std::isfinite(gpu_ms) || gpu_ms <= 0.0)
    return;
  // Port 593 (renut_dynamic_game_frames_only): a GPU frame with no game frame since the last one (a repeated present
  // while the game is stopped) says nothing about the 3D's cost. A port whose game frames are not counted (0 so far:
  // no D3DDevice_Swap) averages every GPU frame, as before.
  static std::atomic<int8_t> game_frames_only_slot{0};  // port 1178
  const bool game_frames_only =
      ::rex::LatchedFlag(game_frames_only_slot, [] { return bool(REXCVAR_GET(renut_dynamic_game_frames_only)); });
  if (game_frames_only) {
    static uint64_t last_game_frames = 0;
    const uint64_t game_frames = frame_stats::GameFrames();
    if (game_frames != 0 && game_frames == last_game_frames)
      return;
    last_game_frames = game_frames;
  }
  // banjo-nx (2026-10-28): up after banjo_renut_dynamic_up_s in a row of fitting, 1 s by default . h9 had 20 s, after a loading screen's light frames took the city's 540 to 720 for 12 s (each change
  // makes a set of targets); the h10 GPU region is what keeps that memory in check now.
  const double up_seconds = DynamicUpSeconds();
  static double average = 0.0;
  static std::chrono::steady_clock::time_point last_change = std::chrono::steady_clock::now();
  static std::chrono::steady_clock::time_point fits_since = last_change;
  static int last_mode = mode;
  // Port 617 (banjo_renut_dynamic_average_weight): the weight of this frame, 0.06 as before.
  static const double weight = std::clamp(double(REXCVAR_GET(banjo_renut_dynamic_average_weight)), 0.01, 0.5);
  const auto now = std::chrono::steady_clock::now();
  const bool reset = restart && (!g_dynamic_was_active || mode != last_mode);  // port 719
  g_dynamic_was_active = true;
  if (mode != last_mode || reset) {  // a change of mode starts again at its 720 end (see above): its own hold
    last_mode = mode;
    fits_since = now;
    if (reset)
      last_change = now;
  }
  average = average > 0.0 && !reset ? average * (1.0 - weight) + gpu_ms * weight : gpu_ms;
  const double since = std::chrono::duration<double>(now - last_change).count();
  const int step = std::clamp(g_dynamic_step.load(), 0, count - 1);
  const int32_t *heights = g_dynamic_steps[mode];
  const double current = double(heights[step]);
  static const double one_refresh = REXCVAR_GET(renut_dynamic_gpu_ms_one_refresh);  // port 1766
  const double key_budget = renut::dynamic_budget::KeyBudget(
      DynamicGpuMs(), one_refresh, renut::dynamic_budget::g_present_interval.load(std::memory_order_relaxed));
  double budget = key_budget;
  static double cpu_average = 0.0;
  // sasrt-nx (2026-11-09, sasrt_dynamic_cpu_aware; port 52): the CPU side's time a frame, when longer, as the budget.
  static std::atomic<int8_t> cpu_aware_slot{0};  // port 1178
  const bool cpu_aware = ::rex::LatchedFlag(cpu_aware_slot, [] { return bool(REXCVAR_GET(sasrt_dynamic_cpu_aware)); });
  const int32_t cpu_mode = REXCVAR_GET(renut_dynamic_cpu_side);  // port 593 (Theft4-NX U40)
  if (cpu_mode == 1 || (cpu_mode < 0 && cpu_aware)) {
    if (reset)
      cpu_average = 0.0;  // port 719
    const frame_stats::Numbers fs = frame_stats::GetNumbers();  // port 1691
    const double render_side = fs.render_thread_known ? fs.render_thread_ms : 0.0;
    const double cpu_side = cpu_mode == 1 ? render_side : std::max(render_side, fs.cpu_ms);
    if (cpu_side > 0.0)
      cpu_average = cpu_average > 0.0 ? cpu_average * 0.94 + cpu_side * 0.06 : cpu_side;
    budget = std::max(budget, cpu_average);
  }
  // Port 1215: frame generation's time is in the same frame.
  static const bool lsfg_time = REXCVAR_GET(renut_dynamic_lsfg_time);
  if (lsfg_time) {
    using namespace renut::dynamic_budget;
    budget = BudgetLess(budget, g_frame_generation.pace_fps.load(std::memory_order_relaxed),
                        RunningMs(g_frame_generation, SteadyNs()));
  }
  // Port 1224 (renut_dynamic_frame_aware): and the time the GPU waits between works, when the frames miss their refresh.
  static const bool frame_aware = REXCVAR_GET(renut_dynamic_frame_aware);
  static renut::dynamic_budget::StepUpWait up_wait;
  const double change_now_s = std::chrono::duration<double>(now.time_since_epoch()).count();
  const double plain_budget = budget;
  if (reset)
    up_wait = {};
  if (frame_aware) {
    using namespace renut::dynamic_budget;
    const double target = TargetFrameMs(key_budget, g_frame_generation.pace_fps.load(std::memory_order_relaxed),
                                        RunningMs(g_frame_generation, SteadyNs()) > 0.0);
    budget = FrameAwareBudget(budget, target, frame_stats::GetNumbers().frame_ms, average, cpu_average);
  }
  // sasrt-nx (2026-11-09, sasrt_dynamic_up_room_ms): the predicted time a step up must stay at or under.
  static const double up_room = REXCVAR_GET(sasrt_dynamic_up_room_ms);
  const double up_limit = up_room > 0.0 ? budget - up_room : budget * 0.85;
  // The time a step is predicted to take: the average times the pixel ratio (port 1224: of the pixels' share of it).
  static const double pixel_share = std::clamp(int(REXCVAR_GET(renut_dynamic_pixel_share)), 5, 100) / 100.0;
  const auto predicted = [&](int s) {
    return renut::dynamic_budget::Predicted(average, double(heights[s]) / current, pixel_share);
  };
  // Port 1224: what the last change showed of that share, once the average has followed it (2 s).
  static double change_before_ms = 0.0, change_ratio = 1.0, shown_share = -1.0;
  if (reset)
    change_before_ms = 0.0;
  if (change_before_ms > 0.0 && since >= 2.0) {
    shown_share = renut::dynamic_budget::MeasuredShare(change_before_ms, average, change_ratio);
    change_before_ms = 0.0;
  }
  int next = step;
  // Port 1072 (renut_dynamic_spike_ms): its state starts again at a change of mode and with the controller.
  static const double spike_ms = REXCVAR_GET(renut_dynamic_spike_ms);
  static const double spike_hold_s = std::clamp(double(REXCVAR_GET(renut_dynamic_spike_hold_s)), 0.0, 60.0);
  static SpikeWatch spikes;
  static int spike_mode = mode;
  if (reset || spike_mode != mode) {
    spikes.Reset();
    spike_mode = mode;
  }
  const double now_s = std::chrono::duration<double>(now.time_since_epoch()).count();
  const bool spike = spikes.Note(spike_ms, gpu_ms, budget, now_s);
  static const double down_s = std::clamp(double(REXCVAR_GET(banjo_renut_dynamic_down_s)), 0.5, 60.0);  // port 617
  const int32_t test = DynamicTestSeconds();
  if (test > 0) {
    // The test walks the steps one at a time, up to an end and back.
    static int direction = -1;
    if (since >= double(test)) {
      if (step + direction < 0 || step + direction >= count)
        direction = -direction;
      next = step + direction;
    }
  } else if (step > 0 && banjo::renut_gpu::MemoryCritical() &&
             (since >= 2.0 || g_dynamic_emergency_step.exchange(false, std::memory_order_relaxed))) {
    next = step - 1;  // sasrt-nx (2026-11-09, sasrt_memory_governor; port 58): a smaller set of targets for the heap
  } else if (spike && step > 0 && since >= kSpikeStepSeconds) {  // port 1072
    next = 0;
  } else if (step > 0 && since >= down_s && average > budget) {  // port 617: banjo_renut_dynamic_down_s, 5 s as before
    // Port 617 (banjo_renut_dynamic_down_to_room): under the step-up limit, so the step down has the room a step up
    // asks for (the budget when that limit is not above 0).
    static std::atomic<int8_t> down_to_room_slot{0};  // port 1178
    const bool down_to_room =
        ::rex::LatchedFlag(down_to_room_slot, [] { return bool(REXCVAR_GET(banjo_renut_dynamic_down_to_room)); });
    const double down_limit = down_to_room && up_limit > 0.0 ? up_limit : budget;
    next = 0;
    for (int s = step - 1; s >= 0; --s) {
      if (predicted(s) <= down_limit) {
        next = s;
        break;
      }
    }
    // Port 1224: under the frame-aware budget there may be no height that fits at all; the lowest at once would cost a new
    // set of targets and most of the picture for nothing (fh1-nx: 1.0 to 0.5, a 255 ms frame, and back up step by step).
    if (frame_aware && budget < plain_budget && predicted(next) > down_limit)
      next = std::max(next, step - 2);
  } else if (step + 1 < count) {
    // sasrt-nx (2026-11-09 night, sasrt_dynamic_up_memory; port 58): the next step's set of targets (the 3D's set now,
    // times the pixel ratio: an overestimate, its codes' targets of other heights go) must leave the low mark free
    static std::atomic<int8_t> up_memory_slot{0};  // port 1178
    const bool up_memory =
        ::rex::LatchedFlag(up_memory_slot, [] { return bool(REXCVAR_GET(sasrt_dynamic_up_memory)); });
    bool memory_ok = true;
    if (up_memory) {
      const uint32_t free_mb = banjo::renut_gpu::g_heap_free_mb.load(std::memory_order_relaxed);
      const double r = double(heights[step + 1]) / current;
      const double need_mb = double(g_current_set_mb.load(std::memory_order_relaxed)) * r * r;
      memory_ok = free_mb == UINT32_MAX || double(free_mb) >= double(banjo::renut_gpu::MemoryLowMarkMb()) + need_mb;
      static uint32_t held_logged = 0;
      if (!memory_ok && predicted(step + 1) <= up_limit && held_logged++ < 16)
        RGPU_INFO("[renut] dynamic resolution: {} lines held back: {} MB free, the next set ~{:.0f} MB and the low mark "
                  "{} MB (sasrt_dynamic_up_memory)", heights[step + 1], free_mb, need_mb,
                  banjo::renut_gpu::MemoryLowMarkMb());
    }
    if (predicted(step + 1) > up_limit || banjo::renut_gpu::MemoryLow() || !memory_ok ||  // port 58: the governor
        spikes.Held(spike_hold_s, now_s))  // port 1072
      fits_since = now;
    if (since >= std::max(up_seconds, up_wait.wait_s) &&
        std::chrono::duration<double>(now - fits_since).count() >= up_seconds) {
      next = step + 1;
      // sasrt-nx (2026-11-09)
      static std::atomic<int8_t> one_step_slot{0};  // port 1178
      const bool one_step =
          ::rex::LatchedFlag(one_step_slot, [] { return bool(REXCVAR_GET(sasrt_dynamic_up_one_step)); });
      while (!one_step && next + 1 < count && predicted(next + 1) <= up_limit)
        ++next;
    }
  }
  if (next == step)
    return;
  const double was = average;
  average = predicted(next);  // the frames to come are at the new height
  change_before_ms = was;
  change_ratio = double(heights[next]) / current;
  if (next > step)
    up_wait.WentUp(change_now_s);
  else if (frame_aware)
    up_wait.WentDown(change_now_s);
  g_dynamic_step = next;
  last_change = now;
  fits_since = now;
  RGPU_INFO("[renut] dynamic resolution: 3D at {} lines (the GPU's time a frame {:.1f} ms on average at {}; "
            "banjo_renut_dynamic_gpu_ms {}, the budget {:.1f} ms with the CPU side's time: sasrt_dynamic_cpu_aware)",
            heights[next], was, heights[step], key_budget, budget);
  if (shown_share >= 0.0) {  // port 1224
    RGPU_INFO("[renut] dynamic resolution: the change before showed {:.0f} % of the GPU's time following the pixels "
              "(renut_dynamic_pixel_share {:.0f})", shown_share * 100.0, pixel_share * 100.0);
    shown_share = -1.0;
  }
}

// Port 1063 (clos2-nx, 2026-12-26): see surfaces.h.
void SurfaceTrimRefuseLocked(const HostSurface *surface, int32_t right, int32_t bottom) {
  for (const bool rows : {false, true}) {
    if (rows ? bottom <= int32_t(surface->height) : right <= int32_t(surface->width))
      continue;
    const uint32_t size = rows ? d3d::SurfaceHeight(surface->size_word) : d3d::SurfaceWidth(surface->size_word);
    for (SurfaceTrim &t : SurfaceTrimsLocked(rows)) {
      if (t.from != size || t.refused)
        continue;
      t.refused = true;
      LookupsChangedLocked();  // the next lookup finds the target too small and grows it (GetHostSurfaceSlow)
      RGPU_WARN("[renut] {} {}:{} ended for this run: a resolve of {:08X} reads to {}x{}, past its target's {}x{}",
                rows ? "renut_surface_trim_height" : "renut_surface_trim_width", t.from, t.to, surface->guest_va, right,
                bottom, surface->width, surface->height);
    }
  }
}

void SetTilingExtentLocked(uint32_t width, uint32_t height) {
  width = TrimSurfaceSizeLocked(width, false);  // port 1063: the tiles' rects are as wide as the D3D surface
  height = TrimSurfaceSizeLocked(height, true);
  if (g_tiling_width != width || g_tiling_height != height) {
    // Second part of port 1620: the kept surfaces ask for the extent themselves (SurfaceMemo::Holds). What a draw keeps of its targets
    // does not: other tiles may ask for larger targets than those (and have other rects). The end of the tiles asks for less.
    if ((width | height | g_tiling_width | g_tiling_height) > 0x7FFF || banjo::renut_gpu::g_ab_off_plain == 1123) [[unlikely]]
      LookupsChangedLocked();  // A/B 1123
    else if ((width | height) != 0)
      ++g_surface_epoch;
  }
  g_tiling_width = width;
  g_tiling_height = height;
  g_tiling_extent = SurfaceMemo::ExtentWord(width, height);
}

[[gnu::cold]] void DropTarget(uint64_t key) {
  if (auto it = g_targets.find(key); it != g_targets.end()) {
    RetireTarget(*it->second);
    g_targets.erase(it);
    TargetsChangedLocked();
  }
}

// Port 145 (banjo_renut_keep_unused_targets): kept targets unused for kKeptTargetMs, and the oldest beyond
// banjo_renut_kept_targets, go (tw2de_nx: 250 ms and 24; the views a game switches between come back within a frame,
// and nothing is kept long enough to matter for memory). Swept every frame too (SweepUnusedTargetsLocked).
// Port 1190: renut_kept_targets_frames counts the game's frames instead (half_target_rule.h, KeptTargetExpired).
int32_t KeptTargetFrames() {
  static std::atomic<int64_t> frames_slot{std::numeric_limits<int64_t>::min()};
  return int32_t(::rex::LatchedInt(frames_slot, [] { return int64_t(REXCVAR_GET(renut_kept_targets_frames)); }));
}
int64_t TargetNowMs() {  // (or the frame)
  if (KeptTargetFrames() > 0)
    return int64_t(TextureFrameLocked());
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
void SweepUnusedTargets() {
  if (g_unused_targets.empty())
    return;
  const int64_t now = TargetNowMs();
  for (auto it = g_unused_targets.begin(); it != g_unused_targets.end();) {
    if (KeptTargetExpired(it->second, now, KeptTargetFrames())) {
      DropTarget(it->first);
      it = g_unused_targets.erase(it);
    } else {
      ++it;
    }
  }
  const size_t kept_max = size_t(std::max(1, int(REXCVAR_GET(banjo_renut_kept_targets))));
  while (g_unused_targets.size() > kept_max) {
    auto oldest = std::min_element(g_unused_targets.begin(), g_unused_targets.end(),
                                   [](const auto &a, const auto &b) { return a.second < b.second; });
    DropTarget(oldest->first);
    g_unused_targets.erase(oldest);
  }
}

// A target gets a user again: no longer a kept one.
void UseTarget(uint64_t key) {
  if (++g_target_users[key] == 1 && !g_unused_targets.empty())
    g_unused_targets.erase(key);
}

// A surface stops using its target (destroyed, or its header now describes
// another view); the last user retires it (port 145: or keeps it, banjo_renut_keep_unused_targets).
void UnuseTarget(uint64_t key) {
  auto users = g_target_users.find(key);
  if (users == g_target_users.end() || --users->second)
    return;
  g_target_users.erase(users);
  LookupsChangedLocked();
  ++g_sasrt_table_epoch;  // sasrt-nx (2026-11-09, sasrt_rt_restore_candidates; port 54)
  static std::atomic<int8_t> keep_slot{0};  // port 1178
  const bool keep = ::rex::LatchedFlag(keep_slot, [] { return bool(REXCVAR_GET(banjo_renut_keep_unused_targets)); });
  if (keep && FindTargetLocked(key)) {
    g_unused_targets[key] = TargetNowMs();
    SweepUnusedTargets();
    return;
  }
  DropTarget(key);
}

void SweepUnusedTargetsLocked() { SweepUnusedTargets(); }

HostSurface *FindHostSurfaceLocked(u32 surface_va) {
  auto key = g_surface_keys.find(surface_va);
  if (key == g_surface_keys.end())
    return nullptr;
  HostSurface *target = FindTargetLocked(key->second);
  if (target)
    target->sasrt_used_frame = g_sasrt_frames;  // sasrt-nx (2026-11-09, sasrt_retire_idle_targets_frames; port 58)
  return target;
}

// Port 1439 (host code round, 2026-12-27): a list of targets the caller keeps from one use to the next: more room is a function
// of its own (each push_back had its own copy of it, 250 bytes and more).
[[gnu::noinline, gnu::cold]] static void GrowTargetList(std::vector<HostSurface *> &list) {
  list.reserve(std::max<size_t>(8, 2 * list.capacity()));
}
[[gnu::always_inline]] inline void AddTarget(std::vector<HostSurface *> &list, HostSurface *target) {
  if (list.size() == list.capacity()) [[unlikely]] {
    GrowTargetList(list);
    if (list.size() == list.capacity())
      __builtin_unreachable();
  }
  list.push_back(target);
}
[[gnu::noinline]] static void CopyTargetList(std::vector<HostSurface *> &to, const std::vector<HostSurface *> &from) {
  to = from;
}

// Port 1439: found by a search of all targets.
[[gnu::noinline]] static void FindColorAliasesLocked(const HostSurface *surface, std::vector<HostSurface *> &out) {
  out.clear();
  // TargetKey: the view in the low 32 bits, the host format above.
  if (surface->table_key != HostSurface::kNoTableKey)
    for (const auto &[key, target] : TargetListLocked())
      if (uint32_t(key) == uint32_t(surface->table_key) && target != surface && target->texture && !target->depth)
        AddTarget(out, target);
}

// renut_memo_check: the surface's kept aliases against 'out', just found.
[[gnu::noinline, gnu::cold]] static void CheckColorAliasesLocked(const HostSurface *surface, const std::vector<HostSurface *> &out) {
  if (MemoCheckDue(kMemoColorAliases))
    MemoCompare(kMemoColorAliases, surface->sasrt_aliases == out, surface->table_key, surface->sasrt_aliases.size(), out.size());
}
void ColorAliasesLocked(const HostSurface *surface, std::vector<HostSurface *> &out) {
  if (!surface || surface->depth) {
    out.clear();
    return;
  }
  // sasrt-nx (2026-11-20, sasrt_rt2_color_alias_memo): what the scans found, kept until the table changes (a target
  // built or retired bumps g_sasrt_table_epoch; the scans read the keys, the textures and the depth flags alone).
  const bool memo = sasrt::gpu_round::On(sasrt::gpu_round::kRt2ColorAliasMemo);
  const bool found = memo && surface->sasrt_alias_epoch == g_sasrt_table_epoch;
  if (!found) [[unlikely]] {
    FindColorAliasesLocked(surface, out);
    if (!memo)
      return;
    const uint64_t epoch = g_sasrt_table_epoch ^ MemoMark();
    if (surface->sasrt_alias_epoch == epoch) [[unlikely]]  // (only with renut_memo_check)
      CheckColorAliasesLocked(surface, out);
    CopyTargetList(surface->sasrt_aliases, out);
    surface->sasrt_alias_epoch = epoch;
  } else if (surface->sasrt_aliases.empty()) {
    out.clear();
  } else {
    CopyTargetList(out, surface->sasrt_aliases);
  }
  sasrt::gpu_round::Count(sasrt::gpu_round::kRt2ColorAliasMemo, 1, found ? 0 : 1);
}

// asura-nx (asura_renut_clear_aliases_32bpp):
void DepthColorAliasesLocked(const HostSurface *depth, std::vector<HostSurface *> &out) {
  out.clear();
  if (!depth || !depth->depth)
    return;
  const uint64_t own = depth->table_key;
  if (own == HostSurface::kNoTableKey)
    return;
  constexpr uint64_t kBaseAndPitch = 0x3FFFFFFull;
  for (const auto &[key, c] : TargetListLocked()) {
    if (c->depth || !c->texture || (key & kBaseAndPitch) != (own & kBaseAndPitch) ||
        ((key >> 26) & 3) != ((own >> 26) & 3) || c->samples != depth->samples ||
        c->scale != depth->scale)
      continue;
    const u32 cf = (u32(c->color_info_word) >> 16) & 0xF;
    if (cf == 0 || cf == 1 || cf == 2 || cf == 3 || cf == 10 || cf == 12)
      out.push_back(c);
  }
}

// Port 1621: see surfaces.h (HostSurface::met_epoch).
[[gnu::noinline]] void ClearMeetsLocked(HostSurface *surface, int32_t width, int32_t height) {
  static std::vector<HostSurface *> found;  // (render thread only, as ClearTargets' own)
  bool others = false;
  size_t count = 0;
  HostSurface *wiped[HostSurface::kMetMost] = {};
  if (surface->depth) {
    others = !DepthRowAliasesLocked(surface).empty();
  } else {
    ColorAliasesLocked(surface, found);
    others = !found.empty();
    ColorEdramWipedLocked(surface, plume::RenderRect(0, 0, width, height), found);  // (it reads the rect's size alone)
    count = found.size() <= HostSurface::kMetMost ? found.size() : HostSurface::kMetMany;
    if (count != HostSurface::kMetMany)
      std::copy(found.begin(), found.end(), wiped);
  }
  const uint64_t epoch = g_sasrt_table_epoch ^ MemoMark();
  if (surface->met_epoch == epoch && surface->met_width == width && surface->met_height == height && MemoCheckDue(kMemoClearMeets)) [[unlikely]]
    MemoCompare(kMemoClearMeets, surface->met_others == others && surface->met_wiped_count == count &&
                                     std::equal(std::begin(wiped), std::end(wiped), std::begin(surface->met_wiped)),
                surface->table_key, surface->met_wiped_count | uint64_t(surface->met_others) << 8, count | uint64_t(others) << 8);
  surface->met_epoch = epoch;
  surface->met_width = width;
  surface->met_height = height;
  surface->met_others = others;
  surface->met_wiped_count = uint8_t(count);
  std::copy(std::begin(wiped), std::end(wiped), std::begin(surface->met_wiped));
}

// Port 1074 (nfsmw-nx's DepthRowAliasesLocked, 2026-12-26): see surfaces.h. Reworked: guest MSAA too, memoised (the peer
// searched the table twice at every depth clear), and no target grown for tiling (its rows below the tile are no EDRAM rows).
const std::vector<std::pair<HostSurface *, int32_t>> &FindDepthRowAliasesLocked(const HostSurface *depth) {
  static const std::vector<std::pair<HostSurface *, int32_t>> kNone;
  if (!depth || !depth->depth)
    return kNone;
  if (depth->row_alias_epoch == g_sasrt_table_epoch)
    return depth->row_aliases;
  depth->row_aliases.clear();
  depth->row_alias_epoch = g_sasrt_table_epoch;
  // TargetKey: base 0-11, pitch 12-25, guest MSAA 26-27, depth 28, scale 29-31, host format 32-55, host samples 56-57.
  const uint64_t own = depth->table_key;
  if (own == HostSurface::kNoTableKey)
    return depth->row_aliases;
  constexpr uint64_t kBaseMask = 0xFFFull;
  const uint32_t pitch = uint32_t(own >> 12) & 0x3FFFu, msaa = uint32_t(own >> 26) & 3u;
  const auto fits = [&](const HostSurface *s, uint64_t key) {
    const uint32_t height = d3d::SurfaceHeight(s->size_word);
    return s->width <= d3d::SurfaceWidth(s->size_word) && s->height <= height &&
           EdramViewFits(pitch, msaa, int32_t(key & kBaseMask), height);
  };
  if (!fits(depth, own))
    return depth->row_aliases;
  for (const auto &[key, s] : TargetListLocked()) {
    if ((key & ~kBaseMask) != (own & ~kBaseMask) || s == depth || !s->texture || !s->depth || !fits(s, key))
      continue;
    const EdramRowShift shift = EdramRowShiftOf(pitch, msaa, int32_t(own & kBaseMask), int32_t(key & kBaseMask));
    if (shift.same_memory)
      depth->row_aliases.emplace_back(s, shift.rows);
  }
  return depth->row_aliases;
}

// blur-nx (2026-11-10, port 76; its keys 218 and 220): the EDRAM tiles of a colour target, exactly (edram_wipe_rule.h).
static EdramSpan EdramSpanOf(const HostSurface *s) { return EdramSpanFor(s->info_word, s->color_info_word, s->height); }

// The targets a clear of 'rect' of 'surface' fills whole by their exact EDRAM tiles (ColorEdramWipedLocked).
[[gnu::noinline]] static void ColorEdramWipedExactLocked(const HostSurface *surface, const plume::RenderRect &rect,
                                                         std::vector<HostSurface *> &out) {
  const uint64_t own = surface->table_key;
  const EdramSpan c = EdramSpanOf(surface);
  if (!c.columns)
    return;
  // The tiles the rect fills whole: columns c0..c1, rows r0..r1 of the clearing surface's span.
  const u32 left = u32(std::max(rect.left, 0)) * c.samples_x, right = u32(std::max(rect.right, 0)) * c.samples_x;
  const u32 top = u32(std::max(rect.top, 0)) * c.samples_y, bottom = u32(std::max(rect.bottom, 0)) * c.samples_y;
  const u32 c0 = (left + c.tile_samples_x - 1) / c.tile_samples_x, c1 = std::min(right / c.tile_samples_x, c.columns);
  const u32 r0 = (top + 15) / 16, r1 = std::min(bottom / 16, c.rows);
  if (c1 <= c0 || r1 <= r0)
    return;
  for (const auto &[key, target] : TargetListLocked()) {
    if (uint32_t(key) == uint32_t(own) || !target->texture || target->depth)
      continue;
    const EdramSpan t = EdramSpanOf(target);
    if (EdramSpansIntersect(c, t) && EdramTilesInside(c, t, c0, c1, r0, r1))  // port 1439: by runs of tiles
      AddTarget(out, target);
  }
}

// vivapinata-nx (2026-11-04, e242c74b; see surfaces.h).
void ColorEdramWipedLocked(const HostSurface *surface, const plume::RenderRect &rect, std::vector<HostSurface *> &out) {
  out.clear();
  if (!surface || surface->depth)
    return;
  // TargetKey: the base tile in the low 12 bits, the samples at bit 26 (0: 1, 1: 2, 2: 4), the view in the low 32 bits.
  const uint64_t own = surface->table_key;
  if (own == HostSurface::kNoTableKey)
    return;
  // blur-nx (2026-11-10, port 76; its key 218: blur_renut_wipe_overwritten): exactly: a target is wiped when every one of
  // its tiles is a tile the clear fills whole (the tile rows and columns of the rect, its partly covered edge tiles left
  // out), whatever its base (below, off: the same base tile, and a tile count no greater than the clear's).
  if (banjo::renut_gpu::WipeOverwrittenOn()) {
    ColorEdramWipedExactLocked(surface, rect, out);  // (out of line since port 1439: the key is off in most games)
    return;
  }
  // A tile is 80x16 samples: at 2 samples a pixel is 80x8 pixels, at 4 samples 40x8. Whole tiles of the clear, at 32 bits a sample:
  // a 64-bit target takes twice the tiles, and is left alone unless these cover it as 32-bit ones would.
  const uint32_t cleared = EdramTilesFilled(own, rect.right - rect.left, rect.bottom - rect.top);
  for (const auto &[key, target] : TargetListLocked()) {
    if ((key & 0xFFF) != (own & 0xFFF) || uint32_t(key) == uint32_t(own) || !target->texture || target->depth)
      continue;
    const uint32_t columns = (uint32_t(target->width) * (((key >> 26) & 3) >= 2 ? 2u : 1u) + 79u) / 80u;
    const uint32_t rows = (uint32_t(target->height) * (((key >> 26) & 3) >= 1 ? 2u : 1u) + 15u) / 16u;
    if (columns * rows <= cleared)
      AddTarget(out, target);
  }
}

inline constexpr uint64_t kNoSurfaceKey = HostSurface::kNoTableKey;  // port 1439: no TargetKey
HostSurface *GetHostSurfaceSlow(u32 surface_va, const d3d::SurfaceDesc *desc, uint64_t &bound_key);

// blur-nx (2026-11-10, port 76; its key 215: blur_renut_stack_surface_headers): headers of surfaces on the stack, as the
// game bound them (NoteSurfaceHeader, game threads); the render thread reads a surface's header when it replays, by
// which time a temporary D3DSurface on the stack has been overwritten. Blur builds one for the clear and resolve that
// put its 640x360 motion-blur source in place: read later it was zeros (an empty 1x1 surface), and the frame lost its
// motion blur. The operation's own copy (CaptureStackHeaders) comes first; this table is a counted fallback.
NotedHeaders<d3d::SurfaceDesc> g_stack_headers;  // (its own lock)
// Port 1264 (MPayne3-nx, maafeu, 2026-12-26): see noted_headers.h.
REXCVAR_DEFINE_BOOL(renut_surface_headers_kept, true, "Renut",
                    "With banjo_renut_all_surface_headers: a draw takes its surfaces' noted headers from its thread's own "
                    "copies while no bind has changed one, not under the table's lock, up to five times a draw. The same "
                    "headers. false: the lock and a lookup each, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
inline bool StackVa(u32 va) { return va >= 0x70000000u && va < 0x80000000u; }

// Port 174 (from rehatched-nx, its commit e0794e0b of 2026-11-16; banjo_renut_all_surface_headers): Angry Birds Trilogy
// re-points one heap header between 1280-, 640- and 320-pitch views of EDRAM several times a frame; the device holds
// only the address, the same for each. The render thread read the header when it replayed a draw, by which time the
// game had often re-pointed it (its sprites and the bloom downsample went to the wrong view). The console's GPU takes a
// surface's layout when it is bound (SetRenderTarget / SetDepthStencilSurface write RB_SURFACE_INFO and RB_COLOR_INFO).
// With the key on, every bound surface's header is kept as it was at its bind (NoteSurfaceHeader) and captured with each
// operation (CaptureStackHeaders), not only the stack's (blur_renut_stack_surface_headers). Off: as before.
RENUT_SWITCH_HOT(AllSurfaceHeadersOn, ::banjo::renut_gpu::kDsAllSurfaceHeaders)  // pgr4-nx (2026-12-09, the inlining pass)
bool AllSurfaceHeadersOn_slow_() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(banjo_renut_all_surface_headers)); });
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsAllSurfaceHeaders, on);
}
inline bool CapturedHeaderVa(u32 va) { return AllSurfaceHeadersOn() || StackVa(va); }

// blur-nx (2026-11-10, port 76; its key 218: blur_renut_wipe_overwritten; see surfaces.h).
bool OverlapWrittenSinceLocked(const HostSurface *surface, uint64_t seq) {
  if (!surface || surface->depth || surface->table_key == HostSurface::kNoTableKey)
    return false;
  // Any other colour target whose EDRAM tiles meet this one's (EdramSpanOf), written after 'seq'.
  const EdramSpan mine = EdramSpanOf(surface);
  for (const auto &[key, target] : TargetListLocked()) {
    (void)key;
    if (target->write_seq > seq && target != surface && target->texture && !target->depth &&
        EdramSpansIntersect(mine, EdramSpanOf(target)))
      return true;
  }
  return false;
}

// blur-nx (2026-11-11, port 76; its key 220: blur_renut_edram_inherit; see surfaces.h).
bool EdramInheritSpanLocked(const HostSurface *surface, u32 &bits, u32 &rows) {
  if (!surface || surface->depth)
    return false;
  const EdramSpan e = EdramSpanOf(surface);
  // More than the EDRAM's 2048 tiles: a predicated-tiling target backing every tile (its layout wraps; not one view).
  if (!e.count() || e.count() > 2048 || e.columns > 0xFFF)
    return false;
  bits = (e.base & 0xFFFu) | (e.columns << 12) | ((e.samples_x == 2 ? 1u : 0u) << 24) |
         ((e.samples_y == 2 ? 1u : 0u) << 25) | ((e.tile_samples_x == 40 ? 1u : 0u) << 26);
  rows = e.rows;
  return true;
}

// blur-nx (2026-11-11, port 76; its key 220: blur_renut_edram_inherit; see surfaces.h).
void EdramInheritSourcesLocked(const HostSurface *target, std::vector<HostSurface *> &out, u32 &skipped) {
  out.clear();
  skipped = 0;
  if (!target || target->depth || !target->texture)
    return;
  const EdramSpan mine = EdramSpanOf(target);
  if (!mine.count() || mine.count() > 2048)
    return;  // a predicated-tiling target backing every tile (EdramInheritSpanLocked)
  const u32 format = (u32(target->color_info_word) >> 16) & 0xF;
  for (const auto &[key, other] : TargetListLocked()) {
    (void)key;
    if (other->write_seq <= target->write_seq || !other->texture || other->depth)  // ('target' itself: not past its own)
      continue;
    const EdramSpan theirs = EdramSpanOf(other);
    if (!EdramSpansIntersect(mine, theirs))
      continue;
    if (theirs.count() > 2048) {
      ++skipped;  // a predicated-tiling target backing every tile: its samples have no single place in the EDRAM
      continue;
    }
    // The same EDRAM format (so the same word means the same value, whatever each host target's precision) and both
    // at the guest's scale (the console's layout is in guest samples).
    if (((u32(other->color_info_word) >> 16) & 0xF) != format || theirs.tile_samples_x != mine.tile_samples_x ||
        other->scale.code != 0 || target->scale.code != 0) {
      ++skipped;
      continue;
    }
    out.push_back(other);
  }
  // Newest first, each keeps the target's tiles no newer one already covers; one left with none is dropped (on the
  // console a later write over the same tiles is what they hold). Then oldest first, the order they are drawn in.
  std::sort(out.begin(), out.end(), [](const HostSurface *a, const HostSurface *b) { return a->write_seq > b->write_seq; });
  static std::vector<uint8_t> covered;
  covered.assign(mine.count(), 0);
  size_t kept = 0;
  for (HostSurface *source : out) {
    const EdramSpan theirs = EdramSpanOf(source);
    bool adds = false;
    for (u32 j = 0; j < mine.count(); ++j) {
      if (covered[j] || ((((mine.base + j) & 2047u) - theirs.base) & 2047u) >= theirs.count())
        continue;
      covered[j] = 1;
      adds = true;
    }
    if (adds)
      out[kept++] = source;
  }
  out.resize(kept);
  std::reverse(out.begin(), out.end());
}

// blur-nx (2026-11-10, port 76; its key 216: blur_renut_sample_grid_resolve; see surfaces.h).
HostSurface *SampleGridAliasLocked(const HostSurface *s) {
  if (!s || s->depth)
    return nullptr;
  // The single-sampled target of the view's sample grid: 4x is 2x2 samples a pixel (twice the pitch), 2x is 1x2 (the
  // same pitch; its rows are the samples' rows).
  // blur-nx (2026-11-13, MSAA lowered): the console's sample count (the header's), not the host target's: msaa_level
  // may make a 4x view single-sampled here, and the trick is the console's EDRAM layout, which stays 4x.
  u32 across = 0;
  const plume::RenderSampleCounts guest = SampleCount(s->info_word);
  if (guest == plume::RenderSampleCount::COUNT_4)
    across = 2;
  else if (guest == plume::RenderSampleCount::COUNT_2)
    across = 1;
  else
    return nullptr;
  const u32 pitch = u32(s->info_word) & 0x3FFF;
  if (!pitch || pitch * across > 0x3FFF)
    return nullptr;
  // TargetKey's layout: the base tile, the pitch, the samples (0: 1), not depth, the scale code, the host format.
  const uint64_t key = uint64_t(u32(s->color_info_word) & 0xFFF) | uint64_t(pitch * across) << 12 |
                       uint64_t(s->scale.code & 7) << 29 | uint64_t(u32(s->format)) << 32;
  HostSurface *target = FindTargetLocked(key);
  if (!target || !target->texture || target->samples != plume::RenderSampleCount::COUNT_1)
    return nullptr;
  // Port 2020 (juiced2-nx): and it holds them all (the size it has on the console: a trimmed target's is the larger).
  uint32_t width, height;
  SurfaceD3DSizeLocked(target, width, height);
  return SampleGridCheckedOn() && !SampleGridHoldsView(s->width, s->height, across, width, height) ? nullptr : target;
}
bool SampleGridCheckedOn() {
  static const bool on = REXCVAR_GET(renut_sample_grid_checked);
  return on;
}

// blur-nx (2026-11-10, port 76; its key 215; see surfaces.h): the operation being replayed (render thread).

// ssasr-nx (2026-11-26, batch 4 #17, ssasr_renut_host50): the draw's surfaces first, with the keys latched (two calls
// and three statics' guards a draw before: 0.09 ms a frame of the game thread): with only the stack's headers kept
// (banjo_renut_all_surface_headers off, the default) and none of the five bound surfaces on the stack (the usual
// draw), nothing is captured, as the loop below finds. 1: off, 2: the stack's, 3: every bound surface's.
[[gnu::noinline, gnu::cold]] int LatchStackHeaderMode() {
  const bool on = REXCVAR_GET(blur_renut_stack_surface_headers);
  g_stack_header_mode = !on ? 1 : AllSurfaceHeadersOn() ? 3 : 2;
  return g_stack_header_mode;
}

int StackHeaderModeNow() { return g_stack_header_mode ? g_stack_header_mode : LatchStackHeaderMode(); }

// Port 1439 (host code round, 2026-12-27): the capture itself (one of the five is on the stack, or every bound surface's
// header is kept), and the first draw's latch and the census: out of line.
[[gnu::noinline]] static void CaptureBoundHeaders(const u8 *device, StackHeaderSet &out) {
  if (!device || !banjo::renut_gpu::StackSurfaceHeadersOn())
    return;
  const auto be = [device](u32 off) {
    return u32(device[off]) << 24 | u32(device[off + 1]) << 16 | u32(device[off + 2]) << 8 | u32(device[off + 3]);
  };
  const u32 vas[5] = {be(d3d::kDeviceOffsetRenderTargets), be(d3d::kDeviceOffsetRenderTargets + 4),
                      be(d3d::kDeviceOffsetRenderTargets + 8), be(d3d::kDeviceOffsetRenderTargets + 12),
                      be(d3d::kDeviceOffsetDepthStencil)};
  for (const u32 va : vas) {
    if (!va || !CapturedHeaderVa(va) || out.count >= 5)  // port 174: every bound surface with the key on
      continue;
    // Port 174 (rehatched-nx): with the key on, the header as it was when the surface was bound (NoteSurfaceHeader), as
    // the console's GPU has it.
    if (AllSurfaceHeadersOn()) {
      static const bool keep = REXCVAR_GET(renut_surface_headers_kept);  // port 1264
      thread_local NotedHeaders<d3d::SurfaceDesc>::Kept kept;
      if (keep ? g_stack_headers.FindKept(va, out.desc[out.count], kept) : g_stack_headers.Find(va, out.desc[out.count])) {
        out.va[out.count] = va;
        ++out.count;
        continue;
      }
    }
    if (const auto *header = GuestPtr<const u8>(va)) {  // nfsmw-nx (2026-12-09): d3d::SurfaceDescOf
      out.va[out.count] = va;
      out.desc[out.count] = d3d::SurfaceDescOf(header);
      ++out.count;
    }
  }
}
[[gnu::noinline, gnu::cold]] static void CountStackChecks(bool any) {  // ssasr-nx (2026-11-27, the release census)
  ::ssasr::host50::Add(::ssasr::host50::kStackChecks);
  if (any)
    ::ssasr::host50::Add(::ssasr::host50::kStackSurfaces);
}

void CaptureStackHeaders(const u8 *device, StackHeaderSet &out) {
  out.count = 0;
  if (g_stack_header_mode == 1)  // port 1439: the key is off: nothing is kept on any way below (StackSurfaceHeadersOn), asked first
    return;
  if (::ssasr::host50::On(17) && device) {
    const int mode = g_stack_header_mode ? g_stack_header_mode : LatchStackHeaderMode();
    if (mode == 1 || banjo::renut_gpu::g_ab_off_plain == 215)  // (StackSurfaceHeadersOn's A/B half)
      return;
    if (mode == 2) {
      u32 w[5];
      std::memcpy(w, device + d3d::kDeviceOffsetRenderTargets, 16);
      std::memcpy(w + 4, device + d3d::kDeviceOffsetDepthStencil, 4);
      // (StackVa of each big-endian word: its first byte is 0x70 to 0x7F)
      bool any = false;
      for (const u32 v : w)
        any |= (v & 0xF0u) == 0x70u;
      if (::ssasr::host50::CensusOn()) [[unlikely]]
        CountStackChecks(any);
      if (!any) [[likely]]
        return;
    }
  }
  CaptureBoundHeaders(device, out);
}

// (SetReplayStackHeaders: inline in surfaces.h since 2026-12-09)

// Port 458 (2026-11-30): see surfaces.h.
bool KeptSurfaceDescLocked(u32 surface_va, d3d::SurfaceDesc &out) {
  if (!CapturedHeaderVa(surface_va) || !banjo::renut_gpu::StackSurfaceHeadersOn())
    return false;
  if (const StackHeaderSet *set = g_replay_stack_headers) {
    for (u32 i = 0; i < set->count; ++i) {
      if (set->va[i] == surface_va) {
        out = set->desc[i];
        return true;
      }
    }
  }
  return StackVa(surface_va) && g_stack_headers.Find(surface_va, out);
}

void KeepSurfaceHeader(u32 surface_va) {
  if (!g_stack_header_mode)
    LatchStackHeaderMode();  // (HeaderMayBeKept answers in line from now on)
  if (!CapturedHeaderVa(surface_va) || !banjo::renut_gpu::StackSurfaceHeadersOn())  // port 174
    return;
  // nfsmw-nx (2026-12-09): through d3d::SurfaceDescOf (NFSMW's surface keeps these words elsewhere).
  const auto *desc_header = GuestPtr<const u8>(surface_va);
  const d3d::SurfaceDesc desc_view = desc_header ? d3d::SurfaceDescOf(desc_header) : d3d::SurfaceDesc{};
  const d3d::SurfaceDesc *desc = desc_header ? &desc_view : nullptr;
  if (!desc)
    return;
  g_stack_headers.Note(surface_va, *desc);
}

// Port 1439 (host code round, 2026-12-27): GetHostSurfaceLocked's rare parts, each a function of its own.
// Port 174 and blur_renut_stack_surface_headers: the header of a surface kept as it was at its bind: the words in 'copy', or the
// live ones at 'desc'.
[[gnu::noinline]] static const d3d::SurfaceDesc *BoundHeaderLocked(u32 surface_va, const d3d::SurfaceDesc *desc,
                                                                   d3d::SurfaceDesc &copy) {
  if (!CapturedHeaderVa(surface_va) || !banjo::renut_gpu::StackSurfaceHeadersOn())
    return desc;
  if (const StackHeaderSet *set = g_replay_stack_headers) {  // the replayed operation's own
    for (u32 i = 0; i < set->count; ++i) {
      if (set->va[i] == surface_va) {
        copy = set->desc[i];
        return &copy;
      }
    }
  }
  // port 174: the last-bound fallback stays for the stack's (a heap header the operation did not capture is read live)
  if (StackVa(surface_va)) {  // a path that captured none: as last bound (counted: none is expected)
    if (g_stack_headers.Find(surface_va, copy)) {
      static uint64_t fallbacks = 0;
      if (const uint64_t n = ++fallbacks; n <= 4 || (n & (n - 1)) == 0)
        RGPU_WARN("[renut] stack surface {:08X} read with its last bound header: the operation captured none ({} so "
                  "far; blur_renut_stack_surface_headers)", surface_va, n);
      return &copy;
    }
  }
  return desc;
}
// While a redirect to a UI target is on (g_ui_redirects): the target that stands for 'surface'.
[[gnu::noinline]] static HostSurface *RedirectedLocked(HostSurface *surface) {
  // banjo-nx (2026-10-21, internal resolution): the composite's target after the composite: its UI target.
  if (g_ui.redirect && surface && surface == g_ui.scene)
    return g_ui.surface.get();
  if (g_ui_depth.redirect && surface && surface == g_ui_depth.scene)
    return g_ui_depth.surface.get();
  if (g_ui_follow.redirect && surface && surface == g_ui_follow.scene)  // 2026-12-18
    return g_ui_follow.surface.get();
  return surface;
}
// The memo has no answer for these words: found or made, and kept in 'memo' (null: banjo_renut_cpu_memos is off).
[[gnu::noinline]] static HostSurface *GetHostSurfaceKept(u32 surface_va, const d3d::SurfaceDesc *desc, SurfaceMemo *memo) {
  CountPass(kPassLookups);
  uint64_t key = memo && memo->va == surface_va && memo->keys_version == g_surface_keys_version ? memo->key : kNoSurfaceKey;
  HostSurface *result = GetHostSurfaceSlow(surface_va, desc, key);
  if (!result)
    return nullptr;
  result->sasrt_used_frame = g_sasrt_frames;  // sasrt-nx (2026-11-09, sasrt_retire_idle_targets_frames; port 58)
  if (memo)
    *memo = {.words = HeaderWords::Of(desc), .epoch = g_lookup_epoch ^ g_memo_mark, .surface = result, .key = key,
             .keys_version = g_surface_keys_version, .va = surface_va, .size = SurfaceMemo::ExtentWord(result->width, result->height)};  // (g_memo_mark: read by LookUpHostSurfaceLocked)
  return result;
}

// 'surface', bound now with another RB_COLOR_INFO than at its last bind.
[[gnu::noinline]] static HostSurface *TakeColorInfoLocked(HostSurface *surface, u32 color_info) {
  // Port 429 (2026-11-30; Theft4-NX's U18 MAX, renut_color_info_epoch): another RB_COLOR_INFO over the same surface
  // (its gamma bit or colour exponent bias, which MakeKey reads) is a new surface for the fast path's kept answers
  // (render/draw.cpp RenderStateIdLocked).
  // Port 449 (2026-11-30): only the bits the kept answers read (ColorInfoEpochBits).
  if (ColorInfoEpochChange(surface->color_info_word, color_info))
    TargetsStateChangedLocked();
  surface->color_info_word = color_info;  // halo3-nx
  return g_ui_redirects ? RedirectedLocked(surface) : surface;
}
// The answer for these words when 'm' has it (nullptr: it has not), the surface's words set to them as the lookup sets them.
// The RB_COLOR_INFO is left to the caller, in 'color_info'.
[[gnu::always_inline]] inline HostSurface *SurfaceOfMemoLocked(const SurfaceMemo &m, u32 surface_va,
                                                               const d3d::SurfaceDesc *desc, u32 &color_info) {
  const HeaderWords w = HeaderWords::Of(desc);
  if (!m.Holds(surface_va, w)) [[unlikely]]
    return nullptr;
  HostSurface *surface = m.surface;
  const uint64_t info_color = SwapWordPair(w.info_color), size_format = SwapWordPair(w.size_format);
  surface->size_word = u32(size_format);
  surface->info_word = u32(info_color);
  surface->format_word = u32(size_format >> 32);
  surface->sasrt_used_frame = g_sasrt_frames;  // sasrt-nx (2026-11-09, sasrt_retire_idle_targets_frames; port 58)
  color_info = u32(info_color >> 32);
  return surface;
}
// renut_memo_check: the answer kept in 'memo' taken as without the key, or, at each n-th, the whole look-up beside it, whose
// answer it is then. (The kept surface is only compared until it is known to be the right one.)
[[gnu::noinline, gnu::cold]] static HostSurface *CheckedHostSurfaceLocked(u32 surface_va, const d3d::SurfaceDesc *live,
                                                                          SurfaceMemo &memo) {
  const d3d::SurfaceDesc once = *live;  // both read the same words, whatever the game writes meanwhile
  const HeaderWords w = HeaderWords::Of(&once);
  if (memo.va == surface_va && memo.keys_version == g_surface_keys_version && MemoCheckDue(kMemoSurfaceKey)) {
    const auto it = g_surface_keys.find(surface_va);
    const uint64_t key = it != g_surface_keys.end() ? it->second : kNoSurfaceKey;
    MemoCompare(kMemoSurfaceKey, memo.key == key, surface_va, memo.key, key);
    memo.key = key;
  }
  SurfaceMemo kept = memo;
  kept.epoch ^= kMemoMark;
  const bool held = kept.Holds(surface_va, w);
  if (held && !MemoCheckDue(kMemoSurface)) {
    u32 color_info;
    HostSurface *const surface = SurfaceOfMemoLocked(kept, surface_va, &once, color_info);
    return TakeColorInfoLocked(surface, color_info);
  }
  const uint64_t built = g_sasrt_table_epoch;
  if (held)
    memo.keys_version = 0;  // the table's key looked up too
  HostSurface *const surface = GetHostSurfaceKept(surface_va, &once, &memo);
  if (held) {
    // The same target, none made (again) for it, and its words those the kept answer would have set.
    const uint64_t info_color = SwapWordPair(w.info_color), size_format = SwapWordPair(w.size_format);
    const bool same = surface && surface == kept.surface && built == g_sasrt_table_epoch &&
                      u32(surface->size_word) == u32(size_format) && u32(surface->info_word) == u32(info_color) &&
                      u32(surface->format_word) == u32(size_format >> 32) &&
                      u32(surface->color_info_word) == u32(info_color >> 32);
    MemoCompare(kMemoSurface, same, surface_va, MemoWord(kept.surface), MemoWord(surface));
  }
  return g_ui_redirects ? RedirectedLocked(surface) : surface;
}
// Which part of the VA's hash chooses its entry: sasrt_rt3_surface_memo_256's, set by each miss.
constexpr uint8_t &g_surface_memo_shift = g_pass_state.surface_memo_shift;
// (SurfaceMemoHash: render/ask_ahead.h)

// The whole lookup: no kept answer, the first ones, and a surface whose header is kept as it was at its bind.
[[gnu::noinline]] static HostSurface *LookUpHostSurfaceLocked(u32 surface_va) {
  // Targets made before the first Swap are of the configured scale too.
  if (!g_resolution_latched) [[unlikely]]
    LatchResolutionScaleLocked();
  // nfsmw-nx (2026-12-09): through d3d::SurfaceDescOf (NFSMW's surface keeps these words elsewhere).
  const auto *header = GuestPtr<const u8>(surface_va);
  if (!header)
    return nullptr;
  const d3d::SurfaceDesc live = d3d::SurfaceDescOf(header);
  const d3d::SurfaceDesc *desc = &live;
  d3d::SurfaceDesc bound;  // blur-nx (2026-11-10, port 76; its key 215: blur_renut_stack_surface_headers)
  if (HeaderMayBeKept(surface_va)) [[unlikely]]  // port 174
    desc = BoundHeaderLocked(surface_va, desc, bound);
  g_surface_memo_shift = sasrt::gpu_round::On(sasrt::gpu_round::kRt3SurfaceMemo256) ? 24 : 26;
  SurfaceMemo *memo = nullptr;
  if (banjo::renut_gpu::CpuMemosOn()) {
    memo = &g_surface_memo[SurfaceMemoHash(surface_va) >> g_surface_memo_shift];
    u32 color_info;
    if (HostSurface *surface = SurfaceOfMemoLocked(*memo, surface_va, desc, color_info))
      return TakeColorInfoLocked(surface, color_info);  // (nothing for the same RB_COLOR_INFO but the redirect)
    if (MemoMark()) [[unlikely]]
      return CheckedHostSurfaceLocked(surface_va, desc, *memo);
  }
  HostSurface *surface = GetHostSurfaceKept(surface_va, desc, memo);
  return g_ui_redirects ? RedirectedLocked(surface) : surface;
}

// Port 1439 (host code round, 2026-12-27): the kept answer alone, without a frame. What the memo's entry was made under needs no
// test here: with banjo_renut_cpu_memos off none is ever made, and the first is made once the scale is latched.
HostSurface *GetHostSurfaceLocked(u32 surface_va) {
  if (!surface_va)
    return nullptr;
  if (HeaderMayBeKept(surface_va)) [[unlikely]]
    return LookUpHostSurfaceLocked(surface_va);
#if defined(__SWITCH__)
  const u8 *base = detail::g_guest_vbase.load(std::memory_order_relaxed);
  if (!base) [[unlikely]]
    return LookUpHostSurfaceLocked(surface_va);
  const u8 *header = base + surface_va;
#else
  const auto *header = GuestPtr<const u8>(surface_va);
  if (!header)
    return nullptr;
#endif
  // nfsmw-nx (2026-12-09): through d3d::SurfaceDescOf (NFSMW's surface keeps these words elsewhere).
  const d3d::SurfaceDesc live = d3d::SurfaceDescOf(header);
  const d3d::SurfaceDesc *desc = &live;
  u32 color_info;
  HostSurface *surface =
      SurfaceOfMemoLocked(g_surface_memo[SurfaceMemoHash(surface_va) >> g_surface_memo_shift], surface_va, desc, color_info);
  if (!surface) [[unlikely]]
    return LookUpHostSurfaceLocked(surface_va);
  if (surface->color_info_word != color_info) [[unlikely]]
    return TakeColorInfoLocked(surface, color_info);
  return g_ui_redirects ? RedirectedLocked(surface) : surface;
}

bool UiRedirectedLocked() { return g_ui.redirect; }

void NoteCompositeLocked() { g_composite_seen = true; }

void RedirectToUiSurfaceLocked() {
  if (g_ui.scene && g_ui.surface && g_ui.surface->texture && !g_ui.redirect) {
    g_ui.redirect = true;
    NoteUiRedirects();
    g_ui_redirect_end = 0;
    if (UiTraceLocked())
      RGPU_INFO("[drawlog] UI redirect on: {:08X} answers its UI target", g_ui.scene->guest_va);
    TargetsStateChangedLocked();
  }
}

void RedirectDepthToUiLocked() {
  if (g_ui_depth.scene && g_ui_depth.surface && g_ui_depth.surface->texture && !g_ui_depth.redirect) {
    g_ui_depth.redirect = true;
    NoteUiRedirects();
    TargetsStateChangedLocked();
  }
}


#if !defined(SSASR_NO_AB) && defined(__SWITCH__)
// ssasr-nx (2026-12-01, the docked variants' prediction; test builds only, compiled out of the release's SSASR_NO_AB):
// N seconds after the first ask, the mode is taken as the other one, as a dock or an undock mid-session would make it:
// the other internal height then takes scale code 6 (CodeForHeightLocked), and the pipeline list records what the
// variant cache tool's --code-copy 4:6 predicts. 0: the console's own mode.
REXCVAR_DEFINE_INT32(ssasr_diag_mode_flip_s, 0, "SSASR/Diagnostics",
                     "Test builds: N seconds after start the console's mode is taken as the other one (a dock or an "
                     "undock mid-session), 0 off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#endif

bool ConsoleDocked() {
#if defined(__SWITCH__)
  const bool docked = rex::ui::switch_saltynx::BaseMode(appletGetOperationMode() == AppletOperationMode_Console);
#if !defined(SSASR_NO_AB)
  static std::atomic<int64_t> flip_s_slot{std::numeric_limits<int64_t>::min()};  // port 1178
  const int32_t flip_s = ::rex::LatchedInt(flip_s_slot, [] { return REXCVAR_GET(ssasr_diag_mode_flip_s); });
  if (flip_s > 0) [[unlikely]] {
    static const auto t0 = std::chrono::steady_clock::now();
    if (std::chrono::steady_clock::now() - t0 >= std::chrono::seconds(flip_s))
      return !docked;
  }
#endif
  return docked;
#else
  return false;
#endif
}

namespace {

// The UI target 'u' for 'scene' (colour or depth): kept while it fits, made again otherwise.
// Port 395 (Gears-NX, 2026-11-22; renut_ui_target_keep): the colour hand-over gives the composite's target a new image
// at each whole clear (a new generation every frame in Gears' 522-line cutscenes: 503 UI targets made in some shots,
// one a frame), and the UI target, written whole from the scene at every composite, only has to match its size,
// format and samples: kept across the scene's generations and objects. false: made again for a new one, as before.
bool UiTargetKeepOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_ui_target_keep)); });
  return on;
}
HostSurface *MakeUiTarget(UiTarget &u, HostSurface *scene) {
  if (!scene || !scene->texture)
    return nullptr;
  HostSurface *ui = u.surface.get();
  if (ui && ui->texture && (UiTargetKeepOn() || (u.scene == scene && u.scene_generation == scene->generation)) &&
      ui->scale == g_ui_scale && ui->width == scene->width && ui->height == scene->height &&
      ui->format == scene->format && ui->samples == scene->samples) {
    u.scene = scene;  // port 395: now for this scene and generation
    u.scene_generation = scene->generation;
    ui->size_word = scene->size_word;
    ui->info_word = scene->info_word;
    ui->format_word = scene->format_word;
    return ui;
  }
  if (!ui) {
    u.surface = std::make_unique<HostSurface>();
    ui = u.surface.get();
  } else if (ui->texture) {
    RetireTarget(*ui);
  }
  ui->guest_va = scene->guest_va;
  ui->size_word = scene->size_word;
  ui->info_word = scene->info_word;
  ui->format_word = scene->format_word;
  ui->width = scene->width;
  ui->height = scene->height;
  ui->scale = g_ui_scale;
  ui->depth = scene->depth;
  ui->format = scene->format;
  ui->samples = scene->samples;
  ui->writes = 0;
  ui->rr_open = ui->rr_live;  // pgr4-nx (A/B 509): a whole union of the old size is not one of this size
  std::fill(std::begin(ui->profile_labels), std::end(ui->profile_labels), UINT32_MAX);
  const uint32_t host_width = ui->scale.Size(ui->width), host_height = ui->scale.Size(ui->height);
  plume::RenderDevice *device = Video::Device();
  const plume::RenderMultisampling multisampling(ui->samples);
  ui->texture = device->createTexture(
      ui->depth ? plume::RenderTextureDesc::DepthTarget(host_width, host_height, ui->format, multisampling)
                : plume::RenderTextureDesc::ColorTarget(host_width, host_height, ui->format, multisampling));
  ui->layout = plume::RenderTextureLayout::UNKNOWN;
  ui->generation = g_next_generation++;
  TargetsStateChangedLocked();
  if (!TextureCreated(ui->texture.get())) {
    ui->texture.reset();
    u.scene = nullptr;
    if (!ReportDeviceLost(device))
      RGPU_ERROR("UI {} target for {:08X}: {}x{} creation failed", ui->depth ? "depth" : "colour", scene->guest_va,
                 host_width, host_height);
    return nullptr;
  }
  ui->texture->setName(ui->depth ? "renut UI depth surface" : "renut UI surface");
  u.scene = scene;
  u.scene_generation = scene->generation;
  RGPU_INFO("UI {} target for {:08X}: {}x{} (the 3D image {}x{})", ui->depth ? "depth" : "colour", scene->guest_va,
            host_width, host_height, scene->scale.Size(scene->width), scene->scale.Size(scene->height));
  return ui;
}

}  // namespace

HostSurface *UiSurfaceLocked(HostSurface *scene) {
  return scene && !scene->depth ? MakeUiTarget(g_ui, scene) : nullptr;
}

// 2026-12-18, Katamari; banjo_renut_ui_follow_ps: see surfaces.h. Only after the frame's redirect, once a frame,
// for a colour target other than the composite's of exactly its guest size, format and samples, still at the internal
// resolution; anything else (or a UI target that cannot be made) leaves the draw as it was.
// Port 1439 (host code round, 2026-12-27): the reasons by number, counted in a table (they were counted by a hash table of
// their texts, at each frame's refused copies), and the log lines out of line.
namespace {
constexpr int kFollowTaken = -1, kFollowItself = -2;  // (followed; followed already, or the composite's target itself)
constexpr const char *kFollowRefusals[] = {
    "the redirect ended: its composite target retired", "no redirect this frame (the last ended at a Swap)", "no redirect yet",
    "no composite target", "no target", "a depth target", "no image", "already at the display's resolution", "another size",
    "another format", "other samples"};
uint32_t g_follow_refusals[std::size(kFollowRefusals)] = {};
int FollowAnswerLocked(const HostSurface *scene, const HostSurface *target) {
  if (!g_ui.redirect)
    return g_ui_redirect_end == 1 ? 0 : g_ui_redirect_end == 2 ? 1 : 2;
  if (g_ui_follow.redirect)
    return kFollowItself;
  if (!scene)
    return 3;
  if (!target)
    return 4;
  if (target == scene || target == g_ui.surface.get() || target == g_ui_depth.surface.get())
    return kFollowItself;
  return target->depth                                                           ? 5
         : !target->texture                                                      ? 6
         : target->scale == g_ui_scale                                           ? 7
         : target->width != scene->width || target->height != scene->height     ? 8
         : target->format != scene->format                                       ? 9
         : target->samples != scene->samples                                     ? 10
                                                                                 : kFollowTaken;
}
[[gnu::noinline, gnu::cold]] void TraceFollowRefused(const HostSurface *scene, const HostSurface *target, int answer) {
  RGPU_INFO("[drawlog] follow {:08X}: {} (redirect {}, composite target {:08X})", target ? target->guest_va : 0u,
            answer >= 0 ? kFollowRefusals[answer] : "the composite's target itself", g_ui.redirect,
            scene ? scene->guest_va : 0u);
}
[[gnu::noinline, gnu::cold]] void LogFollowRefused(const HostSurface *target, int answer, uint32_t n) {
  RGPU_INFO("[renut] banjo_renut_ui_follow_ps: the copy into {:08X} not followed: {} ({} so far; retired {:08X})",
            target ? target->guest_va : 0u, kFollowRefusals[answer], n, g_ui_redirect_end_va);
}
[[gnu::noinline, gnu::cold]] void TraceFollowed(const HostSurface *target, const HostSurface *ui) {
  RGPU_INFO("[drawlog] follow {:08X}: followed (its UI target {}x{})", target->guest_va, ui->scale.Size(ui->width),
            ui->scale.Size(ui->height));
}
[[gnu::noinline, gnu::cold]] void LogFollowed(const HostSurface *target, uint64_t n) {
  RGPU_INFO("[renut] banjo_renut_ui_follow_ps: the final copy into {:08X} drawn at the display's resolution ({} so far)",
            target->guest_va, n);
}
// (one copy: it was written out for each reason)
[[gnu::noinline]] bool RefuseFollowLocked(const HostSurface *scene, const HostSurface *target, int answer) {
  // (each reason counted apart: the copy shader's first draw, before its own composite, refuses every frame)
  if (UiTraceLocked()) [[unlikely]]
    TraceFollowRefused(scene, target, answer);
  if (answer >= 0) {
    const uint32_t n = ++g_follow_refusals[answer];
    if (n <= 4 || (n & (n - 1)) == 0) [[unlikely]]
      LogFollowRefused(target, answer, n);
  }
  return false;
}
}  // namespace
bool FollowUiLocked(HostSurface *target) {
  const HostSurface *scene = g_ui.scene;
  // (the first refusals logged with their reason: a game's final copy that never follows says why)
  if (const int answer = FollowAnswerLocked(scene, target); answer != kFollowTaken)
    return RefuseFollowLocked(scene, target, answer);
  HostSurface *ui = MakeUiTarget(g_ui_follow, target);
  if (!ui || !ui->texture)
    return false;
  g_ui_follow.redirect = true;
  NoteUiRedirects();
  TargetsStateChangedLocked();
  if (UiTraceLocked()) [[unlikely]]
    TraceFollowed(target, ui);
  const uint64_t n = ++g_ui_follows;
  if (n <= 2 || (n & (n - 1)) == 0) [[unlikely]]
    LogFollowed(target, n);
  return true;
}

HostSurface *UiDepthSurfaceLocked(HostSurface *scene_depth) {
  return scene_depth && scene_depth->depth ? MakeUiTarget(g_ui_depth, scene_depth) : nullptr;
}

// Port 1439 (host code round, 2026-12-27): GetHostSurfaceSlow's rare parts, each a function of its own.
[[gnu::noinline, gnu::cold]] static void LogSurfaceTooLarge(u32 surface_va, u32 size) {
  static uint32_t logged = 0;
  if (logged++ < 8)
    RGPU_WARN("[renut] surface {:08X}: its header reads {}x{}: no target made (blur_renut_surface_size_guard)",
              surface_va, d3d::SurfaceWidth(size), d3d::SurfaceHeight(size));
}
[[gnu::noinline, gnu::cold]] static void LogBothDepthFormats(u32 surface_va) {
  static uint32_t logged = 0;
  if (logged++ < 8)
    RGPU_WARN("Depth view of surface {:08X} bound as both D24S8 and D24FS8: 32-bit float from now on "
              "(banjo_deko3d_depth24)", surface_va);
}
// The surface's first target, or another than its last one's.
[[gnu::noinline]] static void TakeTargetKeyLocked(u32 surface_va, uint64_t key) {
  auto [bound, first_use] = g_surface_keys.try_emplace(surface_va, key);
  if (!first_use && bound->second == key)
    return;  // (the memo had not said so)
  ++g_surface_keys_version;
  LookupsChangedLocked();
  if (!first_use) {
    // The header was rewritten (or the VA reused without Destroy reaching
    // us): the surface is a view of other EDRAM now.
    UnuseTarget(bound->second);
    bound->second = key;
  }
  UseTarget(key);  // port 145: a kept target taken again
}
// The D3D formats an EDRAM depth view has been bound as (g_depth_view_formats), with 'bit' added. The last views' are kept here:
// a view's bits only ever come.
struct KeptDepthFormats {
  uint64_t view = 0;
  uint8_t seen = 0;
};
[[gnu::noinline]] static uint8_t AddDepthViewFormatLocked(KeptDepthFormats &kept, uint64_t view, uint8_t bit, u32 surface_va) {
  uint8_t &seen = g_depth_view_formats[view];
  const uint64_t mark = MemoMark();
  if (mark && kept.view == (view ^ mark) && (kept.seen & bit) && MemoCheckDue(kMemoDepthFormats)) [[unlikely]]
    MemoCompare(kMemoDepthFormats, kept.seen == seen, view, kept.seen, seen);
  if ((seen | bit) == 3 && seen != 3) [[unlikely]]
    LogBothDepthFormats(surface_va);
  seen |= bit;
  kept = {view ^ mark, seen};
  return seen;
}
inline uint8_t DepthViewFormatsLocked(uint64_t view, uint8_t bit, u32 surface_va) {
  static KeptDepthFormats kept[4];
  KeptDepthFormats &k = kept[(view ^ view >> 3 ^ view >> 7) & 3];
  if (k.view != view || !(k.seen & bit)) [[unlikely]]
    return AddDepthViewFormatLocked(k, view, bit, surface_va);
  return k.seen;
}
// The key's target is missing, without an image, or smaller than asked: made (again).
[[gnu::noinline, gnu::cold]] static HostSurface *MakeTargetLocked(uint64_t key, u32 surface_va, const d3d::SurfaceDesc &desc,
                                                       uint32_t min_width, uint32_t min_height, RenderScale scale) {
  auto &slot = g_targets[key];
  if (slot && slot->texture) {
    // A larger surface over the view, or a larger tiling: grow it, keeping
    // the size the others gave it (what it held is lost). (Another scale is
    // another target: TargetKey.)
    min_width = std::max(min_width, slot->width);
    min_height = std::max(min_height, slot->height);
    RetireTarget(*slot);
  } else if (!slot) {
    slot = std::make_unique<HostSurface>();
    slot->guest_va = surface_va;
    slot->table_key = key;
    TargetsChangedLocked();
  }
  LookupsChangedLocked();
  ++g_sasrt_table_epoch;  // sasrt-nx (2026-11-09, sasrt_rt_restore_candidates; port 54): a target built
  if (!BuildTarget(*slot, desc, min_width, min_height, scale))
    return nullptr;
  // No defined content yet; D3D12 wants a new target discarded (or cleared)
  // before anything else uses it, and a resolve may read it before any draw.
  if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
    TransitionSurfaceLocked(slot.get(), slot->depth ? plume::RenderTextureLayout::DEPTH_WRITE
                                                    : plume::RenderTextureLayout::COLOR_WRITE);
    cmd->discardTexture(slot->texture.get());
  }
  return slot.get();
}

// 'bound_key': the key g_surface_keys has for the surface, or kNoSurfaceKey when the caller does not know. Out: the key now.
HostSurface *GetHostSurfaceSlow(u32 surface_va, const d3d::SurfaceDesc *desc, uint64_t &bound_key) {
  const uint32_t guest_width = d3d::SurfaceWidth(desc->Size), guest_height = d3d::SurfaceHeight(desc->Size);
  // blur-nx (2026-11-10, port 76; its key 217: blur_renut_surface_size_guard): no Xbox 360 target is wider or taller than
  // 8192; a header that reads so is not one (a temporary on the stack, read after the stack was reused).
  if ((guest_width > 8192 || guest_height > 8192) && banjo::renut_gpu::SurfaceSizeGuardOn()) [[unlikely]] {
    LogSurfaceTooLarge(surface_va, desc->Size);
    return nullptr;
  }
  const bool depth = d3d::IsDepthFormat(desc->Format);
  plume::RenderFormat format = depth ? DepthTargetFormat(desc->Format) : SurfaceColorFormat(*desc);
  // The render resolution, or the finer one graphics_options gives it.
  const RenderScale scale = SurfaceRenderScale(*desc, g_resolution_scale);
  if (depth && banjo::renut_gpu::Depth24On()) {
    // banjo-nx (2026-10-19, banjo_deko3d_depth24): one view, one format (g_depth_view_formats).

    // Port 543 (wwe2k14-nx v1.0.1, banjo_deko3d_float_depth_unorm24): with it on D24FS8 is a 24-bit unorm view like D24S8,
    // so the two formats on one view do not need the 32-bit float (one format, one bit).
    const uint8_t bit = (desc->Format & 0x3F) == 23 && !FloatDepthAsUnormOn() ? 2 : 1;
    if (DepthViewFormatsLocked(TargetKey(*desc, true, plume::RenderFormat::UNKNOWN, scale), bit, surface_va) & 2)
      format = DepthTargetFormat();
  }
  const uint64_t key = TargetKey(*desc, depth, format, scale);
  if (bound_key != key) [[unlikely]]
    TakeTargetKeyLocked(surface_va, key);
  bound_key = key;

  // The view's target covers every surface over it, and every tile while
  // tiling (SetTilingExtentLocked).
  const uint32_t min_width = std::max(g_tiling_width, TrimSurfaceSizeLocked(guest_width, false));  // port 1063
  const uint32_t min_height = std::max(g_tiling_height, TrimSurfaceSizeLocked(guest_height, true));
  if (HostSurface *target = FindTargetLocked(key); target && target->texture) [[likely]] {
    // The surface bound now: its guest size (Targets::guest_width) and D3D
    // format (D24S8 or D24FS8 for a depth resolve).
    target->size_word = desc->Size;
    target->info_word = desc->SurfaceInfo;
    target->format_word = desc->Format;
    if (target->color_info_word != desc->ColorInfo) {
      if (ColorInfoEpochChange(target->color_info_word, desc->ColorInfo)) [[unlikely]]  // port 429 / 449: as above
        TargetsStateChangedLocked();
      target->color_info_word = desc->ColorInfo;  // halo3-nx
    }
    if (target->width >= min_width && target->height >= min_height && target->scale == scale) [[likely]]
      return target;
  }
  return MakeTargetLocked(key, surface_va, *desc, min_width, min_height, scale);
}

// rr6-nx (2026-11-02, rr6_depth_covers_colour): RB_SURFACE_INFO's pitch is the same for every target and a depth surface's
// own size is only D3D's bookkeeping, so the console draws a 1440x800 colour target over a depth surface made 1280x720 (Ridge
// Racer 6's race). A host framebuffer can't: Direct3D 12 cuts the draws to the depth's size (black bars on the right and at the
// bottom) and in Vulkan it is an invalid framebuffer (device lost). The view's target grows once, as for a larger surface over
// it in GetHostSurfaceSlow, and keeps that size. What it held is lost: the game clears it next.
HostSurface *GrowDepthToColourLocked(u32 surface_va, HostSurface *depth, uint32_t width, uint32_t height) {
  if (FindHostSurfaceLocked(surface_va) != depth)
    return depth;
  // Port 2003 (scconv-nx, 2026-12-22, by way of splatterhouse-nx): the words GetHostSurfaceLocked has just kept, not the header
  // in guest memory: a surface on the game's stack is found by the header it was bound with (port 76), and by now other words may
  // stand there. Splinter Cell: Conviction's depth target was made again as a 4031 x 576 colour one: device lost.
  d3d::SurfaceDesc desc{};
  desc.Size = depth->size_word;
  desc.SurfaceInfo = depth->info_word;
  desc.Format = depth->format_word;
  desc.ColorInfo = depth->color_info_word;
  const uint32_t min_width = std::max(width, depth->width), min_height = std::max(height, depth->height);
  RGPU_INFO("Depth target {:08X}: {}x{} grown to {}x{}, the colour target over it (rr6_depth_covers_colour)", surface_va,
            depth->width, depth->height, min_width, min_height);
  RetireTarget(*depth);
  LookupsChangedLocked();
  ++g_sasrt_table_epoch;  // sasrt-nx (2026-11-09, sasrt_rt_restore_candidates; port 54)
  if (!BuildTarget(*depth, desc, min_width, min_height, depth->scale))
    return nullptr;
  if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
    TransitionSurfaceLocked(depth, plume::RenderTextureLayout::DEPTH_WRITE);
    cmd->discardTexture(depth->texture.get());
  }
  return depth;
}

// Port 1439 (host code round, 2026-12-27): DepthRestoreSourceLocked's search for the candidates of 'depth' (kept in 'd', the
// same target), once after each change of the table: out of the line of the asking.
[[gnu::noinline, gnu::cold]] static void FindRestoreCandidatesLocked(const HostSurface *depth, HostSurface *d) {
  d->sasrt_restore_candidates.clear();
  d->sasrt_candidates_epoch = g_sasrt_table_epoch;
  const uint64_t own_key = depth->table_key;
  const bool own_found = own_key != HostSurface::kNoTableKey;
  constexpr uint64_t kBaseAndPitchMask = 0x3FFFFFFull;  // TargetKey: the EDRAM base in bits 0-11, the pitch in 12-25
  if (own_found)
    for (const auto &[key, c] : TargetListLocked()) {
      // blur-nx (2026-11-13, MSAA lowered): and the console's sample count (TargetKey bits 26-27): msaa_level makes a
      // 4x depth view single-sampled here, which must not take a true 1x colour view's pixels (another layout).
      if (!c->depth && (key & kBaseAndPitchMask) == (own_key & kBaseAndPitchMask) &&
          ((key >> 26) & 3) == ((own_key >> 26) & 3) &&
          c->samples == plume::RenderSampleCount::COUNT_1 && c->scale == depth->scale &&
          (c->format == plume::RenderFormat::R8G8B8A8_UNORM || c->format == plume::RenderFormat::B8G8R8A8_UNORM))
        d->sasrt_restore_candidates.push_back(c);
    }
  // ssasr-nx (2026-11-25, diagnostic): the depth target's EDRAM base and pitch and every colour target over the same
  // base (any pitch), with what the candidate test above looks at: why a game's depth-as-colour copy (Sonic & SEGA
  // All-Stars Racing's half-res depth for its bloom source pass) is or is not taken. The first 12 depth targets.
  static uint32_t diag_logged = 0;
  if (own_found && diag_logged < 12) {
    ++diag_logged;
    std::string others;
    for (const auto &[key, c] : TargetListLocked()) {
      if (!c->depth && (key & 0xFFF) == (own_key & 0xFFF))
        others += fmt::format(" [{:08X} {}x{} pitch {} msaa {} format {} samples {} scale {}{}]", c->guest_va,
                              c->width, c->height, (key >> 12) & 0x3FFF, (key >> 26) & 3, u32(c->format),
                              u32(c->samples), c->scale.code,
                              std::find(d->sasrt_restore_candidates.begin(), d->sasrt_restore_candidates.end(),
                                        c) != d->sasrt_restore_candidates.end() ? " CANDIDATE" : "");
    }
    RGPU_INFO("[renut] depth restore candidates of depth target {:08X} {}x{} (EDRAM base {}, pitch {}, msaa {}): {} "
              "taken; colour targets at the same base:{}", depth->guest_va, depth->width, depth->height,
              own_key & 0xFFF, (own_key >> 12) & 0x3FFF, (own_key >> 26) & 3, d->sasrt_restore_candidates.size(),
              others.empty() ? " none" : others);
  }
  sasrt::gpu_round::Count(sasrt::gpu_round::kRtRestoreCandidates, 1, 1);
}

HostSurface *DepthRestoreSourceLocked(const HostSurface *depth) {
  if (!depth || !depth->depth || depth->samples != plume::RenderSampleCount::COUNT_1)
    return nullptr;
  // sasrt-nx (2026-11-09, sasrt_rt_restore_candidates; the render-thread round; port 54): the depth target's own candidates
  // (the two scans below, found again when the table's epoch moved), then the same test of their write sequences. The
  // fast path asks for nearly every draw with depth bound (~430 calls a frame in Sonic Transformed's race).
  if (sasrt::gpu_round::On(sasrt::gpu_round::kRtRestoreCandidates)) {
    HostSurface *d = const_cast<HostSurface *>(depth);
    if (d->sasrt_candidates_epoch != g_sasrt_table_epoch) [[unlikely]]
      FindRestoreCandidatesLocked(depth, d);
    HostSurface *best = nullptr;
    for (HostSurface *c : d->sasrt_restore_candidates) {
      if (!c->texture || c->write_seq <= depth->write_seq || c->write_seq <= depth->restored_from_seq)
        continue;
      if (!best || c->write_seq > best->write_seq)
        best = c;
    }
    sasrt::gpu_round::Count(sasrt::gpu_round::kRtRestoreCandidates);
    return best;
  }
  const uint64_t own = depth->table_key;
  if (own == HostSurface::kNoTableKey)
    return nullptr;
  // TargetKey: the EDRAM base in bits 0-11, the pitch in 12-25.
  constexpr uint64_t kBaseAndPitch = 0x3FFFFFFull;
  HostSurface *best = nullptr;
  for (const auto &[key, c] : TargetListLocked()) {
    if (c->depth || !c->texture || (key & kBaseAndPitch) != (own & kBaseAndPitch) ||
        ((key >> 26) & 3) != ((own >> 26) & 3) ||  // blur-nx (2026-11-13): the console's sample count too (above)
        c->samples != plume::RenderSampleCount::COUNT_1 || c->scale != depth->scale ||
        (c->format != plume::RenderFormat::R8G8B8A8_UNORM && c->format != plume::RenderFormat::B8G8R8A8_UNORM))
      continue;
    if (c->write_seq <= depth->write_seq || c->write_seq <= depth->restored_from_seq)
      continue;
    if (!best || c->write_seq > best->write_seq)
      best = c;
  }
  return best;
}

HostSurface *SurfaceByGenerationLocked(uint64_t generation) {
  for (const auto &[key, surface] : TargetListLocked())
    if (surface->generation == generation && surface->texture)
      return surface;
  for (const UiTarget *u : {&g_ui, &g_ui_depth, &g_ui_follow})  // banjo-nx (2026-10-21): the UI targets are no view's
    if (u->surface && u->surface->texture && u->surface->generation == generation)
      return u->surface.get();
  return nullptr;
}

void SurfaceMemoryLocked(size_t &targets, uint64_t &bytes) {
  targets = 0;
  bytes = 0;
  for (const auto &[key, surface] : g_targets) {
    if (!surface || !surface->texture)
      continue;
    ++targets;
    const uint64_t texel = plume::RenderFormatSize(surface->format);
    bytes += uint64_t(surface->scale.Size(surface->width)) * surface->scale.Size(surface->height) *
             texel * surface->samples;
  }
  for (const UiTarget *u : {&g_ui, &g_ui_depth, &g_ui_follow}) {  // banjo-nx (2026-10-21)
    if (const HostSurface *ui = u->surface.get(); ui && ui->texture) {
      ++targets;
      bytes += uint64_t(ui->scale.Size(ui->width)) * ui->scale.Size(ui->height) *
               plume::RenderFormatSize(ui->format) * ui->samples;
    }
  }
}

void ReleaseHostSurfaceLocked(u32 surface_va) {
  auto it = g_surface_keys.find(surface_va);
  if (it == g_surface_keys.end())
    return;
  const uint64_t key = it->second;
  g_surface_keys.erase(it);
  ++g_surface_keys_version;  // port 1439
  LookupsChangedLocked();
  UnuseTarget(key);
}

int32_t DynamicTopHeightLocked() {  // port 1345
  const int count = g_dynamic_active.load(std::memory_order_relaxed);
  return count > 0 ? g_dynamic_steps[g_dynamic_docked ? 1 : 0][count - 1] : 0;
}

bool SurfaceAliveLocked(const HostSurface *surface) {  // port 1342
  for (const auto &[key, target] : g_targets)
    if (target.get() == surface)
      return surface != nullptr;
  return false;
}

uint32_t SurfaceSampleSlotLocked(HostSurface *surface) {
  if (!surface || !surface->texture)
    return kInvalidDescriptor;
  if (surface == g_pgr3_pending_surface) [[unlikely]]
    Pgr3PendingBeforeReadLocked();
  if (surface->sample_slot != UINT32_MAX)
    return surface->sample_slot;
  // The depth format views the depth plane.
  surface->sample_view = surface->texture->createTextureView(
      plume::RenderTextureViewDesc::Texture2D(surface->format));
  if (!surface->sample_view)
    return kInvalidDescriptor;
  const uint32_t slot = Video::AllocateTextureSlotLocked();
  if (slot == kInvalidDescriptor)
    return kInvalidDescriptor;
  Video::SetTextureSlotLocked(slot, surface->texture.get(), surface->sample_view.get());
  surface->sample_slot = slot;
  return slot;
}

// Port 1982 (surfaces.h). Tried once an image (kInvalidDescriptor: it cannot be).
uint32_t SurfaceTexelSlotLocked(HostSurface *surface) {
#if defined(PLUME_DEKO3D)
  if (!surface || !surface->texture || surface->depth || surface->samples == plume::RenderSampleCount::COUNT_1 || !IsDeko3D())
    return kInvalidDescriptor;
  if (surface->texel_slot != UINT32_MAX)
    return surface->texel_slot;
  surface->texel_slot = kInvalidDescriptor;
  surface->texel_view = surface->texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(surface->format));
  if (!surface->texel_view || !plume::Deko3DViewSamplesAsTexels(surface->texel_view.get()))
    return kInvalidDescriptor;
  const uint32_t slot = Video::AllocateTextureSlotLocked();
  if (slot == kInvalidDescriptor)
    return kInvalidDescriptor;
  Video::SetTextureSlotLocked(slot, surface->texture.get(), surface->texel_view.get());
  return surface->texel_slot = slot;
#else
  (void)surface;
  return kInvalidDescriptor;
#endif
}

// Port 1979 (2026-12-28, renut_stencil_reads_said): port 1530 holds a depth target's stencil clears back until something looks at its
// stencil, and a target whose stencil had a view held none back ever after. Beautiful Katamari's depth resolves write the stencil too
// until it is known that nobody samples it (banjo_renut_depth_words_lazy): one of them at the start of a level, and from then on
// every frame's stencil clear was made, and no marks could stand there (port 1976).
REXCVAR_DEFINE_BOOL(renut_stencil_reads_said, true, "Renut",
                    "Port 1979, with renut_deko3d_sunk_stencil: a depth resolve that writes the stencil too asks for the stencil's "
                    "clears held back each time, right before it. The same pixels. false: a depth target that had one such "
                    "resolve holds no stencil clear back again")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// banjo-nx (2026-10-18): the bindless slot of a depth/stencil target's stencil view (read as uint by the depth
// resolve), or kInvalidDescriptor (no stencil, D3D12, or no view). Tried once a surface.
// Port 1979: for the next draw alone: plume is told that it reads the stencil.
uint32_t SurfaceStencilSlotLocked(HostSurface *surface) {
  if (!surface || !surface->texture || !UsesVulkanBindings() || !plume::RenderFormatIsStencil(surface->format))
    return kInvalidDescriptor;
#if defined(PLUME_DEKO3D)
  static const bool said = REXCVAR_GET(renut_stencil_reads_said) && IsDeko3D();
  if (plume::RenderCommandList *cmd = said && surface->stencil_slot != kInvalidDescriptor ? Video::CommandListLocked() : nullptr)
    banjo::renut_gpu::record::ReadsStencil(cmd, surface->texture.get());
#else
  constexpr bool said = false;
#endif
  if (surface->stencil_slot != UINT32_MAX)
    return surface->stencil_slot;
  surface->stencil_slot = kInvalidDescriptor;
#if defined(PLUME_DEKO3D)
  if (said)
    surface->stencil_view = plume::Deko3DCreateMarkView(surface->texture.get());
  else
#endif
  surface->stencil_view = surface->texture->createTextureView(
      plume::RenderTextureViewDesc::Texture2D(plume::RenderFormat::S8_UINT));
  if (!surface->stencil_view)
    return kInvalidDescriptor;
  const uint32_t slot = Video::AllocateTextureSlotLocked();
  if (slot == kInvalidDescriptor)
    return kInvalidDescriptor;
  Video::SetTextureSlotLocked(slot, surface->texture.get(), surface->stencil_view.get());
  surface->stencil_slot = slot;
  // Port 1530 (renut_deko3d_sunk_stencil): it may have moved to be read before it had a view of its stencil: plume held the
  // stencil's clears then. The same move once more, now that it has one, sends them.
  if (IsDeko3D() && !said && ReadOnlyLayout(surface->layout)) {
    if (plume::RenderCommandList *cmd = Video::CommandListLocked()) {
      const plume::RenderTextureBarrier barrier(surface->texture.get(), surface->layout);
      cmd->barriers(plume::RenderBarrierStage::GRAPHICS, nullptr, 0, &barrier, 1);
    }
  }
  return slot;
}

void TransitionSurfaceSlowLocked(HostSurface *surface, plume::RenderTextureLayout layout) {  // (surfaces.h)
  if (surface == half_layers::g_scene) [[unlikely]]  // port 1767: about to be read: its layers first
    half_layers::EndLocked();
  if (surface->depth) [[unlikely]]
    UiDepthPartialBeforeTransitionLocked(surface, layout);  // ssasr-nx (2026-12-01, ssasr_ui_depth_partial)
  // Port 587 (ds2-nx 4a53af4, 2026-11-22; ds2_depth_write_after_read_idle): a depth target that was read (a depth resolve
  // sampled it) and is written next
  // (a clear, a draw) waits for the GPU to be idle of primitives, not for the fragments only (the layout's barrier,
  // DkBarrier_Fragments). With the fragments only, the clear that followed each face of ds2-nx's shadow cube reached the
  // depth before the resolve had read all of it: rows of the shadow atlas got the cleared depth, no shadow, and a wall
  // torch's light switched pixels on and off. Merged with the barrier above by the deko3d back end (a COMPUTE-stage
  // barrier with no resources is a DkBarrier_Primitives).
  MoveLayoutLocked(surface->texture.get(), surface->layout, layout, kCopyLayouts, kCopyLayouts, true);
}

// Port 1546 (renut_draw_into_swap_image): see surfaces.h.
SwapAliases g_swap_aliases;
[[gnu::cold, gnu::noinline]] static void SwapAliasMovedLocked(HostSurface &surface, DepthImage &image) {
  if (surface.swap_index >= 0)
    g_swap_aliases.at[surface.swap_index] = {&surface, nullptr};
  if (image.swap_index >= 0)
    g_swap_aliases.at[image.swap_index] = {nullptr, &image};
}
[[gnu::cold, gnu::noinline]] void SwapAliasLeaveLocked(DepthImage &image) {
  const int i = image.swap_index;
  if (i < 0)
    return;
  DepthImage &home = g_swap_aliases.home[i];
  std::swap(image, home);
  // What is said of the picture, not of the image, stays with whoever has the picture.
  std::swap(image.sharers, home.sharers);
  std::swap(image.unseen, home.unseen);
  std::swap(image.taken_image, home.taken_image);
  std::swap(image.taken_frame, home.taken_frame);
  std::swap(image.taken_writes, home.taken_writes);
  std::swap(image.taken_from, home.taken_from);
  image.pp_strip = home.pp_strip = 0;
  g_swap_aliases.at[i] = {nullptr, &home};
}

// Port 1884 (idea 9200, 2026-12-28): a resolve drawn from the image its texture took lends that image to a surface on the stack for the
// one draw. No look-up answers that surface, no draw keeps it and no framebuffer outlives it, and the image is back before anything
// else runs: but the two exchanges counted as a target that lost its image, and every surface of the frame was looked up whole behind
// them (eight a frame in Beautiful Katamari's hub), and what the kept draws hold of their targets was asked again.
REXCVAR_DEFINE_BOOL(renut_lent_image_quiet, true, "Renut",
                    "Renut's renderer: an image lent to a stand-in surface for one resolve's draw does not send every kept "
                    "surface through the whole look-up again (exact). false: as before. In-run A/B 1290")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
[[gnu::cold, gnu::noinline]] static bool LentQuietLocked() {
  static constinit std::atomic<int8_t> slot{0};
  return ::rex::LatchedFlag(slot, [] { return bool(REXCVAR_GET(renut_lent_image_quiet)); }) &&
         banjo::renut_gpu::g_ab_off_plain != 1290;
}
void SwapDepthImageLocked(HostSurface &surface, DepthImage &image, bool lent) {
  if (!lent || !LentQuietLocked()) [[likely]] {
    TargetsStateChangedLocked();
    if (!surface.texture || !image.texture) [[unlikely]]
      ++g_lookup_epoch;  // port 1620: (a target without an image is made again by its next look-up)
  }
  std::swap(surface.texture, image.texture);
  std::swap(surface.layout, image.layout);
  std::swap(surface.generation, image.generation);
  std::swap(surface.sample_view, image.sample_view);
  std::swap(surface.sample_slot, image.sample_slot);
  std::swap(surface.stencil_view, image.stencil_view);
  std::swap(surface.stencil_slot, image.stencil_slot);
  std::swap(surface.handover_views, image.views);
  static std::atomic<int8_t> dirty_rect_slot{0};  // port 1439 (as port 1178: a guard and its way were in line here)
  const bool dirty_rect =
      ::rex::LatchedFlag(dirty_rect_slot, [] { return bool(REXCVAR_QUERY(bool, asura_shadow_dirty_rect)); });  // asura-nx (draw.cpp)
  if (dirty_rect)
    surface.depth_dirty_tracked = false;
  std::swap(surface.handover_row_views, image.row_views);  // ssasr-nx (2026-11-28, ssasr_handover_pingpong)
  std::swap(surface.swap_index, image.swap_index);
  if ((surface.swap_index & image.swap_index) != -1) [[unlikely]]  // port 1546
    SwapAliasMovedLocked(surface, image);
  image.unseen = false;  // port 1538: (a target's picture is whole)
  image.host_width = surface.scale.Size(surface.width);
  image.host_height = surface.scale.Size(surface.height);
  image.format = surface.format;
  image.samples = surface.samples;
  image.format_word = surface.format_word;
}

uint64_t NewImageGenerationLocked() { return g_next_generation++; }  // ssasr-nx (2026-12-01): surfaces.h

[[gnu::cold]] bool MakeDepthImageLocked(const HostSurface &surface, DepthImage &image) {
  plume::RenderDevice *device = Video::Device();
  const uint32_t w = surface.scale.Size(surface.width), h = surface.scale.Size(surface.height);
  // kameo-nx (2026-11-03, banjo_deko3d_color_handover): a colour target's image is made as GetHostSurfaceLocked makes it.
  image.texture = device->createTexture(
      surface.depth
          ? plume::RenderTextureDesc::DepthTarget(w, h, surface.format, plume::RenderMultisampling(surface.samples))
          : plume::RenderTextureDesc::ColorTarget(w, h, surface.format, plume::RenderMultisampling(surface.samples)));
  if (!TextureCreated(image.texture.get())) {
    image.texture.reset();
    ReportDeviceLost(device);
    return false;
  }
  image.texture->setName("renut depth surface (hand-over)");
  HoldColourClears(surface, *image.texture);  // port 1545
  image.layout = plume::RenderTextureLayout::UNKNOWN;
  image.generation = g_next_generation++;
  image.host_width = w;
  image.host_height = h;
  image.format = surface.format;
  image.samples = surface.samples;
  image.format_word = surface.format_word;
  return true;
}

[[gnu::cold]] void RetireDepthImageLocked(DepthImage &image) {
  if (image.swap_index >= 0) {  // port 1546: the swap chain's image goes home, not away
    SwapAliasLeaveLocked(image);
    if (!image.texture)
      return;
  }
  // The framebuffers a surface made over this image (cached by its generation).
  for (size_t i = 0; i < g_framebuffers.size();) {
    bool over_image = g_framebuffers[i].key.depth && g_framebuffers[i].key.depth_generation == image.generation;
    for (uint32_t c = 0; c < d3d::kMaxRenderTargets; ++c)  // kameo-nx (2026-11-03): a colour target's image
      over_image = over_image || (g_framebuffers[i].key.colors[c] && g_framebuffers[i].key.color_generations[c] == image.generation);
    if (over_image) {
      Video::RetireLocked(std::move(g_framebuffers[i].framebuffer));
      g_framebuffers[i] = std::move(g_framebuffers.back());
      g_framebuffers.pop_back();
      ++g_framebuffer_epoch;
    } else {
      ++i;
    }
  }
  FreeDepthViews(image.views);
  FreeDepthViews(image.row_views);  // ssasr-nx (2026-11-28, ssasr_handover_pingpong)
  if (image.sample_slot != UINT32_MAX && image.sample_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(image.sample_slot);
  image.sample_slot = UINT32_MAX;
  Video::RetireLocked(std::move(image.sample_view));
  if (image.stencil_slot != UINT32_MAX && image.stencil_slot != kInvalidDescriptor)
    Video::FreeTextureSlotLocked(image.stencil_slot);
  image.stencil_slot = UINT32_MAX;
  Video::RetireLocked(std::move(image.stencil_view));
  Video::RetireLocked(std::move(image.texture));
}

void TransitionDepthImageLocked(DepthImage &image, plume::RenderTextureLayout layout) {
  if (!image.texture || image.layout == layout)
    return;
  MoveLayoutLocked(image.texture.get(), image.layout, layout, 0, 0, false);
}

// Port 1976: what stands for the view of the marks among them: no view of the game's has it.
constexpr plume::RenderSwizzle kMarksMapping = plume::RenderSwizzle(0x7F);
uint32_t DepthMarksSlotLocked(plume::RenderTexture *texture, std::vector<DepthImage::View> &views) {
  plume::RenderComponentMapping marks;
  marks.r = kMarksMapping;
  return DepthImageViewSlotLocked(texture, plume::RenderFormat::UNKNOWN, views, marks);
}

uint32_t DepthImageViewSlotLocked(plume::RenderTexture *texture, plume::RenderFormat format,
                                  std::vector<DepthImage::View> &views, const plume::RenderComponentMapping &mapping) {
  if (!texture)
    return kInvalidDescriptor;
  for (const DepthImage::View &v : views) {
    if (v.mapping.r == mapping.r && v.mapping.g == mapping.g && v.mapping.b == mapping.b && v.mapping.a == mapping.a)
      return v.slot;
  }
  DepthImage::View v;
  v.mapping = mapping;
#if defined(PLUME_DEKO3D)
  if (mapping.r == kMarksMapping) [[unlikely]] {  // port 1976
    v.view = plume::Deko3DCreateMarkView(texture);
  } else
#endif
  {
    // The depth format views the depth plane (deko3d samples it in the red channel), with the destination's mapping.
    plume::RenderTextureViewDesc desc = plume::RenderTextureViewDesc::Texture2D(format);
    desc.componentMapping = mapping;
    v.view = texture->createTextureView(desc);
  }
  if (!v.view)
    return kInvalidDescriptor;
  v.slot = Video::AllocateTextureSlotLocked();
  if (v.slot == kInvalidDescriptor) {
    Video::RetireLocked(std::move(v.view));
    return kInvalidDescriptor;
  }
  Video::SetTextureSlotLocked(v.slot, texture, v.view.get());
  views.push_back(std::move(v));
  return views.back().slot;
}

// Port 1439: GetFramebufferLocked's key is not in its place of the recent ones: searched for among all, or made.
[[gnu::noinline]] static plume::RenderFramebuffer *FindFramebufferLocked(const FramebufferKey &key,
                                                                         HostSurface *const *colors, uint32_t color_count,
                                                                         HostSurface *depth, RecentFramebuffer &recent) {
  const uint64_t mark = MemoMark(), epoch = g_framebuffer_epoch ^ mark;
  const bool kept = mark && recent.epoch == epoch && recent.key == key;  // (renut_memo_check)
  if (kept && !MemoCheckDue(kMemoFramebuffer)) [[unlikely]]
    return recent.framebuffer;
  for (auto &cached : g_framebuffers) {
    if (cached.key == key) {
      if (kept) [[unlikely]]
        MemoCompare(kMemoFramebuffer, recent.framebuffer == cached.framebuffer.get(), key.color_generations[0],
                    MemoWord(recent.framebuffer), MemoWord(cached.framebuffer.get()));
      recent = {key, cached.framebuffer.get(), epoch};
      return recent.framebuffer;
    }
  }
  if (kept) [[unlikely]]
    MemoCompare(kMemoFramebuffer, false, key.color_generations[0], MemoWord(recent.framebuffer), 0);

  const plume::RenderTexture *attachments[d3d::kMaxRenderTargets] = {};
  uint32_t count = 0;
  for (uint32_t i = 0; i < color_count && i < d3d::kMaxRenderTargets; ++i) {
    if (!colors[i] || !colors[i]->texture)
      break;  // host framebuffers need contiguous color attachments
    attachments[count++] = colors[i]->texture.get();
  }
  plume::RenderFramebufferDesc desc(attachments, count,
                                    depth && depth->texture ? depth->texture.get() : nullptr);
  auto framebuffer = Video::Device()->createFramebuffer(desc);
  if (!framebuffer) {
    RGPU_ERROR("Framebuffer creation failed ({} color targets, depth {})", count, depth != nullptr);
    return nullptr;
  }
  g_framebuffers.push_back({key, std::move(framebuffer)});
  recent = {key, g_framebuffers.back().framebuffer.get(), epoch};
  return recent.framebuffer;
}

plume::RenderFramebuffer *GetFramebufferLocked(HostSurface *const *colors, uint32_t color_count,
                                               HostSurface *depth) {
  FramebufferKey key;
  key.depth = depth;
  key.depth_generation = depth ? depth->generation : 0;
  uint64_t place = key.depth_generation;
  for (uint32_t i = 0; i < color_count && i < d3d::kMaxRenderTargets; ++i) {
    key.colors[i] = colors[i];
    key.color_generations[i] = colors[i] ? colors[i]->generation : 0;
    place = place * 33 + key.color_generations[i];
  }
  RecentFramebuffer &recent =
      g_recent_framebuffers[(place * 0x9E3779B97F4A7C15ull) >> (64 - kRecentFramebufferBits)];
  if (recent.epoch == g_framebuffer_epoch && recent.key == key) [[likely]]
    return recent.framebuffer;
  return FindFramebufferLocked(key, colors, color_count, depth, recent);
}

// S4ep2-XBLA-nx (s4ep2_frame_capture): the target that owns a bindless slot (its sample or stencil view), for the capture.
HostSurface *S4SurfaceBySlotLocked(uint32_t slot, const char **what) {
  for (auto &[key, t] : g_targets) {
    if (!t)
      continue;
    if (t->sample_slot == slot) {
      *what = "target sample view";
      return t.get();
    }
    if (t->stencil_slot == slot) {
      *what = "target stencil view";
      return t.get();
    }
  }
  return nullptr;
}

// Every target, for the capture's end of frame.
void S4ForEachSurfaceLocked(void (*fn)(HostSurface *, void *), void *ctx) {
  for (auto &[key, t] : g_targets)
    if (t)
      fn(t.get(), ctx);
}

} // namespace renut::gpu

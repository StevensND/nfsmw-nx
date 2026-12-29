/**
 * @file    gpu/backend/present.cpp
 * @brief   End of frame: swapchain acquire, guest image scan-out, overlay,
 *          submit and present.
 */
#include "renut_engine/gpu/ssasr_host50.h"  // ssasr-nx (2026-11-26, batch 4)
#include <cstring>
#include <cmath>  // ssasr-nx (2026-11-28): ssasr_brightness
#include <algorithm>
#include <array>
#include <bit>
#include <atomic>
#include <chrono>
#include "renut_engine/gpu/sasrt_gpu_round.h"  // sasrt-nx (2026-11-08): the GPU round
#include <bit>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>  // S4ep2-XBLA-nx: the frame captures' scan-out
#include <mutex>
#include <string>
#include <thread>
#include <vector>  // port 443

#include <plume_render_interface.h>

#include <rex/cvar.h>
#include <rex/made_at_start.h>  // port 1928
#include <rex/sys_counters.h>  // port 1696: ReportIsWritten
#include <rex/system/wait_trace.h>  // port 1185

#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/latched_switch.h"  // port 1445
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/native_window.h"  // port 717: the window the keyboard pause quiesces
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/log.h"
#if defined(PLUME_DEKO3D)
#include "renut_engine/gpu/banjo_renut_deko3d.h"  // sasrt-nx (2026-11-08, sasrt_deko3d_diag_trace)
#endif
#include "renut_engine/gpu/overlay/overlay_ui.h"
#include "renut_engine/gpu/overlay/overlay_drawer.h"  // banjo-nx (2026-10-19): HasLatest
#include "renut_engine/gpu/banjo_renut_record.h"  // banjo-nx (2026-11-21, item 5): the stage's present
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/rcas_rule.h"  // port 952
#include "renut_engine/gpu/backend/scanout_rules.h"  // ports 1064, 1065
#include "renut_engine/display_sync.h"  // port 957
#include "renut_engine/gpu/ultimate.h"  // port 1546
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/backend/video_internal.h"
#include "renut_engine/gpu/banjo_renut_capture.h"
#include "renut_engine/wake_boost.h"  // port 2045
#if defined(RENUT_LSFG)
#include "renut_engine/gpu/backend/lsfg_present.h"  // pgr4-nx (2026-12-11): frame generation (blacklight_reswitch's)
#endif
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>  // banjo-nx: banjo_renut_capture_raw's format check
#endif

// banjo-nx (2026-10-17, deko3d renderer tests): the captures copy the game's frame texture as it is (4-byte formats only,
// its channels as BGRA), without the scan-out pass: which of the two a wrong capture comes from.
REXCVAR_DEFINE_BOOL(banjo_renut_capture_raw, false, "Banjo/Renut",
                    "Test: frame captures copy the game's frame texture itself instead of the scanned-out picture "
                    "(deko3d builds, 4-byte formats)");

// banjo-nx (2026-10-18, the deko3d depth of field): one of the game's textures on screen and in the captures in place of
// the frame, to compare a pass's inputs between the back ends (the [trace] resolve lines name the headers).
REXCVAR_DEFINE_STRING(banjo_renut_diag_show_texture, "", "Banjo/Renut",
                      "Diagnostic: show the host texture of this guest texture header (hex address, as the [trace] "
                      "resolve lines name them) instead of the frame, on screen and in captures");
REXCVAR_DEFINE_DOUBLE(banjo_renut_diag_show_gamma, 1.0, "Banjo/Renut",
                      "Diagnostic: banjo_renut_diag_show_texture's exponent (depth near 1 shows with 64 or so)");
// Port 443 (2026-11-30; Theft4-NX's U12): see DiagTextureImageLocked.
REXCVAR_DEFINE_INT32(banjo_renut_diag_show_cycle_s, 20, "Banjo/Renut",
                     "Diagnostic: with a list in banjo_renut_diag_show_texture (\"HEADER@GAMMA,HEADER@GAMMA,...\"), "
                     "the seconds each entry, and the frame itself first, stays on screen: 1 to 3600")
    .range(1, 3600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// banjo-nx (2026-10-20): see GameGamma below.
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09): on in NFSMW, as Deko3D-NFSMW always applied it (the Xbox 360's picture).
REXCVAR_DEFINE_BOOL(banjo_renut_game_gamma, true,
#else
REXCVAR_DEFINE_BOOL(banjo_renut_game_gamma, false,
#endif
                    "Banjo/Renut",
                    "Apply the gamma ramp the game loads to the output, as the Xbox 360's display and banjo-nx's own "
                    "renderer do (N&B's darkens the midtones, about x^1.17). Off: Renut's output as before");
// ssasr-nx (2026-11-28; sasrt-nx's sasrt_display_gamma, as steps): the menu's Brightness row.
REXCVAR_DEFINE_INT32(ssasr_brightness, 0, "SSASR",
                     "Display: the picture's midtones at scan-out, -5 (darker) to +3 (brighter); 0 is the game's own "
                     "look. An exponent of 1 - 0.1 x this on the game's gamma ramp (banjo_renut_game_gamma) or, without one, "
                     "on a straight ramp (port 1064), so black and white stay. Applied at once (the game menu's Brightness row)")
    .range(-5, 3);
// Port 1065 (clos2-nx, jetstrike94, 2026-12-26): scanout_rules.h FrameShownWide.
REXCVAR_DEFINE_BOOL(renut_present_16_9, false, "Renut",
                    "Port 1065: show the game's frame as a 16:9 picture whatever its size in pixels, as the 360's video scaler "
                    "does (a 1024x720 frame fitted by its size loses 15 % of its height between side bars). Off: wrong for a game "
                    "with a 4:3 frame (640x480). A port whose frame is 1024x720, 960x720 or 1152x720 turns it on; one of 16:9 "
                    "looks the same either way. false: by its size, as before");

REXCVAR_DEFINE_BOOL(renut_vsync, true, "Nuts&Bolts/Graphics",
                    "Show each frame at the display's refresh: no tearing, and the game runs at "
                    "the refresh rate (frame_cap then only limits below it). Off shows frames at "
                    "once, with tearing.");

REXCVAR_DEFINE_BOOL(vivapinata_present_lut, true, "Banjo/Enhancements",
                    "vivapinata-nx (2026-11-12, the GPU round; A/B 89): the scan-out with the game's gamma ramp "
                    "(banjo_renut_game_gamma), when it loads the frame's texels at one to one with no pow and the frame is "
                    "8-bit, reads the ramp from a 256 x 256 table of its own entries (two fetches a pixel) instead of the "
                    "ramp texture (three): each channel's entry depends on its 8-bit value alone. The same values: same "
                    "pixels. Off: the three fetches")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(vivapinata_present_lut_check, false, "Banjo/Diagnostics",
                    "vivapinata-nx (2026-11-12): a capture (banjo_renut_capture) that went through the gamma table "
                    "(vivapinata_present_lut) is drawn again through the plain scan-out and the two compared byte for "
                    "byte; the log says how many pixels differ")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr4-nx (2026-12-07, the user's 24 h emulation task: the render thread's wait at each present). With the frame's
// submit made by the command stage, the swap chain's acquire (dkQueueAcquireImage, a queue operation) made the render
// thread wait at every present until the stage had submitted the frame's kick lists (WaitStagedKicksLocked: a deko3d
// queue is one thread's at a time): the render thread and the stage in step once a frame (the console's stage waits:
// 1.7-2.5 s of every 10 s in the user's St Petersburg run of 12-06, 0.4-1.0 s in Tokyo, b20). The image is taken on the
// CPU instead (dkSwapchainAcquireImage, its CPU
// half: the swap chain's window, under its own mutex) and the queue's wait for it is put in by the thread that submits
// the frame, right before its lists (Deko3DAcquireImageOnCpu): the same queue order, and the render thread goes on
// into the next frame while the stage finishes this one. The wait for the stage's last present stays (the window
// gives an image only once the last one is queued).
REXCVAR_DEFINE_BOOL(renut_present_cpu_acquire, true, "Renut",
                    "Renut's renderer (deko3d, the command stage's submit on): the present takes the swap chain's image "
                    "on the CPU and the stage's submit puts the queue's wait for it before the frame's lists, instead of "
                    "the render thread waiting for the stage to submit the frame's kick lists before a queue acquire. "
                    "The same queue order. false: the queue acquire after the wait")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 717 (FNV-NX v1.1, its 6b932cf; New Vegas froze for good when the player's name was typed at Doc Mitchell's):
// while the Switch system keyboard (swkbd, xam_ui_switch.cpp) has the display, nothing is presented. The stage's last
// present is finished and the buffer dequeued ahead (banjo_async_present) goes back first; the guest's GPU work
// keeps being submitted, only the swap chain is left alone until the applet closes. false: presents go on as before.
REXCVAR_DEFINE_BOOL(renut_keyboard_pause_present, true, "Renut",
                    "Switch, deko3d: no present while the system keyboard applet is shown (the guest's GPU work is "
                    "still submitted); the last staged present is finished and the buffer dequeued ahead returned "
                    "first. false: presents go on while the keyboard is up, as before (FNV-NX: a hard freeze)");
#if defined(__SWITCH__) && defined(PLUME_DEKO3D)
extern "C" void RexSwitchPerfPresentQuiesce(NWindow *nw);  // sdk/src/ui/switch_perf.cpp (port 145)
extern "C" bool RexSwitchPerfPresentAhead(void);           // (port 1821)
#endif

#if defined(PLUME_DEKO3D)
// ssasr-nx (2026-12-01, the present work): banjo_renut_deko3d.cpp (Switch builds).
bool SsasrPresentComputeOn();
bool SsasrPresentComputeCheckOn();
#endif

namespace renut::gpu {

void S4QueueFile(std::filesystem::path path, std::vector<uint8_t> bytes);  // render/draw.cpp (s4ep2_frame_capture)

namespace {

// renut_vsync onto the swapchain (both backends start with it on). Vulkan
// makes the change by recreating the swapchain, which needsResize asks for.
[[gnu::cold, gnu::noinline]] void ChangeVsync(VideoState &s, bool vsync) {
  s.swap_chain->setVsyncEnabled(vsync);
  RGPU_INFO("Vsync {}", vsync ? "on" : "off");
}
inline void ApplyVsync(VideoState &s) {
  static bool applied = true;
  const bool vsync = REXCVAR_GET(renut_vsync);
  if (vsync == applied) [[likely]]
    return;
  ChangeVsync(s, vsync);
  applied = vsync;
}

[[gnu::cold, gnu::noinline]] void RebuildSwapChain(VideoState &s) {
#if defined(RENUT_LSFG)
  // Port 1113 (2026-12-26, found on the way): the stage's hand-over of the last frame made first. One still waiting in its stream
  // would have given the present thread a job after this Drain, on the swap chain that is destroyed below.
  banjo::renut_gpu::record::Drain();
  lsfg_present::Drain();  // pgr4-nx (2026-12-11, blacklight's): the present thread done with this swap chain
#endif
  if (banjo::renut_gpu::DrawIntoSwapImageOn())  // port 1546
    SwapImagesGoLocked();
  // Submit rather than abandon an open list: plume tracks layouts on record.
  if (s.list_open)
    detail::SubmitAndAdvance(s, nullptr, nullptr);
  detail::WaitAllSubmitted(s);
  banjo::renut_gpu::record::Drain();  // banjo-nx (2026-11-21, item 5): the stage's presents on this swap chain made
  s.swap_framebuffers.clear();
  if (!s.swap_chain->resize() || !detail::BuildSwapChainTargets(s)) {
    if (s.swap_chain->getWidth() && s.swap_chain->getHeight())
      RGPU_ERROR("Swapchain resize failed");  // 0x0 while minimized is expected
  }
}

// The most of the game's frame trimmed off either axis to fill the output.
constexpr float kMaxTrim = 0.15f;

struct FrameFit {
  plume::RenderViewport viewport;
  float visible[2] = {1.0f, 1.0f};  // the share of the frame shown on each axis
};

// The frame fills the output (a window that is not the frame's shape, say a
// maximized one) without bars: it covers it, keeping its proportions, and the
// part that overflows is trimmed evenly from both edges. Past kMaxTrim, the
// rest is fitted with bars.
FrameFit FitFrame(uint32_t out_w, uint32_t out_h, uint32_t src_w, uint32_t src_h) {
  FrameFit fit;
  fit.viewport = plume::RenderViewport(0.0f, 0.0f, float(out_w), float(out_h));
  if (src_w == 0 || src_h == 0 || out_w == 0 || out_h == 0)
    return fit;
  const float out_aspect = float(out_w) / float(out_h);
  float src_aspect = float(src_w) / float(src_h);
  if (src_aspect > out_aspect) {
    fit.visible[0] = std::max(out_aspect / src_aspect, 1.0f - kMaxTrim);
    src_aspect *= fit.visible[0];
  } else {
    fit.visible[1] = std::max(src_aspect / out_aspect, 1.0f - kMaxTrim);
    src_aspect /= fit.visible[1];
  }
  float w = float(out_w), h = float(out_h);
  if (src_aspect > out_aspect)
    h = w / src_aspect;
  else
    w = h * src_aspect;
  fit.viewport = plume::RenderViewport((float(out_w) - w) * 0.5f, (float(out_h) - h) * 0.5f, w, h);
  return fit;
}

// banjo-nx (2026-10-20, banjo_renut_game_gamma): the gamma ramp the game loads, which the 360's display applies to
// every 8-bit value it scans out (N&B's is about x^1.17: entries [64] = 192, [128] = 459, [255] = 1019 of 1023) and
// Renut's present never did. Off by default (it changes the picture); on, the present looks the ramp up by the value.
struct GameGamma {
  std::mutex mutex;
  // halo3-nx (2026-11-03): by the 10-bit value (NoteGameGamma expands either form the game loads): red, green, blue.
  std::array<uint16_t, 3 * 1024> ramp{};
  std::atomic<uint32_t> version{0};  // written under the mutex; port 1445: read alone by a frame that has the ramp already
  // Render thread.
  uint32_t uploaded = 0;
  uint32_t uploads = 0;  // kameo-nx (2026-11-03, banjo_renut_gamma_upload_once): copies of the ramp so far
  std::unique_ptr<plume::RenderTexture> texture;  // 1024 x 1, RGBA8 (kameo-nx: 8 bits; halo3-nx: 1024 entries)
  std::unique_ptr<plume::RenderTextureView> view;
  uint32_t slot = kInvalidDescriptor;
  float param = 0.0f;  // UtilityPush::param1 of the scan-outs: the slot as raw bits, 0 = no ramp
  // sasrt-nx (2026-11-08, sasrt_gpu_identity_ramp), in this renderer's 1024-entry form: every channel's entry i stores the
  // level entry i would store if it were i (the texels are level(entry)): the scan-out then computes level(v) for its
  // 10-bit value v without the three texture loads (present_ps.hlsl, param1 = 1). Exact for any input, not only 8-bit
  // ones. Ridge Racer 6's ramp is not one (entry 256 is 193): only for games that load the linear ramp.
  bool identity = false;
  uint32_t identity_version = 0;  // the ramp version 'identity' was worked out for
  // vivapinata-nx (2026-11-12, vivapinata_present_lut): the ramp by 8-bit value as a 256 x 256 RGBA8 table, texel (i, j)
  // = (red's entry for i, green's for j, blue's for i), made with the ramp's texels and uploaded with them.
  std::unique_ptr<plume::RenderTexture> lut_texture;
  std::unique_ptr<plume::RenderTextureView> lut_view;
  uint32_t lut_slot = kInvalidDescriptor;
  uint32_t lut_version = 0;  // the ramp version the table holds (0: none)
  // ssasr-nx (2026-12-01, ssasr_present_compute): the same table by 8-bit value, a word each (red | green << 8 | blue << 16),
  // for present_lut_cs.hlsl; of the version lut_version names.
  uint32_t lut_words[256] = {};
};
rex::MadeAtStart<GameGamma> g_gamma;  // (port 1928: 7 KB, not in the program's file)
bool g_scanout_force_plain = false;  // vivapinata-nx (2026-11-12): vivapinata_present_lut_check's second drawing
bool g_scanout_used_lut = false;     // the last RecordScanOut went through the table

bool PresentLutOn() {
  static const bool on = REXCVAR_GET(vivapinata_present_lut);
  return on && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 89;
}

// vivapinata-nx (2026-11-12, vivapinata_present_lut): the 256 x 256 table present_lut_ps.hlsl reads, from the ramp's own
// texel values (the levels below are those of the ramp texture). present_ps's index for an 8-bit value n is
// round(n / 255 * 1023), which is (n * 2046 + 255) / 510: n * 1023 / 255 is never within 1 / 510 of a tie, far more than a
// float's error. Caller holds s.mutex, outside a pass.
void UploadGammaLutLocked(VideoState &s, const std::array<uint16_t, 3 * 1024> &ramp, uint32_t version) {
  constexpr plume::RenderFormat kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
  if (!g_gamma.lut_texture) {
    g_gamma.lut_texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(256, 256, 1, kFormat));
    if (!g_gamma.lut_texture)
      return;
    g_gamma.lut_texture->setName("vivapinata game gamma table");
    g_gamma.lut_view = g_gamma.lut_texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
    g_gamma.lut_slot = g_gamma.lut_view ? Video::AllocateTextureSlotLocked() : kInvalidDescriptor;
    if (g_gamma.lut_slot == kInvalidDescriptor) {
      g_gamma.lut_view.reset();
      g_gamma.lut_texture.reset();
      return;
    }
    Video::SetTextureSlotLocked(g_gamma.lut_slot, g_gamma.lut_texture.get(), g_gamma.lut_view.get());
    g_gamma.lut_version = 0;
  }
  UploadAllocation staging = s.uploads[s.frame].Allocate(256 * 256 * 4, 512);
  if (!staging)
    return;
  const auto level = [](uint16_t entry) {
    return uint8_t((std::min<uint32_t>(entry, 1023u) * 510u + 1023u) / 2046u);
  };
  uint8_t r[256], g[256], b[256];
  for (uint32_t n = 0; n < 256; ++n) {
    const uint32_t v = (n * 2046u + 255u) / 510u;
    r[n] = level(ramp[v]);
    g[n] = level(ramp[1024 + v]);
    b[n] = level(ramp[2048 + v]);
  }
  auto *texels = static_cast<uint8_t *>(staging.cpu);
  for (uint32_t j = 0; j < 256; ++j) {
    for (uint32_t i = 0; i < 256; ++i) {
      uint8_t *p = texels + (j * 256 + i) * 4;
      p[0] = r[i];
      p[1] = g[j];
      p[2] = b[i];
      p[3] = 255;
    }
  }
  for (uint32_t n = 0; n < 256; ++n)  // ssasr-nx (2026-12-01, ssasr_present_compute)
    g_gamma.lut_words[n] = uint32_t(r[n]) | uint32_t(g[n]) << 8 | uint32_t(b[n]) << 16;
  plume::RenderCommandList *cmd = s.command_list;
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(g_gamma.lut_texture.get(), plume::RenderTextureLayout::COPY_DEST));
  cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(g_gamma.lut_texture.get(), 0, 0),
                         plume::RenderTextureCopyLocation::PlacedFootprint(staging.ref.ref, kFormat, 256, 256, 1, 256,
                                                                           staging.ref.offset),
                         0, 0, 0, nullptr);
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(g_gamma.lut_texture.get(), plume::RenderTextureLayout::SHADER_READ));
  g_gamma.lut_version = version;
}

// Port 1445 (host code round, 2026-12-27): what the last whole pass through UpdateGameGammaLocked was made from, once nothing is
// left to do for it (its ramp uploaded, the first 300 frames' uploads over, 'identity' worked out). While it is the same, a frame
// only needs its list open and the ramp's slot: it copied the 6 KB ramp out under the lock (twice with a brightness step) and
// found out the same. Render thread, under s.mutex.
struct GammaDone {
  bool valid = false, game_gamma = false;
  int brightness = 0;
  uint32_t version = 0;
};
constinit GammaDone g_gamma_done;
void UpdateGameGammaLocked(VideoState &s, bool game_gamma, int brightness);

// Before the frame's passes (a copy may not be recorded inside one). Caller holds s.mutex.
inline void PrepareGameGammaLocked(VideoState &s) {
  g_gamma.param = 0.0f;
  const bool game_gamma = REXCVAR_GET(banjo_renut_game_gamma);
  const int brightness = REXCVAR_GET(ssasr_brightness);
  if (!game_gamma && brightness == 0)
    return;
  const uint32_t version = g_gamma.version.load(std::memory_order_relaxed);
  if (version == 0 && brightness == 0)  // no ramp yet, and none wanted (ScanOutRampFor's None)
    return;
  const GammaDone &d = g_gamma_done;
  if (d.valid && d.game_gamma == game_gamma && d.brightness == brightness && d.version == version) [[likely]] {
    if (Video::EnsureCommandListLocked())
      g_gamma.param = std::bit_cast<float>(g_gamma.slot);
    return;
  }
  UpdateGameGammaLocked(s, game_gamma, brightness);
}

[[gnu::cold, gnu::noinline]] void UpdateGameGammaLocked(VideoState &s, bool game_gamma, int brightness) {
  g_gamma_done.valid = false;
  std::array<uint16_t, 3 * 1024> ramp;
  uint32_t version;
  {
    std::lock_guard lock(g_gamma.mutex);
    ramp = g_gamma.ramp;
    version = g_gamma.version.load(std::memory_order_relaxed);
  }
  const uint32_t game_version = version;
  const int step = std::clamp(brightness, -5, 3);
  // Port 1064 (clos2-nx, tw2de_nx, 2026-12-26): the menu's Brightness row works without the game's ramp, on a straight one.
  const ScanOutRamp source = ScanOutRampFor(game_gamma, version, step);
  if (source == ScanOutRamp::Straight) {
    for (uint32_t i = 0; i < ramp.size(); ++i)
      ramp[i] = uint16_t(i % 1024);
    version = kStraightRampVersion;
  }
  if (source == ScanOutRamp::None || !Video::EnsureCommandListLocked())
    return;
  // ssasr-nx (2026-11-28, ssasr_brightness): the step's exponent on the ramp's entries (worked out again only when the
  // ramp or the step changes), and the step in the version, so a new step is uploaded as a new ramp is.
  {
    static std::array<uint16_t, 3 * 1024> adjusted;
    static uint32_t adjusted_version = 0;
    static int adjusted_step = 0;
    if (step != 0) {
      if (adjusted_version != version || adjusted_step != step) {
        for (size_t i = 0; i < ramp.size(); ++i)
          adjusted[i] = BrightnessEntry(ramp[i], step);
        adjusted_version = version;
        adjusted_step = step;
      }
      ramp = adjusted;
    }
    version += uint32_t(step + 5) << 24;  // the game's ramp versions stay far below 2^24
  }
  // kameo-nx (2026-11-03): 8 bits, not 32-bit floats: a quarter of the bytes for each of a pixel's three fetches. Each entry
  // is what the 8-bit swapchain would make of its float: n / 1023 is never nearer an 8-bit rounding tie than 0.0014 of a
  // level (checked for all 1024 values), so round and the render output agree.
  constexpr plume::RenderFormat kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
  if (!g_gamma.texture) {
    g_gamma.texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(1024, 1, 1, kFormat));
    if (!g_gamma.texture)
      return;
    g_gamma.texture->setName("banjo game gamma ramp");
    g_gamma.view = g_gamma.texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
    g_gamma.slot = g_gamma.view ? Video::AllocateTextureSlotLocked() : kInvalidDescriptor;
    if (g_gamma.slot == kInvalidDescriptor) {
      g_gamma.view.reset();
      g_gamma.texture.reset();
      return;
    }
    Video::SetTextureSlotLocked(g_gamma.slot, g_gamma.texture.get(), g_gamma.view.get());
    g_gamma.uploaded = 0;
    g_gamma.uploads = 0;
  }
  // Every frame at first: a frame's list can be dropped at start-up (run 78's first upload never arrived: black output).
  // kameo-nx (2026-11-03, banjo_renut_gamma_upload_once): after that, when it changes. The copy, every frame, cost a full
  // barrier before it and a full barrier with an L2 invalidate after it, right before the scan-out reads the frame.
  const bool upload = !banjo::renut_gpu::GammaUploadOnceOn() || g_gamma.uploaded != version || g_gamma.uploads < 300;
  if (upload) {
    ++g_gamma.uploads;
    UploadAllocation staging = s.uploads[s.frame].Allocate(1024 * 4, 512);
    if (!staging)
      return;
    auto *texels = static_cast<uint8_t *>(staging.cpu);
    // round(entry * 255 / 1023); an entry over 1023 was over 1.0 as a float, which the 8-bit output clamps.
    const auto level = [](uint16_t entry) {
      return uint8_t((std::min<uint32_t>(entry, 1023u) * 510u + 1023u) / 2046u);
    };
    for (uint32_t i = 0; i < 1024; ++i) {
      texels[i * 4 + 0] = level(ramp[i]);
      texels[i * 4 + 1] = level(ramp[1024 + i]);
      texels[i * 4 + 2] = level(ramp[2048 + i]);
      texels[i * 4 + 3] = 255;
    }
    plume::RenderCommandList *cmd = s.command_list;
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(g_gamma.texture.get(), plume::RenderTextureLayout::COPY_DEST));
    cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(g_gamma.texture.get(), 0, 0),
                           plume::RenderTextureCopyLocation::PlacedFootprint(staging.ref.ref, kFormat, 1024, 1, 1, 1024,
                                                                             staging.ref.offset),
                           0, 0, 0, nullptr);
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(g_gamma.texture.get(), plume::RenderTextureLayout::SHADER_READ));
    if (REXCVAR_GET(vivapinata_present_lut))  // vivapinata-nx (2026-11-12): the table, with the ramp
      UploadGammaLutLocked(s, ramp, version);
    if (g_gamma.uploaded != version) {
      REXLOG_INFO("[renut] {} gamma ramp applied (banjo_renut_game_gamma, ssasr_brightness): [0]={}/{}/{} [64]={}/{}/{} "
                  "[128]={}/{}/{} [255]={}/{}/{} (of 1024)", source == ScanOutRamp::Game ? "game" : "straight", ramp[0], ramp[1024], ramp[2048], ramp[256], ramp[1280], ramp[2304], ramp[512],
                  ramp[1536], ramp[2560], ramp[1023], ramp[2047], ramp[3071]);
    }
    g_gamma.uploaded = version;
  }
  g_gamma.param = std::bit_cast<float>(g_gamma.slot);  // the slot's bits (present_ps.hlsl); never 0, a dynamic slot
  // sasrt-nx (2026-11-08, sasrt_gpu_identity_ramp): worked out once a ramp version, as the texels are made above.
  if (g_gamma.identity_version != version) {
    g_gamma.identity_version = version;
    const auto level = [](uint32_t entry) { return (std::min<uint32_t>(entry, 1023u) * 510u + 1023u) / 2046u; };
    bool identity = true;
    for (uint32_t i = 0; i < 3 * 1024 && identity; ++i)
      identity = level(ramp[i]) == level(i % 1024);
    g_gamma.identity = identity;
  }
  // (GammaUploadOnceOn is latched; with it off every frame uploads, so nothing is ever done.)
  if (banjo::renut_gpu::GammaUploadOnceOn() && g_gamma.uploads >= 300)
    g_gamma_done = {true, game_gamma, brightness, game_version};
}

// Port 952 (hydro-thunder-nx, 2026-12-15): see backend/rcas_rule.h. A sharper picture, not the game's own, so off.
REXCVAR_DEFINE_BOOL(renut_rcas, false, "Renut",
                    "Sharpen a frame shown one to one (no upscale: the render height is the display's) with AMD FidelityFX "
                    "RCAS as it is presented. Not with FSR Full (its RCAS has run). false: as before");
REXCVAR_DEFINE_DOUBLE(renut_rcas_stops, 1.0, "Renut",
                      "renut_rcas's attenuation in stops: 0 is the strongest, each stop halves it (1: half, 2: a quarter)")
    .range(0.0, 2.0);

// ssasr-nx (2026-12-01, the present work): RecordScanOut in two: what it draws (PlanScanOut: the fit, the push block, the
// pipeline, whether through the gamma table) and the drawing (RecordPlannedScanOut), so PresentLocked can make the table's
// scan-out with the compute engine instead (ComputeScanOutLocked) under the same conditions.
struct ScanOutPlan {
  FrameFit fit;
  UtilityPush push{};
  plume::RenderPipeline *pipeline = nullptr;
  bool lut = false;  // through the gamma table (vivapinata_present_lut)
};

// Port 1445: PlanScanOut's log of a frame that is not 16:9 by its size, and its RCAS, out of its way.
[[gnu::cold, gnu::noinline]] void LogFrameShape(const FrameFit &fit, uint32_t src_w, uint32_t src_h, uint32_t out_w,
                                               uint32_t out_h, bool wide) {
  static uint32_t logged = 0;
  static uint64_t shown = 0;  // (each size once in a row, one thread presents)
  if (logged >= 8)
    return;
  if (const uint64_t sizes = uint64_t(src_w & 0xFFFFu) << 48 | uint64_t(src_h & 0xFFFFu) << 32 |
                             uint64_t(out_w & 0xFFFFu) << 16 | uint64_t(out_h & 0xFFFFu); sizes != shown) {
    const plume::RenderViewport &vp = fit.viewport;
    shown = sizes;
    ++logged;
    REXLOG_INFO("[renut] the game's {}x{} frame, not 16:9 by its size, on a {}x{} screen: {:.0f}x{:.0f} at {:.0f},{:.0f}, "
                "{:.1f} % of its width and {:.1f} % of its height shown (renut_present_16_9 {})", src_w, src_h, out_w, out_h,
                vp.width, vp.height, vp.x, vp.y, fit.visible[0] * 100.0f, fit.visible[1] * 100.0f, wide);
  }
}
[[gnu::cold, gnu::noinline]] void PlanRcas(UtilityPush &push, uint32_t src_w, uint32_t src_h) {
  push.sampler_index = banjo::renut_gpu::kPresentRcasSampler;
  push.scale[0] = float(src_w - 1);
  push.scale[1] = float(src_h - 1);
  push.translate[0] = banjo::renut_gpu::RcasScale(REXCVAR_GET(renut_rcas_stops));
  push.translate[1] = banjo::renut_gpu::RcasFlat(banjo::renut_gpu::FsrFlat());
  static bool logged = false;
  if (!logged) {
    REXLOG_INFO("[renut] standalone RCAS at {}x{}, strength {:.3f} (renut_rcas, port 952)", src_w, src_h, push.translate[0]);
    logged = true;
  }
}

ScanOutPlan PlanScanOut(VideoState &s, const PresentImage &image, uint32_t out_w, uint32_t out_h) {
  ScanOutPlan plan;
  const uint32_t src_w = image.source_width ? image.source_width : image.width;
  const uint32_t src_h = image.source_height ? image.source_height : image.height;
  // Port 1065 (clos2-nx, 2026-12-26, renut_present_16_9): the frame's shape on the screen need not be its size in pixels.
  const bool wide = FrameShownWide(REXCVAR_GET(renut_present_16_9), image.gamma > 0.0f, src_w, src_h, out_w, out_h);
  plan.fit = wide ? FitFrame(out_w, out_h, 16, 9) : FitFrame(out_w, out_h, src_w, src_h);
  const FrameFit &fit = plan.fit;
  const plume::RenderViewport &vp = fit.viewport;
  if (src_w && src_h && !FrameSizeIsWide(src_w, src_h)) [[unlikely]]
    LogFrameShape(fit, src_w, src_h, out_w, out_h, wide);
  UtilityPush &push = plan.push;
  // The frame's share of the texture, less what the fit trims from its edges.
  const float frame_u = image.width ? float(src_w) / float(image.width) : 1.0f;
  const float frame_v = image.height ? float(src_h) / float(image.height) : 1.0f;
  push.scale[0] = frame_u * fit.visible[0];
  push.scale[1] = frame_v * fit.visible[1];
  push.translate[0] = frame_u * (1.0f - fit.visible[0]) * 0.5f;
  push.translate[1] = frame_v * (1.0f - fit.visible[1]) * 0.5f;
  push.texture_index = image.descriptor;
  push.sampler_index = kLinearClampSamplerSlot;
  // kameo-nx (2026-11-03, banjo_renut_present_texel_load): one texel for each output pixel, from the texture's corner: the
  // texel itself, which is what filtering at its centre gives. All ones in the sampler index (present_ps.hlsl).
  if (banjo::renut_gpu::PresentTexelLoadOn() && image.width == src_w && image.height == src_h && vp.x == 0.0f &&
      vp.y == 0.0f && vp.width == float(src_w) && vp.height == float(src_h) && fit.visible[0] == 1.0f &&
      fit.visible[1] == 1.0f)
    push.sampler_index = UINT32_MAX;
  push.param0 = image.gamma > 0.0f ? image.gamma : s.output_gamma;
  // kameo-nx (2026-11-03, banjo_renut_present_no_pow): the shader skips an exponent of exactly 1; a negative one is its size
  // with the pow kept (the key off).
  if (push.param0 == 1.0f && !banjo::renut_gpu::PresentNoPowOn())
    push.param0 = -1.0f;
  push.param1 = image.gamma > 0.0f ? 0.0f : g_gamma.param;  // banjo-nx: not on banjo_renut_diag_show_texture's views
  // sasrt-nx (2026-11-08, sasrt_gpu_identity_ramp; the second GPU round): an identity ramp's lookup computed instead: 1 in
  // param1's bits (slots 0-2 are the null textures, never the ramp's).
  if (push.param1 != 0.0f && g_gamma.identity && sasrt::gpu_round::On(sasrt::gpu_round::kIdentityRamp)) {
    push.param1 = std::bit_cast<float>(1u);
    sasrt::gpu_round::Count(sasrt::gpu_round::kIdentityRamp);
  }
  // Port 952 (hydro-thunder-nx): RCAS on a frame loaded one to one. The texel load reads neither scale nor translate, so they carry
  // the source's last texel (the border RCAS clamps its taps to) and RCAS's weight scale and flat test; the sampler index's lowest
  // bit clear tells present_ps.hlsl. The shader's gamma parameters stay as they are. Not the gamma table's scan-out (below): it needs
  // the plain texel load.
  if (banjo::renut_gpu::RcasApplies(REXCVAR_GET(renut_rcas), push.sampler_index, image.gamma > 0.0f,
                                    banjo::renut_gpu::UpscaleFilter(), src_w, src_h)) [[unlikely]]
    PlanRcas(push, src_w, src_h);
  // vivapinata-nx (2026-11-12, vivapinata_present_lut): the ramp texture's lookups (param1 its slot, not 0 or the identity's
  // 1) of an 8-bit frame loaded at one to one with no pow: the table made from the same ramp version instead.
  plan.pipeline = s.present_pipeline.get();
  const uint32_t ramp_bits = std::bit_cast<uint32_t>(push.param1);
  if (s.present_lut_pipeline && PresentLutOn() && !g_scanout_force_plain && image.unorm8 && push.sampler_index == UINT32_MAX &&
      push.param0 == 1.0f && ramp_bits > 1u && ramp_bits == g_gamma.slot && g_gamma.lut_version != 0 &&
      g_gamma.lut_version == g_gamma.uploaded && g_gamma.lut_slot != kInvalidDescriptor) {
    plan.pipeline = s.present_lut_pipeline.get();
    push.param1 = std::bit_cast<float>(g_gamma.lut_slot);
    plan.lut = true;
  }
  return plan;
}

// The frame's texture readable by the scan-out's stages (a compute read waits for the frame's rendering: deko3d's
// primitives barrier, which a fragment barrier is not), and the frame's mark for sasrt_deko3d_diag_trace.
void PrepareScanOutSource(VideoState &s, const PresentImage &image, bool compute) {
  plume::RenderCommandList *cmd = s.command_list;
#if defined(PLUME_DEKO3D)
  if (IsDeko3D())
    banjo::renut_gpu::deko3d::TraceFrameBoundary();  // sasrt-nx (2026-11-08, sasrt_deko3d_diag_trace)
#endif
  if (compute || (image.layout && *image.layout != plume::RenderTextureLayout::SHADER_READ)) {
    cmd->barriers(compute ? plume::RenderBarrierStage::COMPUTE : plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(image.texture, plume::RenderTextureLayout::SHADER_READ));
    if (image.layout)
      *image.layout = plume::RenderTextureLayout::SHADER_READ;
  }
}

// Port 1445: the count goes up in line, the line is logged at the 1st, 3rd, 7th ... 2^k - 1th (it was one copy of the code for
// each of the two, inside the frame's way).
struct ScanOutCount {
  const char *what;
  uint64_t scans = 0, logged = 0;
};
[[gnu::cold, gnu::noinline]] void LogScanOutCount(ScanOutCount &c) {
  c.logged = c.scans;
  RGPU_INFO("{}: {} frames", c.what, c.scans);
}
inline void NoteScanOut(ScanOutCount &c) {
  if (++c.scans >= c.logged * 2 + 1) [[unlikely]]
    LogScanOutCount(c);
}
void NoteLutScanOut() {
  static constinit ScanOutCount count{"[renut] scan-out through the gamma table (vivapinata_present_lut)"};
  NoteScanOut(count);
}

void RecordPlannedScanOut(VideoState &s, const PresentImage &image, const ScanOutPlan &plan) {
  plume::RenderCommandList *cmd = s.command_list;
  PrepareScanOutSource(s, image, false);
  const plume::RenderViewport &vp = plan.fit.viewport;
  cmd->setViewports(vp);
  cmd->setScissors(plume::RenderRect(int32_t(vp.x), int32_t(vp.y), int32_t(vp.x + vp.width),
                                     int32_t(vp.y + vp.height)));
  cmd->setGraphicsPipelineLayout(s.utility_layout.get());
  g_scanout_used_lut = plan.lut;
  if (plan.lut)
    NoteLutScanOut();
  cmd->setPipeline(plan.pipeline);
  cmd->setGraphicsDescriptorSet(s.texture_set.get(), 0);
  cmd->setGraphicsDescriptorSet(s.sampler_set.get(), 1);
  cmd->setGraphicsPushConstants(0, &plan.push, 0, sizeof(plan.push));
  cmd->drawInstanced(3, 1, 0, 0);
}

void RecordScanOut(VideoState &s, const PresentImage &image, uint32_t out_w, uint32_t out_h) {
  RecordPlannedScanOut(s, image, PlanScanOut(s, image, out_w, out_h));
}

#if defined(PLUME_DEKO3D)
// ssasr-nx (2026-12-01, the present work -- "a compute pass with the table in shared memory ... Same
// pixels"; ssasr_present_compute, A/B 337): the gamma table's scan-out (a plan through the table, its frame loaded at one
// to one filling the whole output) by the compute engine into the swapchain image: present_lut_cs.hlsl, the table's words
// in shared memory, one texture fetch a pixel instead of present_lut_ps's three. The same bytes: the table's 8-bit
// values stored as k / 255 into the 8-bit image give k back, as the pixel shader's output does. False (nothing
// recorded): the pixel shader draws it as before.
// ssasr_present_compute_check (off): every 10 s the frame also drawn by the pixel shader into a target of its own, both
// read back and compared byte for byte when the slot's frame has run (CompletePresentCheckLocked).
std::chrono::steady_clock::time_point g_present_check_next{};
void RecordPresentCheckLocked(VideoState &s, const PresentImage &image, const ScanOutPlan &plan, plume::RenderTexture *back,
                              uint32_t out_w, uint32_t out_h);

bool ComputeScanOutLocked(VideoState &s, const PresentImage &image, const ScanOutPlan &plan, uint32_t image_index,
                          plume::RenderTexture *back, uint32_t out_w, uint32_t out_h) {
  if (!s.present_cs_pipeline || !plan.lut || !SsasrPresentComputeOn() ||
      banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 337)
    return false;
  const uint32_t src_w = image.source_width ? image.source_width : image.width;
  const uint32_t src_h = image.source_height ? image.source_height : image.height;
  const plume::RenderViewport &vp = plan.fit.viewport;
  if (src_w != out_w || src_h != out_h || vp.x != 0.0f || vp.y != 0.0f || vp.width != float(out_w) ||
      vp.height != float(out_h) || plan.push.sampler_index != UINT32_MAX)
    return false;
  // The image's storage descriptor: a bindless slot of its own, written again after each swapchain build.
  if (s.present_cs_image_slots.size() <= image_index) {
    s.present_cs_image_slots.resize(image_index + 1, kInvalidDescriptor);
    s.present_cs_image_written.resize(image_index + 1, false);
  }
  uint32_t &slot = s.present_cs_image_slots[image_index];
  if (slot == kInvalidDescriptor) {
    slot = Video::AllocateTextureSlotLocked();
    if (slot == kInvalidDescriptor)
      return false;
  }
  if (!s.present_cs_image_written[image_index]) {
    plume::Deko3DSetStorageImage(s.texture_set.get(), slot, back);
    s.present_cs_image_written[image_index] = true;
  }
  // The slot's table buffer, when the table changed since it was written (the slot's last frame has run: its buffer is
  // free).
  const uint32_t f = s.frame;
  if (s.present_cs_table_version[f] != g_gamma.lut_version) {
    void *words = s.present_cs_table[f]->map();
    if (!words)
      return false;
    std::memcpy(words, g_gamma.lut_words, sizeof(g_gamma.lut_words));
    s.present_cs_table[f]->unmap();
    s.present_cs_table_version[f] = g_gamma.lut_version;
  }
  plume::RenderCommandList *cmd = s.command_list;
  PrepareScanOutSource(s, image, true);
  cmd->barriers(plume::RenderBarrierStage::COMPUTE,
                plume::RenderTextureBarrier(back, plume::RenderTextureLayout::GENERAL));
  cmd->setComputePipelineLayout(s.present_cs_layout.get());
  cmd->setPipeline(s.present_cs_pipeline.get());
  cmd->setComputeDescriptorSet(s.texture_set.get(), 0);
  cmd->setComputeDescriptorSet(s.present_cs_table_set[f].get(), 1);
  banjo::renut_gpu::record::BindComputeImage(cmd, 0, s.texture_set.get(), slot);  // through the stage's proxy
  uint32_t push[8] = {image.descriptor, out_w, out_h, 0, 0, 0, 0, 0};  // PresentLutPush (present_lut_cs.hlsl)
  cmd->setComputePushConstants(0, push, 0, sizeof(push));
  cmd->dispatch((out_w + 63) / 64, (out_h + 63) / 64, 1);
  g_scanout_used_lut = true;
  NoteLutScanOut();
  static constinit ScanOutCount computed{"[ssasr] scan-out by the compute engine (ssasr_present_compute)"};
  NoteScanOut(computed);

  static constinit std::atomic<int8_t> check{0};
  if (LatchedSwitch(check, [] { return SsasrPresentComputeCheckOn(); }) && s.present_check_slot < 0) [[unlikely]]
    RecordPresentCheckLocked(s, image, plan, back, out_w, out_h);
  return true;
}

// ssasr_present_compute_check: the swapchain image read back, the pixel shader's drawing of the same plan into the
// check target read back, both compared when the slot's frame has run. (Port 1445: apart from the scan-out.)
[[gnu::cold, gnu::noinline]] void RecordPresentCheckLocked(VideoState &s, const PresentImage &image, const ScanOutPlan &plan,
                                                          plume::RenderTexture *back, uint32_t out_w, uint32_t out_h) {
  plume::RenderCommandList *cmd = s.command_list;
  {
    const auto now = std::chrono::steady_clock::now();
    if (now >= g_present_check_next) {
      g_present_check_next = now + std::chrono::seconds(10);
      if (!s.present_check_target || s.present_check_width != out_w || s.present_check_height != out_h) {
        s.present_check_framebuffer.reset();
        s.present_check_target.reset();
        s.present_check_readback[0].reset();
        s.present_check_readback[1].reset();
        plume::RenderTextureDesc desc =
            plume::RenderTextureDesc::Texture2D(out_w, out_h, 1, plume::RenderFormat::R8G8B8A8_UNORM);
        desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
        s.present_check_target = s.device->createTexture(desc);
        const plume::RenderTexture *attachment = s.present_check_target.get();
        if (attachment)
          s.present_check_framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(&attachment, 1));
        s.present_check_row = (out_w + 63) & ~63u;
        for (auto &r : s.present_check_readback)
          r = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(s.present_check_row) * out_h * 4));
        s.present_check_width = out_w;
        s.present_check_height = out_h;
      }
      if (s.present_check_framebuffer && s.present_check_readback[0] && s.present_check_readback[1]) {
        constexpr plume::RenderFormat kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
        cmd->barriers(plume::RenderBarrierStage::COPY | plume::RenderBarrierStage::COMPUTE,
                      plume::RenderTextureBarrier(back, plume::RenderTextureLayout::COPY_SOURCE));
        cmd->copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(s.present_check_readback[0].get(), kFormat,
                                                                                 out_w, out_h, 1, s.present_check_row),
                               plume::RenderTextureCopyLocation::Subresource(back));
        cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                      plume::RenderTextureBarrier(s.present_check_target.get(), plume::RenderTextureLayout::COLOR_WRITE));
        cmd->setFramebuffer(s.present_check_framebuffer.get());
        RecordPlannedScanOut(s, image, plan);
        cmd->setFramebuffer(nullptr);
        cmd->barriers(plume::RenderBarrierStage::COPY,
                      plume::RenderTextureBarrier(s.present_check_target.get(), plume::RenderTextureLayout::COPY_SOURCE));
        cmd->copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(s.present_check_readback[1].get(), kFormat,
                                                                                 out_w, out_h, 1, s.present_check_row),
                               plume::RenderTextureCopyLocation::Subresource(s.present_check_target.get()));
        // The copy engine's read of the swapchain image done before the overlays draw into it (a full barrier).
        cmd->barriers(plume::RenderBarrierStage::COPY | plume::RenderBarrierStage::GRAPHICS,
                      plume::RenderTextureBarrier(back, plume::RenderTextureLayout::COLOR_WRITE));
        s.present_check_slot = int(s.frame);
      }
    }
  }
}
#endif

// banjo-nx: the test captures (banjo_renut_capture.h). CaptureFrame asks; the next Present, minimized or not, scans
// the guest image out once more into an offscreen target of the frame's size and reads it back.
struct FrameCapture {
  std::mutex mutex;
  std::condition_variable cv;
  std::atomic<uint64_t> requested{0};
  uint64_t served = 0;  // under mutex
  bool ok = false;
  rex::ui::RawImage image;
  // Render thread only. Kept between captures of one size (the recording takes one per frame); never in flight
  // between them, as each capture waits for the GPU.
  std::unique_ptr<plume::RenderTexture> target;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  std::unique_ptr<plume::RenderBuffer> readback;
  uint32_t width = 0, height = 0, row_texels = 0;
  uint64_t served_render = 0;
};
FrameCapture g_capture;

// The present pipeline's format (kSwapChainFormat in video.cpp).
constexpr plume::RenderFormat kCaptureFormat = plume::RenderFormat::B8G8R8A8_UNORM;

[[gnu::cold]] bool CaptureFrameLocked(VideoState &s, const PresentImage &image, rex::ui::RawImage &out) {
  const uint32_t w = image.source_width ? image.source_width : image.width;
  const uint32_t h = image.source_height ? image.source_height : image.height;
  if (!w || !h || !Video::EnsureCommandListLocked())
    return false;
  FrameCapture &c = g_capture;
  if (!c.target || c.width != w || c.height != h) {
    c.framebuffer.reset();
    c.target.reset();
    c.readback.reset();
    plume::RenderTextureDesc desc = plume::RenderTextureDesc::Texture2D(w, h, 1, kCaptureFormat);
    desc.flags |= plume::RenderTextureFlag::RENDER_TARGET;
    c.target = s.device->createTexture(desc);
    if (!c.target)
      return false;
    const plume::RenderTexture *attachment = c.target.get();
    c.framebuffer = s.device->createFramebuffer(plume::RenderFramebufferDesc(&attachment, 1));
    c.row_texels = (w + 63) & ~63u;  // D3D12 copies rows of 256-byte multiples
    c.readback = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(c.row_texels) * h * 4));
    if (!c.framebuffer || !c.readback) {
      c.framebuffer.reset();
      c.target.reset();
      c.readback.reset();
      return false;
    }
    c.width = w;
    c.height = h;
  }
  // The frame scanned out into the capture's target, which is copied into its readback buffer (port 1445: once for both drawings).
  const auto scan_out = [&](plume::RenderCommandList *list) {
    list->barriers(plume::RenderBarrierStage::GRAPHICS,
                   plume::RenderTextureBarrier(c.target.get(), plume::RenderTextureLayout::COLOR_WRITE));
    list->setFramebuffer(c.framebuffer.get());
    RecordScanOut(s, image, w, h);
    list->setFramebuffer(nullptr);
    list->barriers(plume::RenderBarrierStage::COPY,
                   plume::RenderTextureBarrier(c.target.get(), plume::RenderTextureLayout::COPY_SOURCE));
    list->copyTextureRegion(
        plume::RenderTextureCopyLocation::PlacedFootprint(c.readback.get(), kCaptureFormat, w, h, 1, c.row_texels),
        plume::RenderTextureCopyLocation::Subresource(c.target.get()));
  };
  plume::RenderCommandList *cmd = s.command_list;
  bool raw = false;
  bool raw_rgba = false;  // the frame texture's bytes are R G B A (else B G R A, as the scan-out's readback)
#if defined(PLUME_DEKO3D)
  if (REXCVAR_GET(banjo_renut_capture_raw) && IsDeko3D()) {
    const auto *t = static_cast<const plume::Deko3DTexture *>(image.texture);
    if (t && t->valid) {
      switch (t->desc.format) {
      case plume::RenderFormat::R8G8B8A8_TYPELESS:
      case plume::RenderFormat::R8G8B8A8_UNORM:
        raw = raw_rgba = true;
        break;
      case plume::RenderFormat::B8G8R8A8_UNORM:
        raw = true;
        break;
      default:
        break;
      }
    }
    static int logged = 0;
    if (t && logged++ < 4)
      RGPU_INFO("banjo_renut_capture_raw: frame texture {}x{} format {}{}", t->desc.width, t->desc.height,
                int(t->desc.format), raw ? "" : ": not 8-bit RGBA or BGRA, the scan-out is captured");
  }
#endif
  if (raw) {
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(image.texture, plume::RenderTextureLayout::COPY_SOURCE));
    if (image.layout)
      *image.layout = plume::RenderTextureLayout::COPY_SOURCE;
    const plume::RenderBox box(0, 0, int32_t(w), int32_t(h));
    cmd->copyTextureRegion(
        plume::RenderTextureCopyLocation::PlacedFootprint(c.readback.get(), kCaptureFormat, w, h, 1, c.row_texels),
        plume::RenderTextureCopyLocation::Subresource(image.texture), 0, 0, 0, &box);
  } else {
    scan_out(cmd);
  }
  // Submits the frame's work with the capture and waits; the next list starts with nothing bound.
  detail::SubmitAndWaitLocked(s);
  const auto *data = static_cast<const uint8_t *>(c.readback->map());
  if (!data)
    return false;
  out.width = w;
  out.height = h;
  out.stride = size_t(w) * 4;
  out.data.resize(size_t(w) * h * 4);
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t *row = data + size_t(y) * c.row_texels * 4;
    uint8_t *dest = out.data.data() + size_t(y) * w * 4;
    // B G R A -> R G B X; a raw RGBA frame texture is in order already (before 2026-10-17 it was swapped too: every
    // raw capture of the Ryujinx runs had red and blue exchanged, the screen itself did not).
    const uint32_t r = raw_rgba ? 0 : 2, b = raw_rgba ? 2 : 0;
    for (uint32_t x = 0; x < w; ++x) {
      dest[x * 4 + 0] = row[x * 4 + r];
      dest[x * 4 + 1] = row[x * 4 + 1];
      dest[x * 4 + 2] = row[x * 4 + b];
      dest[x * 4 + 3] = 0xFF;
    }
  }
  c.readback->unmap();
  // vivapinata-nx (2026-11-12, vivapinata_present_lut_check): the same frame through the plain scan-out (present_ps's
  // three ramp fetches), compared with the table's drawing byte for byte.
  if (!raw && g_scanout_used_lut && REXCVAR_GET(vivapinata_present_lut_check) && Video::EnsureCommandListLocked()) {
    g_scanout_force_plain = true;
    scan_out(s.command_list);
    g_scanout_force_plain = false;
    detail::SubmitAndWaitLocked(s);
    if (const auto *plain = static_cast<const uint8_t *>(c.readback->map())) {
      uint64_t differ = 0;
      int largest = 0;
      for (uint32_t y = 0; y < h; ++y) {
        const uint8_t *row = plain + size_t(y) * c.row_texels * 4;
        const uint8_t *lut = out.data.data() + size_t(y) * w * 4;
        for (uint32_t x = 0; x < w; ++x) {
          const int d[3] = {row[x * 4 + 2] - lut[x * 4 + 0], row[x * 4 + 1] - lut[x * 4 + 1], row[x * 4 + 0] - lut[x * 4 + 2]};
          if (d[0] || d[1] || d[2]) {
            ++differ;
            for (int k : d)
              largest = std::max(largest, std::abs(k));
          }
        }
      }
      c.readback->unmap();
      RGPU_INFO("[renut] gamma table check (vivapinata_present_lut_check): {} of {} pixels differ from the plain "
                "scan-out (largest {} levels)", differ, uint64_t(w) * h, largest);
    }
  }
  return true;
}

// S4ep2-XBLA-nx (s4ep2_frame_capture): the capture frame's picture as the present scans it out (the game's gamma ramp,
// the scale and fit applied), RGBX 8-bit after a one-line header; asked for by S4RequestScanOutLocked.
std::filesystem::path g_s4_scanout_file;

// From PresentLocked: two loads when nobody asked (port 1445: in line; the serving apart).
void ServeCaptureNow(VideoState &s, const PresentImage *image);
inline void ServeCaptureLocked(VideoState &s, const PresentImage *image) {
  if (!g_s4_scanout_file.empty() || g_capture.requested.load(std::memory_order_acquire) != g_capture.served_render) [[unlikely]]
    ServeCaptureNow(s, image);
}
[[gnu::cold, gnu::noinline]] void ServeCaptureNow(VideoState &s, const PresentImage *image) {
  FrameCapture &c = g_capture;
  if (!g_s4_scanout_file.empty() && image && image->texture && image->descriptor != kInvalidDescriptor) [[unlikely]] {
    rex::ui::RawImage out;
    const bool ok = CaptureFrameLocked(s, *image, out);
    if (ok) {
      const std::string head = fmt::format("S4SCAN1 width {} height {} stride {} format RGBX8 (scanned out, gamma ramp {})\n",
                                           out.width, out.height, out.stride, g_gamma.param != 0.0f ? "applied" : "not applied");
      std::vector<uint8_t> bytes(head.begin(), head.end());
      bytes.insert(bytes.end(), out.data.begin(), out.data.end());
      S4QueueFile(g_s4_scanout_file, std::move(bytes));
    }
    REXLOG_INFO("[capture] scanned-out picture {}: {}", ok ? "read" : "NOT read", g_s4_scanout_file.string());
    g_s4_scanout_file.clear();
  }
  const uint64_t requested = c.requested.load(std::memory_order_acquire);
  if (requested == c.served_render || !image || !image->texture || image->descriptor == kInvalidDescriptor)
    return;
  rex::ui::RawImage out;
  const bool ok = CaptureFrameLocked(s, *image, out);
  c.served_render = requested;
  {
    std::lock_guard lock(c.mutex);
    c.image = std::move(out);
    c.ok = ok;
    c.served = requested;
  }
  c.cv.notify_all();
}

// banjo_renut_diag_show_texture: the texture to show instead of the frame, when it has a 2D host texture and slot.
// Port 443 (2026-11-30; Theft4-NX's U12, the audit's P5): also a list "HEADER@GAMMA,HEADER@GAMMA,..." shown in turn,
// each for banjo_renut_diag_show_cycle_s seconds from the first frame shown (the frame itself first, for one turn), so
// one console run without input captures every buffer of a chain at the same view; "@GAMMA" may be left out
// (banjo_renut_diag_show_gamma). The log names each change ([showtex]). One entry: that texture always, as before.
bool DiagTextureImageNow(PresentImage &out);
inline bool DiagTextureImageLocked(PresentImage &out) {  // port 1445: one test a frame without the key
  static constinit std::atomic<int8_t> named{0};
  if (!LatchedSwitch(named, [] { return !std::string(REXCVAR_GET(banjo_renut_diag_show_texture)).empty(); })) [[likely]]
    return false;
  return DiagTextureImageNow(out);
}
[[gnu::cold, gnu::noinline]] bool DiagTextureImageNow(PresentImage &out) {
  struct Item {
    u32 va;
    float gamma;
  };
  static const std::vector<Item> items = [] {
    std::vector<Item> list;
    const std::string v = REXCVAR_GET(banjo_renut_diag_show_texture);
    const float default_gamma = float(REXCVAR_GET(banjo_renut_diag_show_gamma));
    size_t at = 0;
    while (at < v.size() && list.size() < 64) {
      size_t end = v.find(',', at);
      if (end == std::string::npos)
        end = v.size();
      const std::string item = v.substr(at, end - at);
      at = end + 1;
      const size_t g = item.find('@');
      const u32 va = u32(std::strtoul(item.substr(0, g).c_str(), nullptr, 16));
      float gamma = g == std::string::npos ? default_gamma : float(std::atof(item.substr(g + 1).c_str()));
      if (!(gamma > 0.0f) || gamma > 1000.0f)  // a gamma that cannot be read: the key's
        gamma = default_gamma;
      if (va)
        list.push_back({va, gamma});
    }
    return list;
  }();
  if (items.empty())
    return false;
  u32 va = items[0].va;
  float gamma = items[0].gamma;
  if (items.size() > 1) {
    static const auto start = std::chrono::steady_clock::now();
    static const int64_t period = std::clamp<int64_t>(REXCVAR_GET(banjo_renut_diag_show_cycle_s), 1, 3600);
    const int64_t turn =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start).count() / period;
    const int64_t index = turn % int64_t(items.size() + 1) - 1;  // -1: the frame itself
    static int64_t logged = -2;
    if (index != logged) {
      logged = index;
      if (index < 0)
        RGPU_INFO("[showtex] turn {}: the frame", turn);
      else
        RGPU_INFO("[showtex] turn {}: texture {:08X} at gamma {}", turn, items[size_t(index)].va,
                  items[size_t(index)].gamma);
    }
    if (index < 0)
      return false;
    va = items[size_t(index)].va;
    gamma = items[size_t(index)].gamma;
  }
  HostTexture *t = FindHostTextureLocked(va);
  if (!t || !t->texture || t->slot == UINT32_MAX || t->slot == kInvalidDescriptor ||
      t->dimension != TextureDimension::Tex2D || t->stacked)
    return false;
  out.texture = t->texture.get();
  out.layout = &t->layout;
  out.descriptor = t->slot;
  out.width = t->alloc_width;
  out.height = t->alloc_height;
  out.gamma = gamma;  // port 443: the entry's
  return true;
}

// banjo-nx (2026-11-21, item 5, banjo_deko3d_stage_submit): the present made by the command stage after its submit of
// the frame (StagePresentCall, below the present fences it records), and the render thread's last such call: the next
// acquire (a queue operation, as the stage's submits and presents are) waits for it, so the two threads never use the
// queue at once (it comes a whole frame of recording later: no wait in practice).
struct StagePresentArgs {
  plume::RenderSwapChain *swap_chain;
  uint32_t image_index, pad;
  plume::RenderCommandSemaphore *wait;
  std::atomic<bool> *resize_requested;
  plume::RenderCommandFence *fence;  // the frame's (the present fence's copy)
  uint64_t swap;                     // port 957: the guest's Swap ordinal for the cadence hold, 0 none
};
void StagePresentCall(const void *a);
uint64_t g_last_present_call = 0;
bool g_present_staged = false;  // PresentLocked made the present a stage call (Video::Present: the fence is its)
bool g_keyboard_presentation_paused = false;  // port 717: guarded by VideoState::mutex

// pgr4-nx (2026-12-07, renut_present_cpu_acquire, A/B 488): the image taken on the CPU, its queue wait at the submit.
bool PresentCpuAcquireOn() {
#if defined(PLUME_DEKO3D)
  static constinit std::atomic<int8_t> on{0};
  return LatchedSwitch(on, [] { return REXCVAR_GET(renut_present_cpu_acquire); }) && IsDeko3D() &&
         banjo::renut_gpu::g_ab_off_plain != 488;
#else
  return false;
#endif
}
// The present's waits before its acquire, and the acquire's own (Video::PresentWaitReport's 10 s line).
std::atomic<uint64_t> g_present_waits_presents{0}, g_present_waits_cpu{0}, g_present_wait_last_us{0},
    g_present_wait_kicks_us{0}, g_present_wait_acquire_us{0};
std::atomic<uint64_t> g_present_wait_outside_us{0};  // port 1821: WaitForDisplay's, before the present
// Port 1316 (PES18-NX, JohnJames29, 2026-12-27): the stage's own half of a present (StagePresentCall): the cadence hold and the call that
// queues the image, each in all and at its longest. The render thread's wait for the stage's last present is made of these and of the
// stage's lateness ("[renut] stage late", port 1310).
std::atomic<uint64_t> g_stage_hold_us{0}, g_stage_hold_worst_us{0}, g_stage_queue_us{0}, g_stage_queue_worst_us{0};
void NoteStagePart(std::atomic<uint64_t> &sum, std::atomic<uint64_t> &worst, uint64_t us) {  // the stage's thread alone
  sum.fetch_add(us, std::memory_order_relaxed);
  if (us > worst.load(std::memory_order_relaxed))
    worst.store(us, std::memory_order_relaxed);
}
uint64_t MicrosBetween(std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(b - a).count());
}

#if defined(RENUT_LSFG)
// pgr4-nx (2026-12-11, blacklight_reswitch's LSFG; its present.cpp's form): the picture
// Renut draws while frame generation is on (the swap chain's size and format), and the stage call that hands it to
// lsfg_present after the frame's submit. The picture is this present's: the same scan-out (PlanScanOut,
// RecordPlannedScanOut) and overlays, into this image instead of a swap image.
struct LsfgTarget {
  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  uint32_t width = 0, height = 0;
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
};
LsfgTarget g_lsfg_target;
// LSFG GPU round (2026-12-17, renut_lsfg_draw_into_history): the generator's two history images as render targets of
// Renut's (RGBA8, the display's size). A frame's picture is drawn into the one of its turn, and lsfg_present samples
// it there; the target above is made and drawn only for a frame that goes the way before.
struct LsfgHistory {
  std::unique_ptr<plume::RenderTexture> texture[2];
  std::unique_ptr<plume::RenderFramebuffer> framebuffer[2];
  uint32_t width = 0, height = 0;
};
LsfgHistory g_lsfg_history;
// LSFG GPU round (2026-12-17, renut_lsfg_draw_into_slot): where the generator works below
// the display's size (docked), the picture is drawn into one of two targets of the swap images' format by turns. Each
// stays untouched for two frames, so lsfg_present's present thread shows the real frame straight from it and the
// display-sized copy for that thread is not made.
LsfgTarget g_lsfg_kept[2];
uint32_t g_lsfg_frame = 0;  // every frame through the generator: the history image of its turn is frame & 1
bool g_lsfg_handed = false;  // port 1113: a frame went to lsfg_present since its last Drain (it may still be in the stage's stream)
struct StageLsfgArgs {
  plume::Deko3DSwapChain *swap_chain;
  const DkImage *image;
  plume::RenderCommandFence *fence;
  lsfg_present::FrameImages images;
};
void StageLsfgCall(const void *a);
void StageLsfgBeforeDrawCall(const void *a) {
  uint32_t index = 0;
  std::memcpy(&index, a, sizeof(index));
  lsfg_present::BeforeDraw(index);
}

[[gnu::noinline]] void PresentGeneratedLocked(VideoState &s, const PresentImage &image) {
  banjo::renut_gpu::record::WaitStageCall(g_last_present_call);  // the stage's last present or hand-over made
  g_last_present_call = 0;
  const uint32_t out_w = s.swap_chain->getWidth(), out_h = s.swap_chain->getHeight();
  // The swap images' own format (RGBA8 with ssasr_present_compute, else BGRA8): lsfg_present copies this image into
  // images of that format.
  const plume::RenderFormat format = static_cast<const plume::Deko3DTexture *>(s.swap_chain->getTexture(0))->desc.format;
  LsfgTarget &t = g_lsfg_target;
  // renut_lsfg_draw_into_history: this frame's history image, when pictures of this size may be drawn into one.
  auto *dk_swap = static_cast<plume::Deko3DSwapChain *>(s.swap_chain.get());
  LsfgHistory &h = g_lsfg_history;
  const bool history = lsfg_present::HistoryTargets(out_w, out_h, dk_swap->textures[0]->format);
  if (history && (!h.texture[0] || !h.texture[1] || h.width != out_w || h.height != out_h)) {
    for (uint32_t i = 0; i < 2; ++i) {
      h.framebuffer[i].reset();
      h.texture[i].reset();
      plume::RenderTextureDesc desc =
          plume::RenderTextureDesc::Texture2D(out_w, out_h, 1, plume::RenderFormat::R8G8B8A8_UNORM);
      desc.flags |= plume::RenderTextureFlag::RENDER_TARGET | plume::RenderTextureFlag::NO_COMPRESSION;
      h.texture[i] = s.device->createTexture(desc);
      const plume::RenderTexture *attachment = h.texture[i].get();
      h.framebuffer[i] = h.texture[i] ? s.device->createFramebuffer(plume::RenderFramebufferDesc(&attachment, 1)) : nullptr;
    }
    h.width = out_w;
    h.height = out_h;
  }
  const bool history_ready = history && h.texture[0] && h.texture[1] && h.framebuffer[0] && h.framebuffer[1];
  const uint32_t turn = g_lsfg_frame & 1u;
  const bool draw_history = history_ready && lsfg_present::DrawIntoHistoryNow();
  // The image of the swap images' format this frame is drawn into when not into a history image: a kept target of
  // the frame's turn (renut_lsfg_draw_into_slot; only where no history image could take the picture, so the handheld
  // forms and their A/B halves are as they were), else the one target of before.
  const auto ensure = [&](LsfgTarget &target) {
    if (target.texture && target.framebuffer && target.width == out_w && target.height == out_h && target.format == format)
      return true;
    target.framebuffer.reset();
    target.texture.reset();
    plume::RenderTextureDesc desc = plume::RenderTextureDesc::Texture2D(out_w, out_h, 1, format);
    desc.flags |= plume::RenderTextureFlag::RENDER_TARGET | plume::RenderTextureFlag::NO_COMPRESSION;
    target.texture = s.device->createTexture(desc);
    const plume::RenderTexture *attachment = target.texture.get();
    target.framebuffer = target.texture ? s.device->createFramebuffer(plume::RenderFramebufferDesc(&attachment, 1)) : nullptr;
    target.width = out_w;
    target.height = out_h;
    target.format = format;
    return target.texture && target.framebuffer;
  };
  const bool keep = !draw_history && !history && lsfg_present::DrawIntoSlotNow() && ensure(g_lsfg_kept[0]) &&
                    ensure(g_lsfg_kept[1]);
  if (!draw_history && !keep)
    (void)ensure(t);
  if (!Video::EnsureCommandListLocked())
    return;
  ++g_lsfg_frame;  // (a present that records nothing keeps the turn)
  static constinit gpu_profile::SiteLabel kProfileLabel{"present and overlays"};
  gpu_profile::Mark(s, kProfileLabel);
  plume::RenderCommandList *cmd = s.command_list;
  LsfgTarget &kept = g_lsfg_kept[turn];
  plume::RenderTexture *target = draw_history ? h.texture[turn].get() : keep ? kept.texture.get() : t.texture.get();
  plume::RenderFramebuffer *target_fb =
      draw_history ? h.framebuffer[turn].get() : keep ? kept.framebuffer.get() : t.framebuffer.get();
  if (draw_history || keep) {
    // The present thread may still show the real frame of two frames ago from this image: lsfg_present waits for it,
    // on the queue's own thread and before this list is submitted (in the stage's stream when the stage submits).
    // Its number there: 0 / 1 the history images, 2 / 3 the kept targets.
    const uint32_t wait_for = draw_history ? turn : 2u + turn;
    if (detail::StageSubmitPlanned(s))
      (void)banjo::renut_gpu::record::StageCall(&StageLsfgBeforeDrawCall, &wait_for, sizeof(wait_for));
    else
      lsfg_present::BeforeDraw(wait_for);
  }
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(target, plume::RenderTextureLayout::COLOR_WRITE));
  cmd->setFramebuffer(target_fb);
  const ScanOutPlan plan = PlanScanOut(s, image, out_w, out_h);
  const FrameFit &fit = plan.fit;
  const bool covers = fit.viewport.x <= 0.0f && fit.viewport.y <= 0.0f &&
                      fit.viewport.x + fit.viewport.width >= float(out_w) &&
                      fit.viewport.y + fit.viewport.height >= float(out_h);
  if (!covers)
    cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 1.0f));
  RecordPlannedScanOut(s, image, plan);
  cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(out_w), float(out_h)));
  cmd->setScissors(plume::RenderRect(0, 0, int32_t(out_w), int32_t(out_h)));
  if (s.overlay_hook)
    s.overlay_hook(cmd, target_fb, out_w, out_h);
  overlay::DrawLocked(cmd, out_w, out_h);
  cmd->setFramebuffer(nullptr);
  cmd->barriers(plume::RenderBarrierStage::COPY,
                plume::RenderTextureBarrier(target, plume::RenderTextureLayout::COPY_SOURCE));
  detail::SubmitAndAdvance(s, nullptr, nullptr);
  const uint32_t submitted = (s.frame + kFramesInFlight - 1) % kFramesInFlight;
  auto *swap = static_cast<plume::Deko3DSwapChain *>(s.swap_chain.get());
  const DkImage *dk_image = &static_cast<plume::Deko3DTexture *>(target)->image;
  lsfg_present::FrameImages images;
  if (history_ready) {
    images.history[0] = &static_cast<plume::Deko3DTexture *>(h.texture[0].get())->image;
    images.history[1] = &static_cast<plume::Deko3DTexture *>(h.texture[1].get())->image;
  }
  images.drawn = draw_history ? int(turn) : -1;
  images.kept = keep ? int(2u + turn) : -1;
  g_lsfg_handed = true;
  if (detail::SubmitWasStaged(submitted)) {
    StageLsfgArgs args{swap, dk_image, s.fences[submitted].get(), images};
    g_last_present_call = banjo::renut_gpu::record::StageCall(&StageLsfgCall, &args, sizeof(args));
    banjo::renut_gpu::record::Hand();
    g_present_staged = true;
    return;
  }
  lsfg_present::SubmitFrame(swap, *dk_image, images);
}
#endif

// Port 1546 (renut_draw_into_swap_image): the swap image taken before the pass that draws into it (EarlySwapImageLocked), until the next
// present, which is of that image whatever it shows. 'stopped': none is to be taken (the keyboard applet).
struct EarlyImage {
  bool pending = false, stopped = false;
  uint32_t index = 0;
};
EarlyImage g_early;  // guarded by VideoState::mutex
#if defined(PLUME_DEKO3D)
struct StageAcquiredArgs {
  plume::RenderSwapChain *swap_chain;
  plume::RenderCommandSemaphore *acquire;
};
void StageAcquiredCall(const void *p) {
  const auto &args = *static_cast<const StageAcquiredArgs *>(p);
  plume::Deko3DWaitAcquired(args.swap_chain, args.acquire);
}
#endif

// Records the back-buffer pass and presents. Caller holds s.mutex.
// overlay_only: no frame of the guest's, its last one again under the overlay (PresentOverlayOnly; port 1117).
void PresentLocked(VideoState &s, const PresentImage *image, uint64_t swap = 0, bool overlay_only = false) {  // port 957: swap
  rex::system::waitreg::WaitTraceSpan trace_span("present");  // port 1185 (renut_wait_trace_s)
  g_present_staged = false;
  // Logs, once, why the GPU stopped if an earlier submission faulted.
  ReportDeviceLost(s.device.get());
  if (g_keyboard_presentation_paused) {
    // Port 717: the keyboard applet has the display. The guest's work goes on; the swap chain is left alone.
    if (s.list_open)
      detail::SubmitAndAdvance(s, nullptr, nullptr);
    return;
  }
  PresentImage diag_image;
  if (image && DiagTextureImageLocked(diag_image))
    image = &diag_image;
  ApplyVsync(s);
  const bool early = std::exchange(g_early.pending, false);  // port 1546: its image is presented first; the rest at the next present
  if (!early && (s.swap_chain->needsResize() || s.resize_requested.exchange(false, std::memory_order_acq_rel)))
    RebuildSwapChain(s);
  PrepareGameGammaLocked(s);     // banjo-nx (2026-10-20, banjo_renut_game_gamma)
  ServeCaptureLocked(s, image);  // banjo-nx: test captures (banjo_renut_capture.h)
  if (s.swap_framebuffers.empty()) {
    // Minimized or failed resize: keep the frame ring moving without a present.
    if (s.list_open)
      detail::SubmitAndAdvance(s, nullptr, nullptr);
    return;
  }

#if defined(RENUT_LSFG)
  // pgr4-nx (2026-12-11, blacklight_reswitch's): with frame generation on, the picture goes into an image of its own and
  // the present thread (lsfg_present.cpp) shows the generated and the real frame; Renut acquires no swap image. Off (or
  // the game menu open): the present thread drained first, then the usual present.
  if (!early) {
    const bool has_image = image && image->texture && image->descriptor != kInvalidDescriptor;
    const bool skip = lsfg_present::SkipOverlayPresent(overlay_only);  // port 1117
    if (has_image && IsDeko3D() && !skip &&
        lsfg_present::Planned(s.swap_chain->getWidth(), s.swap_chain->getHeight(), s.swap_chain->getTextureCount())) {
      PresentGeneratedLocked(s, *image);
      return;
    }
    if (g_lsfg_handed || lsfg_present::Active()) {
      banjo::renut_gpu::record::WaitStageCall(g_last_present_call);
      g_last_present_call = 0;
      lsfg_present::Drain();
      g_lsfg_handed = false;
    }
  }
#endif
  plume::RenderCommandSemaphore *acquire = s.acquire_semaphores[s.frame].get();
  uint32_t image_index = 0;
  const bool cpu_acquire = PresentCpuAcquireOn();
  const bool timed = rex::syscount::ReportIsWritten();  // port 1696: the four times and five sums are the report's
  const auto time_now = [timed] {
    return timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  };
  const auto t0 = time_now();
  // banjo-nx (2026-11-21, item 5): the stage's last present made first (the queue is one thread's at a time; and with
  // renut_present_cpu_acquire, the window gives an image only once that one is queued).
  banjo::renut_gpu::record::WaitStageCall(g_last_present_call);
  g_last_present_call = 0;
  const auto t1 = time_now();
  // pgr4-nx (2026-12-05): and its kick submits (A/B 253: the queue is one thread's), before a queue acquire; none
  // before one on the CPU (renut_present_cpu_acquire: the render thread leaves the queue alone).
  if (!cpu_acquire)
    detail::WaitStagedKicksLocked();
  const auto t2 = cpu_acquire ? t1 : time_now();
  auto acquire_image = [&] {
    render_thread::WaitScope wait("renderer: the display's next image");
#if defined(PLUME_DEKO3D)
    if (cpu_acquire)
      return plume::Deko3DAcquireImageOnCpu(s.swap_chain.get(), acquire, &image_index);
#endif
    return s.swap_chain->acquireTexture(acquire, &image_index);
  };
  const bool acquired = early || acquire_image();
  if (early) {
    image_index = g_early.index;
    acquire = nullptr;  // (the queue waited for it: StageAcquiredCall)
  }
  if (timed) {
    g_present_waits_presents.fetch_add(1, std::memory_order_relaxed);
    if (cpu_acquire)
      g_present_waits_cpu.fetch_add(1, std::memory_order_relaxed);
    g_present_wait_last_us.fetch_add(MicrosBetween(t0, t1), std::memory_order_relaxed);
    if (!cpu_acquire)
      g_present_wait_kicks_us.fetch_add(MicrosBetween(t1, t2), std::memory_order_relaxed);
    g_present_wait_acquire_us.fetch_add(MicrosBetween(t2, time_now()), std::memory_order_relaxed);
  }
  if (!acquired) {
    RebuildSwapChain(s);
    acquire = s.acquire_semaphores[s.frame].get();
    if (s.swap_framebuffers.empty() || !acquire_image()) {
      if (s.list_open)
        detail::SubmitAndAdvance(s, nullptr, nullptr);
      return;
    }
  }

  if (!Video::EnsureCommandListLocked())
    return;
  static constinit gpu_profile::SiteLabel kProfileLabel{"present and overlays"};  // ssasr-nx: the scan-out now
  gpu_profile::Mark(s, kProfileLabel);
  plume::RenderCommandList *cmd = s.command_list;
  plume::RenderTexture *back = s.swap_chain->getTexture(image_index);
  plume::RenderFramebuffer *back_fb = s.swap_framebuffers[image_index].get();
  const uint32_t out_w = s.swap_chain->getWidth();
  const uint32_t out_h = s.swap_chain->getHeight();

  const bool scan_out = image && image->texture && image->descriptor != kInvalidDescriptor;
  // Letterbox bars (and the whole output when there is no guest image). banjo-nx (2026-10-19, GPU): not when the
  // frame covers the whole output, where the scan-out writes every pixel the clear would.
  bool covers = false;
  ScanOutPlan plan;
  bool computed = false;  // ssasr-nx (2026-12-01, ssasr_present_compute): the scan-out made by the compute engine
  bool straight = false;  // port 1546: the game's last pass drew into this very image
  if (scan_out) {
    plan = PlanScanOut(s, *image, out_w, out_h);
    const FrameFit &fit = plan.fit;
    covers = fit.viewport.x <= 0.0f && fit.viewport.y <= 0.0f && fit.viewport.x + fit.viewport.width >= float(out_w) &&
             fit.viewport.y + fit.viewport.height >= float(out_h);
  }
  PresentImage moved;
  if (banjo::renut_gpu::DrawIntoSwapImageOn() && IsDeko3D()) [[unlikely]] {  // port 1546
    if (scan_out)
      moved = *image;
    const bool plain = covers && plan.push.sampler_index == UINT32_MAX && plan.push.param0 == 1.0f &&
                       std::bit_cast<uint32_t>(plan.push.param1) <= 1u && plan.pipeline == s.present_pipeline.get() && image->unorm8 &&
                       image != &diag_image && !OverlayDrawer::HasLatest();
    straight = SwapTargetPresentLocked(scan_out ? &moved : nullptr, image_index, early, plain, !overlay_only);
    if (scan_out && !straight && moved.texture && moved.texture != image->texture) {
      image = &moved;  // copied out of the image to be drawn into
      plan = PlanScanOut(s, *image, out_w, out_h);
    }
  }
  if (scan_out) {
#if defined(PLUME_DEKO3D)
    if (covers && plan.lut && IsDeko3D())
      computed = ComputeScanOutLocked(s, *image, plan, image_index, back, out_w, out_h);
#endif
  }
  if (straight) {  // port 1546: nothing to draw; what the pass still owes the image (a held clear) goes with the barrier below
    back = image->texture;
    cmd->setFramebuffer(nullptr);
    *image->layout = plume::RenderTextureLayout::PRESENT;
  } else {
    // After a compute scan-out the overlays wait for it (deko3d's primitives barrier also completes compute jobs).
    cmd->barriers(computed ? plume::RenderBarrierStage::GRAPHICS | plume::RenderBarrierStage::COMPUTE
                           : plume::RenderBarrierStages(plume::RenderBarrierStage::GRAPHICS),
                  plume::RenderTextureBarrier(back, plume::RenderTextureLayout::COLOR_WRITE));
    cmd->setFramebuffer(back_fb);
    if (!covers)
      cmd->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 1.0f));

    if (scan_out && !computed)
      RecordPlannedScanOut(s, *image, plan);
    // ssasr-nx (2026-12-01, the present work): the overlays and what follows the frame's last list (dkQueuePresentImage's
    // work, the wait for the next frame) in a profile line of their own, apart from the scan-out above.
    static constinit gpu_profile::SiteLabel kProfileOverlayLabel{"present: overlays and after"};
    gpu_profile::Mark(s, kProfileOverlayLabel);

    cmd->setViewports(plume::RenderViewport(0.0f, 0.0f, float(out_w), float(out_h)));
    cmd->setScissors(plume::RenderRect(0, 0, int32_t(out_w), int32_t(out_h)));
    // The SDK's own menus, then reNut's overlay over them.
    if (s.overlay_hook)
      s.overlay_hook(cmd, back_fb, out_w, out_h);
    overlay::DrawLocked(cmd, out_w, out_h);

    cmd->setFramebuffer(nullptr);
  }
  cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                plume::RenderTextureBarrier(back, plume::RenderTextureLayout::PRESENT));

  plume::RenderCommandSemaphore *present_semaphore = s.present_semaphores[image_index].get();
  detail::SubmitAndAdvance(s, acquire, present_semaphore);
  const uint32_t submitted = (s.frame + kFramesInFlight - 1) % kFramesInFlight;
  if (detail::SubmitWasStaged(submitted)) {
    // banjo-nx (2026-11-21, item 5): the stage presents after its submit; the render thread goes on.
    StagePresentArgs args{s.swap_chain.get(), image_index, 0, present_semaphore, &s.resize_requested,
                          s.fences[submitted].get(), swap};
    g_last_present_call = banjo::renut_gpu::record::StageCall(&StagePresentCall, &args, sizeof(args));
    banjo::renut_gpu::record::Hand();
    g_present_staged = true;
    return;
  }
  plume::RenderCommandSemaphore *waits[] = {present_semaphore};
  bool presented;
  {
    // With vsync the present can hold until the display takes a frame.
    render_thread::WaitScope wait("renderer: present");
    if (swap)
      banjo::display_sync::HoldPresentForCadence(swap);  // port 957
    presented = s.swap_chain->present(image_index, waits, 1);
  }
  if (!presented)
    s.resize_requested.store(true, std::memory_order_release);
}

} // namespace

// Port 1546 (render/draw.h). The acquire of PresentLocked, a pass earlier. The queue's wait for the image goes into the stage's stream,
// so before every submission of what is recorded from here on; the submissions themselves are as they were.
bool EarlySwapImageLocked([[maybe_unused]] uint32_t width, [[maybe_unused]] uint32_t height, [[maybe_unused]] uint32_t &index) {
#if defined(PLUME_DEKO3D)
  auto &s = State();
  if (g_early.pending || g_early.stopped || g_keyboard_presentation_paused || !IsDeko3D() || !s.swap_chain || s.swap_framebuffers.empty() ||
      !PresentCpuAcquireOn() || s.swap_chain->getWidth() != width || s.swap_chain->getHeight() != height || s.swap_chain->needsResize() ||
      s.resize_requested.load(std::memory_order_acquire) || OverlayDrawer::HasLatest())
    return false;
#if defined(RENUT_LSFG)
  if (g_lsfg_handed || lsfg_present::Active() || lsfg_present::Planned(width, height, s.swap_chain->getTextureCount()))
    return false;
#endif
  if (!Video::EnsureCommandListLocked() || !banjo::renut_gpu::record::IsProxy(s.command_list))
    return false;
  const auto t0 = std::chrono::steady_clock::now();
  banjo::renut_gpu::record::WaitStageCall(g_last_present_call);
  g_last_present_call = 0;
  const auto t1 = std::chrono::steady_clock::now();
  plume::RenderCommandSemaphore *const acquire = s.acquire_semaphores[s.frame].get();
  {
    render_thread::WaitScope wait("renderer: the display's next image");
    if (!plume::Deko3DAcquireImageOnCpu(s.swap_chain.get(), acquire, &index))
      return false;  // (the present asks again, and makes the swap chain anew if it has to)
  }
  g_present_wait_last_us.fetch_add(MicrosBetween(t0, t1), std::memory_order_relaxed);
  g_present_wait_acquire_us.fetch_add(MicrosBetween(t1, std::chrono::steady_clock::now()), std::memory_order_relaxed);
  g_early.pending = true;
  g_early.index = index;
  const StageAcquiredArgs args{s.swap_chain.get(), acquire};
  banjo::renut_gpu::record::StageCall(&StageAcquiredCall, &args, sizeof(args));
  return true;
#else
  return false;
#endif
}

#if defined(__SWITCH__) && defined(PLUME_DEKO3D)
// Port 717: xam_ui_switch.cpp calls this around swkbdShow (true before, false after the applet closed). The guest
// thread that shows the keyboard takes the renderer's mutex: the render thread is between presents when it gets it.
extern "C" void RexSwitchKeyboardPausePresentation(bool paused) {
  static const bool on = REXCVAR_GET(renut_keyboard_pause_present);
  if (!on)
    return;
  auto &s = State();
  std::unique_lock lock(s.mutex);
  if (!s.host_ready || !IsDeko3D() || !s.swap_chain || g_keyboard_presentation_paused == paused)
    return;
  // Port 1546: a frame that has its image already is presented first (the render thread is on its way there), so that the window has all
  // its images while the applet is up.
  g_early.stopped = paused;
  for (int i = 0; paused && g_early.pending && i < 50; ++i) {
    lock.unlock();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    lock.lock();
  }
  g_keyboard_presentation_paused = paused;
  if (paused) {
    // The stage's last present queued, then the buffer dequeued ahead back to the window, while the application
    // still has the display.
    banjo::renut_gpu::record::WaitStageCall(g_last_present_call);
    g_last_present_call = 0;
#if defined(RENUT_LSFG)
    lsfg_present::Drain();  // port 1113 (2026-12-26, found on the way): LSFG's present thread has presents of its own
#endif
    plume::RenderWindow window = s.swap_chain->getWindow();
    if (window || GetNativeRenderWindow(window))
      RexSwitchPerfPresentQuiesce(window);
  }
  RGPU_INFO("[renut] Switch keyboard: presentation {} (port 717)", paused ? "paused" : "resumed");
}
#endif

// S4ep2-XBLA-nx (s4ep2_frame_capture): see ServeCaptureLocked; the render thread, State.mutex held.
void S4RequestScanOutLocked(const std::filesystem::path &file) {
  g_s4_scanout_file = file;
}

// S4ep2-XBLA-nx (s4ep2_frame_capture): the game's gamma ramp as the present has it, every entry.
[[gnu::cold]] std::string S4GammaRampText() {
  std::array<uint16_t, 3 * 1024> ramp;
  uint32_t version;
  {
    std::lock_guard lock(g_gamma.mutex);
    ramp = g_gamma.ramp;
    version = g_gamma.version;
  }
  std::string out = fmt::format("version {} (0: the game loaded none), applied {} (banjo_renut_game_gamma {}), identity {}\n"
                                "entry red green blue (of 1024, by 10-bit value)\n",
                                version, g_gamma.param != 0.0f, REXCVAR_GET(banjo_renut_game_gamma), g_gamma.identity);
  for (uint32_t i = 0; i < 1024; ++i)
    out += fmt::format("{} {} {} {}\n", i, ramp[i], ramp[1024 + i], ramp[2048 + i]);
  return out;
}

// ssasr-nx (2026-12-01, ssasr_present_compute_check; video_internal.h): the slot's frame has run: the compute scan-out's
// bytes and the pixel shader's compared.
[[gnu::cold]] void detail::CompletePresentCheckLocked(VideoState &s, uint32_t slot) {
#if defined(PLUME_DEKO3D)
  if (s.present_check_slot != int(slot))
    return;
  s.present_check_slot = -1;
  const uint32_t w = s.present_check_width, h = s.present_check_height, row = s.present_check_row;
  const auto *a = static_cast<const uint8_t *>(s.present_check_readback[0]->map());
  const auto *b = a ? static_cast<const uint8_t *>(s.present_check_readback[1]->map()) : nullptr;
  if (!a || !b) {
    if (a)
      s.present_check_readback[0]->unmap();
    RGPU_WARN("[ssasr] compute scan-out check: a readback did not map");
    return;
  }
  uint64_t differ = 0;
  int largest = 0;
  uint32_t first_x = 0, first_y = 0;
  for (uint32_t y = 0; y < h; ++y) {
    const uint8_t *ra = a + size_t(y) * row * 4, *rb = b + size_t(y) * row * 4;
    if (std::memcmp(ra, rb, size_t(w) * 4) == 0)
      continue;
    for (uint32_t x = 0; x < w * 4; ++x) {
      if (ra[x] != rb[x]) {
        if (!differ++) {
          first_x = x / 4;
          first_y = y;
        }
        largest = std::max(largest, std::abs(int(ra[x]) - int(rb[x])));
      }
    }
  }
  s.present_check_readback[1]->unmap();
  s.present_check_readback[0]->unmap();
  static uint64_t checks = 0, bad = 0;
  ++checks;
  bad += differ != 0;
  if (differ)
    RGPU_WARN("[ssasr] compute scan-out check (ssasr_present_compute_check): {} bytes of {} differ from the pixel shader's "
              "(largest {} levels, first at {},{}); {} of {} checks differed",
              differ, uint64_t(w) * h * 4, largest, first_x, first_y, bad, checks);
  else
    RGPU_INFO("[ssasr] compute scan-out check (ssasr_present_compute_check): {}x{} the same, byte for byte ({} of {} checks "
              "differed)", w, h, bad, checks);
#else
  (void)s;
  (void)slot;
#endif
}

namespace {

// A guest that has not presented for this long is stalled (loading, movie
// decode); the UI pump then presents the overlay on its own.
constexpr int64_t kGuestStallMs = 100;

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

} // namespace

// banjo-nx (2026-10-19, latency batch 3): the fences of the last guest presents' frames, as copies (the slot's fence is
// re-armed two frames later), for the display thread (renut_engine/display_sync.cpp) to test without waiting. Its own
// mutex: the render thread holds State.mutex for whole frames.
namespace {
constexpr uint32_t kPresentFences = 8;
struct PresentFence {
  uint64_t index = 0;
#if defined(PLUME_DEKO3D)
  plume::Deko3DFenceCopy fence;
#endif
};
std::mutex g_present_fence_mutex;
PresentFence g_present_fences[kPresentFences];
std::atomic<uint64_t> g_present_count{0};

// The frame just submitted's fence, as Video::Present records it (the display thread's PresentDone).
void NotePresentFence(plume::RenderCommandFence *fence) {
  std::lock_guard fence_lock(g_present_fence_mutex);
  const uint64_t index = g_present_count.load(std::memory_order_relaxed) + 1;
  PresentFence &p = g_present_fences[index % kPresentFences];
  p.index = index;
#if defined(PLUME_DEKO3D)
  p.fence = plume::Deko3DCopyFence(fence);
#else
  (void)fence;
#endif
  g_present_count.store(index, std::memory_order_release);
}

#if defined(RENUT_LSFG)
// pgr4-nx (2026-12-11, blacklight_reswitch's): on the stage's thread, after its submit of the frame
// (PresentGeneratedLocked).
void StageLsfgCall(const void *a) {
  StageLsfgArgs args;
  std::memcpy(&args, a, sizeof(args));
  lsfg_present::SubmitFrame(args.swap_chain, *args.image, args.images);
  NotePresentFence(args.fence);
}
#endif

// banjo-nx (2026-11-21, item 5): on the stage's thread, after its submit of the frame.
void StagePresentCall(const void *a) {
  StagePresentArgs args;
  std::memcpy(&args, a, sizeof(args));
  plume::RenderCommandSemaphore *waits[] = {args.wait};
  // Port 1696 (host code round, 2026-12-27): port 1316's times where a report prints them, and the hold's only where there is a hold.
  const bool timed = rex::syscount::ReportIsWritten();
  std::chrono::steady_clock::time_point t0{}, t1{};
  if (args.swap) {
    if (timed)
      t0 = std::chrono::steady_clock::now();  // port 1316
    banjo::display_sync::HoldPresentForCadence(args.swap);  // port 957
  }
  if (timed)
    t1 = std::chrono::steady_clock::now();
  {
    rex::system::waitreg::WaitTraceSpan trace_span("the command stage's present");  // port 1315
    if (!args.swap_chain->present(args.image_index, waits, 1))
      args.resize_requested->store(true, std::memory_order_release);
  }
  if (timed) {
    if (args.swap)
      NoteStagePart(g_stage_hold_us, g_stage_hold_worst_us, MicrosBetween(t0, t1));
    NoteStagePart(g_stage_queue_us, g_stage_queue_worst_us, MicrosBetween(t1, std::chrono::steady_clock::now()));
  }
  NotePresentFence(args.fence);
}
} // namespace

// pgr4-nx (2026-12-07, renut_present_cpu_acquire): video.h.
std::string Video::PresentWaitReport() {
  const uint64_t presents = g_present_waits_presents.exchange(0, std::memory_order_relaxed);
  const uint64_t cpu = g_present_waits_cpu.exchange(0, std::memory_order_relaxed);
  const uint64_t last_us = g_present_wait_last_us.exchange(0, std::memory_order_relaxed);
  const uint64_t kicks_us = g_present_wait_kicks_us.exchange(0, std::memory_order_relaxed);
  const uint64_t acquire_us = g_present_wait_acquire_us.exchange(0, std::memory_order_relaxed);
  const uint64_t outside_us = g_present_wait_outside_us.exchange(0, std::memory_order_relaxed);  // port 1821
  const uint64_t hold_us = g_stage_hold_us.exchange(0, std::memory_order_relaxed);  // port 1316
  const uint64_t hold_worst_us = g_stage_hold_worst_us.exchange(0, std::memory_order_relaxed);
  const uint64_t queue_us = g_stage_queue_us.exchange(0, std::memory_order_relaxed);
  const uint64_t queue_worst_us = g_stage_queue_worst_us.exchange(0, std::memory_order_relaxed);
  if (!presents)
    return {};
  return fmt::format("present waits (renut_present_cpu_acquire, A/B 488): {} presents ({} took the image on the CPU); "
                     "the render thread waited {:.1f} ms for the stage's last present, {:.1f} ms for the frame's kick "
                     "submits, {:.1f} ms in the acquire; the stage held presents for the cadence {:.1f} ms (the longest "
                     "{:.1f}), queued them in {:.1f} ms (the longest {:.1f})",
                     presents, cpu, double(last_us) / 1000.0, double(kicks_us) / 1000.0, double(acquire_us) / 1000.0,
                     double(hold_us) / 1000.0, double(hold_worst_us) / 1000.0, double(queue_us) / 1000.0,
                     double(queue_worst_us) / 1000.0) +
         (outside_us ? fmt::format("; the Swap waited {:.1f} ms for the display before its present (renut_direct_wait_outside, A/B 1240)",
                                   double(outside_us) / 1000.0)
                     : std::string());
}

// Port 1821: video.h. The two waits that PresentLocked makes before it has an image, in its order: the stage's last present made, then the
// window's next buffer there (banjo_async_present's helper asks for it as soon as that present is queued). Where the present would not take
// an image the usual way, or nobody dequeues ahead, nothing is waited for here.
void Video::WaitForDisplay() {
#if defined(__SWITCH__) && defined(PLUME_DEKO3D)
  auto &s = State();
  if (s.shutting_down.load(std::memory_order_acquire) || !PresentCpuAcquireOn())
    return;
  uint64_t call;
  {
    std::lock_guard lock(s.mutex);
    if (!s.host_ready || !s.swap_chain || s.swap_framebuffers.empty() || g_keyboard_presentation_paused || g_early.pending ||
        s.resize_requested.load(std::memory_order_acquire) || s.swap_chain->needsResize())
      return;
#if defined(RENUT_LSFG)
    if (g_lsfg_handed || lsfg_present::Active())  // (its present thread has the window)
      return;
#endif
    call = g_last_present_call;
  }
  const auto t0 = std::chrono::steady_clock::now();
  rex::system::waitreg::WaitTraceSpan trace_span("the display's next image, before the present");
  const renut::WakeBoost boost;  // port 2045
  banjo::renut_gpu::record::WaitHandedStageCall(call);
  RexSwitchPerfPresentAhead();
  g_present_wait_outside_us.fetch_add(MicrosBetween(t0, std::chrono::steady_clock::now()), std::memory_order_relaxed);
#endif
}

uint64_t Video::PresentCount() {
  return g_present_count.load(std::memory_order_acquire);
}

int Video::PresentDone(uint64_t index) {
#if defined(PLUME_DEKO3D)
  if (!index || index > g_present_count.load(std::memory_order_acquire))
    return -1;
  plume::Deko3DFenceCopy fence;
  {
    // Copied out: the test (an ioctl) runs without the mutex the render thread takes at every present.
    std::lock_guard lock(g_present_fence_mutex);
    const PresentFence &p = g_present_fences[index % kPresentFences];
    if (p.index != index)
      return 1;  // older than the ring: long finished (two frames in flight)
    fence = p.fence;
  }
  return plume::Deko3DFenceCopyDone(fence) ? 1 : 0;
#else
  (void)index;
  return -1;
#endif
}

static void ExpandGameGamma(const uint8_t *ramp, bool piecewise);
void Video::NoteGameGamma(const uint8_t *ramp, bool piecewise) {
  if (!ramp || !REXCVAR_GET(banjo_renut_game_gamma))
    return;
  // ssasr-nx (2026-11-26, batch 4 #23, ssasr_renut_host50): the ramp's guest words (3 x 256 halves, 1.5 KB) against
  // the ones last expanded: the same words and form give the same 3 x 1024 values, which the expansion below and its
  // compare under the lock made again at every Swap (0.03 ms a frame of the game thread). The game thread alone calls it.
  static uint8_t last_raw[3 * 256 * 2];
  static bool last_piecewise = false, last_valid = false;
  if (::ssasr::host50::On(23)) {
    if (last_valid && last_piecewise == piecewise && std::memcmp(last_raw, ramp, sizeof(last_raw)) == 0)
      return;
    std::memcpy(last_raw, ramp, sizeof(last_raw));
    last_piecewise = piecewise;
    last_valid = true;
  }
  ExpandGameGamma(ramp, piecewise);
}

// Port 1445: a new ramp's part of NoteGameGamma (its 6 KB of stack and its loops), apart from the compare at every Swap.
[[gnu::cold, gnu::noinline]] static void ExpandGameGamma(const uint8_t *ramp, bool piecewise) {
  const auto word = [ramp](uint32_t i) { return (uint32_t(ramp[i * 2]) << 8 | ramp[i * 2 + 1]) >> 6 & 0x3FF; };
  std::array<uint16_t, 3 * 1024> r;
  for (uint32_t c = 0; c < 3; ++c) {
    for (uint32_t i = 0; i < 1024; ++i) {
      // halo3-nx (2026-11-03): D3DDevice_SetPWLGamma's form is 128 { base, delta } segments of a channel (Halo 3's):
      // base + delta * the value's low 3 bits / 8. D3DDevice_SetGammaRamp's is 256 entries, by the 8-bit value.
      r[c * 1024 + i] = piecewise ? uint16_t(std::min(word(c * 256 + (i >> 3) * 2) + word(c * 256 + (i >> 3) * 2 + 1) * (i & 7) / 8, 1023u))
                                  : uint16_t(word(c * 256 + (i * 255 + 511) / 1023));
    }
  }
  std::lock_guard lock(g_gamma.mutex);
  if (r != g_gamma.ramp || !g_gamma.version) {
    g_gamma.ramp = r;
    ++g_gamma.version;
  }
}

void Video::Present(const PresentImage *image, uint64_t swap) {
  auto &s = State();
  if (s.shutting_down.load(std::memory_order_acquire))
    return;
  std::lock_guard lock(s.mutex);
  if (!s.host_ready || s.shutting_down.load(std::memory_order_acquire))
    return;
  PresentLocked(s, image, swap);
  s.last_guest_present_ms.store(NowMs(), std::memory_order_release);
  detail::LatencyTrimLocked(s);  // banjo-nx (2026-10-20, input latency, banjo_deko3d_latency_trim)
  // The frame just submitted: the slot before the one SubmitAndAdvance moved to. (The stage's present records it
  // after its submit: banjo-nx 2026-11-21, item 5.)
  if (!g_present_staged && !g_keyboard_presentation_paused)  // port 717: no present, no present fence
    NotePresentFence(s.fences[(s.frame + kFramesInFlight - 1) % kFramesInFlight].get());
}

void Video::PresentOverlayOnly() {
  auto &s = State();
  if (s.shutting_down.load(std::memory_order_acquire))
    return;
  const int64_t now = NowMs();
  if (s.guest_ready &&
      now - s.last_guest_present_ms.load(std::memory_order_acquire) < kGuestStallMs)
    return;
  // The render thread holds the mutex while it waits on the UI thread for the
  // overlay, so never block on it here.
  std::unique_lock lock(s.mutex, std::try_to_lock);
  if (!lock.owns_lock() || !s.host_ready || s.shutting_down.load(std::memory_order_acquire) ||
      g_keyboard_presentation_paused)  // port 717
    return;
  const banjo::renut_gpu::record::WithoutTurnScope records;
  // banjo-nx (2026-10-19, the colour flash): while the guest stalls (loading) with nothing of the overlay to show,
  // nothing is presented: the display keeps the last frame, as the console's does. The re-present of the last front
  // buffer showed whatever that texture held by then, and the game may free or remake it while it loads: on deko3d a
  // new image's memory is not cleared (Vulkan's came zeroed), a full-screen frame of other data. With the overlay up
  // the last frame is presented under it, but only from a texture a resolve wrote (else the overlay on black).
  // banjo_renut_stall_present = true: as before.
  if (s.guest_ready && !banjo::renut_gpu::StallPresentOn() && !OverlayDrawer::HasLatest())
    return;
  PresentImage image =
      s.guest_ready && s.last_front_buffer ? FrontBufferImageLocked(s.last_front_buffer) : PresentImage{};
  if (image.texture && !banjo::renut_gpu::StallPresentOn() && !FrontBufferWrittenLocked(s.last_front_buffer))
    image = PresentImage{};
  PresentLocked(s, image.texture ? &image : nullptr, 0, true);
}

[[gnu::cold]] bool CaptureFrame(rex::ui::RawImage &out, int timeout_ms) {
  FrameCapture &c = g_capture;
  std::unique_lock lock(c.mutex);
  const uint64_t ticket = c.requested.fetch_add(1, std::memory_order_acq_rel) + 1;
  if (!c.cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return c.served >= ticket; }) || !c.ok)
    return false;
  out = c.image;
  return true;
}

} // namespace renut::gpu

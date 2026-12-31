// banjo-nx (2026-10-19, latency batch 3): see display_sync.h. After futari-nx's futari_vblank_display_sync and
// futari_vblank_phase_auto (the user's own port, docs/futari-notes.md "Input lag"), for a game paced by the frame
// limiter rather than by its vertical blank, whose frames take more than one refresh from release to image.
#include "renut_engine/frame_cap_grid.h"  // port 741
#include "renut_engine/frame_schedule.h"  // port 1121
#include "renut_engine/pacing_margin.h"  // port 1311
#include "renut_engine/display_sync.h"
#include "renut_engine/present_cadence_rule.h"  // port 957

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/frame_latency.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/sys_counters.h>  // port 1696: ReportIsWritten

#include "me/me_platform_compat.h"  // RexSwitchPinCurrentThreadToCore and the priority helper
#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"  // StartLongLivedThread
#include "renut_engine/perf/frame_stats.h"  // port 53: WaitForFrameStart's wait is a game-thread wait

#if REX_PLATFORM_SWITCH
#include <switch.h>  // viGetDisplayVsyncEvent
#endif

// Port 258 (sasrt-nx's sync note, 2026-11-22): the FPS overlay's "Shown" counter (port 196) through a function, so a port
// without the base's overlay (renut_engine/Fps.h, hooks.h) builds this file unchanged: renut_engine/FPS.cpp has the real
// one, and this weak empty one stands in where it is missing.
void RenutCountShownFrame();
__attribute__((weak)) void RenutCountShownFrame() {}

REXCVAR_DEFINE_BOOL(banjo_display_sync, false, "Banjo/Enhancements",
                    "OFF by default (2026-10-19): in Ryujinx every run with the thread active stalled or hung (runs 65, "
                    "67, 68), the runs without it did not; to be tried on the console with configs/"
                    "banjo_display_sync_on.toml. Latency batch 3 (2026-10-19, the Switch): a thread follows the display's refresh (its vsync "
                    "event); the frame limiter (frame_cap) releases each frame at a refresh plus a phase instead of on "
                    "its own timer, whose phase to the display slid (an image finished just after a refresh waited "
                    "almost a whole refresh more; now and then one was shown three refreshes and the next one). A frame "
                    "that ends late is released at once, as before. The [display] line every 10 s gives present -> "
                    "display and input -> display (renut_engine/display_sync.cpp)");
REXCVAR_DEFINE_BOOL(banjo_display_phase_auto, true, "Banjo/Enhancements",
                    "banjo_display_sync: the phase found by measurement: as late after the refresh as the frames' "
                    "images still reach the display at the refresh they reached before (0.25 ms later every 90 frames "
                    "in time, 2 ms earlier at one that is not, and no later than that for a minute)");
REXCVAR_DEFINE_INT32(banjo_display_phase_max_us, 12000, "Banjo/Enhancements",
                     "banjo_display_phase_auto: the latest it puts the release after the refresh (microseconds)")
    .range(0, 16000);
REXCVAR_DEFINE_INT32(banjo_display_phase_us, 0, "Banjo/Enhancements",
                     "banjo_display_sync with banjo_display_phase_auto off: the release this long after the refresh "
                     "(microseconds)")
    .range(0, 16000);
// Port 954 (hydro-thunder-nx 92606f50, 2026-12-15): counting only (the [display] line gains one count of four numbers).
REXCVAR_DEFINE_BOOL(banjo_display_sync_image_gaps, true, "Banjo/Enhancements",
                    "banjo_display_sync's [display] line also counts the refreshes between two images the display took: 1, 2, 3 "
                    "and 4 or more (a 30 fps game on 60 Hz: all 2). false: not counted, not shown")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// sa2-nx (2026-10-28, sa2_renut_queue_drain; ketsui-nx's, passed on by futari-nx): display_sync.h. pacman-nx: on by
// default, the user's call (2026-11-03).
REXCVAR_DEFINE_BOOL(pacman_renut_queue_drain, true, "PacMan/Renderer",
                    "With pacman_renut_double_buffer (two swapchain images): when every new image misses its refresh for "
                    "a second (the display queue stuck one image deep: each image waits for the one the display gives "
                    "back at that same refresh), the game's next frame is released one refresh later, once; the queue "
                    "empties and every image after it is shown a refresh sooner (about 17 ms less input lag). Again at "
                    "the earliest 5 s later, doubled up to 5 minutes while the queue keeps filling again soon after "
                    "with few images in time. "
                    "Also keeps late input from pushing the frames back into it (1 ms more margin a late image)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DECLARE(bool, pacman_renut_double_buffer);  // gpu/backend/video.cpp
// pacman-nx (2026-11-03): futari-nx's futari_vblank_display_sync and
// futari_vblank_phase_auto (futari_renut_vblank.cpp, docs/futari-notes.md "Input lag"). See display_sync.h.
// renut-ultimate (2026-11-12, port 97; the user's call): off by default. It fixed pacman-nx's input lag at its full
// frame rate, but in blur-nx, a game under the refresh rate (18-21 fps), it cost 15-18 % of the frame rate with no
// latency gain (each frame waits for a refresh it has just missed). A game that wants it sets it true in its own toml
// (with banjo_display_sync, which it needs). docs/off-by-default.md.
REXCVAR_DEFINE_BOOL(pacman_vblank_display_sync, false, "PacMan/Renderer",
                    "OFF BY DEFAULT in the base (slower in a game under the refresh rate: blur-nx at 18-21 fps lost 15-18 % "
                    "of its frame rate with no latency gain; pacman-nx turns it on). "
                    "The display's refresh starts the game's frames, as the 360's vertical blank paces a game: the game "
                    "waits at its Swap until the refresh plus the phase (banjo_display_phase_auto). Off: the game runs "
                    "until the render thread holds it back, with frames queued behind each other (about 3 refreshes of "
                    "input lag in the first console run). Needs banjo_display_sync; a numeric frame_cap uses the limiter")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if REX_PLATFORM_SWITCH
// banjo-nx (2026-10-20): libnx's default window (default_window.o: __nx_win_init, __nx_win_exit, nwindowGetDefault)
// done here, the same calls in the same order (from its disassembly), so its display gives the refresh thread below
// its vsync event. A second viOpenDefaultDisplay in the process failed on the console (package 36i's logs: "cannot
// open the display"), the display being libnx's already. Defining all three keeps default_window.o out of the link;
// libnx's init.o calls the two through its weak references as before.
namespace {
ViDisplay g_win_display;
ViLayer g_win_layer;
NWindow g_win;
std::atomic<bool> g_win_ready{false};
}  // namespace

extern "C" {
NWindow *nwindowGetDefault(void) { return &g_win; }

void __nx_win_init(void) {
  Result rc = viInitialize(ViServiceType_Default);
  if (R_SUCCEEDED(rc)) {
    rc = viOpenDisplay("Default", &g_win_display);
    if (R_SUCCEEDED(rc)) {
      rc = viCreateLayer(&g_win_display, &g_win_layer);
      if (R_SUCCEEDED(rc)) {
        rc = viSetLayerScalingMode(&g_win_layer, ViScalingMode_FitToLayer);
        if (R_SUCCEEDED(rc))
          rc = nwindowCreateFromLayer(&g_win, &g_win_layer);
        if (R_SUCCEEDED(rc)) {
          nwindowSetDimensions(&g_win, 1280, 720);
          g_win_ready.store(true, std::memory_order_release);
          return;
        }
        viCloseLayer(&g_win_layer);
      }
      viCloseDisplay(&g_win_display);
    }
    viExit();
  }
  diagAbortWithResult(0x2559);  // MAKERESULT(Module_Libnx, LibnxError_BadGfxInit), as libnx
}

void __nx_win_exit(void) {
  g_win_ready.store(false, std::memory_order_release);
  nwindowClose(&g_win);
  viCloseLayer(&g_win_layer);
  viCloseDisplay(&g_win_display);
  viExit();
}
}  // extern "C"
#endif

int BlurFrameCapNow();  // katamari_keys.cpp: the frame cap now (0: off)

namespace banjo::display_sync {
namespace {
// Port 172 (from fnxf_xiii, its notes of 2026-10-27 and 10-29; banjo_vblank_from_display): the display's refreshes, for
// the SDK's guest vblank worker (sdk/src/graphics/graphics_system.cpp, rex::graphics::g_display_refresh_wait).
std::atomic<uint64_t> g_refresh_count{0};
// Port 1698 (host code round, 2026-12-27): who waits in WaitRefresh now. With nobody (the guest's vblank follows its own timer) a refresh is a
// count: no lock, no notify. Both sides write their own and then read the other's (sequentially consistent): one of the two sees the other.
std::atomic<uint32_t> g_refresh_waiters{0};
std::mutex g_refresh_mutex;
std::condition_variable g_refresh_cv;

uint64_t NowNs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

constexpr int kVsyncThreadPriority = 0x2C;  // the render thread's: it wakes at each refresh and does little
constexpr int kVsyncThreadCore = 2;         // the background core (the game and render threads run on 0 and 1)
constexpr uint64_t kGridStaleNs = 100'000'000ull;  // no refresh for 100 ms: the limiter's own timer
constexpr uint32_t kGoodFrames = 90;               // 3 s at 30 fps in time: the phase 0.25 ms later
constexpr uint64_t kPhaseStepNs = 250'000ull;
constexpr uint64_t kPhaseBackNs = 2'000'000ull;
constexpr uint64_t kHoldNs = 60'000'000'000ull;    // after a miss, no later than the phase it left, for a minute
constexpr uint32_t kFloorFrames = 32;              // the refresh count a frame takes: the least of the last 32

std::atomic<bool> g_running{false};
std::atomic<uint64_t> g_last_vsync{0};  // the latest refresh (steady_clock ns)
std::atomic<uint64_t> g_period{0};      // the refresh period (ns), averaged
std::atomic<uint64_t> g_phase{0};       // the release after the refresh (ns)

// The limiter's releases, by the Swap of the frame each released.
struct Release {
  uint64_t swap = 0;
  uint64_t at = 0;
  uint64_t anchor = 0;  // the refresh the release is a phase after (0: not anchored, a late frame)
};
constexpr uint32_t kReleases = 64;
Release g_releases[kReleases];

// Presented frames not yet seen on the display (the display thread's, but NotePresented adds).
struct Shown {
  uint64_t swap = 0;
  uint64_t present_index = 0;
  uint64_t present_ns = 0;
  uint64_t input_ns = 0;
  uint64_t anchor = 0;
};
constexpr uint32_t kShown = 8;
std::mutex g_mutex;  // g_shown*, g_releases, the sums: a few times a frame
Shown g_shown[kShown];
uint32_t g_shown_head = 0, g_shown_count = 0;

struct Sum {
  uint64_t n = 0;
  double total = 0, max = 0;
  void Add(double ms) {
    ++n;
    total += ms;
    max = std::max(max, ms);
  }
  double Mean() const { return n ? total / double(n) : 0.0; }
};
Sum g_present_display, g_input_display, g_release_display;
uint64_t g_refreshes = 0, g_superseded = 0, g_misses = 0, g_misses_total = 0, g_phase_ups = 0;
uint64_t g_refreshes_with_image = 0;
// Port 954 (hydro-thunder-nx 92606f50, 2026-12-15): the refreshes between two images the display took, counted 1, 2, 3 and 4 or more
// (banjo_display_sync_image_gaps). The previous image's refresh stays across a report, so a long gap that spans two reports is counted once.
uint64_t g_previous_image_refresh = 0;
uint64_t g_image_gaps[4] = {};
// Port 1121 (Street12-NX, 2026-12-24; GPL-3.0): the repeated images with the display taking them in order (the counts above take
// the newest one ready), under the same key.
InOrderCount g_in_order;
// Port 1311 (PES18-NX, JohnJames29, 2026-12-27): see pacing_margin.h.
REXCVAR_DEFINE_DOUBLE(display_sync_margin_ms, 0.0, "Banjo/Enhancements",
                      "OFF (0): it changes the pacing and the input lag (up to a refresh). With banjo_display_sync and a cap of one "
                      "refresh (60 fps at 60 Hz): the frames' releases are moved 0.1 ms a frame until the images are presented this many "
                      "milliseconds before the refresh that shows them, whatever place a late frame left them at. For a game that runs at "
                      "its 60 with many \"images never shown\" in the [display] line. PES18-NX measured 8 (12 no better); the time is from "
                      "the present, not from the GPU's end: a game whose GPU ends long after it needs more. In-run A/B 1017")
    .range(0.0, 16.0)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
double MarginMs() {
  static const double ms = REXCVAR_GET(display_sync_margin_ms);
  return ms;
}
PacingMargin g_margin;                 // the display thread's, under g_mutex
std::atomic<int64_t> g_margin_step{0};  // what the next releases are later (ns)
// Diagnostics (2026-10-19, emulator runs 65 and 67 stalled with the display's refresh followed): the slowest fence test
// and the longest release wait asked for since the last report.
std::atomic<uint64_t> g_fence_test_max_ns{0}, g_release_wait_max_ns{0}, g_release_clamped{0};

// The phase (the display thread's).
uint32_t g_floor[kFloorFrames];
uint32_t g_floor_next = 0, g_floor_count = 0;
uint32_t g_good = 0;
uint64_t g_ceiling = 0, g_hold_until = 0;

double Ms(uint64_t from, uint64_t to) { return to > from ? double(to - from) / 1e6 : 0.0; }

// sa2-nx (2026-10-28, sa2_renut_queue_drain): the hold the next release takes (TakeHold), the late input's margin, and
// the display thread's count of new images in a row not finished at their refresh, the last drain and the least time
// to the next one; the report's late images and the drains so far.
std::atomic<bool> g_hold{false};
std::atomic<uint32_t> g_guard_us{0};
constexpr uint32_t kDrainAfter = 60;  // a second of new images all late
constexpr uint64_t kDrainGapNs = 5'000'000'000ull, kDrainGapMaxNs = 300'000'000'000ull;
// pacman-nx (2026-11-03): this many images in time since the last drain: it worked, and what filled the queue again was
// something else (a load's slow frame). The third console run: 4 drains in the loads had the gap at about 40 s when play began.
constexpr uint32_t kDrainWorkedImages = 30;
uint32_t g_in_time_since_drain = 0;
constexpr uint32_t kGuardStepUs = 1000, kGuardBackUs = 250, kGuardGood = 180, kGuardMaxUs = 8000;
uint64_t g_presented_at_vsync = 0;
uint32_t g_late_run = 0, g_guard_good = 0;
uint64_t g_last_drain = 0, g_drain_gap = kDrainGapNs;
uint64_t g_late_images = 0, g_drains = 0;

// At a refresh, the newest image: 1 finished, 0 not (shown a refresh late), -1 no new image since the last refresh or
// not known. Double buffering only (with three images a late image does not hold the next one back).
void QueueDrainAtRefresh(int ready, uint64_t now) {
  if (ready < 0)  // (port 1698: asked first, it needs no guarded static)
    return;
  static const bool on = QueueDrainOn();
  if (!on)
    return;
  if (ready == 0) {
    ++g_late_images;
    g_guard_good = 0;
    g_guard_us.store(std::min(g_guard_us.load(std::memory_order_relaxed) + kGuardStepUs, kGuardMaxUs),
                     std::memory_order_relaxed);
    // A second of new images all late is the queue one image deep (one late image fills it, and with two images
    // nothing empties it while the game keeps up): the next release a refresh later. A queue that fills again within
    // twice the gap is real lateness, which a drain does not help: the gap doubles; else it starts again at 5 s. So
    // does a drain that worked (kDrainWorkedImages).
    const bool worked = g_in_time_since_drain >= kDrainWorkedImages;
    if (++g_late_run >= kDrainAfter && (!g_last_drain || now - g_last_drain >= (worked ? kDrainGapNs : g_drain_gap))) {
      g_drain_gap = !worked && g_last_drain && now - g_last_drain < 2 * g_drain_gap
                        ? std::min(g_drain_gap * 2, kDrainGapMaxNs)
                        : kDrainGapNs;
      g_last_drain = now;
      g_in_time_since_drain = 0;
      g_hold.store(true, std::memory_order_release);
      ++g_drains;
      g_late_run = 0;
    }
    return;
  }
  g_late_run = 0;
  ++g_in_time_since_drain;
  if (++g_guard_good >= kGuardGood) {
    g_guard_good = 0;
    const uint32_t guard = g_guard_us.load(std::memory_order_relaxed);
    g_guard_us.store(guard > kGuardBackUs ? guard - kGuardBackUs : 0, std::memory_order_relaxed);
  }
}

// pacman-nx (2026-11-03, pacman_vblank_display_sync, futari-nx's): the ticks that start the game's frames, and those
// not given (a queue drain). g_pacing: the game is waiting for them (the first WaitForFrameStart).
std::atomic<bool> g_pacing{false};
std::mutex g_tick_mutex;
std::condition_variable g_tick_cv;
std::atomic<uint64_t> g_ticks{0}, g_ticks_skipped{0};
uint64_t g_ticks_reported = 0;
constexpr uint32_t kPacingGoodImages = 180;           // 3 s of images in time: the phase 0.25 ms later
constexpr uint64_t kPacingHoldNs = 300'000'000'000ull;  // after a miss, no later than the phase it left, for 5 minutes

// futari_vblank_phase_auto: the frame start as late after the refresh as the newest image is still finished for the next
// one. An image not finished at its refresh is shown one later: back 2 ms and hold there; else later, slowly.
void PacingPhaseAtRefresh(int ready, uint64_t now) {
  if (!REXCVAR_GET(banjo_display_phase_auto))
    return;
  const uint64_t max = uint64_t(REXCVAR_GET(banjo_display_phase_max_us)) * 1000;
  std::lock_guard lock(g_mutex);
  if (g_hold_until && now > g_hold_until)
    g_hold_until = 0;
  if (!g_hold_until)
    g_ceiling = max;
  const uint64_t phase = g_phase.load(std::memory_order_relaxed);
  if (ready == 0) {
    ++g_misses;
    ++g_misses_total;
    const uint64_t back = phase > kPhaseBackNs ? phase - kPhaseBackNs : 0;
    g_phase.store(back, std::memory_order_relaxed);
    g_ceiling = back;
    g_hold_until = now + kPacingHoldNs;
    g_good = 0;
  } else if (ready == 1 && ++g_good >= kPacingGoodImages) {
    g_good = 0;
    const uint64_t up = std::min(phase + kPhaseStepNs, g_ceiling);
    if (up > phase) {
      g_phase.store(up, std::memory_order_relaxed);
      ++g_phase_ups;
    }
  }
}

// A displayed frame's refresh count from its anchor: the phase's measurement. Requires g_mutex.
void PhaseFrame(uint32_t refreshes, uint64_t now) {
  if (!REXCVAR_GET(banjo_display_phase_auto))
    return;
  const uint64_t max = uint64_t(REXCVAR_GET(banjo_display_phase_max_us)) * 1000;
  if (g_hold_until && now > g_hold_until) {
    g_hold_until = 0;
    g_ceiling = max;
  }
  if (!g_hold_until)
    g_ceiling = max;
  uint32_t floor = refreshes;
  for (uint32_t i = 0; i < g_floor_count; ++i)
    floor = std::min(floor, g_floor[i]);
  g_floor[g_floor_next] = refreshes;
  g_floor_next = (g_floor_next + 1) % kFloorFrames;
  g_floor_count = std::min(g_floor_count + 1, kFloorFrames);
  const uint64_t phase = g_phase.load(std::memory_order_relaxed);
  if (refreshes > floor && g_floor_count > 1) {
    // Its image reached the display a refresh later than the frames before: back off, and stay there a while. The
    // frames from here make the floor again (a scene that needs a refresh more settles at it).
    ++g_misses;
    ++g_misses_total;
    const uint64_t back = phase > kPhaseBackNs ? phase - kPhaseBackNs : 0;
    g_phase.store(back, std::memory_order_relaxed);
    g_ceiling = back;
    g_hold_until = now + kHoldNs;
    g_good = 0;
    g_floor_count = 0;
    g_floor_next = 0;
    return;
  }
  if (++g_good >= kGoodFrames) {
    g_good = 0;
    const uint64_t up = std::min(phase + kPhaseStepNs, g_ceiling);
    if (up > phase) {
      g_phase.store(up, std::memory_order_relaxed);
      ++g_phase_ups;
    }
  }
}

// At a refresh: the newest presented frame whose GPU work is done is the one the display shows from it; older ones
// not shown yet never are. The fences are tested without g_mutex (NotePresented takes it on the render thread at every
// present): the frames are copied out first and found again by their present index.
// Port 1698 (host code round, 2026-12-27): the frames end in order on one queue, so the newest that is done is looked for from the newest back:
// one test where every frame had its own; 'newest_ready' is what Run was told about 'presented' at this very refresh, not asked again. With no
// frame waiting (a game at 30 at every second refresh) one lock and out. The tests are timed for the report's line only.
void AtRefresh(uint64_t now, uint64_t period, uint64_t presented, int newest_ready) {
  uint64_t indices[kShown];
  uint32_t count = 0;
  {
    std::lock_guard lock(g_mutex);
    ++g_refreshes;
    if (!g_shown_count) {
      g_in_order.Refresh(0);  // port 1121
      return;
    }
    for (uint32_t k = 0; k < g_shown_count; ++k)
      indices[count++] = g_shown[(g_shown_head + k) % kShown].present_index;
  }
  uint64_t done_index = 0;
  for (uint32_t k = count; k-- > 0;) {
    int done = newest_ready;
    if (done < 0 || indices[k] != presented) {
      const bool timed = rex::syscount::ReportIsWritten();
      const uint64_t t0 = timed ? NowNs() : 0;
      done = renut::gpu::Video::PresentDone(indices[k]);
      if (timed) {
        const uint64_t took = NowNs() - t0;
        if (took > g_fence_test_max_ns.load(std::memory_order_relaxed))
          g_fence_test_max_ns.store(took, std::memory_order_relaxed);
      }
    }
    // -1 (unknown): too old to matter, or no fences (not the deko3d back end): taken as done.
    if (done != 0) {
      done_index = indices[k];
      break;
    }
  }
  std::lock_guard lock(g_mutex);
  if (!done_index) {
    g_in_order.Refresh(0);  // port 1121
    return;
  }
  int newest = -1;
  for (uint32_t k = 0; k < g_shown_count; ++k) {
    if (g_shown[(g_shown_head + k) % kShown].present_index == done_index) {
      newest = int(k);
      break;
    }
  }
  g_in_order.Refresh(uint64_t(newest + 1));  // port 1121
  if (newest < 0)
    return;  // dropped meanwhile (eight presents without a refresh)
  ++g_refreshes_with_image;
  static const bool gaps_on = REXCVAR_GET(banjo_display_sync_image_gaps);  // port 954
  if (gaps_on) {
    const uint64_t refresh = g_refresh_count.load(std::memory_order_relaxed);
    if (g_previous_image_refresh && refresh > g_previous_image_refresh)
      ++g_image_gaps[std::min<uint64_t>(refresh - g_previous_image_refresh, 4) - 1];
    g_previous_image_refresh = refresh;
  }
  // renut-ultimate (2026-11-20, port 196): S4ep1-nx's of 2026-11-15 (github.com/FurryLilManChild/S4ep1-nx, GPL-3.0).
  // The FPS counter counts what the player sees: refreshes that showed a new image. The overlay's only other counter
  // ("Tick", renut_engine/FPS.cpp) is N&B's appMainTickPreDraw hook, built for no other game, so it showed nothing.
  RenutCountShownFrame();  // port 258
  g_superseded += uint64_t(newest);
  const Shown s = g_shown[(g_shown_head + uint32_t(newest)) % kShown];
  g_shown_head = (g_shown_head + uint32_t(newest) + 1) % kShown;
  g_shown_count -= uint32_t(newest) + 1;
  g_present_display.Add(Ms(s.present_ns, now));
  if (MarginMs() > 0 && period)  // port 1311
    g_margin_step.store(g_margin.AtRefresh(Ms(s.present_ns, now), double(period) / 1e6, MarginMs()), std::memory_order_relaxed);
  if (s.input_ns)
    g_input_display.Add(Ms(s.input_ns, now));
  if (s.anchor && period) {
    g_release_display.Add(Ms(s.anchor, now));
    const double refreshes = double(now - s.anchor) / double(period);
    PhaseFrame(uint32_t(std::lround(refreshes)), now);
  }
}

#if REX_PLATFORM_SWITCH
// Port 1447 (host code round, 2026-12-27): the display thread's start, out of its loop's way (4 of Run's 6 KB). 'own' is the display
// the event may belong to: it lives as long as the thread, as before.
// Port 1566 (memory round 3, 2026-12-27): not gnu::cold: Run always calls it, and GCC then takes that loop for cold as well
// (compiled for size, in .text.unlikely; tools/cold_callers.py).
[[gnu::noinline]] bool OpenVsync(ViDisplay &own, Event &vsync) {
  const bool priority_ok = RexSwitchSetCurrentThreadPriorityOk(kVsyncThreadPriority);
  const bool core_ok = RexSwitchPinCurrentThreadToCore(kVsyncThreadCore);
  // 2026-10-20: the default window's display (opened by __nx_win_init above); a display of its own only without it.
  ViDisplay *display = g_win_ready.load(std::memory_order_acquire) ? &g_win_display : nullptr;
  if (!display) {
    const Result rc = viOpenDefaultDisplay(&own);
    if (R_FAILED(rc)) {
      REXLOG_WARN("[display] cannot open the display (0x{:X}): the frame limiter keeps its own timer "
                  "(banjo_display_sync)", rc);
      return false;
    }
    display = &own;
  }
  if (const Result rc = viGetDisplayVsyncEvent(display, &vsync); R_FAILED(rc)) {
    REXLOG_WARN("[display] no vsync event from the display (0x{:X}): the frame limiter keeps its own timer "
                "(banjo_display_sync)", rc);
    if (display == &own)
      viCloseDisplay(&own);
    return false;
  }
  g_phase.store(REXCVAR_GET(banjo_display_phase_auto) ? 0 : uint64_t(REXCVAR_GET(banjo_display_phase_us)) * 1000,
                std::memory_order_relaxed);
  REXLOG_INFO("[display] the frame limiter follows the display's refresh (banjo_display_sync), the phase {} "
              "(thread at priority 0x{:X}{}, core {}{})",
              REXCVAR_GET(banjo_display_phase_auto)
                  ? fmt::format("found by measurement, at most {} us (banjo_display_phase_auto)",
                                REXCVAR_GET(banjo_display_phase_max_us))
                  : fmt::format("{} us (banjo_display_phase_us)", REXCVAR_GET(banjo_display_phase_us)),
              kVsyncThreadPriority, priority_ok ? "" : " NOT accepted", kVsyncThreadCore, core_ok ? "" : " NOT accepted");
  return true;
}
#endif

void Run() {
#if REX_PLATFORM_SWITCH
  ViDisplay own{};
  Event vsync{};
  if (!OpenVsync(own, vsync))
    return;
  g_running.store(true, std::memory_order_release);
  uint64_t last = 0;
  double period = 1e9 / 60.0;
  for (;;) {
    // 100 ms: should the display stop refreshing (sleep mode), the grid goes stale and the limiter uses its timer.
    if (R_FAILED(eventWait(&vsync, 100'000'000ull)))
      continue;
    eventClear(&vsync);
    const uint64_t now = NowNs();
    if (last) {
      const uint64_t gap = now - last;
      if (gap < 8'000'000ull)
        continue;  // a guard: an event that did not clear
      // One refresh apart (not two after a missed wake): the period, averaged over about a second.
      const double refreshes = std::max(1.0, std::round(double(gap) / period));
      if (refreshes <= 4.0)
        period += (double(gap) / refreshes - period) / 64.0;
    }
    last = now;
    g_period.store(uint64_t(period), std::memory_order_relaxed);
    g_last_vsync.store(now, std::memory_order_release);
    g_refresh_count.fetch_add(1, std::memory_order_seq_cst);  // port 172: a refresh for the vblank worker
    if (g_refresh_waiters.load(std::memory_order_seq_cst)) {   // port 1698
      { std::lock_guard lock(g_refresh_mutex); }  // a waiter has seen the count or is inside its wait
      g_refresh_cv.notify_all();
    }
    // sa2-nx (2026-10-28, sa2_renut_queue_drain): the newest image at this refresh, before AtRefresh's own fence tests.
    const uint64_t presented = renut::gpu::Video::PresentCount();
    const bool new_image = presented != g_presented_at_vsync;
    g_presented_at_vsync = presented;
    const int ready = new_image ? renut::gpu::Video::PresentDone(presented) : -1;
    QueueDrainAtRefresh(ready, now);
    AtRefresh(now, uint64_t(period), presented, ready);
    // pacman-nx (2026-11-03, pacman_vblank_display_sync, futari-nx's FromDisplay): this refresh starts the game's next
    // frame, after the phase. A queue drain gives it no tick: no frame starts in this refresh, the image before makes
    // it, and every image after it is shown a refresh sooner.
    if (g_pacing.load(std::memory_order_relaxed)) {
      PacingPhaseAtRefresh(ready, now);
      if (TakeHold()) {
        g_ticks_skipped.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      if (const uint64_t phase = g_phase.load(std::memory_order_relaxed))
        svcSleepThread(int64_t(phase));
      {
        std::lock_guard lock(g_tick_mutex);
        g_ticks.fetch_add(1, std::memory_order_relaxed);
      }
      g_tick_cv.notify_one();
    }
  }
#endif
}

}  // namespace

bool FramePacingOn() {
  return REXCVAR_GET(pacman_vblank_display_sync) && REXCVAR_GET(banjo_display_sync);
}

void WaitForFrameStart() {
  g_pacing.store(true, std::memory_order_relaxed);
  Start();
  if (!g_running.load(std::memory_order_acquire))
    return;  // the display thread is not up yet, or could not get the refresh: the game runs on
  static uint64_t seen = 0;  // the game's thread only
  // 50 ms: should the display stop refreshing (sleep mode), the game still gets a frame now and then. A tick that came
  // while the frame ran starts the next one at once (a late frame), and several give one start, no burst.
  std::unique_lock lock(g_tick_mutex);
  // pacman-nx (2026-11-03, the third console run): after a hitch (a load's slow frame, kResyncTicks refreshes or more) the
  // next frame waits for the next tick. Started at once, part-way through a refresh, it missed the next one and filled the
  // display queue the hitch had just emptied, a refresh of input lag until a drain. A frame only a little late still goes
  // at once: no 30 fps in a scene just over the budget.
  constexpr uint64_t kResyncTicks = 3;
  if (g_ticks.load(std::memory_order_relaxed) - seen >= kResyncTicks)
    seen = g_ticks.load(std::memory_order_relaxed);
  const auto waiting = std::chrono::steady_clock::now();
  g_tick_cv.wait_for(lock, std::chrono::milliseconds(50),
                     [] { return g_ticks.load(std::memory_order_relaxed) != seen; });
  seen = g_ticks.load(std::memory_order_relaxed);
  lock.unlock();
  // renut-ultimate port 53 (2026-11-09; sasrt-nx found the same in its own pacing): the wait for the frame's refresh is
  // the game thread waiting, not its work: frame_stats' CPU time (the FPS overlay's, and sasrt_dynamic_cpu_aware's
  // budget, port 52) leaves it out. It had counted it, so a paced game's CPU side was its whole frame.
  renut::frame_stats::OnGameThreadWait(
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - waiting).count(), 2);
}

bool QueueDrainOn() {
  return REXCVAR_GET(pacman_renut_queue_drain) && REXCVAR_GET(pacman_renut_double_buffer) &&
         REXCVAR_GET(banjo_display_sync);
}

bool TakeHold() {
  if (!g_hold.load(std::memory_order_relaxed))
    return false;
  return g_hold.exchange(false, std::memory_order_acquire);
}

uint32_t LateInputGuardUs() {
  return g_guard_us.load(std::memory_order_relaxed);
}

// Port 172: the refreshes counted so far, once one past 'seen' has come or 'timeout_ns' has passed (0: at once).
uint64_t WaitRefresh(uint64_t seen, uint64_t timeout_ns) {
  if (timeout_ns) {
    g_refresh_waiters.fetch_add(1, std::memory_order_seq_cst);  // port 1698: before the count is read below
    std::unique_lock lock(g_refresh_mutex);
    g_refresh_cv.wait_for(lock, std::chrono::nanoseconds(timeout_ns),
                          [&] { return g_refresh_count.load(std::memory_order_seq_cst) != seen; });
    g_refresh_waiters.fetch_sub(1, std::memory_order_relaxed);
  }
  return g_refresh_count.load(std::memory_order_acquire);
}

void Start() {
#if REX_PLATFORM_SWITCH
  static std::once_flag once;
  std::call_once(once, [] {
    if (REXCVAR_GET(banjo_display_sync)) {
      banjo::renut_gpu::StartLongLivedThread(&Run, 128 * 1024);
      rex::graphics::g_display_refresh_wait = &WaitRefresh;  // port 172 (used with banjo_vblank_from_display)
    }
  });
#endif
}

// banjo-nx (2026-11-23): see NextRelease (banjo_display_sync_no_late_snap).
REXCVAR_DEFINE_BOOL(banjo_display_sync_no_late_snap, true, "Banjo/Enhancements",
                    "Frame cap with the display's refresh (2026-11-23): a frame is never held past its own time (the "
                    "previous release plus the frame) to meet the refresh grid: after a late frame went off the grid, "
                    "the next one waited up to a whole refresh more (Nutty Acres' 1 % lows below the cap)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_display_sync_no_late_snap_multi, false, "Banjo/Enhancements",
                    "Port 677 (prototype-nx, 2026-12-07; OFF: a frame released off the refresh grid can be shown for an "
                    "uneven number of refreshes, a pacing change one game's console run measured only): "
                    "banjo_display_sync_no_late_snap also at caps of two refreshes or more (30 fps at 60 Hz): a frame "
                    "below the cap is never held past the previous release plus the frame to meet the grid")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 741 (blacklight_reswitch): see frame_cap_grid.h.
REXCVAR_DEFINE_BOOL(display_sync_timed_caps, true, "Banjo/Enhancements",
                    "A frame cap that is no whole number of refreshes (35, 40, 45, 50 and 55 at 60 Hz) is paced by the "
                    "limiter's own timer: one frame every 1 / cap seconds, each shown at the refresh after it. false: by "
                    "the refresh grid, which rounds it (35 and 40 ran at 30, 45 to 55 at 60), as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool TimedCapsOn() {
  static const bool on = REXCVAR_GET(display_sync_timed_caps);
  return on;
}
// Port 1121 (Enslaved-NX's enslaved_frame_catch_up_ms, Street12-NX's street12_frame_debt_ms, 2026-12-26): see frame_schedule.h.
REXCVAR_DEFINE_INT32(display_sync_catch_up_ms, 0, "Banjo/Enhancements",
                     "OFF (0): it changes the pacing and can add up to this much input lag while a scene is heavy. With "
                     "banjo_display_sync and a frame cap that is a whole number of refreshes (60 or 30 at 60 Hz): the frames keep "
                     "one schedule on the refresh grid. A frame up to this many milliseconds late goes at once and the next "
                     "one still ends at its own place, so the time is made up and fewer images are shown twice; a later one "
                     "gives up whole refreshes. Two ports measured 12 (30 fps: 29.4 -> 29.7) and 16 (60 fps)")
    .range(0, 33);
FrameSchedule g_schedule;  // the limiter's one thread
std::atomic<uint64_t> g_schedule_late{0};
std::atomic<uint64_t> g_late_snaps_avoided{0};
bool NoLateSnapOn() {
  static const bool on = REXCVAR_GET(banjo_display_sync_no_late_snap);
  return on && banjo::renut_gpu::g_ab_off_plain != 205;  // A/B 205 (banjo-nx's 322, port 188): the off half as before
}
uint64_t LateSnapsAvoided() { return g_late_snaps_avoided.load(std::memory_order_relaxed); }

uint64_t NextRelease(uint64_t now, uint64_t previous, uint64_t frame_ns, bool *anchored) {
  *anchored = false;
  if (!g_running.load(std::memory_order_acquire))
    return 0;
  const uint64_t vsync = g_last_vsync.load(std::memory_order_acquire);
  const uint64_t period = g_period.load(std::memory_order_relaxed);
  if (!vsync || !period || now > vsync + kGridStaleNs)
    return 0;
  const uint64_t refreshes = CapRefreshes(frame_ns, period, TimedCapsOn());
  if (!refreshes)
    return 0;  // port 741: the limiter's timer
  const uint64_t frame = refreshes * period;
  if (const int32_t catch_up = REXCVAR_GET(display_sync_catch_up_ms); catch_up > 0) {  // port 1121
    bool late = false;
    const uint64_t at = g_schedule.Next(now, previous, refreshes, uint64_t(catch_up) * 1'000'000ull,
                                        {vsync + g_phase.load(std::memory_order_relaxed), period}, &late);
    if (late) {
      g_schedule_late.fetch_add(1, std::memory_order_relaxed);
      return now;
    }
    if (at - now > g_release_wait_max_ns.load(std::memory_order_relaxed))
      g_release_wait_max_ns.store(at - now, std::memory_order_relaxed);
    *anchored = true;
    return at;
  }
  g_schedule.Reset();
  // A frame that ended after its time: at once, as the timer did (no waiting for a later refresh: no 20 fps).
  if (previous && now >= previous + frame)
    return now;
  if (refreshes == 1 && previous && MarginMs() > 0 && banjo::renut_gpu::g_ab_off_plain != 1017) {  // port 1311
    const uint64_t at = previous + frame + uint64_t(g_margin_step.load(std::memory_order_relaxed));
    if (at - now > g_release_wait_max_ns.load(std::memory_order_relaxed))
      g_release_wait_max_ns.store(at - now, std::memory_order_relaxed);
    return at;  // not anchored: its own rhythm, steered, not the grid's
  }
  // The first refresh plus the phase at or after both now and half a refresh before the frame's time (the previous
  // release was a refresh plus the phase too, or a late one: the grid is found again here).
  const uint64_t phase = g_phase.load(std::memory_order_relaxed);
  const uint64_t earliest = std::max(now, previous ? previous + frame - period / 2 : now);
  const int64_t from = int64_t(earliest) - int64_t(vsync + phase);
  const int64_t n = from <= 0 ? -((-from) / int64_t(period)) : (from + int64_t(period) - 1) / int64_t(period);
  const int64_t at = int64_t(vsync + phase) + n * int64_t(period);
  uint64_t release = uint64_t(std::max<int64_t>(at, int64_t(now)));
  // banjo-nx (2026-11-23, the Nutty Acres work, banjo_display_sync_no_late_snap): never held past the frame's own time
  // (the previous release plus the frame) for the grid. Below the cap the game's frames end late and go at once, off the
  // grid; a frame that then ends a little early (14 ms after such a release, at a 60 cap) was held to the grid's next
  // point at or after it: up to a whole refresh more (the console's slowest frames in Nutty Acres, 2026-11-23: 27-33 ms
  // with 15-17 ms of that in the limiter, the GPU 18 ms, the 1 % lows 33-35 fps). It goes at its own time instead; at or
  // above the cap the releases are the grid's (the previous one on it, the frame a whole number of refreshes), the same.
  // A frame of one refresh only (a 60 cap at 60 Hz: each image is shown at the refresh after it, on the grid or not); a
  // cap of two refreshes or more keeps its cadence by the grid, as before.
  // Port 677 (prototype-nx, 2026-12-07, run131: in the seconds below 30 fps the game thread still slept 53 ms a second in the
  // limiter, 7.5 waits of 7 ms: frames that ended early after a late one, held to the grid at a 30 cap):
  // banjo_display_sync_no_late_snap_multi extends the rule to caps of two refreshes or more. At the cap the releases
  // are still the grid's (the previous one on it, the frame a whole number of refreshes): the same cadence.
  static const bool multi = REXCVAR_GET(banjo_display_sync_no_late_snap_multi);
  if (previous && (refreshes == 1 || multi) && release > previous + frame && NoLateSnapOn()) {
    g_late_snaps_avoided.fetch_add(1, std::memory_order_relaxed);
    return std::max(now, previous + frame);  // not anchored: off the grid, as a late frame's release
  }
  const uint64_t wait = release - now;
  if (wait > g_release_wait_max_ns.load(std::memory_order_relaxed))
    g_release_wait_max_ns.store(wait, std::memory_order_relaxed);
  if (wait > frame + period) {
    // Never more than a frame and a refresh: a grid that came out wrong must not hold the game (a safety clamp).
    g_release_clamped.fetch_add(1, std::memory_order_relaxed);
    return now;
  }
  *anchored = true;
  return release;
}

// Port 697 (Street12-NX v0.91.0, 2026-11-30, the 30 fps release; GPL-3.0): see HoldPresentForCadence (display_sync.h). At a 30 cap the console
// showed most images at the refresh after their frame's release (light scenes: game, render thread and GPU within 16 ms)
// and some at the second (a spike): each of those a visible judder (one image held three refreshes, the next one), 0-6
// a 10 s window docked at 1785 MHz (out/console/F30a, F30b; swap interval 2 the same). Holding every present until the
// frame's last refresh shows each image two refreshes after its frame began: the same cadence as the game's frames.
REXCVAR_DEFINE_BOOL(street12_present_two_refreshes, false, "Street12/Pacing",
                    "With a numeric frame_cap of two refreshes or more (30 at 60 Hz): each image is presented no sooner "
                    "than half a refresh before its frame's last refresh, so all are shown the same number of refreshes "
                    "after their frame began (even 33.3 ms steps). false: an image goes to the display as soon as it is "
                    "drawn. Off in the base (it holds the render thread up to a frame: for a game fixed at a cap of two "
                    "refreshes); a port with a 30 fps release turns it on")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 957 (hydro-thunder-nx 92606f50, 2026-12-14): see present_cadence_rule.h. Not the game's own pacing, a choice that measured better at
// race start and worse for input latency (+8 ms), so off.
REXCVAR_DEFINE_BOOL(street12_present_after_submit, false, "Street12/Pacing",
                    "With street12_present_two_refreshes: the frame is submitted at once and only the queueing of its image waits "
                    "(on the presenting thread, the command stage's when it presents). A cap of two refreshes (30 fps at 60 Hz) "
                    "queues each image 1 ms after the second refresh from the frame's anchor, for the third; slower caps queue "
                    "half a refresh before the end of their frame. false: the render thread waits before it submits, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
std::atomic<uint64_t> g_cadence_holds{0}, g_cadence_hold_ns{0}, g_cadence_late{0};

bool HoldsPresents() { return REXCVAR_GET(street12_present_two_refreshes); }  // (port 1696: kInitOnly, both)

bool HoldPresentAtQueue() {
  return REXCVAR_GET(street12_present_two_refreshes) && REXCVAR_GET(street12_present_after_submit);
}

void HoldPresentForCadence(uint64_t swap) {
  if (!HoldsPresents() || !g_running.load(std::memory_order_acquire))
    return;
  const int fps = ::BlurFrameCapNow();
  const uint64_t period = g_period.load(std::memory_order_relaxed);
  if (fps <= 0 || !period)
    return;
  const uint64_t frame_ns = 1'000'000'000ull / uint64_t(fps);
  const uint64_t refreshes = CapRefreshes(frame_ns, period, TimedCapsOn());  // (0: no cadence on the grid, port 741)
  if (refreshes < 2)
    return;
  uint64_t at = 0, anchor = 0;
  {
    std::lock_guard lock(g_mutex);
    const Release &r = g_releases[swap % kReleases];
    if (r.swap == swap && r.anchor) {
      at = r.at;
      anchor = r.anchor;
    }
  }
  if (!at)
    return;
  const CadenceTargets cadence = CadenceFor(HoldPresentAtQueue(), refreshes, period, at, anchor);  // port 957
  const uint64_t target = cadence.target;
  uint64_t now = NowNs();
  if (now >= target) {
    if (now > cadence.deadline)
      g_cadence_late.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (target - now > refreshes * period)
    return;  // a release that does not fit this frame: never hold the render thread long
  const uint64_t from = now;
  constexpr uint64_t kTail = 50'000;
  while (now < target) {
    if (target - now > kTail)
      std::this_thread::sleep_for(std::chrono::nanoseconds(target - now - kTail));
    else {
#if defined(__aarch64__)
      __asm__ __volatile__("yield");
#else
      std::this_thread::yield();
#endif
    }
    now = NowNs();
  }
  g_cadence_holds.fetch_add(1, std::memory_order_relaxed);
  g_cadence_hold_ns.fetch_add(now - from, std::memory_order_relaxed);
}

[[gnu::cold]] std::string CadenceReport() {
  const uint64_t holds = g_cadence_holds.exchange(0, std::memory_order_relaxed);
  const uint64_t ns = g_cadence_hold_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t late = g_cadence_late.exchange(0, std::memory_order_relaxed);
  if (!holds && !late)
    return {};  // port 697: nothing to say (the key is off, or the cap is not two refreshes)
  return fmt::format("presents held for the cadence {} (mean {:.1f} ms), {} past the intended refresh (street12_present_two_refreshes)",
                     holds, holds ? double(ns) / double(holds) / 1e6 : 0.0, late);
}

void NoteRelease(uint64_t at, bool anchored) {
  if (!g_running.load(std::memory_order_acquire))
    return;
  const uint64_t swap = rex::latency::SwapCount() + 1;
  std::lock_guard lock(g_mutex);
  Release &r = g_releases[swap % kReleases];
  r.swap = swap;
  r.at = at;
  r.anchor = anchored ? at - std::min(at, g_phase.load(std::memory_order_relaxed)) : 0;
}

void NotePresented(uint64_t swap) {
  if (!g_running.load(std::memory_order_acquire)) {
    // Port 196: without the display thread (it starts with the frame limiter; Katamari uncapped, the PC) the FPS
    // counter counts each image presented, since no refresh says which were shown (Ryujinx, 2026-11-20: "0 FPS").
    RenutCountShownFrame();  // port 258
    return;
  }
  const uint64_t now = NowNs();
  const uint64_t index = renut::gpu::Video::PresentCount();
  const uint64_t input = rex::latency::InputTimeOf(swap);
  std::lock_guard lock(g_mutex);
  const Release &r = g_releases[swap % kReleases];
  Shown s;
  s.swap = swap;
  s.present_index = index;
  s.present_ns = now;
  s.input_ns = input;
  s.anchor = r.swap == swap ? r.anchor : 0;
  if (g_shown_count == kShown) {  // the display has not taken one for 8 presents: drop the oldest
    g_shown_head = (g_shown_head + 1) % kShown;
    --g_shown_count;
    ++g_superseded;
  }
  g_shown[(g_shown_head + g_shown_count) % kShown] = s;
  ++g_shown_count;
}

[[gnu::cold]] std::string Report() {
  if (!g_running.load(std::memory_order_acquire))
    return {};
  std::lock_guard lock(g_mutex);
  const uint64_t period = g_period.load(std::memory_order_relaxed);
  std::string line = fmt::format(
      "refresh {:.3f} ms, {} refreshes ({} with a new image); present -> display {:.1f} ms (max {:.1f}), input -> "
      "display {:.1f} ms (max {:.1f}), release -> display {:.1f} ms; {} images never shown (a newer one was ready "
      "first); phase {:.2f} ms after the refresh{}, {} misses ({} in all), {} steps later; slowest fence test {:.2f} "
      "ms, longest release wait {:.1f} ms, {} clamped",
      double(period) / 1e6, g_refreshes, g_refreshes_with_image, g_present_display.Mean(), g_present_display.max,
      g_input_display.Mean(), g_input_display.max, g_release_display.Mean(), g_superseded,
      double(g_phase.load(std::memory_order_relaxed)) / 1e6,
      g_hold_until ? fmt::format(" (held at most {:.2f} ms)", double(g_ceiling) / 1e6) : std::string(), g_misses,
      g_misses_total, g_phase_ups, double(g_fence_test_max_ns.exchange(0, std::memory_order_relaxed)) / 1e6,
      double(g_release_wait_max_ns.exchange(0, std::memory_order_relaxed)) / 1e6,
      g_release_clamped.exchange(0, std::memory_order_relaxed));
  line += fmt::format("; frames not held past their time for the grid (banjo_display_sync_no_late_snap) {} since the start",
                      LateSnapsAvoided());
  if (REXCVAR_GET(banjo_display_sync_image_gaps)) {  // port 954 (tools/pacing_windows.py reads this)
    line += fmt::format("; refreshes between ready images (1 / 2 / 3 / 4+) {} / {} / {} / {}", g_image_gaps[0], g_image_gaps[1],
                        g_image_gaps[2], g_image_gaps[3]);
    for (uint64_t &count : g_image_gaps)
      count = 0;
    // Port 1121 (Street12-NX): the same with the display taking them in order.
    line += fmt::format("; in order, one a refresh: {} refreshes repeated an image, at most {} waiting", g_in_order.repeats,
                        g_in_order.deepest);
    g_in_order.NewReport();
  }
  if (REXCVAR_GET(display_sync_catch_up_ms) > 0)
    line += fmt::format("; {} frames released after their place in the schedule (display_sync_catch_up_ms)",
                        g_schedule_late.exchange(0, std::memory_order_relaxed));
  if (MarginMs() > 0)  // port 1311
    line += fmt::format("; images presented {:.1f} ms before their refresh{}, moved {} times so far (display_sync_margin_ms)",
                        g_margin.ms(), g_margin.moving() ? " (moving)" : "", g_margin.moves());
  g_present_display = g_input_display = g_release_display = Sum{};
  g_refreshes = g_refreshes_with_image = g_superseded = g_misses = g_phase_ups = 0;
  // sa2-nx (2026-10-28): with double buffering, the queue drain's counts (pacman_renut_queue_drain).
  static const bool drain_on = QueueDrainOn();
  if (drain_on) {
    line += fmt::format("; double buffering: {} new images not finished at their refresh, {} queue drains in all, late "
                        "input margin +{:.2f} ms (pacman_renut_queue_drain)",
                        g_late_images, g_drains, double(g_guard_us.load(std::memory_order_relaxed)) / 1000.0);
    g_late_images = 0;  // (the display thread's counts, read here without its lock: a report's worth of drift at most)
  }
  if (g_pacing.load(std::memory_order_relaxed)) {
    const uint64_t ticks = g_ticks.load(std::memory_order_relaxed);
    line += fmt::format("; frames started by the display at the refresh plus the phase: {}, {} refreshes skipped in all "
                        "(pacman_vblank_display_sync)",
                        ticks - g_ticks_reported, g_ticks_skipped.load(std::memory_order_relaxed));
    g_ticks_reported = ticks;
  }
  return line;
}

}  // namespace banjo::display_sync

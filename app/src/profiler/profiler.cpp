// banjo-nx profiler core. See profiler.h.

#include "profiler/profiler.h"

#include <rex/cold_sort.h>  // port 1499
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/system/wait_registry.h>  // port 592: g_objects_on

#include <algorithm>
#include <array>
#include <string>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>  // port 1167

#include "renut_engine/perf/frame_stats.h"  // port 53: the limiter's sleep is a game-thread wait

#if REX_PLATFORM_SWITCH
#include <switch.h>

#include "profiler/switch_cpu_profiler.h"
#include "profiler/switch_stall_watch.h"
#endif

REXCVAR_DEFINE_BOOL(banjo_show_profiler, false, "Nuts&Bolts/Profiler",
    "Show the CPU/GPU profiler window (Unleashed's F1 profiler; F5 toggles it on PC).");
// banjo-nx (2026-10-21, the user's request: off in every config): reNut's FPS counter in the top-left corner (F1 on PC).
REXCVAR_DEFINE_BOOL(banjo_show_fps, false,  // (port 1970: true until then, for a port that did not say)
    "Nuts&Bolts/Profiler",
    "Show reNut's FPS counter (frames per second, CPU and GPU ms) in the top-left corner (F1 toggles it on PC). Read "
    "at start.");
REXCVAR_DEFINE_BOOL(banjo_cpu_profiler, false, "Nuts&Bolts/Profiler",
    "[Switch] Sampling CPU profiler: pauses each thread every 2 ms to read where it is; every 30 s writes the "
    "hottest code of each thread to logs/rex/banjo_profiler.log (name it with tools/switch-cpu-profile.py).")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_slow_frame_profile_ms, 0, "Nuts&Bolts/Profiler",
    "[Switch] With banjo_cpu_profiler: frames whose game-thread work took at least this many ms get a report of "
    "their own (0 = off).")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_stall_watch_seconds, 1, "Nuts&Bolts/Profiler",
    "[Switch] Stall watchdog: after this many seconds without a game frame, write what every thread is doing to "
    "logs/rex/banjo_profiler.log, and count frames over 100 ms (0 = off).")
    .range(0, 60)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// blur-nx (2026-11-14, the boot black screen; profiler/switch_stall_watch.h).
// Port 592 (Theft4-NX U45, ffaa3ac): rex/system/wait_registry.h g_objects_on.
REXCVAR_DEFINE_BOOL(banjo_stall_watch_critsec_owner, true, "Nuts&Bolts/Profiler",
    "[Switch] With banjo_stall_watch_waits: a dump shows, for a wait on an event inside a guest critical section "
    "(RtlEnterCriticalSection's slow path), the section's lock count, recursion and owner by thread name (each blocking "
    "wait also notes its object's address and the thread's KTHREAD).")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_stall_watch_waits, true, "Nuts&Bolts/Profiler",
    "[Switch] With the stall watchdog: each dump lists the guest threads blocked in a wait, on what and for how long, "
    "and whether that object was set after the wait began (each blocking wait and each set or release is noted).")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// renut-ultimate (2026-11-17, port 153): 0 in the base (Blur: 30). A race or a level can go 30 s without a file read,
// and each dump pauses every game thread in turn and writes to the SD card: a diagnostic for a boot that hangs while
// frames still come, set in the toml of the game being looked at.
REXCVAR_DEFINE_INT32(banjo_stall_watch_quiet_seconds, 0, "Nuts&Bolts/Profiler",
    "[Switch] With the stall watchdog: dump when no file has been read for this many seconds, even while frames still "
    "come (two dumps at most until reads resume; 0 = off). A file named stall_dump in logs/rex/ also dumps (on demand).")
    .range(0, 3600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 942 (mua2-nx d16a208d, 2026-12-08, out/pc_runs/soak1): once in three long PC runs the game's main thread stopped and another guest
// thread kept calling Swap with nothing drawn (a green screen at 30 fps, no error). Frames like that are not game
// frames: after this many seconds of them, every guest thread's call chain goes to the log once (PC and Switch), and
// on the Switch the stall watchdog stops counting them, so it dumps the waits as for a stall (0 = off).
// OFF here (mua2-nx has 2): it turns the wait registry on (a cost on every wait), and a game with seconds of draw-less frames (a
// movie, a loading screen) would log a dump and trip the watchdog.
REXCVAR_DEFINE_INT32(mua2_blank_frames_dump_seconds, 0, "Nuts&Bolts/Profiler",
    "Frames presented with no draw for this many seconds: log every guest thread's call chain once (with the waits), and on "
    "the Switch the stall watchdog treats them as no frame (0 = off; turns the wait registry on when set).")
    .range(0, 60)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1167 (kanelynch-nx and spongebob-nx, iqbalriz, 2026-12-26): their wait dump by the clock. The blank-frame dump
// above needs a Swap, the stall watchdog the Switch: a PC build that hangs before its first frame had neither.
REXCVAR_DEFINE_INT32(renut_wait_dump_s, 0, "Renut/Diagnostics",
    "Every N seconds the log lists the guest threads blocked in a wait: the object, for how long, the guest callers, who "
    "set it last and whether that was after the wait began, and the critical sections waited for with their owners. For a "
    "game that hangs at the start (PC and Switch). 0 (default): off, for the wait registry it turns on costs a little on "
    "every wait. Read at start")
    .range(0, 600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

extern "C" size_t RexGuestCallChains(char* out, size_t cap);
namespace banjo::renut_gpu {
extern uint64_t g_ab_draws;  // every draw so far (banjo_renut_tuning.h; the render thread counts them)
}

namespace banjo::profiler {
namespace {

constexpr size_t kSeries = static_cast<size_t>(Series::kCount);

struct Value {
  std::atomic<double> ms{0.0};
  std::atomic<bool> set{false};
};
std::array<Value, kSeries> g_values;

void Store(Series s, double ms) {
  auto& v = g_values[static_cast<size_t>(s)];
  v.ms.store(ms, std::memory_order_relaxed);
  v.set.store(true, std::memory_order_relaxed);
}

using Clock = std::chrono::steady_clock;
Clock::time_point g_lastFrame{};
Clock::time_point g_lastPresent{};
std::atomic<bool> g_mainRegistered{false};

std::mutex g_infoMutex;
std::string g_api = "ReXGlue Xenos emulation";
std::string g_device;

// The guest waits blocked now, oldest first, a line each: the object, for how long, who waits (the guest LR and the
// callers above it, where the stack has them) and whether the object was set since the wait began. mua2-nx's dump
// (port 942); a function since port 1167, which writes it by the clock too.
std::string BlockedWaits(const char* tag, size_t& count) {
  namespace wr = rex::system::waitreg;
  std::array<wr::WaitView, 128> waits;
  const size_t n = count = wr::CopyWaits(waits.data(), waits.size());
  rex::ColdSort(waits.begin(), waits.begin() + n,
            [](const wr::WaitView& a, const wr::WaitView& b) { return a.since_ns < b.since_ns; });
  const uint64_t now_ns = wr::NowNs();
  std::string out;
  for (size_t i = 0; i < n; ++i) {
    const wr::WaitView& w = waits[i];
    const wr::SignalView s = wr::FindSignal(w.handle);
    // The threads: the log's [tNNN] on the PC, libnx's handles on the Switch (banjo_profiler.log names them).
    out += fmt::format(
        "[{}]   t{} waits on 0x{:08X} (type {}, kind {}, {} objects, timeout {} ms) for {:.1f} s; guest LR "
        "{:08X}, callers {:08X} {:08X} {:08X} {:08X}; last set by t{}; {}\n",
        tag, w.host_thread, w.handle, w.object_type, w.kind, w.count, w.timeout_ms,
        now_ns > w.since_ns ? double(now_ns - w.since_ns) / 1e9 : 0.0, w.guest[0], w.guest[1], w.guest[2],
        w.guest[3], w.guest[4], s.last_setter,
        !s.seen ? std::string("never set or released since the start")
                : fmt::format("set or released {} times, the last {:.1f} s ago ({} the wait began), reset {} times",
                              s.sets, now_ns > s.last_set_ns ? double(now_ns - s.last_set_ns) / 1e9 : 0.0,
                              s.last_set_ns > w.since_ns ? "AFTER" : "before", s.resets));
  }
  return out;
}

// Port 1167 (renut_wait_dump_s): on a thread of its own, which ends with the process.
void StartWaitDump(int32_t every) {
  rex::system::waitreg::TurnOn(true, true);
  // Port 1770 (svr2007-nx's finding, 2026-12-27): kept, not detached: the Switch's toolchain has no pthread_detach, so detach() throws
  // there and the game ended at its start with renut_wait_dump_s set (as ports 284 and 537 found for two other threads).
  new std::thread([every] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::seconds(every));
      size_t n = 0;
      const std::string waits = BlockedWaits("waits", n);
      const std::string sections = rex::system::waitreg::DescribeCritSecWaits();
      REXLOG_INFO("[waits] guest waits blocked now: {}; file reads so far {}\n{}{}", n,
                  rex::system::waitreg::FileReads(), waits, sections);
    }
  });
}

}  // namespace

const char* SeriesName(Series s) {
  switch (s) {
    case Series::kApplication: return "Application";
    case Series::kTick: return "Update (appMainTickPreDraw)";
    case Series::kDraw: return "Draw (appMainDraw)";
    case Series::kLimiterWait: return "Frame Limiter Wait";
    case Series::kGpuFrame: return "GPU Frame";
    case Series::kPresent: return "Present";
    case Series::kRenderThread: return "Render thread (Renut)";
    default: return "?";
  }
}

double Current(Series s) { return g_values[static_cast<size_t>(s)].ms.load(std::memory_order_relaxed); }
bool HasValue(Series s) { return g_values[static_cast<size_t>(s)].set.load(std::memory_order_relaxed); }

void RecordTick(double ms) { Store(Series::kTick, ms); }
void RecordDraw(double ms) { Store(Series::kDraw, ms); }
// renut-ultimate port 53 (2026-11-09; sasrt-nx found the same in its own pacing): the frame cap's sleep is the game
// thread waiting, not its work. frame_stats' CPU time (the frame less the game thread's waits) counted it, so in a game
// with a frame cap the CPU side came out at the whole frame: the FPS overlay's CPU figure, and the budget of
// sasrt_dynamic_cpu_aware (port 52), which then let dynamic resolution step down only when the GPU took more than a
// whole frame. Every port's limiter reports its sleep here.
void RecordLimiterWait(double ms) {
  Store(Series::kLimiterWait, ms);
  if (ms > 0.0)
    renut::frame_stats::OnGameThreadWait(ms, 3);  // blur-nx (2026-11-18): its own source (had been counted a fence)
}
void SetGpuFrameMs(double ms) { Store(Series::kGpuFrame, ms); }
void SetRenderThreadMs(double ms) { Store(Series::kRenderThread, ms); }

void RecordHostPresent() {
  // Called on one thread (the presenter's); no lock needed for the timestamp.
  const auto now = Clock::now();
  if (g_lastPresent != Clock::time_point{}) {
    Store(Series::kPresent, std::chrono::duration<double, std::milli>(now - g_lastPresent).count());
  }
  g_lastPresent = now;
}

// blur-nx (2026-11-18): when a Present hook last gave a boundary (FrameBoundaryAtSwap stands aside for a second).
static std::atomic<int64_t> g_presentBoundaryNs{0};
static int64_t NsOf(Clock::time_point at) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(at.time_since_epoch()).count();
}
static void BoundaryAt(Clock::time_point now);
void FrameBoundaryAtSwap(Clock::time_point now) {
  const int64_t present = g_presentBoundaryNs.load(std::memory_order_relaxed);
  if (present != 0) [[unlikely]] {
    if (NsOf(now) - present < 1'000'000'000)
      return;
    g_presentBoundaryNs.store(0, std::memory_order_relaxed);
  }
  BoundaryAt(now);
}

// mua2-nx (2026-12-08): frames with no draw (see mua2_blank_frames_dump_seconds). The render thread counts the draws
// a frame or two behind, so only a whole stretch of seconds with none counts. Only the Swap thread runs this. Returns
// whether such a stretch is on. (Port 1509, host code round, 2026-12-27: a cold function of its own; it lay in the middle
// of what runs every frame, 2 KB of log lines, and is off by default.)
[[gnu::cold, gnu::noinline]] static bool BlankFrame(Clock::time_point now, int32_t blank_s) {
  bool blank = false;
  static uint64_t last_draws = 0;
  static Clock::time_point last_drawn{};
  static bool dumped = false;
  const uint64_t draws = reinterpret_cast<const volatile uint64_t&>(banjo::renut_gpu::g_ab_draws);
  if (draws != last_draws) {
    if (dumped)
      REXLOG_INFO("[blank] frames draw again after {:.1f} s with no draw",
                  std::chrono::duration<double>(now - last_drawn).count());
    last_draws = draws;
    last_drawn = now;
    dumped = false;
  } else if (last_drawn != Clock::time_point{} && now - last_drawn >= std::chrono::seconds(blank_s)) {
    blank = true;
    if (!dumped) {
      dumped = true;
      static char chains[16384];
      const size_t len = RexGuestCallChains(chains, sizeof(chains));
      REXLOG_WARN("[blank] {:.1f} s of frames with no draw (Swap on this thread); every guest thread's call chain "
                  "(r1, then each frame's saved lr):\n{}",
                  std::chrono::duration<double>(now - last_drawn).count(), len ? chains : "(none)");
      size_t n = 0;
      const std::string out = BlockedWaits("blank", n);
      REXLOG_WARN("[blank] guest waits blocked now: {}; file reads so far {}\n{}", n,
                  rex::system::waitreg::FileReads(), out);
    }
  }
  return blank;
}

void FrameBoundary() {
  const auto now = Clock::now();
  g_presentBoundaryNs.store(NsOf(now), std::memory_order_relaxed);
  BoundaryAt(now);
}

static void BoundaryAt(Clock::time_point now) {
  if (g_lastFrame != Clock::time_point{}) {
    Store(Series::kApplication, std::chrono::duration<double, std::milli>(now - g_lastFrame).count());
  }
  g_lastFrame = now;

  // Frames with no draw (mua2_blank_frames_dump_seconds, 0: never asked).
  static const int32_t blank_s = REXCVAR_GET(mua2_blank_frames_dump_seconds);
  [[maybe_unused]] const bool blank = blank_s > 0 && BlankFrame(now, blank_s);

#if REX_PLATFORM_SWITCH
  if (!g_mainRegistered.load(std::memory_order_relaxed) && !g_mainRegistered.exchange(true, std::memory_order_relaxed)) {
    // The thread that runs the game loop; the slow-frame report only times its frames.
    os::switch_cpu_profiler::RegisterCurrentThread("main");
  }
  // Unleashed marks the end of a frame's work at the start of Present and the next frame's start at its
  // end; here both happen where the game hands its frame over.
  os::switch_cpu_profiler::FrameWorkEnd();
  if (!blank)  // mua2-nx (2026-12-08): a stretch of frames with no draw is a stall to the watchdog
    os::switch_stall_watch::OnFrame();
  os::switch_cpu_profiler::FrameWorkStart();
#endif
}

void SetRendererInfo(const char* api, const char* device) {
  std::lock_guard<std::mutex> lock(g_infoMutex);
  g_api = api ? api : "";
  g_device = device ? device : "";
}

std::string RendererApi() {
  std::lock_guard<std::mutex> lock(g_infoMutex);
  return g_api;
}

std::string RendererDevice() {
  std::lock_guard<std::mutex> lock(g_infoMutex);
  return g_device;
}

std::string ThreadCpuUsage() {
  std::string out;
#if REX_PLATFORM_SWITCH
  os::switch_cpu_profiler::AppendThreadCpuUsage(out);
#endif
  return out;
}

// deadpool-nx (v1.0.2, f09e21e7).
ProcessCpuUsage QueryProcessCpuUsage() {
  ProcessCpuUsage out;
#if REX_PLATFORM_SWITCH
  static std::mutex s_cpu_mutex;
  static uint64_t s_last_thread_ticks = 0;
  static uint64_t s_last_wall_ticks = 0;
  static ProcessCpuUsage s_cached{};
  std::lock_guard<std::mutex> lock(s_cpu_mutex);
  const uint64_t wall = armGetSystemTick();
  const uint64_t freq = armGetSystemTickFreq();
  if (s_last_wall_ticks == 0 || wall - s_last_wall_ticks >= freq) {
    const uint64_t ticks = os::switch_cpu_profiler::TotalThreadTicks();
    if (s_last_wall_ticks != 0 && wall > s_last_wall_ticks && ticks >= s_last_thread_ticks) {
      const double pct = 100.0 * double(ticks - s_last_thread_ticks) / double(wall - s_last_wall_ticks);
      s_cached.valid = true;
      s_cached.pct_one_core = pct;
      s_cached.pct_four_cores = pct / 4.0;
    }
    s_last_thread_ticks = ticks;
    s_last_wall_ticks = wall;
  }
  out = s_cached;
#endif
  return out;
}

void Start() {
#if REX_PLATFORM_SWITCH
  os::switch_cpu_profiler::SetSlowFrameThreshold(
      static_cast<uint32_t>(REXCVAR_GET(banjo_slow_frame_profile_ms)));
  os::switch_cpu_profiler::Start(REXCVAR_GET(banjo_cpu_profiler));
  rex::system::waitreg::g_objects_on.store(REXCVAR_GET(banjo_stall_watch_critsec_owner),
                                           std::memory_order_relaxed);  // port 592 (before the waits are noted)
  os::switch_stall_watch::Start(static_cast<double>(REXCVAR_GET(banjo_stall_watch_seconds)),
                                static_cast<double>(REXCVAR_GET(banjo_stall_watch_quiet_seconds)),
                                REXCVAR_GET(banjo_stall_watch_waits));
#endif
  // mua2-nx (2026-12-08): the blank-frame dump lists the guest waits (the SDK's wait registry: off until a watchdog
  // turns it on; the Switch's stall watchdog does with banjo_stall_watch_waits).
  if (REXCVAR_GET(mua2_blank_frames_dump_seconds) > 0)
    rex::system::waitreg::TurnOn(true, true);
  if (const int32_t every = REXCVAR_GET(renut_wait_dump_s); every > 0)  // port 1167
    StartWaitDump(every);
}

}  // namespace banjo::profiler

#if REX_PLATFORM_SWITCH
// Thread hooks called by the SDK's libnx wrappers (sdk/src/ui/switch_perf.cpp). Every thread is known
// from its creation (as "thread") and renamed when it names itself through pthread_setname_np.
extern "C" {
void RexSwitchAppThreadCreated(u32 handle) {
  os::switch_cpu_profiler::RegisterThread(handle, "thread");
}
void RexSwitchAppThreadNamed(u32 handle, const char* name) {
  os::switch_cpu_profiler::RegisterThread(handle, name);
}
void RexSwitchAppThreadClosed(u32 handle) {
  os::switch_cpu_profiler::UnregisterThread(handle);
}
}
#endif

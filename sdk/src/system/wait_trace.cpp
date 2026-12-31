/**
 * @file        system/wait_trace.cpp
 * @brief       Port 1185 (mf2_nx, MasaGratoR, 2026-12-26): see rex/system/wait_trace.h. On its own, so that wait_registry.cpp
 *              needs no logging (tools/tests/wait_registry_critsec_test.cpp builds it alone).
 */
#include <rex/platform.h>
#include <rex/system/wait_trace.h>

#include <algorithm>
#include <cstdio>
#include <vector>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/system/long_waits.h>  // port 1315 (tested: tools/tests/long_waits_test.cpp)
#include <rex/system/wait_registry.h>
#include <rex/system/xthread.h>
#include <rex/thread.h>

#if REX_PLATFORM_SWITCH
#include <switch.h>
#endif

// Port 1185 (mf2_nx, MasaGratoR, 2026-12-26): the guest's waits of one second in the log (rex/system/wait_trace.h). Only
// waits of 20 us and more: the others are no reason for a late frame, and a job system makes thousands of them.
REXCVAR_DEFINE_INT32(renut_wait_trace_s, 0, "Threading",
                     "Diagnostic (mf2_nx): N seconds after the game's first swap, one second of the guest threads' waits of "
                     "20 us and more goes to the log ([wait_trace]: when, how long, the thread and its CPU time so far, the "
                     "guest callers, the object), with the frame's swaps and presents. 0 = off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1315 (PES18-NX's pes18_stall_notes, JohnJames29, 2026-12-27): rex/system/long_waits.h.
REXCVAR_DEFINE_INT32(renut_late_frame_waits_ms, 0, "Threading",
                     "Diagnostic (PES18-NX): each frame of this many ms or more, swap to swap, gets a line in the log ([late frame]): "
                     "the waits that ended in it and cover a third of it or more, by thread, with the guest callers and who set the "
                     "object, and the renderer's own waits and file reads of that length. 0 = off; 40 suits a game at 60 fps")
    .range(0, 5000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::system::waitreg {

uint64_t ThreadCpuNs() {
#if REX_PLATFORM_SWITCH
  u64 ticks = 0;
  if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX))) return 0;
  return ticks * 625 / 12;  // 19.2 MHz
#else
  return 0;
#endif
}

namespace {
constexpr uint64_t kTraceMinNs = 20'000, kTraceWindowNs = 1'000'000'000;
WaitTraceRing g_wait_trace;
LongWaits g_long_waits;                  // port 1315
std::atomic<uint64_t> g_long_ns{0};      // waits of this and more are kept; 0: none
void NoteWatched() {  // port 1697: after each change of the two (the swapping thread alone changes them)
#if defined(__SWITCH__)
  g_wait_trace_watched.store(g_wait_trace.open() || g_long_ns.load(std::memory_order_relaxed) != 0, std::memory_order_relaxed);
#endif
}
constexpr uint64_t kLateMaxNs = 5'000'000'000;  // longer: a load, not a late frame
constexpr int kLateLines = 1000;                // a run

uint32_t ThisHostThread() {
#if REX_PLATFORM_SWITCH
  return threadGetCurHandle();  // (as the registry's own)
#else
  return rex::thread::current_thread_system_id();
#endif
}

void KeepLong(LongWait& w) {  // the waiting thread itself, w's start, guest callers, handle and what filled in
  w.end_ns = NowNs();
  if (w.end_ns - w.start_ns < g_long_ns.load(std::memory_order_relaxed)) return;
  w.thread = ThisHostThread();
  if (XThread* t = XThread::IsInThread() ? XThread::GetCurrentThread() : nullptr; t && t->thread())
    std::snprintf(w.name, sizeof(w.name), "%s", t->thread()->name().c_str());
  if (const SignalView v = FindSignal(w.handle); v.seen && v.last_set_ns >= w.start_ns) {
    w.setter = v.last_setter;
    w.set_lr = v.last_set_lr;
  }
  g_long_waits.Add(w);
}

void TraceWait(const WaitEnd& w) {  // EndSlow: the waiting thread itself
  if (!g_wait_trace.open()) return;
  WaitTraceEvent e;
  e.start_ns = w.since_ns;
  e.end_ns = NowNs();
  if (e.end_ns - e.start_ns < kTraceMinNs) return;
  e.cpu_ns = ThreadCpuNs();
  e.thread = w.host_thread;
  for (int i = 0; i < 3; ++i) e.guest[i] = w.guest[i];
  e.handle = w.handle;
  static constexpr const char* kKinds[] = {"wait", "wait", "wait any", "wait all", "signal+wait"};
  e.what = kKinds[std::min<uint32_t>(w.kind, 4)];
  g_wait_trace.Add(e);
}

void OnWaitEnd(const WaitEnd& w) {
  if (g_long_ns.load(std::memory_order_relaxed)) {  // port 1315
    LongWait l;
    l.start_ns = w.since_ns;
    for (int i = 0; i < 3; ++i) l.guest[i] = w.guest[i];
    l.handle = w.handle;
    KeepLong(l);
  }
  TraceWait(w);
}

// Port 1315: the swapping thread alone.
void LateFrame(uint64_t now) {
  static const uint64_t late_ns = uint64_t(std::max(REXCVAR_GET(renut_late_frame_waits_ms), 0)) * 1'000'000;
  if (!late_ns) [[likely]]
    return;
  static uint64_t last_ns = 0;
  static int lines = 0;
  if (!last_ns) {
    TurnOn(true, false);
    g_long_ns.store(std::max<uint64_t>(late_ns / 3, 1'000'000), std::memory_order_relaxed);
    NoteWatched();
    g_wait_end_hook.store(&OnWaitEnd, std::memory_order_release);
  } else if (now - last_ns >= late_ns && now - last_ns < kLateMaxNs && lines < kLateLines) {
    const std::string waits = g_long_waits.Describe(last_ns, now);
    REXLOG_INFO("[late frame] {:.0f} ms{}{}", double(now - last_ns) * 1e-6,
                waits.empty() ? ": no wait that ended in it covers a third of it" : waits,
                ++lines == kLateLines ? " (the last one logged)" : "");
  }
  last_ns = now;
}

[[gnu::cold, gnu::noinline]] void LogWaitTrace() {  // (port 1499: once a run, not in WaitTraceSwap's frame)
  const std::vector<WaitTraceEvent> events = g_wait_trace.Take();
  REXLOG_INFO("[wait_trace] {} events of {}: start and length (us), thread, its CPU time (us), what, guest callers, handle",
              events.size(), g_wait_trace.added());
  for (const WaitTraceEvent& e : events)
    REXLOG_INFO("[wait_trace] {:8} {:7} t{:X} {:8} {} {:08X} <- {:08X} <- {:08X} h{:08X}",
                (int64_t(e.start_ns) - int64_t(g_wait_trace.from())) / 1000, (e.end_ns - e.start_ns) / 1000, e.thread,
                e.cpu_ns / 1000, e.what, e.guest[0], e.guest[1], e.guest[2], e.handle);
  REXLOG_INFO("[wait_trace] end");
}
}  // namespace

#if defined(__SWITCH__)
REX_IN_PROGRAM constinit std::atomic<bool> g_wait_trace_watched{false};  // port 1697
#else
bool WaitTraceOpen() { return g_wait_trace.open() || g_long_ns.load(std::memory_order_relaxed) != 0; }
#endif

void WaitTraceMark(const char* what, uint64_t start_ns) {
  if (const uint64_t least = g_long_ns.load(std::memory_order_relaxed); least && NowNs() - start_ns >= least) [[unlikely]] {
    LongWait l;  // port 1315
    l.start_ns = start_ns;
    l.what = what;
    uint32_t callers[5] = {};
    WaitGuestCallers(callers);
    for (int i = 0; i < 3; ++i) l.guest[i] = callers[i];
    KeepLong(l);
  }
  if (!g_wait_trace.open()) [[likely]]
    return;
  WaitTraceEvent e;
  e.start_ns = start_ns;
  e.end_ns = NowNs();
  e.cpu_ns = ThreadCpuNs();
  e.thread = ThisHostThread();
  uint32_t guest[5] = {};
  WaitGuestCallers(guest);
  for (int i = 0; i < 3; ++i) e.guest[i] = guest[i];
  e.what = what;
  g_wait_trace.Add(e);
}

void WaitTraceSwap() {  // the swapping thread alone
  const bool late_on = REXCVAR_GET(renut_late_frame_waits_ms) > 0;  // port 1315 (port 1697: kInitOnly, both: read as they are)
  if (late_on) [[unlikely]]
    LateFrame(NowNs());
  const int32_t at_s = REXCVAR_GET(renut_wait_trace_s);
  if (at_s <= 0) [[likely]]
    return;
  static uint64_t first_ns = 0;
  static int state = 0;  // 0 before the window, 1 open, 2 closed (a frame for the last writers), 3 logged
  const uint64_t now = NowNs();
  if (!first_ns) {
    first_ns = now;
    TurnOn(true, false);  // the waits' notes: their callers and starts
  }
  if (state == 0 && now - first_ns >= uint64_t(at_s) * 1'000'000'000) {
    g_wait_trace.Open(now);
    NoteWatched();
    g_wait_end_hook.store(&OnWaitEnd, std::memory_order_release);
    state = 1;
  } else if (state == 1 && now - g_wait_trace.from() >= kTraceWindowNs) {
    g_wait_trace.Close();
    NoteWatched();
    if (!late_on) g_wait_end_hook.store(nullptr, std::memory_order_release);
    state = 2;
  } else if (state == 2) {
    state = 3;
    LogWaitTrace();
  }
  WaitTraceMark("swap", now);
}

}  // namespace rex::system::waitreg

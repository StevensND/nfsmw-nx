/**
 * @file        rex/system/wait_trace.h
 * @brief       Port 1185 (mf2_nx, MasaGratoR, 2026-12-17: its wait trace; here on the stall watchdog's wait
 *              notes, port 167's, and without its file trigger, 2026-12-26): one second of the guest's waits in the log, with the frame's marks, so
 *              that what a frame waits for, in which order, and how long each thread runs between two waits, can be read.
 *
 * renut_wait_trace_s = N: from the first swap N seconds after the game's first one, for one second. With the key at 0 nothing
 * runs but one test a swap. The threads write without a lock; the window is read a frame after it was closed.
 */
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>
#include <rex/cold_sort.h>  // port 1499
#include <rex/hot_data.h>  // port 1697

namespace rex::system::waitreg {

struct WaitTraceEvent {
  uint64_t start_ns = 0, end_ns = 0;
  uint64_t cpu_ns = 0;  // the thread's CPU time at the wait's end: the difference of two is what it ran between them
  uint32_t thread = 0;    // the host thread (WaitView::host_thread's kind)
  uint32_t guest[3] = {};  // the guest LR and two callers above it
  uint32_t handle = 0;     // the (first) object's handle
  const char* what = nullptr;  // a literal
};

class WaitTraceRing {
 public:
  static constexpr uint32_t kMax = 16384;

  bool open() const { return open_.load(std::memory_order_relaxed); }
  void Open(uint64_t now) {  // one thread opens, closes and takes
    if (!slots_) slots_ = std::make_unique<Slot[]>(kMax);
    from_ = now;
    open_.store(true, std::memory_order_release);
  }
  void Close() { open_.store(false, std::memory_order_relaxed); }
  uint64_t from() const { return from_; }
  uint32_t added() const { return count_.load(std::memory_order_relaxed); }

  void Add(const WaitTraceEvent& e) {
    if (!open_.load(std::memory_order_acquire)) return;
    const uint32_t i = count_.fetch_add(1, std::memory_order_relaxed);
    if (i >= kMax) return;
    slots_[i].event = e;
    slots_[i].written.store(true, std::memory_order_release);
  }
  // The events whole by now, by their start. A thread still writing one leaves it out.
  std::vector<WaitTraceEvent> Take() const {
    std::vector<WaitTraceEvent> out;
    for (uint32_t i = 0; slots_ && i < std::min(added(), kMax); ++i)
      if (slots_[i].written.load(std::memory_order_acquire)) out.push_back(slots_[i].event);
    rex::ColdStableSort(out.begin(), out.end(),
                        [](const WaitTraceEvent& a, const WaitTraceEvent& b) { return a.start_ns < b.start_ns; });
    return out;
  }

 private:
  struct Slot {
    WaitTraceEvent event;
    std::atomic<bool> written{false};
  };
  std::unique_ptr<Slot[]> slots_;
  std::atomic<uint32_t> count_{0};
  std::atomic<bool> open_{false};
  uint64_t from_ = 0;
};

// wait_trace.cpp. A stretch of the calling thread's own (from start_ns, NowNs' clock, to now), nothing while no window is
// open and no late frame is looked for (port 1315, renut_late_frame_waits_ms: long_waits.h); the guest's swap, which opens, closes and logs the window; and the calling thread's CPU time (0 where not known).
#if defined(__SWITCH__)
// Port 1697 (host code round, 2026-12-27): one byte that says both, looked at in line: every span and every wait of the render thread was a
// call that looked at two places, to learn that nobody traces.
REX_IN_PROGRAM extern std::atomic<bool> g_wait_trace_watched;
[[gnu::always_inline]] inline bool WaitTraceOpen() { return LoadPlain(g_wait_trace_watched); }
#else
bool WaitTraceOpen();
#endif
void WaitTraceMark(const char* what, uint64_t start_ns);
void WaitTraceSwap();
uint64_t ThreadCpuNs();
uint64_t NowNs();  // wait_registry.h

struct WaitTraceSpan {  // the time from here to the end of the block
  const char* what;
  uint64_t start_ns;
  explicit WaitTraceSpan(const char* w) : what(w), start_ns(0) {
    if (WaitTraceOpen()) [[unlikely]] start_ns = NowNs();
  }
  ~WaitTraceSpan() {
    if (start_ns) [[unlikely]] WaitTraceMark(what, start_ns);
  }
  WaitTraceSpan(const WaitTraceSpan&) = delete;
  WaitTraceSpan& operator=(const WaitTraceSpan&) = delete;
};

}  // namespace rex::system::waitreg

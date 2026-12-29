// Frame latency probe (rex/frame_latency.h). banjo-nx 2026-10-19: from futari-nx (the user's port), without the
// display vsync and trace parts, with the late input hook.
#include <rex/frame_latency.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#include <type_traits>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/helper_rest.h>  // port 1733
#include <rex/late_input_rule.h>  // port 2041
#include <rex/logging.h>
#include <rex/sys_counters.h>  // port 1696: ReportIsWritten

REXCVAR_DEFINE_BOOL(input_late_read_own_clock, true, "Input",
                    "banjo_late_input: the pad is read at once, not late, by a thread that is not the one that swaps and that comes by more often "
                    "than the frames do: it ticks by a clock of its own, and a delay there would slow the game down (Sonic 4, 2014 FIFA World Cup "
                    "Brazil). Judged while the game runs. false: every reader is put off, as before (port 2041)");

namespace rex::latency {
constinit PerFrame g_per_frame;
namespace {

// Port 2041: the rule's state is the swapping thread's; the reader asks g_own_clock and says how long it slept.
constinit OwnClockRule g_clock_rule;
std::atomic<bool> g_own_clock{false};
std::atomic<uint32_t> g_slept_us{0}, g_slept_until_us{0};
std::atomic<uint32_t> g_read_at_once{0};  // frames whose delay was left out (Report)

uint64_t Now() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

// The frames in flight, by the ordinal of the Swap that ends them (1-based). Far more than can be in flight.
constexpr uint32_t kFrames = 64;
struct Frame {
  std::atomic<uint64_t> ordinal{0};
  std::atomic<uint64_t> input{0};
  std::atomic<uint64_t> swap{0};
};
Frame g_frames[kFrames];

PerFrame& g = g_per_frame;  // (frame_latency.h)

uint64_t ThisThread() {
  const std::thread::id id = std::this_thread::get_id();
  static_assert(sizeof(id) <= sizeof(uint64_t) && std::is_trivially_copyable_v<std::thread::id>);
  uint64_t v = 0;
  std::memcpy(&v, &id, sizeof(id));
  return v;
}

struct Sum {
  uint64_t n = 0;
  double total = 0;
  double max = 0;
  void Add(double ms) {
    ++n;
    total += ms;
    if (ms > max) max = ms;
  }
  double Mean() const { return n ? total / double(n) : 0.0; }
};

// Once per frame at the present: a mutex is cheap enough there.
std::mutex g_mutex;
Sum g_input_swap, g_swap_present, g_input_present;
Sum g_input_gpu;  // banjo-nx (2026-10-20): input -> the GPU finished the frame (NoteGpuDone)

double Ms(uint64_t from, uint64_t to) { return to > from ? double(to - from) / 1e6 : 0.0; }

}  // namespace

void NoteInputRead() {
  const uint64_t frame = g.swaps.load(std::memory_order_relaxed) + 1;
  if (g.input_frame.load(std::memory_order_relaxed) == frame) return;  // not the frame's first read
  g.input_frame.store(frame, std::memory_order_relaxed);
  if (!syscount::ReportIsWritten()) return;  // port 1696: the times below, and the sums made of them, are the report's alone
  (ThisThread() == g.swap_thread.load(std::memory_order_relaxed) ? g.read_same : g.read_other)
      .fetch_add(1, std::memory_order_relaxed);
  Frame& f = g_frames[frame % kFrames];
  f.ordinal.store(0, std::memory_order_relaxed);
  f.swap.store(0, std::memory_order_relaxed);
  f.input.store(Now(), std::memory_order_relaxed);
  f.ordinal.store(frame, std::memory_order_release);
}

void NoteGuestSwap() {
  const uint64_t frame = g.swaps.fetch_add(1, std::memory_order_relaxed) + 1;
  const bool delays = g.delay_fn.load(std::memory_order_relaxed) != nullptr;
  if (delays) {  // port 2041
    const bool own = g_clock_rule.Frame(g.visits.exchange(0, std::memory_order_relaxed), g_slept_us.exchange(0, std::memory_order_relaxed)) &&
                     REXCVAR_GET(input_late_read_own_clock);
    if (own != g_own_clock.load(std::memory_order_relaxed)) {
      g_own_clock.store(own, std::memory_order_relaxed);
      static uint32_t told = 0;
      if (own && told++ < 4)
        REXLOG_INFO("[input] the pad's reader comes by more often than the frames do: read at once if it is not the thread that swaps "
                    "(input_late_read_own_clock)");
    }
  }
  if (delays || syscount::ReportIsWritten()) g.swap_thread.store(ThisThread(), std::memory_order_relaxed);
  if (!syscount::ReportIsWritten()) return;  // port 1696
  Frame& f = g_frames[frame % kFrames];
  if (f.ordinal.load(std::memory_order_acquire) == frame) f.swap.store(Now(), std::memory_order_release);
}

void NoteReadTime() {
  const uint32_t now = uint32_t(Now() / 1000);  // (its difference is what counts: it may wrap)
  if (OwnClockRule::NewVisit(now, g.last_read_us.load(std::memory_order_relaxed), g_slept_until_us.load(std::memory_order_relaxed)))
    g.visits.fetch_add(1, std::memory_order_relaxed);
  g.last_read_us.store(now, std::memory_order_relaxed);
}

uint64_t SwapCount() { return g.swaps.load(std::memory_order_acquire); }

uint64_t InputTimeOf(uint64_t swap) {
  const Frame& f = g_frames[swap % kFrames];
  if (f.ordinal.load(std::memory_order_acquire) != swap) return 0;
  return f.input.load(std::memory_order_relaxed);
}

void NotePresented(uint64_t swap) {
  if (!syscount::ReportIsWritten()) return;  // port 1696
  const uint64_t now = Now();
  Frame& f = g_frames[swap % kFrames];
  if (f.ordinal.load(std::memory_order_acquire) != swap) return;
  const uint64_t input = f.input.load(std::memory_order_relaxed);
  const uint64_t at_swap = f.swap.load(std::memory_order_acquire);
  if (!input || !at_swap) return;
  std::lock_guard lock(g_mutex);
  g_input_swap.Add(Ms(input, at_swap));
  g_swap_present.Add(Ms(at_swap, now));
  g_input_present.Add(Ms(input, now));
}

void NoteGpuDone(uint64_t swap) {
  if (!syscount::ReportIsWritten()) return;  // port 1696
  const uint64_t now = Now();
  const Frame& f = g_frames[swap % kFrames];
  if (!swap || f.ordinal.load(std::memory_order_acquire) != swap) return;
  const uint64_t input = f.input.load(std::memory_order_relaxed);
  if (!input) return;
  std::lock_guard lock(g_mutex);
  g_input_gpu.Add(Ms(input, now));
}

std::string Report() {
  std::lock_guard lock(g_mutex);
  if (!g_input_present.n) return {};
  std::string line = fmt::format(
      "input -> swap {:.1f} ms (max {:.1f}), swap -> present {:.1f} (max {:.1f}), input -> present {:.1f} (max "
      "{:.1f}); {} frames",
      g_input_swap.Mean(), g_input_swap.max, g_swap_present.Mean(), g_swap_present.max, g_input_present.Mean(),
      g_input_present.max, g_input_present.n);
  // banjo-nx (2026-10-20): what the display can show first: the frame's GPU work done (seen within a few ms).
  if (g_input_gpu.n)
    line += fmt::format("; input -> GPU done {:.1f} ms (max {:.1f}, {} frames)", g_input_gpu.Mean(), g_input_gpu.max,
                        g_input_gpu.n);
  line += fmt::format("; first reads on the swapping thread {}, on another {}",
                      g.read_same.exchange(0, std::memory_order_relaxed),
                      g.read_other.exchange(0, std::memory_order_relaxed));
  if (const uint32_t n = g_read_at_once.exchange(0, std::memory_order_relaxed))
    line += fmt::format("; {} not put off: the reader has its own clock (input_late_read_own_clock)", n);
  g_input_swap = g_swap_present = g_input_present = g_input_gpu = Sum{};
  return line;
}

void SetFrameReadDelayFunction(FrameReadDelayFunction fn) { g.delay_fn.store(fn, std::memory_order_release); }

void BeforeInputRead() {
  const FrameReadDelayFunction fn = g.delay_fn.load(std::memory_order_acquire);
  if (!fn) return;
  const uint64_t frame = g.swaps.load(std::memory_order_relaxed) + 1;
  uint64_t seen = g.delayed_frame.load(std::memory_order_relaxed);
  if (seen == frame || !g.delayed_frame.compare_exchange_strong(seen, frame, std::memory_order_relaxed)) return;
  if (g_own_clock.load(std::memory_order_relaxed) && ThisThread() != g.swap_thread.load(std::memory_order_relaxed)) [[unlikely]] {
    g_read_at_once.fetch_add(1, std::memory_order_relaxed);  // port 2041
    return;
  }
  if (const uint32_t us = fn()) {
    g_slept_us.store(us, std::memory_order_relaxed);  // port 2041: this frame's visits may be slept through
    const rex::helper_rest::Blocked blocked;  // port 1733
    std::this_thread::sleep_for(std::chrono::microseconds(us));
    g_slept_until_us.store(uint32_t(Now() / 1000), std::memory_order_relaxed);
  }
}

}  // namespace rex::latency

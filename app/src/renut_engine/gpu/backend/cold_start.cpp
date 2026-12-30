// Ports 1562 and 1564 (memory round 3, 2026-12-27): see cold_start.h and cold_start_rule.h.
#include "renut_engine/gpu/backend/cold_start.h"

#include "renut_engine/gpu/backend/cold_start_rule.h"

#include <atomic>
#include <chrono>

#include <fmt/format.h>
#include <rex/cvar.h>

#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/render/draw.h"

// Port 1592 (2026-12-27): off (1000 was measured). Console (Katamari's hub, HC15, 25 halves of 4 s, the reports' time taken out by a fit): the
// render thread -0.014 +- 0.019 ms a frame, main and all threads unchanged: nothing shown for the burst's ~32 us a frame.
REXCVAR_DEFINE_INT32(renut_cold_start_us, 0, "Renut",
                     "Renut's render thread (Switch): after a wait of this many microseconds or more it asks for its own code, "
                     "switches and stack in one burst: the other cores' work has pushed them out of the shared L2 meanwhile, and "
                     "they came back a line at a time. Prefetches only. 0: off. In-run A/B 657")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_cold_start_parts, 15, "Renut",
                     "What renut_cold_start_us asks for: 1 the code (app/config/frame_code.txt), 2 the switches "
                     "(app/config/hot_data.txt, its groups read and renut render), 4 the stack, 8 the draws' own state (what "
                     "the last draw left: too large for the switches' list); 15: all four")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1584 (2026-12-27): off. Console (Katamari's hub, 41 pairs of 4 s, with renut_stage_objects_ahead): the stage's thread +0.010 ms a frame
// (+3 %; higher in 26 pairs, lower in 2), nothing else changed: the burst's own 7 to 9 us a frame did not come back.
REXCVAR_DEFINE_BOOL(renut_stage_cold_start, false, "Renut",
                    "Renut's deko3d command stage (Switch): its thread asks for its own code, switches and stack in one burst as it "
                    "goes on after a long wait (renut_cold_start_us, 0: neither thread). Prefetches only. In-run A/B 659")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__SWITCH__)
// tools/hot_data_ld.py's blocks in the linked program; a build without them (no Python at the configure, a BOLT or a pinned
// layout) has none of these names, and a hidden weak name nobody defines is 0 (one that is not hidden is left to libnx's start
// code, which adds the program's own address to it).
extern "C" {
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_renut_render_start[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_renut_render_end[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_renut_stage_start[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_renut_stage_end[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_clear_start[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_clear_end[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_resolve_start[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_resolve_end[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_colour_start[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_colour_end[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_depth_start[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_depth_end[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_kick_start[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_kick_end[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_tiles_start[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_code_pass_tiles_end[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_hot_read_start[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_hot_read_end[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_hot_renut_render_start[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_hot_renut_render_end[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_hot_renut_stage_start[];
[[gnu::weak, gnu::visibility("hidden")]] extern const char __rex_hot_renut_stage_end[];
}
#endif

REXCVAR_DEFINE_BOOL(renut_direct_pass_code, true, "Renut",
                    "Renut's renderer without a render thread (renut_direct) on the Switch: the code of a clear, a resolve, a kick and the tiles is asked "
                    "for in one burst as the game calls them, some time before it runs. Prefetches only. In-run A/B 1293")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu::cold_start {

int32_t g_least_us = 0;
int32_t g_stage_least_us = 0;

namespace {
// The per-draw chain of calls below the loop (RunRingDraws to FillTextures and what it calls) takes about 5.2 KB of stack.
constexpr size_t kStackDepth = 6 * 1024;
constexpr size_t kStageStackDepth = 3 * 1024;  // (Worker, Play, a command's function, deko3d's below it)
constexpr int kParts = 4;     // code, switches read by all, the thread's own, stack
constexpr int kOwn = 12;      // and the draws' own state (ForDrawOwnData)
struct Burst {
  Span spans[kParts + kOwn];  // written once by SetLoopFrame or SetStageFrame, on the burst's own thread
  // (written by that thread, read and reset by the report's: a count may be lost to a reset)
  std::atomic<uint64_t> times{0}, lines{0}, ns{0};
  std::atomic<bool> set{false};  // the spans and the least wait are written: the report's thread may read them

  void Ask() {
    const auto from = std::chrono::steady_clock::now();
    size_t n = 0;
    for (const Span &s : spans)
      n += AskSpan(s, [](uintptr_t line) { __builtin_prefetch(reinterpret_cast<const void *>(line), 0, 2); });  // into the L2
    times.fetch_add(1, std::memory_order_relaxed);
    lines.fetch_add(n, std::memory_order_relaxed);
    ns.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - from).count()),
                 std::memory_order_relaxed);
  }
  std::string Said() {
    const uint64_t t = times.exchange(0, std::memory_order_relaxed), l = lines.exchange(0, std::memory_order_relaxed),
                   w = ns.exchange(0, std::memory_order_relaxed);
    size_t in[kParts], own = 0;
    for (int i = 0; i < kParts; ++i)
      in[i] = AskSpan(spans[i], [](uintptr_t) {});
    for (int i = kParts; i < kParts + kOwn; ++i)
      own += AskSpan(spans[i], [](uintptr_t) {});
    return fmt::format("{} long waits, {:.0f} lines and {:.1f} us each time ({} of code, {} and {} of switches, {} of stack, {} of the "
                       "draws' state)",
                       t, t ? double(l) / double(t) : 0.0, t ? double(w) / 1000.0 / double(t) : 0.0, in[0], in[1], in[2], in[3], own);
  }
};
Burst g_render, g_stage;
#if defined(__SWITCH__)
Span Between(const char *a, const char *b) { return {reinterpret_cast<uintptr_t>(a), reinterpret_cast<uintptr_t>(b)}; }
#endif
}  // namespace

void SetLoopFrame(const void *frame) {
#if defined(__SWITCH__)
  const int32_t parts = REXCVAR_GET(renut_cold_start_parts);
  if (parts & 1)
    g_render.spans[0] = Between(__rex_code_renut_render_start, __rex_code_renut_render_end);
  if (parts & 2) {
    g_render.spans[1] = Between(__rex_hot_read_start, __rex_hot_read_end);
    g_render.spans[2] = Between(__rex_hot_renut_render_start, __rex_hot_renut_render_end);
  }
  if (parts & 4)
    g_render.spans[3] = StackSpan(reinterpret_cast<uintptr_t>(frame), kStackDepth);
  if (parts & 8) {
    static int own = 0;
    ForDrawOwnData([](const void *p, size_t bytes) {
      if (own < kOwn)
        g_render.spans[kParts + own++] = {reinterpret_cast<uintptr_t>(p), reinterpret_cast<uintptr_t>(p) + bytes};
    });
  }
  g_least_us = REXCVAR_GET(renut_cold_start_us);
  g_render.set.store(true, std::memory_order_release);
#else
  (void)frame;  // (the PC's caches hold a frame's work: nothing to ask for)
#endif
}

void SetStageFrame(const void *frame) {
#if defined(__SWITCH__)
  const int32_t parts = REXCVAR_GET(renut_cold_start_parts);
  if (parts & 1)
    g_stage.spans[0] = Between(__rex_code_renut_stage_start, __rex_code_renut_stage_end);
  if (parts & 2) {
    g_stage.spans[1] = Between(__rex_hot_read_start, __rex_hot_read_end);
    g_stage.spans[2] = Between(__rex_hot_renut_stage_start, __rex_hot_renut_stage_end);
  }
  if (parts & 4)
    g_stage.spans[3] = StackSpan(reinterpret_cast<uintptr_t>(frame), kStageStackDepth);
  g_stage_least_us = REXCVAR_GET(renut_stage_cold_start) ? REXCVAR_GET(renut_cold_start_us) : 0;
  g_stage.set.store(true, std::memory_order_release);
#else
  (void)frame;
#endif
}

[[gnu::noinline]] void AskAll() {
  if (banjo::renut_gpu::g_ab_off_plain != 657)
    g_render.Ask();
}

[[gnu::noinline]] void AskStage() {  // (the command stage's thread: the switch it can read is the atomic one)
  if (banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 659)
    g_stage.Ask();
}

// Port 1889.
#if defined(__SWITCH__)
constinit PassCode g_pass_code;
[[gnu::noinline]] static void AskPassLines(uint32_t at) {
  g_pass_code.AskFor(reinterpret_cast<uintptr_t>(__rex_code_pass_clear_start), at,
                     [](uintptr_t line) { __builtin_prefetch(reinterpret_cast<const void *>(line), 0, 2); });  // into the L2
}
[[gnu::always_inline]] static inline uint32_t Counter() {
  uint64_t t;
  __asm__ volatile("mrs %0, cntpct_el0" : "=r"(t));
  return uint32_t(t);
}
#endif
void SetPassCode([[maybe_unused]] bool direct) {
#if defined(__SWITCH__)
  static const bool key = REXCVAR_GET(renut_direct_pass_code);
  static int8_t was = 0;
  const bool on = direct && key && banjo::renut_gpu::g_ab_off_plain != 1293;
  if (was == int8_t(on)) [[likely]]
    return;
  was = int8_t(on);
  const char *const ends[uint32_t(Pass::kCount)][2] = {
      {__rex_code_pass_clear_start, __rex_code_pass_clear_end},   {__rex_code_pass_resolve_start, __rex_code_pass_resolve_end},
      {__rex_code_pass_colour_start, __rex_code_pass_colour_end}, {__rex_code_pass_depth_start, __rex_code_pass_depth_end},
      {__rex_code_pass_kick_start, __rex_code_pass_kick_end},     {__rex_code_pass_tiles_start, __rex_code_pass_tiles_end}};
  const uintptr_t base = reinterpret_cast<uintptr_t>(__rex_code_pass_clear_start);  // (0: a build without the blocks)
  for (uint32_t i = 0; i < uint32_t(Pass::kCount); ++i)
    g_pass_code.of[i].at.store(on && base ? PassCode::Place(base, Between(ends[i][0], ends[i][1])) : 0, std::memory_order_relaxed);
#endif
}
void AskPass([[maybe_unused]] Pass pass) {
#if defined(__SWITCH__)
  if (const uint32_t at = g_pass_code.Due(pass, Counter()))
    AskPassLines(at);
#endif
}
void AskResolve([[maybe_unused]] uint32_t flags, [[maybe_unused]] bool copies) {
#if defined(__SWITCH__)
  const uint32_t now = Counter();
  const auto ask = [now](Pass pass) {
    if (const uint32_t at = g_pass_code.Due(pass, now))
      AskPassLines(at);
  };
  ask(Pass::kResolve);
  if (copies)
    ask((flags & 7u) == 4u ? Pass::kDepth : Pass::kColour);
  if (flags & 0x300u)
    ask(Pass::kClear);
#endif
}

std::string Report() {
  std::string out;
#if defined(__SWITCH__)
  if (const uint32_t times = g_pass_code.times.exchange(0, std::memory_order_relaxed))
    out = fmt::format("the passes' code asked for ahead (renut_direct_pass_code, A/B 1293): {} times, {} lines", times,
                      g_pass_code.lines.exchange(0, std::memory_order_relaxed));
#endif
  if (g_render.set.load(std::memory_order_acquire) && g_least_us > 0)
    out += fmt::format("{}cold start (renut_cold_start_us {}, A/B 657): the render thread asked for its own lines after {}", out.empty() ? "" : "; ",
                       g_least_us, g_render.Said());
  if (g_stage.set.load(std::memory_order_acquire) && g_stage_least_us > 0)
    out += fmt::format("{} the command stage (renut_stage_cold_start, A/B 659) after {}", out.empty() ? "cold start:" : ";", g_stage.Said());
  return out;
}

}  // namespace renut::gpu::cold_start

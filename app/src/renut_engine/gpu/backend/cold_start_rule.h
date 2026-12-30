// Port 1562 (memory round 3, 2026-12-27; renut_cold_start_us, A/B 657): what the render thread asks for as it goes on after a
// long wait.
//
// With the frame limited by the GPU or the display the render thread does a frame's work in one burst and then sleeps (Beautiful
// Katamari's hub, console log: 3.3 ms of work, then 12.6 ms in one wait for the display's next image). A line lives about
// 2.3 ms in the 2 MB L2 the four cores share (console probe), so nothing the thread uses is left there: its code, its
// switches and its stack came back one line at a time, each a trip to the memory (414 ns in play, console) the thread stood
// still for. Asked for together they cost 22.8 ns each (console probe: a burst of prefetches into the L2).
//
// This header is the choice of the lines, without the machine's part, so that tools/tests/cold_start_test.py can run it.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace renut::gpu::cold_start {

constexpr uintptr_t kLine = 64;
// At most this many lines of one span: a list that caught too much of the program (a wrong pattern) must not cost a frame
// more than about 0.1 ms.
constexpr size_t kMostLines = 4096;

struct Span {
  uintptr_t begin = 0, end = 0;  // [begin, end); 0 or end <= begin: nothing
};

// The lines of a span, first to last, each once; the number of them.
template <typename Ask>
inline size_t AskSpan(const Span &s, Ask &&ask) {
  if (!s.begin || s.end <= s.begin)
    return 0;
  const uintptr_t first = s.begin & ~(kLine - 1);
  size_t n = size_t((s.end - first + kLine - 1) / kLine);
  if (n > kMostLines)
    n = kMostLines;
  for (size_t i = 0; i < n; ++i)
    ask(first + i * kLine);
  return n;
}

// The part of the stack a frame's work uses: from a little above the frame of the thread's loop down to its deepest usual
// call ('depth' bytes; more is harmless, less leaves lines out).
inline Span StackSpan(uintptr_t loop_frame, size_t depth) {
  if (loop_frame <= depth)
    return {};
  return {loop_frame - depth, loop_frame + kLine};
}

// Port 1889 (2026-12-28; renut_direct_pass_code, A/B 1293): without a render thread the code of a clear or a resolve runs among the game's own, some
// eight times a frame, and part of it has left the L2 each time: of the samples in it 60 % stood at a line's first instruction or at a jump's
// target, where 19 % would by chance (Beautiful Katamari's hub and levels, console). But a held pass runs a good deal after it is written down
// (with its row), a kick runs the held row first, and BeginTiling sends its tiles behind it: their code is asked for at that moment, all lines in one
// burst, and comes while the thread does something else. What each runs stands together in .text, a block each (app/config/frame_code.txt "[pass ...]").
enum class Pass : uint8_t { kClear, kResolve, kColour, kDepth, kKick, kTiles, kCount };  // (kColour, kDepth: what a resolve of the one or the other runs besides)
struct alignas(kLine) PassCode {
  static constexpr uint32_t kFresh = 3840;  // asked for so lately (0.2 ms of the system's counter), it is in the L2 still
  static constexpr uint32_t kLineBits = 12;
  struct Block {
    std::atomic<uint32_t> at{0};    // its first line from the first block's << 12 | its lines; 0: not asked for
    std::atomic<uint32_t> last{0};  // the counter when it was
  } of[uint32_t(Pass::kCount)];
  std::atomic<uint32_t> times{0}, lines{0};  // the 10 s line's

  static constexpr uint32_t Place(uintptr_t base, const Span &s) {
    if (!s.begin || s.end <= s.begin || s.begin < base)
      return 0;
    const uintptr_t first = (s.begin - base) / kLine, n = (s.end - (s.begin & ~(kLine - 1)) + kLine - 1) / kLine;
    return first >> (32 - kLineBits) || n >> kLineBits ? 0 : uint32_t(first << kLineBits | n);
  }
  // The block to ask for now ('at'), or 0. (Other threads may be here too: then one asks twice or not, which is no harm.)
  uint32_t Due(Pass pass, uint32_t now) {
    Block &b = of[uint32_t(pass)];
    const uint32_t at = b.at.load(std::memory_order_relaxed);
    if (!at || now - b.last.load(std::memory_order_relaxed) < kFresh)
      return 0;
    b.last.store(now, std::memory_order_relaxed);
    return at;
  }
  template <typename Ask>
  void AskFor(uintptr_t base, uint32_t at, Ask &&ask) {
    uintptr_t line = (base & ~(kLine - 1)) + uintptr_t(at >> kLineBits) * kLine;
    const uint32_t n = at & ((1u << kLineBits) - 1);
    for (const uintptr_t end = line + n * kLine; line != end; line += kLine)
      ask(line);
    times.store(times.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    lines.store(lines.load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
  }
};
static_assert(sizeof(PassCode) == kLine);

// Whether a wait was long enough for the thread's lines to be gone. 'least_us' 0: never (the key's off).
inline bool WasLong(int64_t waited_ns, int32_t least_us) {
  return least_us > 0 && waited_ns >= int64_t(least_us) * 1000;
}

}  // namespace renut::gpu::cold_start

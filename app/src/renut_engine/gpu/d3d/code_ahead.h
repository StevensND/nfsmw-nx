/**
 * @file    gpu/d3d/code_ahead.h
 * @brief   Port 1720 (speed round, 2026-12-27; renut_code_ahead, A/B 1142): the code of the drawing thread's seldom
 *          Direct3D calls is asked for before the call. A pass's setters, Clear, Resolve, KickOff and Swap run a few times a frame
 *          each. They have little to do; what they cost is their own code, which left the L2 since they last ran: 0.16 ms a frame
 *          in Beautiful Katamari's hub and 0.20 in a level (console samples), half of it at the first instruction of a line, of a
 *          function or of a block jumped to. A frame makes these calls in the last frame's order, so each call asks for the code
 *          of the one some calls further on (into the L2: a line of code is a line of memory there). Hints only: a wrong guess
 *          fetches lines nobody runs.
 *
 * The rule (CodeOrder) is plain C++, checked by tools/tests/code_ahead_test.cpp.
 */
#pragma once

#include <cstdint>
#include <cstring>

namespace renut::gpu::native {

enum class CodeSite : uint8_t { kNone, kTarget, kDepth, kSurface, kViewport, kPredication, kClear, kResolve, kKick, kSwap, kCount };

// The calls of a frame and of the one before, by number.
struct CodeOrder {
  static constexpr uint32_t kCalls = 248;   // a frame's noted calls: more are not noted
  static constexpr uint32_t kAhead = 3;     // how many calls further on the code asked for is
  static constexpr uint32_t kSearch = 32;   // how far a place that is lost is looked for, on and back
  static constexpr uint32_t kFront = 4, kEnd = 36;  // zeros before and behind a list: no call has the number 0
  static constexpr uint64_t kOnes = 0x111111111111ull;
  static_assert(uint32_t(CodeSite::kCount) <= 16 && kEnd >= kSearch + kAhead + 1);

  uint32_t read = kFront, write = kFront, cur = 0;
  uint32_t last_calls = 0;  // the last four calls of this frame, the newest on top: as they lie in a list
  bool on = false;
  uint64_t recent = 0;  // the last calls made and asked for, four bits each: their code is in the L2 still
  alignas(64) uint8_t list[2][kFront + kCalls + kEnd] = {};

  // Is 'site' one of the last twelve?
  static constexpr bool Among(uint64_t recent, uint32_t site) {
    const uint64_t other = (recent & (15 * kOnes)) ^ (site * kOnes);  // four 0 bits where it is
    return ((other - kOnes) & ~other & (8 * kOnes)) != 0;
  }
  // Do the last three calls end at 'at'? (There are so few different calls that one alone says nothing of the place.)
  [[gnu::always_inline]] bool Here(const uint8_t *at) const {
    uint32_t there;
    std::memcpy(&there, at - 3, 4);
    return (there ^ last_calls) >> 8 == 0;
  }
  // The place nearest to the one due where the last three calls stand; 0: none.
  [[gnu::noinline]] uint32_t Find(const uint8_t *last) const {
    for (uint32_t k = 1; k <= kSearch; ++k) {
      if (read + k < kFront + kCalls + kEnd && Here(last + read + k))
        return read + k;
      if (read >= kFront + k && Here(last + read - k))
        return read - k;
    }
    return 0;
  }

  // The call 'site' (not 0) begins: 'ask' is given the number of each call whose code is wanted now. Port 1887: the number of the one whose turn
  // it will be at the next Step, if the frame goes on as the last did (0: none, or the place is lost).
  template <class Ask>
  [[gnu::always_inline]] uint32_t Step(uint32_t site, Ask &&ask) {
    list[cur][write] = uint8_t(site);
    write += write < kFront + kCalls - 1;
    recent = recent << 4 | site;
    last_calls = last_calls >> 8 | site << 24;
    const uint8_t *const last = list[cur ^ 1];
    uint32_t at = read, from = kAhead - 1;
    if (!Here(last + at) || at == kFront) [[unlikely]] {  // lost, or the frame's first: all that come are asked for
      if (!Here(last + at) && !(at = Find(last)))
        return 0;  // (the place stays: three calls that go as they did find it again)
      from = 0;
    }
    read = ++at;
    for (uint32_t k = from; k < kAhead; ++k)
      if (const uint32_t next = last[at + k]; next && !Among(recent, next)) {
        recent = recent << 4 | next;
        ask(next);
      }
    return last[at + kAhead];
  }
  // The frame ends (the Swap, after its own Step).
  void Frame() {
    std::memset(&list[cur][write], 0, kEnd);
    cur ^= 1;
    read = write = kFront;
    last_calls = 0;
    recent = 0;  // (the wait for the display follows: nothing of this frame is in the cache at the next one's start)
  }
};

// What a call runs: up to eight pieces, each the address of its first line with the count of lines in the low six bits.
struct alignas(64) CodePieces {
  uintptr_t piece[8] = {};
};
struct CodeAhead {
  CodeOrder order;
  CodePieces of[uint32_t(CodeSite::kCount)];
};
extern CodeAhead g_code_ahead;  // d3d_native_state.cpp

// A piece of a call's code, named where its function is (before main: nothing else writes the table).
struct CodePiece {
  CodePiece(CodeSite site, uintptr_t at, uint32_t lines);  // d3d_native_state.cpp; a ninth piece is left out
};
#if defined(__SWITCH__)
#define RENUT_CODE_PIECE(name, site, function, lines) \
  static const ::renut::gpu::native::CodePiece name(::renut::gpu::native::CodeSite::site, reinterpret_cast<uintptr_t>(function), lines)
#else
#define RENUT_CODE_PIECE(name, site, function, lines) static_assert(true)
#endif

void CodeAsk(CodeSite site);  // d3d_native_state.cpp
// A seldom call of the drawing thread is done (or begins, a kick and the Swap): what comes some calls on is asked for.
[[gnu::always_inline]] inline void CodeStep([[maybe_unused]] CodeSite site) {
#if defined(__SWITCH__)
  if (g_code_ahead.order.on) [[likely]]
    CodeAsk(site);
#endif
}

}  // namespace renut::gpu::native

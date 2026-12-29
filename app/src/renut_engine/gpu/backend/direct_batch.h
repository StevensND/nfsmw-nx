// Port 1823 (renut_direct_batch, 2026-12-27): draws that wait on the thread that made them, with no render thread (direct_turn.h).
//
// A draw made at once stands between two pieces of the game's code: each finds the first caches full of the other's code and data.
// Measured on the console (Katamari's hub, about 130 changes a frame): the renderer's functions cost half as much again as on a thread of
// their own, for the same work. So a plain draw is written down as for a render thread, and the thread that made it runs some of them in a row.
//
// Only the turn's holder touches the list: a draw is put there under the turn, and whoever takes the turn for anything else runs the list
// first (render_thread.cpp RunWaiting). So the draws are done before whatever was pushed after them, by any thread, and nothing that the
// game can see (a fence, a callback, a resolve, a wait for everything, a frame) comes before its draws. That a draw itself is
// done later than its call is what a render thread does to it too, and it has the same copies.
//
// Nothing of the renderer is used here: tools/tests/direct_batch_test.py runs it with many threads.
#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>

namespace renut::gpu::direct {

struct HeldDraw {
  void (*fn)(void *);
  void *arg;
  const void *prefetch1;  // its delta, asked for while the draw before it runs
  uint64_t lines;         // render_thread.cpp RunLines (port 1873: only whether it is kNarrowedImageLines is looked at)
};
static_assert(sizeof(void *) != 8 || sizeof(HeldDraw) == 32, "two draws a line");

// 'held', their number, is the turn's word (direct_turn.h Spent): its holder has that line anyway.
class HeldDraws {
public:
  static constexpr uint32_t kMost = 512;    // "a whole frame's": run when so many are held, whatever 'most' says
  static constexpr uint32_t kMuch = 32;     // port 1875: a row that has written much is full with so many (held_push.h RowHasMuch)
  static constexpr uint32_t kAtOnce = 16;   // in one hold of the renderer's lock: other threads want it too
  // True: 'most' (1 to kMost: render_thread.cpp HeldMost) are held now, so they are to be run.
  [[gnu::always_inline]] bool Put(uint32_t &held, const HeldDraw &draw, uint32_t most) {
    draws_[held] = draw;
    return ++held >= most;
  }
  // All of them, in order. 'lock' gives what is held around a few of them, 'ask' asks for a draw's lines. What a draw pushes itself is
  // left behind them all (the turn is taken), as behind a run of the render thread's.
  template <typename Lock, typename Ask>
  void Run(uint32_t &held, Lock &&lock, Ask &&ask) {
    const uint32_t n = std::exchange(held, 0);
    if (n)
      ask(draws_[0]);
    for (uint32_t at = 0; at < n;) {
      const uint32_t end = std::min(n, at + kAtOnce);
      [[maybe_unused]] const auto hold = lock();
      do {
        const HeldDraw &draw = draws_[at];
        if (++at < n) {
          ask(draws_[at]);
          __builtin_prefetch(draws_ + at + 1);  // port 1873: the entry after it (two a line), else the next look waits for it
        }
        draw.fn(draw.arg);
      } while (at < end);
    }
  }

private:
  alignas(64) HeldDraw draws_[kMost];
};

}  // namespace renut::gpu::direct

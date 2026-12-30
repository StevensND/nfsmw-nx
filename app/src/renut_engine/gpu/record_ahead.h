// Port 1594 (memory round 3, 2026-12-27; renut_stage_stream_window, A/B 648): which lines of its stream the command stage asks for.
//
// The stage walks some commands ahead of the one it plays (the peek cursor), and each header it reads there says where the next one is.
// It asked for the lines 384 and 768 bytes past the cursor: two a command, whatever the command's length, so a long command (a push of
// constants) left lines between them unasked and the next header with nothing asked for it; the wait for that header was the stage's
// largest (console samples of 2026-12-27, HC14: 58 of its 734). Here the next header is asked for first, then every line up to 'lead' bytes past the
// cursor that was not asked for yet: each line once, and none past what the render thread has handed over (it may be writing there).
// Prefetches only.
#pragma once

#include <cstdint>

namespace banjo::renut_gpu::record {

struct StreamWindow {
  static constexpr uint64_t kLine = 64;
  uint64_t asked = 0;  // the first line not asked for yet
  uint64_t end = 0;    // the end of the part of the stream that is played
  uint64_t lead = 0;

  StreamWindow(const uint8_t *p, const uint8_t *stop, uint32_t lead_bytes)
      : asked(uint64_t(uintptr_t(p)) & ~(kLine - 1)), end(uint64_t(uintptr_t(stop))), lead(lead_bytes) {}

  // The cursor stands at 'q' now: the header there is the next it reads. 'ask' takes an address (one a line).
  template <typename Ask>
  [[gnu::always_inline]] inline void Move(const uint8_t *q, Ask &&ask) {
    const uint64_t at = uint64_t(uintptr_t(q));
    if (at >= end) [[unlikely]] {  // the last header is read: what is left of its command
      for (; asked < end; asked += kLine)
        ask(asked);
      return;
    }
    ask(at);
    const uint64_t to = at + lead < end ? at + lead : end;
    for (; asked < to; asked += kLine)
      ask(asked);
  }
};

}  // namespace banjo::renut_gpu::record

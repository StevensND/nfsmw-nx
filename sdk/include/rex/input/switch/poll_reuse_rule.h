// Port 1027 (BAO-NX, 2026-12-26): a controller read moments after another one gets that one's answer (input_poll_reuse_us).
// Test: tools/tests/poll_reuse_rule_test.cpp.
#pragma once

#include <cstdint>

namespace rex::input::switchpad {

// Within one frame only (the Swap count): the first read of a frame is always a new one, which is what the late input delay
// (rex/frame_latency.h) waits for; the peer's could hand the next frame the last one's.
constexpr bool ReusePoll(int64_t now_ns, int64_t last_ns, int32_t reuse_us, uint64_t frame, uint64_t last_frame) {
  return reuse_us > 0 && last_ns != 0 && frame == last_frame && now_ns >= last_ns &&
         now_ns - last_ns < int64_t(reuse_us) * 1000;
}

}  // namespace rex::input::switchpad

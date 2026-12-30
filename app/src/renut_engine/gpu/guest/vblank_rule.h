/**
 * @file    gpu/guest/vblank_rule.h
 * @brief   Port 1106: when the next vertical blank is due, and which device words it uses. No other header needed
 *          (tools/tests/vblank_rule_test.cpp).
 */
#pragma once

#include <cstdint>

namespace renut::gpu::vblank {

// The device words of Direct3D's vertical-blank interrupt handler, by XDK. The three lie at the same distances in every
// XDK read so far (the count 4 bytes after the callback, the Swap count 0x10 after it).
struct Offsets {
  uint32_t callback;  // D3DDevice_SetVerticalBlankCallback's function
  uint32_t count;     // the blanks so far
  uint32_t swaps;     // the Swap calls so far (d3d.h, kDeviceOffsetSwapCount)
};

constexpr bool Usable(const Offsets &o, uint32_t device_size) {
  const auto word = [&](uint32_t offset) { return offset && !(offset & 3) && offset <= device_size - 4; };
  return device_size >= 4 && word(o.callback) && word(o.count) && word(o.swaps) && o.callback != o.count &&
         o.callback != o.swaps && o.count != o.swaps;
}

// The refresh's length for a mode that says `hz` (0, nonsense: 60).
constexpr int64_t PeriodNs(double hz) {
  return int64_t(1e9 / (hz >= 24.0 && hz <= 240.0 ? hz : 60.0));
}

// The blank after the one due at `due`, handled at `now`. A thread held up for a few refreshes gives the missed ones at
// once (a game that counts them keeps its time); after a longer hold (a load, the console asleep) the grid starts anew.
constexpr int64_t kMissedKept = 4;
constexpr int64_t NextDue(int64_t due, int64_t now, int64_t period) {
  return now - due > period * kMissedKept ? now + period : due + period;
}

}  // namespace renut::gpu::vblank

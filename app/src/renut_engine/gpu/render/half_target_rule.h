// Port 1190 (mf2_nx, MasaGratoR, 2026-12-19; taken 2026-12-26): two small rules of the render targets, without project headers
// (tools/tests/mf2_target_rules_test.cpp builds it alone).
#pragma once

#include <cstdint>

namespace renut::gpu {

// renut_half_targets_full: a target of half the 3D frame's size each way (640x360 beside a 1280x720 frame; its height may
// be rounded up to the EDRAM's next 16 lines, its width is 16:9 of the height within 1/16).
constexpr bool IsHalfFrameTarget(uint32_t width, uint32_t height, uint32_t frame_height) {
  const uint32_t half = frame_height / 2;
  if (!half || height < half || height >= half + 16)
    return false;
  const uint64_t a = uint64_t(width) * 9, b = uint64_t(half) * 16;
  return (a > b ? a - b : b - a) * 16 <= b;
}

// renut_kept_targets_frames: when a kept target goes. 'since' and 'now' are frames with the key, milliseconds without.
constexpr int64_t kKeptTargetMs = 250;
constexpr bool KeptTargetExpired(int64_t since, int64_t now, int32_t frames) {
  return now - since > (frames > 0 ? int64_t(frames) : kKeptTargetMs);
}

}  // namespace renut::gpu

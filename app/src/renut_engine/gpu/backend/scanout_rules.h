/**
 * @file    gpu/backend/scanout_rules.h
 * @brief   Ports 1064 and 1065 (clos2-nx, jetstrike94, its 57a2c75c4, 052a5b044 and 756bb5462; the first also tw2de_nx's finding;
 *          2026-12-26): which gamma ramp the scan-out takes and the shape the frame is shown in (backend/present.cpp). Checked by
 *          tools/tests/scanout_rules_test.cpp.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace renut::gpu {

// Port 1064: the menu's Brightness row (ssasr_brightness) puts an exponent on the gamma ramp the game loads. Without that ramp
// (banjo_renut_game_gamma off, the default, or a game that never loads one) the row did nothing. It now goes on a straight ramp
// there; at step 0 there is no ramp at all, the picture as before.
enum class ScanOutRamp : uint8_t { None, Game, Straight };
constexpr ScanOutRamp ScanOutRampFor(bool game_gamma_on, uint32_t game_ramp_version, int step) {
  if (game_gamma_on && game_ramp_version != 0)
    return ScanOutRamp::Game;
  return step != 0 ? ScanOutRamp::Straight : ScanOutRamp::None;
}
// The straight ramp's version: the game's ramps count up from 1, the step's bits start at 24 (PrepareGameGammaLocked).
constexpr uint32_t kStraightRampVersion = 1u << 23;
// A ramp entry (of 1023) at a brightness step: an exponent of 1 - 0.1 x step; 0 and 1023 stay.
inline uint16_t BrightnessEntry(uint16_t entry, int step) {
  const double exponent = 1.0 - 0.1 * step;
  return uint16_t(std::lround(1023.0 * std::pow(std::min(double(entry), 1023.0) / 1023.0, exponent)));
}

// Port 1065 (renut_present_16_9): the 360's video scaler stretches the front buffer over the screen whatever its size in pixels;
// a 1024x720 one is a 16:9 picture. True: fitted as 16:9 instead of by its size. Not a diagnostic view of one texture, and not an
// output of exactly the frame's size (the captures), which gets the frame texel by texel.
constexpr bool FrameShownWide(bool key_on, bool diagnostic_view, uint32_t src_w, uint32_t src_h, uint32_t out_w, uint32_t out_h) {
  return key_on && !diagnostic_view && src_w != 0 && src_h != 0 && !(out_w == src_w && out_h == src_h);
}
// Whether a frame's size in pixels is 16:9 (within a pixel each way: a scaled size is rounded): the key changes nothing for it.
constexpr bool FrameSizeIsWide(uint32_t w, uint32_t h) {
  const uint64_t a = uint64_t(w) * 9, b = uint64_t(h) * 16;
  return (a > b ? a - b : b - a) <= 16;
}

}  // namespace renut::gpu

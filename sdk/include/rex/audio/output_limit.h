// Port 933 (mua2-nx d16a208d, 2026-12-15): audio_output_gain and audio_output_knee. A gain on the whole output mix and a soft limit above a
// knee, so the peaks a gain lifts over full scale round off instead of clipping. The rules live here so a host test can run them.
#pragma once

#include <algorithm>
#include <cmath>

namespace rex::audio {

// The gain as the key may hold it: finite and 0..8 (a NaN, an infinity or a negative reads as 1: none).
inline float OutputGain(double key) {
  if (!std::isfinite(key) || key < 0.0) return 1.0f;
  return std::min(float(key), 8.0f);
}

// The knee: 0.5..1 of full scale (a NaN or out-of-range value is clamped; 1 = no soft limit, only the hard clamp).
inline float OutputKnee(double key) {
  if (!std::isfinite(key)) return 0.75f;
  return std::clamp(float(key), 0.5f, 1.0f);
}

// One sample after the gain: above the knee, a tanh curve that reaches full scale only at infinity; at or below it, unchanged. With a gain
// of 1 or less the limit never acts (nothing above full scale was ever clipped quietly: the hard clamp stays as it was).
inline float SoftLimit(float value, float gain, float knee) {
  const float magnitude = std::fabs(value);
  if (gain > 1.0f && magnitude > knee && knee < 1.0f) {
    const float room = 1.0f - knee;
    return std::copysign(knee + room * std::tanh((magnitude - knee) / room), value);
  }
  return value;
}

}  // namespace rex::audio

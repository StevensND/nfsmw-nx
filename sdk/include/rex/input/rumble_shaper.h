/**
 * @file        rex/input/rumble_shaper.h
 * @brief       Turns the Xbox 360's two vibration motors into HD rumble values
 *
 * Port 543 (wwe2k14-nx v1.0.1, its a79e8407 + 71c3dd35, retuned in 0906b13f; hardened): used by the Switch driver
 * only with input_rumble_shaped (off). Its defaults are WWE 2K14's 1.0.1 values (felt on the console as a hit that
 * lands, then goes quiet); input_rumble_* in input_system.cpp are the same numbers in percent / Hz / ms.
 * Checked by tools/tests/rumble_shaper_test.cpp.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rex::input {

// A 360 pad has two motors that only have a strength: the left one is heavy and slow (low frequency), the right one
// light and fast (high frequency). An HD rumble actuator (each Joy-Con, each side of a Pro Controller) plays two
// bands at once, each with its own amplitude and frequency. This header is portable (no libnx) so it is built and
// tested on a PC; the Switch input driver runs it on its rumble thread (switch_input_driver.cpp).
//
// What the shaping does, per motor:
// - A small dead zone (gate), then a response curve in amplitude: floor + (cap - floor) * x^gamma, x rescaled from
//   the gate up. Any motor value above the gate is felt at least at the floor (light moments stay feelable), and a
//   full value reaches the cap (slams and finishers stronger, but below a plain 1:1 mapping).
// - Instant attack plus a "kick" on each rise that fades (kick_ms): a slam lands hard and short, then settles.
// - A sustain level below full, which then fades (fade_ms) towards fade_floor while the game holds the motor: a
//   constant rumble is felt as it starts and then goes quiet, so only changes (hits) keep being felt. A new rise
//   brings it back, in proportion to how big the rise is.
// - A short release (release_ms), so a motor stops instead of cutting off with a click. The kick falls with it, so
//   a zero from the game is silent within about 100 ms.
// - Pitch follows strength: the heavy motor's low band drops into a thump, the light motor's high band brightens.
//
// Each motor feeds both bands (blend): the heavy motor puts a bit of its second harmonic in the high band so it has
// some edge, and the light motor puts a bit of its sub-octave in the low band so it has some body. A band's frequency
// is the amplitude-weighted mix of what feeds it. The heavy motor favours the left hand and the light motor the right
// hand, as on a 360 pad (other_hand = how much the other hand feels); a lone Joy-Con gets both motors in full.
// Defaults (2026-11-13): between the first shaped version (b29a8430, felt on the console as too heavy, a constant
// buzz) and the second (99a063d5, felt as too subtle: light moments were gated or curved to nothing).
struct RumbleTuning {
  float strength = 1.00f;      // overall gain, 0-1 (applied after the curve)
  float low_hz = 160.0f;       // heavy motor's pitch when soft
  float low_hz_hit = 120.0f;   // ...and at full strength
  float high_hz = 260.0f;      // light motor's pitch when soft
  float high_hz_hit = 320.0f;  // ...and at full strength
  float blend = 0.15f;         // each motor's share in the other band, 0-1
  float other_hand = 0.70f;    // each motor's share in the other hand, 0-1
  float kick = 0.40f;          // extra on a rise, 0-1 of the rise (sustain + kick = 1: a hit lands on the curve)
  float kick_ms = 80.0f;       // the kick's fade time constant
  float sustain = 0.60f;       // held level relative to the hit, 0-1
  float fade_ms = 450.0f;      // a held rumble's fade time constant (0 = no fade)
  float fade_floor = 0.0f;     // where a held rumble fades to, 0-1 of sustain
  float gate = 0.04f;          // motor values below this (0-1) are dropped (dead zone)
  float floor = 0.10f;         // amplitude of the smallest value above the gate, 0-1
  float cap = 0.65f;           // amplitude of a full motor value, 0-1
  float gamma = 1.6f;          // curve between floor and cap (higher = light values stay nearer the floor)
  float release_ms = 30.0f;    // fall time constant when the game lowers a motor
};

// One HD rumble value, the same fields as libnx's HidVibrationValue.
struct RumbleValue {
  float amp_low = 0.0f;
  float freq_low = 160.0f;
  float amp_high = 0.0f;
  float freq_high = 320.0f;

  bool operator==(const RumbleValue& o) const {
    return amp_low == o.amp_low && freq_low == o.freq_low && amp_high == o.amp_high && freq_high == o.freq_high;
  }
  bool operator!=(const RumbleValue& o) const { return !(*this == o); }
  bool silent() const { return amp_low == 0.0f && amp_high == 0.0f; }
};

// What one controller is told: [0] the left actuator, [1] the right one, single for a lone Joy-Con.
struct RumbleFrame {
  RumbleValue hand[2];
  RumbleValue single;

  bool operator==(const RumbleFrame& o) const {
    return hand[0] == o.hand[0] && hand[1] == o.hand[1] && single == o.single;
  }
  bool operator!=(const RumbleFrame& o) const { return !(*this == o); }
  bool silent() const { return hand[0].silent() && hand[1].silent() && single.silent(); }
};

// The input_rumble_* cvars as a tuning (input_system.cpp, every value clamped to its range). Read every step, so
// changes apply at once.
RumbleTuning RumbleTuningFromCvars();

// How long without a call from the game before a motor it left on is let go (input_rumble_hold_ms; 0 = never, as
// XInput holds a value until it is changed).
uint32_t RumbleHoldMs();

class RumbleShaper {
 public:
  // target_* are the motor speeds (0-65535) to follow, dt_ms the time since the last step. peak_* is the highest value
  // the game set since the last step, so a pulse shorter than a step is still felt.
  void Step(uint16_t left, uint16_t right, uint16_t peak_left, uint16_t peak_right, float dt_ms,
            const RumbleTuning& t) {
    // Port 543 guard: a negative or NaN step (a clock that went back) is no time; a long one (a stall) counts as 1 s.
    dt_ms = dt_ms > 0.0f ? std::min(dt_ms, 1000.0f) : 0.0f;
    heavy_.Step(left, std::max(left, peak_left), dt_ms, t);
    light_.Step(right, std::max(right, peak_right), dt_ms, t);
  }

  void Reset() {
    heavy_ = {};
    light_ = {};
  }

  bool idle() const { return heavy_.idle() && light_.idle(); }

  RumbleFrame Output(const RumbleTuning& t) const {
    const float h = heavy_.Amp(t);
    const float l = light_.Amp(t);
    const float fh = Lerp(t.low_hz, t.low_hz_hit, heavy_.Energy());
    const float fl = Lerp(t.high_hz, t.high_hz_hit, light_.Energy());
    const float blend = std::clamp(t.blend, 0.0f, 1.0f);
    const float other = std::clamp(t.other_hand, 0.0f, 1.0f);
    RumbleFrame frame;
    frame.hand[0] = Mix(h, l * other, fh, fl, blend);
    frame.hand[1] = Mix(h * other, l, fh, fl, blend);
    frame.single = Mix(h, l, fh, fl, blend);
    return frame;
  }

 private:
  struct Envelope {
    float level = 0.0f;  // follows the game's value (gated, curved)
    float kick = 0.0f;   // fading extra after a rise
    float held = 0.0f;   // 1 just after a rise, fading to fade_floor while the motor is held

    void Step(uint16_t raw, uint16_t peak, float dt_ms, const RumbleTuning& t) {
      const float target = Curve(raw, t);
      const float top = Curve(peak, t);
      kick *= Decay(dt_ms, t.kick_ms);
      const float floor = std::clamp(t.fade_floor, 0.0f, 1.0f);
      held = t.fade_ms > 0.0f ? floor + (held - floor) * Decay(dt_ms, t.fade_ms) : 1.0f;
      if (top > level) {
        // A rise, or a pulse that came and went since the last step: instant attack, and a kick for the rise. Small
        // wobbles in a held value only bring the held level back a little.
        // A start from silence is always felt in full.
        const float rise = top - level;
        const float retrigger = kRetrigger * std::max(0.05f, std::clamp(t.cap, 0.0f, 1.0f));
        kick = std::max(kick, rise);
        held = level == 0.0f ? 1.0f : std::max(held, std::min(1.0f, rise / retrigger));
        level = top;
      }
      if (target < level) {
        const float fall = Decay(dt_ms, t.release_ms);
        level += (target - level) * (1.0f - fall);
        kick *= fall;  // the kick goes with the release, so a zero is silent promptly
      }
      if (level < kFloor) level = 0.0f;
      if (kick < kFloor) kick = 0.0f;
    }
    float Amp(const RumbleTuning& t) const {
      const float a =
          level * held * std::clamp(t.sustain, 0.0f, 1.0f) + kick * std::clamp(t.kick, 0.0f, 1.0f);
      return std::min(1.0f, a) * std::clamp(t.strength, 0.0f, 1.0f);
    }
    float Energy() const { return std::min(1.0f, level + kick); }
    bool idle() const { return level == 0.0f && kick == 0.0f; }
  };

  static constexpr float kFloor = 0.01f;
  static constexpr float kRetrigger = 0.25f;  // a rise this big (share of cap) brings a held rumble fully back

  // Motor value (0-65535) to amplitude before strength: 0 at or below the gate, else floor + (cap - floor) * x^gamma.
  static float Curve(uint16_t raw, const RumbleTuning& t) {
    const float gate = std::clamp(t.gate, 0.0f, 0.95f);
    const float x = (float(raw) / 65535.0f - gate) / (1.0f - gate);
    if (x <= 0.0f) return 0.0f;
    const float cap = std::clamp(t.cap, 0.0f, 1.0f);
    const float floor = std::clamp(t.floor, 0.0f, cap);
    const float gamma = std::clamp(t.gamma, 0.2f, 5.0f);
    return floor + (cap - floor) * std::pow(std::min(1.0f, x), gamma);
  }
  static float Decay(float dt_ms, float tau_ms) {
    return tau_ms > 0.0f ? std::exp(-dt_ms / tau_ms) : 0.0f;
  }
  static float Lerp(float a, float b, float x) { return a + (b - a) * x; }
  static float Round(float v, float step) { return std::round(v / step) * step; }

  // heavy feeds the low band at fh and the high band at 2*fh; light feeds the high band at fl and the low band at fl/2.
  static RumbleValue Mix(float heavy, float light, float fh, float fl, float blend) {
    const float low_main = heavy, low_side = light * blend;
    const float high_main = light, high_side = heavy * blend;
    RumbleValue v;
    v.amp_low = Round(std::min(1.0f, low_main + low_side), 0.01f);
    v.amp_high = Round(std::min(1.0f, high_main + high_side), 0.01f);
    // Silent bands keep fixed frequencies, so a settled output compares equal and stops causing sends.
    if (v.amp_low > 0.0f) {
      const float f = (low_main * fh + low_side * fl * 0.5f) / (low_main + low_side);
      v.freq_low = Round(std::clamp(f, 41.0f, 626.0f), 1.0f);
    }
    if (v.amp_high > 0.0f) {
      const float f = (high_main * fl + high_side * fh * 2.0f) / (high_main + high_side);
      v.freq_high = Round(std::clamp(f, 82.0f, 1252.0f), 1.0f);
    }
    return v;
  }

  Envelope heavy_;
  Envelope light_;
};

}  // namespace rex::input

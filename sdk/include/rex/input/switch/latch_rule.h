// Port 1021 (Street12-NX, JohnJames29, 2026-12-26; written anew): which presses made and let go between two of the game's
// controller reads the next read still gets (input_switch_latch_presses, port 695).
//
// The driver polls a pad for more than the game's XInputGetState (the device list, the rumble, key events), and port 695
// counted from poll to poll: such a poll saw the button down or cleared the latch, and the game's own read never got the tap
// (Street12-NX counted no flick delivered in nine minutes). Now everything is counted from read to read: a poll only gathers,
// a read hands over, and what it handed over stays until the frame changes, so a second read in the same frame has it too.
// Something gathered is forgotten after 100 to 200 ms: a game that stopped reading gets no old tap later.
//
// Pure rules: tools/tests/latch_rule_test.cpp.
#pragma once

#include <cstdint>

namespace rex::input::switchpad {

inline constexpr int64_t kLatchKeepMs = 100;

// One bit a button.
class ButtonLatch {
 public:
  // `samples`: every button down in a sample since the last poll; `held`: down now; `read`: the game's own read (false: any
  // other poll). Returns the taps to show on top of `held`.
  uint64_t Poll(uint64_t samples, uint64_t held, bool read, uint64_t frame, int64_t now_ms) {
    if (given_ && (frame != given_frame_ || now_ms - given_ms_ >= kLatchKeepMs)) given_ = 0;
    if (const int64_t age = now_ms - bucket_ms_; age >= kLatchKeepMs || age < 0) {
      older_ = age >= 0 && age < 2 * kLatchKeepMs ? newer_ : 0;
      newer_ = 0;
      bucket_ms_ = now_ms;
    }
    newer_ |= samples | held;
    if (!read) return given_;
    const uint64_t tapped = (newer_ | older_) & ~last_read_ & ~held;
    if (tapped) {
      given_ |= tapped;
      given_frame_ = frame;
      given_ms_ = now_ms;
    }
    new_taps_ = tapped;
    last_read_ = held;
    newer_ = older_ = 0;
    return given_;
  }

  uint64_t new_taps() const { return new_taps_; }  // of the last read

  // Nothing gathered counts, and what is held now is known (a new pad, the controller applet, a pad gone for a moment).
  void Clear(uint64_t held = 0) { *this = ButtonLatch{}, last_read_ = held; }

 private:
  uint64_t newer_ = 0, older_ = 0;  // seen since the last read, by age
  int64_t bucket_ms_ = 0;
  uint64_t last_read_ = 0;
  uint64_t given_ = 0, given_frame_ = 0;
  int64_t given_ms_ = 0;
  uint64_t new_taps_ = 0;
};

// The right stick: a flick pushed and let go between two reads, at its furthest. Port 695's limits: past 70 % of the way,
// from and back to within 30 %.
class FlickLatch {
 public:
  static constexpr int64_t Reach(int32_t x, int32_t y) { return int64_t(x) * x + int64_t(y) * y; }
  static constexpr int64_t kFar = int64_t(22937) * 22937, kNear = int64_t(9830) * 9830;

  void Sample(int32_t x, int32_t y, int64_t now_ms) {
    if (Reach(x, y) < kFar) return;
    if (peak_ && now_ms - peak_ms_ < kLatchKeepMs && Reach(x, y) <= Reach(peak_x_, peak_y_)) return;
    peak_ = true;
    peak_x_ = x, peak_y_ = y, peak_ms_ = now_ms;
  }

  // True: x and y are now the flick's. Call Sample for the samples since the last poll first.
  bool Poll(int32_t& x, int32_t& y, bool read, uint64_t frame, int64_t now_ms) {
    if (given_ && (frame != given_frame_ || now_ms - given_ms_ >= kLatchKeepMs)) given_ = false;
    if (peak_ && now_ms - peak_ms_ >= kLatchKeepMs) peak_ = false;
    const bool near = Reach(x, y) <= kNear;
    new_flick_ = false;
    if (read) {
      if (peak_ && last_read_near_ && near) {
        given_ = new_flick_ = true;
        given_x_ = peak_x_, given_y_ = peak_y_;
        given_frame_ = frame, given_ms_ = now_ms;
      }
      peak_ = false;
      last_read_near_ = near;
    }
    if (!given_ || !near) return false;
    x = given_x_, y = given_y_;
    return true;
  }

  bool new_flick() const { return new_flick_; }  // at the last read
  void Clear() { *this = FlickLatch{}; }

 private:
  bool peak_ = false, given_ = false, last_read_near_ = true, new_flick_ = false;
  int32_t peak_x_ = 0, peak_y_ = 0, given_x_ = 0, given_y_ = 0;
  int64_t peak_ms_ = 0, given_ms_ = 0;
  uint64_t given_frame_ = 0;
};

}  // namespace rex::input::switchpad

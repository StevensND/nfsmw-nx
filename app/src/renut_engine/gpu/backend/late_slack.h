// tabletennis-nx (2026-12-29; tt_late_input_frames): by how much a frame's first look at the pad may come later (banjo_late_input).
//
// The rule was: the least slack of the last 16 frames, less 2 ms, where a frame's slack is what its Swap waited and the delay it had been given.
// Two things made it cost frames once the drawing had become cheap (build n60: a delay of 5 ms on average, up to 9):
// - It forgot in a quarter of a second. A rally has a hit about every 1.5 s, and the game's frame of a hit takes ~10 ms longer. The delay had grown
//   back each time, and the frame came late: 24 to 31 ms at every hit, 53 such frames in three minutes for 16 (a 1 % low of 41 fps for 48).
// - A frame that came late still counted its whole delay as slack, as if it had been in time. What it came late is taken off now.
// So the least slack is that of ten seconds: where the game has long frames now and then, their room is left free; in a calm scene or a menu
// the pad is read late as before.
//
// Pure: tools/tests/late_slack_test.cpp.
#pragma once

#include <algorithm>
#include <cstdint>

namespace renut::gpu {

class LateSlack {
 public:
  static constexpr uint32_t kBlocks = 16;     // the frames remembered, in so many parts: the oldest part goes as a whole
  static constexpr uint32_t kJitterUs = 1000;  // a frame longer than usual by less than this has not come late

  // How many frames are remembered (16 at least; whole parts).
  void Remember(uint32_t frames) { part_ = std::max(1u, frames / kBlocks); }

  // One frame: what its Swap waited, the delay its read had, how long the frame took, and how long the frames before it took on average (0: not known).
  void Frame(uint64_t waited_us, uint64_t delay_us, uint64_t took_us, uint64_t usual_us) {
    const uint64_t late = usual_us && took_us > usual_us + kJitterUs ? took_us - usual_us : 0;
    const uint64_t slack = waited_us + delay_us;
    Note(slack > late ? slack - late : 0);
  }
  // The delay of the next read: none before the first parts are full.
  uint64_t Delay(uint64_t margin_us, uint64_t ceiling_us) const {
    if (seen_ < kBlocks)
      return 0;
    const uint64_t least = *std::min_element(least_, least_ + kBlocks);
    return least > margin_us ? std::min(least - margin_us, ceiling_us) : 0;
  }

 private:
  void Note(uint64_t slack) {
    if (in_part_ == part_) {
      at_ = (at_ + 1) % kBlocks;
      in_part_ = 0;
      least_[at_] = UINT64_MAX;
    }
    least_[at_] = std::min(least_[at_], slack);
    ++in_part_;
    seen_ += seen_ < kBlocks;
  }

  uint64_t least_[kBlocks] = {UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX,
                              UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX};
  uint32_t part_ = 1, in_part_ = 0, at_ = 0, seen_ = 0;
};

}  // namespace renut::gpu

// Port 1546 (2026-12-27, renut_draw_into_swap_image): when the pass whose picture is presented may draw straight into the swap chain's
// image. Handheld, a game's last pass draws its picture into a target of the screen's size, resolves it into the front buffer, and the
// present draws that once more, texel for texel, into the swap image: 7.4 MB of memory traffic and 0.3 to 0.5 ms of GPU a frame in
// Beautiful Katamari. The image to draw into has to be taken from the display before the pass starts, when nobody knows yet that its
// picture will be the one presented: this guesses it from the frames before. Every image a colour target gets in a frame has a number
// (1 at the first whole clear or hand-over of the frame, and so on); when the presented picture came whole from the same number of
// the same target for kFrames frames, the next frame's is expected there too.
// A wrong guess shows the right picture (it is copied out and presented as ever), but costs a copy more: kRest presents without a guess
// follow, twice as many after each further one, until kGood frames in a row were right.
// Pure: tools/tests/swap_target_test.py.
#pragma once

#include <algorithm>
#include <cstdint>

namespace renut::gpu {

class SwapTargetRule {
public:
  static constexpr uint32_t kFrames = 8;    // the same place for as many presents
  static constexpr uint32_t kDraws = 64;    // a longer pass gains from the compression that a swap image does not have
  static constexpr uint32_t kRest = 120, kRestMost = 7680;
  static constexpr uint32_t kGood = 600;

  // Where a presented picture was drawn: the target, the number of its image in the frame, the writes into it.
  struct Place {
    const void *target = nullptr;  // null: not taken whole from a target this frame
    uint32_t image = 0;
    uint64_t writes = 0;
  };

  // Whether image number 'image' of 'target', about to be cleared whole, is expected to be the presented one.
  bool Wanted(const void *target, uint32_t image) const {
    return same_ >= kFrames && !rest_ && target && target == place_.target && image == place_.image;
  }

  // A present of the game's. 'plain': the present would have copied its texels one to one. 'taken': a swap image was taken early for this
  // frame; 'straight': and it was presented as it was drawn.
  void Presented(const Place &from, bool plain, bool taken, bool straight) {
    if (rest_)
      --rest_;
    if (taken && !straight) {
      Missed();
      return;
    }
    if (straight) {
      if (++good_ >= kGood)
        next_rest_ = kRest;
    }
    if (!plain || !from.target || from.writes > kDraws) {
      same_ = 0;
      place_ = {};
      return;
    }
    if (from.target == place_.target && from.image == place_.image) {
      same_ = std::min(same_ + 1, kFrames);
    } else {
      place_ = from;
      same_ = 1;
    }
  }
  // A swap image was taken early and its frame showed something else.
  void Missed() {
    place_ = {};
    same_ = good_ = 0;
    rest_ = next_rest_;
    next_rest_ = std::min(next_rest_ * 2, kRestMost);
  }
  uint32_t rest() const { return rest_; }

private:
  Place place_;
  uint32_t same_ = 0, good_ = 0, rest_ = 0, next_rest_ = kRest;
};

}  // namespace renut::gpu

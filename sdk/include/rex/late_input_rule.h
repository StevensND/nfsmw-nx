// Port 2041 (brazuca-nx, xsaja, 2026-12-28; S4ep1-nx had found the same with Sonic 4): whether the thread that reads the controller keeps a
// clock of its own.
//
// banjo_late_input puts a frame's first look at the pad off by the frame's slack, up to 80 % of a frame. That is right where the reading thread
// makes the next frame. A game may read the pad on a thread that ticks 60 times a second by itself and counts its steps by those ticks: a
// sleep of 22 to 37 ms there loses ticks, and the game runs slow while the picture does not (2014 FIFA World Cup Brazil's close-ups of the
// stands: 8 to 12 of 30 steps a second; Sonic 4: a quarter of its speed). Both ports turned the key off by hand.
//
// Such a thread is seen by its reads: at 25 frames a second it comes by more than twice between two Swaps, 8 ms or more apart. A thread that
// makes the frames comes once, whatever their length. Asked over 16 Swaps, as long as the slack itself is (its least of 16 frames), so the
// answer is there before a long delay is. A frame with one visit whose read slept longer than a tick says nothing (the sleep swallowed the
// others). Below 1.25 visits a frame (50 frames a second) no delay is as long as a tick, and none is lost.
//
// Pure: tools/tests/late_input_rule_test.cpp.
#pragma once

#include <cstdint>

namespace rex::latency {

class OwnClockRule {
 public:
  static constexpr uint32_t kPassUs = 8000;        // two reads that begin this far apart are two visits,
  static constexpr uint32_t kAfterSleepUs = 2000;  // but for the ones right behind the first one's delay (the other pads)
  static constexpr uint32_t kLongSleepUs = 16000;  // a delay from which a 60 Hz tick is lost to it
  static constexpr uint32_t kFrames = 16;
  static constexpr uint32_t kVisits = 20;   // in kFrames frames: 1.25 a frame, the thread has its own clock
  static constexpr uint32_t kBack = 600;    // frames with fewer in a row before it is trusted again (a movie, a loading screen)

  // A read that begins 'now' (microseconds that may wrap), the last one having begun at 'last' and the last delay having ended at 'slept_until'.
  static constexpr bool NewVisit(uint32_t now, uint32_t last, uint32_t slept_until) {
    return now - last >= kPassUs && now - slept_until >= kAfterSleepUs;
  }

  // At each Swap: the visits since the last one, and how long the first of them was put off. Whether the reader has its own clock.
  bool Frame(uint32_t visits, uint32_t slept_us) {
    const uint8_t now = slept_us >= kLongSleepUs && visits < 2 ? kUnknown : uint8_t(visits < kUnknown ? visits : kUnknown - 1);
    uint8_t& slot = seen_[next_];
    next_ = (next_ + 1) % kFrames;
    if (slot == kUnknown) --unknown_;
    else sum_ -= slot;
    slot = now;
    if (now == kUnknown) ++unknown_;
    else sum_ += now;
    if (!unknown_ && sum_ >= kVisits) {
      own_ = true;
      calm_ = 0;
    } else if (own_ && ++calm_ >= kBack) {
      own_ = false;
      calm_ = 0;
    }
    return own_;
  }

 private:
  static constexpr uint8_t kUnknown = 255;
  uint8_t seen_[kFrames] = {};
  uint32_t next_ = 0, sum_ = 0, unknown_ = 0, calm_ = 0;
  bool own_ = false;
};

}  // namespace rex::latency

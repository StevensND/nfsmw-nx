// Port 760 (NFSMW-Renut, StevensND, 2026-12-11; made to decide by itself): whether a small range's check asks the interval
// memo (draw.cpp ExactHash: a buffer cached under several keys is hashed once between two kicks). In NFSMW it answered 0 of
// 70,000 to 150,000 index ranges of 0.2 KB in 10 s, and each asked cost a miss in its 128 KB table and a store (render thread
// 22.5 -> 22.1 ms a frame without it); in another game it may answer most. So the asks are counted: a window with few
// answers, and the next kRestWindows windows' ranges are hashed straight away; then it is tried again. The same answer either
// way. The render thread's only. Test: tools/tests/interval_memo_gate_test.cpp.
#pragma once

#include <cstdint>

namespace renut::gpu {

class IntervalMemoGate {
 public:
  static constexpr uint32_t kWindow = 4096;      // asks a window
  static constexpr uint32_t kRestWindows = 16;   // windows left alone after one that did not pay
  static constexpr uint32_t kLeastShare = 8;     // it pays from one answer in this many on

  // Whether this range asks the memo.
  [[gnu::always_inline]] inline bool Ask() {
    if (resting_) {
      --resting_;
      return false;
    }
    return true;
  }
  // What it said. True when a rest begins now.
  [[gnu::always_inline]] inline bool Answered(bool hit) {
    hits_ += hit;
    if (++asks_ < kWindow) return false;
    const bool rest = hits_ * kLeastShare < kWindow;
    last_hits_ = hits_;
    asks_ = hits_ = 0;
    if (rest) resting_ = kWindow * kRestWindows;
    return rest;
  }
  uint32_t last_hits() const { return last_hits_; }
  bool resting() const { return resting_ != 0; }

 private:
  uint32_t asks_ = 0, hits_ = 0, resting_ = 0, last_hits_ = 0;
};

}  // namespace renut::gpu

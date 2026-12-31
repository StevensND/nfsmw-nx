// Port 1554 (memory round 3, 2026-12-27; renut_shader_order, A/B 1023): a frame's shaders in the order it looks them up.
//
// FindShaderLocked's memo is 512 KB (4,096 sets a kind, for games that make a shader object a mesh), so a set's line has left the cache
// whenever a frame comes back to it: a trip to memory at each change of shader (console, Katamari's hub, HC19: 12 of the render thread's 944
// samples at that one load, 24 us a frame). Port 1586 kept the last 32 of a kind before it; a frame that goes round more than 32 found none
// of its shaders there. A frame looks up nearly the same ones in nearly the same order as the one before, so here they stand in that order,
// four to a line: the usual look is one compare at the place after the last one, and the lines come in ahead of it.
//
// A list is kept while it fits: a look that is not at its place looks a little further on (draws left out), then in the memo (draws that
// are new); a frame with more than an eighth of those makes the next one write the list anew. Where that does not help, it is left alone for
// some frames. What it answers is what the memo would: an answer goes in as it was found ("no shader there" too, record null), and all of
// them go when any shader's answer may have changed (Forget).
// One thread at a time (the memo's: State().mutex). No other header of the project, so that tools/tests/shader_order_test.py runs this file.
#pragma once
#include <cstdint>

namespace renut::gpu {

template <typename Record>
class ShaderOrder {
public:
  static constexpr uint32_t kMost = 1024;       // changes of shader a frame; those past it stay the memo's
  static constexpr uint32_t kNear = 8;          // places looked at further on
  static constexpr uint32_t kAhead = 12;        // places asked for ahead: three lines
  static constexpr uint32_t kTries = 4;         // lists in a row that did not fit the next frame,
  static constexpr uint32_t kRestFrames = 120;  // and it is left alone that long
  static constexpr uint32_t kOldFrames = 64;    // a list with a few misses a frame is written anew after so many

  // The usual look: 'va' (not 0) is the next in the list. No other effect when it is not.
  [[gnu::always_inline]] inline bool Next(uint32_t va, Record *&record) {
    const uint32_t i = place_;
    if (list_[i].va != va)
      return false;
    record = list_[i].record;
    place_ = i + 1;
    if (i % 4 == 0)
      __builtin_prefetch(&list_[i + kAhead]);
    return true;
  }
  // Any other look, in frame 'frame'. False: not here, the memo knows (then Keep).
  [[gnu::noinline]] bool Look(uint32_t va, uint64_t frame, Record *&record) {
    if (frame != frame_) {
      frame_ = frame;
      NewFrame();
      if (Next(va, record))
        return true;
    }
    if (state_ != kUse || place_ == kMost)  // (a full list came to its end: what follows is the memo's, and no miss)
      return false;
    for (uint32_t i = place_ + 1, end = place_ + kNear < count_ ? place_ + kNear : count_; i < end; ++i) {
      if (list_[i].va == va) {
        place_ = i;
        return Next(va, record);
      }
    }
    ++misses_;
    return false;
  }
  // The memo's answer to a look that was not here.
  void Keep(uint32_t va, Record *record) {
    if (state_ == kWrite && count_ < kMost)
      list_[count_++] = {va, record};
  }
  // The record of 'va' if it is one of the next few (0: 'out' is left); for prefetches, no other effect.
  bool Soon(uint32_t va, Record *&out) const {
    for (uint32_t i = place_; i < place_ + 4 && list_[i].va; ++i) {  // (0: nothing kept from there on)
      if (list_[i].va == va) {
        out = list_[i].record;
        return true;
      }
    }
    return false;
  }
  // An answer may have changed: none is kept, and the next frame writes the list.
  void Forget() {
    list_[0] = {};
    count_ = place_ = misses_ = 0;
    if (state_ != kRest)
      state_ = kEmpty;
  }
  bool Resting() const { return state_ == kRest; }

private:
  enum State : uint32_t {
    kEmpty,  // nothing kept; written from the next frame's start
    kWrite,  // this frame's changes are written down; none is found here (the place is past the end)
    kUse,
    kRest,
  };
  struct Entry {
    uint32_t va = 0;  // 0 at 'place_' whenever nothing may be found there: no look is for 0
    Record *record = nullptr;
  };

  void Write() {
    state_ = kWrite;
    count_ = 0;
    place_ = kMost;  // (its va is always 0)
  }
  void NewFrame() {
    if (state_ == kWrite) {
      list_[count_] = {};  // (kMost: it is 0 there)
      state_ = kUse;
      written_ = true;
      old_ = 0;
    } else if (state_ == kUse) {
      const bool fits = misses_ * 8 <= count_;
      if (fits) {
        written_ = false;
        tries_ = 0;
        if (misses_ && ++old_ >= kOldFrames)
          return Write();
      } else if (written_ && ++tries_ >= kTries) {
        state_ = kRest;
        rest_ = kRestFrames;
        list_[0] = {};
        count_ = place_ = misses_ = tries_ = 0;
        return;
      } else {
        written_ = false;
        return Write();
      }
    } else if (state_ == kEmpty || --rest_ == 0) {
      return Write();
    }
    place_ = misses_ = 0;
  }

  alignas(64) Entry list_[kMost + kAhead + 4] = {};
  alignas(64) uint32_t place_ = 0;
  uint32_t count_ = 0, misses_ = 0, state_ = kEmpty;
  uint64_t frame_ = 0;
  uint32_t old_ = 0, tries_ = 0, rest_ = 0;
  bool written_ = false;  // the list was written the frame before this one
};

} // namespace renut::gpu

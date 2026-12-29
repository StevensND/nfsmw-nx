// Port 1563 (memory round 3, 2026-12-27; renut_frame_objects_ahead, A/B 658): a frame's objects in the order it used them,
// and the next frame's use of them asked for that many objects ahead.
//
// A renderer's thread goes through a frame's draws in one burst, then waits for the display: what it used a frame ago has long
// left the 2 MB L2 the four cores share (a line lives about 2.3 ms there, console probe). So each mesh record, texture record,
// shader record, target and kept pipeline came back from the memory at its first use in every frame, a trip of 414 ns (console)
// the thread mostly stood still for. The next frame uses nearly the same ones in nearly the same order. This keeps their
// addresses in a dense list, in the order of use, and while the next frame goes through its own uses it asks for the lines of
// those some places further on. Asked for ahead, a line costs about 23 ns (console probe) instead of the trip.
//
// Addresses only: nothing is read through them, so an object that is gone, or a list that no longer fits, costs a line fetched
// for nothing and nothing else. A frame that leaves objects out, or has new ones, finds its place in the list again (Find).
//
// This header is the list and the rule, without the machine's part, so that tools/tests/frame_objects_test.py can run it. One
// thread writes and reads an ObjectList.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace renut::gpu::frame_objects {

constexpr uintptr_t kLine = 64;
constexpr uint32_t kMostLines = 16;  // of one object

class ObjectList {
 public:
  static constexpr uint32_t kMost = 6144;   // objects a frame (the city games' scenes use about 2,500); the rest are not kept
  static constexpr uint32_t kNear = 16;     // places looked at on a miss: two lines of the list
  static constexpr uint32_t kFar = 512;     // and after kPatience, 2 x, 4 x... misses in a row: the list's next 64 lines
  static constexpr uint32_t kPatience = 8;

  // A new frame: this frame's list is the last one's.
  void NextFrame() {
    last_count_ = count_;
    now_ ^= 1u;
    count_ = place_ = asked_ = misses_ = 0;
  }

  // The object's 'lines' from 'address' on are used now. 'ask(line address)' is called for each line of the objects up to
  // 'ahead' places past this one in the last frame's list, each place once a frame.
  template <typename Ask>
  void Used(uintptr_t address, uint32_t lines, uint32_t ahead, Ask &&ask) {
    const uint64_t e = Entry(address, lines);
    if (count_ < kMost)
      list_[now_][count_++] = e;
    if (place_ < last_count_ && list_[now_ ^ 1u][place_] == e) [[likely]] {
      ++place_;
      misses_ = 0;
    } else {
      Find(e);
    }
    // (what lies before the place has been used, or was left out: not asked for)
    if (asked_ < place_)
      asked_ = place_;
    uint32_t end = place_ + ahead;
    if (end > last_count_)
      end = last_count_;
    for (; asked_ < end; ++asked_) {
      const uint64_t next = list_[now_ ^ 1u][asked_];
      const uint32_t n = uint32_t(next & (kLine - 1)) + 1;
      for (uint32_t i = 0; i < n; ++i)
        ask(uintptr_t(next & ~uint64_t(kLine - 1)) + i * kLine);
      asked_lines_ += n;
    }
  }

  uint32_t count() const { return count_; }
  uint32_t last_count() const { return last_count_; }
  uint32_t place() const { return place_; }
  // The report's, counted since the last Reset*: lines asked for, uses in their place or found again, and not found.
  uint64_t asked_lines_ = 0, found_again_ = 0, not_found_ = 0;

 private:
  static uint64_t Entry(uintptr_t address, uint32_t lines) {
    if (!lines)
      lines = 1;
    if (lines > kMostLines)
      lines = kMostLines;
    return (uint64_t(address) & ~uint64_t(kLine - 1)) | (lines - 1);
  }
  // The object is not the next one of the last frame's list: one further on (the frame left some out), or a new one (the place
  // stays). A long row of misses means the place is lost: then, ever more rarely, a longer look.
  [[gnu::noinline]] void Find(uint64_t e) {
    ++misses_;
    const bool long_look = misses_ >= kPatience && (misses_ & (misses_ - 1)) == 0;
    uint32_t end = place_ + (long_look ? kFar : kNear);
    if (end > last_count_)
      end = last_count_;
    for (uint32_t i = place_ + 1; i < end; ++i) {
      if (list_[now_ ^ 1u][i] == e) {
        place_ = i + 1;
        misses_ = 0;
        ++found_again_;
        return;
      }
    }
    ++not_found_;
  }

  uint32_t now_ = 0;  // which of the two lists this frame's is (all zero at the start: the lists are in .bss)
  uint32_t count_ = 0, last_count_ = 0;
  uint32_t place_ = 0;   // the last frame's list up to here is used
  uint32_t asked_ = 0;   // and asked for up to here
  uint32_t misses_ = 0;  // in a row
  alignas(64) uint64_t list_[2][kMost] = {};
};

}  // namespace renut::gpu::frame_objects

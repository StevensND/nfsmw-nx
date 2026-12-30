// tabletennis-nx (2026-12-29; tt_drop_stamps): which cached copies went. Every drop raises a number, and an object that names copies stands while
// the number is its own. One drop so voided every object at once: at a camera cut some 830 of them were asked again in one frame. Here a drop
// is also noted by its record's address, in one of 2,048 places, with the number it raised: an object of an older number still stands while no
// place of its own records has a newer one. Two records may share a place: an object too many is asked again, never one too few. An address is
// only compared: a record erased (its copy dropped first) and another made there are one place.
#pragma once

#include <cstdint>

namespace renut::gpu::drop_stamps {

inline constexpr uint32_t kBits = 11;
inline uint32_t Place(const void *record) {
  return uint32_t(uint64_t(reinterpret_cast<uintptr_t>(record) >> 3) * 0x9E3779B97F4A7C15ull >> (64 - kBits));
}
struct Drops {
  uint32_t at[1u << kBits] = {};
  // 'number': the one after the drop (it never falls).
  void Note(const void *record, uint32_t number) { at[Place(record)] = number; }
  // Whether the copy a record had when 'number' was the number is still its own.
  bool Stands(const void *record, uint32_t number) const { return int32_t(at[Place(record)] - number) <= 0; }
};

}  // namespace renut::gpu::drop_stamps

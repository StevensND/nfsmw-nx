// Port 588 (ds2-nx 4a53af4, its object table's free-slot hint of 2026-12-03): the order in which ObjectTable::FindFreeSlot
// looks for a free handle slot, and the hint that lets it start where the last free slot was found.
//
// FindFreeSlot walks the slots from last_free_entry_ (which moves only when the table grows) to the end, then from 1 up to
// last_free_entry_: with thousands of live handles every new handle walked all of them (ds2-nx: 6-10 ms of a 107 ms frame
// while the game loads a neighbouring area). Every slot before the one it last found, in that order, is still taken
// unless it was freed since; a freed slot that comes before the hint in the order moves the hint to it. The slot found is
// then the same one the full walk would find (the first free slot in the order), so handles are numbered as before.
#pragma once

#include <cstdint>

namespace rex::system::util {

// A slot's place in FindFreeSlot's order: last_free .. capacity-1, then 0 .. last_free-1 (slot 0 is never given).
// capacity == 0 or a slot outside the table has no place (UINT32_MAX).
inline uint32_t ObjectSlotScanRank(uint32_t slot, uint32_t last_free, uint32_t capacity) {
  if (capacity == 0 || slot >= capacity || last_free >= capacity)
    return UINT32_MAX;
  return slot >= last_free ? slot - last_free : capacity - last_free + slot;
}

// Where FindFreeSlot starts: the hint when there is a usable one (inside the table, not slot 0), else last_free.
inline uint32_t ObjectSlotScanStart(uint32_t hint, uint32_t last_free, uint32_t capacity) {
  return (hint != 0 && hint < capacity) ? hint : last_free;
}

// The hint after `freed` was emptied: the slot itself if it comes before the hint in the scan order; 0 (not known)
// for a hint or slot that makes no sense, so the next search starts from last_free as it always did.
inline uint32_t ObjectSlotScanHintAfterFree(uint32_t hint, uint32_t freed, uint32_t last_free, uint32_t capacity) {
  if (hint == 0)
    return 0;  // already "not known": the walk starts at last_free
  const uint32_t hr = ObjectSlotScanRank(hint, last_free, capacity);
  const uint32_t fr = ObjectSlotScanRank(freed, last_free, capacity);
  if (hr == UINT32_MAX || fr == UINT32_MAX || freed == 0)
    return 0;
  return fr < hr ? freed : hint;
}

}  // namespace rex::system::util

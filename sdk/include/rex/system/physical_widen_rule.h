/**
 * @file    rex/system/physical_widen_rule.h
 * @brief   Port 543 (wwe2k14-nx v1.0.1, its 0906b13f physical_alloc_widen_fallback; hardened): the windows a ranged
 *          physical allocation (MmAllocatePhysicalMemoryEx) is retried in when its own min/max window has no free run.
 *          Checked by tools/tests/physical_widen_rule_test.cpp.
 *
 * A caller that gives both a minimum and a maximum physical address asks for memory inside that window. When no free
 * run of its size is there the call returns 0, and a game that does not check the result (WWE 2K14) then writes
 * through a null pointer. With `physical_alloc_widen_fallback` the allocation is tried again, first below the window
 * (the same maximum, the heap's start as the minimum: top-down, so the closest free run under it), then anywhere in
 * the heap. Not exact: the memory is outside the window the game asked for (a game that needs the window for the
 * GPU or a codec would be given a wrong address).
 *
 * Addresses are guest virtual addresses of the physical heap's view, [heap_base, heap_base + heap_size - 1]; the
 * request's own window is already clamped into it by the caller.
 */
#pragma once

#include <cstdint>

namespace rex::system {

struct PhysicalWidenWindow {
  uint32_t low = 0;
  uint32_t high = 0;
};

// Fills out[0..1] with the windows to try, in order, and returns how many (0-2). 0 when the key is off or the request
// makes no sense (a zero or whole-heap-exceeding size, an empty heap, a window outside the heap or inverted): the
// allocation then fails as it always did. Never returns a window that cannot hold `size` bytes, nor the window that
// was already tried alone.
inline int PhysicalWidenWindows(bool on, uint32_t heap_base, uint32_t heap_size, uint32_t window_low,
                                uint32_t window_high, uint32_t size, PhysicalWidenWindow out[2]) {
  if (!on || !out || heap_size == 0 || size == 0 || size > heap_size) return 0;
  const uint64_t heap_last = uint64_t(heap_base) + (heap_size - 1);
  if (heap_last > 0xFFFFFFFFull) return 0;
  if (window_low < heap_base || window_high > heap_last || window_low > window_high) return 0;
  int n = 0;
  // Below the window: [heap_base, window_high], when the window does not already start at the heap's start and the
  // part up to its maximum can hold the size.
  if (window_low > heap_base && uint64_t(window_high) - heap_base + 1 >= size) {
    out[n].low = heap_base;
    out[n].high = window_high;
    ++n;
  }
  // The whole heap, when the window was not already all of it.
  if (window_low > heap_base || window_high < heap_last) {
    out[n].low = heap_base;
    out[n].high = uint32_t(heap_last);
    ++n;
  }
  return n;
}

}  // namespace rex::system

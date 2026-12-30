// tabletennis-nx (2026-12-29; tt_readable_blocks): ranges of guest memory found readable, by host address, kept while no page of the process has
// lost read access (the generation their finder read before it asked). A range is asked for with what lies around it in its 64 KB, so that the
// next one of the block is answered too. Render thread. tools/tests/readable_blocks_test.cpp.
#pragma once

#include <algorithm>
#include <cstdint>

namespace renut::gpu::readable_blocks {

struct Range {
  uintptr_t lo = 0, end = 0;
  uint64_t generation = 0;
};
struct Kept {
  Range at[64];
  [[gnu::always_inline]] bool Has(uintptr_t p, uint64_t len, uint64_t generation) const {
    const Range &r = at[(p >> 16) & 63u];
    return r.generation == generation && r.lo <= p && p + len <= r.end;
  }
  // 'before' and 'behind': the bytes around it that were found readable with it.
  void Keep(uintptr_t p, uint64_t len, uint32_t before, uint32_t behind, uint64_t generation) {
    at[(p >> 16) & 63u] = {p - before, uintptr_t(p + len + behind), generation};
  }
};
struct Around {
  uint32_t before, behind;
};
// What to ask for around a range: up to the ends of its 64 KB blocks, by its own address and by the heap's (a view of physical memory may lie
// a page off it), so that nothing of another view or another block comes in.
constexpr Around AroundOf(uint64_t own, uint64_t heap, uint64_t len) {
  return {uint32_t(std::min(own & 0xFFFFu, heap & 0xFFFFu)), uint32_t(std::min(~(own + len - 1) & 0xFFFFu, ~(heap + len - 1) & 0xFFFFu))};
}

}  // namespace renut::gpu::readable_blocks

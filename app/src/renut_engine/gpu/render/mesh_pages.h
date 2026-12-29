// Port 1832 (2026-12-27; renut_mesh_two_pages, A/B 1261): the guest pages a mesh object's parts lie on, as one or two words of the object.
//
// Port 1611 proves all parts of a mesh at once, from one range of pages that covers them, where they lie within 1.75 MB. On the console
// (C85_S16A, C87_LVL) that answered 1,202 of 37,373 proofs in Katamari's hub and 10,062 of 165,766 in a level: a mesh's index buffer mostly
// lies elsewhere than its vertices. The others read the object's fourth line for the parts' ranges, which nobody asks for: the dearest load
// of the whole function (0.076 ms a frame of the render thread's 2.63 in the level). So the index buffer has a word of its own where one range
// does not cover everything, on a line a hit reads anyway.
#pragma once

#include <algorithm>
#include <cstdint>

#include "renut_engine/gpu/render/card_group_quick.h"

namespace renut::gpu::mesh_pages {

// The pages of some parts, together. 'offset': the part's place in the 512 MB of physical memory; UINT32_MAX: outside of it.
struct Span {
  uint32_t lo = UINT32_MAX, hi = 0;
  bool ok = true;
  void Add(uint32_t offset, uint32_t bytes) {
    if (!bytes || offset >= 0x20000000u || bytes > 0x20000000u - offset) {
      ok = false;
      return;
    }
    lo = std::min(lo, offset >> 12);
    hi = std::max(hi, (offset + bytes - 1u) >> 12);
  }
  // The first page with the one before it (as PagesCleanImpl asks for it) in the low 17 bits, how many follow above. 0: a part outside
  // physical memory, no part, or too long for one word of card groups a view (card_group_quick.h).
  uint32_t Word() const {
    if (!ok || lo < 2u || lo > hi)
      return 0;
    const uint32_t first = lo - 1u, more = hi - first;
    return (hi >> 6) - (first >> 6) < 7u ? first | more << 17 : 0u;
  }
};

// 'all': every part, or the streams alone where 'index' (the index buffer's own word) is not 0. Both 0: neither form covers the parts.
struct Words {
  uint32_t all = 0, index = 0;
};
inline Words Make(const Span &streams, const Span *index) {
  Span together = streams;
  if (index) {
    together.ok = streams.ok && index->ok;
    together.lo = std::min(streams.lo, index->lo);
    together.hi = std::max(streams.hi, index->hi);
  }
  if (const uint32_t all = together.Word(); all || !index)
    return {all, 0};
  const Words two{streams.Word(), index->Word()};
  return two.all && two.index ? two : Words{};
}

// Whether no page of the word was written since interval 'proven': PagesCleanImpl's two questions. 'older(first, last)': the pages' own
// serials, asked where the 256 pages' newest does not say it.
template <class Older>
[[gnu::always_inline]] inline bool Stand(uint32_t word, const uint8_t *groups, const uint32_t *supers, uint32_t proven, Older &&older) {
  const uint32_t first = word & 0x1FFFFu, last = first + (word >> 17);
  if (!CardGroupsStandQuick(groups, first, last)) [[unlikely]]  // (a word of 0 too: page 0)
    return false;
  if (first >> 8 == last >> 8 && supers[first >> 8] < proven) [[likely]]
    return true;
  return older(first, last);
}

}  // namespace renut::gpu::mesh_pages

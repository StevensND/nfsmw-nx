// tabletennis-nx (2026-12-29): whether a cached copy's guest range still holds the bytes it was made from, by its written pages
// (render/draw.cpp SameAsProven; pgr3_renut_page_hashes). Checked by tools/tests/copy_pages_rule_test.cpp.
//
// A store marks the page of its first byte. One that begins in a page's last bytes also writes the next page's first ones, so a page counts as
// written when it or the page before it was (texture_pages_rule.h ForPagesWritten). Before, that was asked of the range's first page only: a
// store over the border of two inner pages that changed the second alone was not seen.
// A page with only the one before it written can have changed in its first kTextureSpillBytes alone ('spill': where the generated code's marks
// are known to reach no further), and those have a hash of their own.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "renut_engine/gpu/render/texture_pages_rule.h"

namespace renut::gpu::copy_pages {

struct Stretch {
  size_t begin, end;  // bytes of the range; begin >= end: none
};
// The range's bytes in page 'page' (of physical memory), and those a store that began in the page before may have reached. The range:
// 'size' bytes from physical address 'offset'.
constexpr Stretch InPage(uint32_t offset, size_t size, uint32_t page, uint32_t page_bytes = kTexturePageBytes) {
  const uint64_t at = uint64_t(page) * kTexturePageBytes, end = uint64_t(offset) + size;
  const uint64_t lo = std::max<uint64_t>(at, offset), hi = std::min<uint64_t>(at + page_bytes, end);
  return {size_t(lo - offset), size_t(std::max(lo, hi) - offset)};
}

// 'pages': the hash of each page's bytes; 'heads': of each page's InPage(kTextureSpillBytes) (0 where there are none).
// next(from, to): the first page of from..to found written since the proof, or one past 'to'. hash(begin, end): of the range's bytes.
template <typename Next, typename Hash>
[[gnu::always_inline]] inline bool Same(uint32_t offset, size_t size, bool spill, const uint64_t *pages, const uint64_t *heads, Next &&next,
                                        Hash &&hash) {
  const uint32_t first = offset >> 12, last = uint32_t((uint64_t(offset) + size - 1) >> 12);
  return ForPagesWritten(first, last, [&](uint32_t from, uint32_t to) { return next(from == UINT32_MAX ? 0u : from, to); },
                         [&](uint32_t page, bool front) {
                           const bool head = front && spill;
                           const Stretch s = InPage(offset, size, page, head ? kTextureSpillBytes : kTexturePageBytes);
                           return s.begin >= s.end || hash(s.begin, s.end) == (head ? heads : pages)[page - first];
                         });
}
// The hashes taken, for a copy whose bytes have the hash 'whole'. false: the memory does not hold them any more (another thread stored while
// they were taken): these are the hashes of other bytes, and would call a copy of the old ones unchanged from then on.
template <typename Hash>
inline bool Take(uint32_t offset, size_t size, uint64_t whole, uint64_t *pages, uint64_t *heads, Hash &&hash) {
  const uint32_t first = offset >> 12, last = uint32_t((uint64_t(offset) + size - 1) >> 12);
  for (uint32_t page = first; page <= last; ++page) {
    const Stretch s = InPage(offset, size, page), h = InPage(offset, size, page, kTextureSpillBytes);
    pages[page - first] = hash(s.begin, s.end);
    heads[page - first] = h.begin < h.end ? hash(h.begin, h.end) : 0;
  }
  return hash(size_t(0), size) == whole;
}

}  // namespace renut::gpu::copy_pages

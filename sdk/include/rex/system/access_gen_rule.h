#pragma once
// Port 863 (watchdogs-nx 2026-12-05, its heap chunk generations; the readable memo of sasrt-nx, port 260): the chunks of
// a heap whose page-access generation an operation raises, and the chunk a readable answer is kept under.
//
// g_page_access_generation (xmemory.h) is raised by every heap operation that can take read access from a page, so every
// readable answer the renderer kept (render/draw.cpp GuestBytesReadable) went at the first decommit or release anywhere,
// a streaming game's every few frames. A heap now also has a generation of its own and one for each 16 MiB of its
// address range. An operation raises its heap's and those of the chunks its pages lie in (the whole table when the
// range reaches past the table's 64 chunks or is not inside the heap); an answer for a range inside one chunk is kept
// under that chunk's generation, any other under the heap's. A page changed in a chunk raises that chunk's generation, so
// a kept answer for any range with a page in it can no longer match: the rule below is the only thing that has to hold,
// and tools/tests/access_gen_rule_test.cpp checks it.
//
// Pure (tested alone).
#include <cstdint>

namespace rex::memory {

constexpr uint32_t kAccessGenShift = 24;  // 16 MiB a chunk
constexpr uint32_t kAccessGenChunks = 64;  // 1 GiB of a heap: the largest the 360's heaps are
constexpr uint32_t kAccessGenNone = UINT32_MAX;

// The chunks [*first, *last] that bytes [offset, offset + size) (offsets from the heap's base) touch, widened by `slop`
// bytes at the end (an operation whose last page is only known as a count of pages). A range that starts or ends past the
// table, or an empty one (size 0 is treated as one byte): every chunk.
inline void AccessGenChunks(uint64_t offset, uint64_t size, uint64_t slop, uint32_t* first, uint32_t* last) {
  const uint64_t end = offset + (size ? size : 1) - 1 + slop;  // 64 bits: a size near 4 GB cannot wrap
  const uint64_t c0 = offset >> kAccessGenShift, c1 = end >> kAccessGenShift;
  if (c1 >= kAccessGenChunks || c0 > c1) {
    *first = 0;
    *last = kAccessGenChunks - 1;
    return;
  }
  *first = uint32_t(c0);
  *last = uint32_t(c1);
}

// The chunk an answer for bytes [lo, hi] (offsets from the heap's base, lo <= hi) is kept under: their chunk when both
// are in one, else kAccessGenNone (the heap's generation).
inline uint32_t AccessGenChunkOf(uint64_t lo, uint64_t hi) {
  if (lo > hi) return kAccessGenNone;
  const uint64_t c = lo >> kAccessGenShift;
  return (c == (hi >> kAccessGenShift) && c < kAccessGenChunks) ? uint32_t(c) : kAccessGenNone;
}

}  // namespace rex::memory

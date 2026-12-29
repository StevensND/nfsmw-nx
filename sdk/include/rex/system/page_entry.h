#pragma once
/**
 * @file        rex/system/page_entry.h
 * @brief       A page of a guest heap's page table, and the loops over a range of them.
 *
 * Port 1487 (host code round, 2026-12-27). The entry is 8 bytes; it was 16, because the last field, 14 bits that nothing
 * uses, did not fit behind the 30 before it and took a word of its own: 10 MB of page tables for the eight heaps, half
 * of it never read. And the loops of BaseHeap (xmemory.cpp) take an entry as one word: one load, one store, where they
 * read and wrote field by field. tools/tests/page_entry_test.cpp holds them against the loops as they were.
 */

#include <cstdint>

namespace rex::memory {

// Describes a single page in the page table.
union PageEntry {
  uint64_t qword;
  struct {
    // Base address of the allocated region in 4k pages.
    uint32_t base_address : 20;
    // (12 bits unused: the next field begins the second half)
    // Total number of pages in the allocated region in 4k pages.
    uint32_t region_page_count : 20;
    // Protection bits specified during region allocation.
    // Composed of bits from MemoryProtectFlag.
    uint32_t allocation_protect : 4;
    // Current protection bits as of the last Protect.
    // Composed of bits from MemoryProtectFlag.
    uint32_t current_protect : 4;
    // Allocation state of the page as a MemoryAllocationFlag bit mask.
    uint32_t state : 2;
    uint32_t reserved : 2;
  };
};
static_assert(sizeof(PageEntry) == 8);  // (Save and Restore write qword)

namespace page_entry {

// The fields as parts of the word.
inline uint64_t Word(uint32_t base_address, uint32_t region_page_count, uint32_t allocation_protect, uint32_t current_protect,
                     uint32_t state) {
  PageEntry e;
  e.qword = 0;
  e.base_address = base_address;
  e.region_page_count = region_page_count;
  e.allocation_protect = allocation_protect;
  e.current_protect = current_protect;
  e.state = state;
  return e.qword;
}

// Whether a region begins at page `page` (`at`: its entry). The entry of a free page is 0: base 0, which is also what the heap's own first
// page has, so the pages of the region are asked too.
inline bool StartsRegion(PageEntry at, uint32_t page) { return at.base_address == page && at.region_page_count != 0; }

// One page a turn, no unrolled or vector copy of the loop: it is a page or a few as a rule, and beside a large range the
// kernel's calls are what counts.
template <class T>
[[gnu::always_inline]] inline void OneAtATime([[maybe_unused]] T& at) {
#if defined(__GNUC__)
  __asm__("" : "+r"(at));
#endif
}

// `kept` of each entry first..last (none if first is above last) and `word` over it. Returns how many had no state (were free).
inline uint32_t Assign(PageEntry* table, uint32_t first, uint32_t last, uint64_t kept, uint64_t word) {
  const uint64_t state = Word(0, 0, 0, 0, ~0u);
  uint32_t free = 0;
  for (uint32_t i = first; i <= last; ++i) {
    OneAtATime(i);
    const uint64_t old = table[i].qword;
    free += (old & state) == 0;
    table[i].qword = (old & kept) | word;
  }
  return free;
}
// The same without the count.
inline void Change(PageEntry* table, uint32_t first, uint32_t last, uint64_t kept, uint64_t word) {
  for (uint32_t i = first; i <= last; ++i) {
    OneAtATime(i);
    table[i].qword = (table[i].qword & kept) | word;
  }
}

// The first of the entries first..last that is of another region than first's (kRegion), or else lacks a bit of `state` (kState).
enum class Differs { kNot, kRegion, kState };
inline Differs FindOther(const PageEntry* table, uint32_t first, uint32_t last, uint32_t state) {
  const uint64_t region = Word(~0u, 0, 0, 0, 0), has = Word(0, 0, 0, 0, state);
  const uint64_t wanted = (table[first].qword & region) | has;
  for (uint32_t i = first; i <= last; ++i) {
    OneAtATime(i);
    if (const uint64_t wrong = (table[i].qword & (region | has)) ^ wanted) return wrong & region ? Differs::kRegion : Differs::kState;
  }
  return Differs::kNot;
}

// The end (at most `end`) of the entries from first on whose word is `like` in the bits of `mask`.
inline uint32_t AlikeUntil(const PageEntry* table, uint32_t first, uint32_t end, uint64_t like, uint64_t mask) {
  uint32_t i = first;
  while (i < end && !((table[i].qword ^ like) & mask)) {
    ++i;
    OneAtATime(i);
  }
  return i;
}

// Whether every entry first..last can be read, and whether every one can be written (`write` or `write << 2`, write-combined).
struct Access {
  bool readable, writable;
};
inline Access AccessOf(const PageEntry* table, uint32_t first, uint32_t last, uint32_t read, uint32_t write) {
  uint64_t every = ~0ull, every_combined = ~0ull;
  const PageEntry* const end = table + last;
  for (const PageEntry* p = table + first; p <= end; ++p) {
    OneAtATime(p);
    const uint64_t word = p->qword;
    every &= word;
    every_combined &= word | word >> 2;
  }
  return {(every & Word(0, 0, 0, read, 0)) != 0, (every_combined & Word(0, 0, 0, write, 0)) != 0};
}

}  // namespace page_entry
}  // namespace rex::memory

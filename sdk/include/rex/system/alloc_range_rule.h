#pragma once
// Port 554 (watchdogs-nx's rehatched-sdk.patch, itsv1eds/watchdogs-nx at 8b9573a9, 2026-12-03): the pages a ranged
// allocation (BaseHeap::AllocRange) may use. Its high address is the inclusive last byte the caller allows
// (MmAllocatePhysicalMemoryEx's maximum, a stack range's end, a heap's last byte). The base rounded it UP to the
// allocation's alignment and took the page holding that, so a top-down allocation could end up to an alignment past the
// limit the game asked for (a 256 MB limit, 0x0FFFFFFF, and 64 KB alignment: its last page at 0x10000000), and a last
// byte within an alignment of 4 GB wrapped to 0 and failed. Exact form: the last page lying wholly at or below the high
// address. `exact` false: as before (memory_alloc_range_exact = false).
//
// Pure (tested alone: tools/tests/alloc_range_rule_test.cpp).
#include <algorithm>
#include <cstdint>

namespace rex::memory {

struct AllocRangePages {
  bool ok = false;
  const char *why = nullptr;  // "range" or "page range" when not ok (the two errors AllocRange logs)
  uint32_t low_address = 0, high_address = 0;  // after the clamps (what AllocRange logged before)
  uint32_t low_page = 0, high_page = 0;
};

// heap_base / heap_size: the heap's first byte and size; page_shift: log2 of its page size; table_pages: its page table's
// length; low / high: the caller's range (high inclusive); alignment: already rounded up to the page size.
inline AllocRangePages AllocRangePagesOf(uint32_t heap_base, uint32_t heap_size, uint32_t page_shift,
                                         uint32_t table_pages, uint32_t low, uint32_t high, uint32_t alignment,
                                         bool exact) {
  AllocRangePages r;
  const auto align_up = [](uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); };  // rex::align's form
  const uint32_t heap_last = heap_base + (heap_size - 1);
  r.low_address = std::max(heap_base, align_up(low, alignment));
  r.high_address = std::min(heap_last, exact ? high : align_up(high, alignment));
  if (r.high_address < r.low_address || table_pages == 0) {
    r.why = "range";
    return r;
  }
  r.low_page = (r.low_address - heap_base) >> page_shift;
  if (exact) {
    const uint64_t pages_through_high = (uint64_t(r.high_address) - heap_base + 1) >> page_shift;
    if (pages_through_high == 0) {  // the range ends inside the heap's first page: no whole page
      r.why = "range";
      return r;
    }
    r.high_page = uint32_t(pages_through_high - 1);
  } else {
    r.high_page = (r.high_address - heap_base) >> page_shift;
  }
  r.low_page = std::min(table_pages - 1, r.low_page);
  r.high_page = std::min(table_pages - 1, r.high_page);
  if (r.high_page < r.low_page) {
    r.why = "page range";
    return r;
  }
  r.ok = true;
  return r;
}

// Port 1295 (2026-12-27): whether a fixed allocation's pages, `count` from page `start` on, all lie in a heap of
// `table_pages` pages. BaseHeap::AllocFixed let the last page be table_pages itself, one past the table: the entry behind
// the table's end was read and written (the host's memory) and the first page of what follows the heap committed.
// (count 0: no page at all, as before: refused at page 0 only.)
constexpr bool FixedPagesFit(uint32_t start, uint32_t count, uint32_t table_pages) {
  const uint32_t last = start + count - 1;
  return start < table_pages && last < table_pages;
}

// Port 994 (Transformers3DOTM-NX, mzy1996, 2026-12-26): BaseHeap::Alloc keeps the top of the two virtual heaps free for
// stacks and the kernel's own blocks: 240 MB of the 64 KB heap's 1008, 256 MB of the 4 KB heap's 1024. A block that fits
// only with part of that failed, where the 360, whose stacks lie elsewhere, gives it. The first try stays as it was; only
// when it finds nothing the range is widened, up to the last 32 MB (64 KB heap) or 128 MB (4 KB heap: AllocSystemHeap's
// blocks), and searched from the bottom, so the top goes last. 0: no second try (heaps without a margin).
inline uint32_t AllocTopMargin(bool guest_virtual, uint32_t page_size) {
  return !guest_virtual ? 0 : page_size == 0x10000 ? 0x0F000000u : 0x10000000u;
}
inline uint32_t AllocTopMarginSecondTry(bool guest_virtual, uint32_t page_size) {
  return !guest_virtual ? 0 : page_size == 0x10000 ? 0x02000000u : 0x08000000u;
}

}  // namespace rex::memory

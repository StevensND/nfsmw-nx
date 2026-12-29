/**
 * Port 474 (2026-12-01; the idea from naruto-rise-of-a-ninja-nx's heap_free_bitmap, its commit 25159ed; this is the
 * base's own code): a guest heap's pages as bits, one per page, set while the page's state is not 0 (reserved or
 * committed), and the searches BaseHeap::AllocRange makes over them a 64-bit word at a time.
 *
 * FindFreeRun gives exactly the page the page table's linear scan gives (the lowest aligned base, or the highest when
 * top down, whose `count` pages are all free): it tries the same bases in the same order and only skips bases that
 * hold a page it has found used. Pure functions over the words, so tools/tests/heap_used_bitmap_test.cpp checks them
 * against that scan without the SDK.
 */
#pragma once

#include <algorithm>
#include <bit>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rex::memory::page_bits {

constexpr uint32_t kNone = UINT32_MAX;
// FindFreeRun: a bottom-up search from a `low` that is not a multiple of the stride. The linear scan steps from it by
// the stride when its base page is used (bases off the stride's multiples) and rounds to the multiples elsewhere, so
// the caller keeps the scan for it (heaps start on 256 MB, so a low address aligned to the request is aligned here).
constexpr uint32_t kScan = UINT32_MAX - 1;

inline bool Used(const std::vector<uint64_t>& bits, uint32_t page) {
  const size_t word = page >> 6;
  return word >= bits.size() || ((bits[word] >> (page & 63)) & 1u);  // past the end counts as used
}

// Sets (used) or clears the bits of pages [first, first + count). Pages past the words are left alone.
inline void Mark(std::vector<uint64_t>& bits, uint32_t first, uint32_t count, bool used) {
  if (!count || bits.empty()) {
    return;
  }
  uint64_t end = uint64_t(first) + count;  // one past the last
  const uint64_t limit = uint64_t(bits.size()) * 64;
  if (first >= limit) {
    return;
  }
  if (end > limit) {
    end = limit;
  }
  uint64_t page = first;
  while (page < end) {
    const size_t word = size_t(page >> 6);
    const uint32_t lo = uint32_t(page & 63);
    const uint32_t n = uint32_t(std::min<uint64_t>(64 - lo, end - page));
    const uint64_t mask = (n == 64 ? ~0ull : ((1ull << n) - 1)) << lo;
    bits[word] = used ? (bits[word] | mask) : (bits[word] & ~mask);
    page += n;
  }
}

// The first used page in [first, last], or kNone.
inline uint32_t FirstUsed(const std::vector<uint64_t>& bits, uint32_t first, uint32_t last) {
  if (first > last) {
    return kNone;
  }
  size_t word = first >> 6;
  const size_t last_word = last >> 6;
  if (word >= bits.size()) {
    return first;  // past the end: used
  }
  uint64_t w = bits[word] & (~0ull << (first & 63));
  while (true) {
    if (word == last_word) {
      const uint32_t hi = last & 63;
      w &= hi == 63 ? ~0ull : ((1ull << (hi + 1)) - 1);
    }
    if (w) {
      return uint32_t(word * 64 + uint32_t(std::countr_zero(w)));
    }
    if (word == last_word) {
      return kNone;
    }
    ++word;
    if (word >= bits.size()) {
      return uint32_t(word * 64);  // past the end: used
    }
    w = bits[word];
  }
}

// The last used page in [first, last], or kNone.
inline uint32_t LastUsed(const std::vector<uint64_t>& bits, uint32_t first, uint32_t last) {
  if (first > last) {
    return kNone;
  }
  if ((size_t(last) >> 6) >= bits.size()) {
    return last;  // past the end: used
  }
  size_t word = last >> 6;
  const size_t first_word = first >> 6;
  const uint32_t hi = last & 63;
  uint64_t w = bits[word] & (hi == 63 ? ~0ull : ((1ull << (hi + 1)) - 1));
  while (true) {
    if (word == first_word) {
      w &= ~0ull << (first & 63);
    }
    if (w) {
      return uint32_t(word * 64 + 63 - uint32_t(std::countl_zero(w)));
    }
    if (word == first_word) {
      return kNone;
    }
    --word;
    w = bits[word];
  }
}

// Port 616 (f3-nx v1.0.2, YottaImoto/F3NX 5c276b60, its page_bits.h): the first free (0) page in [first, last], or
// kNone (past the words counts as used).
inline uint32_t FirstFree(const std::vector<uint64_t>& bits, uint32_t first, uint32_t last) {
  if (first > last) {
    return kNone;
  }
  size_t word = first >> 6;
  const size_t last_word = last >> 6;
  if (word >= bits.size()) {
    return kNone;  // past the end: used
  }
  const size_t max_word = std::min(last_word, bits.size() - 1);
  uint64_t w = (~bits[word]) & (~0ull << (first & 63));
  while (true) {
    if (word == last_word) {
      const uint32_t hi = last & 63;
      w &= hi == 63 ? ~0ull : ((1ull << (hi + 1)) - 1);
    }
    if (w) {
      return uint32_t(word * 64 + uint32_t(std::countr_zero(w)));
    }
    if (word == max_word) {
      return kNone;
    }
    ++word;
    w = ~bits[word];
  }
}

// Port 616: the last free (0) page in [first, last], or kNone (past the words counts as used).
inline uint32_t LastFree(const std::vector<uint64_t>& bits, uint32_t first, uint32_t last) {
  if (first > last || bits.empty()) {
    return kNone;
  }
  const uint32_t limit = uint32_t(std::min<uint64_t>(uint64_t(bits.size()) * 64 - 1, UINT32_MAX));
  if (last > limit) {
    last = limit;
    if (first > last) {
      return kNone;
    }
  }
  size_t word = last >> 6;
  const size_t first_word = first >> 6;
  const uint32_t hi = last & 63;
  uint64_t w = (~bits[word]) & (hi == 63 ? ~0ull : ((1ull << (hi + 1)) - 1));
  while (true) {
    if (word == first_word) {
      w &= ~0ull << (first & 63);
    }
    if (w) {
      return uint32_t(word * 64 + 63 - uint32_t(std::countl_zero(w)));
    }
    if (word == first_word) {
      return kNone;
    }
    --word;
    w = ~bits[word];
  }
}

// Port 1692 (host code round, 2026-12-27): the bits with a row above them, a bit for each word that has a free page. The two walks past used
// pages (LastFree at every top-down allocation of a packed heap: 100 MB of 4 KB pages are 400 words, 50 lines) step over 64 full words, 16 MB of
// 4 KB pages, at a time. The same answers: a word without a bit has no free page, which is what the walk found out one by one.
struct UsedPages {
  std::vector<uint64_t> bits;
  std::vector<uint64_t> open;

  // From bits, after they were written from outside.
  void CountOpen() {
    open.assign((bits.size() + 63) / 64, 0);
    for (size_t i = 0; i < bits.size(); ++i) {
      open[i >> 6] |= uint64_t(bits[i] != ~0ull) << (i & 63);
    }
  }
};

inline void Mark(UsedPages& pages, uint32_t first, uint32_t count, bool used) {
  Mark(pages.bits, first, count, used);
  const size_t words = pages.bits.size();
  if (!count || (first >> 6) >= words) {
    return;
  }
  const size_t last_word = size_t(std::min<uint64_t>((uint64_t(first) + count - 1) >> 6, words - 1));
  for (size_t word = first >> 6; word <= last_word; ++word) {
    const uint64_t bit = 1ull << (word & 63);
    uint64_t& row = pages.open[word >> 6];
    row = pages.bits[word] != ~0ull ? (row | bit) : (row & ~bit);
  }
}

inline uint32_t FirstUsed(const UsedPages& pages, uint32_t first, uint32_t last) { return FirstUsed(pages.bits, first, last); }
inline uint32_t LastUsed(const UsedPages& pages, uint32_t first, uint32_t last) { return LastUsed(pages.bits, first, last); }

inline uint32_t FirstFree(const UsedPages& pages, uint32_t first, uint32_t last) {
  if (first > last || (first >> 6) >= pages.bits.size()) {
    return kNone;  // (past the end: used)
  }
  size_t word = first >> 6;
  uint64_t w = ~pages.bits[word] & (~0ull << (first & 63));
  if (!w) {  // on to the next word with a free page
    const size_t from = word + 1;
    size_t row = from >> 6;
    if (row >= pages.open.size()) {
      return kNone;
    }
    uint64_t r = pages.open[row] & (~0ull << (from & 63));
    while (!r) {
      if (++row >= pages.open.size() || row > (size_t(last) >> 12)) {
        return kNone;
      }
      r = pages.open[row];
    }
    word = row * 64 + size_t(std::countr_zero(r));
    w = ~pages.bits[word];
  }
  const uint64_t page = uint64_t(word) * 64 + uint32_t(std::countr_zero(w));
  return page <= last ? uint32_t(page) : kNone;
}

inline uint32_t LastFree(const UsedPages& pages, uint32_t first, uint32_t last) {
  if (first > last || pages.bits.empty()) {
    return kNone;
  }
  last = uint32_t(std::min<uint64_t>(last, uint64_t(pages.bits.size()) * 64 - 1));  // (past the end: used)
  size_t word = last >> 6;
  uint64_t w = ~pages.bits[word] & (~0ull >> (63 - (last & 63)));
  if (!w) {  // back to the next word with a free page
    if (!word) {
      return kNone;
    }
    const size_t from = word - 1;
    size_t row = from >> 6;
    uint64_t r = pages.open[row] & (~0ull >> (63 - (from & 63)));
    while (!r) {
      if (row <= (size_t(first) >> 12)) {
        return kNone;
      }
      r = pages.open[--row];
    }
    word = row * 64 + 63 - size_t(std::countl_zero(r));
    w = ~pages.bits[word];
  }
  const uint32_t page = uint32_t(word * 64 + 63 - uint32_t(std::countl_zero(w)));
  return page >= first ? page : kNone;
}

// The base page of `count` free pages in [low, high] (the run inside it), on the scan's alignment `stride` (pages),
// as BaseHeap::AllocRange's linear scan finds it, or kNone. low <= high, count >= 1, stride >= 1.
// Port 616 (f3-nx v1.0.2; heap_used_bitmap_skip_runs): `skip_used_runs` steps past a whole run of used pages at a used
// page (FirstFree / LastFree, 64 pages a word) instead of to the next base after that page: a packed heap (top-down
// physical memory, Fallout 3's loads) is crossed a word at a time. Every base it skips holds a used page, so the answer is
// the same (tools/tests/heap_used_bitmap_test.cpp checks both forms against the scan). The stride's rounding is a mask
// when it is a power of two. false: the steps as before.
// (Port 1692: Bits is the vector or UsedPages.)
template <typename Bits>
inline uint32_t FindFreeRun(const Bits& bits, uint32_t low, uint32_t high, uint32_t count,
                            uint32_t stride, bool top_down, bool skip_used_runs = true) {
  if (!count || !stride || high < low || uint64_t(count) > uint64_t(high) - low + 1) {
    return kNone;
  }
  const uint32_t max_base = high + 1 - count;
  const bool pow2 = skip_used_runs && (stride & (stride - 1)) == 0;
  const uint64_t mask = uint64_t(stride) - 1;
  if (top_down) {
    // The scan: from max_base rounded down to the stride, down to low; at a used page p of the range, on to the
    // highest base whose range ends before p (port 616: before the run of used pages that ends at p, LastFree).
    int64_t base = pow2 ? int64_t(max_base & ~uint32_t(mask)) : int64_t(max_base) - int64_t(max_base % stride);
    const uint32_t min_end = low + count - 1;  // the end page of the lowest base
    while (base >= int64_t(low)) {
      const uint32_t p = FirstUsed(bits, uint32_t(base), uint32_t(base) + count - 1);
      if (p == kNone) {
        return uint32_t(base);
      }
      if (!skip_used_runs) {
        if (p < count) {
          return kNone;  // no base below p fits
        }
        int64_t next = int64_t(p) - int64_t(count);
        next -= next % stride;
        base = next;
        continue;
      }
      if (p <= min_end) {
        return kNone;  // no base from low on ends before p
      }
      const uint32_t free_end = LastFree(bits, min_end, p - 1);
      if (free_end == kNone) {
        return kNone;  // every page from min_end to p is used: no base's last page is free
      }
      int64_t next = int64_t(free_end) + 1 - int64_t(count);  // >= low: free_end >= min_end
      next = pow2 ? (next & ~int64_t(mask)) : (next - next % stride);
      base = next;
    }
    return kNone;
  }
  if (pow2 ? (low & mask) != 0 : (low % stride) != 0) {
    return kScan;
  }
  // The scan: from low up; at a used page p of the range, on to the next aligned base after it. The last used page of
  // the range is the same answer sooner (every base up to it holds it); port 616: then past the run of used pages after
  // it (FirstFree), whose pages no base can start on.
  uint64_t base = low;
  while (base <= max_base) {
    const uint32_t p = LastUsed(bits, uint32_t(base), uint32_t(base) + count - 1);
    if (p == kNone) {
      return uint32_t(base);
    }
    if (!skip_used_runs) {
      base = (uint64_t(p) + 1 + stride - 1) / stride * stride;
      continue;
    }
    if (uint64_t(p) + 1 > max_base) {
      return kNone;
    }
    const uint32_t free_start = FirstFree(bits, p + 1, max_base);
    if (free_start == kNone) {
      return kNone;
    }
    base = pow2 ? ((uint64_t(free_start) + mask) & ~mask) : ((uint64_t(free_start) + stride - 1) / stride * stride);
  }
  return kNone;
}

}  // namespace rex::memory::page_bits

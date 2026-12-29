// Port 1166 (BAO-NX, FurryLilManChild, 2026-12-26; renut_heap_snapshot_every): what fills the Switch's heap, whoever took
// it: newlib's chunks lie one after another from the heap's start to its top chunk, each with its size, so a walk counts
// the blocks in use by their exact size, and the small ones also by their first word when that points into the program (a
// C++ object's vtable: aarch64-none-elf-nm names it). Two snapshots minutes apart name what grows: a leak.
//
// The walk itself is here, without the platform, for tools/tests/heap_snapshot_test.cpp. It writes nothing and
// allocates nothing (the caller holds malloc's lock), and it stops at the first thing that is no chunk (memory another
// caller took from sbrk): the rest is reported as not walked.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

#include <fmt/format.h>

namespace renut::gpu::heap_snapshot {

// newlib's chunk (dlmalloc 2.6): the size of the one before at +0 (when that is free), its own at +8 with bit 0 = the one
// before is in use, the block at +16.
constexpr uint64_t kPrevInUse = 1, kFlags = 15, kMinChunk = 32;
constexpr uint64_t kSizeMask = (uint64_t(1) << 36) - 1;

struct Kind {
  uint64_t key = 0;  // the chunk's size, and from bit 36 the first word's offset in the image / 16 (0: none)
  uint32_t count = 0, first = 0;
};
struct Table {
  static constexpr uint32_t kBits = 14, kKinds = 1u << kBits, kProbes = 64;
  Kind kinds[kKinds];
  bool taken = false;  // whether `first` holds a snapshot
};
struct Totals {
  uint64_t used = 0, used_blocks = 0, free_bytes = 0, free_pieces = 0, largest_free = 0;
  uint64_t not_counted = 0;  // of sizes the table had no room for
  uint64_t not_walked = 0;   // from the first thing that is no chunk to the top
};

// The chunks in [begin, top); `top` is the top chunk (never counted). `image` .. `image_end`: the program's code and data.
inline Totals Walk(uintptr_t begin, uintptr_t top, uintptr_t image, uintptr_t image_end, Table &table) {
  Totals t;
  for (Kind &k : table.kinds)
    k.count = 0;
  const auto word = [](uintptr_t at) { return *reinterpret_cast<const volatile uint64_t *>(at); };
  uintptr_t at = (begin + 15) & ~uintptr_t(15);
  while (begin && at < top) {
    const uint64_t size = word(at + 8) & ~kFlags;
    if (size < kMinChunk || size > top - at) {
      t.not_walked = top - at;
      break;
    }
    const uintptr_t next = at + size;
    if (word(next + 8) & kPrevInUse) {
      t.used += size;
      ++t.used_blocks;
      uint64_t key = size & kSizeMask;
      if (size <= 2048) {  // (a larger block's pages may be lent away: thread stacks, transfer memory)
        const uint64_t first = word(at + 16);
        if (first >= image && first < image_end)
          key |= ((first - image) >> 4) << 36;
      }
      uint32_t h = uint32_t((key * 0x9E3779B97F4A7C15ull) >> (64 - Table::kBits));
      bool counted = false;
      for (uint32_t i = 0; i < Table::kProbes && !counted; ++i, h = (h + 1) % Table::kKinds) {
        Kind &k = table.kinds[h];
        if (k.key == 0)
          k.key = key;
        if (k.key == key) {
          ++k.count;
          counted = true;
        }
      }
      if (!counted)
        t.not_counted += size;
    } else {
      t.free_bytes += size;
      ++t.free_pieces;
      t.largest_free = std::max(t.largest_free, size);
    }
    at = next;
  }
  if (!table.taken) {
    for (Kind &k : table.kinds)
      k.first = k.count;
    table.taken = true;
  }
  return t;
}

// The `most` kinds with the most bytes (growth: with the most more than in the first snapshot), of at least `at_least`.
inline std::string Biggest(const Table &table, bool growth, uint32_t most = 24, uint64_t at_least = 1 << 20) {
  std::string out;
  int64_t under = INT64_MAX;
  uint32_t under_index = 0;
  for (uint32_t shown = 0; shown < most; ++shown) {  // the next smaller each time (equal ones by their place)
    int64_t best = 0;
    uint32_t best_index = Table::kKinds;
    for (uint32_t i = 0; i < Table::kKinds; ++i) {
      const Kind &k = table.kinds[i];
      const int64_t bytes = int64_t(k.key & kSizeMask) * (int64_t(k.count) - (growth ? int64_t(k.first) : 0));
      if (bytes > best && (bytes < under || (bytes == under && i > under_index))) {
        best = bytes;
        best_index = i;
      }
    }
    if (best_index == Table::kKinds || uint64_t(best) < at_least)
      break;
    const Kind &k = table.kinds[best_index];
    out += fmt::format("{}{:.1f} MB = {} x {}", shown ? "; " : "", double(best) / 1048576.0,
                       int64_t(k.count) - (growth ? int64_t(k.first) : 0), k.key & kSizeMask);
    if (k.key >> 36)
      out += fmt::format(" (image+0x{:x})", (k.key >> 36) << 4);
    under = best;
    under_index = best_index;
  }
  return out.empty() ? std::string("nothing over the least") : out;
}

}  // namespace renut::gpu::heap_snapshot

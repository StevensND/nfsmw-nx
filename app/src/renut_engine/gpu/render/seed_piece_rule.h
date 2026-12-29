// Port 1145 (cars2-nx, Bizzero's 6dbd283d0, 2026-12-26; renut_gpu_pending_seed_compute): which pieces of a pending export's window
// fetch_copy_cs can copy into a new one. Pure: tools/tests/seed_piece_rule_test.cpp.
#pragma once

#include <cstdint>

namespace renut::gpu::seed_piece {

inline constexpr uint32_t kWordsPerGroup = 64;     // fetch_copy_cs's numthreads
inline constexpr uint32_t kMostGroups = 65535;     // a dispatch's

constexpr uint32_t Groups(uint32_t bytes) { return (bytes / 4u + kWordsPerGroup - 1u) / kWordsPerGroup; }

// Whole words, in reach of one dispatch, inside both buffers (offsets in FetchCopyPush are 32 bits), and, in one buffer, two
// ranges apart: its threads run in no order.
constexpr bool Copyable(uint64_t source, uint64_t source_capacity, uint64_t dest, uint64_t dest_capacity, uint32_t bytes,
                        bool same_buffer) {
  if (!bytes || ((source | dest | bytes) & 3u) || bytes / 4u > uint64_t(kMostGroups) * kWordsPerGroup)
    return false;
  if (source > source_capacity || bytes > source_capacity - source || dest > dest_capacity || bytes > dest_capacity - dest ||
      source + bytes > 0xFFFFFFFFull || dest + bytes > 0xFFFFFFFFull)
    return false;
  return !same_buffer || source + bytes <= dest || dest + bytes <= source;
}

}  // namespace renut::gpu::seed_piece

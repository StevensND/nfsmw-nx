// Port 1440 (host code round, 2026-12-27): whether the draw capture pool keeps a capture given back to it, as three numbers
// read before the pool's lock (queued.cpp, CapturePool::GiveBatch; the switches behind them were read under it for each of a
// batch's captures).
//
// With small captures (banjo_renut_small_captures) the pool holds up to 'small_count' captures and the byte cap holds from the
// first; without, up to 'max_count' (renut_capture_pool_count), the byte cap only from 'free_count' on.
#pragma once

#include <cstddef>

namespace renut::gpu {

struct PoolKeepRule {
  size_t max_count, bytes_from, max_bytes;

  static constexpr PoolKeepRule Make(bool small, size_t small_count, size_t max_count, size_t free_count, size_t max_bytes) {
    return {small ? small_count : max_count, small ? size_t(0) : free_count, max_bytes};
  }
  // 'count' captures of 'held' bytes are in the pool; one of 'bytes' comes.
  constexpr bool Keeps(size_t count, size_t held, size_t bytes) const {
    return !(count >= max_count || (count >= bytes_from && held + bytes > max_bytes));
  }
};

}  // namespace renut::gpu

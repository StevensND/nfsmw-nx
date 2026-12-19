/**
 * @file    gpu/render/upload_ring_sizes.h
 * @brief   Port 506 (dmc_devil-nx v1.0.1; dmc_upload_ring_reclaim): the smaller upload chunks tried after a reclaim.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace renut::gpu {

// The chunk sizes UploadRing::AddChunk tries, in order, after the full size failed twice (before and after the
// reclaim): 8 MB, 4 MB, the request rounded up to 1 MB (at least 1 MB), then the request itself; only those below the
// full size, none below the request, none zero, none twice. Returns how many it wrote to 'out' (4 at most).
inline size_t UploadChunkFallbacks(uint64_t size, uint64_t min_size, uint64_t out[4]) {
  constexpr uint64_t mb = uint64_t(1) << 20;
  const uint64_t floor = min_size > mb ? min_size : mb;
  const uint64_t rounded = (floor + mb - 1) & ~(mb - 1);
  const uint64_t candidates[4] = {8 * mb, 4 * mb, rounded, min_size};
  size_t n = 0;
  for (uint64_t c : candidates) {
    if (c == 0 || c >= size || c < min_size)
      continue;
    bool repeated = false;
    for (size_t i = 0; i < n; ++i)
      repeated = repeated || out[i] == c;
    if (!repeated)
      out[n++] = c;
  }
  return n;
}

}  // namespace renut::gpu

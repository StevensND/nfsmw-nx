/**
 * @file    gpu/render/texture_epoch_filter.h
 * @brief   Port 1613 (host code round 2, 2026-12-27): which of the texture epochs' buckets (textures.h: 4,096 counts by a texture's
 *          page, 4,096 by its header's address) were raised in this texture frame or the one before, as a set of 1,024
 *          bits (four cache lines, two of them read for an answer). An answer whose epoch was read or compared in one of these two frames still holds
 *          while neither of its two buckets is in the set: no count of it moved since. A bucket in the set says nothing
 *          (another bucket's bit, or raised before the answer was): then the counts are compared, as before. Checked by
 *          tools/tests/texture_epoch_filter_test.cpp.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

struct alignas(64) TextureEpochFilter {
  static constexpr uint32_t kWords = 16;
  struct Pair {
    uint64_t either;  // raised in this frame or the one before
    uint64_t now;     // in this frame
  };
  Pair pairs[kWords] = {};  // (side by side: a raise is one pair read and written)

  void Raise(uint32_t bucket) {
    const uint64_t bit = uint64_t(1) << (bucket & 63);
    Pair &p = pairs[bucket / 64 % kWords];
    p = {p.either | bit, p.now | bit};
  }
  void NextFrame() {
    for (Pair &p : pairs)
      p = {p.now, 0};
  }
  [[gnu::always_inline]] bool MaybeRaised(uint32_t bucket_a, uint32_t bucket_b) const {
    return ((pairs[bucket_a / 64 % kWords].either >> (bucket_a & 63) | pairs[bucket_b / 64 % kWords].either >> (bucket_b & 63)) &
            1) != 0;
  }
};
static_assert(sizeof(TextureEpochFilter) == 256);

}  // namespace renut::gpu

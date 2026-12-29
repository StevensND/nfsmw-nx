// tabletennis-nx (2026-12-29, tt_fetch_words_kept): whether what a draw's vertex shader reads by address is what the draw before's read, by
// the words that name it. A pure rule: tools/tests/fetch_words_test.cpp.
//
// The kept fetch data stood only while no stream was set. A character is drawn in many meshes that share one buffer of bones: each sets its
// own vertices, and the bones' words stay. The data's place follows from the mask and each fetch constant's two words (as
// renut_fetch_upload_memo has it); an input's own entry from its stream's stride byte besides, and from the shader and the declaration.
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>

namespace renut::gpu::fetch_words {

constexpr uint32_t kMost = 4;       // the memo's slots: a draw that reads more is not named
constexpr uint32_t kStreams = 16;   // stream n is read through vertex fetch constant 95 - n: bit 31 - n of a mask

enum Stands : uint32_t { kNone = 0, kData = 1, kAll = 2 };

struct Kept {
  uint64_t word[kMost] = {};  // of the mask's bits, the lowest first, as stored
  uint8_t stride[kMost] = {};
  bool named = false;
};

[[gnu::always_inline]] inline uint8_t StrideOf(const uint8_t *strides, uint32_t bit) {
  return 31u - bit < kStreams ? strides[31u - bit] : uint8_t(0);
}
// 'constants': vertex fetch constant 64, two words each; 'strides': stream 0's stride byte.
inline void Take(Kept &k, const uint8_t *constants, const uint8_t *strides, uint32_t mask) {
  k.named = mask != 0 && uint32_t(std::popcount(mask)) <= kMost;
  if (!k.named)
    return;
  uint32_t n = 0;
  for (uint32_t bits = mask; bits; bits &= bits - 1, ++n) {
    const uint32_t bit = uint32_t(std::countr_zero(bits));
    std::memcpy(&k.word[n], constants + bit * 8, 8);
    k.stride[n] = StrideOf(strides, bit);
  }
}
// kData: the same data at the same place; kAll: the strides are the same too.
[[gnu::always_inline]] inline Stands Ask(const Kept &k, const uint8_t *constants, const uint8_t *strides, uint32_t mask) {
  if (!k.named)
    return kNone;
  uint64_t differ = 0;
  uint32_t other = 0, n = 0;
  for (uint32_t bits = mask; bits; bits &= bits - 1, ++n) {
    const uint32_t bit = uint32_t(std::countr_zero(bits));
    uint64_t now;
    std::memcpy(&now, constants + bit * 8, 8);
    differ |= now ^ k.word[n];
    other |= uint32_t(StrideOf(strides, bit) ^ k.stride[n]);
  }
  return differ ? kNone : other ? kData : kAll;
}

}  // namespace renut::gpu::fetch_words

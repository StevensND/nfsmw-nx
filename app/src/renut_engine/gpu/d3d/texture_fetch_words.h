/**
 * @file    gpu/d3d/texture_fetch_words.h
 * @brief   SetTexture's six fetch constant words from the texture's header, as what they change in the device's.
 *
 * Port 1403 (host code round, 2026-12-27): the words are the header's, but for the sampler state's bits, which stay the
 * device's. So no word has to be made to see that nothing changes: header and device are compared two words at a time as
 * they lie in guest memory (an exclusive or, less the bits that stay), and a word that changes is the device's with those
 * bits turned over. Only the two addresses and the mip range are worked out. No dependencies:
 * tools/tests/texture_fetch_words_test.cpp has it against the words as SetTexture makes them one by one.
 */
#pragma once

#include <cstdint>
#include <cstring>

namespace renut::gpu::native {

struct TextureFetchChange {
  uint64_t pair[3];  // words 0-1, 2-3 and 4-5: device ^ new, as read from guest memory on a little-endian host
};

// Two guest words that hold 'first' and 'second', as one little-endian host load reads them.
constexpr uint64_t GuestPair(uint32_t first, uint32_t second) {
  return __builtin_bswap64(uint64_t(first) << 32 | second);
}

// 'header': the texture's (words 7 to 12 are its fetch constant). 'fetch': the device's six words (words 0-5). 'max_level' and
// 'min_level': the sampler's MaxMipLevel and MinMipLevel bytes.
[[gnu::always_inline]] inline TextureFetchChange ChangedFetchWords(const uint8_t *header, const uint8_t *fetch, uint32_t max_level,
                                                                   uint32_t min_level) {
  const auto word = [](const uint8_t *p) { uint32_t v; std::memcpy(&v, p, 4); return v; };
  const auto pair = [](const uint8_t *p) { uint64_t v; std::memcpy(&v, p, 8); return v; };
  // D3D's GPU address of a CPU address (GpuAddress, d3d_native.h).
  const auto gpu = [](uint32_t a) { return (a & 0x1FFFFFFFu) + (((a >> 20) + 0x200u) & 0x1000u); };
  // Word 0 without bits 10-21 (the address modes), word 1 as a GPU address without bit 11 (the point border).
  const uint64_t first = word(header + 28) | uint64_t(__builtin_bswap32(gpu(__builtin_bswap32(word(header + 32))))) << 32;
  constexpr uint64_t kStay01 = GuestPair(0x003FFC00u, 0x800u);
  // Word 2 whole, word 3 without bits 19-30 (the filters).
  constexpr uint64_t kStay23 = GuestPair(0, 0x7FF80000u);
  // Word 4: only its mip range, the texture's narrowed by the sampler's. Word 5: the mips' address, without bits 0-8.
  const uint32_t t4 = __builtin_bswap32(word(header + 44));
  const uint32_t t5 = __builtin_bswap32(word(header + 48));
  const uint32_t own_max = (t4 >> 2) & 15, own_min = (t4 >> 6) & 15;
  const uint32_t max = own_max > max_level ? own_max : max_level;
  const uint32_t min = own_min < min_level ? own_min : min_level;
  const uint32_t range = (max & 15) << 2 | (min & 15) << 6;
  const uint32_t mips = (t5 & 0x1FFFFE00u) + (((t5 >> 20) + 0x200u) & 0x1000u);
  constexpr uint64_t kSet45 = uint64_t(0x3FCu) << 32 | 0xFFFFFE00u;
  const uint64_t last = ((uint64_t(range) << 32 | mips) ^ __builtin_bswap64(pair(fetch + 16))) & kSet45;
  return {{(first ^ pair(fetch)) & ~kStay01, (pair(header + 36) ^ pair(fetch + 8)) & ~kStay23, __builtin_bswap64(last)}};
}

}  // namespace renut::gpu::native

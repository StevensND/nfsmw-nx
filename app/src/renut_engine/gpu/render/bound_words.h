// tabletennis-nx (2026-12-29): the words that a pipeline gets of its vertex shader's bound fetches (render/draw.cpp FetchSpecWords): entry k's fetch index,
// offset, stride and byte order in one (constants 1361 + k), and the types of the entries 4-15 (980-984, 1389-1395). One rule for making them
// and for asking whether kept ones are still the block's: the two had each their own, which never agreed on a type of an entry not set.
// tools/tests/bound_words_test.cpp.
#pragma once
#include <bit>
#include <cstdint>

namespace renut::gpu::bound_words {

constexpr uint32_t kEntries = 16;
// What is given (the ssasr_gpu_vfetch_* keys).
enum How : uint32_t { kIndex = 1, kLayout = 2, kOrder = 4, kSelect = 8, kTypes = 16 };

// An entry set by the draw: its fetch index is a vertex fetch slot's.
[[gnu::always_inline]] inline bool Set(const uint32_t e[4]) { return e[0] - 64u < 32u; }
// 'slots': SharedConstants::vertex_fetch_slots, by fetch index.
[[gnu::always_inline]] inline uint32_t BoundWord(const uint32_t e[4], const uint32_t *slots, uint32_t how) {
  if (!Set(e))
    return 0;
  uint32_t w = (how & kIndex) ? 32u | (e[0] - 64u) : 0u;
  if ((how & kLayout) && (e[1] | e[2]) < 256u)
    w |= 64u | e[1] << 8 | e[2] << 16;
  if (how & kOrder)
    w |= 128u | (slots[e[0]] & 3u) << 24 | ((how & kSelect) ? 1u << 27 : 0u);
  return w;
}
// 'typed': the entries below it have their type given whatever they are (renut_fetch_spec_slots; 0: none).
[[gnu::always_inline]] inline uint32_t TypeWord(const uint32_t e[4], uint32_t k, uint32_t how, uint32_t typed) {
  return k < typed || ((how & kTypes) && Set(e)) ? e[3] + 1u : 0u;
}

// The words of a block whose set entries are in 'set' (the others are zero in all their words) into zeroed 'bound' and 'types_hi'.
inline void Words(const uint32_t (*entries)[4], const uint32_t *slots, uint32_t set, uint32_t how, uint32_t bound[16], uint32_t types_hi[12]) {
  for (uint32_t bits = set; bits; bits &= bits - 1) {
    const uint32_t k = uint32_t(std::countr_zero(bits));
    bound[k] = BoundWord(entries[k], slots, how);
    if (k >= 4)
      types_hi[k - 4] = TypeWord(entries[k], k, how, 0);
  }
}
// Whether words made of a block with the entries 'kept_set', by the same 'how' and 'typed', are those of this one. The entries set in neither
// are zero in both blocks, and so have the same words.
[[gnu::always_inline]] inline bool Same(const uint32_t (*entries)[4], const uint32_t *slots, uint32_t set, uint32_t kept_set, uint32_t how,
                                        uint32_t typed, const uint32_t kept_bound[16], const uint32_t kept_types_hi[12]) {
  uint32_t d = set ^ kept_set;
  for (uint32_t bits = set; bits; bits &= bits - 1) {
    const uint32_t k = uint32_t(std::countr_zero(bits));
    d |= BoundWord(entries[k], slots, how) ^ kept_bound[k];
    if (k >= 4)
      d |= TypeWord(entries[k], k, how, typed) ^ kept_types_hi[k - 4];
  }
  return d == 0;
}

}  // namespace renut::gpu::bound_words

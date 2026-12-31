// tabletennis-nx (2026-12-29, tt_begin_held): where a held draw's record (backend/queued.cpp WriteHeldMarks) has the bytes of one chunk of the
// device or of one group of shader constants. Behind the masks lie the chunks in the order of their bits, 64 bytes each (the short one has the
// highest bit, so it is the last), then the vertex shader's groups and the pixel shader's, from group 0 on (bit 63 - group: the highest bit first).
// tools/tests/held_record_rule_test.cpp
#pragma once

#include <bit>
#include <cstdint>

namespace renut::gpu::held_record {

inline constexpr uint32_t kUnit = 64;

// The chunk of 'bit' (one bit, set in 'named'), from the first chunk on.
constexpr uint32_t ChunkAt(uint64_t named, uint64_t bit) { return uint32_t(std::popcount(named & (bit - 1))) * kUnit; }
// The bytes of all chunks: where the groups begin. 'short_bit', 'short_bytes': the short chunk's (0: there is none).
constexpr uint32_t ChunkBytes(uint64_t named, uint64_t short_bit, uint32_t short_bytes) {
  return uint32_t(std::popcount(named & ~short_bit)) * kUnit + (named & short_bit ? short_bytes : 0);
}
// The group of 'bit' (one bit, set in 'groups'), from this stage's first group on.
constexpr uint32_t GroupAt(uint64_t groups, uint64_t bit) { return uint32_t(std::popcount(groups & ~(bit | (bit - 1)))) * kUnit; }

}  // namespace renut::gpu::held_record

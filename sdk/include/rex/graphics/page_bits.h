// Port 2046 (brazuca-nx, xsaja, 2026-12-28): whether every page from 'first' to 'last' (both counted) has its bit in 'flags', 64 pages a word
// (SharedMemory's page flags). Pure: tools/tests/page_bits_test.cpp.
#pragma once

#include <cstddef>
#include <cstdint>

namespace rex::graphics {

constexpr bool AllPagesSet(const uint64_t* flags, size_t words, uint32_t first, uint32_t last) {
  if (last < first) return true;
  if ((last >> 6) >= words) return false;  // (past the table: nothing is known of it)
  for (uint32_t i = first >> 6; i <= last >> 6; ++i) {
    uint64_t needed = ~uint64_t(0);
    if (i == first >> 6) needed &= ~uint64_t(0) << (first & 63);
    if (i == last >> 6) needed &= ~uint64_t(0) >> (63 - (last & 63));
    if ((flags[i] & needed) != needed) return false;
  }
  return true;
}

}  // namespace rex::graphics

// Port 1834 (2026-12-28): what the guard compares of the memory a call wrote. The bytes under the stack pointer a function was called with are
// free again once it has returned with the same one (its frame, or a leaf's scratch below r1): a copy that leaves out a store there nobody reads any
// more left other bytes, the guard called it a difference and switched the copy off, and its results were compared no more in that run
// (Beautiful Katamari's sub_8221BF20, sub_8221D750, sub_822440C0). Such bytes are counted apart; a byte at or above the pointer, or further below
// it than kFreeStack, is compared as before. (No copy is made of the compiler's register save helpers, whose stores under r1 their caller keeps.)
#pragma once
#include <cstddef>
#include <cstdint>

namespace banjo::hot {
inline constexpr uint32_t kFreeStack = 32 * 1024;
// The first of the `len` bytes at guest address `addr` that differs and counts; `len`: none. sp 0: every byte counts. `free_bytes` grows by the
// differing bytes in front of it that do not.
inline uint32_t FirstDifference(const uint8_t* a, const uint8_t* b, uint32_t addr, uint32_t len, uint32_t sp, size_t& free_bytes) {
  for (uint32_t k = 0; k < len; ++k) {
    if (a[k] == b[k]) continue;
    const uint32_t under = sp - (addr + k);  // 1: the byte just below the pointer
    if (sp == 0 || under == 0 || under > kFreeStack) return k;
    ++free_bytes;
  }
  return len;
}
}  // namespace banjo::hot

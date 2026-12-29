// Port 1424 (host code round, 2026-12-27): the slot a draw's key has in one of the render thread's tables (the mesh objects, the
// texture memo, the fast pipelines), by the CPU's CRC32C instruction: eight bytes a step, one instruction and 3
// cycles on the A57 (sasrt_rt4_state_id_crc does the same for the render states). Before, chains of 64-bit multiplies or shifts and
// adds, whose constants alone took four instructions each. Only which slot a key lands in changes: every table compares the whole
// key. Elsewhere a multiply per step. tools/tests/draw_hash_test.cpp counts the collisions of keys as the draws have them.
#pragma once

#include <cstdint>
#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#endif

namespace renut::gpu::draw_hash {

inline constexpr uint32_t kSeed = 0xFFFFFFFFu;

[[gnu::always_inline]] inline uint32_t Step(uint32_t h, uint64_t v) {
#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
  return __crc32cd(h, v);
#elif defined(RENUT_DRAW_HASH_TEST_CRC)  // the instruction's own result, for the test
  uint64_t x = v ^ h;
  for (int i = 0; i < 64; ++i)
    x = (x >> 1) ^ ((x & 1) ? 0x82F63B78ull : 0ull);
  return uint32_t(x);
#else
  const uint64_t x = (v ^ h) * 0x9E3779B97F4A7C15ull;
  return uint32_t(x ^ (x >> 32));
#endif
}
// The top 'bits' bits: the slot. (The multiply: a CRC is linear, so keys counted up in steps could share some of its bits.)
[[gnu::always_inline]] inline uint32_t Slot(uint32_t h, uint32_t bits) { return (h * 0x9E3779B1u) >> (32 - bits); }

}  // namespace renut::gpu::draw_hash

// renut-ultimate (2026-12-13, game-code ideas 159 and 179): what tools/vec_unaligned_loads.py writes for the 360 compiler's
// unaligned vector loads (lvlx at e, lvrx at e + 16, vor) and spread words (lvlx, vspltw 0).
#pragma once

#include <cstdint>
#include <cstring>

#include <simde/x86/sse4.1.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace rex::ppc {

// Where guest address ea lies: Windows maps the physical view from 0xE0000000 on one host page (4 KB) higher
// (REX_PHYS_HOST_OFFSET of the generated pch).
[[gnu::always_inline]] inline const uint8_t* VecHost(const uint8_t* base, uint32_t ea) {
#if defined(_WIN32)
  return base + ea + (ea >= 0xE0000000u ? 0x1000u : 0u);
#else
  return base + ea;
#endif
}

// The 16 bytes at guest address ea as they lie in memory: the bytes lvlx at ea and lvrx at ea + 16 read between them.
[[gnu::always_inline]] inline simde__m128i LoadBlockUnaligned(const uint8_t* base, uint32_t ea) {
#if defined(_WIN32)
  if (((ea ^ (ea + 15u)) >> 29) != 0) [[unlikely]] {  // across the view's border (or the address space's end)
    uint8_t b[16];
    for (uint32_t k = 0; k < 16; ++k) b[k] = *VecHost(base, ea + k);
    return simde_mm_loadu_si128(reinterpret_cast<const simde__m128i*>(b));
  }
#endif
  return simde_mm_loadu_si128(reinterpret_cast<const simde__m128i*>(VecHost(base, ea)));
}

// vspltw 0 of lvlx's value at ea: the big-endian word there in every lane; where fewer than four bytes are left in ea's
// 16-byte block (ea & 15 above 12: no word is ever loaded so) lvlx gives those and zeros after them.
[[gnu::always_inline]] inline simde__m128i LoadWordSplat(const uint8_t* base, uint32_t ea) {
  if ((ea & 15u) <= 12u) [[likely]] {
#if defined(__aarch64__)
    return simde__m128i_from_neon_u8(
        vrev32q_u8(vreinterpretq_u8_u32(vld1q_dup_u32(reinterpret_cast<const uint32_t*>(VecHost(base, ea))))));
#else
    uint32_t w;
    std::memcpy(&w, VecHost(base, ea), 4);
    return simde_mm_set1_epi32(static_cast<int32_t>(__builtin_bswap32(w)));
#endif
  }
  uint32_t w;
  std::memcpy(&w, VecHost(base, (ea & ~15u) + 12u), 4);
  return simde_mm_set1_epi32(static_cast<int32_t>(__builtin_bswap32(w) << (8u * ((ea & 15u) - 12u))));
}

}  // namespace rex::ppc

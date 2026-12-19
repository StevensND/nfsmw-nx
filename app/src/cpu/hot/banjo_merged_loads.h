// Port 438 (2026-11-30; Theft4-NX's merged unaligned vector loads, its U31 c2a5bf5 and U32 3a08f6a; GPL-3.0): the
// helpers of tools/localize_native.py's merge_vector_loads. The generator includes this header from every copy
// (app/generated/hot/n_<id>.h) in which it merged an lvlx / lvrx / vor triple into one 16-byte load, so a build whose
// copies have none never reads it. It is read where the copies are, after renut_pch.h (simde, REX_SHUFFLE_TABLE,
// REX_RAW_ADDR, VectorMaskL / VectorMaskR) and cpu/hot/banjo_hand_natives.h (detail::Straight, which the merged
// statements call themselves): cpu/banjo_hot_prelude.h for the bulk shards, cpu/banjo_hot_guest.cpp for the list.
#pragma once

#include <cstdint>

namespace banjo::hot::merged_loads {

// In a vector register's host byte order (host byte i is guest byte 15 - i), the bytes an lvrx at a brings: host bytes
// 0 .. (a & 15) - 1 set, the rest clear (none when a is 16-aligned). The lvlx at a - 16 brings the complement. So with
// w the 16 bytes at e1 in register order, the lvlx at e1 is w without these bytes and the lvrx at e1 + 16 is w with
// only these (tools/tests/merge_loads_test.py checks both against the generated statements' tables, byte for byte,
// for every misalignment).
[[gnu::always_inline]] inline simde__m128i RightBytesMask(uint32_t a) {
  return simde_mm_cmpgt_epi8(simde_mm_set1_epi8(int8_t(a & 0xFu)),
                             simde_mm_setr_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15));
}

#if defined(RENUT_HOT_MERGED_LOADS_VERIFY)
bool VerifyKey();                     // cpu/banjo_hot_guest.cpp: banjo_hot_merged_loads_verify, read once
void Checked(bool same, uint32_t e1);  // counted; the first differences logged
#endif

// The PC test of a merged load (Theft4-NX's MergedLoadCheck): w, the 16 bytes at e1 in register order, against the
// original statements' lvlx at e1 and lvrx at e1 + 16 (the same tables, the same addresses): their OR, and each half
// from w's masks. Compiled in only with RENUT_HOT_MERGED_LOADS_VERIFY (CMake, on the files that compile copies) and
// then run only with the key; without the define this is nothing, not even a call (Theft4 called an out-of-line key
// function from every merged load).
[[gnu::always_inline]] inline void Check([[maybe_unused]] uint8_t* base, [[maybe_unused]] uint32_t e1,
                                         [[maybe_unused]] simde__m128i w) {
#if defined(RENUT_HOT_MERGED_LOADS_VERIFY)
  if (!VerifyKey()) [[likely]]
    return;
  const uint32_t e2 = e1 + 16u;
  const simde__m128i l = REX_SHUFFLE_TABLE(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(e1 & ~0xFu)),
                                           &VectorMaskL[(e1 & 0xFu) * 16]);
  const simde__m128i r = (e2 & 0xFu) ? REX_SHUFFLE_TABLE(simde_mm_load_si128((simde__m128i*)REX_RAW_ADDR(e2 & ~0xFu)),
                                                         &VectorMaskR[(e2 & 0xFu) * 16])
                                     : simde_mm_setzero_si128();
  const simde__m128i m = RightBytesMask(e1);
  auto same = [](simde__m128i a, simde__m128i b) {
    return simde_mm_movemask_epi8(simde_mm_cmpeq_epi8(a, b)) == 0xFFFF;
  };
  Checked(same(simde_mm_or_si128(l, r), w) && same(l, simde_mm_andnot_si128(m, w)) &&
              same(r, simde_mm_and_si128(m, w)),
          e1);
#endif
}

}  // namespace banjo::hot::merged_loads

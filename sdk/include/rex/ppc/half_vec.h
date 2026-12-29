// Port 2042 (brazuca-nx, xsaja, 2026-12-28): two or four 16-bit floats unpacked (vupkd3d128) or packed (vpkd3d128) in the vector unit.
//
// The generator writes both lane by lane, with a test and a branch for each lane (umov, ands, b.ne ... on the Switch: the bone code of the
// 360's FIFA games unpacks a turn and a place a bone with them, 2.4 % of the match's busy samples on the console). tools/half_vec.py puts these
// in the lanes' place, four at once (FLOAT16_4) or two (FLOAT16_2).
//
// The same bits for every input (tools/tests/half_vec_test.py: every half in every lane, every float): the 360's halves have no infinity
// and no NaN (exponent 31 is a number), a denormal half unpacks to a signed zero, the pack truncates, makes denormals, and gives 7FFF for a NaN
// or anything over 65504. The PC build, and the Switch with -DREX_HALF_LANES, keep the lanes, as inline functions.
#pragma once

#include <cstdint>
#include <cstring>

#if defined(__aarch64__) && !defined(REX_HALF_LANES)
#include <arm_neon.h>
#define REX_HALF_VECTOR_ 1
#elif defined(REX_HALF_VEC_TEST)  // (the test's: simde's NEON)
#define REX_HALF_VECTOR_ 1
#else
#define REX_HALF_VECTOR_ 0
#endif

namespace rex::ppc {

[[gnu::always_inline]] inline uint32_t HalfToFloatBits(uint32_t h) {
  const uint32_t sign = (h & 0x8000) << 16;
  return (h & 0x7C00) ? sign | (((h & 0x7FFF) << 13) + 0x38000000u) : sign;
}
[[gnu::always_inline]] inline uint16_t FloatBitsToHalf(uint32_t f) {
  const uint32_t mag = f & 0x7FFFFFFF, sign = (f >> 16) & 0x8000, exponent = mag >> 23;
  if (mag > 0x477FE000u) return uint16_t(sign | 0x7FFF);  // over 65504, infinite or no number
  if (exponent > 0x70) return uint16_t(sign | ((mag - 0x38000000u) >> 13));
  const uint32_t shift = 0x71 - exponent;
  return uint16_t(sign | (shift > 31 ? 0 : (0x400 | ((mag >> 13) & 0x3FF)) >> shift));
}

#if REX_HALF_VECTOR_
[[gnu::always_inline]] inline uint32x4_t UnpackHalf(uint16x4_t h) {
  const uint32x4_t mag = vshll_n_u16(vand_u16(h, vdup_n_u16(0x7FFF)), 13);
  const uint32x4_t sign = vandq_u32(vshll_n_u16(h, 16), vdupq_n_u32(0x80000000u));
  const uint32x4_t normal = vcgeq_u32(mag, vdupq_n_u32(0x00800000u));
  return vorrq_u32(vandq_u32(vaddq_u32(mag, vdupq_n_u32(0x38000000u)), normal), sign);
}
[[gnu::always_inline]] inline uint16x4_t PackHalf(uint32x4_t a) {
  const uint32x4_t mag = vandq_u32(a, vdupq_n_u32(0x7FFFFFFFu));
  const uint32x4_t exponent = vshrq_n_u32(mag, 23);
  const uint32x4_t normal = vshrq_n_u32(vsubq_u32(mag, vdupq_n_u32(0x38000000u)), 13);
  const uint32x4_t mantissa = vorrq_u32(vandq_u32(vshrq_n_u32(mag, 13), vdupq_n_u32(0x3FFu)), vdupq_n_u32(0x400u));
  // To the right by 0x71 - exponent (over 31: 0).
  const uint32x4_t denormal = vshlq_u32(mantissa, vsubq_s32(vreinterpretq_s32_u32(exponent), vdupq_n_s32(0x71)));
  uint32x4_t r = vbslq_u32(vcgtq_u32(exponent, vdupq_n_u32(0x70u)), normal, denormal);
  r = vbslq_u32(vcgtq_u32(mag, vdupq_n_u32(0x477FE000u)), vdupq_n_u32(0x7FFFu), r);
  return vorr_u16(vmovn_u32(r), vand_u16(vshrn_n_u32(a, 16), vdup_n_u16(0x8000)));
}
#endif

// to[i] = the float of from[i], i = 0..3; read whole before the first is written (both may lie in one register).
[[gnu::always_inline]] inline void UnpackHalf4(uint32_t* to, const uint16_t* from) {
#if REX_HALF_VECTOR_
  vst1q_u32(to, UnpackHalf(vld1_u16(from)));
#else
  uint16_t h[4];
  std::memcpy(h, from, sizeof(h));
  for (int i = 0; i < 4; ++i) to[i] = HalfToFloatBits(h[i]);
#endif
}
[[gnu::always_inline]] inline void UnpackHalf2(uint32_t* to, const uint16_t* from) {
#if REX_HALF_VECTOR_
  uint32_t two;
  std::memcpy(&two, from, sizeof(two));
  vst1_u32(to, vget_low_u32(UnpackHalf(vreinterpret_u16_u32(vdup_n_u32(two)))));
#else
  const uint32_t a = HalfToFloatBits(from[0]), b = HalfToFloatBits(from[1]);
  to[0] = a, to[1] = b;
#endif
}
// to[i] = the half of from[i].
[[gnu::always_inline]] inline void PackHalf4(uint16_t* to, const uint32_t* from) {
#if REX_HALF_VECTOR_
  vst1_u16(to, PackHalf(vld1q_u32(from)));
#else
  uint16_t h[4];
  for (int i = 0; i < 4; ++i) h[i] = FloatBitsToHalf(from[i]);
  std::memcpy(to, h, sizeof(h));
#endif
}
[[gnu::always_inline]] inline void PackHalf2(uint16_t* to, const uint32_t* from) {
#if REX_HALF_VECTOR_
  const uint32x2_t two = vld1_u32(from);
  const uint32_t halves = vget_lane_u32(vreinterpret_u32_u16(PackHalf(vcombine_u32(two, two))), 0);
  std::memcpy(to, &halves, sizeof(halves));
#else
  const uint16_t a = FloatBitsToHalf(from[0]), b = FloatBitsToHalf(from[1]);
  to[0] = a, to[1] = b;
#endif
}

}  // namespace rex::ppc

// The generated code's registers (PPCVRegister): D.u32[2 or 0 ...] from S.u16[0 ...]; D.u16[AT ...] from S.u32[0 or 2 ...], the rest of D as it was.
#define REX_UNPACK_HALF4(D, S) ::rex::ppc::UnpackHalf4((D).u32, (S).u16)
#define REX_UNPACK_HALF2(D, S) ::rex::ppc::UnpackHalf2((D).u32 + 2, (S).u16)
#define REX_PACK_HALF4(D, AT, S) ::rex::ppc::PackHalf4((D).u16 + (AT), (S).u32)
#define REX_PACK_HALF2(D, AT, S) ::rex::ppc::PackHalf2((D).u16 + (AT), (S).u32 + 2)

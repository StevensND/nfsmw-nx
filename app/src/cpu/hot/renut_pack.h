// Port 687 (prototype-nx, 2026-11-28; exact): the generator's vpkd3d128 type 2 (D3DDECLTYPE_UDEC3-style 2:10:10:10 pack of
// one word) as one NEON sequence, for the localized copies (tools/pack2101010_neon.py rewrites the scalar statements into
// a call of this). The generated form clamps each lane with `x < lo ? lo : (x > hi ? hi : x)`, keeps the float's low bits
// (10, or 2 for lane 0) and places lane 3 at bit 0, lane 2 at 10, lane 1 at 20 and lane 0 at 30. Here the same compares
// (vcltq / vcgtq: false for a NaN, as the scalar `<` and `>`, so a NaN lane keeps its bits) select the same operand, the
// bits are masked and shifted the same way, and the four disjoint fields are summed (== or-ed). Both forms run under the
// same FPCR, so a denormal compares the same way in both. The same word for every input; off AArch64 the scalar form.
// REX_PACK2101010_SCALAR (compile time): the scalar form everywhere (tools/pack2101010_neon.py then need not run).
// A port's skinning packed its normal and tangent this way once a vertex each: 32 statements a vertex in the scalar
// form, branches on every lane, the costliest part of the function on the Switch.
#pragma once

#include <bit>
#include <cstdint>

#include <rex/ppc/context.h>

#if defined(__aarch64__) && !defined(REX_PACK2101010_SCALAR)
#include <arm_neon.h>
#endif

namespace renut::pack {

// f points at the four floats of the source vector as the context holds them (f[3] goes to bit 0, f[0] to bit 30).
[[gnu::always_inline]] inline uint32_t Pack2101010(const float* f) {
#if defined(__aarch64__) && !defined(REX_PACK2101010_SCALAR)
  const float32x4_t x = vld1q_f32(f);
  const float32x4_t lo = {kPack2101010_Min2, kPack2101010_Min10, kPack2101010_Min10, kPack2101010_Min10};
  const float32x4_t hi = {kPack2101010_Max2, kPack2101010_Max10, kPack2101010_Max10, kPack2101010_Max10};
  float32x4_t t = vbslq_f32(vcgtq_f32(x, hi), hi, x);  // x > hi ? hi : x
  t = vbslq_f32(vcltq_f32(x, lo), lo, t);              // x < lo ? lo : (that)
  const uint32x4_t mask = {0x3u, 0x3FFu, 0x3FFu, 0x3FFu};
  const int32x4_t shift = {30, 20, 10, 0};
  return vaddvq_u32(vshlq_u32(vandq_u32(vreinterpretq_u32_f32(t), mask), shift));
#else
  auto clamp = [](float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); };
  auto bits = [](float v) { return std::bit_cast<uint32_t>(v); };
  uint32_t w = bits(clamp(f[3], kPack2101010_Min10, kPack2101010_Max10)) & 0x3FF;
  w |= (bits(clamp(f[2], kPack2101010_Min10, kPack2101010_Max10)) & 0x3FF) << 10;
  w |= (bits(clamp(f[1], kPack2101010_Min10, kPack2101010_Max10)) & 0x3FF) << 20;
  w |= (bits(clamp(f[0], kPack2101010_Min2, kPack2101010_Max2)) & 0x3) << 30;
  return w;
#endif
}

}  // namespace renut::pack

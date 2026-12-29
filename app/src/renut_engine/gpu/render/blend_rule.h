// Port 1426 (host code round, 2026-12-27): what a pipeline's key takes from Xenos' blend words (RB_BLENDCONTROL), from their own
// factor and operation numbers: pipeline.cpp's BlendSkipMode and OutputTrimMask built the host's blend description of each target
// (ConvertBlendFactor four times, ConvertBlendOp twice, the alpha factors' second switch) to ask four or five questions of it.
// RB_BLENDCONTROL: the colour's source factor bits 0-4, operation 5-7, destination factor 8-12; the alpha's 16-20, 21-23, 24-28.
// Factors (render/format.h D3DBlend): 0 zero, 1 one, 4 / 5 source colour / inverse, 6 / 7 source alpha / inverse, 8-11 the
// destination's, 12-15 the constants, 16 source alpha saturated; ConvertBlendFactor makes ONE of the others. Operations: 0 add,
// 1-4 subtract, min, max, reverse subtract; ConvertBlendOp makes ADD of the others.
// tools/tests/blend_rule_test.cpp has the functions as they were and compares every factor and operation.
#pragma once
#include <cstdint>

namespace renut::gpu::blend_rule {

inline constexpr uint32_t kZero = 1u << 0, kOne = 0xFFFE000Eu, kInvSrcColor = 1u << 5, kSrcAlpha = 1u << 6, kInvSrcAlpha = 1u << 7,
                          kSrcAlphaSat = 1u << 16;
constexpr bool In(uint32_t factors, uint32_t factor) { return (factors >> (factor & 0x1Fu)) & 1u; }
constexpr bool Adds(uint32_t op) { return (0xE1u >> (op & 7u)) & 1u; }

// Which of the target's channels ('write', RGBA bits: the write mask) keep their value: 1 for a source alpha of 0 or less, 2 for a
// whole source of 0 or less, 0 neither (BlendSkipMode, which has the reasons).
constexpr uint32_t SkipMode(uint32_t control, uint32_t write) {
  if ((control & 0x1FFF1FFFu) == 0x00010001u || !(write & 0xFu))  // ONE, ZERO, ADD in both: no blending
    return 0;
  // Alpha: the destination factor must be 1 at a source alpha of 0 (the inverse source colour is the inverse source alpha there).
  if ((write & 8u) && !(Adds(control >> 21) && In(kOne | kInvSrcAlpha | kInvSrcColor, control >> 24)))
    return 0;
  if (!(write & 7u))
    return 1;
  if (!Adds(control >> 5))
    return 0;
  const bool one_at_alpha_zero = In(kOne | kInvSrcAlpha, control >> 8);
  if (one_at_alpha_zero && In(kZero | kSrcAlpha | kSrcAlphaSat, control))
    return 1;
  return one_at_alpha_zero || In(kInvSrcColor, control >> 8) ? 2u : 0u;
}

// The channels of one target the pixel shader may leave 0 (OutputTrimMask): those not in 'write' (the write mask and the format's
// channels), but the alpha where a written colour channel's factors read the source alpha. (No blending: neither does.)
constexpr uint32_t Trim(uint32_t control, uint32_t write) {
  const uint32_t trim = ~write & 0xFu;
  constexpr uint32_t kReadsAlpha = kSrcAlpha | kInvSrcAlpha | kSrcAlphaSat;
  return (write & 7u) && (In(kReadsAlpha, control) || In(kReadsAlpha, control >> 8)) ? trim & 7u : trim;
}

// Not 0 when one of the four factors is a constant's (12-15): a byte of 'x' is 0 exactly then.
constexpr uint32_t ReadsConstant(uint32_t control) {
  const uint32_t x = (control & 0x1C1C1C1Cu) ^ 0x0C0C0C0Cu;
  return (x - 0x01010101u) & ~x & 0x80808080u;
}

}  // namespace renut::gpu::blend_rule

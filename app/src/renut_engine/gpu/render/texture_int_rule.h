/**
 * @file    gpu/render/texture_int_rule.h
 * @brief   Port 569 (2026-12-06; the exact form of fnv-nx's integer texture scale, CypherNoodle/FNV-NX at e9e53ce): which
 *          channels of a texture fetch read an integer number format's integers, and the field the shaders take for it.
 *          Checked by tools/tests/texture_int_rule_test.cpp.
 *
 * A fetch constant with the integer number format (dword 3 bit 0) makes the Xenos return a fixed-point component's stored
 * integer (0-255 for 8 bits, -127..127 signed) instead of its normalized value (0-1). The host's UNORM / SNORM view returns
 * v / (2^n - 1). sasrt-nx's form (sasrt_renut_texture_int_format, port 25) multiplied 3D, cube and stacked fetches by 2^n
 * in the texture word's exponent: 256 for 255, so the top value read one too high, and 2D fetches stayed normalized.
 * FNV-NX's form was exact but read a per-fetch scale word from the shared constants in every fetch of every shader.
 *
 * Here the texture word's exponent still carries 2^n (with the fetch's exponent adjust), so the conversion block the
 * shaders already run for such a fetch (shader_common.h renutSigns) runs, unchanged in its condition; inside it, after
 * the exponent's multiply, a per-channel factor: 1 - 2^-n for the channels this rule names, which makes 2^n the exact
 * 2^n - 1 (one rounding, the power of two being exact: exact in float for every 4-, 8- and 16-bit value, signed and
 * unsigned, the UNORM read being v / (2^n - 1) rounded), and 2^-n for the others (a swizzle's constant 0 or 1, a gamma or
 * biased component), so they keep the exponent adjust alone. Field 0 selects the value as it was (a constant select in
 * a pipeline whose fetch words are known: the code before the port).
 *
 * Only formats whose components all have one width (the 8-bit ones, 4_4_4_4, the 16-bit ones), on a host view that is
 * UNORM (unsigned components) or SNORM (signed): a mixed-width format (5_6_5, 2_10_10_10, ...), a float, compressed or
 * depth one, or a resolve destination in another format reads normalized, as before.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

enum class TextureIntHost : uint8_t {
  Other,  // float, sRGB, a raw-words or hand-over view, unknown: no integer range
  Unorm,
  Snorm,
};

// The width of every component of a guest texture format (format.h GpuTextureFormat), or 0 when they differ or the
// format has no fixed-point components (compressed, float, depth, the EXPAND and EDRAM formats).
constexpr uint32_t UniformComponentBits(uint32_t format) {
  switch (format) {
  case 2:   // k_8
  case 6:   // k_8_8_8_8
  case 8:   // k_8_A
  case 9:   // k_8_B
  case 10:  // k_8_8
  case 14:  // k_8_8_8_8_A
  case 50:  // k_8_8_8_8_AS_16_16_16_16
    return 8;
  case 15:  // k_4_4_4_4
    return 4;
  case 24:  // k_16
  case 25:  // k_16_16
  case 26:  // k_16_16_16_16
    return 16;
  default:
    return 0;
  }
}

struct TextureIntRange {
  uint32_t mask = 0;  // result channels X-W (bits 0-3) that read the format's integers; 0: the fetch reads normalized
  uint32_t bits = 0;  // n: the largest integer is 2^n - 1 (the component's bits, one less when signed)
  const char *why = nullptr;  // when mask is 0: why
};

// format: the fetch's guest format (dword 1 bits 0-5); swizzle: its 12-bit swizzle (3 bits a result channel: 0-3 a stored
// component, 4 zero, 5 one); signs: each stored component's TextureSign (2 bits each: 0 unsigned, 1 signed, 2 biased,
// 3 gamma); host: the bound view's number kind; data_sources: the stored components (bits 0-3) a view of the host format
// reads data in (a one-component format repeats its value in all four, a two-component one its second in Z and W
// when renut_two_component_swizzle is on).
constexpr TextureIntRange TextureIntRangeOf(uint32_t format, uint32_t swizzle, uint32_t signs, TextureIntHost host,
                                            uint32_t data_sources) {
  TextureIntRange r;
  const uint32_t width = UniformComponentBits(format);
  if (width == 0) {
    r.why = "format";  // mixed widths, float, compressed, depth
    return r;
  }
  if (host == TextureIntHost::Other) {
    r.why = "host view";  // not the format's own UNORM / SNORM view
    return r;
  }
  const uint32_t want_sign = host == TextureIntHost::Snorm ? 1u : 0u;
  for (uint32_t c = 0; c < 4; ++c) {
    const uint32_t source = (swizzle >> (c * 3)) & 7u;
    if (source >= 4 || !((data_sources >> source) & 1u))
      continue;  // a constant, or a component the view does not hold
    if (((signs >> (source * 2)) & 3u) != want_sign)
      continue;  // gamma, biased, or a sign the host view does not read
    r.mask |= 1u << c;
  }
  if (r.mask == 0) {
    r.why = "no channel";
    return r;
  }
  r.bits = host == TextureIntHost::Snorm ? width - 1 : width;
  return r;
}

// The shaders' field (shader_common.h RENUT_INT_FIELD): the channel mask in bits 0-3, n - 1 in bits 4-7. 0: none.
constexpr uint32_t TextureIntField(const TextureIntRange &r) {
  return r.mask ? (r.mask | ((r.bits - 1u) & 15u) << 4) : 0u;
}

// The texture word's exponent with the range: the fetch's exponent adjust plus n, when it fits the word's 6 signed bits
// (-32..31); false: it does not, and the fetch reads normalized (the field is not set).
constexpr bool TextureIntExponent(int32_t exp_adjust, const TextureIntRange &r, int32_t &exponent) {
  const int32_t e = exp_adjust + int32_t(r.bits);
  if (!r.mask || e < -32 || e > 31)
    return false;
  exponent = e;
  return true;
}

}  // namespace renut::gpu

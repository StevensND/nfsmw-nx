/**
 * @file    gpu/render/spec_word7_rule.h
 * @brief   Port 2005: the two meanings of some bits of a pipeline key's sasrt_words[7]. Checked by tools/tests/spec_word7_rule_test.py.
 *
 * Bits 11-26 say of which fetch constants (0-15) the 3D texture's size is certain (constant 1402; ssasr-nx). Older are bit 16 (a written
 * 16-bit fixed-point target with an exponent bias, asura_renut_fixed16_bias: constant 927 = 2) and bits 24-27 (the targets whose biased
 * alpha stays wide, dmc_renut_target_wide_alpha: constant 927's bits 4-7): the same bits as fetch constants 5 and 13-15. scconv-nx
 * (2026-12-22) found the tool that makes the variants ahead giving 927 a value the program never asks for: 282 of a first run's were
 * compiled while a draw waited. The program itself had the other half: any pixel shader that reads fetch constant 5, on a target with an
 * exponent bias, asked for 927 = 2 with asura's key off (the same pixels, another variant to compile); with a key on, a draw's mark told the
 * shader that a 3D texture's size is certain when it is not, and the kept answers never held.
 * Now a mark is read only with its key on, and with it on nothing is said of those fetch constants' 3D sizes ("not certain" is always right:
 * the shader reads the size). tools/deko3d_variant_cache.py has the same rule.
 */
#pragma once

#include <cstdint>

namespace renut::gpu::spec_word7 {

constexpr uint32_t kKnown3dShift = 11, kFixed16 = 0x10000u, kWideAlphaShift = 24;

struct Marks {
  bool fixed16 = false;     // asura_renut_fixed16_bias, with the bias on the colour (blur_renut_target_bias_rgb)
  bool wide_alpha = false;  // dmc_renut_target_wide_alpha, with the same
};
// The fetch constants whose 3D size may be called certain.
constexpr uint32_t Known3dMask(Marks m) { return 0xFFFFu & ~(m.fixed16 ? 1u << 5 : 0u) & ~(m.wide_alpha ? 7u << 13 : 0u); }
constexpr uint32_t Known3d(uint32_t word7, uint32_t mask) { return word7 >> kKnown3dShift & mask; }  // constant 1402
// Constant 927, for a pixel shader whose targets have an exponent bias.
constexpr uint32_t TargetBias(uint32_t word7, Marks m) {
  if (m.fixed16 && (word7 & kFixed16))
    return 2u;
  return 1u | (m.wide_alpha ? (word7 >> kWideAlphaShift & 0xFu) << 4 : 0u);
}
static_assert((Known3dMask({true, true}) << kKnown3dShift & (kFixed16 | 0xFu << kWideAlphaShift)) == 0u);

}  // namespace renut::gpu::spec_word7

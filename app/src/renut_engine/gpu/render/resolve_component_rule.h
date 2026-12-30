// Port 1172 (mf2_nx, MasaGratoR, 2026-12-26): which component of its render target a colour resolve into an 8-bit
// one-component texture keeps. Pure; tools/tests/resolve_component_rule_test.cpp.
//
// The 360's EDRAM copy has three 8-bit destination formats: k_8 writes the target's red, k_8_A its alpha, k_8_B its
// blue. D3D picks by the destination texture: k_8 for an L8 (its swizzle reads the byte in the colour channels), k_8_A
// for an A8, which is guest format 8 with a swizzle that reads the byte in W alone (000X). Renut keeps the whole
// four-component image of the target as the texture and maps the view, so the view's X must read the component the 360
// kept. It read X with red and blue exchanged instead: "the swizzle's first selector is not X" is how an ARGB
// destination is told from an ABGR one, and an A8's first selector is the constant 0: an A8 resolve came back as the
// target's blue (Mafia II's ambient occlusion writes (1, 1, 1, AO) and reads it back this way: 1 everywhere, no AO).
// One byte has no red and blue to exchange, whatever the swizzle says, so an 8-bit destination never exchanges them.
#pragma once

#include <cstdint>

namespace renut::gpu {

struct ResolveComponent {
  bool one_byte = false;  // an 8-bit one-component destination: 'x' says what its byte is, nothing is exchanged
  uint8_t x = 0;          // the target's component (0 red, 2 blue, 3 alpha)
};

// format: the destination's guest format (GPUTEXTUREFORMAT: 2 = 8, 8 = 8_A, 9 = 8_B); swizzle: its fetch constant's four
// 3-bit selectors (0-3 XYZW, 4 zero, 5 one), X's lowest.
constexpr ResolveComponent ResolveComponentOf(uint32_t format, uint32_t swizzle) {
  switch (format) {
    case 8:
      return {true, 3};
    case 9:
      return {true, 2};
    case 2: {
      const auto reads_byte = [swizzle](int c) { return ((swizzle >> (c * 3)) & 7u) < 4u; };
      const bool alpha_alone = !reads_byte(0) && !reads_byte(1) && !reads_byte(2) && reads_byte(3);
      return {true, uint8_t(alpha_alone ? 3 : 0)};
    }
    default:
      return {};
  }
}

}  // namespace renut::gpu

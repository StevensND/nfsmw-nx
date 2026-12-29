// Port 1549 (2026-12-27, renut_unread_textures): the textures a pixel shader's colour cannot depend on under the draw's constants.
//
// A pass that mixes two pictures by a weight goes on reading both when the weight is 0 (a depth of field with nothing out of focus, a
// glow that is switched off): sharp + (soft - sharp) * 0. Which textures are such is worked out here from the shader's instructions
// and the constants, in intervals, as unseen_rule.h does it: 0 times whatever is finite is 0. A texture found so needs not be bound: the
// null texture stands there, whose texels are 0.
//
// Tested: tools/tests/unread_rule_test.cpp.
#pragma once

#include <bit>
#include <cstdint>

#include "unseen_rule.h"

namespace renut::gpu {

// What the four components of a texture's sample lie in, as the shader gets them; 'lo' above 'hi': not known (a float format may hold
// an infinity, and 0 times that is not 0).
struct TexelBound {
  float lo = 1.0f, hi = 0.0f;
  bool known() const { return lo <= hi; }
};

// The bits of the textures of which no component goes into the colour, for every value of all the textures within 'bound(slot)'. Each is
// proven with all the others at any value, so any number of them may be replaced together. (Only where 0 lies within a texture's own
// bound: that is what the null texture gives.)
template <typename Constant, typename Bound>
uint32_t UnreadTextures(const PixelProgram &p, Constant &&constant, Bound &&bound) {
  uint32_t unread = 0;
  for (uint32_t bits = p.textures; bits; bits &= bits - 1) {
    const uint32_t slot = uint32_t(std::countr_zero(bits));
    const TexelBound own = bound(slot);
    if (!own.known() || own.lo > 0.0f || own.hi < 0.0f)
      continue;
    Part out[4];
    const bool run = EvalPixel(
        p, constant,
        [&](uint32_t s, const Part at[2], Part texel[4]) {
          const TexelBound b = s == slot ? own : bound(s);
          const bool soft = s == slot || at[0].soft || at[1].soft;  // (or read at a place that depends on it)
          for (int i = 0; i < 4; ++i)
            texel[i] = b.known() ? Part{b.lo, b.hi, soft, -1} : unseen::Nothing(soft);
          return true;
        },
        out);
    if (run && !out[0].soft && !out[1].soft && !out[2].soft && !out[3].soft)
      unread |= 1u << slot;
  }
  return unread;
}

}  // namespace renut::gpu

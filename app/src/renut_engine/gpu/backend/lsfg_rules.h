// Ports 1112 and 1114 (2026-12-26): what size and flow scale LSFG's generator runs at for an output, and the settings a generator
// belongs to, in one place for the render thread (Planned) and the queue's thread (SubmitFrame). Pure, so that a host test
// drives it against lsfg-deko3d's own chain (tools/tests/lsfg_rules_test.cpp).
#pragma once

#include <algorithm>
#include <cstdint>

namespace renut::gpu::lsfg_rules {

// The generator's size for an output: the output's, or its shape at 'max_height' lines (an even width).
struct Size {
  uint32_t width = 0, height = 0;
};
constexpr Size GeneratorSize(uint32_t out_width, uint32_t out_height, uint32_t max_height) {
  if (!out_height || out_height <= max_height)
    return {out_width, out_height};
  return {uint32_t(uint64_t(out_width) * max_height / out_height) & ~1u, max_height};
}

// Port 1112 (spacemarine-nx 1.0.2, BanhMi93P, GPL-3.0): the flow scale as a fraction. The chain's flow pyramid is seven levels
// deep (each half of the one before, ((side + 3) >> 2) >> 5 at the last): a flow image under 125 texels on its short side
// has a level of no texels, and lsfg-deko3d refuses the whole chain ("an output extent the chain rounds away to nothing").
// The menu offers exactly that: 640x360 at the quarter scale (the default) is a flow image of 90 lines, so choosing it
// turned frame generation off without a word. The scale asked for is kept wherever it works (every size and scale that ran before runs
// the same); below, the least one of whole percents that gives 128 lines (36 % at 360 lines, 27 % at 480).
struct Fraction {
  uint32_t numerator = 1, denominator = 1;
  constexpr bool operator==(const Fraction &) const = default;
};
constexpr uint32_t kMinFlowSide = 125, kFlowSideTarget = 128;
constexpr Fraction FlowFor(uint32_t width, uint32_t height, uint32_t divisor) {
  const uint32_t asked = divisor >= 3 ? 4u : divisor >= 2 ? 2u : 1u;
  const uint32_t side = std::min(width, height);
  if (side / asked >= kMinFlowSide)
    return {1u, asked};
  if (side <= kFlowSideTarget)
    return {1u, 1u};  // (too small an output for any scale: the chain says so)
  uint32_t numerator = (kFlowSideTarget * 100u + side - 1u) / side, denominator = 100u;
  uint32_t a = numerator, b = denominator;
  while (b) {
    const uint32_t t = a % b;
    a = b;
    b = t;
  }
  return {numerator / a, denominator / a};
}

// Port 1114: everything a generator is made for. Key: a number of its own for each (never 0), each field in bits of its own.
struct Settings {
  Size size;
  Fraction flow;
  bool performance = true;
  constexpr uint64_t Key() const {
    return uint64_t(1) << 63 | uint64_t(performance) << 62 | uint64_t(flow.numerator & 0xFFu) << 48 |
           uint64_t(flow.denominator & 0xFFu) << 40 | uint64_t(size.width & 0xFFFFFu) << 20 | (size.height & 0xFFFFFu);
  }
};
constexpr Settings SettingsFor(uint32_t out_width, uint32_t out_height, uint32_t max_height, uint32_t flow_divisor,
                               bool performance) {
  const Size size = GeneratorSize(out_width, out_height, max_height);
  return {size, FlowFor(size.width, size.height, flow_divisor), performance};
}

}  // namespace renut::gpu::lsfg_rules

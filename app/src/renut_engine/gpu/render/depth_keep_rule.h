// Port 1179 (mf2_nx, MasaGratoR, 2026-12-26: its mf2_depth_handover_keep and mf2_depth_handover_readonly, the second first
// from tw2de_nx): which work on a depth target leaves its depth as it was. Header-only, no renderer types
// (tools/tests/depth_keep_rule_test.cpp).
#pragma once

#include <cstdint>

namespace renut::gpu {

// A draw, by RB_DEPTHCONTROL: the Z test on (bit 1), Z writes on (bit 2) and a function (bits 4-6) that can pass are what a
// write of the depth takes; with the function NEVER (0) no pixel gets that far. The stencil's part (bit 0) is not asked.
constexpr bool DrawKeepsDepth(uint32_t depth_control) {
  return !((depth_control & 2u) && (depth_control & 4u) && ((depth_control >> 4) & 7u) != 0u);
}

// A clear, by its flags (D3DCLEAR: 0x10 depth, 0x20 stencil, the low bits the colour targets).
constexpr bool ClearKeepsDepth(uint32_t clear_flags) {
  return !(clear_flags & 0x10u);
}

// The count a resolve of a target's depth is compared by: its writes but those that kept the depth. 'kept' is counted with
// 'writes', at the same places, so it is never more.
constexpr uint64_t DepthStamp(uint64_t writes, uint64_t kept) {
  return writes - kept;
}

static_assert(!DrawKeepsDepth(0x16) && !DrawKeepsDepth(0x76) && DrawKeepsDepth(0x06) && DrawKeepsDepth(0x12) &&
              DrawKeepsDepth(0x14) && DrawKeepsDepth(0x01) && !DrawKeepsDepth(0x17));
static_assert(ClearKeepsDepth(0x20) && ClearKeepsDepth(0x1) && !ClearKeepsDepth(0x10) && !ClearKeepsDepth(0x3F));

}  // namespace renut::gpu

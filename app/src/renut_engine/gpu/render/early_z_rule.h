/**
 * @file    renut_engine/gpu/render/early_z_rule.h
 * @brief   Port 1253 (nfsmw-nx, 2026-12-26; reworked): when a pixel shader that may discard has its depth tested before it
 *          (constant 909, banjo_deko3d_early_z), an open occlusion query included.
 *
 * Where a draw writes neither depth nor stencil, testing first gives the same picture and shades no hidden pixel. An occlusion
 * query counts the samples that pass the depth test: tested first, the ones the shader then discards are counted as well, and the
 * 360 counts them after it. A draw inside an open query (renut_occlusion_real) says so in a bit of its pipeline key, so the
 * pipelines of both kinds are kept beside each other.
 * tools/tests/early_z_rule_test.cpp checks it; tools/deko3d_variant_cache.py has the same rule (tools/tests/early_z_query_test.py).
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr uint32_t kDepthTestWord = 34;            // of PipelineKey::sasrt_words (bits 0, 2, 5 and 8 up are other items')
constexpr uint32_t kLateDepthTestBit = 0x10u;      // drawn inside an open occlusion query
constexpr uint32_t kFastMiscLateDepthTest = 1u << 31;  // the same fact in the fast draw path's 'misc'

// Whether the draw's key takes the bit: only a draw with a pixel shader can discard after its test.
constexpr bool LateDepthTestDraw(bool on, bool query_open, bool pixel_shader) { return on && query_open && pixel_shader; }

// Whether depth may be tested before the pixel shader, as far as the depth writes and the query go (the caller asks about the
// stencil). 'cannot_discard': a listed shader that discards nothing in this draw (port 751): its count is the same either way.
constexpr bool EarlyDepthTestAllowed(bool writes_depth, bool cannot_discard, uint32_t depth_test_word) {
  return cannot_discard || (!writes_depth && !(depth_test_word & kLateDepthTestBit));
}

}  // namespace renut::gpu

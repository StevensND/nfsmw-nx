/**
 * @file    gpu/render/index_rules.h
 * @brief   Ports 1096 and 1098 (smwos-nx and gracemeria-nx, 2026-12-26; reworked): the pure parts of the draw path's index
 *          handling. Checked by tools/tests/index_rules_test.cpp; render/draw.cpp calls them.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace renut::gpu {

// Port 1098 (gracemeria-nx): the Xenos takes 24 bits of a 32-bit vertex index and ignores the high byte
// (rex::graphics::xenos::kVertexIndexMask). A game that keeps something in that byte had its draws dropped (an index range
// past every limit) or drawn from the wrong vertices. The all-ones index, a strip's restart marker, is all ones in 24 bits
// too; it becomes 0xFFFFFFFF, which the rest of the draw path knows as the marker. Without a branch, so that the compiler
// makes vectors of it. Vertex indices only: a tessellated draw's index buffer can hold floats (its edge factors).
constexpr uint32_t kIndex24 = 0xFFFFFFu;
constexpr uint32_t VertexIndex24(uint32_t v) {
  const uint32_t low = v & kIndex24;
  return low | (low == kIndex24 ? 0xFF000000u : 0u);
}
inline void MaskIndices24(uint32_t *indices, size_t count) {
  for (size_t i = 0; i < count; ++i)
    indices[i] = VertexIndex24(indices[i]);
}

// Port 1098: a triangle fan's indices as a triangle list. 'restart': the index that ends one fan and starts the next (the
// guest's reset index while PA_SU_SC_MODE_CNTL has multi-primitive reset on), or kNoFanRestart: one fan. A fan of fewer
// than three indices has no triangle. 'out' is resized.
constexpr uint32_t kNoFanRestart = UINT32_MAX - 1;  // (no index: masked ones are below 2^24 or all ones)
inline void ExpandFan(const std::vector<uint32_t> &in, uint32_t restart, std::vector<uint32_t> &out) {
  const size_t n = in.size();
  out.resize(n > 2 ? (n - 2) * 3 : 0);
  size_t o = 0;
  for (size_t first = 0; first < n;) {
    size_t end = n;
    if (restart != kNoFanRestart)
      for (end = first; end < n && in[end] != restart;)
        ++end;
    for (size_t i = first + 2; i < end; ++i, o += 3) {
      out[o] = in[first];
      out[o + 1] = in[i - 1];
      out[o + 2] = in[i];
    }
    first = end + 1;
  }
  out.resize(o);
}
// The reset index as the draw's indices will hold it, or kNoFanRestart (reset off, or an index the format cannot hold).
constexpr uint32_t FanRestartOf(bool reset_on, uint32_t reset_index, bool is32) {
  if (!reset_on)
    return kNoFanRestart;
  if (is32)
    return VertexIndex24(reset_index);
  const uint32_t low = reset_index & kIndex24;
  // (the default, all ones, is the 16-bit format's all ones too: D3D's reset index is compared in the index's width)
  return low <= 0xFFFFu ? low : low == kIndex24 ? 0xFFFFu : kNoFanRestart;
}

// Port 1096 (smwos-nx): whether index lists that come with their draws are looked up by their content. Worth it only where
// lists come again: over kWindow frames, under one draw in eight found stops the lookups for kRest frames (a game that
// writes new indices for every draw pays the hash and a map entry for nothing), then they are tried again.
struct UpIndexGate {
  static constexpr uint64_t kWindow = 16, kRest = 240;
  static constexpr uint32_t kEnough = 64;
  uint64_t window_end = 0, rest_end = 0;
  uint32_t asked = 0, found = 0;
  bool Ask(uint64_t frame) {
    if (frame < rest_end)
      return false;
    if (frame >= window_end) {
      const bool poor = window_end && asked >= kEnough && found < asked / 8;
      asked = found = 0;
      window_end = poor ? 0 : frame + kWindow;
      if (poor) {
        rest_end = frame + kRest;
        return false;
      }
    }
    ++asked;
    return true;
  }
  void Found() { ++found; }
};

}  // namespace renut::gpu

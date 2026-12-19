// The user (2026-12-18, "figure out how to hook SMAA, FXAA and upscaling for katamari"): banjo_renut_composite_after_ps, a
// composite shader that counts only after another shader's draw in the same frame. Beautiful Katamari's copy shader
// (1A1FE07D0DD2A67A) copies the depth-of-field composite (464A90A8C7EB2388) back into the scene's target before the HUD,
// and is also the final copy of every frame, the 2D menus' too: only the copy after the composite is the frame's final
// 3D image. The rules here are pure (tools/tests/composite_after_rule_test.cpp); render/smaa.cpp keeps the frames.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace banjo::renut_gpu {

struct CompositeAfterPair {
  uint64_t composite = 0;
  uint64_t earlier = 0;
};

// One 16-digit (at most) hex hash, spaces around it allowed; false for anything else (empty, a stray character, too long).
inline bool ParseHexHash(std::string_view text, uint64_t &out) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
    text.remove_prefix(1);
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
    text.remove_suffix(1);
  if (text.empty() || text.size() > 16)
    return false;
  uint64_t v = 0;
  for (const char c : text) {
    uint32_t d;
    if (c >= '0' && c <= '9')
      d = uint32_t(c - '0');
    else if (c >= 'a' && c <= 'f')
      d = uint32_t(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F')
      d = uint32_t(c - 'A' + 10);
    else
      return false;
    v = v << 4 | d;
  }
  out = v;
  return true;
}

// "HASH, HASH, ...": the hashes in order; a malformed item (a bad or zero hash) is left out and counted in *bad (the list
// parser of banjo_renut_smaa_after_ps throws on one: std::stoull).
inline std::vector<uint64_t> ParseHashList(std::string_view text, size_t *bad = nullptr) {
  std::vector<uint64_t> v;
  size_t rejected = 0;
  while (!text.empty()) {
    const size_t comma = text.find(',');
    const std::string_view item = text.substr(0, comma);
    text = comma == std::string_view::npos ? std::string_view() : text.substr(comma + 1);
    if (item.find_first_not_of(" \t") == std::string_view::npos)
      continue;
    uint64_t h = 0;
    if (ParseHexHash(item, h) && h)
      v.push_back(h);
    else
      ++rejected;
  }
  if (bad)
    *bad = rejected;
  return v;
}

// "COMPOSITE:EARLIER, ...": the pairs in order. A malformed item (no ':', a bad hash, a zero hash) is left out and counted
// in *bad (render/smaa.cpp warns at start); the composite it named then counts as banjo_renut_smaa_after_ps alone says.
inline std::vector<CompositeAfterPair> ParseCompositeAfterPairs(std::string_view text, size_t *bad = nullptr) {
  std::vector<CompositeAfterPair> pairs;
  size_t rejected = 0;
  while (!text.empty()) {
    const size_t comma = text.find(',');
    const std::string_view item = text.substr(0, comma);
    text = comma == std::string_view::npos ? std::string_view() : text.substr(comma + 1);
    if (item.find_first_not_of(" \t") == std::string_view::npos)
      continue;  // (an empty item: "a,,b" or a trailing comma)
    const size_t colon = item.find(':');
    CompositeAfterPair p;
    if (colon == std::string_view::npos || !ParseHexHash(item.substr(0, colon), p.composite) ||
        !ParseHexHash(item.substr(colon + 1), p.earlier) || !p.composite || !p.earlier) {
      ++rejected;
      continue;
    }
    pairs.push_back(p);
  }
  if (bad)
    *bad = rejected;
  return pairs;
}

// Whether a draw by 'ps_hash' (a composite of banjo_renut_smaa_after_ps) counts in frame 'frame'. seen_frames[i] is the
// frame of the last draw by pairs[i].earlier (0: never). A composite with no pair counts as before; with pairs, it counts
// when any of its earlier shaders drew in this frame.
inline bool CompositeAfterOk(const std::vector<CompositeAfterPair> &pairs, const uint64_t *seen_frames, uint64_t ps_hash,
                             uint64_t frame) {
  bool listed = false;
  for (size_t i = 0; i < pairs.size(); ++i) {
    if (pairs[i].composite != ps_hash)
      continue;
    listed = true;
    if (seen_frames[i] == frame && frame != 0)
      return true;
  }
  return !listed;
}

}  // namespace banjo::renut_gpu

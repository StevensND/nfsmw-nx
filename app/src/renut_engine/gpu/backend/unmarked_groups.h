// Port 834 (pes13-nx f44d36ae, 2026-12-11, GPL-3.0): float constant groups a game writes with no dirty mark.
// No project headers, so tools/tests/unmarked_groups_test.cpp builds it alone (backend/queued.cpp uses it).
//
// The delta chain sends only the groups m_Pending marks dirty (bit 63 - group, four registers a group). PES 2013 writes
// the vertex shader's float constants c0-c3 (its 2D draws' pixel-to-clip scale and offset) with no mark (the layout guard,
// renut_delta_layout_guard, tripped on vertex group 0), so those draws took another pass's c0-c3: positions in pixels,
// w 1/32, off screen (the lineups' blue veil, the match's missing HUD). The groups named by the two keys are compared at
// each capture with what the last capture saw (64 bytes a group) and marked when they changed.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace renut::gpu::unmarked {

constexpr uint32_t kGroupBytes = 64;                    // four registers of 16 bytes
constexpr uint32_t kStageBytes = 256 * 16;              // 256 float registers a stage
constexpr uint32_t kSeenBytes = 2 * kStageBytes;        // vertex, then pixel

// A hex mask ("8000000000000000", an optional 0x, spaces around it). False (mask 0, the feature off) for an empty text,
// a character that is no hex digit, or more than 16 digits: a typo in a toml never marks a random set of groups.
inline bool ParseMask(const char *text, uint64_t &mask) {
  mask = 0;
  if (!text)
    return false;
  while (*text == ' ' || *text == '\t')
    ++text;
  if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
    text += 2;
  uint32_t digits = 0;
  uint64_t value = 0;
  for (; *text; ++text) {
    const char c = *text;
    uint32_t d;
    if (c >= '0' && c <= '9')
      d = uint32_t(c - '0');
    else if (c >= 'a' && c <= 'f')
      d = uint32_t(c - 'a') + 10;
    else if (c >= 'A' && c <= 'F')
      d = uint32_t(c - 'A') + 10;
    else if (c == ' ' || c == '\t') {
      for (; *text; ++text)
        if (*text != ' ' && *text != '\t')
          return false;
      break;
    } else
      return false;
    if (++digits > 16)
      return false;
    value = (value << 4) | d;
  }
  if (!digits)
    return false;
  mask = value;
  return true;
}

// Compares the groups of 'mask' (bit 63 - group) of one stage's registers 'region' (kStageBytes) with 'seen' (the same
// size, the last capture's), copies what changed into 'seen', and returns the changed groups' bits.
inline uint64_t CompareGroups(uint64_t mask, uint8_t *seen, const uint8_t *region) {
  uint64_t changed = 0;
  while (mask) {
    const uint32_t group = uint32_t(__builtin_clzll(mask));  // bit 63 - group
    const uint64_t bit = uint64_t(1) << (63 - group);
    mask &= ~bit;
    const uint32_t at = group * kGroupBytes;
    if (at + kGroupBytes > kStageBytes)  // (never: 64 groups of 64 bytes are the whole stage)
      continue;
    if (std::memcmp(seen + at, region + at, kGroupBytes) != 0) {
      std::memcpy(seen + at, region + at, kGroupBytes);
      changed |= bit;
    }
  }
  return changed;
}

}  // namespace renut::gpu::unmarked

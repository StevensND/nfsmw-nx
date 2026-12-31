/**
 * @file    gpu/render/card_group_spans.h
 * @brief   Port 1102 (gracemeria-nx, 2026-12-26): the store cards' groups (64 cards each) that cover pages first..last in the
 *          four guest views of physical memory. Checked by tools/tests/card_group_spans_test.cpp; render/draw.cpp
 *          CardGroupsClean calls it.
 */
#pragma once

#include <algorithm>
#include <cstdint>

namespace renut::gpu {

// Page p's cards: 0xA0000 + p, 0xC0000 + p, 0xE0000 + p - 1 (from page 1 on) and, below 0x1000, 0x7F000 + p. Each view's
// span of groups to span(first group, last group), which answers false to stop: written out (each view's first card is
// the first of its group), where the loop before made two arrays of the views' bounds and went through them.
template <class Span>
[[gnu::always_inline]] inline bool ForCardGroupSpans(uint32_t first, uint32_t last, Span &&span) {
  constexpr uint32_t kA = 0xA0000u >> 6, kC = 0xC0000u >> 6, kE = 0xE0000u >> 6, kLow = 0x7F000u >> 6;
  static_assert((0xA0000u | 0xC0000u | 0xE0000u | 0x7F000u) % 64 == 0);
  const uint32_t f = first >> 6, l = last >> 6;
  return span(kA + f, kA + l) && span(kC + f, kC + l) &&
         (last == 0 || span(kE + ((first ? first - 1u : 0u) >> 6), kE + ((last - 1u) >> 6))) &&
         (first >= 0x1000u || span(kLow + f, kLow + std::min(l, 0xFFFu >> 6)));
}

}  // namespace renut::gpu

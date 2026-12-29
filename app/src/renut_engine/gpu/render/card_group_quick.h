/**
 * @file    gpu/render/card_group_quick.h
 * @brief   Port 1610 (host code round 2, 2026-12-27): the store cards' groups of a short range (up to 1.75 MB) in the four guest
 *          views of physical memory, read as one word a view. The same groups as ForCardGroupSpans (card_group_spans.h),
 *          checked by tools/tests/card_group_quick_test.cpp; render/draw.cpp PagesCleanImpl asks it first.
 */
#pragma once

#include <cstdint>
#include <cstring>

namespace renut::gpu {

[[gnu::always_inline]] inline uint64_t CardGroupWord(const uint8_t *groups, uint32_t g) {
  uint64_t w;
  std::memcpy(&w, groups + g, 8);
  return w;
}

// Whether every group that holds a card of pages first..last stands (its byte is 1: 0 says a card of it was written).
// False also for what this short form leaves to the long one: page 0, more than seven groups, the last 2 MB of the 512
// (a word would pass the table's end), and a range across the 16 MB the 0x7F000000 view covers.
// Each view's word holds the range's first group in its lowest byte; the bytes past its last group are not asked.
[[gnu::always_inline]] inline bool CardGroupsStandQuick(const uint8_t *groups, uint32_t first, uint32_t last) {
  constexpr uint32_t kA = 0xA0000u >> 6, kC = 0xC0000u >> 6, kE = 0xE0000u >> 6, kLow = 0x7F000u >> 6;
  constexpr uint64_t kOnes = 0x0101010101010101ull;
  const uint32_t f = first >> 6, more = (last >> 6) - f;
  if (first - 1u >= 0x1FE00u - 1u || more >= 7u) [[unlikely]]
    return false;
  uint64_t w = CardGroupWord(groups, kA + f) & CardGroupWord(groups, kC + f);
  if (first < 0x1000u) {
    if (last >= 0x1000u) [[unlikely]]
      return false;
    w &= CardGroupWord(groups, kLow + f);
  }
  // Page p's card in the 0xE0000000 view lies a page lower: the groups of cards first - 1 to last - 1.
  const uint32_t ef = (first - 1u) >> 6, emore = ((last - 1u) >> 6) - ef;
  const uint64_t e = CardGroupWord(groups, kE + ef);
  return ((~w & (kOnes >> (56u - 8u * more))) | (~e & (kOnes >> (56u - 8u * emore)))) == 0;
}

// Whether bit 0 is set in every card of offsets lo..hi (whole words of the table, the ones around the span masked: no byte
// past the table is read, its size being a multiple of eight).
[[gnu::always_inline]] inline bool CardSpanClean(const uint8_t *cards, uint32_t lo, uint32_t hi) {
  constexpr uint64_t kOnes = 0x0101010101010101ull;
  uint64_t mask = kOnes << ((lo & 7u) * 8u), written = 0;
  for (uint32_t w = lo >> 3; w < hi >> 3; ++w, mask = kOnes)
    written |= mask & ~CardGroupWord(cards, w << 3);
  return ((written | (mask & (kOnes >> ((7u - (hi & 7u)) * 8u)) & ~CardGroupWord(cards, hi & ~7u)))) == 0;
}

// For a range some of whose groups do not stand (one written lately): whether none of its own cards is written. Read only
// in the groups that do not stand: in the others no card is. The same cards as PagesCleanCards' loop (render/draw.cpp).
inline bool CardsCleanWhereLeft(const uint8_t *cards, const uint8_t *groups, uint32_t first, uint32_t last) {
  const auto view = [&](uint32_t lo, uint32_t hi) __attribute__((always_inline)) {
    for (uint32_t g = lo >> 6; g <= hi >> 6; ++g) {
      if (__atomic_load_n(&groups[g], __ATOMIC_RELAXED))
        continue;
      const uint32_t a = g << 6;
      if (!CardSpanClean(cards, lo > a ? lo : a, hi < a + 63u ? hi : a + 63u))
        return false;
    }
    return true;
  };
  return view(0xA0000u + first, 0xA0000u + last) && view(0xC0000u + first, 0xC0000u + last) &&
         (last == 0 || view(0xE0000u + (first ? first : 1u) - 1u, 0xE0000u + last - 1u)) &&
         (first >= 0x1000u || view(0x7F000u + first, 0x7F000u + (last < 0xFFFu ? last : 0xFFFu)));
}

// tabletennis-nx (2026-12-29): the same cards in the same groups, and those written taken in the one pass: bit 0 set again, eight cards by one
// exclusive (only in the cards found written: one written behind the look stays written, and the other bits are not ours), then
// found(page) for each. Whether there was one. Pages 1 to 0x1FFFE.
template <class Found>
[[gnu::always_inline]] inline bool CardsTakeWhereLeft(uint8_t *cards, const uint8_t *groups, uint32_t first, uint32_t last, Found found) {
  typedef uint64_t __attribute__((may_alias)) Eight;
  bool any = false;
  const auto view = [&](uint32_t base, uint32_t from, uint32_t to) __attribute__((always_inline)) {  // (page p's card is base + p)
    const uint32_t lo = base + from, hi = base + to;
    for (uint32_t g = lo >> 6; g <= hi >> 6; ++g) {
      if (__atomic_load_n(&groups[g], __ATOMIC_RELAXED))
        continue;
      const uint32_t a = g << 6, b = hi < a + 63u ? hi : a + 63u;
      uint32_t at = lo > a ? lo : a;
      uint64_t mask = 0x0101010101010101ull << ((at & 7u) * 8u);
      for (at &= ~7u; at <= b; at += 8u, mask = 0x0101010101010101ull) {
        if (b - at < 7u)
          mask &= 0x0101010101010101ull >> ((7u - (b - at)) * 8u);
        uint64_t written = mask & ~CardGroupWord(cards, at);
        if (!written) [[likely]]
          continue;
        any = true;
        __atomic_fetch_or(reinterpret_cast<Eight *>(cards + at), written, __ATOMIC_RELAXED);
        for (; written; written &= written - 1u)
          found(at + (uint32_t(__builtin_ctzll(written)) >> 3) - base);
      }
    }
  };
  view(0xA0000u, first, last);
  view(0xC0000u, first, last);
  view(0xE0000u - 1u, first, last);
  if (first < 0x1000u)
    view(0x7F000u, first, last < 0xFFFu ? last : 0xFFFu);
  return any;
}

}  // namespace renut::gpu

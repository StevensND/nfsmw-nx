/**
 * @file    gpu/render/texture_pages_rule.h
 * @brief   tabletennis-nx (2026-12-29, tt_texture_page_hashes): the hash of every byte of a texture's guest memory, kept as one
 *          hash per 4 KB page, so that a check hashes the pages written since the last one and not the whole texture.
 *          Checked by tools/tests/texture_pages_rule_test.cpp; render/textures.cpp HashAgain and ContentHash use it.
 *
 * The store cards say which page a store began in, and give the page the number of the interval (kick) in which that was found
 * (render/draw.cpp g_page_serial). A store may run on into the next page without marking it. So a page may hold other bytes than
 * at interval I only if it or the page before it was found written in I or later: those pages are hashed again and compared,
 * each only as far as it is the texture's. I itself counts, as everywhere: a store's card can be seen before its bytes.
 *
 * Of a page found written only in the page before it, no byte behind the first kTextureSpillBytes can be another one: so far a mark
 * speaks for the next page, and no further (cpu/reset_guard.h kSpill, which counts on it too: tools/card_spill.py gives a longer
 * group of stores a second mark, tools/tests/card_pages_test.py looks at the generated code; the hand-written writers mark every
 * page they touch). Those first bytes have a hash of their own.
 *
 * The whole hash is the hash of the pages' hashes: a function of the bytes alone, however few of them were read for it.
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace renut::gpu {

constexpr uint32_t kTexturePageBytes = 4096;
constexpr uint32_t kTextureSpillBytes = 256;

// Calls page(p, front) for every page p of first..last that may have been written, in order: it was found written, or ('front') only
// the page before it was. next(from, to): the first page of from..to found written, or one past 'to'. Ends early, with false, when
// page says false.
template <typename Next, typename Page>
[[gnu::always_inline]] inline bool ForPagesWritten(uint32_t first, uint32_t last, Next &&next, Page &&page) {
  uint32_t w = next(first - 1u, last);
  while (w <= last) {
    if (w >= first && !page(w, false))
      return false;
    const uint32_t then = next(w + 1u, last);
    if (w < last && then != w + 1u && !page(w + 1u, true))
      return false;
    w = then;
  }
  return true;
}

// The same calls of page in the same order, each one page late: ask(p, front) for a page comes before page() of the one in front of
// it in that order, so that its bytes are on their way from memory while the other is hashed.
template <typename Next, typename Ask, typename Page>
[[gnu::always_inline]] inline bool ForPagesWrittenAhead(uint32_t first, uint32_t last, Next &&next, Ask &&ask, Page &&page) {
  uint32_t held = 0;
  bool any = false, held_front = false;
  if (!ForPagesWritten(first, last, next, [&](uint32_t p, bool front) {
        ask(p, front);
        const bool go_on = !any || page(held, held_front);
        held = p, held_front = front, any = true;
        return go_on;
      }))
    return false;
  return !any || page(held, held_front);
}

struct TexturePages {
  uint32_t pages[2] = {}, sizes[2] = {};  // the texture's extent: the base level's first page and bytes, the mips'
  uint32_t interval = UINT32_MAX;  // the interval in which the memory last held what the hashes are of (all ones: none taken)
  bool sampled_known = false;      // 'sampled' is the sampled hash of the same bytes
  uint64_t whole = 0, sampled = 0;
  std::vector<uint64_t> hashes;    // the pages', the base level's first; behind them each page's first kTextureSpillBytes' alone
  // For the report, since the last one: checks, pages hashed whole and heads alone, the first and last page hashed whole.
  struct Looks {
    uint32_t checks = 0, whole = 0, heads = 0, first = UINT32_MAX, last = 0;
  } looks;

  static uint32_t Pages(uint32_t bytes) { return uint32_t((uint64_t(bytes) + kTexturePageBytes - 1u) / kTexturePageBytes); }
  static bool Physical(uint32_t page, uint32_t bytes) { return page + Pages(bytes) <= 0x20000u; }  // (has cards)

  // Another extent than last time: nothing is known of it.
  void SetExtent(const uint32_t (&p)[2], const uint32_t (&s)[2]) {
    if (pages[0] == p[0] && pages[1] == p[1] && sizes[0] == s[0] && sizes[1] == s[1]) [[likely]]
      return;
    *this = {};
    for (uint32_t i = 0; i < 2; ++i) {
      pages[i] = p[i];
      sizes[i] = s[i];
    }
  }
  bool HasCards() const {
    return (!pages[0] || Physical(pages[0], sizes[0])) && (!pages[1] || Physical(pages[1], sizes[1]));
  }

  // Whether the memory still holds the bytes 'whole' is of. The cards of the extent and of the page before each range were read
  // in this interval, 'now'. next(from, to, since): as ForPagesWritten's, since interval 'since'; hash(page, from, bytes, seed): the hash
  // of 'bytes' bytes of the page from its byte 'from'. 'spill': a page with only the one before it written is asked for its first bytes alone.
  // ask(page, bytes): the page's first 'bytes' bytes are hashed soon.
  template <typename Next, typename Ask, typename Hash>
  bool Same(uint32_t now, bool spill, Next &&next, Ask &&ask, Hash &&hash) {
    if (interval == UINT32_MAX || !HasCards())
      return false;
    const uint64_t *kept = hashes.data();
    const size_t heads = hashes.size() / 2;
    ++looks.checks;
    for (uint32_t i = 0; i < 2; ++i) {
      if (!pages[i] || !sizes[i])
        continue;
      const uint32_t first = pages[i], count = Pages(sizes[i]);
      const auto page = [&](uint32_t p, bool front) {
        const uint32_t bytes = PageBytes(i, p), head = std::min(bytes, kTextureSpillBytes);
        const uint64_t h = hash(p, 0u, head, uint64_t(0));
        if (front && spill) {
          ++looks.heads;
          return h == kept[heads + (p - first)];
        }
        ++looks.whole;
        looks.first = std::min(looks.first, p);
        looks.last = std::max(looks.last, p);
        return h == kept[heads + (p - first)] && (bytes == head || hash(p, head, bytes - head, h) == kept[p - first]);
      };
      if (!ForPagesWrittenAhead(first, first + count - 1u, [&](uint32_t from, uint32_t to) { return next(from, to, interval); },
                                [&](uint32_t p, bool front) { ask(p, front && spill ? kTextureSpillBytes : PageBytes(i, p)); }, page))
        return false;
      kept += count;
    }
    interval = now;
    return true;
  }

  // The whole hash, of the memory as it is: every page hashed ('all'), or those that may have been written since the hashes were
  // right (the cards read as for Same).
  template <typename Next, typename Hash, typename HashOfHashes>
  uint64_t TakeWhole(uint32_t now, bool all, Next &&next, Hash &&hash, HashOfHashes &&hash_of_hashes) {
    const uint32_t counts[2] = {pages[0] ? Pages(sizes[0]) : 0u, pages[1] ? Pages(sizes[1]) : 0u};
    all |= interval == UINT32_MAX || !HasCards();
    const size_t heads = size_t(counts[0]) + counts[1];
    hashes.resize(heads * 2);
    uint64_t *kept = hashes.data();
    for (uint32_t i = 0; i < 2; ++i) {
      if (!counts[i])
        continue;
      const uint32_t first = pages[i], last = first + counts[i] - 1u;
      const auto take = [&](uint32_t p, bool) {
        const uint32_t bytes = PageBytes(i, p), head = std::min(bytes, kTextureSpillBytes);
        const uint64_t h = hash(p, 0u, head, uint64_t(0));
        kept[heads + (p - first)] = h;
        kept[p - first] = bytes == head ? h : hash(p, head, bytes - head, h);
        return true;
      };
      if (all)
        for (uint32_t p = first; p <= last; ++p)
          take(p, false);
      else
        ForPagesWritten(first, last, [&](uint32_t from, uint32_t to) { return next(from, to, interval); }, take);
      kept += counts[i];
    }
    interval = now;
    sampled_known = false;
    return whole = heads ? hash_of_hashes(hashes.data(), heads * sizeof(uint64_t)) : 0;
  }

 private:
  uint32_t PageBytes(uint32_t range, uint32_t page) const {
    return std::min(kTexturePageBytes, sizes[range] - (page - pages[range]) * kTexturePageBytes);
  }
};

}  // namespace renut::gpu

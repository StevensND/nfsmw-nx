// Port 594 (2026-12-08; Theft4-NX U45 ffaa3ac and BigTheftNX-4 beta 1, made general): the marked deltas'
// (ssasr_renut_host50 #2) chunks compared at every delta. Pure rules, with a host test
// (tools/tests/marked_compare_rule_test.cpp); queued.cpp takes them with its touch-bit table.
#pragma once

#include <bit>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <string_view>

namespace renut::gpu::marked_compare {

// ssasr_renut_host50_always_compare's text ("0x3140,0x3180": commas, semicolons or spaces between; hex or decimal) as
// touch bits: an item names the bit b whose chunk offset at[b] it is, among the read bits only. Every other item (not a
// number, or no read chunk at that offset) goes to on_bad and is left out.
template <typename OnBad>
uint64_t ParseBits(std::string_view text, const uint16_t (&at)[64], uint64_t read_bits, OnBad &&on_bad) {
  uint64_t bits = 0;
  size_t i = 0;
  while (i < text.size()) {
    size_t end = text.find_first_of(", ;", i);
    if (end == std::string_view::npos)
      end = text.size();
    const std::string item(text.substr(i, end - i));
    i = end + 1;
    if (item.empty())
      continue;
    char *stop = nullptr;
    const unsigned long offset = std::strtoul(item.c_str(), &stop, 0);
    uint64_t bit = 0;
    if (stop && *stop == '\0' && offset <= 0xFFFFu)
      for (uint32_t b = 0; b < 64; ++b)
        if (((read_bits >> b) & 1) && at[b] == offset)
          bit = uint64_t(1) << b;
    if (!bit) {
      on_bad(item);
      continue;
    }
    bits |= bit;
  }
  return bits;
}

// ssasr_renut_host50_learn_chunks: a missed chunk (touch bit 'bit') is learnt when the learnt set with it holds at most
// 'cap' chunks (cap 0: never; the marked compare goes off as before).
inline bool LearnFits(uint64_t learned_before, uint64_t bit, int cap) {
  return cap > 0 && std::popcount(learned_before | bit) <= cap;
}

// Port 759: such bits as that text, to paste into a toml ("0x2880,0x28C0").
inline std::string ListText(uint64_t bits, const uint16_t (&at)[64]) {
  static const char digits[] = "0123456789ABCDEF";
  std::string text;
  for (uint64_t m = bits; m; m &= m - 1) {
    const uint32_t offset = at[std::countr_zero(m)];
    text += text.empty() ? "0x" : ",0x";
    bool begun = false;
    for (int shift = 12; shift >= 0; shift -= 4) {
      const uint32_t d = (offset >> shift) & 15u;
      if (d || begun || !shift) {
        text += digits[d];
        begun = true;
      }
    }
  }
  return text;
}

// Port 1272 (MPayne3-nx, maafeu, 2026-12-26): the 32-bit words of a chunk that differ, big-endian as the game wrote them,
// with their offsets from the chunk's start ("+0x10: 40000000 was 00000002; ..."), at most 'most' of them.
inline std::string ChangedWordsText(const uint8_t *now, const uint8_t *was, uint32_t bytes, uint32_t most = 6) {
  static const char digits[] = "0123456789ABCDEF";
  std::string text;
  uint32_t shown = 0, more = 0;
  for (uint32_t at = 0; at + 4 <= bytes; at += 4) {
    if (now[at] == was[at] && now[at + 1] == was[at + 1] && now[at + 2] == was[at + 2] && now[at + 3] == was[at + 3])
      continue;
    if (shown == most) {
      ++more;
      continue;
    }
    ++shown;
    text += text.empty() ? "+0x" : "; +0x";
    if (at >= 256)
      text += digits[(at >> 8) & 15u];
    if (at >= 16)
      text += digits[(at >> 4) & 15u];
    text += digits[at & 15u];
    text += ": ";
    for (const uint8_t *side : {now, was}) {
      for (uint32_t b = 0; b < 4; ++b) {
        text += digits[side[at + b] >> 4];
        text += digits[side[at + b] & 15u];
      }
      if (side == now)
        text += " was ";
    }
  }
  if (more)
    text += "; ...";
  return text;
}

}  // namespace renut::gpu::marked_compare

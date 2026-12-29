/**
 * @file        rex/cvar_text.h
 * @brief       The settings' descriptions, packed by the compiler
 *
 * @remarks     Port 1922 (host code round, 2026-12-28). A port has some 4,000 settings, and what they say of themselves was 844 KB of the
 *              program: kept twice in memory on the Switch and copied to the heap once more at the start, for the settings window, the
 *              console and --help. A definition (REXCVAR_DEFINE_*) is written as ever; Pack() puts its text into bytes that stand for
 *              letters and for whole words (rex/cvar_words.h; about a third of the size), unpacks it again and stops the compiler if one
 *              letter differs. Text() gives it back when somebody asks.
 *              The bytes, up to a 0: 9, 10 and 32 to 126 are letters; kRaw means the byte behind it as it is; the next kLeads values, with
 *              the byte behind them, and all the others are words.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include <rex/cvar_words.h>

namespace rex::cvar::text {

constexpr bool IsLetter(uint8_t c) { return (c >= 32 && c < 127) || c == 9 || c == 10; }

// The values that are no letters, counted: 0 for the first of them (1), 157 for the last (255).
constexpr unsigned kRawRank = 0, kLeadRank = 1, kLeads = 8, kOneRank = kLeadRank + kLeads, kOnes = 158 - kOneRank;
constexpr unsigned RankOf(uint8_t c) { return c < 9 ? c - 1u : c < 32 ? c - 3u : c - 98u; }
constexpr uint8_t ByteOf(unsigned rank) { return uint8_t(rank < 8 ? rank + 1 : rank < 29 ? rank + 3 : rank + 98); }
static_assert(kWords <= kOnes + kLeads * 255 && sizeof(kWordOrder) == kWords * 2 + 1);
static_assert(RankOf(255) == 157 && ByteOf(157) == 255 && ByteOf(RankOf(8)) == 8 && ByteOf(RankOf(11)) == 11 && ByteOf(RankOf(127)) == 127);

// Where every kMark-th word stands in kWordList.
constexpr unsigned kMark = 32;
struct Marks {
  uint16_t at[(kWords + kMark - 1) / kMark] = {};
};
consteval Marks MakeMarks() {
  Marks m;
  size_t p = 0;
  for (unsigned w = 0; w < kWords; ++w) {
    if (w % kMark == 0) m.at[w / kMark] = uint16_t(p);
    p += 1 + uint8_t(kWordList[p]);
  }
  if (p + 1 != sizeof(kWordList) || p > 0xFFFF) throw "rex/cvar_words.h: the words' number is wrong";
  return m;
}

// ---- The compiler's side --------------------------------------------------------------------------------------------

// Where every word stands, and where the words that begin with two letters stand in kWordOrder. (A template: made only in a file that
// defines settings.)
struct Index {
  uint16_t at[kWords] = {};
  uint16_t order[kWords] = {};     // kWordOrder's numbers
  uint16_t first[128 * 128] = {};  // a pair's first place in it
  uint8_t many[128 * 128] = {};    // and how many words begin so
};
template <int = 0>
consteval Index MakeIndex() {
  Index x;
  size_t p = 0;
  for (unsigned w = 0; w < kWords; ++w) {
    x.at[w] = uint16_t(p);
    p += 1 + uint8_t(kWordList[p]);
  }
  for (unsigned i = 0; i < kWords; ++i) {
    const unsigned w = (uint8_t(kWordOrder[i * 2]) - 1u) * 250 + uint8_t(kWordOrder[i * 2 + 1]) - 1u;
    const unsigned pair = uint8_t(kWordList[x.at[w] + 1]) * 128u + uint8_t(kWordList[x.at[w] + 2]);
    x.order[i] = uint16_t(w);
    if (x.many[pair]++ == 0) x.first[pair] = uint16_t(i);
    if (x.many[pair] != i - x.first[pair] + 1) throw "rex/cvar_words.h: the words are not in their order";
  }
  return x;
}
template <int kI = 0>
constexpr Index kIndex = MakeIndex<kI>();

consteval size_t Length(const char* s) {
  size_t n = 0;
  while (s[n]) ++n;
  return n;
}

template <size_t kRoom>
struct Long {
  uint8_t bytes[kRoom] = {};
  size_t size = 0;
};

// The packed text of `s`, of n letters: the longest word at each place. (__builtin_memcmp: the compiler answers it at once, where it walks
// a loop letter by letter; 200 settings take it 2 s instead of 5.)
template <size_t n>
consteval Long<2 * n + 1> Pack(const char* s) {
  const Index& x = kIndex<>;
  Long<2 * n + 1> out;
  for (size_t i = 0; i < n;) {
    const uint8_t a = uint8_t(s[i]), b = i + 1 < n ? uint8_t(s[i + 1]) : uint8_t(0);
    const unsigned pair = a < 128 && b < 128 ? a * 128u + b : 0u;
    unsigned word = kWords;
    size_t length = 0;
    for (unsigned k = 0; k < x.many[pair]; ++k) {
      const unsigned w = x.order[x.first[pair] + k];
      const size_t m = uint8_t(kWordList[x.at[w]]);
      if (m <= n - i && __builtin_memcmp(kWordList + x.at[w] + 1, s + i, m) == 0) {
        word = w;
        length = m;
        break;
      }
    }
    if (word < kOnes) {
      out.bytes[out.size++] = ByteOf(kOneRank + word);
      i += length;
    } else if (word < kWords) {
      out.bytes[out.size++] = ByteOf(kLeadRank + (word - kOnes) / 255);
      out.bytes[out.size++] = uint8_t((word - kOnes) % 255 + 1);
      i += length;
    } else {
      if (!IsLetter(a)) out.bytes[out.size++] = ByteOf(kRawRank);
      out.bytes[out.size++] = a;
      ++i;
    }
  }
  out.bytes[out.size++] = 0;
  // Back again, letter by letter.
  size_t i = 0;
  for (const uint8_t* p = out.bytes; *p; ++p) {
    if (IsLetter(*p)) {
      if (i >= n || uint8_t(s[i++]) != *p) throw "a setting's description does not come back (rex/cvar_text.h)";
      continue;
    }
    const unsigned rank = RankOf(*p);
    if (rank == kRawRank) {
      if (i >= n || uint8_t(s[i++]) != *++p) throw "a setting's description does not come back (rex/cvar_text.h)";
      continue;
    }
    unsigned w = rank - kOneRank;
    if (rank < kOneRank) w = kOnes + (rank - kLeadRank) * 255 + *++p - 1;
    const size_t m = uint8_t(kWordList[x.at[w]]);
    if (m > n - i || __builtin_memcmp(kWordList + x.at[w] + 1, s + i, m) != 0)
      throw "a setting's description does not come back (rex/cvar_text.h)";
    i += m;
  }
  if (i != n) throw "a setting's description does not come back whole (rex/cvar_text.h)";
  return out;
}

template <size_t kSize>
struct Packed {
  uint8_t bytes[kSize];
};
template <size_t kSize, size_t kRoom>
consteval Packed<kSize> Fit(const Long<kRoom>& from) {
  Packed<kSize> out{};
  for (size_t i = 0; i < kSize; ++i) out.bytes[i] = from.bytes[i];
  return out;
}

// ---- The program's side (sdk/src/core/cvar.cpp) ---------------------------------------------------------------------

inline std::string Unpack(const uint8_t* p) {
  static constexpr Marks kMarks = MakeMarks();
  std::string out;
  if (!p) return out;
  for (; *p; ++p) {
    if (IsLetter(*p)) {
      out.push_back(char(*p));
      continue;
    }
    const unsigned rank = RankOf(*p);
    if (rank == kRawRank) {
      out.push_back(char(*++p));
      continue;
    }
    unsigned w = rank - kOneRank;
    if (rank < kOneRank) w = kOnes + (rank - kLeadRank) * 255 + *++p - 1;
    const char* t = kWordList + kMarks.at[w / kMark];
    for (unsigned k = w % kMark; k; --k) t += 1 + uint8_t(*t);
    out.append(t + 1, uint8_t(*t));
  }
  return out;
}

}  // namespace rex::cvar::text

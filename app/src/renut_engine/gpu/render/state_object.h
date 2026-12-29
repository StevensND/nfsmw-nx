// Port 1801 (the direct mode made faster, 2026-12-27; renut_state_objects): the exact name of a draw's state and the table its answers
// are found in again (render/state_objects.inl). A pure rule: tools/tests/state_object_test.py.
//
// The idea is mf2_nx's (its pull request 3, native_state.inl): what Direct3D's words mean for deko3d is worked out once for each state.
// Here the name is the words themselves, copied as the device holds them and compared whole: nothing is told by a hash alone.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "draw_hash.h"
#include "only_tile_rule.h"
#include "../line_compare.h"

namespace renut::gpu::state_object {

// Where the words of a name lie in the device.
struct NameAt {
  uint32_t control;     // the control packet, twelve words (depth, blend, colour, clip, mode, viewport transform)
  uint32_t window;      // the window offset and scissor, three words
  uint32_t color_mask;  // one word
  uint32_t values;      // the stencil words, the alpha reference and the viewport, nine words
  uint32_t word_29c0;   // the viewport's word
  uint32_t vs, ps, declaration;
  uint32_t bools;       // eight words
};

// The first two lines and half of the third: the device's words as stored, then what is not in them.
struct StateName {
  uint8_t control[48];
  uint8_t window[12];
  uint8_t color_mask[4];
  // (64)
  uint8_t values[36];
  uint8_t word_29c0[4];
  uint8_t vs[4], ps[4], declaration[4];
  uint32_t primitive;
  uint32_t targets;  // the numbers of what the state reads of its targets (TargetsNames) and of its tile (TargetsWord)
  uint32_t world;    // the number of all else the answers were made with: raised when a record, a pipeline or a switch goes
  // (128)
  uint8_t bools[32];
};
static_assert(sizeof(StateName) == 160 && offsetof(StateName, values) == 64 && offsetof(StateName, bools) == 128);

template <NameAt kAt>
[[gnu::always_inline]] inline void ReadName(const uint8_t *device, uint32_t primitive, uint32_t targets, uint32_t world, StateName &n) {
  std::memcpy(n.control, device + kAt.control, sizeof(n.control));
  std::memcpy(n.window, device + kAt.window, sizeof(n.window));
  std::memcpy(n.color_mask, device + kAt.color_mask, sizeof(n.color_mask));
  std::memcpy(n.values, device + kAt.values, sizeof(n.values));
  std::memcpy(n.word_29c0, device + kAt.word_29c0, sizeof(n.word_29c0));
  std::memcpy(n.vs, device + kAt.vs, sizeof(n.vs));
  std::memcpy(n.ps, device + kAt.ps, sizeof(n.ps));
  std::memcpy(n.declaration, device + kAt.declaration, sizeof(n.declaration));
  n.primitive = primitive;
  n.targets = targets;
  n.world = world;
  std::memcpy(n.bools, device + kAt.bools, sizeof(n.bools));
}

// The tiles. A draw that is predicated to one of several is cut to that tile's rect (render/draw.cpp PredicatedTile), so the rect is part
// of what its viewport is made from: named by a number, never one for two rects; 0: a draw in more tiles, in none, or without tiles.
// (Until the second part of port 1801 no draw of a tiled scene was looked for: a game with multisampling has nearly all of its draws there.)
struct TileRect {
  int32_t x1, y1, x2, y2;
  bool operator==(const TileRect &) const = default;
};
struct alignas(64) TileHead {
  static constexpr uint32_t kMost = 16;  // (PredicatedTile's)
  uint32_t count = 0;         // the tiles
  uint32_t predication = ~0u;  // the replay's: every draw's own is cut by it
  uint8_t rect[kMost] = {};   // each tile's rect by its number
};
struct RectNumbers {
  static constexpr uint32_t kMost = 63;  // (TargetsWord has six bits)
  TileRect rect[kMost] = {};
  uint32_t count = 0;
};
// The rects of 'head's tiles by their numbers. True: more rects than there are numbers were met, and they begin again: every name made
// before must be another's from here on.
inline bool NameTiles(const TileRect *rects, uint32_t count, TileHead &head, RectNumbers &n) {
  static_assert(RectNumbers::kMost >= TileHead::kMost);
  head.count = count;
  const uint32_t named = count < TileHead::kMost ? count : TileHead::kMost;
  bool again = false;
  for (uint32_t i = 0; i < named; ++i) {
    uint32_t k = 0;
    while (k < n.count && !(n.rect[k] == rects[i]))
      ++k;
    if (k == n.count) {
      if (n.count == RectNumbers::kMost) {  // (once at most: a head's rects fit)
        n.count = 0;
        again = true;
        i = ~0u;  // (all of them once more)
        continue;
      }
      n.rect[n.count++] = rects[i];
    }
    head.rect[i] = uint8_t(k + 1);
  }
  return again;
}
// The number of the rect a draw is cut to. 'word': the device's predication (0: none, every tile).
[[gnu::always_inline]] inline uint32_t TileNumber(uint32_t word, const TileHead &head) {
  if (head.count < 2)
    return 0;
  const int32_t tile = OnlyTile((word ? word : ~0u) & head.predication, head.count < TileHead::kMost ? head.count : TileHead::kMost);
  return tile < 0 ? 0u : head.rect[tile];
}
constexpr uint32_t kTargetsBits = 26, kTargetsMost = (1u << kTargetsBits) - 1;
static_assert(RectNumbers::kMost < 1u << (32 - kTargetsBits));
constexpr uint32_t TargetsWord(uint32_t targets, uint32_t tile) { return targets | tile << kTargetsBits; }

// The whole name, the line with the shaders first: most others differ there.
[[gnu::always_inline]] inline bool SameName(const StateName &a, const StateName &b) {
  if (banjo::renut_gpu::Line64Differs(a.values, b.values, true) || banjo::renut_gpu::Line64Differs(a.control, b.control, true))
    return false;
  uint64_t differ = 0;
  for (uint32_t k = 0; k < sizeof(a.bools); k += 8) {
    uint64_t x, y;
    std::memcpy(&x, a.bools + k, 8);
    std::memcpy(&y, b.bools + k, 8);
    differ |= x ^ y;
  }
  return differ == 0;
}

// Which set a name is kept in, and its mark there. Two runs side by side (the CPU's CRC takes three cycles, and may start one each).
// Never 0.
[[gnu::always_inline]] inline uint32_t MarkOf(const StateName &n) {
  static_assert(sizeof(StateName) % 16 == 0);
  const uint8_t *const p = reinterpret_cast<const uint8_t *>(&n);
  uint32_t a = draw_hash::kSeed, b = ~draw_hash::kSeed;
  for (uint32_t k = 0; k < sizeof(StateName); k += 16) {
    uint64_t x, y;
    std::memcpy(&x, p + k, 8);
    std::memcpy(&y, p + k + 8, 8);
    a = draw_hash::Step(a, x);
    b = draw_hash::Step(b, y);
  }
  const uint32_t m = draw_hash::Step(a, b);
  return m ? m : 1u;
}

// Where the names are: sets of four, found by their marks, which lie apart (four sets a line). A name is given a place at the second
// time it is asked for in vain: one that never comes back (a fading alpha reference) takes none.
template <uint32_t kSetBits>
struct Places {
  static constexpr uint32_t kWays = 4, kSets = 1u << kSetBits, kPlaces = kSets * kWays, kNone = ~0u, kSeen = 64;
  uint32_t mark[kSets][kWays] = {};
  uint32_t seen[kSeen][kWays] = {};  // (sets too: of two states with one place for both, met in turn every frame, neither was ever made)
  uint8_t next[kSets] = {}, seen_next[kSeen] = {};

  static constexpr uint32_t SetOf(uint32_t m) { return draw_hash::Slot(m, kSetBits); }
  // The next place whose mark is m, from the way 'from' on; kNone: no more. (Its name says whether it is the one.)
  uint32_t Find(uint32_t m, uint32_t from = 0) const {
    const uint32_t s = SetOf(m);
    for (uint32_t w = from; w < kWays; ++w)
      if (mark[s][w] == m)
        return s * kWays + w;
    return kNone;
  }
  // Asked for in vain: whether it is to be made (it was asked for in vain before, and not four others of its set since).
  bool Again(uint32_t m) {
    uint32_t *const was = seen[m % kSeen];
    for (uint32_t w = 0; w < kWays; ++w)
      if (was[w] == m)
        return true;
    uint8_t &at = seen_next[m % kSeen];
    was[at % kWays] = m;
    at = uint8_t((at + 1) % kWays);
    return false;
  }
  // The place of a name to be made: an empty one, else the set's next in turn, never 'keep'.
  uint32_t Take(uint32_t m, uint32_t keep) {
    const uint32_t s = SetOf(m);
    uint32_t w = kWays;
    for (uint32_t k = 0; k < kWays; ++k)
      if (!mark[s][k]) {
        w = k;
        break;
      }
    if (w == kWays) {
      w = next[s] % kWays;
      if (s * kWays + w == keep)
        w = (w + 1) % kWays;
      next[s] = uint8_t((w + 1) % kWays);
    }
    mark[s][w] = m;
    return s * kWays + w;
  }
};

// Whether asking for names pays in this scene: after each kAsks of them with fewer than one in four found, the next kRest draws do
// not ask. The counts are the report's too, folded into 'Counts' when a round is over (four half words: they lie on a line that every
// asking draw reads anyway).
struct Pays {
  static constexpr uint32_t kAsks = 1024, kRest = 16384;
  struct Counts {
    uint32_t found = 0, by_next = 0;
  };
  uint16_t asked = 0, found = 0, by_next = 0, rest = 0;
  // Whether this draw asks; false: Round says.
  [[gnu::always_inline]] bool Ask() {
    if (rest != 0 || asked >= kAsks) [[unlikely]]
      return false;
    ++asked;
    return true;
  }
  void Fold(Counts &all) {
    all.found += found;
    all.by_next += by_next;
    asked = found = by_next = 0;
  }
  bool Round(Counts &all) {
    if (rest) {
      --rest;
      return false;
    }
    if (found * 4u < asked)
      rest = uint16_t(kRest);
    Fold(all);
    ++asked;
    return true;
  }
};

}  // namespace renut::gpu::state_object

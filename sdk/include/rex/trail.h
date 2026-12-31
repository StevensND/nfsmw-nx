// renut-ultimate (2026-12-14, port 779; docs/memory-predictor.md, "The trail"): a game thread's memory fetched ahead of it by
// another core.
//
// A game does nearly the same work every frame, so its objects come in the order of the last time. The game's thread writes
// down where it is, one word a visit at the loads that wait most (REX_PF_TRAIL, tools/prefetch_ahead.py), and does nothing else for
// it. A helper thread at the lowest priority, on a core with time to spare, reads those words, keeps the place in the last round
// that matches them, and asks for the lines that came next there: into the L2, which the four cores share. The game's thread then
// finds them 20 cycles away where the memory is 160 to 200.
//
// The helper only asks (PRFM): a wrong guess costs a line of the L2 and a trip on the bus, it can never change the game. Nothing
// the game's thread does waits for the helper: no helper (no core free, the key off) and the game runs as without it.
//
// Batch 10, 5452: where the game has no fans the entry is the guest address itself (Follower::addresses): the game's thread saves the shift, and
// the helper makes the line of it where it reads the ring.
//
// The trail: 2^17 words in a ring, a word an entry: the guest line (address / 64) and above its 26 bits a class. 0: that line
// alone. Else (port 787) the entry is an object the game just took the address of, the class says which of the game's fans it has, and the
// helper asks for the fan's lines of that object: one entry for what the loads of a loop's body will read in it, and no prefetch on the game's own
// core, where each takes one of five buffers. Its end is the thread's own write position (PPCContext::trail), which the helper reads once a look. (A first form kept
// some thousand entries in front of the writer empty instead. A helper that lost its core for a millisecond then wiped entries it had
// yet to read, and stood there until the writer had come round: tools/tests/trail_test.cpp, part 5.) A writer that is a whole ring ahead
// only spoils a guess.
#pragma once

#include <atomic>
#include <cstdint>

#include <rex/runahead.h>  // Share

struct PPCContext;

namespace rex::trail {
// Port 1852: work of somebody else's that has to be done on another core at its time (cpu/reset_guard.h), once a look of the helper's: a few microseconds a call.
// It gets the system's ticks and returns the ticks until it wants to be called again (0: at once; ~0: whenever the helper looks next). It is in the
// helper's CPU time and under its limit (memory_trail_max_pct): above it, and while the helpers stand still (memory_helpers_busy_pct), it is not
// called. Where there is no helper it never is. To be set once, before the game runs.
using BesideWork = uint64_t (*)(uint64_t now) noexcept;
void Beside(BesideWork work);

constexpr uint32_t kBits = 17, kSize = 1u << kBits, kMask = kSize - 1;
constexpr uint32_t kKeep = kSize - 8192;         // how far back a place is still what was written there, if the helper is not far behind
constexpr uint32_t kLine = 0x3FFFFFF;            // the line's bits
constexpr uint32_t kFoundBits = 13, kRecentBits = 13;
constexpr uint32_t kTunedMhz = 1020;             // the clock at which Follower::ahead was found (AheadAt)
constexpr uint32_t kTrial = 63u << 26;           // the class of a load on trial (port 1850, a `trail 1` rule): no fan's, they end at 60
constexpr uint32_t kTrialByte = 63;              // the same in a ring of addresses: the line's last byte (a load that is really there is hardly ever)

// A fan: the lines of an object that the game reads, counted from the line its first byte lies in. Objects start at any multiple of 16
// as a rule, so each fan has four rows, by the object's place in its line; an entry's class is 1 + 4 * fan + place.
struct Fan {
  static constexpr uint32_t kLines = 15, kMost = 15;
  uint8_t count = 0;
  int8_t line[kLines]{};
};
// An object's entry: a game thread writes it (REX_PF_FAN), in as many instructions.
constexpr uint32_t FanEntry(uint32_t object, uint32_t fan) { return object >> 6 | (1 + 4 * fan + (object >> 4 & 3)) << 26; }
// The four rows of a fan with these offsets in bytes. False: too many lines, or too far away.
constexpr bool FanRows(const int* offsets, uint32_t n, Fan rows[4]) {
  for (int place = 0; place < 4; ++place) {
    Fan& f = rows[place] = {};
    for (uint32_t k = 0; k < n; ++k) {
      const int at = offsets[k] + 16 * place, line = at >= 0 ? at / 64 : -((63 - at) / 64);
      if (line < -128 || line > 127) return false;
      bool has = false;
      for (uint32_t i = 0; i < f.count; ++i) has |= f.line[i] == line;
      if (has) continue;
      if (f.count == Fan::kLines) return false;
      f.line[f.count++] = int8_t(line);
    }
  }
  return true;
}

// Port 1851: how many visits ahead the helper asks on a core that runs at `mhz`. What has to go by before a line is needed is time: the helper's sleep between two
// looks and the memory's answer take as long at any clock, while a game's thread makes twice the visits in it on a core twice as fast. So `ahead` holds for
// kTunedMhz, and a faster core has as many more; a slower one keeps it, and twice is the most (what is asked for too early is gone again).
constexpr uint32_t AheadAt(uint32_t ahead, uint32_t mhz) {
  const uint32_t at = mhz < kTunedMhz ? kTunedMhz : mhz > 2 * kTunedMhz ? 2 * kTunedMhz : mhz, far = (ahead * at + kTunedMhz / 2) / kTunedMhz;
  return far < 4096 ? far : ahead > 4096 ? ahead : 4096;
}

// One thread's trail as the helper reads it. Also what tools/miss_replay.cpp's model runs, and tools/tests/trail_test.cpp.
class Follower {
 public:
  // It asks for what stood near to ahead entries further on, and no further than `lines` lines before the game comes to them: the L2 the
  // game has is some 12,000 lines for all threads, an object's entry brings up to fifteen of them, and what comes too early is gone again.
  uint32_t ahead = 1500, near = 32, lines = 2000;
  struct Counts {
    uint64_t entries = 0, same = 0, found = 0, lost = 0, asked = 0;
    uint64_t late = 0;  // port 1853: entries the writer had passed before the look that would have asked for them
  } counts;

  const Fan* fans = nullptr;  // `rows` of them, four a fan
  uint32_t rows = 0;
  // Batch 10, 5452 (CMake RENUT_TRAIL_ADDRESSES): the entries are guest addresses, not lines. Not with fans: there is no room for a class in one.
  // What it asks for and what it counts are the same as with the lines written, entry for entry (tools/tests/trail_test.cpp, part 17).
  bool addresses = false;
  bool trial = true;  // port 1850: false: what the loads on trial wrote is not asked for (an in-run A/B's off half)
  // Port 1901 (host code round, 2026-12-28; memory_trail_once): the asks go to another place in the last round only once the thread has been there for thirty-two entries, and
  // a piece they went over a moment ago is not gone over again. An object that stands in two lists sends the follower to the other list for some entries and back:
  // each time it asked for the 1,500 entries there, and then for its own once more (Elsewhere). Recorded trails of its levels played again, a look every 60 entries
  // (the hub): 57 to 100 asks a hundred entries before, 44 to 63 now, and as many of the lines the thread came to were asked for (94 to 99 of a hundred).
  bool once = false;
  uint32_t step = 0;  // port 1847 (memory_trail_step): Look goes on this many entries at a time (0: Step's two halves, as before)

  // first: the number of the first entry (the tests start just before the count wraps).
  void Start(const uint32_t* ring, uint32_t first = kSize) { ring_ = ring, n_ = seen_ = first; }

  // The writer is at `end` (its place in the ring). Up to `most` new entries, then what they tell to ask for, up to `asks` lines:
  // ask(line). How many entries it took; `left`: whether there is more to take or to ask for.
  template <class Ask>
  uint32_t Step(uint32_t end, uint32_t most, uint32_t asks, Ask&& ask, bool* left = nullptr) {
    bool more;
    const uint32_t took = Follow(end, most, &more);
    more |= AskAhead(asks, ask);
    if (left) *left = more;
    return took;
  }

  // Port 1481 (host code round, 2026-12-27): Step's two halves by themselves, so that the helper's sides with and without the asks share the first.
  // The first: up to `most` new entries, and where they stand in the last round.
  // As before that port, but the entries that come as the last time are compared two at a time over the pieces of the ring that do not wrap, and
  // their place is written behind the comparison (every eighth, in the same order; the comparison reads no table).
  uint32_t Follow(uint32_t end, uint32_t most, bool* left) {
    return addresses ? FollowAs<true>(end, most, left) : FollowAs<false>(end, most, left);
  }
  template <bool kAddresses>
  uint32_t FollowAs(uint32_t end, uint32_t most, bool* left) {
    const uint32_t* const ring = ring_;
    uint32_t n = n_;
    const uint32_t there = (end - n) & kMask, took = there < most ? there : most, stop = n + took;
    *left = took < there;
    if (on_ && n - r_ >= kKeep) on_ = false;
    // Port 1853: what the writer has done since the look before, against how far the asks had come. (Once a look: further calls find nothing fresh.)
    if (const uint32_t fresh = n + there - seen_) {
      seen_ = n + there;
      if (const int32_t passed = int32_t(r_ + there - asked_); on_ && passed > 0) counts.late += Lesser(uint32_t(passed), fresh);
    }
    // Port 1903: both pieces of the ring are in the L2 (or in the writer's core), and two samples in five of this loop stood at their loads: the first lines are
    // asked for here, the others four lines ahead (Same). Of the new entries no further than the last one: the writer is in the lines behind it.
    if (took)
      for (uint32_t k = 0; k < 64; k += 16) Soon(ring + ((n + Lesser(k, took - 1)) & kMask)), Soon(ring + ((r_ + k) & kMask));
    while (n != stop) {
      if (on_) {  // (r_ is behind n here: Place finds an entry at least 64 back, and steps on to n at the most, which then goes on itself)
        const uint32_t same = Same<kAddresses>(ring, n, r_, stop - n);
        for (uint32_t m = (n + 7) & ~7u; int32_t(n + same - m) > 0; m += 8) Found(Line<kAddresses>(ring[m & kMask]), m);
        counts.same += same;
        r_ += same, n += same;
        if (n == stop) break;
      }
      n = Place<kAddresses>(n, stop);
    }
    n_ = n, took_ = took;
    counts.entries += took;
    return took;
  }

  // The second: asks for up to `asks` lines of what came next there. Whether there is more to ask for.
  template <class Ask>
  bool AskAhead(uint32_t asks, const Ask& ask) {
    if (!on_) return false;
    const uint32_t n = n_, r = r_;
    uint32_t to = r + ahead, at = asked_;
    if (int32_t(to - n) > 0) to = n;
    if (int32_t(at - (r + near)) < 0 || int32_t(at - r) > int32_t(4 * ahead)) {
      at = r + near;
      if (once && !Elsewhere(n, at)) return false;
    }
    if (rows) return AskFans(at, to, asks, ask);
    return addresses ? AskThe<true>(at, to, asks, ask) : AskThe<false>(at, to, asks, ask);
  }

  // Port 1846: the helper has not looked for a while. It goes on from where the writer is: what stands before that is in the ring, and the places of
  // its entries are learnt as they come again.
  void Skip(uint32_t end) { n_ += (end - n_) & kMask, seen_ = n_, on_ = false; }

  // Port 1900 (host code round, 2026-12-28): its thread was not followed for a while (Limit, step 1 and 2) and wrote on as ever, so what it did meanwhile
  // stands in the ring. The places of its last round are taken from there, every eighth entry's as Follow writes them down: the thread's place is found
  // within a few dozen entries, not after a round of asking for nothing. Some 15,000 entries, half a million cycles.
  void Learn(uint32_t end) {
    Skip(end);
    addresses ? LearnAs<true>() : LearnAs<false>();
  }

  // Port 1847 (memory round 3, 2026-12-27): Follow and AskAhead in turns, `step` entries at a time. A core has six lines on their way at the most, and its
  // next load that finds nothing in the L1 waits for one of them to come: the helper's asks came sixty and more at once, so that it stood at every load
  // behind them (console, C93, C96, C97: 60 % of its samples in one loop, at its loads and PRFMs alike, while the following of the
  // entries, a third of its time, had none under way). In turns the lines come while it follows. The same entries ask, but
  // for jumps inside one look: between two of them the lines of a place are asked for that Step would have passed over.
  template <class Ask>
  uint32_t Look(uint32_t end, uint32_t most, uint32_t asks, const Ask& ask, bool* left) {
    uint32_t took = 0;
    for (bool more = true;;) {
      if (more) took += Follow(end, Lesser(step, most - took), &more);
      if (more && took < most && n_ - jumped_ < 4 * step) continue;  // (a new place: not before it has held for a while)
      const uint32_t some = more && took < most ? Lesser(step, asks) : asks;  // (nothing left to follow meanwhile: all of them)
      const uint64_t before = counts.asked;
      const bool open = AskAhead(some, ask);
      asks -= uint32_t(counts.asked - before);
      if (more && took < most) continue;
      *left = more | open;
      return took;
    }
  }

  uint32_t Asked() const { return asked_; }  // the entry its asks have come to
  // Port 1513 (memory round 3, 2026-12-27): the ring's own lines the next looks will read, given to fetch(word) in time: up to `before` entries in
  // front of the asks, each line once. The last round is half a megabyte that nobody else reads, so its words came from the memory: on the
  // console (C56_HC15) a sixth of the helper's samples stood at the first load of AskLines.
  template <class Fetch>
  void RingAhead(uint32_t before, const Fetch& fetch) {
    if (!on_) return;
    const uint32_t to = asked_ + before | 15;
    uint32_t at = rung_;
    if (to - at > before + 16) at = asked_ | 15;  // (another place: from where the asks are)
    for (; int32_t(to - at) > 0; at += 16) fetch(&ring_[at + 16 & kMask]);
    rung_ = at;
  }

 private:
  // A line is asked for again after 7,000 to 8,000 entries: until then the L2 has it as a rule (the model: 36 % fewer requests than with
  // 500 to 1,000, and the same gain).
  static constexpr uint32_t kAgeBits = 10, kRecentAges = 8, kEarly = 12;
  const uint32_t* ring_ = nullptr;
  uint32_t n_ = kSize, r_ = 0, asked_ = 0;  // entries read; the place in the last round; how far it has asked (counted on for ever)
  static constexpr uint32_t kPlaces = 8192;
  uint32_t sum_ = 0;                        // the lines asked for
  uint32_t seen_ = kSize;                   // where the writer was at the last look (port 1853)
  uint32_t rung_ = 15;                      // the last entry of the ring's last line that was fetched (port 1513)
  bool on_ = false;
  uint32_t jumped_ = 0;                     // the entry at which its place in the last round was another one than the entry before said (port 1847)
  // Both tables hold a few bits of the hash in place of the word itself (port 791): recent_ is 16 KB then, half the L1 it has to share, and an
  // entry nobody wrote before is known by found_ alone, without a look into the ring, half a megabyte that is seldom in a cache.
  uint32_t found_[1u << kFoundBits]{};      // by the entry: one of its places in the ring (kBits) and 15 more bits of its hash
  uint16_t recent_[1u << kRecentBits]{};    // lines asked for: ten more bits of the hash, and when (Recent). One line in a thousand
                                            // is taken for another that was asked for, and the game fetches it itself
  uint32_t upto_[kPlaces]{};                // (fans) how many lines were asked for before each entry was looked at

  // Port 1901. The pieces of the last round the asks have gone over lately: [from, to), left when n_ was `when`. No longer than kLately (the places count on for
  // ever: a longer one would reach round the ring), so all of it was asked for some 5,000 entries ago at the most, and recent_ would pass over it.
  static constexpr uint32_t kHold = 32, kMuch = 512, kLately = 2048, kPieces = 4;
  struct Piece {
    uint32_t from = 0, to = 0, when = 0;
  };
  Piece pieces_[kPieces]{};
  uint32_t began_ = 0, left_ = 0, took_ = 0;  // where the asks' piece now begins; how many were left; the entries of the last look
  // The asks have to go to `at`, away from where they were (in recorded trails of Beautiful Katamari's levels every 900 entries: two in three were back within
  // some dozen). false: the thread has only just come there; the next look will tell. After a look at very many entries that would be too late: nothing
  // is held then (512: a look 200 us behind the last one in the busiest scenes).
  [[gnu::noinline]] bool Elsewhere(uint32_t n, uint32_t& at) {
    if (n - jumped_ < kHold && took_ < kMuch) return false;
    pieces_[left_++ % kPieces] = {asked_ - Lesser(asked_ - began_, kLately), asked_, n};
    began_ = at;
    for (uint32_t k = 0; k < 2 * kPieces; ++k) {  // (twice: one may lead into another)
      __asm__("" : "+r"(k));  // (once every 900 entries: not eight copies of it)
      const Piece& p = pieces_[k % kPieces];
      if (n - p.when < kLately && at - p.from < p.to - p.from) at = p.to;
    }
    return true;
  }

  static constexpr uint32_t kHash = 0x9E3779B1u;
  static uint32_t Lesser(uint32_t a, uint32_t b) { return a < b ? a : b; }
  static void Soon(const uint32_t* word) { __builtin_prefetch(word, 0, 3); }
  // The entry of a word of the ring.
  template <bool kAddresses>
  static uint32_t Line(uint32_t word) { return kAddresses ? word >> 6 : word; }
  template <bool kAddresses>
  [[gnu::noinline]] void LearnAs() {
    const uint32_t* const ring = ring_;
    for (uint32_t m = (n_ - kKeep + 7) & ~7u; int32_t(n_ - m) > 0; m += 8) {
      if (!(m & 8)) __builtin_prefetch(ring + ((m + 192) & kMask), 0, 3);  // (once a line, twelve of them ahead)
      Found(Line<kAddresses>(ring[m & kMask]), m);
    }
  }
  void Found(uint32_t e, uint32_t n) { FoundAt(e * kHash, n); }
  void FoundAt(uint32_t h, uint32_t n) { found_[h >> (32 - kFoundBits)] = (h << kFoundBits & ~kMask) | (n & kMask); }
  // Was the line asked for a moment ago? If not, it is now. `now`: n_ without its low kAgeBits bits.
  // Port 1481: a word is the ten bits of the hash below its place, and above them the time (n_ / 1,024) plus the place's own low six bits, which is
  // one addition. The place's bits are the same in every word of a place, so the difference of two is that of their times, and zero in
  // its low ten bits where the hashes are the same: one subtraction and one test for "the same line, less than kRecentAges ago".
  static_assert(kRecentBits + 10 + 9 == 32 && kAgeBits == 10 && kRecentAges == 8);
  static bool Recent(uint16_t* recent, uint32_t line, uint32_t now) {
    const uint32_t h = line * kHash, word = now + (h >> 9);
    uint16_t& q = recent[h >> (32 - kRecentBits)];
    if (!((word - q) & 0xE3FFu)) return true;
    q = uint16_t(word);
    return false;
  }

  // How many of the `most` entries from n are those from r.
  // Addresses: two in one line are the same entry. Nearly always they are the same address, so that is asked first, as with the lines.
  template <bool kAddresses>
  static uint32_t Same(const uint32_t* ring, uint32_t n, uint32_t r, uint32_t most) {
    uint32_t same = 0;
    while (same < most) {  // a piece: up to where one of the two wraps
      const uint32_t i = (n + same) & kMask, j = (r + same) & kMask;
      const uint32_t* a = ring + i;
      const uint32_t* b = ring + j;
      const uint32_t piece = Lesser(most - same, kSize - (i > j ? i : j));
      for (uint32_t left = piece & ~1u; left;) {
        const uint32_t some = Lesser(left, 16);
        Soon(a + Lesser(64, left - 1)), Soon(b + 64);  // (port 1903)
        left -= some;
        for (const uint32_t* const pairs = a + some; a != pairs;) {
          uint64_t x, y;
          __builtin_memcpy(&x, a, 8);
          __builtin_memcpy(&y, b, 8);
          if (x != y && (!kAddresses || (x ^ y) & 0xFFFFFFC0FFFFFFC0u))
            return same + uint32_t(a - (ring + i)) + (Line<kAddresses>(uint32_t(x)) == Line<kAddresses>(uint32_t(y)));  // (little-endian: the first entry is the low half)
          a += 2, b += 2;
          __asm__("" : "+r"(a), "+r"(b));  // (a dozen entries as a rule: not worth a vector loop with its ends)
        }
      }
      if (piece & 1 && Line<kAddresses>(*a) != Line<kAddresses>(*b)) return same + piece - 1;
      same += piece;
    }
    return same;
  }

  // No fans: an entry is one line, so `ahead` counts the lines too. On the console 40 % of the helper's time was one load here, the line's
  // place in recent_, which is as large as the L1 and read all over: it is fetched some entries early (port 790; the requests are the same).
  // (a function of its own: a leaf with registers for all it needs)
  template <bool kAddresses, class Ask>
  [[gnu::noinline]] bool AskLines(uint32_t at, uint32_t to, uint32_t asks, Ask ask) {
    const uint32_t now = n_ & ~((1u << kAgeBits) - 1), all = asks;
    uint16_t* recent = recent_;
    __asm__("" : "+r"(recent));  // (in a register: it is far from the object's start)
    const uint32_t lead = trial ? 1u << 26 : 0, last = lead + kLine;  // (port 1850: one more takes class 63 round to 0; 0 and 63 are lines, or 0 alone)
    const bool all_ask = trial;
    bool more = false;
    while (int32_t(to - at) > 0) {
      if (!asks) {
        more = true;
        break;
      }
      // Port 1481: a piece of the ring in which neither place wraps, and no longer than the asks last: nothing to mask or to count down in it.
      const uint32_t i = at & kMask, e = (at + kEarly) & kMask, piece = Lesser(Lesser(to - at, asks), kSize - (i > e ? i : e));
      const uint32_t *p = ring_ + i, *const stop = p + piece;
      const int64_t early = int64_t(e) - int64_t(i);
      at += piece;
      do {
        // (the place's byte, or the one behind it: the same line)
        __builtin_prefetch(reinterpret_cast<const uint8_t*>(recent) + (Line<kAddresses>(p[early]) * kHash >> (31 - kRecentBits)), 1, 3);
        const uint32_t e = *p++, line = kAddresses ? e >> 6 : e & kLine;
        if (kAddresses ? !all_ask && (e & 63) == kTrialByte : e + lead > last) continue;  // (an object's entry, and no fans to say what that is)
        if (Recent(recent, line, now)) continue;
        --asks;
        ask(line);
      } while (p != stop);
    }
    counts.asked += all - asks;
    asked_ = at;
    return more;
  }

  // Port 1847: what AskLines does, the same lines in the same order, in two passes over up to sixty-four entries: which of them ask, then the asks.
  // Whether an entry asks is as good as random (half of them do; 12 to 20 % foretold wrong by a predictor with 10 to 14 branches of history over
  // recorded trails): nothing branches on it here. The places in recent_ need no early fetch (ten entries are under way at once).
  static constexpr uint32_t kBatch = 64;
  template <bool kAddresses, class Ask>
  bool AskThe(uint32_t at, uint32_t to, uint32_t asks, const Ask& ask) {
    return step ? AskBatches<kAddresses>(at, to, asks, ask) : AskLines<kAddresses>(at, to, asks, ask);
  }
  template <bool kAddresses, class Ask>
  [[gnu::noinline]] bool AskBatches(uint32_t at, uint32_t to, uint32_t asks, Ask ask) {
    const uint32_t now = n_ & ~((1u << kAgeBits) - 1), all = asks;
    uint16_t* recent = recent_;
    __asm__("" : "+r"(recent));  // (as in AskLines)
    const uint32_t lead = trial ? 1u << 26 : 0, last = lead + kLine;
    const bool all_ask = trial;
    uint32_t lines[kBatch];
    while (int32_t(to - at) > 0 && asks) {
      const uint32_t i = at & kMask, piece = Lesser(Lesser(to - at, asks), Lesser(kBatch, kSize - i));
      const uint32_t *p = ring_ + i, *const stop = p + piece;
      at += piece;
      uint32_t* out = lines;
      do {
        const uint32_t e = *p++, line = kAddresses ? e >> 6 : e & kLine, h = line * kHash, word = now + (h >> 9);
        uint16_t& q = recent[h >> (32 - kRecentBits)];
        // (Recent; and what is no line, an object's entry with no fans to say what that is, neither asks nor is noted)
        const bool asks_now = ((word - q) & 0xE3FFu) != 0 && (kAddresses ? all_ask || (e & 63) != kTrialByte : e + lead <= last);
        uint32_t put = asks_now ? word : q;
        __asm__("" : "+r"(put));  // (no branch)
        q = uint16_t(put);
        *out = line;
        out += asks_now;
      } while (p != stop);
      __builtin_prefetch(ring_ + ((at + kEarly * 4) & kMask), 0, 3);  // (its next words, before the asks take what is free)
      asks -= uint32_t(out - lines);
      for (const uint32_t* l = lines; l != out; ++l) ask(*l);
    }
    counts.asked += all - asks;
    asked_ = at;
    return int32_t(to - at) > 0;
  }

  static constexpr Fan kAlone{1, {0}};  // class 0: the line itself
  template <class Ask>
  [[gnu::noinline]] bool AskFans(uint32_t at, uint32_t to, uint32_t asks, Ask ask) {
    const uint32_t now = n_ & ~((1u << kAgeBits) - 1);
    // the lines on their way: those asked for since the entry the thread is at now
    const bool known = int32_t(at - r_) > 0 && at - r_ < kPlaces && asked_ == at;
    const uint32_t before = sum_, arrived = known ? upto_[r_ & (kPlaces - 1)] : before;
    uint32_t sum = before;
    bool more = false;
    while (int32_t(to - at) > 0 && sum - arrived < lines) {
      if (!asks) {
        more = true;
        break;
      }
      upto_[at & (kPlaces - 1)] = sum;
      const uint32_t e = ring_[at++ & kMask];
      uint32_t c = e >> 26;
      if (c == kTrial >> 26 && trial) c = 0;
      if (c > rows) continue;

      const Fan& f = c ? fans[c - 1] : kAlone;
      for (uint32_t k = 0; k < f.count; ++k) {
        const uint32_t line = (e + uint32_t(int32_t(f.line[k]))) & kLine;
        if (Recent(recent_, line, now)) continue;
        ++sum;
        if (asks) --asks;  // (an object's lines go together)
        ask(line);
      }
    }
    counts.asked += sum - before;
    sum_ = sum;
    asked_ = at;
    return more;
  }

  // The sixteen entries from p, the low half of each line only (a shift and the narrowing in one instruction). Port 1481: compared together, as a rule it is none of them.
  // Has may say yes for a line that shares these sixteen bits; the caller looks at the entries themselves then.
  struct Sixteen {
    typedef uint32_t Four __attribute__((vector_size(16)));
    typedef uint16_t Half __attribute__((vector_size(8)));
    Half h[4];
    template <bool kAddresses>
    void Take(const uint32_t* p) {
      for (int k = 0; k < 4; ++k) {
        Four a;
        __builtin_memcpy(&a, p + 4 * k, 16);
        h[k] = __builtin_convertvector(kAddresses ? a >> 6 : a, Half);
      }
    }
    bool Has(uint32_t e) const {
      const uint16_t k = uint16_t(e);
      const Half want = {k, k, k, k};
      const Half any = (Half)(h[0] == want) | (Half)(h[1] == want) | (Half)(h[2] == want) | (Half)(h[3] == want);
      uint64_t yes;
      __builtin_memcpy(&yes, &any, 8);
      return yes != 0;
    }
  };

  // Entry n is not the next one of the last round. Port 1903: nor is the one behind it as a rule (four times in five, in recorded trails of Beautiful Katamari's levels:
  // new objects come several together), and the place stays where it was: they are gone through here, up to `stop`, the sixteen entries further on read once,
  // and the places in found_ of the two behind each fetched meanwhile. Until one has a place again, or is the next one of the last round: the entry to go on with.
  template <bool kAddresses>
  [[gnu::noinline]] uint32_t Place(uint32_t n, uint32_t stop) {
    const uint32_t* const ring = ring_;
    uint32_t* found = found_;
    __asm__("" : "+r"(found));  // (in a register: it is far from the object's start)
    const auto Slot = [&](uint32_t h) { return found + (h >> (32 - kFoundBits)); };
    const auto Hash = [&](uint32_t i) { return Line<kAddresses>(ring[i & kMask]) * kHash; };
    const bool on = on_;
    const uint32_t r = r_, first = (r + 1) & kMask, from = n;
    Sixteen next{};
    if (on && first <= kSize - 16) next.Take<kAddresses>(ring + first);
    if (stop - n > 1) Soon(Slot(Hash(n + 1)));
    for (;;) {
      const uint32_t e = Line<kAddresses>(ring[n & kMask]), h = e * kHash;
      if (stop - n > 2) Soon(Slot(Hash(n + 2)));
      if (on && (first > kSize - 16 || next.Has(e))) {  // one a little further on: what stood between is gone
        for (uint32_t d = 1; d < 16 && d < n - r; ++d) {
          __asm__("" : "+r"(d));  // (seldom here: not fifteen copies of it)
          if (Line<kAddresses>(ring[(r + d) & kMask]) != e) continue;
          r_ = r + d + 1;
          counts.lost += n - from, ++counts.same;
          if (!(n & 7)) FoundAt(h, n);
          return n + 1;
        }
      }
      const uint32_t f = *Slot(h), age = (n - f) & kMask;
      FoundAt(h, n);
      if (!((f ^ h << kFoundBits) & ~kMask) && age > 64 && age < kKeep && Line<kAddresses>(ring[f & kMask]) == e) {
        if (!on || r != n - age + 1) jumped_ = n;
        r_ = n - age + 1;
        on_ = true;
        counts.lost += n - from, ++counts.found;
        return n + 1;
      }
      ++n;  // a new object: the place stays
      if (n == stop || (on && Line<kAddresses>(ring[n & kMask]) == Line<kAddresses>(ring[r & kMask]))) {
        counts.lost += n - from;
        return n;
      }
    }
  }
};

// Port 792 (pgr3-nx's timing, 2026-12-15): the helper judges its own asks. PGR3 learnt its main thread's order 100 % and still took 2.4 %
// more CPU a frame with the asks than without; Beautiful Katamari's took 7 to 9 % less. So for some seconds every few minutes the helper asks
// in every other phase (half a second) and not in the others, and follows the same either way. For each thread it follows, a pair of phases
// gives a ratio: the thread's CPU time a visit with the asks over the same without. Where the median ratio is not lower than 1 - gain, the
// thread writes no trail until the next look (sdk/src/core/trail.cpp).
struct Judge {
  static constexpr uint32_t kMostPairs = 64;
  // The asks are on in the first half of even pairs and in the second half of odd ones: a drift over the look counts on both sides.
  static constexpr bool Asking(uint32_t phase) { return ((phase & 1) == 0) != ((phase >> 1 & 1) != 0); }
  static float Median(const float* ratios, uint32_t n) {
    float s[kMostPairs];
    n = n < kMostPairs ? n : kMostPairs;
    for (uint32_t i = 0; i < n; ++i) {  // (a few dozen: an insertion sort)
      uint32_t j = i;
      for (; j > 0 && s[j - 1] > ratios[i]; --j) s[j] = s[j - 1];
      s[j] = ratios[i];
    }
    return !n ? 1.0f : n & 1 ? s[n / 2] : 0.5f * (s[n / 2 - 1] + s[n / 2]);
  }
  // 1: keep asking, 0: stop, -1: fewer than `need` pairs, nothing to say.
  static int Keep(const float* ratios, uint32_t n, uint32_t need, double gain) {
    if (n < need || !n) return -1;
    return Median(ratios, n) <= 1.0 - gain ? 1 : 0;
  }
  // 2026-12-16 (universal, the choice of threads): what following a thread is worth, its share of a core times what the asks saved it a
  // visit at its last verdict (paid: 1 - the median ratio; below 0: never judged, taken as `prior`), relative to `prior` and kept within
  // 0.1-4 of it; a followed thread counts a third more (it has to be beaten by a third). Beautiful Katamari: the job pool's threads, about
  // as busy as the main thread, took 1 % less CPU a visit with the asks, the main thread 6.5-7 %; by share alone the pool pushed the main
  // thread out of a judge's whole look in two runs of four.
  static double Worth(double share, float paid, bool followed, double prior) {
    double f = 1.0;
    if (paid >= 0.0f && prior > 0.0) {
      f = double(paid) / prior;
      f = f < 0.1 ? 0.1 : f > 4.0 ? 4.0 : f;
    }
    return share * f * (followed ? 1.33 : 1.0);
  }
  // Port 1900 (host code round, 2026-12-28): which of the followed threads the asks are worth most to: it alone is asked for above the limit (Limit, step 1), so it
  // must not change with every choice. By their shares of a core it did: in levels Beautiful Katamari's main thread and the one that draws use 4.8 and
  // 4.3 ms a frame. By Worth where all have a verdict; above the limit the judge can time nobody (0 pairs of 12 in every level), and then by the visits, which count
  // whether the thread is followed or not: 2.6 M a second and 1.0 M; the asks saved the first 6.5 % of its CPU, the other 0.5 % at the most. The one that is
  // the first has to be beaten by a third. -1: there is none.
  struct Asker {
    double worth = 0, visits = 0;
    bool judged = false, first = false;
  };
  static int First(const Asker* askers, int count) {
    bool judged = true;
    for (int k = 0; k < count; ++k) judged &= askers[k].judged;
    int best = -1;
    double most = 0;
    for (int k = 0; k < count; ++k) {
      const double is = (judged ? askers[k].worth : askers[k].visits) * (askers[k].first ? 1.33 : 1.0);
      if (best < 0 || is > most) best = k, most = is;
    }
    return best;
  }
};

// Port 1514 (memory round 3, 2026-12-27): the helper's own limit (the user's: a tenth of a core). On the console it took 5.5 % of a core on the mean
// in Beautiful Katamari's demos, above 11.7 % in a tenth of the reports and 13.9 % at most (C48_PNd). A part of a second above the limit over the
// last second takes it one step back, a part below it one step on: 0, it asks for all it follows; 1, only for the thread its asks are worth most to;
// 2, for none. It followed all of them all the same, so nothing had to be learnt again.
// Port 1900 (host code round, 2026-12-28): but in Beautiful Katamari's levels at 1020 MHz the following alone took the 9 % (C143_LVD, C144_LVR: above the limit
// for 27 of 30 s, 80 to 94 % of the main thread's 2.5 M visits a second had gone by before they were asked for, and 99 to 100 % of the second thread's).
// So a thread it does not ask for is not followed either (Follower::Learn when it is asked for again), and the others come back behind the first only
// after a whole second below the limit (`patient`): where the first alone is more than the limit, all the time there is goes to it.
struct Limit {
  runahead::Share share;
  uint32_t step = 0, calm = 0;  // calm: parts below the limit in step 1, one behind the other
  void Begin(uint64_t now, uint64_t cpu) { share.Begin(now, cpu), step = 0, calm = 0; }
  // A part of a second (Share::kParts of them) ends. pct 0: no limit.
  uint32_t Part(uint64_t now, uint64_t cpu, uint32_t pct, bool patient = false) {
    if (share.Over(now, cpu, pct)) return calm = 0, step = step < 2 ? step + 1 : 2;
    if (step == 2) return calm = 0, step = 1;
    if (step == 1 && patient && ++calm < runahead::Share::kParts) return step;
    return step = 0;
  }
  bool Asks(bool first) const { return step == 0 || (step == 1 && first); }
  // Port 1852's work beside: not in the second behind each step back, only until the share is down again (two parts at the most, as before port 1900).
  bool Beside() const { return step == 0 || calm; }
};

// The runtime's side (sdk/src/core/trail.cpp). A game thread starts (its context, its name) and ends; the first that memory_trail_threads
// names starts the helper. Nothing on a PC.
void ThreadStarts(PPCContext* ctx, const char* name, const uint8_t* base);
void ThreadEnds(PPCContext* ctx);
// The game's generated code has `trail` loads (its rules: app/src/cpu/banjo_hot_guest.cpp says so before any thread starts). Without
// this no helper is made. fans: the rows of its `fan` rules (they stay where they are). addresses: it writes addresses, not lines (batch 10, 5452;
// never with fans).
void GameWrites(const Fan* fans = nullptr, uint32_t rows = 0, bool addresses = false);

}  // namespace rex::trail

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

struct PPCContext;

namespace rex::trail {

constexpr uint32_t kBits = 17, kSize = 1u << kBits, kMask = kSize - 1;
constexpr uint32_t kKeep = kSize - 8192;         // how far back a place is still what was written there, if the helper is not far behind
constexpr uint32_t kLine = 0x3FFFFFF;            // the line's bits
constexpr uint32_t kFoundBits = 13, kRecentBits = 13;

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

// One thread's trail as the helper reads it. Also what tools/miss_replay.cpp's model runs, and tools/tests/trail_test.cpp.
class Follower {
 public:
  // It asks for what stood near to ahead entries further on, and no further than `lines` lines before the game comes to them: the L2 the
  // game has is some 12,000 lines for all threads, an object's entry brings up to fifteen of them, and what comes too early is gone again.
  uint32_t ahead = 1500, near = 32, lines = 2000;
  struct Counts {
    uint64_t entries = 0, same = 0, found = 0, lost = 0, asked = 0;
  } counts;

  const Fan* fans = nullptr;  // `rows` of them, four a fan
  uint32_t rows = 0;

  // first: the number of the first entry (the tests start just before the count wraps).
  void Start(const uint32_t* ring, uint32_t first = kSize) { ring_ = ring, n_ = first; }

  // The writer is at `end` (its place in the ring). Up to `most` new entries, then what they tell to ask for, up to `asks` lines:
  // ask(line). How many entries it took; `left`: whether there is more to take or to ask for.
  template <class Ask>
  uint32_t Step(uint32_t end, uint32_t most, uint32_t asks, Ask&& ask, bool* left = nullptr) {
    const uint32_t* const ring = ring_;
    uint32_t n = n_;
    const uint32_t there = (end - n) & kMask, took = there < most ? there : most;
    if (on_ && n - r_ >= kKeep) on_ = false;
    for (uint32_t k = 0; k < took;) {
      // The usual case, kept short: one entry after the other as the last time.
      if (on_) {
        uint32_t r = r_;
        const uint32_t from = k;
        while (k < took) {
          const uint32_t e = ring[n & kMask];
          if (r == n || ring[r & kMask] != e) break;
          if (!(n & 7)) Found(e, n);
          ++r, ++n, ++k;
        }
        counts.same += k - from;
        r_ = r;
        if (k == took) break;
      }
      Place(ring[n & kMask], n);
      ++n, ++k;
    }
    n_ = n;
    counts.entries += took;
    bool more = took < there;
    if (on_) {
      uint32_t to = r_ + ahead, at = asked_;
      if (int32_t(to - n) > 0) to = n;
      if (int32_t(at - (r_ + near)) < 0 || int32_t(at - r_) > int32_t(4 * ahead)) at = r_ + near;
      const uint32_t age = n >> kAgeBits & 63;
      if (!rows) {
        // No fans: an entry is one line, so `ahead` counts the lines too. On the console 40 % of the helper's time was one load here, the line's
        // place in recent_, which is as large as the L1 and read all over: it is fetched some entries early (port 790; the requests are the same).
        for (; int32_t(to - at) > 0; ++at) {
          if (!asks) {
            more = true;
            break;
          }
          __builtin_prefetch(&recent_[Hash(ring[(at + kEarly) & kMask], kRecentBits)], 1, 3);
          const uint32_t line = ring[at & kMask];
          if (line > kLine) continue;  // (an object's entry, and no fans to say what that is)
          if (Recent(line, age)) continue;
          ++counts.asked;
          --asks;
          ask(line);
        }
        asked_ = at;
        if (left) *left = more;
        return took;
      }
      // the lines on their way: those asked for since the entry the thread is at now
      const bool known = int32_t(at - r_) > 0 && at - r_ < kPlaces && asked_ == at;
      const uint32_t arrived = known ? upto_[r_ & (kPlaces - 1)] : sum_;
      while (int32_t(to - at) > 0 && sum_ - arrived < lines) {
        if (!asks) {
          more = true;
          break;
        }
        upto_[at & (kPlaces - 1)] = sum_;
        const uint32_t e = ring[at++ & kMask], c = e >> 26;
        const auto want = [&](uint32_t line) {
          if (Recent(line, age)) return;
          ++counts.asked;
          ++sum_;
          if (asks) --asks;  // (an object's lines go together)
          ask(line);
        };
        if (!c) {
          want(e & kLine);
        } else if (c <= rows) {
          const Fan& f = fans[c - 1];
          for (uint32_t k = 0; k < f.count; ++k) want((e + uint32_t(int32_t(f.line[k]))) & kLine);
        }
      }
      asked_ = at;
    }
    if (left) *left = more;
    return took;
  }

 private:
  // A line is asked for again after 7,000 to 8,000 entries: until then the L2 has it as a rule (the model: 36 % fewer requests than with
  // 500 to 1,000, and the same gain).
  static constexpr uint32_t kAgeBits = 10, kRecentAges = 8, kEarly = 12;
  const uint32_t* ring_ = nullptr;
  uint32_t n_ = kSize, r_ = 0, asked_ = 0;  // entries read; the place in the last round; how far it has asked (counted on for ever)
  static constexpr uint32_t kPlaces = 8192;
  uint32_t sum_ = 0, upto_[kPlaces]{};      // the lines asked for, and how many that were before each entry was looked at
  bool on_ = false;
  // Both tables hold a few bits of the hash in place of the word itself (port 791): recent_ is 16 KB then, half the L1 it has to share, and an
  // entry nobody wrote before is known by found_ alone, without a look into the ring, half a megabyte that is seldom in a cache.
  uint32_t found_[1u << kFoundBits]{};      // by the entry: one of its places in the ring (kBits) and 15 more bits of its hash
  uint16_t recent_[1u << kRecentBits]{};    // lines asked for: ten more bits of the hash, and when (n_ / 1,024, six bits). One line in a thousand
                                            // is taken for another that was asked for, and the game fetches it itself

  static uint32_t Hash(uint32_t e, uint32_t bits) { return (e * 0x9E3779B1u) >> (32 - bits); }
  static uint32_t Tag(uint32_t e) { return (e * 0x9E3779B1u) << kFoundBits & ~kMask; }
  void Found(uint32_t e, uint32_t n) { found_[Hash(e, kFoundBits)] = Tag(e) | (n & kMask); }
  // Was the line asked for a moment ago? If not, it is now.
  bool Recent(uint32_t line, uint32_t age) {
    const uint32_t h = line * 0x9E3779B1u, tag = h >> (32 - kRecentBits - 10) & 0x3FF;
    uint16_t& q = recent_[h >> (32 - kRecentBits)];
    if ((q & 0x3FFu) == tag && ((age - (q >> 10)) & 63) < kRecentAges) return true;
    q = uint16_t(tag | age << 10);
    return false;
  }

  // Entry n is not the next one of the last round.
  [[gnu::noinline]] void Place(uint32_t e, uint32_t n) {
    bool same = false;
    if (on_) {  // one a little further on: what stood between is gone
      for (uint32_t d = 1; d < 16 && r_ + d - n > kSize; ++d) {
        if (ring_[(r_ + d) & kMask] == e) {
          r_ += d + 1;
          same = true;
          break;
        }
      }
    }
    if (same) {
      ++counts.same;
    } else if (const uint32_t f = found_[Hash(e, kFoundBits)], age = (n - f) & kMask; (f & ~kMask) == Tag(e) && age > 64 && age < kKeep && ring_[f & kMask] == e) {
      r_ = n - age + 1;
      on_ = true;
      ++counts.found;
    } else {
      ++counts.lost;  // a new object: the place stays
    }
    if (!same || !(n & 7)) Found(e, n);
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
};

// The runtime's side (sdk/src/core/trail.cpp). A game thread starts (its context, its name) and ends; the first that memory_trail_threads
// names starts the helper. Nothing on a PC.
void ThreadStarts(PPCContext* ctx, const char* name, const uint8_t* base);
void ThreadEnds(PPCContext* ctx);
// The game's generated code has `trail` loads (its rules: app/src/cpu/banjo_hot_guest.cpp says so before any thread starts). Without
// this no helper is made. fans: the rows of its `fan` rules (they stay where they are).
void GameWrites(const Fan* fans = nullptr, uint32_t rows = 0);

}  // namespace rex::trail

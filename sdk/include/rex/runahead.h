// renut-ultimate (2026-12-17, the redesign table's T14): a game thread's loops fetched ahead of it
// by a helper on another core, from where the loop is NOW (the trail, rex/trail.h, replays where it was last frame).
//
// At a `run` rule's load (tools/prefetch_ahead.py: `<address> run <step> <count> <skip> <mode> <offset> ...`) the game's thread
// posts one 64-bit word into its run ring: the load's guest address and the rule's number + 1 (REX_PF_RUN; the trail visit's four
// instructions, no test: a thread nobody follows posts into a shared idle ring). The ring is 256 words, written in order like the
// trail, so the helper reads lines the game has moved past and no line bounces between the cores at every post. A helper thread at
// the lowest priority on the cores memory_runahead_cores names (core 3 by default, the one the game's threads leave mostly idle)
// reads the new words, and for each asks for what the loop will read `skip` to `skip + count` entries further on: entry k is `step`
// bytes after entry k - 1; mode 0 (stride): the lines at the offsets from each entry's address; mode 1 (array of pointers): the entry
// is a guest pointer, read through the same fault-safe look the prefetch rules use (sdk/src/core/exception_handler_switch.cpp's
// rex_spec_load table: a fault gives 0), and the lines at the offsets from where it points. The helper only asks (PRFM into the L2,
// which the cores share): it can never change the game.
//
// Off unless asked for: CMake RENUT_RUNAHEAD (OFF; without it REX_PF_RUN is nothing), and the cvar memory_runahead (false).
#pragma once

#include <atomic>
#include <cstdint>

struct PPCContext;

namespace rex::runahead {

// One `run` rule, as tools/prefetch_ahead.py writes it into the generated pch (REX_PF_RUNS) and the app hands it over (Rules).
struct Rule {
  static constexpr uint32_t kOffsets = 12, kMost = 64;
  int32_t step = 0;     // bytes from one entry to the next
  uint16_t count = 0;   // how many entries ahead to ask for
  uint16_t skip = 0;    // the first entry asked for (from the one the game is at)
  uint8_t mode = 0;     // 0: stride, 1: array of guest pointers
  uint8_t offsets = 0;  // how many of `off`
  int16_t off[kOffsets]{};
};

// A thread's run ring: kRing 64-bit words on 2 * kRing * 8 bytes, so the post's wrap is one bit cleared (as the trail's).
constexpr uint32_t kRing = 256, kRingBytes = kRing * 8, kWrapBit = 11;  // (2 KB of ring, the pointer's bit 11 cleared after it)
static_assert(kRingBytes == 1u << kWrapBit);

// The app's rules (from REX_PF_RUNS); without a call no helper is made.
void Rules(const Rule* rules, uint32_t n);
// A guest thread's start and end (sdk/src/system/xthread.cpp, beside rex::trail's): its own box while the helper follows it.
void ThreadStarts(PPCContext* ctx, const char* name);
void ThreadEnds(PPCContext* ctx);

// The entries a rule asks for from a posted address, as the helper computes them (also what tools/tests/runahead_test.cpp checks).
// `peek` reads a guest word (big-endian, as the game wrote it) and returns 0 where nothing is; `ask` gets each guest address.
// lo / hi: where a peeked element may point for it to be followed (memory_runahead_from / _to; the first form: 0xA0000000 to 0xFFD00000).
template <class Peek, class Ask>
inline uint32_t Expand(const Rule& r, uint32_t ea, Peek&& peek, Ask&& ask, uint32_t lo = 0xA0000000u, uint32_t hi = 0xFFD00000u) {
  uint32_t asked = 0;
  uint32_t last_line = 0xFFFFFFFFu;
  for (uint32_t k = r.skip; k < uint32_t(r.skip) + r.count; ++k) {
    const uint32_t at = ea + uint32_t(int64_t(r.step) * int64_t(k));
    uint32_t from = at;
    if (r.mode == 1) {
      if (at & 3) break;
      from = peek(at);
      // only where a guest object can lie (the views 0xA0000000 to 0xFFCFFFFF, aligned), as the prefetch rules' look-ahead
      if (from < lo || from >= hi || (from & 3)) continue;
    }
    for (uint32_t o = 0; o < r.offsets && o < Rule::kOffsets; ++o) {
      const uint32_t a = from + uint32_t(int32_t(r.off[o]));
      if ((a >> 6) == last_line) continue;  // (neighbouring offsets in one line: one ask)
      last_line = a >> 6;
      ask(a);
      ++asked;
    }
  }
  return asked;
}

// Port 1482 (host code round, 2026-12-27): a rule as the helper uses it: what the keys change in it, and what every post would work out again,
// done once. Expand above is the plain form of the same, and what tools/tests/runahead_test.py holds this one against.
struct Ready {
  int32_t step = 0;
  uint32_t stride = 0;       // step without its sign
  uint32_t span = 0;         // how far the loop may have moved (forwards, as an unsigned number) for some entries to be asked for already
  uint32_t inverse = 0;      // port 1848: 2^32 / stride + 1; 0: a step of one byte (or none)
  uint32_t count = 0, skip = 0;
  uint8_t mode = 0, offsets = 0;
  bool strides = false, dropped = false;  // the helper's own (RuleWork): what a post reads of its rule is one line
  int16_t off[Rule::kOffsets]{};
};
static_assert(sizeof(Ready) <= 64);
constexpr Ready Prepare(const Rule& rule, int skip_add, int count_cap, bool plain) {
  Ready r;
  const int skip = int(rule.skip) + skip_add;
  r.step = rule.step;
  r.stride = rule.step < 0 ? 0u - uint32_t(rule.step) : uint32_t(rule.step);
  r.count = count_cap && rule.count > count_cap ? uint32_t(count_cap) : rule.count;
  r.skip = uint32_t(skip < 0 ? 0 : skip > 64 ? 64 : skip);
  r.mode = plain ? 0 : rule.mode;
  r.offsets = rule.offsets < Rule::kOffsets ? rule.offsets : Rule::kOffsets;
  for (uint32_t o = 0; o < Rule::kOffsets; ++o) r.off[o] = rule.off[o];
  // (a way back counts as 2^31 bytes or more: never within the span)
  const uint64_t most = (uint64_t(1) << 31) + (rule.step < 0);
  const uint64_t span = uint64_t(r.count) * r.stride;
  r.span = uint32_t(span < most ? span : most);
  if (r.stride > 1) r.inverse = uint32_t((uint64_t(1) << 32) / r.stride) + 1;
  return r;
}
// The loop was at `last_ea` at its last post and is at `ea` now, m entries further on: its first count - m entries were asked for then. How many (0: all are new).
inline uint32_t AskedBefore(const Ready& r, uint32_t ea, uint32_t last_ea) {
  const uint32_t moved = r.step < 0 ? last_ea - ea : ea - last_ea;
  if (moved >= r.span) return 0;
  // Port 1848: moved / stride by a multiplication (the division was a twelfth of the helper's time). With e = inverse * stride - 2^32, from 1 to stride:
  // m whole steps give m + m * e / 2^32, and m * e <= moved < 2^32, so m. What is no whole number of steps may come out one too high, and is none then either.
  const uint32_t m = r.inverse ? uint32_t(uint64_t(moved) * r.inverse >> 32) : moved;
  return m * r.stride == moved ? r.count - m : 0;
}

// Port 1510 (memory round 3, 2026-12-27): each rule's own last post. Two rules in one loop post in turn, and the thread's last post alone
// (Last, memory_runahead_by_rule 0) never saw the same rule twice running: every post then asked for all of its entries again. What was
// asked for more than `fresh` looks ago may have left the L2 again (a line lives about 2.3 ms there) and does not count.
struct Asked {
  struct Post {
    uint32_t ea = 0, look = 0;  // look: the helper's look it was at, counted from 1; 0: never, or not asked for
  };
  Post last[Rule::kMost + 1]{};
  // The rule's post at `at` in look `now`: how many of its first entries were asked for already. asks: this post is asked for (not in the
  // off half of an in-run A/B: then the next one finds nothing asked).
  uint32_t Take(const Ready& r, uint32_t rule, uint32_t at, uint32_t now, uint32_t fresh, bool asks = true) {
    Post& p = last[rule];
    const uint32_t before = p.look != 0 && now - p.look <= fresh ? AskedBefore(r, at, p.ea) : 0;
    p = {at, asks ? now : 0};
    return before;
  }
};

// Port 1510: the helper's own limit. What it used of its core over the last second, in ten parts (all numbers in one unit of time); above
// `pct` per cent it asks for nothing until the share is down again (it still reads the rings, so nothing old is asked for later).
struct Share {
  static constexpr uint32_t kParts = 10;
  uint64_t took[kParts]{}, used[kParts]{};
  uint64_t took_all = 0, used_all = 0;
  uint64_t at = 0, cpu = 0;  // the last part's end, and the CPU time at it
  uint32_t part = 0;
  void Begin(uint64_t now, uint64_t cpu_now) { *this = Share{}, at = now, cpu = cpu_now; }
  // A part ends now. Whether the helper is above its limit (pct 0: never).
  bool Over(uint64_t now, uint64_t cpu_now, uint32_t pct) {
    took_all -= took[part], used_all -= used[part];
    took_all += took[part] = now > at ? now - at : 0;
    used_all += used[part] = cpu_now > cpu ? cpu_now - cpu : 0;
    part = part + 1 < kParts ? part + 1 : 0;
    at = now, cpu = cpu_now;
    return pct != 0 && used_all * 100 > took_all * pct;
  }
};

// An in-run A/B's off half (app/src/renut_engine/gpu/banjo_renut_tuning.cpp, rex_runahead_ab_off_): are the posts of a rule asked for in it?
// 0: no off half; 1 (target 660): none are; 2 (614): only those of rules that do not step over objects; 3 (615, port 1512's rests): all are.
constexpr bool AsksInHalf(int off, bool strides) { return off == 2 ? !strides : off != 1; }

// Port 1512 (memory round 3, 2026-12-27): how long the helper rests after a look. On the console it took 1.9 to 2.1 % of its core in every run,
// whether the game posted 17,000 or 85,000 times a second: nearly all of that was waking up 14,000 times a second, and the game's threads
// run for a fifth of a frame. So: `period` while posts come, `times` as long once none came for `quiet`, and twenty periods (a
// millisecond) after a hundred times that (a menu, a loading screen). All in ticks; quiet 0: always `period`.
struct Rest {
  uint64_t period = 0, quiet = 0;
  uint32_t times = 1;
  uint64_t worked = 0;  // the last look that found a post
  uint64_t After(uint64_t now, bool took) {
    if (took) worked = now;
    const uint64_t still = now - worked;
    if (!quiet || still < quiet) return period;
    const uint64_t longer = period * times;
    return still < 100 * quiet || longer > 20 * period ? longer : 20 * period;
  }
};

// Where a peeked word is followed: from lo to below hi, a multiple of four (one subtraction, one rotation, one comparison).
struct Follow {
  uint32_t from = 0, words = 0;
  constexpr Follow(uint32_t lo, uint32_t hi) {
    const uint64_t first = (uint64_t(lo) + 3) & ~uint64_t(3);
    from = uint32_t(first);
    words = first < hi ? uint32_t((hi - first + 3) / 4) : 0;
  }
  constexpr bool operator()(uint32_t v) const {
    const uint32_t d = v - from;
    return (d >> 2 | d << 30) < words;
  }
};
struct Tally {
  uint32_t peeks = 0, found = 0, asks = 0;
};
// Expand without the first `before` entries, by a rule made ready. peek and ask as there: the same words read and the same lines asked for, each in the same order.
// Port 1902 (host code round, 2026-12-28): the two modes each have their loop (the mode was read again for every entry, a jump none foresaw after each object found), and
// an array's words are read up to sixteen at a time before the first line is asked for: which of them are pointers (one in three, as a rule) is found out
// without a jump, and none of the reads waits behind the asks, which stand still where six lines are on their way already.
template <class Peek, class Ask>
[[gnu::always_inline]] inline Tally ExpandReady(const Ready& r, uint32_t ea, uint32_t before, const Follow& follow, Peek&& peek, Ask&& ask) {
  Tally t;
  const int16_t *const first = r.off, *const behind = first + r.offsets;
  const uint32_t step = uint32_t(r.step);
  uint32_t last_line = 0xFFFFFFFFu, at = ea + step * (r.skip + before), left = r.count - before, asks = 0;
  const auto Lines = [&](uint32_t from) __attribute__((always_inline)) {
    for (const int16_t* o = first; o != behind; ++o) {
      const uint32_t a = from + uint32_t(int32_t(*o)), line = a >> 6;
      if (line == last_line) continue;  // (neighbouring offsets in one line: one ask)
      last_line = line;
      ask(a);
      ++asks;
    }
  };
  if (r.mode != 1) {
    for (; left; --left, at += step) Lines(at);
  } else if (!(at & 3)) {        // (an entry that is no word's address ends it: the first, or the second where the step is no multiple of four)
    if (step & 3 && left) left = 1;
    while (left) {
      uint32_t there[16], n = left < 16 ? left : 16, found = 0;
      left -= n, t.peeks += n;
      do {
        const uint32_t v = peek(at);
        at += step;
        there[found] = v;
        found += follow(v);
      } while (--n);
      t.found += found;
      for (const uint32_t *v = there, *const e = there + found; v != e; ++v) Lines(*v);
    }
  }
  t.asks = asks;
  return t;
}

}  // namespace rex::runahead

// The idle box every thread's context starts with (never null on the Switch, so the post needs no test); nullptr elsewhere.
#ifndef REX_RUNAHEAD_IDLE_BOX  // (also in rex/ppc/context.h)
#if defined(__SWITCH__)
extern "C" uint64_t* rex_runahead_idle_box(void) noexcept;
#define REX_RUNAHEAD_IDLE_BOX() rex_runahead_idle_box()
#else
#define REX_RUNAHEAD_IDLE_BOX() nullptr
#endif
#endif

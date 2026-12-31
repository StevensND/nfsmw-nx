#!/usr/bin/env python3
"""renut-ultimate (2026-12-13, game-code ideas 174 to 177): the cache lines a guest pointer's target is about to miss, asked
for when the pointer is loaded, and the next list node's or the next array entry's with them.

More than half of the hottest threads' samples on the Switch are loads waiting for memory. The A57 starts another miss
while one is open only for instructions within its 128-entry window, and its stride prefetcher does not follow pointers: a
walk over objects waits for each object's lines one after another. Which loads fetch such pointers, which lines behind them
miss and how far apart is measured (a PC build with RENUT_MISS_CENSUS, tools/miss_report.py --rules), so the rules are the
game's own: app/src/cpu/hot/prefetch_ahead.txt, a line a rule, by the address of the guest load:

    <address> lines <offset> ...                  the loaded pointer's lines at these offsets
    <address> ahead <offset> ...                  the lines so far behind the load's own address (a walk through an array)
    <address> list <link> <offset> ...            and the next node's (its pointer lies <link> bytes into this node)
    <address> array <step> <offset> ...           and the next entry's, <step> bytes further on in the array
    <address> rel <step> <offset> ...             the same for an array of words that are no pointers until the game adds a base
                                                  (offsets into a block, places in a table; relative() finds the base)
    <address> via <step> <field> <offset> ...     and what the next entry's pointer at <field> points to
    <address> log <visits> <bits> <offset> ...    the object that came <visits> (1 to 16) visits later the last time: the pointers
                                                  are written down in the order of the visits (2^<bits> of them, more than a
                                                  frame's) and read back a round later
    <address> logat <visits> <bits> <offset> ...  the same for any plain load, of the addresses it reads: a table's places that
                                                  come in the same order frame after frame
    <address> trail                               the load's line goes into its thread's trail, and a helper thread on another core
                                                  asks for what came after it the last time (port 779, sdk/include/rex/trail.h)
    <address> trail 1                             the same, on trial (port 1850): its words are marked, and the in-run A/B's target 688
                                                  has the helper pass over them in its off half
    <address> fan <offset> ...                    the loaded pointer goes into the trail, and the helper asks for these places in the
                                                  objects that came after it (port 787): an object's lines without a prefetch on
                                                  the game's own core. At most 15 fans a game, 15 lines each
    <address> path2 <step> <f1> <f2> <offset> ... and so on from there: the pointer at <f2> behind the one at <f1>; path3 too
    <function> entry <register> <offset> ...      port 1520: at the function's first instruction, the lines behind an argument (r3 to r10). An
                                                  object handed over in a register is often read tens of accesses later, and no load of
                                                  this function is there to hang a rule on. One rule a register
    <function> native <place> <offset> ...        port 1857: a place inside the function's hand native (0 to 15), the lines behind the object that the
                                                  native names there: REX_PF_NATIVE(0x<function>u, <place>, <object>) in its C++. A native
                                                  runs in its function's place, so no rule at a load of that function ever asks; and hundreds of cycles of
                                                  arithmetic are where asks cost nothing (see below)

An offset with an f behind it (2032f) goes into the L2 cache only. The A57 has six line fill buffers for its L1 cache, and
a prefetch that finds them full waits: of ten lines asked for at once, the last ones stood there for 3 % of Beautiful
Katamari's main thread, a third of that when they went to the L2. So the lines an object needs first go into the L1, as
many as the buffers take, the others into the L2, 20 cycles away when they are needed (idea 203).

Port 1857: near or far, one core gets a line every 23 cycles (the console's probe, port 1540), and an ask that finds two or three others
under way stands until its turn comes (the console's samples: nine in a row 175 cycles, alone 1 to 9). So no more than three at one
place; the others where some 25 cycles a line have gone by.

The statements go into the raw generated code right after the load (an array's right in front of it: the load may
overwrite its own index, and it reads the page of the next entry either way), so the machine copies (tools/localize_native.py) have
them too. A prefetch is a hint: it changes no guest state and cannot fault. The look-ahead itself reads guest memory once
more than the game does, through an address that is a guess: an array's entry behind its last one is anything. (Build B7,
2026-12-13: such an entry held 0xFFE2C3A2, its field was read, and the game ended there.) So a guess is followed only where
a guest object can lie (aligned, 0xA0000000 to 0xFFCFFFFF, what the physical views can hold), and on the Switch its read is
one the exception handler knows (rex_pf_peek_, the table rex_spec_load; sdk/src/core/exception_handler_switch.cpp): if
it faults, it gets 0 and the program goes on, with no page committed for it. Elsewhere `list` and `via` read nothing. A value
the look-ahead gets is used as a prefetch's address and for nothing else.

What a load's last round had there (2026-12-13): seven to nine of ten pointers come again in the same order. Three forms of
that lost on the console: a table by node (32 KB) missed the cache as often as the nodes did, a record of the order,
edited as the list changes, cost 12 % of a core on a draw list that reorders, and the order alone saved less than its upkeep.
`log` is a fourth: it only ever writes on at its end, so nothing moves, and it goes to the loads no fixed distance
reaches. It predicts well and loses nothing, but two runs of each build showed no gain (main thread -0.6 %, two runs of one build
are 1 to 2 % apart), so the search tries it only with --logs. docs/memory-predictor.md has the whole story.

A hand native runs in its function's place, and a rule inside that function never would: each rule is there as a macro too,
REX_PF_SITE_<address>(pointer), for the native to ask for (banjo_hand_natives.h's box test does; a fan's macro writes the trail of
`ctx`, which a native has).

A game without the file gets nothing. CMake RENUT_PREFETCH_AHEAD=OFF compiles the statements out. Runs first in
tools/post_codegen.py, on the generated functions; idempotent (--restore).

  python tools/prefetch_ahead.py --gen app/generated [--rules FILE] [--restore] [--check] [--retune]
"""
import argparse
import glob
import os
import re
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import guest_count  # noqa: E402  port 1221

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RULES = os.path.join(ROOT, 'app', 'src', 'cpu', 'hot', 'prefetch_ahead.txt')
FUNC = re.compile(r'^DEFINE_REX_FUNC\w*\(sub_([0-9A-F]{8})\) \{')
NOTE = re.compile(r'^\t// [a-z][\w.]*(?: |$)')
LOAD = re.compile(r'^\t((?:ctx\.|l_|ll_)?r\d+)\.u64 = REX_LOAD(?P<d>_D)?_U32\((?P<args>.+)\);\s*$')
# Any plain load, for the rules that need its address only.
FROM = re.compile(r'^\t[^/]*\bREX_LOAD(?P<d>_D)?_[UF](?:8|16|32|64)(?:_R)?\((?P<args>[^()]+(?:\([^()]*\)[^()]*)*)\)')
# A vector's load (lvx, lvlx, lvrx, ...): the statement in front of it that works out its address.
VECTOR = re.compile(r'^\t// lv\w+ ')
ATOMIC = re.compile(r'^\t// l[wd]arx ')     # port 1856
VECTOR_EA = re.compile(r'^\t(?:ea|temp\.u32) = (?P<ea>.+);\s*$')
OURS = re.compile(r'^\tREX_PF_(?:LINES|AHEAD|TRAIL|FAN|LIST|LOG|LOGAT|ARRAY|REL|VIA|PATH2|PATH3|RUN|ENTRY|WHEN)\(.*\);\s*$')
MARKER = '// renut-ultimate: the lines a guest pointer\'s target is about to miss (tools/prefetch_ahead.py, game-code ideas 174-177)\n'
END = '// (end of tools/prefetch_ahead.py)\n'
BLOCK = MARKER + '''#if defined(RENUT_PREFETCH_AHEAD)
// Into the L1 (pldl1keep), or with RENUT_PREFETCH_AHEAD_L2 the L2 only (pldl2keep: the A57's 32 KB two-way L1 keeps what it
// has, the loads then hit the L2).
#if defined(RENUT_MISS_CENSUS)      // the census's model of the caches (app/src/cpu/miss_census.h)
void RexMissPrefetch(uint32_t ea);
void RexMissPrefetchFar(uint32_t ea);
#define REX_PF_ONE_(p) RexMissPrefetch((u32)(p))
#define REX_PF_TWO_(p) RexMissPrefetchFar((u32)(p))
#elif defined(RENUT_PREFETCH_AHEAD_L2)
#define REX_PF_ONE_(h) __builtin_prefetch((h), 0, 2)
#else
#define REX_PF_ONE_(h) __builtin_prefetch((h), 0, 3)
#endif
#if !defined(REX_PF_TWO_) && defined(RENUT_PREFETCH_NO_FAR)  // RENUT_PREFETCH_FAR OFF: the far offsets left out (a measurement)
#define REX_PF_TWO_(h) ((void)(h))
#endif
#if !defined(REX_PF_TWO_)
#define REX_PF_TWO_(h) __builtin_prefetch((h), 0, 2)
#endif
// An offset, or REX_PF_FAR + an offset: the L2 only. Constants: one prefetch each is left.
#define REX_PF_FAR 0x1000000
// All lines of one target with one look at which view it is in (an offset across a view's end: a prefetch of nothing, no more).
[[gnu::always_inline]] static inline void rex_pf_one_(const uint8_t* base, u32 p, const uint8_t* host, int off) {
  (void)base, (void)p, (void)host;
#if defined(RENUT_MISS_CENSUS)
  off >= REX_PF_FAR / 2 ? REX_PF_TWO_(p + (u32)(off - REX_PF_FAR)) : REX_PF_ONE_(p + (u32)off);
#else
  if (off >= REX_PF_FAR / 2)
    REX_PF_TWO_(host + (off - REX_PF_FAR));
  else
    REX_PF_ONE_(host + off);
#endif
}
template <class... O>
[[gnu::always_inline]] static inline void rex_pf_lines_(const uint8_t* base, u32 p, O... off) {
  const uint8_t* const host = (const uint8_t*)REX_RAW_ADDR(p);
  (rex_pf_one_(base, p, host, off), ...);
}
// Where a guest object can lie: the physical views (the last one ends at 0xFFD00000).
[[gnu::always_inline]] static inline bool rex_pf_object_(u32 p) { return p - 0xA0000000u < 0x5FD00000u && (p & 3u) == 0; }
// A word read through a guess: 0 where it cannot be read (the exception handler finds the load in the table).
[[gnu::always_inline]] static inline u32 rex_pf_peek_(const uint8_t* base, u32 ea) {
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(RENUT_MISS_CENSUS)
  u32 v;
  __asm__("1:\\tldr %w0, %1\\n\\t.pushsection rex_spec_load, \\"a\\", %%progbits\\n\\t.balign 4\\n\\t.word 1b - .\\n\\t.popsection"
          : "=r"(v)
          : "m"(*(const u32*)REX_RAW_ADDR(ea)));
  return __builtin_bswap32(v);
#elif defined(REX_PF_PEEK_PLAIN)  // the test's
  return __builtin_bswap32(*(const volatile u32*)REX_RAW_ADDR(ea));
#else
  (void)base, (void)ea;
  return 0;
#endif
}
// A list: the next node's lines.
template <class... O>
[[gnu::always_inline]] static inline void rex_pf_list_(const uint8_t* base, u32 p, u32 link, O... off) {
  if (rex_pf_object_(p)) [[likely]] {
    const u32 q = rex_pf_peek_(base, p + link);
    rex_pf_lines_(base, q, off...);
  }
}
// An array of pointers: the entry `step` bytes after the one at ea, when it is on the same 4 KB page (the game reads there too).
template <class... O>
[[gnu::always_inline]] static inline void rex_pf_array_(const uint8_t* base, u32 ea, u32 step, O... off) {
  if (((ea ^ (ea + step)) >> 12) == 0) [[likely]] {
#if defined(__SWITCH__) && defined(__aarch64__)
    const u32 q = rex_pf_peek_(base, ea + step);
#else
    const u32 q = __builtin_bswap32(*(const volatile u32*)REX_RAW_ADDR(ea + step));
#endif
    rex_pf_lines_(base, q, off...);
  }
}
// pgr4-nx (2026-12-13): the same for an array of words that are no pointers until a base is added (offsets into a block, places in
// a table): the base is in a register when the game loads such a word.
template <class... O>
[[gnu::always_inline]] static inline void rex_pf_rel_(const uint8_t* base, u32 ea, u32 from, int shift, u32 step, O... off) {
  if (((ea ^ (ea + step)) >> 12) == 0) [[likely]] {
#if defined(__SWITCH__) && defined(__aarch64__)
    const u32 q = rex_pf_peek_(base, ea + step);
#else
    const u32 q = __builtin_bswap32(*(const volatile u32*)REX_RAW_ADDR(ea + step));
#endif
    rex_pf_lines_(base, from + (q << shift), off...);
  }
}
// The same entry's pointer at `field` followed too: an earlier visit's array rule asked for the line the field lies in.
template <class... O>
[[gnu::always_inline]] static inline void rex_pf_via_(const uint8_t* base, u32 ea, u32 step, u32 field, O... off) {
  if (((ea ^ (ea + step)) >> 12) == 0) [[likely]] {
    rex_pf_list_(base, rex_pf_peek_(base, ea + step), field, off...);
  }
}
// And further along: each pointer's line was asked for a visit earlier by a rule one step shorter.
template <class... O>
[[gnu::always_inline]] static inline void rex_pf_path2_(const uint8_t* base, u32 ea, u32 step, u32 f1, u32 f2, O... off) {
  if (((ea ^ (ea + step)) >> 12) == 0) [[likely]] {
    const u32 q = rex_pf_peek_(base, ea + step);
    if (rex_pf_object_(q)) [[likely]] rex_pf_list_(base, rex_pf_peek_(base, q + f1), f2, off...);
  }
}
template <class... O>
[[gnu::always_inline]] static inline void rex_pf_path3_(const uint8_t* base, u32 ea, u32 step, u32 f1, u32 f2, u32 f3, O... off) {
  if (((ea ^ (ea + step)) >> 12) == 0) [[likely]] {
    const u32 q = rex_pf_peek_(base, ea + step);
    if (!rex_pf_object_(q)) [[unlikely]] return;
    const u32 p = rex_pf_peek_(base, q + f1);
    if (rex_pf_object_(p)) [[likely]] rex_pf_list_(base, rex_pf_peek_(base, p + f2), f3, off...);
  }
}
// No fixed step leads to the next object, but a game does nearly the same from frame to frame (game-code idea 228): the
// pointers are written down in the order of the visits, and what stands a few visits further on where the same pointers came the
// last time is the one to ask for. (A table by the pointer says the same, but each of its words is used once a frame and
// has left the caches by then; a log's sixteen next words come with one line.) What it says is only ever asked for, never
// used: a wrong or old word costs a prefetch. One log a rule, for all copies of the code; threads may mix in it: whole words, and every
// place masked each time it is used.
template <int BITS>
struct alignas(64) RexPfLog {
  u32 w = 0, r = 0;             // where the next pointer goes, and where in the last round this one is
  u32 missed = 0xFFFFFFF0u;     // the last visit whose pointer was not found there
  alignas(64) u32 at[size_t(1) << BITS]{};
  u32 found[size_t(1) << (BITS - 3)]{};  // by a pointer's hash: where it stands, of every eighth
};
// Not the pointer that came here the last time (one left out: look a few further; one new: stay; lost twice running: where the
// index has it), or every eighth visit, for the index. The place behind the pointer, or where it was.
template <int BITS>
[[gnu::noinline]] inline u32 rex_pf_seek_(RexPfLog<BITS>& t, u32 p, u32 w, u32 r, bool same) {
  constexpr u32 M = (1u << BITS) - 1;
  const u32 h = (p * 0x9E3779B1u) >> (35 - BITS);
  if (same) {
    ++r;
  } else {
    u32 d = 1;
    while (d < 8 && !(w - r > d && t.at[(r + d) & M] == p)) ++d;
    if (d < 8) {
      r += d + 1;
    } else {
      const u32 c = t.found[h];
      if (w - t.missed == 1 && w - c - 1 < M - 8 && t.at[c & M] == p) r = c + 1;
      t.missed = w;
    }
    if (w - r > M - 8) r = w - M / 2;   // overwritten by now
  }
  if (!(w & 7)) t.found[h] = w;
  return r;
}
template <int VISITS, int BITS, class... O>
[[gnu::always_inline]] static inline void rex_pf_log_(const uint8_t* base, RexPfLog<BITS>& t, u32 p, O... off) {
  static_assert(VISITS >= 1 && VISITS <= 16 && BITS >= 6 && BITS <= 16);
  constexpr u32 M = (1u << BITS) - 1;
  const u32 w = t.w;
  u32 r = t.r;
  const bool same = t.at[r & M] == p;
  if (same && (w & 7)) [[likely]]
    ++r;
  else
    r = rex_pf_seek_<BITS>(t, p, w, r, same);
  t.at[w & M] = p;
  t.w = w + 1;
  t.r = r;
  const u32 q = t.at[(r + VISITS - 1) & M];
  rex_pf_lines_(base, q, off...);
}
// The second argument, the rule's address, is for tools/prefetch_ahead.py --retune only.
// Port 779: an entry of the thread's trail (rex/trail.h), six instructions that nothing waits for. In assembly: the compiler need not
// think that it writes the game's memory or registers. The ring is aligned to its size, so the pointer's low bits wrap.
// Port 801 (2026-12-17): four instructions and no branch. A thread nobody follows writes into the idle ring (rex_trail_idle_ring)
// instead of testing a null pointer, and every ring lies on a megabyte, so the store advances the pointer itself and clearing bit 19
// wraps it (half a megabyte, 2^17 words). REX_TRAIL_CBZ (CMake RENUT_TRAIL_SHORT_WRITE=OFF): the six with the test, as before.
struct PPCContext;
[[gnu::always_inline]] static inline void rex_pf_trail_([[maybe_unused]] PPCContext& c, [[maybe_unused]] u32 entry) {
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(REX_TRAIL_CBZ)
  uint64_t p;
  __asm__ __volatile__("ldr %0, [%1, %2]\\n\\tstr %w3, [%0], #4\\n\\tand %0, %0, #0xfffffffffff7ffff\\n\\tstr %0, [%1, %2]"
                       : "=&r"(p)
                       : "r"(&c), "i"(__builtin_offsetof(PPCContext, trail)), "r"(entry));
#elif defined(__SWITCH__) && defined(__aarch64__)
  uint64_t p, q;
  __asm__ __volatile__("ldr %0, [%2, %3]\\n\\tcbz %0, 1f\\n\\tstr %w4, [%0]\\n\\tadd %1, %0, #4\\n\\tbfi %0, %1, #0, #19\\n\\tstr %0, [%2, %3]\\n1:"
                       : "=&r"(p), "=&r"(q)
                       : "r"(&c), "i"(__builtin_offsetof(PPCContext, trail)), "r"(entry));
#elif defined(RENUT_MISS_CENSUS)
  (void)entry;
#endif
}
#define REX_PF_TRAIL(ea, site, ...) rex_pf_trail_(ctx, (u32)(ea) >> 6)
// Port 787: an object's entry, rex::trail::FanEntry written out: its line, and above it which fan (its place in REX_PF_FANS) and which of the four rows.
#define REX_PF_FAN(p, site, ...) rex_pf_trail_(ctx, (u32)(p) >> 6 | (1 + 4 * rex_pf_fan_(site) + ((u32)(p) >> 4 & 3)) << 26)
// The redesign table's T14 (2026-12-17, rex/runahead.h): a `run` rule's post into the thread's run ring, the load's address and the rule's
// number + 1, for the run-ahead helper; the trail write's four instructions (the ring lies on twice its 2 KB, so clearing bit 11 wraps).
// Only with CMake RENUT_RUNAHEAD (and a game's `run` rules): nothing otherwise.
#if defined(RENUT_RUNAHEAD) && defined(__SWITCH__) && defined(__aarch64__)  // (the table, REX_PF_RUNS, comes after: a post is only where a rule is)
[[gnu::always_inline]] static inline void rex_pf_run_post_(PPCContext& c, unsigned long long word) {
  unsigned long long p;
  __asm__ __volatile__("ldr %0, [%1, %2]\\n\\tstr %3, [%0], #8\\n\\tand %0, %0, #0xfffffffffffff7ff\\n\\tstr %0, [%1, %2]"
                       : "=&r"(p)
                       : "r"(&c), "i"(__builtin_offsetof(PPCContext, run_box)), "r"(word));
}
#define REX_PF_RUN(ea, site, ...) rex_pf_run_post_(ctx, (unsigned long long)(u32)(ea) | (unsigned long long)(rex_pf_run_(site) + 1) << 32)
#if defined(RENUT_RUNAHEAD_AB_POSTS)
// 2026-12-18 (CMake RENUT_RUNAHEAD_AB_POSTS, a measurement build): no post while the in-run A/B has target 660 off (rex_runahead_ab_off_, banjo_renut_tuning.cpp), so
// the A/B weighs the whole of T14 (the posts and the helper's asks) against nothing in one run. The test costs a load and a branch a
// post in both halves.
extern "C" int rex_runahead_ab_off_;
#undef REX_PF_RUN
#define REX_PF_RUN(ea, site, ...) (rex_runahead_ab_off_ == 1 ? (void)0 : rex_pf_run_post_(ctx, (unsigned long long)(u32)(ea) | (unsigned long long)(rex_pf_run_(site) + 1) << 32))
#endif
#else
#define REX_PF_RUN(ea, site, ...) ((void)0)
#endif
// Port 798 (2026-12-15): an in-run A/B of rule groups, for a measurement build (CMake RENUT_PREFETCH_AB; the groups:
// app/src/cpu/hot/prefetch_ab.txt). A grouped rule's statement is left out while the A/B has its group off (rex_pf_ab_off_,
// targets 630 to 639); a rule in no group has no test. Without RENUT_PREFETCH_AB the statement alone, as before.
#if defined(RENUT_PREFETCH_AB)
extern "C" int rex_pf_ab_off_;
#define REX_PF_IF_(site, ...) (rex_pf_ab_group_(site) == 0 || rex_pf_ab_group_(site) != rex_pf_ab_off_ ? (void)(__VA_ARGS__) : (void)0)
#else
#define REX_PF_IF_(site, ...) (__VA_ARGS__)
#endif
// Port 1520: one rule of prefetch_ab.txt's "+<group>" and "-<group>" lines: a new one, not while the A/B has its group off, and the one it takes
// the place of, only then. The same test in both halves. Without RENUT_PREFETCH_AB the new one alone.
#if defined(RENUT_PREFETCH_AB)
#define REX_PF_WHEN(g, ...) (((g) < 0) == (rex_pf_ab_off_ == ((g) < 0 ? -(g) : (g))) ? (void)(__VA_ARGS__) : (void)0)
#else
#define REX_PF_WHEN(g, ...) ((g) < 0 ? (void)0 : (void)(__VA_ARGS__))
#endif
#define REX_PF_LINES(p, site, ...) REX_PF_IF_(site, rex_pf_lines_(base, (p), __VA_ARGS__))
#define REX_PF_AHEAD(ea, site, ...) REX_PF_IF_(site, rex_pf_lines_(base, (u32)(ea), __VA_ARGS__))
// Port 1857 (2026-12-28): a place of its own in a hand native, which runs instead of its function's loads and their rules (`native`: the
// function, the place's number, the object the native names there). A place without a rule asks for nothing. Two vectors behind it hold the
// asks in their place, the last one made before it and the first one read behind it: nothing depends on a prefetch, and GCC put
// all of a straight line's at its end, thirteen in a row (seen in Katamari's transform chain, port 1861's form).
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(RENUT_MISS_CENSUS) && !defined(RENUT_PREFETCH_AHEAD_L2) && !defined(RENUT_PREFETCH_NO_FAR)
[[gnu::always_inline]] static inline void rex_pf_held_(const uint8_t* base, u32 p, int off, auto& before, auto& behind) {
  const uint8_t* host = (const uint8_t*)REX_RAW_ADDR(p);
  const bool far = off >= REX_PF_FAR / 2;
  int at = (far ? off - REX_PF_FAR : off) & ~7;  // (what the instruction can say: a multiple of 8 up to 32,760)
  if (!__builtin_constant_p(at) || at < 0 || at > 32760) host += at, at = 0;
  if (far)
    __asm__ __volatile__("prfm pldl2keep, [%2, %3]" : "+w"(before), "+w"(behind) : "r"(host), "i"(at));
  else
    __asm__ __volatile__("prfm pldl1keep, [%2, %3]" : "+w"(before), "+w"(behind) : "r"(host), "i"(at));
}
#else
[[gnu::always_inline]] static inline void rex_pf_held_(const uint8_t* base, u32 p, int off, auto&, auto&) { rex_pf_lines_(base, p, off); }
#endif
[[gnu::always_inline]] static inline void rex_pf_held_(const uint8_t* base, u32 p, int off) { rex_pf_lines_(base, p, off); }
template <u32 FUNCTION, int PLACE>
struct RexPfNative {
  [[gnu::always_inline]] static inline void Ask(const uint8_t*, u32, auto&...) {}
};
#define REX_PF_NATIVE(function, place, p, ...) RexPfNative<function, place>::Ask(base, (p)__VA_OPT__(, ) __VA_ARGS__)
// Port 1520: the site is the function, reg the argument's number (only --retune reads it).
#define REX_PF_ENTRY(p, site, reg, ...) REX_PF_IF_(site, rex_pf_lines_(base, (p), __VA_ARGS__))
#define REX_PF_LIST(p, site, link, ...) REX_PF_IF_(site, rex_pf_list_(base, (p), (link), __VA_ARGS__))
#define REX_PF_LOG(p, site, visits, bits, ...) REX_PF_IF_(site, rex_pf_log_<visits, bits>(base, rex_pf_log_##site, (p), __VA_ARGS__))
#define REX_PF_LOGAT(ea, site, visits, bits, ...) REX_PF_IF_(site, rex_pf_log_<visits, bits>(base, rex_pf_log_##site, (u32)(ea), __VA_ARGS__))
#define REX_PF_ARRAY(ea, site, step, ...) REX_PF_IF_(site, rex_pf_array_(base, (u32)(ea), (u32)(step), __VA_ARGS__))
#define REX_PF_REL(ea, from, shift, site, step, ...) REX_PF_IF_(site, rex_pf_rel_(base, (u32)(ea), (u32)(from), (shift), (u32)(step), __VA_ARGS__))
#define REX_PF_VIA(ea, site, step, field, ...) REX_PF_IF_(site, rex_pf_via_(base, (u32)(ea), (u32)(step), (field), __VA_ARGS__))
#define REX_PF_PATH2(ea, site, step, f1, f2, ...) REX_PF_IF_(site, rex_pf_path2_(base, (u32)(ea), (u32)(step), (f1), (f2), __VA_ARGS__))
#define REX_PF_PATH3(ea, site, step, f1, f2, f3, ...) REX_PF_IF_(site, rex_pf_path3_(base, (u32)(ea), (u32)(step), (f1), (f2), (f3), __VA_ARGS__))
#else
#define REX_PF_NATIVE(function, place, p, ...) ((void)(p))
#define REX_PF_WHEN(g, ...) ((void)0)
#define REX_PF_PATH2(ea, site, step, f1, f2, ...) ((void)0)
#define REX_PF_PATH3(ea, site, step, f1, f2, f3, ...) ((void)0)
#define REX_PF_TRAIL(ea, site, ...) ((void)0)
#define REX_PF_FAN(p, site, ...) ((void)0)
#define REX_PF_RUN(ea, site, ...) ((void)0)
#define REX_PF_LINES(p, site, ...) ((void)0)
#define REX_PF_AHEAD(ea, site, ...) ((void)0)
#define REX_PF_ENTRY(p, site, reg, ...) ((void)0)
#define REX_PF_LIST(p, site, link, ...) ((void)0)
#define REX_PF_LOG(p, site, visits, bits, ...) ((void)0)
#define REX_PF_LOGAT(ea, site, visits, bits, ...) ((void)0)
#define REX_PF_ARRAY(ea, site, step, ...) ((void)0)
#define REX_PF_REL(ea, from, shift, site, step, ...) ((void)0)
#define REX_PF_VIA(ea, site, step, field, ...) ((void)0)
#endif
''' + END


def spell(x):
    """A rule's number in the generated code: an offset as it is, one into the L2 (a tuple) with REX_PF_FAR."""
    return 'REX_PF_FAR %s %d' % ('-' if x[0] < 0 else '+', abs(x[0])) if isinstance(x, tuple) else str(x)


def plain(x):
    """The same as the rules file has it."""
    return '%df' % x[0] if isinstance(x, tuple) else str(x)


def number(x, far):
    if x.endswith('f') and not x.startswith('0x'):
        assert far
        return (int(x[:-1], 0),)
    return int(x, 0)


TRAIL_ENTRY = '#define REX_PF_TRAIL(ea, site, ...) rex_pf_trail_(ctx, (u32)(ea) >> 6)\n'


def block(rules, groups=None, when={}):
    """The pch's text: the macros, and each rule's own for the hand natives (the first rule of an address that takes the
    loaded pointer; an array's needs the address it was loaded from). `when`: the single rules' groups (single_rules(), whose rules these are
    then): a native asks by them as the generated code does."""
    sites = []
    for at in sorted(rules):
        for kind, num in rules[at]:
            if kind.startswith('log'):
                sites.append('inline constinit RexPfLog<%d> rex_pf_log_0x%08Xu;\n' % (num[1], at))
    if sites:
        sites = ['#if defined(RENUT_PREFETCH_AHEAD)\n'] + sites + ['#endif\n']
    fans = [(at, num) for at in sorted(rules) for kind, num in rules[at] if kind == 'fan']
    if fans:      # (the app gives the helper the table, the statements take their fan's number from it)
        sites += ['#if defined(RENUT_PREFETCH_AHEAD)\n', '#define REX_PF_FANS \\\n' + ' \\\n'.join('  REX_PF_FAN_AT(0x%08Xu, %s)' % (at, ', '.join(map(str, num))) for at, num in fans) + '\n',
                  '[[nodiscard]] consteval u32 rex_pf_fan_(u32 at) {\n  u32 n = 0;\n#define REX_PF_FAN_AT(site, ...) if (at == site) return n; ++n;\n  REX_PF_FANS\n#undef REX_PF_FAN_AT\n  throw "no such fan";\n}\n', '#endif\n']
    runs = [(at, num) for at in sorted(rules) for kind, num in rules[at] if kind == 'run']
    if runs:      # T14 (rex/runahead.h): the app gives the run-ahead helper the table, the posts take their rule's number from it
        sites += ['#if defined(RENUT_PREFETCH_AHEAD)\n', '#define REX_PF_RUNS \\\n' + ' \\\n'.join('  REX_PF_RUN_AT(0x%08Xu, %s)' % (at, ', '.join(map(str, num))) for at, num in runs) + '\n',
                  '[[nodiscard]] consteval u32 rex_pf_run_(u32 at) {\n  u32 n = 0;\n#define REX_PF_RUN_AT(site, ...) if (at == site) return n; ++n;\n  REX_PF_RUNS\n#undef REX_PF_RUN_AT\n  throw "no such run";\n}\n', '#endif\n']
    if any(kind in ('trail', 'fan') for l in rules.values() for kind, _ in l):      # (the app tells the helper so: rex::trail::GameWrites)
        sites += ['#if defined(RENUT_PREFETCH_AHEAD)\n', '#define REX_PF_HAS_TRAIL 1\n', '#endif\n']
    for at in sorted(rules):
        own = [(when.get((at, kind, tuple(num)), 0), 'REX_PF_%s((p), 0x%08Xu, %s)' % (kind.upper(), at, ', '.join(map(spell, num))))
               for kind, num in rules[at] if kind not in IN_FRONT and kind not in AT_FUNCTIONS]     # (a hand native has its arguments itself)
        own = [x for x in own if x[0] >= 0][:1] + [x for x in own if x[0] < 0]     # the rule, and those that some took the place of
        if own:
            text = ', '.join('REX_PF_WHEN(%d, %s)' % x if x[0] else x[1] for x in own)
            sites.append('#define REX_PF_SITE_%08X(p) %s\n' % (at, '(%s)' % text if len(own) > 1 else text))
    sites += ab_groups(groups or {})
    places = {}      # port 1857: each place of a hand native, all it asks for (behind the groups, which it may test)
    for at in sorted(rules):
        for kind, num in rules[at]:
            if kind == 'native':
                g, ask = when.get((at, kind, tuple(num)), 0), 'REX_PF_IF_(0x%08Xu, (%s))' % (at, ', '.join('rex_pf_held_(base, p, %s, held...)' % spell(x) for x in num[1:]))
                places.setdefault((at, num[0]), []).append('REX_PF_WHEN(%d, %s);' % (g, ask) if g else ask + ';')
    if places:
        sites += ['#if defined(RENUT_PREFETCH_AHEAD)\n'] + [
            'template <>\nstruct RexPfNative<0x%08Xu, %d> {\n  [[gnu::always_inline]] static inline void Ask([[maybe_unused]] const uint8_t* base, [[maybe_unused]] u32 p, [[maybe_unused]] auto&... held) { %s }\n};\n'
            % (at, place, ' '.join(asks)) for (at, place), asks in sorted(places.items())] + ['#endif\n']
    text = BLOCK[:-len(END)]
    if any(kind == 'trail' and num == [1] for l in rules.values() for kind, num in l):
        # port 1850, `trail 1`, on trial: the statement is the same with a 1 at its end (so the later steps know it), the entry has the class
        # rex::trail::kTrial; an address has no room for one (batch 10, 5452): there it is the last byte of the line
        assert text.count(TRAIL_ENTRY) == 1
        text = text.replace(TRAIL_ENTRY, TRAIL_ENTRY[:-2] + ' | REX_PF_TRIAL_(__VA_ARGS__))\n')
        sites += ['#if defined(REX_PF_TRAIL_ADDRESSES)\n', '#define REX_PF_TRIAL_(n) ((n) ? 63u : 0u)\n', '#else\n', '#define REX_PF_TRIAL_(n) ((n) ? 63u << 26 : 0u)\n', '#endif\n']
    return text + ''.join(sites) + END


def load_groups(path):
    """Port 798: app/src/cpu/hot/prefetch_ab.txt, '<group 1-10> <address> ...' a line (a rule's guest load), for the in-run A/B
    of a RENUT_PREFETCH_AB build. No file: no groups."""
    groups = {}
    if not path or not os.path.isfile(path):
        return groups
    for n, line in enumerate(open(path, encoding='utf-8'), 1):
        line = line.split('#')[0].split()
        if not line or line[0][0] in '+-':     # (a single rule's: single_rules())
            continue
        g = int(line[0])
        if not 1 <= g <= 10 or len(line) < 2:
            raise SystemExit('%s:%d: "<group 1-10> <address> ..."' % (path, n))
        for at in line[1:]:
            at = int(at, 16)
            if groups.setdefault(at, g) != g:
                raise SystemExit('%s:%d: %08X is in two groups' % (path, n, at))
    return groups


AT_FUNCTIONS = ('entry', 'native')     # rules by a function's address, not a load's (ports 1520 and 1857)
SINGLE = ('lines', 'ahead', 'list', 'array', 'rel', 'via', 'path2', 'path3', 'entry', 'native')     # (a trail, a run, a log: a table or a state goes with them)


def single_rules(path, rules):
    """Port 1520: prefetch_ab.txt's lines '+<group 11-17> <rule>', a rule of prefetch_ahead.txt that does not ask while the in-run A/B has
    the group off, and '-<group> <rule>', the one it took the place of: it is no rule of the game any more, and asks only then (a
    RENUT_PREFETCH_AB build's; nothing in another). {(address, kind, numbers): group}, and the rules with the old ones behind them."""
    when, old = {}, {}
    for n, line in enumerate(open(path, encoding='utf-8') if path and os.path.isfile(path) else (), 1):
        line = line.split('#')[0].split()
        if not line or line[0][0] not in '+-':
            continue
        with tempfile.TemporaryDirectory() as d:
            one_line = os.path.join(d, os.path.basename(path))
            open(one_line, 'w').write(' '.join(line[1:]) + '\n')
            (at, ((kind, num),)), = load_rules(one_line).items()
        key, new = (at, kind, tuple(num)), line[0][0] == '+'
        there = any((k, tuple(v)) == key[1:] for k, v in rules.get(at, ()))
        if not 11 <= int(line[0][1:]) <= 17 or kind not in SINGLE or new != there or key in when:
            raise SystemExit('%s:%d: "+<group 11-17> <a rule of prefetch_ahead.txt>" or "-<group 11-17> <a rule that is not there>"' % (path, n))
        when[key] = int(line[0])
        if not new:
            old.setdefault(at, []).append((kind, num))
    return when, {at: rules.get(at, []) + old.get(at, []) for at in set(rules) | set(old)} if old else rules


def ab_groups(groups):
    """Port 798: each rule's group, known while compiling (0: in none, never tested)."""
    cases = ''.join('    case 0x%08Xu: return %d;\n' % (at, g) for at, g in sorted(groups.items()))
    return ['#if defined(RENUT_PREFETCH_AHEAD) && defined(RENUT_PREFETCH_AB)\n',
            '[[nodiscard]] consteval int rex_pf_ab_group_(u32 at) {\n  switch (at) {\n' + cases + '    default: return 0;\n  }\n}\n',
            '#endif\n']


def write_pch(gen, text, check=False):
    """The block of the pch replaced by text ('' takes it out)."""
    pch = glob.glob(os.path.join(gen, '*_pch.h'))[0]
    old = new = open(pch, encoding='utf-8', newline='').read()
    if MARKER in new:
        i = new.index(MARKER)
        tail = new[new.index(END, i) + len(END):]
        new = new[:i] + text + tail     # in its place: what later steps added stays behind it
    elif text:
        new = new.rstrip('\n') + '\n' + text
    if new != old and not check:
        open(pch, 'w', encoding='utf-8', newline='').write(new)


IN_FRONT = ('ahead', 'trail', 'logat', 'array', 'rel', 'via', 'path2', 'path3', 'run')
MOST_RUNS = 64       # rex/runahead.h, Rule::kMost
MOST_FANS = FAN_LINES = 15      # rex/trail.h


def fan_fits(offsets):
    """rex::trail::FanRows: at most 15 lines wherever the object starts in its line, none further than 127 away"""
    rows = [{(o + 16 * place) // 64 for o in offsets} for place in range(4)]
    return all(len(r) <= FAN_LINES and min(r) >= -128 and max(r) <= 127 for r in rows)


def load_rules(path):
    rules = {}
    for n, raw in enumerate(open(path, encoding='utf-8'), 1):
        q = raw.split('#')[0].split()
        if not q:
            continue
        try:
            at, kind = int(q[0], 16), q[1]
            own = {'lines': 0, 'ahead': 0, 'trail': -1, 'fan': 0, 'list': 1, 'log': 2, 'logat': 2, 'array': 1, 'rel': 1, 'via': 2, 'path2': 3, 'path3': 4, 'run': 4, 'entry': 1, 'native': 1}[kind]      # the numbers in front of the offsets
            num = [number(x, k >= own and kind != 'fan') for k, x in enumerate(q[2:])]
            assert len(num) > own
            assert kind != 'trail' or num in ([], [1])
            assert kind != 'fan' or fan_fits(num) and not any(q == 'fan' for q, _ in rules.get(at, ()))
            assert not kind.startswith('log') or 1 <= num[0] <= 16 and 6 <= num[1] <= 16
            assert not kind.startswith('log') or not any(q.startswith('log') for q, _ in rules.get(at, ()))     # one log an address
            assert kind != 'run' or (1 <= num[1] <= (512 if num[3] == 0 else 64) and 0 <= num[2] <= 64 and num[3] in (0, 1) and 1 <= len(num) - 4 <= 12
                                     and not any(q == 'run' for q, _ in rules.get(at, ())))       # T14: one run an address
            assert kind != 'entry' or 3 <= num[0] <= 10 and not any(q == 'entry' and x[0] == num[0] for q, x in rules.get(at, ()))
            assert kind != 'native' or 0 <= num[0] <= 15 and not any(q == 'native' and x[0] == num[0] for q, x in rules.get(at, ()))
            assert all(-65536 < (x[0] if isinstance(x, tuple) else x) < 65536 for x in num)
        except (ValueError, IndexError, KeyError, AssertionError):
            sys.exit(f'prefetch_ahead: {os.path.basename(path)}:{n}: not a rule: {raw.strip()}')
        rules.setdefault(at, []).append((kind, num))
    if sum(kind == 'run' for l in rules.values() for kind, _ in l) > MOST_RUNS:
        sys.exit(f'prefetch_ahead: {os.path.basename(path)}: more than {MOST_RUNS} runs')
    if sum(kind == 'fan' for l in rules.values() for kind, _ in l) > MOST_FANS:
        sys.exit(f'prefetch_ahead: {os.path.basename(path)}: more than {MOST_FANS} fans')
    return rules


INSN = re.compile(r'^\t// ([a-z][\w.]*)(?: (.*))?$')
THROUGH = re.compile(r'[rfv]\d+,(-?\d+)\((r\d+)\)$')
SUM = re.compile(r'\.[us]64 = (\S+)\.[us]64 \+ (\S+)\.[us]64;')
MOVES = re.compile(r'(?:l|st)\w*ux?$')     # an access that writes its base register back (lwzu, stwu, lbzux)


def written(op, args):
    """The registers an instruction writes."""
    out, w = [], args.split(',')
    if not op.startswith(('st', 'cmp', 'mt')):
        out.append(w[0])
    if MOVES.match(op):
        m = re.search(r'\((r\d+)\)$', args)
        out.append(m.group(1) if m else w[1] if len(w) > 1 else '')
    return out


def relative(lines):
    """pgr4-nx (2026-12-13): the 32-bit words that become an address when a register is added to them, in the same straight stretch:
    lwz rI,..; (rlwinm rI,rI,s,0,31-s;) add rX,rB,rI; an access d(rX). {the word's address: (the access's address, d, s, rB as
    the C++ spells it)}. rB is not written from the word's load to the sum, by an instruction or under that name in the C++ (a pass may have
    renamed it), so its value at the load is the one added."""
    out, func, k, seen = {}, None, 0, []
    for n, l in enumerate(lines):
        m = FUNC.match(l)
        if m:
            func, k, seen = int(m.group(1), 16), 0, []
            continue
        if l.startswith('loc_'):
            seen = []
            k = guest_count.at_label(l, func, k) if func is not None else k  # port 1221
            continue
        if l.startswith('}'):
            func = None
            continue
        m = INSN.match(l) if func is not None else None
        if not m:
            continue
        seen = seen[-13:] + [(func + 4 * k, m.group(1), m.group(2) or '', n)]
        k += 1
        use, op, args, _ = seen[-1]
        if op[0] == 'b':
            seen = []
            continue
        m = THROUGH.match(args) if re.match(r'l(?:wz|bz|hz|ha|fs|fd|d)$|st(?:w|b|h|fs|fd|d)$', op) else None
        if not m:
            continue
        made = [j for j in range(len(seen) - 1) if m.group(2) in written(seen[j][1], seen[j][2])]
        if not made or seen[made[-1]][1] != 'add':
            continue
        j = made[-1]
        pair = seen[j][2].split(',')[1:]
        spelled = SUM.search(lines[seen[j][3] + 1]) if seen[j][3] + 1 < len(lines) else None
        if not spelled:
            continue
        for word, plus in ((0, 1), (1, 0)):
            r, shift = pair[word], 0
            for at, op, args, line in reversed(seen[:j]):
                to = written(op, args)
                if pair[plus] in to:
                    break
                if r not in to:
                    continue
                q = re.match(r'r\d+,(r\d+),(\d+),0,(\d+)$', args) if op == 'rlwinm' else None
                if q and not shift and int(q.group(2)) + int(q.group(3)) == 31:
                    r, shift = q.group(1), int(q.group(2))
                    continue
                own = re.compile(r'(?<![\w.])' + re.escape(spelled.group(plus + 1)) + r'\.\w+ = ')
                if op == 'lwz' and not any(own.search(x) for x in lines[line:seen[j][3] + 1]):
                    out.setdefault(at, (use, int(m.group(1)), shift, spelled.group(plus + 1)))
                break
    return out


def relative_file(raw, number, path):
    """The words of the raw code that a base is added to, for the replay's --rel (tools/miss_replay.cpp); number: a recording's site of
    a guest address. Their addresses; no file without any."""
    words = {}
    for f in sorted(glob.glob(os.path.join(raw, '*_recomp.*.cpp'))):
        words.update(relative(open(f, encoding='utf-8').read().split('\n')))
    words = {x: v for x, v in words.items() if x in number and v[0] in number}
    if words:
        with open(path, 'w') as f:
            f.writelines('%d %d %d %d\n' % (number[x], number[v[0]], v[1], v[2]) for x, v in sorted(words.items()))
    return set(words)


def statement(kind, num, reg, ea, at, plus=None):
    n = ', '.join(spell(x) for x in num) or '0'
    if kind == 'rel':
        return f'\tREX_PF_REL({ea}, {plus[3]}.u32, {plus[2]}, 0x{at:08X}u, {n});'
    if kind == 'entry':
        return f'\tREX_PF_ENTRY(ctx.r{num[0]}.u32, 0x{at:08X}u, {n});'
    if kind in ('lines', 'fan'):
        return f'\tREX_PF_{kind.upper()}({reg}.u32, 0x{at:08X}u, {n});'
    if kind in ('list', 'log'):
        return f'\tREX_PF_{kind.upper()}({reg}.u32, 0x{at:08X}u, {n});'
    return f'\tREX_PF_{kind.upper()}({ea}, 0x{at:08X}u, {n});'


def at_loads(rules, who=''):
    """The rules that hang on a load or a store. Port 1520's `entry` rules hang on a function, whose address may be its first load's too (port 1857's
    `native` rules on a place in its native): the tools that give rules to tools/miss_replay.cpp by the load's number leave them out (it has no such
    kind), and say so."""
    for of in AT_FUNCTIONS:
        n = sum(kind == of for l in rules.values() for kind, _ in l)
        if n and who:
            print('%s: %d `%s` rules are not in the replay: the lines they ask for count as misses there' % (who, n, of), file=sys.stderr)
    out = {at: [r for r in l if r[0] not in AT_FUNCTIONS] for at, l in rules.items()}
    return {at: l for at, l in out.items() if l}


def entry_lines(path, but=''):
    """A rules file's `entry` and `native` lines as they stand, for the tools that write such a file anew; not those of a function and a
    register (or a place) that the file `but` has a rule for."""
    def of(p):
        return [(l.split('#')[0].split(), l.rstrip('\n') + '\n') for l in open(p, encoding='utf-8') if l.split('#')[0].split()[1:2] in (['entry'], ['native'])]
    there = {(int(w[0], 16), w[1], w[2]) for w, _ in of(but)} if but else set()
    return [l for w, l in of(path) if (int(w[0], 16), w[1], w[2]) not in there]


def wanted(rules):
    """What a rules file asks for: the address of a load, or ~ that of a function with `entry` rules (its first instruction may be a
    load with rules of its own). one() adds to `done` what it found a place for. (`native` rules have no statement: no_native().)"""
    return {~at if kind == 'entry' else at for at, l in rules.items() for kind, _ in l if kind != 'native'}


def no_native(rules, folder):
    """Port 1857: the `native` rules that no hand native asks for: no REX_PF_NATIVE(0x<function>u, <place>, ..) in the headers beside the rules file."""
    there = set()
    for path in glob.glob(os.path.join(folder, '*.h')) + glob.glob(os.path.join(folder, '*.inc')):
        with open(path, encoding='utf-8', errors='replace') as f:
            there |= {(int(at, 16), int(place)) for at, place in re.findall(r'\bREX_PF_NATIVE\(0x([0-9A-Fa-f]{8})u?, (\d+),', f.read())}
    return sorted((at, num[0]) for at, l in rules.items() for kind, num in l if kind == 'native' and (at, num[0]) not in there)


def one(text, rules, done, off, when={}):
    def spelled(kind, num, reg, ea, at, plus=None):
        new, g = statement(kind, num, reg, ea, at, plus), when.get((at, kind, tuple(num)))
        return new if g is None else '\tREX_PF_WHEN(%d, %s);' % (g, new.strip()[:-1])

    out, func, k, note, entry = [], None, 0, 0, None
    entries = {at: [(kind, num) for kind, num in l if kind == 'entry'] for at, l in rules.items()}
    rules = {at: l for at, l in ((at, [r for r in l if r[0] not in AT_FUNCTIONS]) for at, l in rules.items()) if l}
    sums = {} if off or not any(kind == 'rel' for l in rules.values() for kind, _ in l) else relative([l for l in text.split('\n') if not OURS.match(l)])
    for l in text.split('\n'):
        if OURS.match(l):
            continue
        m = FUNC.match(l)
        if m:
            func, k = int(m.group(1), 16), 0
            entry = func if entries.get(func) and not off else None
        elif l.startswith('}'):
            func = entry = None
        elif entry is not None and (NOTE.match(l) or l.startswith('loc_')):
            # port 1520: behind the declarations, in front of the first instruction (and of its label, which a loop may come back to)
            out += [spelled(kind, num, '', '', entry) for kind, num in entries[entry]]
            done.add(~entry)
            entry = None
        if m or func is None:
            pass
        elif l.startswith('loc_'):
            k = guest_count.at_label(l, func, k)  # port 1221
        elif NOTE.match(l):
            k, note = k + 1, len(out)
        out.append(l)
        if func is None or off:
            continue
        at = func + 4 * (k - 1)
        if at in rules and at not in done:
            # (port 1510: a run that steps over whole objects reads no pointer: any plain load tells where the loop is)
            if all(kind in ('ahead', 'trail', 'logat') or (kind == 'run' and num[3] == 0) for kind, num in rules[at]):
                m, reg = FROM.match(l), ''
            else:
                m = LOAD.match(l)
                reg = m.group(1) if m else ''
            # (port 1856: a lwarx loop has its address on the first line behind it, maybe with tools/interlocked.py's #if between)
            if not m and all(kind == 'trail' for kind, _ in rules[at]) and (
                    len(out) == note + 2 and VECTOR.match(out[note]) or len(out) <= note + 3 and ATOMIC.match(out[note])):
                # in front of the whole instruction: the steps that join such loads look for its lines side by side
                m = VECTOR_EA.match(l)
                if m:
                    out.insert(note, statement('trail', rules[at][0][1], '', m.group('ea'), at))
                    done.add(at)
                continue
            if not m:
                continue
            args = m.group('args')
            ea = args
            if m.group('d'):
                a, _, d = args.rpartition(', ')
                ea = f'{a} + {d}'
            if any(kind == 'rel' for kind, _ in rules[at]) and at not in sums:
                continue        # no sum there in this code: named at the end, as a rule without a plain load is
            # (those in front of the load first: after one behind it, `the last line` is not the load any more)
            for kind, num in sorted(rules[at], key=lambda r: r[0] not in IN_FRONT):
                new = spelled(kind, num, reg, ea, at, sums.get(at))
                if kind in IN_FRONT:     # in front of the load, which may overwrite its own index (lwzx r9,r9,r11)
                    out.insert(len(out) - 1, new)
                else:
                    out.append(new)
            done.add(at)
    return '\n'.join(out)


TUNE = re.compile(r'^(\t*REX_PF_(LINES|AHEAD|TRAIL|FAN|LIST|LOG|LOGAT|ARRAY|REL|VIA|PATH2|PATH3|RUN|ENTRY)\(.*?, 0x([0-9A-F]{8})u, )([^()]*)\);\s*$')


def retune(gen, rules):
    """The numbers of the rules changed in code that is already processed (the copies too): a rule's statements get the
    rule's new offsets, or go when the rule is gone. A new address needs the whole of tools/post_codegen.py."""
    files = sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp'))) + sorted(glob.glob(os.path.join(gen, 'hot', 'n_*.h')))
    if any('REX_PF_WHEN(' in open(p, encoding='utf-8', newline='').read() for p in files):
        raise SystemExit('prefetch_ahead: the code has rules with a group of their own (prefetch_ab.txt, "+11 ..."): run tools/post_codegen.py, --retune cannot tell them apart')
    seen, changed = set(), 0
    for path in files:
        old = open(path, encoding='utf-8', newline='').read()
        if 'REX_PF_' not in old:
            continue
        out, met = [], {}       # met: how many of an address's rules of a kind have had their statement here (two `ahead` stand side by side)
        for l in old.split('\n'):
            m = TUNE.match(l)
            if m:
                at = int(m.group(3), 16)
                seen.add(at)
                num = [n for k, n in rules.get(at, ()) if k.upper() == m.group(2)]
                if m.group(2) == 'ENTRY':     # (by the register: the statement names it as well)
                    num = [n for n in num if str(n[0]) == m.group(4).split(',')[0].strip()]
                    if num:
                        out.append(m.group(1) + ', '.join(map(spell, num[0])) + ');')
                    continue
                nth = met[at, m.group(2)] = met.get((at, m.group(2)), -1) + 1
                if nth >= len(num):
                    continue
                l = m.group(1) + (', '.join(map(spell, num[nth])) or '0') + ');'
            elif met:
                met = {}
            out.append(l)
        new = '\n'.join(out)
        if new != old:
            open(path, 'w', encoding='utf-8', newline='').write(new)
            changed += 1
    write_pch(gen, block(rules, load_groups(os.path.join(os.path.dirname(RULES), 'prefetch_ab.txt'))))
    more = sorted(set(rules) - seen)
    print('prefetch_ahead: %d rules\' statements set in %d files%s' % (
        len(set(rules) & seen), changed, '; not there yet (run post_codegen.py): ' + ', '.join('%08X' % x for x in more) if more else ''))
    return 0


ASKS = re.compile(r'\bREX_PF_(?!WHEN\b|SITE_)([A-Z0-9]+?)([234]?)((?:_D|_Q|_VIA|_KEPT)*)\([^;]*?0x([0-9A-F]{8})u')


def placed(gen):
    """Port 1856: the rules' statements in the hot copies, counted: {copy: ({address: n}, {address: n of the trails}, trails that stand in another's
    statement (batch 8, i414: REX_PF_TRAIL2 to 4 name the first one's address alone))}"""
    out = {}
    for path in glob.glob(os.path.join(gen, 'hot', 'n_*.h')):
        others, trails, joined = {}, {}, 0
        with open(path, encoding='utf-8', errors='replace') as f:
            asks = ''.join(l for l in f if 'REX_PF_' in l)
        for kind, more, form, at in ASKS.findall(asks):
            of, at = trails if kind == 'TRAIL' else others, int(at, 16)
            of[at] = of.get(at, 0) + 1 + ('_VIA' in form)      # (port 1857: an `array` and a `via` of one load in one statement, batch 9's 5434)
            joined += int(more) - 1 if kind == 'TRAIL' and more else 0
        out[os.path.basename(path)] = others, trails, joined
    return out


def gone(before, after, path=RULES):
    """Port 1856: what of placed() is not there any more, a line each. A step behind the copies may take a loop away that nobody reads (batch 9, 5800), and
    the early fetch that hung on it goes with it, in silence: Beautiful Katamari's rule at 82317FA8 did, 387 objects a call."""
    rules, out, trails = load_rules(path) if os.path.isfile(path) else {}, [], 0
    for name, (others, visits, joined) in sorted(before.items()):
        now = after.get(name, ({}, {}, 0))
        for at, n in sorted(others.items()):
            if now[0].get(at, 0) < n:
                rule = '; '.join(' '.join([kind, *map(plain, num)]) for kind, num in rules.get(at, ()) if kind != 'trail')
                out.append('%08X %s: %d of its %d statements in %s are gone' % (at, rule or '(no rule)', n - now[0].get(at, 0), n, name))
        lost = {at: n - now[1].get(at, 0) for at, n in visits.items() if now[1].get(at, 0) < n}
        if sum(visits.values()) + joined > sum(now[1].values()) + now[2]:
            trails += sum(visits.values()) + joined - sum(now[1].values()) - now[2]
            out.append('trail: %d in %s, of %s' % (sum(visits.values()) + joined - sum(now[1].values()) - now[2], name, ' '.join('%08X' % at for at in sorted(lost))))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--gen', required=True)
    ap.add_argument('--rules', default=RULES)
    ap.add_argument('--restore', action='store_true')
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--retune', action='store_true', help="change the rules' numbers in processed code")
    a = ap.parse_args()
    if a.retune:
        return retune(a.gen, load_rules(a.rules))
    off = a.restore or os.environ.get('RENUT_PREFETCH_AHEAD', '1') == '0' or not os.path.isfile(a.rules)
    rules, done = {} if off else load_rules(a.rules), set()
    when, placed = ({}, rules) if off else single_rules(os.path.join(os.path.dirname(a.rules), 'prefetch_ab.txt'), rules)
    for path in sorted(glob.glob(os.path.join(a.gen, '*_recomp.*.cpp'))):
        old = open(path, encoding='utf-8', newline='').read()
        if off and 'REX_PF_' not in old:
            continue
        new = one(old, placed, done, off, when)
        if new != old and not a.check:
            open(path, 'w', encoding='utf-8', newline='').write(new)
    write_pch(a.gen, '' if a.restore else block(placed, load_groups(os.path.join(os.path.dirname(a.rules), 'prefetch_ab.txt')), when), a.check)
    gone = sorted(x for x in wanted(placed) - done if x >= 0)
    if gone:
        print('prefetch_ahead: no plain load (a 32-bit one, but for ahead) at ' + ', '.join('%08X' % x for x in gone))
    gone = sorted(~x for x in wanted(placed) - done if x < 0)
    if gone:
        print('prefetch_ahead: no such function: ' + ', '.join('%08X' % x for x in gone))
    gone = no_native(placed, os.path.dirname(os.path.abspath(a.rules)))
    if gone:
        print('prefetch_ahead: no hand native asks (REX_PF_NATIVE) at ' + ', '.join('%08X place %d' % x for x in gone))
    print('prefetch_ahead: %s' % ('restored' if a.restore else 'no rules' if off else '%d rules in' % len(done)))
    return 0


if __name__ == '__main__':
    sys.exit(main())

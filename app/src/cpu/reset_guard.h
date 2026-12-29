// Port 1288 (2026-12-27, the memory round's agent ME): "clear a flag in every object" over a list, without going to the objects (RENUT_RESET_GUARD).
//
// A loop whose only stores write the same values to the same places in every object of a list (tools/silent_stores.py's loops, idea 272) reads a line
// an object to find that nothing is to be done: in Beautiful Katamari 25,500 objects a frame, 1.3 MB, 5.3 % of the main thread's samples. Here the loop
// remembers its list sorted by 4 KB page. A page all of whose places held the values is ARMED: a second bit in its store card (sdk/.../xmemory.h: the byte
// every guest store looks at and zeroes when it is not zero). While the bit stands nobody has stored to the page, and its objects are not looked at.
//
// Nothing changes for a store: its cold path writes zero to the whole byte, as before. Renut's bit is bit 0, the guard's bit 1 (render/draw.cpp reads and
// sets its own only). A store takes it once an arming (about 110 more a frame); a page is armed again only by the loop itself.
//
// Exact, given what Renut's own proofs rely on (every writer of physical guest memory marks its pages). Should a game have a writer that does not
// (a kernel answer written into an object, say): every 64th run (renut_reset_guard_verify) looks at every object, finds it, lets the loop put it right
// and gives that loop up for good. And:
//  - A store runs, then its card is looked at (tools/card_order.py: the vector stores, dcbz and compare-and-swaps the other way round until now). A store
//    still in another core's store buffer when the page was armed, whose card test came before the arming, marks nothing: so a page counts only when a SECOND
//    look, kSettle later or more, found it armed and unchanged too (the first look's store buffers are long empty).
//  - A mark can stand for bytes behind it in the next page (unaligned stores; one mark for a group of stores): at most kSpill of them (tools/card_spill.py
//    gives longer groups a mark at their end). So objects whose places begin in a page's first kSpill bytes ask for the page in front as well.
//  - Pages are physical: the cards of all the views (0xA0000000, 0xC0000000, 0xE0000000 + 4 KB, 0x7F000000) are armed and asked. An object anywhere else is
//    looked at every time.
//  - Several lists have places in one page, and each arms it: every arming gives the page a new number (g_gen), and a list trusts a page only under the
//    number it had at that list's own two looks. One thread at a time is in here (g_lock; a second one runs its loop), so number and bit go together.
//  - Places that overlap each other, the list, or the words the loop reads again each round: such a list is left to the loop.
//
// Port 1501 (host code round, 2026-12-27): the plan holds the address of an object's lowest place, not the object's, so a turn of Look computes no
// address (15 instructions -> 12: as many more objects under way while the first ones' lines come); the counts, all under g_lock, are plain
// additions; the verify run stands apart, cold.
//
// Port 1560 (2026-12-27, the memory round's agent MP): what the guard itself costs. In the hub's profile it was 12 % of the main thread, and the compare of the
// lists with their copies 1.9 % more. Three things, each with a key and an in-run A/B of its own:
//  - The list's own proof asked for the page in front of it too, always. That page only counts for a list that begins in its page's first kSpill bytes (as
//    for the objects above). 24 of Katamari's 27 lists have a page in front that is written every frame: each of them was compared word by word at every run.
//  - The pages that ARE looked at are the same ones every frame, a line an object from the memory. They were asked for eight objects ahead, within one page's
//    objects: the last eight asks of a page went to objects nobody looks at, the next page's first eight came unasked, and an ask into the L1 holds one of
//    the core's six fill buffers (console probe: 32.5 ns a line, asks into the L2 22.8). Now the asks run g_ahead objects ahead over all that is looked at,
//    into the L2, and both lines of an object whose places lie on two. The run that came next last time has its records asked for at the end of this one.
//  - A page found written kPatience times one after the other is armed at every eighth run only: arming it costs four exclusive pairs and the next store to it
//    the cold way, to learn what is known.
//
// Port 1852 (2026-12-28, the memory round's agent MM): the looks ahead of time, by the trail's helper (rex/trail.h, Beside; key renut_reset_guard_helper). In
// Beautiful Katamari's hub a third of the objects is looked at in every frame, because something else in their pages was written in the frame before; but 89 % of
// those pages are written for the last time long before the run (counted in recordings: a third of them in a level). So three quarters of the way from a plan's last
// run to its next one the helper arms the pages that are not armed, waits kSettle, and looks at their objects once. What it finds is a record a page: the
// page's number (g_gen) at the arming, the number of the page in front, and which objects differ. The run does not look at such a page, but for those objects. Why that
// is as exact as the run's own two looks:
//  - The page was armed BEFORE the helper read it, and the read came kSettle later: a store that was in a store buffer when the page was armed is in the memory
//    by then (the second look's reason above; the first look was only there to let that time go by).
//  - The run takes the record only if the page, and the one in front where it matters, is armed when it comes there, under the numbers the helper noted. Every store
//    since the arming would have taken the bit, and a page armed again has another number.
//  - Pages are armed and numbered under g_lock by the helper too. It never waits for the lock; a run that comes while the helper has it (a microsecond or two a plan) is
//    the loop's, as when two threads meet.
//  - The helper stores nothing into guest memory: objects that differ are put right by the run, on the game's thread, with the store's mark.
//  - The helper reads a plan's arrays without the lock: while it does (Plan::ahead == 1), Build leaves the plan alone.
//  - The verify run (every 64th) looks at everything, the pages the helper proved too.
//  - The game may have taken a page out of its memory since (or have it read-only, which here is the same): its own loop would not have come there. So the helper's loads are the
//    ones that may fault (rex_spec_load, sdk/.../exception_handler_switch.cpp), and if one did, what it found out about this list is thrown away.
//
// Port 1855 (2026-12-28, codegen agent CB): the guard's own words are asked for as well (key renut_reset_guard_ask_own, in-run A/B 691). In the hub's profile
// (console, build S20) the guard was 11 % of the main thread, and a quarter of that waited for words of its own that nobody had asked for:
//  - Plan::ptr, the addresses the asks for objects are made from, a line for 16 of them. Now a part's lines are asked for when it is found that the part is to
//    be looked at (by the run: only what the helper has not done; by the helper: the same for its own walk).
//  - The rest of the next run's plan (its first two lines were asked for), its place in the table, its pages' cards.
//  - An object that differs is noted by the helper with its address, not its number: the run needs no line of Plan::ptr for it, and asks for it at once.
// Hints only: what is looked at, stored and marked is the same.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>
#if !defined(REX_RG_HOST)
#include <rex/system/xmemory.h>
#define REX_RG_HOST(ea) (size_t(ea) + rex::memory::detail::PhysicalHostOffset(ea))
#endif
#ifndef REX_RG_LOOKED
#define REX_RG_LOOKED(p) ((void)0)  // (simulations)
#endif
#ifndef REX_RG_ASK
#if defined(__aarch64__)
#define REX_RG_ASK(p) __builtin_prefetch((p), 0, 2)       // pldl2keep
#define REX_RG_ASK_NEAR(p) __builtin_prefetch((p), 0, 3)  // pldl1keep
#else
#define REX_RG_ASK(p) ((void)(p))
#define REX_RG_ASK_NEAR(p) ((void)(p))
#endif
#endif
#if defined(RENUT_RESET_GUARD)
#include "renut_engine/gpu/ab_word.h"  // port 2027
#endif

namespace rex::reset_guard {
using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;

inline constexpr u8 kArmed = 2;         // the guard's bit of a store card (bit 0: Renut's)
inline constexpr u32 kSpill = 256;      // tools/card_spill.py's --spill
inline constexpr u32 kLeast = 64;       // turns: below, the loop
inline constexpr u32 kMost = 0xFFF0;    // and above
inline constexpr u32 kMaxCells = 4, kMaxKeep = 4, kSlots = 128, kMaxPages = 120;
inline constexpr u8 kPatience = 4;      // runs in a row that found a page written: from then on armed at every eighth run
inline constexpr u32 kMostAhead = 64;

extern bool g_on;                       // key renut_reset_guard (read once, before guest code runs)
#if defined(RENUT_RESET_GUARD)
inline constexpr int kAbTarget = 1022;  // in-run A/B: the off half runs the loops as before (the plans wait; every store still marks its page)
[[gnu::always_inline]] inline bool On() { return g_on && ::banjo::renut_gpu::g_ab_off_plain != kAbTarget; }
[[gnu::always_inline]] inline bool Half(int target) { return ::banjo::renut_gpu::g_ab_off_plain != target; }
#else
[[gnu::always_inline]] inline bool Half(int) { return true; }
#endif
extern u32 g_verify_every;              // key renut_reset_guard_verify: every n-th run looks at every object (0: never)
extern u64 g_settle;                    // ticks between a page's two looks (20 us)
extern bool g_list_front_seldom;        // key renut_reset_guard_list_front (port 1560; in-run A/B 654)
extern u32 g_ahead;                     // key renut_reset_guard_ahead: objects ahead (0: eight, into the L1, page by page, as before; in-run A/B 655)
extern bool g_ask_own;                  // key renut_reset_guard_ask_own (port 1855; in-run A/B 691)
extern bool g_patience;                 // key renut_reset_guard_patience (in-run A/B 656)
extern u32 g_gen[0x20000];              // a physical page's armings, counted (under g_lock)
extern std::atomic<u8> g_lock;

template <int kOff, int kSize>
struct Cell {
  static constexpr int off = kOff, size = kSize;
};

struct Found {           // what the helper found out about a page (port 1852): true while the page is armed under `gen`
  u32 gen, gen_front;    // g_gen of the page and of the page in front when it armed them
  u16 at;                // the first of its objects in Plan::odd: those that do not have the values (their addresses), the head's first
  u8 head, rest;         // how many of them in [first, head) and in [head, end); kNotSeen: that part was not looked at
};
inline constexpr u8 kNotSeen = 255;
inline constexpr u32 kMaxOdd = 64;      // a list's; a page that would have more is the run's
struct Page {
  u32 p;                 // physical page
  u16 first, head, end;  // [first, head): the lowest place in the page's first kSpill bytes; [head, end): the others
  u8 looks_head, looks;  // 0: written since, 1: found unchanged once since it was armed, 2: twice
  u32 gen, gen_before;   // g_gen of the page and of the page in front at the first look
  u8 hot = 0, hot_front = 0;  // runs in a row that found the page (the page in front) written, up to kPatience
};
struct Next {            // the run that came after this one last time: what it reads first
  const void* plan = nullptr;
  const Page* page = nullptr;
  u32 pages = 0, first = 0;  // (first: the number of its first page)
  const Found* found = nullptr;
  u32 slot = 0;          // its place in Site::plan
};
struct Plan {
  u32 list = 0, n = 0;
  u8 state = 0;          // 1: in use, 2: refused (places overlap)
  u8 list_looks = 0, list_front = 0, nkeep = 0;
  u32 keep[kMaxKeep] = {};
  u64 val[kMaxCells] = {};
  u32 pages = 0, loose = 0;  // ptr[loose..n): objects outside physical memory or across two pages, always looked at
  u32 rest = 0;          // runs left to the loop (it did not pay)
  u32 turn = 0;          // runs of this plan, counted
  u32 runs = 0, runs64 = 0, looked64 = 0;
  u64 ran_at = 0;        // the last run (its looks came after that), in ticks
  u32 list_gen = 0;      // the sum of g_gen over the list's pages at their first look
  u32* ptr = nullptr;    // the objects by address: each one's lowest place (port 1501)
  u32* orig = nullptr;   // the list as it lies in memory
  Page* page = nullptr;
  Next next;
  // Port 1852. ahead: 0 or 2: the holder of g_lock's; 1: the helper reads the arrays and writes `found` and `odd` (nobody else changes this one then);
  // 2: they are to be had.
  std::atomic<u8> ahead{0};
  Found* found = nullptr;    // a record a page
  bool (*foresee)(u8*, Plan&) noexcept = nullptr;
  u32 odd[kMaxOdd];
};
struct Site {
  u32 at = 0;
  Plan* before = nullptr;  // the plan of the last run (under g_lock)
  std::atomic<Plan*> plan[kSlots] = {};
  std::atomic<bool> off{false};  // a verify run found it wrong: the loop's again for good
  // for the log (relaxed; one thread mostly)
  std::atomic<u64> runs{0}, objects{0}, looked{0}, stored{0}, builds{0}, fallbacks{0}, verified{0}, wrong{0};
  std::atomic<u64> foreseen{0};  // port 1852: objects left out because the helper had looked
};
template <u32 kAt>
inline constinit Site site{};

// Port 1852: the runs' posts to the helper: when a plan's pages are to be got ready. One writer at a time (under g_lock), one reader.
struct Posts {
  static constexpr u32 kMost = 64;
  struct Post {
    Plan* plan = nullptr;
    u64 due = 0;
  };
  alignas(64) std::atomic<u32> head{0};
  Post post[kMost] = {};
  alignas(64) std::atomic<u32> tail{0};
  std::atomic<u8*> base{nullptr};
};
extern Posts g_posts;
extern std::atomic<bool> g_helper;      // the helper has called (key renut_reset_guard_helper, and there is a trail); in-run A/B 690
extern u64 g_least_period, g_most_period;  // ticks between two runs of a plan for which it is worth it (2 ms: a list gone over again and again; 100 ms)
u64 AheadWork(u64 now) noexcept;        // on the helper's thread; returns the ticks until there is more to do (~0: nothing is known of)

// reset_guard.cpp
struct CellInfo { int off, size; };
void Build(u8* base, Site& s, u32 at, u32 list, u32 n, const CellInfo* c, u32 cells, const u64* v, const u32* keep, u32 nkeep) noexcept;
void Wrong(Site& s, Plan& pl, u32 ea) noexcept;
void Tell(const Site& s) noexcept;
#if defined(__aarch64__)
[[gnu::always_inline]] inline u64 Ticks() noexcept {
  u64 v;
  __asm__ volatile("mrs %0, cntpct_el0" : "=r"(v));
  return v;
}
#else
u64 Ticks() noexcept;
#endif
// A count that only the holder of g_lock changes (and the log reads at any time).
[[gnu::always_inline]] inline u64 Count(std::atomic<u64>& c, u64 more) noexcept {
  const u64 was = c.load(std::memory_order_relaxed);
  c.store(was + more, std::memory_order_relaxed);
  return was;
}

[[gnu::always_inline]] inline u32 PhysPage(u32 ea) { return ((ea & 0x1FFFFFFFu) + (ea >= 0xE0000000u ? 0x1000u : 0u)) >> 12; }

// Whether physical page p is armed in all the views: Cards::Armed with each view's first card in a register, for the walks over pages.
struct Views {
  const u8 *a, *c, *e, *f;
  [[gnu::always_inline]] explicit Views(const u8* base) : a(base + 0xA0000u), c(base + 0xC0000u), e(base + 0xDFFFFu), f(base + 0x7F000u) {
#if defined(__aarch64__)
    __asm__("" : "+r"(a), "+r"(c), "+r"(e));
#endif
  }
  [[gnu::always_inline]] bool Armed(size_t p) const {
    const auto L = [](const u8* x) { return u32(__atomic_load_n(x, __ATOMIC_RELAXED)); };
    u32 all = L(a + p) & L(c + p);
    if (p) [[likely]] all &= L(e + p);  // (page 0 is not in the last view)
    if (p < 0x1000u) all &= L(f + p);
    return (all & kArmed) != 0;
  }
};
// The cards of physical page p in all the views.
struct Cards {
  u8 *a, *c, *e, *f;
  [[gnu::always_inline]] Cards(u8* base, u32 p)
      : a(base + 0xA0000u + p), c(base + 0xC0000u + p), e(p ? base + 0xE0000u + p - 1 : a), f(p < 0x1000u ? base + 0x7F000u + p : a) {}
  [[gnu::always_inline]] bool Armed() const {
    const auto L = [](const u8* x) { return __atomic_load_n(x, __ATOMIC_RELAXED); };
    return (L(a) & L(c) & L(e) & L(f) & kArmed) != 0;
  }
  void Arm(u32 p) const {
    ++g_gen[p];
    for (u8* x : {a, c, e, f})
      if (!(__atomic_load_n(x, __ATOMIC_RELAXED) & kArmed)) __atomic_fetch_or(x, kArmed, __ATOMIC_RELAXED);
  }
};

template <class C>
[[gnu::always_inline]] inline u64 Turned(u64 v) {  // the value as it lies in guest memory
  if constexpr (C::size == 1) return u8(v);
  else if constexpr (C::size == 2) return __builtin_bswap16(u16(v));
  else if constexpr (C::size == 4) return __builtin_bswap32(u32(v));
  else return __builtin_bswap64(v);
}
template <class C>
[[gnu::always_inline]] inline u64 Load(const u8* h) {
  if constexpr (C::size == 1) return *(const volatile u8*)h;
  else if constexpr (C::size == 2) return *(const volatile u16*)h;
  else if constexpr (C::size == 4) return *(const volatile u32*)h;
  else return *(const volatile u64*)h;
}
template <class C>
[[gnu::always_inline]] inline void Store(u8* h, u64 t) {
  if constexpr (C::size == 1) *(volatile u8*)h = u8(t);
  else if constexpr (C::size == 2) *(volatile u16*)h = u16(t);
  else if constexpr (C::size == 4) *(volatile u32*)h = u32(t);
  else *(volatile u64*)h = t;
}

template <class... C>
inline constexpr int kLowest = [] { int o = 1 << 20; ((o = C::off < o ? C::off : o), ...); return o; }();

// What is asked for while an object is looked at: nothing, the object eight entries on (as before port 1560: into the L1), or *a (into the L2, both lines
// where the places lie on two).
enum class Ask { kNone, kNear, kFar };
template <class... C>
inline constexpr u32 kSpread = [] { int o = -(1 << 20); ((o = C::off + C::size > o ? C::off + C::size : o), ...); return u32(o - kLowest<C...>); }();  // bytes from the lowest place to the last one's end
template <class... C>
[[gnu::always_inline]] inline void AskFar(const u8* base, u32 p) {
  REX_RG_ASK(base + p);
  if (kSpread<C...> > 64 || (p & 63) + kSpread<C...> > 64) REX_RG_ASK(base + p + (kSpread<C...> - 1));
}

// A place as the helper reads it (port 1852): 0 where the page is not to be had, and RexSpecLoadSkips has another number then.
#if defined(__aarch64__)
extern "C" uint32_t RexSpecLoadSkips(void) noexcept;
// ("a?": the entry belongs to its function's group. These are templates: where two files make the same one the linker keeps one of them, and an entry
//  that stayed behind for the other one is an error: "defined in discarded section".)
#define REX_RG_MAY_FAULT(insn)                                                                                                       \
  "1:\t" insn "\n\t.pushsection rex_spec_load, \"a?\", %%progbits\n\t.balign 4\n\t.word 1b - .\n\t.popsection\n\t"                      \
  ".pushsection rex_spec_load_own, \"a?\", %%progbits\n\t.balign 4\n\t.word 1b - .\n\t.popsection"
template <class C>
[[gnu::always_inline]] inline u64 Peek(const u8* h) {
  u64 v;
  if constexpr (C::size == 1) __asm__ __volatile__(REX_RG_MAY_FAULT("ldrb %w0, [%1]") : "=r"(v) : "r"(h));
  else if constexpr (C::size == 2) __asm__ __volatile__(REX_RG_MAY_FAULT("ldrh %w0, [%1]") : "=r"(v) : "r"(h));
  else if constexpr (C::size == 4) __asm__ __volatile__(REX_RG_MAY_FAULT("ldr %w0, [%1]") : "=r"(v) : "r"(h));
  else __asm__ __volatile__(REX_RG_MAY_FAULT("ldr %0, [%1]") : "=r"(v) : "r"(h));
  return v;
}
#undef REX_RG_MAY_FAULT
#else
#ifndef REX_RG_AWAY
#define REX_RG_AWAY(h) false            // (the tests': true: the page is not to be had)
#endif
inline u32 g_skips = 0;
inline u32 RexSpecLoadSkips() noexcept { return g_skips; }
template <class C>
[[gnu::always_inline]] inline u64 Peek(const u8* h) { return REX_RG_AWAY(h) ? ++g_skips, 0 : Load<C>(h); }
#endif

// The objects q..e as the loop does them: compared, stored where they differ, then the store's card. kOnlyLook: the verify run. kOnePage: each one's
// places lie in one page, so one host address serves them all (an address may wrap otherwise). Returns the stores made (or the first differing address).
template <bool kOnlyLook, bool kOnePage, Ask kAsk, class Mark, class... C>
[[gnu::always_inline]] inline u32 Look(u8* base, const u32* q, const u32* e, const u64* t, Mark&& mark, const u32* a = nullptr) {
  u32 made = 0;
  constexpr int lowest = kLowest<C...>;
  for (; q != e; ++q) {
    if constexpr (kAsk == Ask::kNear) REX_RG_ASK_NEAR(base + q[8]);  // (the plan has eight entries more than objects)
    if constexpr (kAsk == Ask::kFar) AskFar<C...>(base, *a++);
    const u32 p = *q;
    REX_RG_LOOKED(u32(p - u32(lowest)));
    u8* one = kOnePage ? base + REX_RG_HOST(p) : nullptr;
#if defined(__aarch64__)
    if constexpr (kOnePage) __asm__("" : "+r"(one));  // (one address made, the places at their distances from it)
#endif
    const auto At = [&](int off) -> u8* {
      if constexpr (kOnePage) return one + (off - lowest);
      else return base + REX_RG_HOST(u32(p + u32(off - lowest)));
    };
    [&]<size_t... I>(std::index_sequence<I...>) {
      bool differs = false;
      ((differs |= Load<C>(At(C::off)) != t[I]), ...);
      if (__builtin_expect(differs, 0)) {
        if constexpr (kOnlyLook) {
          if (!made) made = p;
        } else {
          (void)((Load<C>(At(C::off)) != t[I] ? (Store<C>(At(C::off), t[I]), mark(u32(p + u32(C::off - lowest))), ++made) : 0), ...);
        }
      }
    }(std::make_index_sequence<sizeof...(C)>{});
  }
  return made;
}

struct Part {            // objects ptr[first..end) to look at
  u16 first, end;
  u8* looks;
};
// All the parts (port 1560), with the asks `ahead` objects before the looks, from part to part.
template <class Mark, class... C>
[[gnu::always_inline]] inline u32 LookFar(u8* base, const u32* ptr, const Part* part, const Part* pe, u32 ahead, bool settled, const u64* t, Mark&& mark) {
  if (part == pe) return 0;
  const Part* ap = part;                                       // the asks' part, and where they are in it
  const u32 *a = ptr + ap->first, *ae = ptr + ap->end;
  const auto More = [&] {                                      // false: everything has been asked for
    if (a != ae) return true;
    if (ap + 1 == pe) return false;
    ++ap, a = ptr + ap->first, ae = ptr + ap->end;             // (no part is empty)
    return true;
  };
  for (u32 i = 0; i < ahead && More(); ++i) AskFar<C...>(base, *a++);
  u32 stored = 0;
  for (; part != pe; ++part) {
    u32 made = 0;
    for (const u32 *q = ptr + part->first, *const e = ptr + part->end; q != e;) {
      if (__builtin_expect(!More(), 0)) {
        made += Look<false, true, Ask::kNone, Mark, C...>(base, q, e, t, mark);
        break;
      }
      const size_t n = size_t(e - q) < size_t(ae - a) ? size_t(e - q) : size_t(ae - a);
      made += Look<false, true, Ask::kFar, Mark, C...>(base, q, q + n, t, mark, a);
      q += n, a += n;
    }
    if (made) *part->looks = 0, stored += made;
    else if (*part->looks == 0 || settled) ++*part->looks;
  }
  return stored;
}

// Port 1855: the lines of a plan's addresses that will be read, each asked for once: the parts come in the array's order, so two of them share a line at most.
struct AskList {
  const u32* ptr;
  u32 asked;               // everything in front of this one has been (~0: the key is off)
  [[gnu::always_inline]] AskList(const u32* p, bool on) : ptr(p), asked(on ? 0 : ~0u) {}
  [[gnu::always_inline]] void operator()(u32 i, const u32 end) {
    if (i < asked) i = asked;
    while (i < end) {
      const u32* const w = ptr + i;
      REX_RG_ASK(w);
      asked = i += 16 - (u32(reinterpret_cast<uintptr_t>(w) >> 2) & 15);  // the next line's first
    }
  }
};

// Port 1852, on the helper's thread, kSettle after it armed the pages (ArmAhead): the plan's objects in pages that main's own looks have not proved. No store.
// False: some of it could not be read.
template <class... C>
[[gnu::noinline]] bool Foresee(u8* base, Plan& pl) noexcept {
  const u32 skips = RexSpecLoadSkips();
  const u64* w = pl.val;
  const u64 t[] = {Turned<C>(*w++)...};
  const Views views(base);
  constexpr int lowest = kLowest<C...>;
  u32 odd = 0;
  const u32* const ptr = pl.ptr;
  const Page* const pages = pl.page;
  const u32 n = pl.pages;
  AskList ask(ptr, g_ask_own && Half(691));
  for (u32 k = 0; k < n; ++k) {
    Found& f = pl.found[k];
    const Page& g = pages[k];
    if (!views.Armed(g.p)) f.head = f.rest = kNotSeen;         // (written again since it was armed: nothing it has would be taken)
    ask(f.head != kNotSeen ? g.first : g.head, f.rest != kNotSeen ? g.end : g.head);
  }
  u32 ap = 0, a = 0, ae = 0;                                   // the asks run g_ahead objects ahead, from page to page, as in LookFar
  const auto AskOne = [&] {
    while (a == ae) {
      if (ap == n) return;
      const Found& f = pl.found[ap];
      const Page& g = pages[ap++];
      a = f.head != kNotSeen ? g.first : g.head, ae = f.rest != kNotSeen ? g.end : g.head;
    }
    AskFar<C...>(base, ptr[a++]);
  };
  for (u32 i = 0; i < g_ahead; ++i) AskOne();
  for (u32 k = 0; k < n; ++k) {
    Found& f = pl.found[k];
    const Page& g = pages[k];
    f.at = u16(odd);
    const auto Part = [&](u32 from, u32 to, u8& seen) {
      if (seen == kNotSeen) return;
      const u32 before = odd;
      for (u32 i = from; i != to; ++i) {
        AskOne();
        const u32 p = ptr[i];
        REX_RG_LOOKED(u32(p - u32(lowest)));
        const u8* const one = base + REX_RG_HOST(p);
        const bool differs = [&]<size_t... I>(std::index_sequence<I...>) {
          return ((Peek<C>(one + (C::off - lowest)) != t[I]) | ...);
        }(std::make_index_sequence<sizeof...(C)>{});
        if (__builtin_expect(differs, 0)) {
          if (odd == kMaxOdd) return odd = before, seen = kNotSeen, void();
          pl.odd[odd++] = p;
        }
      }
      seen = u8(odd - before);
    };
    Part(g.first, g.head, f.head);
    Part(g.head, g.end, f.rest);
    if (RexSpecLoadSkips() != skips) return false;  // (a page a time: a fault is a way through the kernel)
  }
  return true;
}

// The verify run: every object that was left out. True: one differs though its page's card stands, and the loop is given up (Wrong).
template <class Mark, class... C>
[[gnu::cold, gnu::noinline]] bool Verify(u8* base, Site& s, Plan& pl, const u64* v, Mark mark) noexcept {
  Count(s.verified, 1);
  const u64* w = v;
  const u64 tv[] = {Turned<C>(*w++)...};
  for (Page *g = pl.page, *ge = g + pl.pages; g != ge; ++g)
    for (int half = 0; half < 2; ++half) {
      if ((half ? g->looks : g->looks_head) != 2) continue;
      const u32 ea = Look<true, true, Ask::kNear, Mark&, C...>(base, pl.ptr + (half ? g->head : g->first), pl.ptr + (half ? g->end : g->head), tv, mark);
      if (!ea) continue;
      std::atomic_thread_fence(std::memory_order_seq_cst);
      // Written this moment by another thread: its mark comes (or has come). Only a page still armed a while later is wrong.
      const u64 t0 = Ticks();
      while (Ticks() - t0 < g_settle) {}
      if (Cards(base, g->p).Armed() && (half || g->p == 0 || Cards(base, g->p - 1).Armed())) return Wrong(s, pl, ea), true;
    }
  return false;
}

// All n objects of the list have the values when it returns true; false: nothing was done, the loop has to run.
template <class Mark, class... C>
[[gnu::noinline]] bool Run(u8* base, Site& s, u32 at, u32 list, u32 n, const u64* v, const u32* keep, u32 nkeep, Mark mark) noexcept {
  constexpr u32 kCells = sizeof...(C);
  static constexpr CellInfo kInfo[] = {{C::off, C::size}...};
  if (n < kLeast || n > kMost || s.off.load(std::memory_order_relaxed) || g_lock.exchange(1, std::memory_order_acquire)) return false;
  struct Leave {
    ~Leave() { g_lock.store(0, std::memory_order_release); }
  } leave;
  Plan* pl = nullptr;
  u32 slot = 0;
  for (u32 i = 0, h = (list * 0x9E3779B1u) >> 25; i < 8; ++i, h = (h + 1) & (kSlots - 1)) {
    Plan* const q = s.plan[h].load(std::memory_order_acquire);
    if (!q) break;
    if (q->list == list) {
      pl = q, slot = h;
      break;
    }
  }
  const auto Again = [&] {
    Build(base, s, at, list, n, kInfo, kCells, v, keep, nkeep);
    return false;
  };
  if (__builtin_expect(!pl, 0)) return Again();
  if (__builtin_expect(pl->rest != 0, 0)) return --pl->rest, false;
  bool same = pl->state == 1 && pl->n == n && pl->nkeep == nkeep;
  for (u32 i = 0; i < nkeep; ++i) same &= pl->keep[i] == keep[i];
  for (u32 i = 0; i < kCells; ++i) same &= pl->val[i] == v[i];
  if (__builtin_expect(!same, 0)) {
    if (pl->state == 2 && pl->n == n) return pl->rest = 1024, pl->state = 1, pl->n = 0, false;  // refused: asked again now and then
    return Again();
  }
  const u32 ahead = Half(655) ? g_ahead : 0;
  const bool own_words = ahead && g_ask_own && Half(691);
  if (ahead) {
    // The runs come in the same order frame after frame: this one's plan is the next one of the last run's, and what it reads first was asked for there.
    if (Plan* const was = s.before; was && was != pl) was->next = {pl, pl->page, pl->pages, pl->pages ? pl->page->p : 0, pl->found, slot};
    s.before = pl;
  }
  const u64 now = Ticks();
  const u64 since = now - pl->ran_at;
  const bool settled = since >= g_settle;  // every first look so far is that old
  // Port 1852: the next run may be prepared (in the off half of the in-run A/B nobody posts and nothing is taken).
  const bool helped = g_helper.load(std::memory_order_relaxed) && Half(690);
  const bool found = helped && pl->ahead.load(std::memory_order_acquire) == 2;
  const bool verifies = g_verify_every && (pl->runs + 1) % g_verify_every == 0;
  u32 odd[kMaxOdd], odds = 0, foreseen = 0;
  const Views views(base);
  bool armed_now = false;
  // 1. The list itself: its pages' cards (and the page's in front), else its words against the copy.
  bool list_ok = list >= 0xA0000000u;
  if (list_ok) {
    const u32 p0 = PhysPage(list), p1 = PhysPage(list + 4 * n - 1);
    const bool front = p0 != 0 && ((list & 0xFFFu) < kSpill || !g_list_front_seldom || !Half(654));
    if (__builtin_expect(front != (pl->list_front != 0), 0)) pl->list_front = front, pl->list_looks = 0;  // (other pages: other sums)
    u32 gen = 0;
    for (u32 p = p0 - front; p <= p1; ++p) {
      if (__builtin_expect(!views.Armed(p), 0)) Cards(base, p).Arm(p), armed_now = true;
      gen += g_gen[p];  // (they only grow: the same sum is the same numbers)
    }
    if (gen != pl->list_gen) pl->list_gen = gen, pl->list_looks = 0;
    list_ok = pl->list_looks == 2;
  }
  // 2. The pages: those to look at.
  Part part[2 * kMaxPages];
  u32 parts = 0, looked = n - pl->loose;
  u32 last = ~1u, last_gen = 0;
  bool last_is = true;
  const bool patient = g_patience && Half(656);
  const u32 turn = pl->turn++;
  // Whether the page is armed from here on; hot: its count. (A page left unarmed has looks 0 from here to the run that arms it: its number does not change,
  // and nobody else's arming goes by unseen.)
  const auto Asked = [&](u32 page, u8& hot) {
    if (__builtin_expect(views.Armed(page), 1)) {
      if (hot) hot = 0;  // (no store where nothing changes: the record's line stays clean)
      return true;
    }
    if (patient && hot >= kPatience && (turn & 7) != 0) return false;
    if (hot < kPatience) ++hot;
    return Cards(base, page).Arm(page), armed_now = true, true;
  };
  AskList ask(pl->ptr, own_words);
  // Port 1852: what the helper found out about the part [from, to) of a page. looks: 2 where all its objects have the values; where some do not, they are stored to
  // below, and the page's proof ends with that. (The verify run looks at such a part whole.)
  const auto Taken = [&](u32 seen, u32 at, u32 from, u32 to, u8& looks) {
    if (seen == 0) looks = 2;
    else if (seen == kNotSeen || verifies) return false;
    else
      for (u32 i = 0; i < seen; ++i) {
        const u32 p = pl->odd[at + i];
        odd[odds++] = p;
        if (own_words) AskFar<C...>(base, p);
      }
    foreseen += to - from - seen;
    return true;
  };
  Page* const ge = pl->page + pl->pages;
  const Found* w = pl->found;
  for (Page* g = pl->page; g != ge; ++g, ++w) {
    const u32 p = g->p;
    const bool is = Asked(p, g->hot);
    if (const u32 gen = g_gen[p]; __builtin_expect(gen != g->gen || !is, 0)) g->gen = gen, g->looks = g->looks_head = 0;
    const Found* const f = found && is && w->gen == g->gen ? w : nullptr;
    if (g->first != g->head) {
      if (p) {
        if (__builtin_expect(last + 1 != p, 0)) {  // (else the page in front was asked a moment ago)
          last_is = Asked(p - 1, g->hot_front);
          last_gen = g_gen[p - 1];
        }
        if (__builtin_expect(!last_is, 0)) g->looks_head = 0;
        if (__builtin_expect(last_gen != g->gen_before, 0)) g->gen_before = last_gen, g->looks_head = 0;
      }
      if (g->looks_head != 2 && !(f && (!p || (last_is && f->gen_front == last_gen)) && Taken(f->head, f->at, g->first, g->head, g->looks_head))) ask(g->first, g->head), part[parts++] = {g->first, g->head, &g->looks_head}, looked += g->head - g->first;
    }
    if (g->looks != 2 && g->head != g->end && !(f && Taken(f->rest, f->at + (f->head == kNotSeen ? 0 : f->head), g->head, g->end, g->looks))) ask(g->head, g->end), part[parts++] = {g->head, g->end, &g->looks}, looked += g->end - g->head;
    last = p, last_gen = g->gen, last_is = is;
  }
  if (armed_now) std::atomic_thread_fence(std::memory_order_seq_cst);  // the bits are out before anything is read
  pl->ran_at = Ticks();
  if (__builtin_expect(!list_ok, 0)) {
    if (std::memcmp(pl->orig, base + REX_RG_HOST(list), size_t(n) * 4) != 0) return Again();
    if (pl->list_looks == 0 || (pl->list_looks == 1 && settled)) ++pl->list_looks;
  }
  // 3. The loop's work on those, page by page.
  u64 tv[kCells];  // (its address goes nowhere, so the values are in registers in the loops)
  [&]<size_t... I>(std::index_sequence<I...>) { ((tv[I] = Turned<C>(v[I])), ...); }(std::make_index_sequence<kCells>{});
  u32 stored = 0;
  if (odds) {
    looked += odds;
    if (!own_words) for (u32 i = 0; i < odds; ++i) AskFar<C...>(base, odd[i]);
    stored = Look<false, true, Ask::kNone, Mark&, C...>(base, odd, odd + odds, tv, mark);
  }
  if (__builtin_expect(ahead != 0, 1)) {
    stored += LookFar<Mark&, C...>(base, pl->ptr, part, part + parts, ahead, settled, tv, mark);
  } else {
    for (u32 i = 0; i < parts; ++i) {
      const u32 made = Look<false, true, Ask::kNear, Mark&, C...>(base, pl->ptr + part[i].first, pl->ptr + part[i].end, tv, mark);
      if (made) *part[i].looks = 0, stored += made;
      else if (*part[i].looks == 0 || settled) ++*part[i].looks;
    }
  }
  stored += Look<false, false, Ask::kNear, Mark&, C...>(base, pl->ptr + pl->loose, pl->ptr + n, tv, mark);
  // 4. What it was worth, and now and then whether it was right.
  if ((Count(s.runs, 1) & 0x3FFF) == 0x3FFF) Tell(s);
  Count(s.objects, n), Count(s.looked, looked);
  if (stored) Count(s.stored, stored);
  if (foreseen) Count(s.foreseen, foreseen);
  pl->looked64 += looked;
  if (++pl->runs64 == 64) {
    if (u64(pl->looked64) * 10 > u64(n) * 64 * 7) pl->rest = 1024;  // seven objects of ten looked at all the same
    pl->runs64 = pl->looked64 = 0;
  }
  if (ahead && pl->next.plan) {  // hints only: a plan is never given back, its pages' records may be (then a line of something else is asked for)
    REX_RG_ASK(pl->next.plan), REX_RG_ASK(static_cast<const u8*>(pl->next.plan) + 64);
    const u8* const q = reinterpret_cast<const u8*>(pl->next.page);
    for (size_t o = 0, z = size_t(pl->next.pages) * sizeof(Page); o < z; o += 64) REX_RG_ASK(q + o);
    const u8* const c = reinterpret_cast<const u8*>(g_gen + pl->next.first);  // (its pages mostly lie one behind another)
    for (size_t o = 0, z = size_t(pl->next.pages) * 4 + 60; o < z; o += 64) REX_RG_ASK(c + o);
    if (const u8* const h = reinterpret_cast<const u8*>(helped ? pl->next.found : nullptr))
      for (size_t o = 0, z = size_t(pl->next.pages) * sizeof(Found); o < z; o += 64) REX_RG_ASK(h + o);
    if (own_words) {
      const u8* const r = static_cast<const u8*>(pl->next.plan);
      for (size_t o = 128; o < offsetof(Plan, odd) + 64; o += 64) REX_RG_ASK(r + o);  // (to the first 16 of `odd`: 13 differ in a run of the hub)
      REX_RG_ASK(&s.plan[pl->next.slot]);
      if (const u32 pages = pl->next.pages)
        for (const u32 p : {pl->next.first, pl->next.first + pages - 1}) {  // the pages' cards, 64 to a line (they are sorted: the second one is not behind the last)
          const Cards k(base, p);
          REX_RG_ASK(k.a), REX_RG_ASK(k.c), REX_RG_ASK(k.e), REX_RG_ASK(k.f);
        }
    }
  }
  if (helped && since >= g_least_period && since <= g_most_period) {  // three quarters of the way to the next run
    const u32 h = g_posts.head.load(std::memory_order_relaxed);
    if (h - g_posts.tail.load(std::memory_order_acquire) < Posts::kMost) {
      pl->foresee = &Foresee<C...>;
      g_posts.base.store(base, std::memory_order_relaxed);
      g_posts.post[h % Posts::kMost] = {pl, now + since / 4 * 3};
      g_posts.head.store(h + 1, std::memory_order_release);
    }
  }
  if (__builtin_expect(g_verify_every && ++pl->runs % g_verify_every == 0, 0)) return !Verify<Mark, C...>(base, s, *pl, v, mark);
  return true;
}
}  // namespace rex::reset_guard

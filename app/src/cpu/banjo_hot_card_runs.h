// Game-code idea 4 (2026-12-09): the store-card runs (port 74, sasrt-nx's idea 39) in their own header, so the
// hand-picked copies (banjo_hot_guest.cpp) take them too, not the bulk shards alone. Included by banjo_hot_prelude.h
// and by banjo_hot_guest.cpp before the copies; acts only with SASRT_HOT_CARD_RUNS and copies written with the runs.
#pragma once

#include "renut_pch.h"

#if defined(SASRT_HOT_CARD_RUNS) && defined(REX_CARD_RUNS_GENERATED) && !defined(REX_STORE_CARDS_OFF)
#if defined(__SWITCH__)
extern "C" unsigned char rex_card_groups[];  // port 655: the card groups (rex/system/xmemory.h), the Switch's only
#endif
#undef REX_CARD
#undef REX_CARD_RUN_DECL
#undef REX_CARD_FLUSH
#undef REX_GUEST_CAS_C
#if !defined(BLUR_CARD_RUN_ALL_PAGES)
// blur-nx (2026-11-11, CPU batch 1: docs/vector-store-ideas.md VS-11 and VS-12). The
// run's page is marked as before (when the run moves on, and at a flush: after its stores), but
// - only a page whose card Renut reads: the views it checks (draw.cpp's PhysicalOf: 0xA0000000 and up, and
//   0x7F000000-0x7FFFFFFF) and the page in front of each (Renut counts a page as written when the page before it is:
//   an unaligned store into a view's first page marks the page in front), so 0x9FFFF-0xFFFFF and 0x7EFFF-0x7FFFF;
//   the cards of other pages are never read (Blur's audio and object data, the heap's virtual views);
// - the card byte only written when it is not zero yet: a zero card is the result either way, and the card lines
//   (64 cards each) stay shared between the cores instead of moving at every page change of every thread;
// - "no run" is 0x100000, outside the 20-bit pages: port 74's 0xFFFFF was also the top page of the 0xE0000000 view,
//   whose run was then never marked.
// BLUR_CARD_RUN_ALL_PAGES (compile time): port 74's macros as they were.
// renut-ultimate (2026-12-09, game-code idea 55; docs/game-code-ideas.md): "no run" is page 0 (guest addresses below
// 0x1000: no view Renut reads, so its card is never marked either way, and a store there needs no mark), and the test
// of a page Renut reads is page > 0x9FFFE || page - 0x7EFFF <= 0x1000: pages are 20 bits, so the first range needs no
// upper bound (with 0x100000 as "no run" it did). Two instructions fewer at each mark (sub, sub, cmp, ccmp, b where
// there were four subs); the same pages over all 2^20 (tools/tests/card_range_test.py). CMake
// RENUT_CARD_RANGE_ONE_COMPARE=OFF (REX_CARD_RANGE_PLAIN): 0x100000 and both bounds, as before.
#if !defined(REX_CARD_RANGE_PLAIN)
#define REX_CARD_NO_RUN 0u
[[gnu::always_inline]] static inline bool rex_card_page_read_(u32 page) {
  return page > 0x9FFFEu || page - 0x7EFFFu <= 0x1000u;
}
#else
#define REX_CARD_NO_RUN 0x100000u
[[gnu::always_inline]] static inline bool rex_card_page_read_(u32 page) {
  return page - 0x9FFFFu <= 0x60000u || page - 0x7EFFFu <= 0x1000u;
}
#endif
[[gnu::always_inline]] static inline void rex_card_mark_(uint8_t* base, u32 page) {
  // blur-nx (2026-11-13, #38 / #66's census, PC only): 26 the copies' flushes with a run pending (the 16:05 census
  // counted every flush, an empty one too), 33 of them on a page Renut reads, 34 of those that wrote the card.
  REX_NX_CENSUS_IF(page != REX_CARD_NO_RUN, 26);
  if (rex_card_page_read_(page)) {
    u8* const card = (u8*)(base + page);
    REX_NX_CENSUS(33);
    REX_NX_CENSUS_IF(*card != 0, 34);
#if defined(SSASR_CARD_ASM_STORE) && defined(__aarch64__)
    // ssasr-nx (2026-11-27, loads batch L101): the card byte read (volatile: Renut sets it again from another thread)
    // and cleared outside the compiler's view of guest memory. Written as a plain byte store through base, a card mark
    // is a char store the compiler must take as changing any guest word, so every guest value it held in a register
    // was loaded again after each one (a function's first store to a new page). The store is the same instruction
    // (strb wzr); only what the compiler assumes about the other memory changes.
    // pgr4-nx (2026-12-08, the card groups; rex/system/xmemory.h): the line's group zeroed after the card, behind a
    // store barrier.
#if defined(__SWITCH__)
    if (*(volatile const u8*)card)
      __asm__ volatile("strb wzr, [%0]\n\tdmb ishst\n\tstrb wzr, [%1]" : : "r"(card), "r"(rex_card_groups + (page >> 6)));
#else
    if (*(volatile const u8*)card) __asm__ volatile("strb wzr, [%0]" : : "r"(card));
#endif
#else
    if (*card) {
#if defined(__SWITCH__) && !defined(REX_CARD_GROUP_PLAIN_ASM)
      // renut-ultimate (2026-12-09, game-code idea 65; docs/game-code-ideas.md): the group's byte stored through the
      // groups' base and its index (strb wzr, [xg, xi]: no add for its address), and the card's zero ordered before the
      // barrier by a volatile store (GCC keeps volatile stores and volatile asm in program order) instead of an "m"
      // operand, whose address GCC built in a register of its own. Two instructions fewer at each mark; the same stores in
      // the same order. REX_CARD_GROUP_PLAIN_ASM (CMake RENUT_CARD_GROUP_INDEXED=OFF): as before.
      *(volatile u8*)card = 0;
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%0, %1]" : : "r"(rex_card_groups), "r"((uintptr_t)(page >> 6)));
#else
      *card = 0;
#if defined(__SWITCH__)  // port 655: the Switch's only
      // pgr4-nx (the card groups): see renut_pch.h's rex_card_gen_.
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%1]" : : "m"(*card), "r"(rex_card_groups + (page >> 6)));
#endif
#endif
    }
#endif
  }
}
#ifndef REX_CARD_WINDOW_CHECK
#if defined(REX_CARD_WINDOW_LOOK)  // (RENUT_LATE_FORMS_CHECK: does a store go where idea 234's test does not look?)
extern "C" void RexCardWindowStore(unsigned ea) noexcept;
#define REX_CARD_WINDOW_CHECK(ea) ((void)(((u32)(ea) >> 24) == 0x7Fu ? RexCardWindowStore(ea) : (void)0))
#else
#define REX_CARD_WINDOW_CHECK(ea) ((void)0)
#endif
#endif
#if defined(REX_CARD_DIRECT)
// renut-ultimate (2026-12-13, game-code idea 160; docs/game-code-ideas.md): no run. Each store (or group of stores,
// tools/card_groups.py) tests its own address: one compare tells the addresses whose cards Renut never reads (below
// 0x7F000000: the heap's virtual views, the stacks), and only for the others is the card read, and cleared when it is set.
// The run kept a page in a register, compared it at every store, tested the old page's range and card whenever the page
// changed, and did the same at every call, return and fence (a flush). Counted on the console (Beautiful Katamari, the
// release build, 24 minutes): 8.2 G range tests for 14 G stores, seven in ten of them on a page whose card is never read,
// 11.4 % of the game code's instructions in all. Nothing is pending here, so calls and returns do nothing, and the
// compiler moves the compare of an address that does not change out of a loop. The same cards are cleared, each after its
// store and before anything that can let another thread see it. The image's pages (0x80000000-0x9FFFFFFF) pass the
// compare too: their cards are zero and stay zero. Page 0x7EFFF (the last of the 64 KB-page heap) was marked for a store
// that runs over into 0x7F000000, the device registers: no game's store does. CMake RENUT_CARD_DIRECT=OFF: the runs.
[[gnu::always_inline]] static inline void rex_card_direct_(uint8_t* base, u32 ea) {
  // The page as 64 bits (game-code idea 195): GCC keeps one shift for the compare (cmp w, #0x7f, lsl #12: no constant in a
  // register) and for both uses of the card; from ea itself it made the shift twice and 0x7EFFFFFF at each store.
#if defined(REX_CARD_STRAIGHT)
  // Game-code idea 262 (2026-12-14): no test in front, the card itself is the test: lsr, ldrb, cbnz in a straight line. The
  // test was meant to spare most stores the card's load, but a game's heap lies in physical memory (Katamari: 76 % of the
  // main thread's accesses at 0xA0000000 and up, 9 % in the image, sampled on the console), and GCC takes "below zero" for
  // unlikely: the load and its branch stood at the function's far end, two taken branches and another line of code at nearly
  // every store. Exact: the cards of all other pages are in the same committed megabyte, zero, and stay zero (a page below
  // 0x7F000000 is never asked about), so nothing is marked there, as before. CMake RENUT_CARD_STRAIGHT=OFF: the tests below.
  {
    const uint64_t page = uint64_t(ea) >> 12;
#elif defined(REX_CARD_BIT_TEST)
  // Game-code idea 234 (2026-12-14): the sign bit alone, one tbz where there were a shift and a compare in front of the
  // branch. Left out by it: 0x7F000000-0x7FFFFFFF, the device registers' window (its 16 MB alias physical memory). In the
  // recordings of two games (Beautiful Katamari, Project Gotham Racing 4: 130 million stores) not one goes there; a PC
  // build counts them (REX_CARD_WINDOW_CHECK). CMake RENUT_CARD_BIT_TEST=OFF: the compare, with the window.
  REX_CARD_WINDOW_CHECK(ea);
  if (int32_t(ea) < 0) {
    const uint64_t page = uint64_t(ea) >> 12;
#else
  const uint64_t page = uint64_t(ea) >> 12;
  if (page >= 0x7F000u) {
#endif
    u8* const card = (u8*)(base + page);
    if (__builtin_expect_with_probability(*(volatile const u8*)card != 0, 0, 0.999)) {
#if defined(__SWITCH__)
#if defined(REX_QUIET_CARDS)  // game-code idea 245: RexQuietCardMark (sdk/src/core/quiet_calls_switch.cpp)
      __asm__ volatile("bl RexCardMarkBl_%w0" : : "r"(ea), "m"(*(const unsigned char(*)[])base) : "x16", "x30");  // x16: a far branch's veneer (port 1541)
#else
      *(volatile u8*)card = 0;
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%0, %1]" : : "r"(rex_card_groups), "r"((uintptr_t)(ea >> 18)));
#endif
#else
      *card = 0;
#endif
    }
  }
}
#define REX_CARD_RUN_DECL [[maybe_unused]] u32 rex_card_run = REX_CARD_NO_RUN;
#define REX_CARD(ea) rex_card_direct_(base, (u32)(ea))
#if defined(REX_CARD_ASM1)  // Batch 9, idea 842 (generated/renut_pch.h, codegen_batch9.py's i842i): a card's look as one asm statement, the rare mark behind the
#undef REX_CARD             // function's end. The same look and the same mark; without that rule's macro (RENUT_CODEGEN_BATCH9_OFF=i842i) the lines above.
#define REX_CARD(ea) ({ REX_CARD_ASM1(ea); (void)0; })
#endif
#define REX_CARD_FLUSH() ((void)0)
// Port 1291, idea 3504 (2026-12-27): an interlocked add and its card: one branch for both seldom ways, the card looked at behind the
// store as every plain store does it (port 1286). REX_INTERLOCKED_CARD_APART: the two questions one after the other.
// The acquire forms say "memory" (port 1036): the compiler, too, must not lift an access that stands behind the loop.
#if defined(REX_INTERLOCKED) && defined(__SWITCH__) && defined(REX_CARD_STRAIGHT) && defined(REX_QUIET_CARDS) && !defined(REX_INTERLOCKED_SUM_AGAIN) && !defined(REX_INTERLOCKED_CARD_APART)
#define REX_ILC_MEMORY_ , "memory"
#define REX_ILC_ASM_(LOAD, OP, ...)                                                                                     \
  __asm__ __volatile__("prfm pstl1keep, %4\n1:\t" LOAD " %w0, %4\n\trev %w0, %w0\n\t" OP " %x1, %x0, %x5\n\trev %w2, %w1\n\t" \
                       "stxr %w3, %w2, %4\n\tlsr %w2, %w6, #12\n\tldrb %w2, [%x7, %x2]\n\torr %w3, %w3, %w2, lsl #1\n\tcbnz %w3, 8f\n9:\n" \
                       ".subsection 1\n8:\ttbz %w3, #0, 6f\n\tb 1b\n6:\tbl RexCardMarkBl_%w6\n\tb 9b\n\t.previous"                                            \
                       : "=&r"(out.before), "=&r"(out.sum), "=&r"(stored), "=&r"(failed), "+Q"(*p)                       \
                       : "rI"(k), "r"(ea), "r"(base), "m"(*(const unsigned char(*)[])base) : "x16", "x30" __VA_ARGS__)
template <bool kAcquire, bool kSub>
[[gnu::always_inline]] inline rex::ppc::InterlockedPair RexInterlockedAddCard(uint8_t* base, uint32_t ea, uint32_t* p, uint64_t k) {
  rex::ppc::InterlockedPair out;
  uint32_t stored, failed;
  if constexpr (kAcquire && kSub) REX_ILC_ASM_("ldaxr", "sub", REX_ILC_MEMORY_);
  else if constexpr (kAcquire) REX_ILC_ASM_("ldaxr", "add", REX_ILC_MEMORY_);
  else if constexpr (kSub) REX_ILC_ASM_("ldxr", "sub");
  else REX_ILC_ASM_("ldxr", "add");
  return out;
}
#undef REX_ILC_ASM_
#undef REX_ILC_MEMORY_
#undef REX_INTERLOCKED_ADD
#define REX_INTERLOCKED_ADD(T, S, RES, EA, K, CARD)                                                                     \
  do {                                                                                                                  \
    const uint32_t rex_il_ea_ = (EA);                                                                                   \
    const int64_t rex_il_k_ = (int64_t)(K);                                                                             \
    uint32_t* const rex_il_p_ = reinterpret_cast<uint32_t*>(REX_RAW_ADDR(rex_il_ea_));                                  \
    const rex::ppc::InterlockedPair rex_il_o_ =                                                                         \
        __builtin_constant_p(rex_il_k_) && rex_il_k_ < 0                                                                \
            ? RexInterlockedAddCard<REX_INTERLOCKED_ACQUIRE_, true>(base, rex_il_ea_, rex_il_p_, (uint64_t)-rex_il_k_)  \
            : RexInterlockedAddCard<REX_INTERLOCKED_ACQUIRE_, false>(base, rex_il_ea_, rex_il_p_, (uint64_t)rex_il_k_); \
    (RES).u32 = __builtin_bswap32((uint32_t)rex_il_o_.before);                                                          \
    (T).u64 = rex_il_o_.before;                                                                                         \
    (S).u64 = rex_il_o_.sum;                                                                                            \
    (void)(RES);                                                                                                        \
  } while (0)
#endif
// Port 1286 (2026-12-27): a store first, then its page's card (tools/card_order.py says why). RENUT_CARD_BEFORE_CAS: the old order.
#ifndef REX_CAS_AND_CARD
#if defined(RENUT_CARD_BEFORE_CAS)
#define REX_CAS_AND_CARD(card, cas) ((card), (cas))
#else
#define REX_CAS_AND_CARD(card, cas) ({ const bool rex_cas_ok_ = (cas); (void)(card); rex_cas_ok_; })
#endif
#endif
#if defined(REX_CARD_BIT_TEST)  // game-code idea 247: a compare-and-swap's card by the same short test (it had both ranges' tests)
#define REX_GUEST_CAS_C(ea, p, e, d) REX_CAS_AND_CARD(rex_card_direct_(base, (u32)(ea)), REX_GUEST_CAS(p, e, d))
#else
#define REX_GUEST_CAS_C(ea, p, e, d) REX_CAS_AND_CARD(rex_card_mark_(base, ((u32)(ea)) >> 12), REX_GUEST_CAS(p, e, d))
#endif
#else
#define REX_CARD_RUN_DECL [[maybe_unused]] u32 rex_card_run = REX_CARD_NO_RUN;
// renut-ultimate (2026-12-09, game-code idea 70; docs/game-code-ideas.md): the mark called out of line and cold, and a
// flush with no run pending one test. Each store's run change and each flush (before every real call, fence and
// return) held a whole mark inline (the page test, the card's load and branch, the group's barrier and store), also
// where nothing had been stored since the last flush; now that is a compare of the run with "no run", and the mark a
// call on the rare path (the copies' proxy: 12.6 % fewer weighted instructions; with the page test inline as well, 9 %
// more again). A compare-and-swap keeps its own page's mark inline (below): the busiest copy of the PGO run makes two
// per call. The same pages and marks. Port 709 (2026-12-11, the console): inline by default (the cold call ran at nearly
// every flush); CMake RENUT_CARD_MARK_OUTLINE=ON (REX_CARD_MARK_COLD): the out-of-line cold call.
#if defined(REX_CARD_MARK_COLD)
[[gnu::noinline, gnu::cold]] static void rex_card_mark_cold_(uint8_t* base, u32 page) { rex_card_mark_(base, page); }
#define REX_CARD_MARK_PENDING_(run) \
  ((run) != REX_CARD_NO_RUN ? rex_card_mark_cold_(base, (run)) : (void)0)
#else
#define REX_CARD_MARK_PENDING_(run) rex_card_mark_(base, (run))
#endif
#if defined(__aarch64__) && !defined(REX_CARD_RUN_PLAIN_COMPARE)
// renut-ultimate (2026-12-09, game-code idea 10; docs/game-code-ideas.md): a store's run test is the compare and its
// branch, the page shift folded into the compare (cmp wRun, wEa, lsr #12), where the shift, compare and branch were
// three instructions: GCC kept the page apart because the page change used it again, so the change works it out again
// in an asm GCC cannot merge with the compare's shift. The change itself is unlikely (__builtin_expect): a store to the
// run's page falls through, and the mark goes out of line. The same pages and marks. CMake RENUT_CARD_RUN_COMPARE=OFF
// (REX_CARD_RUN_PLAIN_COMPARE): the form below.
[[gnu::always_inline]] static inline u32 rex_card_page_apart_(u32 ea) {
  u32 page;
  __asm__("lsr %w0, %w1, #12" : "=r"(page) : "r"(ea));
  return page;
}
#define REX_CARD(ea)                                                                                      \
  ((void)(__builtin_expect((((u32)(ea)) >> 12) != rex_card_run, 0)                                        \
              ? (REX_CARD_MARK_PENDING_(rex_card_run), rex_card_run = rex_card_page_apart_((u32)(ea)), 0)  \
              : 0))
#else
#define REX_CARD(ea)                                                                                      \
  ((void)((((u32)(ea)) >> 12) != rex_card_run                                                            \
              ? (REX_CARD_MARK_PENDING_(rex_card_run), rex_card_run = ((u32)(ea)) >> 12, 0)                \
              : 0))
#endif
#define REX_CARD_FLUSH() ((void)(REX_CARD_MARK_PENDING_(rex_card_run), rex_card_run = REX_CARD_NO_RUN))
// Port 655 (the base's audit of pgr4-nx's card groups): a compare-and-swap's own page through rex_card_mark_ too, which
// zeroes its group with the card. It wrote the card alone (the form below), so with renut_card_groups a page a guest
// compare-and-swap of the bulk copies wrote kept its group set and read as clean. rex_card_mark_ marks only the pages
// whose cards Renut reads, as every other card of these copies: exact for those, the others are never read.
#define REX_GUEST_CAS_C(ea, p, e, d) \
  (REX_CARD_FLUSH(), rex_card_mark_(base, ((u32)(ea)) >> 12), REX_GUEST_CAS(p, e, d))
#endif  // REX_CARD_DIRECT
#else
#define REX_CARD_RUN_DECL [[maybe_unused]] u32 rex_card_run = 0xFFFFFu;
#define REX_CARD(ea)                                                                                      \
  ((void)((((u32)(ea)) >> 12) != rex_card_run                                                            \
              ? ((rex_card_run != 0xFFFFFu ? (void)(*(u8*)(base + rex_card_run) = 0) : (void)0),          \
                 rex_card_run = ((u32)(ea)) >> 12, 0)                                                     \
              : 0))
#define REX_CARD_FLUSH() \
  ((void)(rex_card_run != 0xFFFFFu ? (*(u8*)(base + rex_card_run) = 0, rex_card_run = 0xFFFFFu, 0) : 0))
// BLUR_CARD_RUN_ALL_PAGES (port 74's forms): every card alone, no group (renut_card_groups stays off: banjo_hot_guest.cpp).
#define REX_GUEST_CAS_C(ea, p, e, d) \
  (REX_CARD_FLUSH(), (void)(*(u8*)(base + (((u32)(ea)) >> 12)) = 0), REX_GUEST_CAS(p, e, d))
#endif
#endif
// Batch 10, idea 5477 (2026-12-27; tools/card_pairs.py): the cards of two bytes of one pointer, or of a store group's first and last byte (n < 4096 behind it: the same page or the next), which lie side by side: one halfword is looked at.
// Is either set (the next page's may be, though both bytes lie in front of it), the two looks are made one after the other, as they stood.
#if defined(REX_CARD_ASM1)
#define REX_CARD_PAIR(ea, n) __asm__ __volatile__(".subsection 1\n8:\tlsr w16, %w0, #12\n\tldrb w16, [%x1, x16]\n\tcbz w16, 7f\n\tadr x17, 7f\n\tb RexQuietCardMark_%w0\n" \
  "7:\tadd %x0, %x0, %2\n\tlsr w16, %w0, #12\n\tldrb w16, [%x1, x16]\n\tcbz w16, 6f\n\tadr x17, 6f\n\tb RexQuietCardMark_%w0\n6:\tsub %x0, %x0, %2\n\tb 9f\n\t.previous\n" \
  "\tlsr w16, %w0, #12\n\tldrh w16, [%x1, x16]\n\tcbnz w16, 8b\n9:" : : "r"((u32)(ea)), "r"(base), "I"(n), "m"(*(const unsigned char(*)[])base) : "x16", "x17")
#elif defined(REX_CARD_STRAIGHT) && defined(__SWITCH__) && defined(__aarch64__)
typedef uint16_t __attribute__((aligned(1), may_alias)) rex_card_two_;
#define REX_CARD_PAIR(ea, n) do { const u32 rex_cp_ = (u32)(ea); if (__builtin_expect_with_probability(*(volatile const rex_card_two_*)(base + (uint64_t(rex_cp_) >> 12)) != 0, 0, 0.999)) { REX_CARD(rex_cp_); REX_CARD(rex_cp_ + (n)); } } while (0)
#else
#define REX_CARD_PAIR(ea, n) do { REX_CARD(ea); REX_CARD((u32)(ea) + (n)); } while (0)
#endif

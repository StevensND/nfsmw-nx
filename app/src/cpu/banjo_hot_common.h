// banjo-nx - native replacements of hot guest functions: shared definitions.
//
// The mechanism is sa2-nx's (app/src/cpu/sa2_hot_common.h, GPL-3.0, itself from masseffect-nx's me_hot_common.h): a
// "hot hook" replaces one recompiled guest function (sub_X) by a native version with the same observable behaviour,
// under its own key, checked against the recompiled original by a guard (banjo_hot_guest.cpp).
//
// Banjo's natives are "localized copies" written by tools/localize_native.py into app/generated/hot/n_<id>.h: the
// recompiled function's own statements with its context registers in C++ locals. What is different from sa2-nx: the
// guard learns the guest memory a call writes from a WRITE LOG instead of a hand-written list per function. Every copy
// exists a second time with each guest store recorded first (address, length, the bytes it replaces), and so do the
// original statements; the two policies below select the form at compile time.
//
// What "exact" means here: every guest byte the original writes, every register it leaves in the context (all of
// them are compared: a copy writes back exactly the registers its original changes) and the host's flush mode.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/platform.h>
#include <rex/system/xmemory.h>  // banjo-nx (2026-10-19): rex::memory::MarkStoreCardsAt
#include <rex/ppc/context.h>

// renut-ultimate (2026-12-09, game-code idea 18; docs/game-code-ideas.md): the globals the machine copies read on their
// hot paths, declared hidden on the Switch. The NRO is one static executable, but -fPIE has GCC reach an extern variable
// through the GOT (adrp, a load of its address, then the load itself); hidden, it is adrp + add (or the load's own
// offset): one dependent load fewer at each site. The same variables, the same values: only how their address is
// found changes. A redeclaration (GCC keeps the hidden visibility whichever declaration comes first). CMake
// RENUT_GOT_FREE_GLOBALS=OFF (REX_GLOBALS_VIA_GOT): through the GOT as before.
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(REX_GLOBALS_VIA_GOT)
extern "C" __attribute__((visibility("hidden"))) unsigned char rex_card_groups[];
extern "C" __attribute__((visibility("hidden"))) unsigned char g_rex_atomic_legacy_barrier;
extern "C" __attribute__((visibility("hidden"))) unsigned char g_rex_guest_cas_seq_cst;
extern "C" __attribute__((visibility("hidden"))) unsigned char g_rex_site_cache_dirty;
// (rex/system/xmemory.h declares the card groups inside rex::memory: an extern "C" declaration in a namespace is a
// declaration of its own for GCC's visibility, so its uses (xmemory.h's range marks, CardPage below) kept the GOT until
// it was redeclared there too: 354 GOT loads of rex_card_groups in one shard.)
namespace rex::memory {
extern "C" __attribute__((visibility("hidden"))) u8 rex_card_groups[0x4000];
}
#if !defined(SSASR_NO_AB)  // port 2027
namespace banjo::renut_gpu {
extern __attribute__((visibility("hidden"))) std::atomic<int> g_ab_off;
}
#endif
namespace banjo::hand {
extern __attribute__((visibility("hidden"))) uint8_t g_state[];
}
#endif

namespace banjo::hand {
// banjo_hot_count: one call of a hand-written native (hot/banjo_hand_natives.h) with its size (banjo_hot_guest.cpp).
void Count(uint32_t which, uint32_t n);
}  // namespace banjo::hand

namespace banjo::hot {

// Registers the guard leaves out of its compare for one hook: those a hand-written native in the hook's copy leaves
// as it found them where the original changes them (tools/localize_native.py writes one per header, all zero for a
// copy without such a native). Bit n = register n; vr[0] = v0..v63, vr[1] = v64..v127; cr bit n = crn.
struct RegSkip {
  uint32_t gpr;
  uint32_t fpr;
  uint64_t vr[2];
  uint8_t cr;
  bool ctr;
  bool xer;
};

// Guest memory with the generated code's addressing (the +0x1000 physical-range offset of the Windows host).
inline uint32_t PhysOff(uint32_t a) {
#if REX_PLATFORM_WIN32 || (REX_PLATFORM_MAC && REX_ARCH_ARM64)
  return a >= 0xE0000000u ? 0x1000u : 0u;
#else
  (void)a;
  return 0u;
#endif
}
inline uint8_t* Raw(uint8_t* base, uint32_t a) { return base + a + PhysOff(a); }

// A stretch of guest memory.
struct Region {
  uint32_t addr;
  uint32_t len;
};

// A piece of guest code a copy was made from (tools/localize_native.py writes the list and its hash).
struct CodeRange {
  uint32_t address;
  uint32_t bytes;
};

// The guest stores of one logged run, in order: where, how many bytes (1..16) and what was there.
struct WriteLog {
  struct Entry {
    uint32_t addr;
    uint32_t len;
    uint8_t old[16];
  };
  static constexpr uint32_t kMaxEntries = 1u << 22;  // 96 MB: a call that stores more is not compared
  Entry* entries = nullptr;
  uint32_t count = 0;
  uint32_t capacity = 0;
  uint8_t* base = nullptr;
  bool stopped = false;   // the run reached a call it cannot repeat, or the log is full: it wrote nothing after that
  bool overflow = false;  // ... the second case

  void Reset(uint8_t* guest_base) {
    base = guest_base;
    count = 0;
    stopped = overflow = false;
  }
  bool Grow();  // banjo_hot_guest.cpp
  // Records the bytes a store is about to replace. false: the store must not happen (the run is over).
  bool Note(uint32_t addr, uint32_t len) {
    if (stopped) [[unlikely]] return false;
    while (len) {
      const uint32_t n = len > 16 ? 16 : len;
      if (count == capacity && !Grow()) [[unlikely]] {
        stopped = overflow = true;
        return false;
      }
      Entry& e = entries[count++];
      e.addr = addr;
      e.len = n;
      std::memcpy(e.old, Raw(base, addr), n);
      addr += n;
      len -= n;
    }
    return true;
  }
  // Puts back what the run replaced, newest store first.
  void RollBack() {
    for (uint32_t i = count; i-- > 0;) std::memcpy(Raw(base, entries[i].addr), entries[i].old, entries[i].len);
  }
};

// banjo-nx (2026-10-19): a range a hand-written native writes (outside the stack) marks its store cards, as the guest
// code's stores would (rex/system/xmemory.h; Renut proves its cached vertex and index copies by them).
// blur-nx (2026-11-13, M-22 of docs/cpu-moonshots-50-1113.md): a range of one or two pages (nearly every native store)
// marks as the copies' own stores do (banjo_hot_prelude.h's rex_card_mark_, VS-11/VS-12): only the pages whose card
// Renut reads (the views it checks and the page in front of each), the card byte written only when it is not zero yet.
// MarkStoreCardsAt's page loop became a memset call (the copies held at least 136 card-range `bl memset`s, about
// 0.5 ms a frame, mostly in the job-queue and audio copies the hand natives are inlined into). Exact for every card
// Renut reads (the other cards are never read); a longer range marks as before. BLUR_CARD_RUN_ALL_PAGES: as before.
#if !defined(BLUR_CARD_RUN_ALL_PAGES)
[[gnu::always_inline]] inline void CardPage(uint8_t* base, uint32_t page) {
#if defined(REX_CARD_BIT_TEST)  // game-code ideas 234 and 251: the short test and the shared routine, as the copies' own stores
#if defined(REX_CARD_STRAIGHT)  // idea 262 (banjo_hot_card_runs.h): the card itself is the test
  {
#else
  if (page >= 0x80000u) {
#endif
    uint8_t* const card = base + page;
    if (__builtin_expect_with_probability(*(volatile const uint8_t*)card != 0, 0, 0.999)) {
#if defined(__SWITCH__) && defined(REX_QUIET_CARDS)
      __asm__ volatile("bl RexCardMarkBl_%w0" : : "r"(page << 12), "m"(*(const unsigned char(*)[])base) : "x16", "x30");  // x16: a far branch's veneer (port 1541)
#else
      *(volatile uint8_t*)card = 0;
#if defined(__SWITCH__)
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%0, %1]" : : "r"(rex::memory::rex_card_groups), "r"((uintptr_t)(page >> 6)));
#endif
#endif
    }
  }
  return;
#endif
#if !defined(REX_CARD_RANGE_PLAIN)  // game-code idea 55: pages are 20 bits here (Card's first / last)
  if (page > 0x9FFFEu || page - 0x7EFFFu <= 0x1000u) {
#else
  if (page - 0x9FFFFu <= 0x60000u || page - 0x7EFFFu <= 0x1000u) {
#endif
    uint8_t* const card = base + page;
    if (*card) {
      // pgr4-nx (2026-12-08, the card groups; rex/system/xmemory.h): the line's group zeroed after the card, behind a
      // store barrier (renut_pch.h's rex_card_gen_).
#if defined(__SWITCH__) && !defined(REX_CARD_GROUP_PLAIN_ASM)  // game-code idea 65 (banjo_hot_card_runs.h)
      *(volatile uint8_t*)card = 0;
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%0, %1]"
                       : : "r"(rex::memory::rex_card_groups), "r"((uintptr_t)(page >> 6)));
#else
      *card = 0;
#if defined(__SWITCH__)  // port 655: the Switch's only (rex/system/xmemory.h)
      __asm__ volatile("dmb ishst\n\tstrb wzr, [%1]" : : "m"(*card), "r"(rex::memory::rex_card_groups + (page >> 6)));
#endif
#endif
    }
  }
}
// Port 1291, idea 3817: a range on one page has one card; the rest (two pages, many, the wrap) in one place.
[[gnu::noinline, gnu::cold]] static void CardPages(uint8_t* base, uint32_t addr, uint32_t len) {
  const uint64_t end = uint64_t(addr) + len - 1;
  const uint32_t first = addr >> 12;
  const uint32_t last = end > 0xFFFFFFFFull ? 0xFFFFFu : uint32_t(end >> 12);
  // Game-code idea 265 (2026-12-14): which way is the usual one is said here: GCC guessed even odds and put the first page's card at the
  // function's far end in places (0.7 % of the game threads' samples on the Switch stood at the first instruction there).
  if (__builtin_expect_with_probability(last - first <= 1, 1, 0.999)) {
    CardPage(base, first);
    if (__builtin_expect_with_probability(last != first, 0, 0.98)) CardPage(base, last);
    return;
  }
#if defined(__SWITCH__) && defined(REX_QUIET_CARDS)  // port 1291, idea 3507: quiet_calls_switch.cpp keeps every register
  register uint8_t* rex_r0_ __asm__("x0") = base;
  register uint32_t rex_r1_ __asm__("w1") = first;
  register uint32_t rex_r2_ __asm__("w2") = last;
  __asm__ volatile("bl RexQuietCardRange" : : "r"(rex_r0_), "r"(rex_r1_), "r"(rex_r2_), "m"(*(const unsigned char(*)[])base) : "x16", "x17", "x30", "cc");
#else
  rex::memory::MarkStoreCardsAt(base, addr, len);
#endif
}
[[gnu::always_inline]] inline void Card(uint8_t* base, uint32_t addr, uint32_t len) {
  if (!len) return;
  if (!__builtin_constant_p(len) || len > 4096) {
    if (__builtin_expect((addr & 0xFFFu) + uint64_t(len) <= 0x1000u, 1)) CardPage(base, addr >> 12);
    else CardPages(base, addr, len);
    return;
  }
  // A constant of at most 4,096 bytes: two pages at most, the second one seldom.
  const uint64_t end = uint64_t(addr) + len - 1;
  const uint32_t first = addr >> 12;
  const uint32_t last = end > 0xFFFFFFFFull ? 0xFFFFFu : uint32_t(end >> 12);
  CardPage(base, first);
  if (__builtin_expect_with_probability(last != first, 0, 0.98)) CardPage(base, last);
}
#else
[[gnu::always_inline]] inline void Card(uint8_t* base, uint32_t addr, uint32_t len) {
  rex::memory::MarkStoreCardsAt(base, addr, len);
}
#endif

// The copy that runs: nothing is recorded, nothing stops it. Every member folds to a constant.
struct Fast {
  [[gnu::always_inline]] constexpr bool Note(uint32_t, uint32_t) const { return true; }
  [[gnu::always_inline]] constexpr bool Stopped() const { return false; }
  [[gnu::always_inline]] constexpr bool Open() const { return false; }
  [[gnu::always_inline]] constexpr void Hit(uint32_t) const {}
  [[gnu::always_inline]] constexpr void Hand(uint32_t, uint32_t) const {}
};

// The guard's form: every store recorded first; a call outside the copy ends the run before it is made.
struct Logged {
  WriteLog& log;
  bool Note(uint32_t addr, uint32_t len) { return log.Note(addr, len); }
  bool Stopped() const { return log.stopped; }
  bool Open() {
    log.stopped = true;
    return true;
  }
  [[gnu::always_inline]] constexpr void Hit(uint32_t) const {}
  [[gnu::always_inline]] constexpr void Hand(uint32_t, uint32_t) const {}
};

// The measuring form (banjo_hot_count): the copy as it runs, counting how often each straight run of statements
// ("block") is entered. tools/hot_arm_compare.py multiplies the counts by the AArch64 instructions of each block, of
// the copy and of the original: the nearest thing to a console measurement that a PC run can give.
struct Counting {
  std::atomic<uint64_t>* hits;
  [[gnu::always_inline]] constexpr bool Note(uint32_t, uint32_t) const { return true; }
  [[gnu::always_inline]] constexpr bool Stopped() const { return false; }
  [[gnu::always_inline]] constexpr bool Open() const { return false; }
  void Hit(uint32_t block) { hits[block].fetch_add(1, std::memory_order_relaxed); }
  void Hand(uint32_t which, uint32_t n) { ::banjo::hand::Count(which, n); }
};

// ssasr-nx (2026-11-26, batch 4 row 11): the redundancy census of the copies (REX_SSASR_MEMO_CENSUS, a PC census
// build; tools/ssasr_memo_census.py puts REX_SSASR_MEMO_NOTE(addr) at the top of every copy's running form). Each copy
// hashes its argument registers (r3-r10, f1-f8) at entry and counts the calls whose hash is one of its last eight:
// the most a memo keyed by the arguments could skip (an upper bound: memory the function reads can differ).
struct MemoSite {
  uint32_t addr = 0;
  std::atomic<uint64_t> calls{0}, repeats{0};
  uint64_t recent[8] = {};
  uint32_t next = 0;
  MemoSite* link = nullptr;
};
void MemoRegister(MemoSite* site, uint32_t addr);
[[gnu::always_inline]] inline void MemoNote(MemoSite& site, uint32_t addr, const PPCContext& ctx) {
  if (site.addr == 0) [[unlikely]] MemoRegister(&site, addr);
  uint64_t h = 0x9E3779B97F4A7C15ull;
  const uint64_t words[] = {ctx.r3.u64, ctx.r4.u64, ctx.r5.u64, ctx.r6.u64, ctx.r7.u64, ctx.r8.u64, ctx.r9.u64,
                            ctx.r10.u64, ctx.f1.u64, ctx.f2.u64, ctx.f3.u64, ctx.f4.u64, ctx.f5.u64, ctx.f6.u64,
                            ctx.f7.u64, ctx.f8.u64};
  for (uint64_t w : words) h = (h ^ w) * 0x100000001B3ull;
  site.calls.fetch_add(1, std::memory_order_relaxed);
  for (uint64_t r : site.recent)
    if (r == h) {
      site.repeats.fetch_add(1, std::memory_order_relaxed);
      return;
    }
  site.recent[site.next++ & 7] = h;
}

}  // namespace banjo::hot

#if defined(REX_SSASR_MEMO_CENSUS) && !defined(__SWITCH__)
#define REX_SSASR_MEMO_NOTE(addr) \
  do { static ::banjo::hot::MemoSite rex_memo_site_; ::banjo::hot::MemoNote(rex_memo_site_, (addr), ctx); } while (0)
#else
#define REX_SSASR_MEMO_NOTE(addr) ((void)0)
#endif

// The stores of the copies (tools/localize_native.py renames REX_STORE_* to these): recorded, then made.
#define BANJO_HOT_STORE_U8(x, y) (s.Note((u32)(x), 1) ? (void)(REX_STORE_U8(x, y)) : (void)0)
#define BANJO_HOT_STORE_U16(x, y) (s.Note((u32)(x), 2) ? (void)(REX_STORE_U16(x, y)) : (void)0)
#define BANJO_HOT_STORE_U32(x, y) (s.Note((u32)(x), 4) ? (void)(REX_STORE_U32(x, y)) : (void)0)
#define BANJO_HOT_STORE_U64(x, y) (s.Note((u32)(x), 8) ? (void)(REX_STORE_U64(x, y)) : (void)0)
#define BANJO_HOT_STORE_D_U8(r, d, y) (s.Note((u32)(r) + (u32)(d), 1) ? (void)(REX_STORE_D_U8(r, d, y)) : (void)0)
#define BANJO_HOT_STORE_D_U16(r, d, y) (s.Note((u32)(r) + (u32)(d), 2) ? (void)(REX_STORE_D_U16(r, d, y)) : (void)0)
#define BANJO_HOT_STORE_D_U32(r, d, y) (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_U32(r, d, y)) : (void)0)
#define BANJO_HOT_STORE_D_U64(r, d, y) (s.Note((u32)(r) + (u32)(d), 8) ? (void)(REX_STORE_D_U64(r, d, y)) : (void)0)
// banjo-nx (2026-10-19): the stores outside the stack, which tools/store_cards.py renames to these: they mark their
// store cards (REX_CARD of the generated pch), as the generated code's do.
#define BANJO_HOT_STORE_U8_C(x, y) (s.Note((u32)(x), 1) ? (void)(REX_STORE_U8(x, y), REX_CARD(x)) : (void)0)
#define BANJO_HOT_STORE_U16_C(x, y) (s.Note((u32)(x), 2) ? (void)(REX_STORE_U16(x, y), REX_CARD(x)) : (void)0)
#define BANJO_HOT_STORE_U32_C(x, y) (s.Note((u32)(x), 4) ? (void)(REX_STORE_U32(x, y), REX_CARD(x)) : (void)0)
#define BANJO_HOT_STORE_U64_C(x, y) (s.Note((u32)(x), 8) ? (void)(REX_STORE_U64(x, y), REX_CARD(x)) : (void)0)
#ifndef REX_CARD_D0  // Batch 9, idea 842 (generated/renut_pch.h, codegen_batch9.py's i842i): a store up to 240 bytes above its register looks at the
#define REX_CARD_D0(d) (u32)(d)  // register's own page (a mark speaks for the 256 bytes behind it too, cpu/reset_guard.h kSpill). Without that rule: its own first byte.
#endif
#define BANJO_HOT_STORE_D_U8_C(r, d, y) \
  (s.Note((u32)(r) + (u32)(d), 1) ? (void)(REX_STORE_D_U8(r, d, y), REX_CARD((u32)(r) + REX_CARD_D0(d))) : (void)0)
#define BANJO_HOT_STORE_D_U16_C(r, d, y) \
  (s.Note((u32)(r) + (u32)(d), 2) ? (void)(REX_STORE_D_U16(r, d, y), REX_CARD((u32)(r) + REX_CARD_D0(d))) : (void)0)
#define BANJO_HOT_STORE_D_U32_C(r, d, y) \
  (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_U32(r, d, y), REX_CARD((u32)(r) + REX_CARD_D0(d))) : (void)0)
#define BANJO_HOT_STORE_D_U64_C(r, d, y) \
  (s.Note((u32)(r) + (u32)(d), 8) ? (void)(REX_STORE_D_U64(r, d, y), REX_CARD((u32)(r) + REX_CARD_D0(d))) : (void)0)
// blur-nx (2026-11-13, M-23): tools/float_loads.py's single stores from the vector unit, as the 32-bit ones.
#define BANJO_HOT_STORE_F32ANY(x, v) (s.Note((u32)(x), 4) ? (void)(REX_STORE_F32ANY(x, v)) : (void)0)
#define BANJO_HOT_STORE_D_F32ANY(r, d, v) \
  (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_F32ANY(r, d, v)) : (void)0)
#define BANJO_HOT_STORE_F32ANY_C(x, v) (s.Note((u32)(x), 4) ? (void)(REX_STORE_F32ANY(x, v), REX_CARD(x)) : (void)0)
#define BANJO_HOT_STORE_D_F32ANY_C(r, d, v) \
  (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_F32ANY(r, d, v), REX_CARD((u32)(r) + REX_CARD_D0(d))) : (void)0)
// renut-ultimate (2026-12-09, game-code idea 86; tools/double_stores.py): a double stored from the vector unit, as the
// 64-bit ones.
#define BANJO_HOT_STORE_D_F64BE(r, d, f) (s.Note((u32)(r) + (u32)(d), 8) ? (void)(REX_STORE_D_F64BE(r, d, f)) : (void)0)
#define BANJO_HOT_STORE_D_F64BE_C(r, d, f) \
  (s.Note((u32)(r) + (u32)(d), 8) ? (void)(REX_STORE_D_F64BE(r, d, f), REX_CARD((u32)(r) + REX_CARD_D0(d))) : (void)0)
// renut-ultimate (2026-12-09, game-code idea 88; tools/single_stores.py): a plain conversion's single stored from the
// vector unit, as the 32-bit ones.
#define BANJO_HOT_STORE_F32BE(x, f) (s.Note((u32)(x), 4) ? (void)(REX_STORE_F32BE(x, f)) : (void)0)
#define BANJO_HOT_STORE_F32BE_C(x, f) (s.Note((u32)(x), 4) ? (void)(REX_STORE_F32BE(x, f), REX_CARD(x)) : (void)0)
#define BANJO_HOT_STORE_D_F32BE(r, d, f) (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_F32BE(r, d, f)) : (void)0)
#define BANJO_HOT_STORE_D_F32BE_C(r, d, f) \
  (s.Note((u32)(r) + (u32)(d), 4) ? (void)(REX_STORE_D_F32BE(r, d, f), REX_CARD((u32)(r) + REX_CARD_D0(d))) : (void)0)
// sasrt-nx (2026-11-11, port 74; its idea 52): a prefetch of the guest node a pointer-chasing loop just loaded
// (tools/localize_native.py, PREFETCH). A hint: it cannot fault. CMake SASRT_HOT_PREFETCH=OFF: nothing.
// ssasr-nx (2026-11-26, the non-exact batch row 3; tools/ssasr_copy_rewrites.py): a stack word's load back across stores
// that do not go through r1. REX_SSASR_FWD_LOOSE (CMake SSASR_NON_EXACT): the stored value (the frame assumed not
// written through the guest's other pointers; the guard compares); otherwise the load, as before.
#ifndef REX_SFWD_LOOSE
#if defined(REX_SSASR_FWD_LOOSE)
#define REX_SFWD_LOOSE(stored, load) (stored)
#else
#define REX_SFWD_LOOSE(stored, load) (load)
#endif
#endif
#ifndef REX_PREFETCH_GUEST
#if defined(SASRT_HOT_PREFETCH_OFF)
#define REX_PREFETCH_GUEST(a) ((void)0)
#else
#if defined(__SWITCH__)  // port 1291, idea 850: the host pointer the accesses of the same register use right behind it
#define REX_PREFETCH_GUEST(a) __builtin_prefetch(REX_ADDR_D((u32)(a), 0))
#else
#define REX_PREFETCH_GUEST(a) __builtin_prefetch(REX_RAW_ADDR((u32)(a)))
#endif
#endif
#endif
// sasrt-nx (2026-11-11, port 74; its idea 39): tools/localize_native.py's store-card runs; nothing unless
// banjo_hot_prelude.h (the bulk shards, CMake SASRT_HOT_CARD_RUNS, copies written with the runs) defines them.
#ifndef REX_CARD_RUN_DECL
// renut-ultimate (2026-12-09, game-code idea 11): the run's variable even without the runs (unused then): a member that
// takes its caller's run by reference (u32& rex_card_run) is called with it in every build.
#define REX_CARD_RUN_DECL [[maybe_unused]] uint32_t rex_card_run = 0;
#endif
#ifndef REX_CARD_FLUSH
#define REX_CARD_FLUSH() ((void)0)
#endif

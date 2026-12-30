#!/usr/bin/env python3
"""banjo-nx (2026-10-19, CPU proposal 1 of docs/cpu-codegen-proposals-2026-10-19.md): the store cards.

Renut keeps converted copies of the game's vertex and index data and, with banjo_renut_exact_streams, proves each copy
by hashing its guest bytes again at its first use after every kick (16 MB a frame in gameplay, a quarter of the render
thread on the console). With the cards it hashes only data whose memory was written since the copy was proven: every
guest store outside the stack also zeroes its 4 KB page's card, the byte at guest address ea >> 12 (the first MB of the
guest window, reserved for them in Memory::Initialize), and Renut sets the cards of the pages it checks back to 1.

This step renames the stores that may write outside the stack to card-marking forms:
    REX_STORE_D_U32(r31.u32, 8, x);         ->  REX_STORE_D_U32_C(r31.u32, 8, x);
    REX_STORE_U32(ea, x);                   ->  REX_STORE_U32_C(ea, x);
    simde_mm_store_si128((simde__m128i*)REX_RAW_ADDR(ea), ...);   ->  REX_CARD(ea), simde_mm_store_si128(...);
    memset((void*)REX_RAW_ADDR(ea), 0, 128);                      ->  REX_CARD(ea), memset(...);   (dcbz, dcbzl)
    REX_GUEST_CAS(reinterpret_cast<...>(REX_RAW_ADDR(ea)), ...)   ->  REX_GUEST_CAS_C(ea, reinterpret_cast<...>...)
    REX_STVLX(ea, v); REX_STVRX(ea, v); REX_MM_STORE_U32(a, v);    ->  the _C forms
Stores through the guest stack pointer (r1 or its local mirrors as the base, or an ea computed from it) are left as
they are: the stack is never vertex or index data. A store marks the card of its first byte's page: a vector store,
dcbz, stvlx and stvrx stay in one aligned block, but an unaligned store of 2-8 bytes may run into the next page, which
it does not mark, so Renut counts a page as written when its card or the card of the page before it is (one card
store per guest store instead of two).

The inline memcpy / memset of tools/inline_memcalls.py need no cards: they never write the physical views
(rex::ppc::PlainRange), where all GPU data lives; the CRT hooks that do (sdk/src/kernel/crt/memory.cpp) mark their
ranges themselves, as do the other host writers of guest memory.

REX_STORE_CARDS_OFF (compile time) makes every card a no-op. Idempotent; --restore puts the plain forms back.
  python tools/store_cards.py --gen app/generated [--restore] [--check] [--raw-cas]

--raw-cas (dmc_devil-nx, DMC-12; tools/post_codegen.py passes it for a game's other modules, which tools/guest_cas.py
does not process): the generator's own compare-and-swap, __sync_bool_compare_and_swap(...REX_RAW_ADDR(ea)...), is carded
the way REX_GUEST_CAS_C cards REX_GUEST_CAS (the card in front; a failed swap marks a page it did not write, which only
costs Renut a check):  x = (REX_CARD(ea), __sync_bool_compare_and_swap(...));
"""
import argparse
import glob
import os
import re
import sys

R1 = re.compile(r'(?<![\w.])(?:ctx\.r1|r1l|l_r1|ll_r1|r1)\.[us](?:32|64)\b')
# blur-nx (2026-11-13, M-23): and tools/float_loads.py's single stores from the vector unit (REX_STORE_(D_)F32ANY).
STORE = re.compile(r'\b(REX_STORE_D_U(?:8|16|32|64)|REX_STORE_U(?:8|16|32|64)|REX_STVLX|REX_STVRX|'
                   r'REX_MM_STORE_U(?:8|16|32|64)|BANJO_HOT_STORE_(?:D_)?U(?:8|16|32|64)|'
                   r'REX_STORE_(?:D_)?F32ANY|BANJO_HOT_STORE_(?:D_)?F32ANY)\(')
VEC = 'simde_mm_store_si128((simde__m128i*)REX_RAW_ADDR(ea),'
DCBZ = re.compile(r'(?<![\w,] )\bmemset\(\(void\*\)REX_RAW_ADDR\(ea\), 0, (?:32|128)\);')
CAS = 'REX_GUEST_CAS(reinterpret_cast<'
# dmc_devil-nx (DMC-12): the generator's builtin, in a tree tools/guest_cas.py has not rewritten (--raw-cas only).
SYNC_CAS = '__sync_bool_compare_and_swap(reinterpret_cast<'
RAW_CAS = False
EA_SET = re.compile(r'^\s*ea = (.*);\s*$')
INSN = re.compile(r'^\s*// ')

MARKER = '// banjo-nx: the store cards (tools/store_cards.py)'
END = '// (end of the macros of tools/store_cards.py)\n'
MACROS = MARKER + '''
// A guest store outside the stack also zeroes its 4 KB page's card: the byte at guest address ea >> 12, in the first
// MB of the guest window (reserved for them). Renut proves its cached vertex and index copies by their pages' cards
// instead of hashing them at every kick (banjo_renut_store_cards). A store marks its first byte's page; one that runs
// into the next page (unaligned) does not mark that one, so Renut reads a page's card together with the page before's.
#ifndef REX_CARD
#if defined(REX_STORE_CARDS_OFF)
#define REX_CARD(ea) ((void)0)
#elif defined(REX_NX_CENSUS_ON)  // blur-nx (2026-11-13, near-exact #38's census: card marks of the generated tree)
#define REX_CARD(ea) ((void)(REX_NX_CENSUS(25), *(u8*)(base + ((u32)(ea) >> 12)) = 0))
#elif defined(REX_CARD_VIEWS_ONLY)
// blur-nx (2026-11-13, with near-exact #38; exact): the copies' rule (cpu/banjo_hot_prelude.h, VS-11 / VS-12 of
// 2026-11-11) for the generated tree too: only the pages whose cards Renut reads (its views 0xA0000000 and up and
// 0x7F000000-0x7FFFFFFF, and the page in front of each), and the card byte written only when it is not zero yet (a
// zero card is the result either way; the card lines stay shared between the cores).
// pgr4-nx (2026-12-08, the card groups; rex/system/xmemory.h): a card written zeroes its line's group after it, behind
// a store barrier (only when the card was not zero yet: the first store to the page since Renut set it). The asm reads
// the card ("m") so that its zero is stored first, and clobbers no other memory.
// Port 655 (the base): on the Switch only (on Windows the runtime, which holds the groups, is a DLL). REX_CARD_GROUPS
// tells app/src/cpu/banjo_hot_guest.cpp that this tree's card marks write the groups: renut_card_groups acts only then
// (a tree whose macros are older zeroes cards without their groups, which would then read as clean).
#if defined(__SWITCH__)
extern "C" unsigned char rex_card_groups[];
#if defined(__SWITCH__) && defined(__aarch64__) && !defined(REX_GLOBALS_VIA_GOT)  // game-code idea 18: no GOT load
extern "C" __attribute__((visibility("hidden"))) unsigned char rex_card_groups[];
#endif
#define REX_CARD_GROUPS 1
#endif
// renut-ultimate (2026-12-09, game-code idea 55): pages are ea >> 12 (20 bits), so the first range needs no upper
// bound: two instructions fewer at each store (tools/tests/card_range_test.py: the same pages over all 2^20).
// REX_CARD_RANGE_PLAIN (CMake RENUT_CARD_RANGE_ONE_COMPARE=OFF): both bounds, as before.
[[gnu::always_inline]] static inline void rex_card_gen_(uint8_t* base_, u32 page) {
#if !defined(REX_CARD_RANGE_PLAIN)
  if (page > 0x9FFFEu || page - 0x7EFFFu <= 0x1000u) {
#else
  if (page - 0x9FFFFu <= 0x60000u || page - 0x7EFFFu <= 0x1000u) {
#endif
    u8* const card = (u8*)(base_ + page);
    if (*card) {
#if defined(__SWITCH__) && !defined(REX_CARD_GROUP_PLAIN_ASM)
      // game-code idea 65: the group stored through base and index, the card's zero ordered by a volatile store
      // (two instructions fewer; app/src/cpu/banjo_hot_card_runs.h). REX_CARD_GROUP_PLAIN_ASM: as before.
      *(volatile u8*)card = 0;
      __asm__ volatile("dmb ishst\\n\\tstrb wzr, [%0, %1]" : : "r"(rex_card_groups), "r"((uintptr_t)(page >> 6)));
#else
      *card = 0;
#if defined(__SWITCH__)
      __asm__ volatile("dmb ishst\\n\\tstrb wzr, [%1]" : : "m"(*card), "r"(rex_card_groups + (page >> 6)));
#endif
#endif
    }
  }
}
#if defined(REX_CARD_DIRECT)
// renut-ultimate (2026-12-13, game-code idea 160; app/src/cpu/banjo_hot_card_runs.h says why): one compare of the address
// tells the pages whose cards Renut never reads; only the others' cards are read, and cleared when set. No runs
// (tools/gen_card_runs.py's forms below are this mark and nothing), so nothing to flush at calls and returns.
#ifndef REX_CARD_WINDOW_CHECK
#if defined(REX_CARD_WINDOW_LOOK)  // (RENUT_LATE_FORMS_CHECK: does a store go where idea 234's test does not look?)
extern "C" void RexCardWindowStore(unsigned ea) noexcept;
#define REX_CARD_WINDOW_CHECK(ea) ((void)(((u32)(ea) >> 24) == 0x7Fu ? RexCardWindowStore(ea) : (void)0))
#else
#define REX_CARD_WINDOW_CHECK(ea) ((void)0)
#endif
#endif
[[gnu::always_inline]] static inline void rex_card_direct_g_(uint8_t* base_, u32 ea) {
#if defined(REX_CARD_STRAIGHT)  // game-code idea 262 (cpu/banjo_hot_card_runs.h says why)
  {
    const uint64_t page = uint64_t(ea) >> 12;
#elif defined(REX_CARD_BIT_TEST)  // game-code idea 234 (cpu/banjo_hot_card_runs.h says why)
  REX_CARD_WINDOW_CHECK(ea);
  if (int32_t(ea) < 0) {
    const uint64_t page = uint64_t(ea) >> 12;
#else
  const uint64_t page = uint64_t(ea) >> 12;  // (idea 195: one shift, no constant register)
  if (page >= 0x7F000u) {
#endif
    u8* const card = (u8*)(base_ + page);
    if (__builtin_expect(*(volatile const u8*)card != 0, 0)) {
#if defined(__SWITCH__)
#if defined(REX_QUIET_CARDS)  // game-code idea 245: RexQuietCardMark (sdk/src/core/quiet_calls_switch.cpp)
      __asm__ volatile("adr x17, 1f\\n\\tb RexQuietCardMark_%w0\\n1:" : : "r"(ea), "m"(*(const unsigned char(*)[])base_) : "x16", "x17");
#else
      *(volatile u8*)card = 0;
      __asm__ volatile("dmb ishst\\n\\tstrb wzr, [%0, %1]" : : "r"(rex_card_groups), "r"((uintptr_t)(ea >> 18)));
#endif
#else
      *card = 0;
#endif
    }
  }
}
#define REX_CARD(ea) rex_card_direct_g_(base, (u32)(ea))
#else
#define REX_CARD(ea) rex_card_gen_(base, ((u32)(ea)) >> 12)
#endif
#else
#define REX_CARD(ea) ((void)(*(u8*)(base + ((u32)(ea) >> 12)) = 0))
#endif
#if defined(REX_CARD_ADDR_TWICE)
// The forms before port 160 (A/B only): the address written twice.
#define REX_STORE_D_U8_C(r, d, y) (REX_STORE_D_U8(r, d, y), REX_CARD((u32)(r) + (u32)(d)))
#define REX_STORE_D_U16_C(r, d, y) (REX_STORE_D_U16(r, d, y), REX_CARD((u32)(r) + (u32)(d)))
#define REX_STORE_D_U32_C(r, d, y) (REX_STORE_D_U32(r, d, y), REX_CARD((u32)(r) + (u32)(d)))
#define REX_STORE_D_U64_C(r, d, y) (REX_STORE_D_U64(r, d, y), REX_CARD((u32)(r) + (u32)(d)))
#define REX_STORE_U8_C(x, y) (REX_STORE_U8(x, y), REX_CARD(x))
#define REX_STORE_U16_C(x, y) (REX_STORE_U16(x, y), REX_CARD(x))
#define REX_STORE_U32_C(x, y) (REX_STORE_U32(x, y), REX_CARD(x))
#define REX_STORE_U64_C(x, y) (REX_STORE_U64(x, y), REX_CARD(x))
#define REX_MM_STORE_U8_C(a, v) do { REX_MM_STORE_U8(a, v); REX_CARD(a); } while (0)
#define REX_MM_STORE_U16_C(a, v) do { REX_MM_STORE_U16(a, v); REX_CARD(a); } while (0)
#define REX_MM_STORE_U32_C(a, v) do { REX_MM_STORE_U32(a, v); REX_CARD(a); } while (0)
#define REX_MM_STORE_U64_C(a, v) do { REX_MM_STORE_U64(a, v); REX_CARD(a); } while (0)
#else
// Port 160 (from fnxf_xiii, its note of 2026-10-24): each form evaluates its address once. The stores are volatile
// and, with -fno-strict-aliasing, may change ctx as far as the compiler knows, so an address written twice was loaded
// from ctx and added again for the card (fnxf_xiii: 2.3 MB of .text, about 250k extra ldr / add). The same address
// and the same card; -DREX_CARD_ADDR_TWICE gives the old forms back.
#define REX_STORE_D_U8_C(r, d, y) \
  ({ const u32 rex_card_r_ = (u32)(r); REX_STORE_D_U8(rex_card_r_, d, y); REX_CARD(rex_card_r_ + (u32)(d)); })
#define REX_STORE_D_U16_C(r, d, y) \
  ({ const u32 rex_card_r_ = (u32)(r); REX_STORE_D_U16(rex_card_r_, d, y); REX_CARD(rex_card_r_ + (u32)(d)); })
#define REX_STORE_D_U32_C(r, d, y) \
  ({ const u32 rex_card_r_ = (u32)(r); REX_STORE_D_U32(rex_card_r_, d, y); REX_CARD(rex_card_r_ + (u32)(d)); })
#define REX_STORE_D_U64_C(r, d, y) \
  ({ const u32 rex_card_r_ = (u32)(r); REX_STORE_D_U64(rex_card_r_, d, y); REX_CARD(rex_card_r_ + (u32)(d)); })
#define REX_STORE_U8_C(x, y) ({ const u32 rex_card_ea_ = (u32)(x); REX_STORE_U8(rex_card_ea_, y); REX_CARD(rex_card_ea_); })
#define REX_STORE_U16_C(x, y) ({ const u32 rex_card_ea_ = (u32)(x); REX_STORE_U16(rex_card_ea_, y); REX_CARD(rex_card_ea_); })
#define REX_STORE_U32_C(x, y) ({ const u32 rex_card_ea_ = (u32)(x); REX_STORE_U32(rex_card_ea_, y); REX_CARD(rex_card_ea_); })
#define REX_STORE_U64_C(x, y) ({ const u32 rex_card_ea_ = (u32)(x); REX_STORE_U64(rex_card_ea_, y); REX_CARD(rex_card_ea_); })
#define REX_MM_STORE_U8_C(a, v) \
  do { const u32 rex_card_ea_ = (u32)(a); REX_MM_STORE_U8(rex_card_ea_, v); REX_CARD(rex_card_ea_); } while (0)
#define REX_MM_STORE_U16_C(a, v) \
  do { const u32 rex_card_ea_ = (u32)(a); REX_MM_STORE_U16(rex_card_ea_, v); REX_CARD(rex_card_ea_); } while (0)
#define REX_MM_STORE_U32_C(a, v) \
  do { const u32 rex_card_ea_ = (u32)(a); REX_MM_STORE_U32(rex_card_ea_, v); REX_CARD(rex_card_ea_); } while (0)
#define REX_MM_STORE_U64_C(a, v) \
  do { const u32 rex_card_ea_ = (u32)(a); REX_MM_STORE_U64(rex_card_ea_, v); REX_CARD(rex_card_ea_); } while (0)
#endif
#define REX_STVLX_C(ea, v) do { REX_STVLX(ea, v); REX_CARD(ea); } while (0)
#define REX_STVRX_C(ea, v) do { REX_STVRX(ea, v); REX_CARD(ea); } while (0)
// Port 1286 (2026-12-27): a store first, then its page's card (tools/card_order.py says why). RENUT_CARD_BEFORE_CAS: the old order.
#ifndef REX_CAS_AND_CARD
#if defined(RENUT_CARD_BEFORE_CAS)
#define REX_CAS_AND_CARD(card, cas) ((card), (cas))
#else
#define REX_CAS_AND_CARD(card, cas) ({ const bool rex_cas_ok_ = (cas); (void)(card); rex_cas_ok_; })
#endif
#endif
#define REX_GUEST_CAS_C(ea, p, e, d) REX_CAS_AND_CARD(REX_CARD(ea), REX_GUEST_CAS(p, e, d))
#endif  // REX_CARD
// renut-ultimate (2026-12-09, game-code idea 16; tools/gen_card_runs.py): store-card runs in the generated functions
// that have no copy, the copies' rule (app/src/cpu/banjo_hot_card_runs.h). gen_card_runs.py puts each such function
// between push_macro / pop_macro of REX_CARD and REX_GUEST_CAS_C, defines them as the run forms below in between,
// declares the run after REX_FUNC_PROLOGUE() and flushes it before each return, call, fence and trap. Page 0 is "no
// run" (no card Renut reads). Only with the views-only marks; RENUT_GEN_CARD_RUNS_OFF (CMake RENUT_GEN_CARD_RUNS=OFF):
// the forms are nothing and REX_CARD stays the plain mark in those functions too.
#if defined(REX_CARD_VIEWS_ONLY) && !defined(REX_STORE_CARDS_OFF) && !defined(REX_NX_CENSUS_ON) && \\
    !defined(RENUT_GEN_CARD_RUNS_OFF)
#define REX_GEN_CARD_RUNS_ON 1
// The mark out of line and cold (a store's own path is the compare and its branch), and a flush with no run pending is
// one test: page 0 needs no mark. (The page test inline as well made the code larger again.) A compare-and-swap keeps
// its own page's mark inline.
[[gnu::noinline, gnu::cold]] static void rex_card_mark_g_(uint8_t* base_, u32 page) { rex_card_gen_(base_, page); }
#if defined(REX_CARD_DIRECT)
#define REX_CARD_RUN_DECL_G
#define REX_CARD_RUN_G(ea) rex_card_direct_g_(base, (u32)(ea))
#define REX_CARD_FLUSH_G() ((void)0)
#if defined(REX_CARD_BIT_TEST)  // game-code idea 247
#define REX_GUEST_CAS_RUN_G(ea, p, e, d) REX_CAS_AND_CARD(rex_card_direct_g_(base, (u32)(ea)), REX_GUEST_CAS(p, e, d))
#else
#define REX_GUEST_CAS_RUN_G(ea, p, e, d) REX_CAS_AND_CARD(rex_card_gen_(base, ((u32)(ea)) >> 12), REX_GUEST_CAS(p, e, d))
#endif
#else
#define REX_CARD_RUN_DECL_G [[maybe_unused]] u32 rex_card_run_g = 0;
#define REX_CARD_RUN_G(ea) ((void)(__builtin_expect((((u32)(ea)) >> 12) != rex_card_run_g, 0) ? \\
    ((rex_card_run_g ? rex_card_mark_g_(base, rex_card_run_g) : (void)0), rex_card_run_g = ((u32)(ea)) >> 12, 0) : 0))
#define REX_CARD_FLUSH_G() ((void)(rex_card_run_g ? (rex_card_mark_g_(base, rex_card_run_g), rex_card_run_g = 0) : 0))
#define REX_GUEST_CAS_RUN_G(ea, p, e, d) \\
    (REX_CARD_FLUSH_G(), rex_card_gen_(base, ((u32)(ea)) >> 12), REX_GUEST_CAS(p, e, d))
#endif
#else
#define REX_GEN_CARD_RUNS_ON 0
#define REX_CARD_RUN_DECL_G
#define REX_CARD_FLUSH_G() ((void)0)
#endif
''' + END


def first_arg(text, start):
    """The first argument of the call whose '(' is at text[start - 1]: up to the first top-level comma."""
    depth = 0
    i = start
    while i < len(text):
        c = text[i]
        if c in '([':
            depth += 1
        elif c in ')]':
            if depth == 0:
                return text[start:i]
            depth -= 1
        elif c == ',' and depth == 0:
            return text[start:i]
        i += 1
    return text[start:]


def stack_ea(lines, k):
    """Whether the ea a store on lines[k] uses was computed from r1 by its own instruction (the lines since the
    instruction's comment), or from one register an earlier line of the same straight line set to r1 plus a constant
    (sasrt-nx 2026-11-11, port 74; its idea 31: `r29 = r1 - 64` ... `ea = (r29.u32) & ~0xF`). Not found: not known to
    be the stack."""
    j = k
    while j >= 0:
        m = EA_SET.match(lines[j])
        if m:
            if SAVE_HELPERS and j in _save_helper and SAVE_EA.fullmatch(m.group(1).strip()):
                return True  # game-code idea 13
            return bool(R1.search(m.group(1))) or (STACK_DERIVED and derived_from_r1(lines, j, m.group(1)))
        if j < k and INSN.match(lines[j]):
            return False
        j -= 1
    return False


# sasrt-nx (2026-11-11, port 74; its idea 31): 10 % of sasrt-nx's stack stores in copies went through a register set to
# r1 plus a constant and kept their cards. The scan back stops at a label, a call, a brace and at the macros that write
# registers (REX_LOOP_IN / OUT, REX_LR_READ: sasrt-nx's batch 3 audit, finding 3), and at any other write of the
# register. Only stores through `ea` (the D-form stores keep the plain r1 test). SASRT_CARDS_STACK_DERIVED=0: as before.
STACK_DERIVED = os.environ.get('SASRT_CARDS_STACK_DERIVED', '1') != '0'
REG_USE = re.compile(r'(?<![\w.])((?:ctx\.)?(?:l{1,2}_)?r\d+)\.(?:u32|s32|u64|s64)\b')
STRAIGHT_END = re.compile(r'^loc_|\(ctx, base|REX_CALL|REX_LOOP_|REX_LR_|[{}]')
# Port 973 (spacemarine-nx 5b0e4333): the register may be set to r1 itself (`mr r31, r1`: no constant), and a D-form store
# (REX_STORE_D_*, BANJO_HOT_STORE_D_*: the base register is the first argument) through a register set that way on its
# straight line is a stack store too, as an `ea` computed from it already was. SPACEMARINE_CARDS_DFORM_DERIVED=0: the
# D-form stores keep the plain r1 test and the frame pointers (game-code idea 8), and R1_PLUS wants its constant, as
# before. Only with STACK_DERIVED (SASRT_CARDS_STACK_DERIVED, on), whose scan it is.
DFORM_DERIVED = os.environ.get('SPACEMARINE_CARDS_DFORM_DERIVED', '1') != '0'
R1_PLUS = re.compile(r'\s*(?:ctx\.)?(?:l{1,2}_)?r1\.(?:s64|u64|u32|s32) \+ -?\d+\s*')
R1_PLUS_OR_BARE = re.compile(r'\s*(?:ctx\.)?(?:l{1,2}_)?r1\.(?:s64|u64|u32|s32)(?:\s*\+\s*-?\d+)?\s*')


# renut-ultimate (2026-12-09, game-code idea 8; docs/game-code-ideas.md): a function's frame pointer. A local register
# (rN, not a context register or its mirror) written exactly once in its function, as r1 or r1 plus a constant, on the
# function's entry straight line (before its first label: every later line is then reached through that write), and
# never named without a field (a reference or an address handed on), holds a stack address for the rest of the
# function: every store through it after that write is on the stack, as a store through r1 is. 224 card marks of the
# hot copies went through one (`r31 = r1 - N` in the prologue), some in loops, where the card run's page then changed
# at every turn. RENUT_CARDS_FRAME_POINTERS=0: as before.
FRAME_POINTERS = os.environ.get('RENUT_CARDS_FRAME_POINTERS', '1') != '0'
FUNC_START = re.compile(r'^(?:DEFINE_REX_FUNC\(|[A-Za-z_].*\)\s*\{\s*$)')
FUNC_END = re.compile(r'^\}')
LABEL = re.compile(r'^\s*(?:loc_\w+|case\b[^:]*|default)\s*:|\b(?:while|for|do)\b')
FP_DEF = re.compile(r'^\t+(r\d+)\.(?:s64|u64) = (?:ctx\.r1|r1l|l_r1|ll_r1|r1)\.(?:s64|u64)(?: \+ -?\d+)?;\s*$')
_frame = {}  # line index -> the frame pointers (register names) a store on that line may count on
# renut-ultimate (2026-12-09, game-code idea 13; blur-nx's VS-13): the XDK's register save helpers (__savevmx_N,
# __savefpr_N, __savegpr_N, and the copies' members of them) store at r12 + r11 (r11 a negative constant), where the
# compiler-made caller set r12 into its own frame (`addi r12, r1, -N` before the `bl`): their stores are the caller's
# stack, as the r1 rule takes any store through r1 to be. Inside the helper r12's origin is not visible (it is the
# caller's register), so the rule goes by the helper's contract. RENUT_CARDS_SAVE_HELPERS=0: carded as before.
SAVE_HELPERS = os.environ.get('RENUT_CARDS_SAVE_HELPERS', '1') != '0'
SAVE_HELPER_START = re.compile(r'^(?:DEFINE_REX_FUNC\(__save(?:vmx|fpr|gpr)_\d+\)|.*\bvoid [fo]___save(?:vmx|fpr|gpr)_\d+\()')
SAVE_EA = re.compile(r'\(\s*(?:l{1,2}_|ctx\.)?r1[12]\.u32 \+ (?:l{1,2}_|ctx\.)?r1[12]\.u32\s*\)(?: & ~0x[0-9A-Fa-f]+)?')
_save_helper = set()  # line indices inside a save helper


def save_helper_lines(lines):
    out = set()
    k = 0
    n = len(lines)
    while k < n:
        if SAVE_HELPER_START.match(lines[k]) and not lines[k].startswith(('\t', ' ')):
            end = k + 1
            while end < n and not FUNC_END.match(lines[end]):
                end += 1
            out.update(range(k + 1, end))
            k = end
        k += 1
    return out


def frame_pointers(lines):
    """{line index: set of registers}: for each function, the lines after its frame pointers' one write."""
    out = {}
    if not FRAME_POINTERS:
        return out
    k = 0
    n = len(lines)
    while k < n:
        if not FUNC_START.match(lines[k]) or lines[k].startswith(('\t', ' ')):
            k += 1
            continue
        start = k
        end = start + 1
        while end < n and not FUNC_END.match(lines[end]):
            end += 1
        first_label = end
        for q in range(start + 1, end):
            if LABEL.search(lines[q]):
                first_label = q
                break
        writes = {}
        for q in range(start + 1, end):
            line = lines[q].split('//', 1)[0]  # the generator's instruction comments name registers bare
            for m in re.finditer(r'(?<![\w.&])(r\d+)\b(?!\{)', line):
                reg = m.group(1)
                rest = line[m.end():]
                if rest.startswith('.'):
                    field = re.match(r'\.\w+(?:\[[^\]]*\])*\s*(?:(?:[-+*/|&^%]|<<|>>)?=(?!=)|\+\+|--)', rest)
                    if field or re.search(r'(?:\+\+|--)\s*$', line[:m.start()]):
                        writes.setdefault(reg, []).append(q)
                elif not re.match(r'^\s*PPCRegister\s+' + reg + r'\{\};', line):
                    writes.setdefault(reg, []).append(-1)  # named without a field: may be written elsewhere
        fps = {}
        for reg, qs in writes.items():
            if reg == 'r1' or len(qs) != 1 or qs[0] < 0 or qs[0] >= first_label:
                continue
            if FP_DEF.match(lines[qs[0]]) and FP_DEF.match(lines[qs[0]]).group(1) == reg:
                fps[reg] = qs[0]
        if fps:
            for q in range(start + 1, end):
                regs = {r for r, d in fps.items() if q > d}
                if regs:
                    out[q] = regs
        k = end + 1
    return out


def frame_pointer(reg, k):
    return reg in _frame.get(k, ())


def derived_from_r1(lines, j, expr):
    """Whether expr's one register (not r1 itself) was last set, on the same straight line before lines[j], to r1 plus
    a constant, or is its function's frame pointer (game-code idea 8)."""
    regs = set(REG_USE.findall(expr))
    if len(regs) != 1:
        return False
    reg = regs.pop()
    if frame_pointer(reg, j):
        return True
    define = re.compile(r'^\t+' + re.escape(reg) + r'\.(?:u32|s32|u64|s64) = (.*);$')
    other_write = re.compile(r'(?<![\w.])' + re.escape(reg) + r'(?:\.\w+)?\s*=[^=]')
    for q in range(j - 1, max(-1, j - 400), -1):
        line = lines[q]
        if STRAIGHT_END.search(line):
            return False
        d = define.match(line)
        if d:
            return (R1_PLUS_OR_BARE if DFORM_DERIVED else R1_PLUS).fullmatch(d.group(1)) is not None
        if other_write.search(line):
            return False  # written some other way: not known
    return False


# renut-ultimate (2026-12-09, game-code idea 77; docs/game-code-ideas.md): a store whose address is a constant known on
# its straight line (its base register set by lis / addi / ori: `r11.s64 = -2103312384;` `r11.s64 = r11.s64 + 1152;`)
# and whose first byte lies on a page whose card Renut never reads (its views 0xA0000000 and up and 0x7F000000-
# 0x7FFFFFFF and the page in front of each: rex_card_page_read_) needs no card: the game's globals in the image's
# data (0x82xxxxxx). A store marks its first byte's page only (one that runs into the next page is covered by the
# next page's reader looking at this card, which only a readable page has). RENUT_CARDS_CONST_ADDR=0: carded as before.
CONST_ADDR = os.environ.get('RENUT_CARDS_CONST_ADDR', '1') != '0'
INT_LIT = re.compile(r'^(-?(?:0x[0-9A-Fa-f]+|\d+))u?$')
ADDR_EXPR = re.compile(r'^\(?\s*((?:ctx\.)?(?:l{1,2}_)?r\d+)\.(?:u32|s32)(?:\s*\+\s*\(?(?:u32)?\)?\s*\(?(-?\d+)\)?)?\s*\)?$')


def page_read(page):
    return page > 0x9FFFE or ((page - 0x7EFFF) & 0xFFFFFFFF) <= 0x1000


def reg_const(reg, lines, j, depth=0):
    """The value lines before lines[j] on the same straight line give reg (lis / addi / ori), or None."""
    if depth > 8:
        return None
    define = re.compile(r'^\t+' + re.escape(reg) + r'\.(?:u32|s32|u64|s64) = (.*);\s*$')
    other_write = re.compile(r'(?<![\w.])' + re.escape(reg) + r'(?:\.\w+)?\s*=[^=]')
    for q in range(j - 1, max(-1, j - 400), -1):
        line = lines[q]
        if STRAIGHT_END.search(line) or LABEL.search(line):
            return None
        d = define.match(line)
        if d:
            e = d.group(1).strip()
            lit = INT_LIT.match(e)
            if lit:
                return int(lit.group(1), 0) & 0xFFFFFFFF
            m = re.fullmatch(re.escape(reg) + r'\.(?:s64|u64|s32|u32) ([+|]) (-?(?:0x[0-9A-Fa-f]+|\d+))u?', e)
            if not m:
                return None
            base = reg_const(reg, lines, q, depth + 1)
            if base is None:
                return None
            v = int(m.group(2), 0)
            return ((base + v) if m.group(1) == '+' else (base | (v & 0xFFFFFFFF))) & 0xFFFFFFFF
        if other_write.search(line):
            return None
    return None


def const_unread(expr, disp, lines, k):
    """Whether the address `expr` (+ disp) is a known constant on a page Renut never reads."""
    if not CONST_ADDR:
        return False
    m = ADDR_EXPR.match(expr.strip())
    if not m:
        return False
    c = reg_const(m.group(1), lines, k)
    if c is None:
        return False
    ea = (c + int(m.group(2) or 0) + disp) & 0xFFFFFFFF
    return not page_read(ea >> 12)


def ea_const_unread(lines, k):
    """The same for a store through `ea`: the expression of the ea line of its instruction."""
    j = k
    while j >= 0:
        m = EA_SET.match(lines[j])
        if m:
            return const_unread(m.group(1), 0, lines, j)
        if j < k and INSN.match(lines[j]):
            return False
        j -= 1
    return False


def stack_arg(arg, lines, k):
    arg = arg.strip()
    if arg.startswith('REX_SD('):
        return True  # game-code idea 92: tools/stack_stores.py proved the base a pointer into the stack
    if arg == 'ea' or arg.startswith('ea ') or arg.startswith('(ea'):
        return stack_ea(lines, k)
    m = re.fullmatch(r'(r\d+)\.u32', arg)
    if m and frame_pointer(m.group(1), k):  # game-code idea 8
        return True
    # Port 973 (spacemarine-nx): a register set to r1 (plus a constant) earlier on the same straight line.
    return bool(R1.search(arg)) or (DFORM_DERIVED and STACK_DERIVED and derived_from_r1(lines, k, arg))


def call_end(line, open_paren):
    """The index just after the ')' that closes the '(' at line[open_paren]; -1 when the line does not close it."""
    depth = 0
    for i in range(open_paren, len(line)):
        if line[i] == '(':
            depth += 1
        elif line[i] == ')':
            depth -= 1
            if depth == 0:
                return i + 1
    return -1


def apply_line(lines, k, counts):
    line = lines[k]
    if INSN.match(line):
        return line
    out = []
    pos = 0
    for m in STORE.finditer(line):
        name = m.group(1)
        arg = first_arg(line, m.end())
        if stack_arg(arg, lines, k):
            counts['stack'] += 1
            continue
        # game-code idea 77: a constant address on a page Renut never reads
        a2 = arg.strip()
        if '_D_' in name:
            rest = line[m.end() + len(first_arg(line, m.end())):].lstrip(', ')
            disp = first_arg(rest, 0).strip()
            unread = bool(INT_LIT.match(disp)) and const_unread(a2, int(INT_LIT.match(disp).group(1), 0), lines, k)
        elif a2 == 'ea':
            unread = ea_const_unread(lines, k)
        else:
            unread = const_unread(a2, 0, lines, k)
        if unread:
            counts['const'] += 1
            continue
        out.append(line[pos:m.start()])
        out.append(name + '_C(')
        pos = m.end()
        key = ('BANJO_HOT' if name.startswith('BANJO_HOT') else
               'REX_STORE_D' if name == 'REX_STORE_D_F32ANY' else 'REX_STORE' if name == 'REX_STORE_F32ANY' else
               (name.split('_U')[0] if '_U' in name else name))
        counts[key] += 1
    out.append(line[pos:])
    line = ''.join(out)
    if VEC in line and 'REX_CARD(ea), ' + VEC not in line:
        if stack_ea(lines, k):
            counts['stack'] += 1
        elif ea_const_unread(lines, k):  # game-code idea 77
            counts['const'] += 1
        else:
            line = line.replace(VEC, 'REX_CARD(ea), ' + VEC)
            counts['vector'] += 1
    m = DCBZ.search(line)
    if m and 'REX_CARD(ea), memset' not in line:
        if stack_ea(lines, k):
            counts['stack'] += 1
        else:
            line = line[:m.start()] + 'REX_CARD(ea), ' + line[m.start():]
            counts['dcbz'] += 1
    if CAS in line and 'REX_RAW_ADDR(ea)' in line:
        if stack_ea(lines, k):
            counts['stack'] += 1
        else:
            line = line.replace(CAS, 'REX_GUEST_CAS_C(ea, reinterpret_cast<')
            counts['cas'] += 1
    if RAW_CAS and line.count(SYNC_CAS) == 1 and 'REX_RAW_ADDR(ea)' in line and 'REX_CARD(' not in line:
        start = line.index(SYNC_CAS)
        end = call_end(line, start + len('__sync_bool_compare_and_swap'))
        if end != -1 and line[end:].lstrip().startswith(';'):
            if stack_ea(lines, k):
                counts['stack'] += 1
            else:
                line = line[:start] + '(REX_CARD(ea), ' + line[start:end] + ')' + line[end:]
                counts['cas'] += 1
    return line


UNDO = [
    (re.compile(r'\b(REX_STORE_D_U(?:8|16|32|64)|REX_STORE_U(?:8|16|32|64)|REX_STVLX|REX_STVRX|'
                r'REX_MM_STORE_U(?:8|16|32|64)|BANJO_HOT_STORE_(?:D_)?U(?:8|16|32|64)|'
                r'REX_STORE_(?:D_)?F32ANY|BANJO_HOT_STORE_(?:D_)?F32ANY)_C\('), r'\1('),
    (re.compile(r'REX_CARD\(ea\), (?=simde_mm_store_si128|memset\()'), ''),
    (re.compile(r'REX_GUEST_CAS_C\(ea, '), 'REX_GUEST_CAS('),
    # dmc_devil-nx (--raw-cas): (REX_CARD(ea), __sync_bool_compare_and_swap(...)) back to the builtin alone.
    (re.compile(r'\(REX_CARD\(ea\), (__sync_bool_compare_and_swap\([^\n;]+)\)(?=\s*;)'), r'\1'),
]


def restore_text(text):
    for rx, rep in UNDO:
        text = rx.sub(rep, text)
    return text


def files(gen):
    return (sorted(glob.glob(os.path.join(gen, '*_recomp.*.cpp'))) +
            sorted(glob.glob(os.path.join(gen, 'hot', 'n_*.h'))))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True, help='generated folder (*_recomp.N.cpp, hot/ and *_pch.h)')
    ap.add_argument('--restore', action='store_true', help='put the plain stores back (and drop the macros)')
    ap.add_argument('--check', action='store_true', help='count only, write nothing')
    ap.add_argument('--raw-cas', action='store_true',
                    help='card the generator\'s own __sync_bool_compare_and_swap too (a tree guest_cas.py did not process)')
    a = ap.parse_args()
    global RAW_CAS
    RAW_CAS = a.raw_cas
    counts = {k: 0 for k in ('REX_STORE_D', 'REX_STORE', 'REX_STVLX', 'REX_STVRX', 'REX_MM_STORE', 'BANJO_HOT',
                             'vector', 'dcbz', 'cas', 'stack', 'const')}
    changed = 0
    for path in files(a.gen):
        text = open(path, encoding='utf-8').read()
        base = restore_text(text)
        if a.restore:
            new = base
        else:
            lines = base.split('\n')
            global _frame
            _frame = frame_pointers(lines)  # game-code idea 8
            global _save_helper
            _save_helper = save_helper_lines(lines) if SAVE_HELPERS else set()  # game-code idea 13
            new = '\n'.join(apply_line(lines, k, counts) for k in range(len(lines)))
        if new != text:
            changed += 1
            if not a.check:
                open(path, 'w', encoding='utf-8', newline='\n').write(new)
    pchs = glob.glob(os.path.join(a.gen, '*_pch.h'))
    if len(pchs) != 1:
        sys.exit('ERROR (post-codegen patch): store_cards: no single *_pch.h in %s' % a.gen)
    text = open(pchs[0], encoding='utf-8').read()
    new = text
    if MARKER in new:
        start = new.index(MARKER)
        new = new[:start] + new[new.index(END, start) + len(END):]
    if not a.restore:
        anchor = '#define REX_LOAD_U8(x)'
        if anchor not in new:
            sys.exit('ERROR (post-codegen patch): store_cards: no REX_LOAD_U8 in %s' % pchs[0])
        new = new.replace(anchor, MACROS + anchor, 1)
    if new != text and not a.check:
        open(pchs[0], 'w', encoding='utf-8', newline='\n').write(new)
    if a.restore:
        print('store_cards: plain stores restored (%d files)' % changed)
    else:
        print('store_cards%s: cards on %d D-form, %d X-form, %d vector, %d dcbz, %d compare-and-swap, %d stvlx, %d '
              'stvrx, %d MMIO-capable and %d localized-copy stores; %d stack stores left plain (%d files)' %
              (' (check only)' if a.check else '', counts['REX_STORE_D'], counts['REX_STORE'], counts['vector'],
               counts['dcbz'], counts['cas'], counts['REX_STVLX'], counts['REX_STVRX'], counts['REX_MM_STORE'],
               counts['BANJO_HOT'], counts['stack'], changed))
        print('store_cards: %d stores to a constant address on a page Renut never reads left plain (game-code idea 77%s)'
              % (counts['const'], '' if CONST_ADDR else ': OFF'))


if __name__ == '__main__':
    main()

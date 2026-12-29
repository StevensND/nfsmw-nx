// banjo-nx - native replacements of hot guest functions (CPU enhancements banjo_cpu_native_*).
//
// The mechanism is sa2-nx's (app/src/cpu/sa2_hot_guest.cpp, GPL-3.0; it came there from masseffect-nx's
// me_hot_guest.cpp): each hook replaces one recompiled function by a native version and checks itself. Banjo's
// natives are all "localized copies" written by tools/localize_native.py (app/generated/hot/n_<id>.h, listed in
// app/src/cpu/hot/localized.txt): the recompiled function's own statements with its context registers in C++ locals.
//
// THE GUARD. For the first banjo_hot_guard_calls calls of each thread, one call in banjo_hot_guard_period afterwards
// and EVERY call with banjo_cpu_verify, a call is answered like this:
//   1. the copy's logged form runs on a copy of the registers: every guest store is recorded with the bytes it
//      replaces; the memory is rolled back from that log;
//   2. the ORIGINAL statements' logged form runs the same way and is rolled back;
//      (if either reached a call it cannot repeat - anything outside the copy: an indirect call, a kernel import, a
//      hooked function - the call is "not comparable": the recompiled original answers it in verify mode, the copy
//      otherwise, and it is counted;)
//   3. the bytes either of them wrote are the compare set: they are saved, the real copy runs on a copy of the
//      registers, its bytes are taken and the saved ones put back;
//   4. the recompiled original runs for real;
//   5. every register of the context, the written bytes and the host's flush mode are compared, and so are the
//      registers of the two logged runs.
// A difference that repeats when the whole pass is made again from the same inputs (three passes in a row) logs
// "[hot] DIFFERENCE ...", counts as a difference of the verify session (me::native::VerifyDifference) and switches
// that hook off for the rest of the run: the original had already produced the state. One that does not repeat came
// from another thread changing the inputs between the runs; it is counted apart ("did not repeat").
// A hook also stays off unless the loaded guest code is byte for byte the code its copy was made from.
//
// WHY EXACT: the copies are the same statements (tools/localize_native.py says what is renamed); the guard runs both.
// RISK: a difference on inputs the guard did not see; state another thread changes between the guard's runs is
//   reported as a difference (a false one) and only costs that hook.
// KEYS: banjo_cpu_native_<function> each (CPU group, under banjo_cpu_enhancements); banjo_hot_guard_calls,
//   banjo_hot_guard_period; banjo_hot_count (a measurement, see Counted).
// BUILD: sasrt-nx (2026-11-10, port 78; its idea 27): the guard runs the copies' two logged forms, which only a build
//   with CMake SASRT_HOT_GUARD_FORMS has (ON by default on the PC; OFF on the Switch, where tools/build_switch_guard.bat
//   makes an NRO with them). Without them every hook calls its copy directly and InitHook says so once.
//   sasrt-nx (2026-11-11, port 81; machine copies in place): with CMake SASRT_HOT_IN_PLACE (ON by
//   default on the Switch wherever the guard forms are OFF) there are no hooks at all: the generated function's
//   symbol is the copy (banjo_hot_guest.h), nothing of the guard runs and no copy's key is read; InPlaceNotes says so
//   once at start-up and names each key set against the build. The hand-written natives keep their own keys.
//
// Name no guest function's address in this file: tools/direct_calls.py and tools/localize_native.py treat every
// 82xxxxxx address the app's sources mention as hooked. The list is app/src/cpu/hot/localized.txt.

// The generated code's macros and helpers: the copies are made of generated statements.
#define REX_GUEST_TU 1  // game-code idea 267 (rex/ppc/fixed_ctx.h): the copies' file is game code
#include "renut_pch.h"

// banjo-nx (2026-10-19): whether the generated code marks the store cards (tools/store_cards.py ran and
// REX_STORE_CARDS_OFF is not set): Renut proves its cached copies by them only then (banjo_renut_store_cards).
#if defined(REX_CARD) && !defined(REX_STORE_CARDS_OFF)
extern "C" const bool g_banjo_store_cards = true;
#else
extern "C" const bool g_banjo_store_cards = false;
#endif
// Port 655 (pgr4-nx's card groups, renut_card_groups): whether every card mark also zeroes its line's group, which the
// groups need (a card zeroed alone would read as clean): the generated tree's macros say so (REX_CARD_GROUPS:
// tools/store_cards.py of 2026-12-09 on, the views-only cards), and the hot copies' forms do unless
// BLUR_CARD_RUN_ALL_PAGES. The Switch's only (rex/system/xmemory.h). A tree made before, or other card forms: off.
#if defined(REX_CARD) && !defined(REX_STORE_CARDS_OFF) && defined(REX_CARD_GROUPS) && defined(REX_CARD_VIEWS_ONLY) && \
    !defined(REX_NX_CENSUS_ON) && !defined(BLUR_CARD_RUN_ALL_PAGES) && defined(__SWITCH__)
extern "C" const bool g_banjo_card_groups = true;
#else
extern "C" const bool g_banjo_card_groups = false;
#endif

#include "banjo_hot_guest.h"

#include <algorithm>
#include <atomic>
#include <cctype>  // blur-nx (2026-11-16): banjo_hot_guard_keep
#include "native_off_ranges.h"  // port 982
#include "poison_filter.h"      // port 1272
#include <chrono>
#include <cmath>    // port 72: the VMX fuzz's absolute error
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <rex/platform.h>
#if REX_PLATFORM_SWITCH
#include <switch.h>
#endif

#include <fmt/format.h>

#include <rex/cold_sort.h>  // port 1499
#include <rex/cvar.h>
#include <rex/latched_switch.h>  // port 1178
#include <rex/logging.h>
#include <rex/system/xthread.h>  // ssasr-nx (2026-11-27): ssasr_diag_watch_hooks
#include <rex/runahead.h>        // the redesign table's T14
#include <rex/trail.h>           // port 779

#include <array>
#include <iterator>

#if defined(REX_PF_HAS_TRAIL)
// Port 779 (tools/prefetch_ahead.py): this game's code writes the trail, so its helper thread is worth having.
#if defined(REX_PF_FANS) && defined(REX_PF_TRAIL_ADDRESSES)
#error "batch 10, 5452: a trail of addresses has no room for a fan's class (the rule leaves a game with fans alone)"
#endif
#if defined(REX_PF_FANS)  // port 787: and which places of its objects the helper asks for
static constexpr auto kTrailFans = [] {
  constexpr int at[][1 + rex::trail::Fan::kLines * 4] = {
#define REX_PF_FAN_AT(site, ...) {int(std::size({__VA_ARGS__})), __VA_ARGS__},
      REX_PF_FANS
#undef REX_PF_FAN_AT
  };
  std::array<rex::trail::Fan, 4 * std::size(at)> rows{};
  static_assert(std::size(at) <= rex::trail::Fan::kMost);
  for (size_t k = 0; k < std::size(at); ++k)
    if (!rex::trail::FanRows(&at[k][1], uint32_t(at[k][0]), &rows[4 * k])) throw "a fan with too many lines";
  return rows;
}();
[[maybe_unused]] static const bool g_writes_trail = (rex::trail::GameWrites(kTrailFans.data(), uint32_t(kTrailFans.size())), true);
#elif defined(REX_PF_TRAIL_ADDRESSES)  // batch 10, 5452 (the pch, with CMake RENUT_TRAIL_ADDRESSES): the entries are addresses, the helper makes the lines
[[maybe_unused]] static const bool g_writes_trail = (rex::trail::GameWrites(nullptr, 0, true), true);
#else
[[maybe_unused]] static const bool g_writes_trail = (rex::trail::GameWrites(), true);
#endif
#endif
#if defined(REX_PF_RUNS) && defined(RENUT_RUNAHEAD)
// The redesign table's T14 (tools/prefetch_ahead.py's `run` rules, rex/runahead.h): the run-ahead helper's rules, in REX_PF_RUNS' order (a
// post carries its rule's place in it + 1).
static constexpr auto kRunRules = [] {
  constexpr int at[][4 + rex::runahead::Rule::kOffsets + 1] = {
#define REX_PF_RUN_AT(site, ...) {int(std::size({__VA_ARGS__})), __VA_ARGS__},
      REX_PF_RUNS
#undef REX_PF_RUN_AT
  };
  std::array<rex::runahead::Rule, std::size(at)> rules{};
  static_assert(std::size(at) <= rex::runahead::Rule::kMost);
  for (size_t k = 0; k < std::size(at); ++k) {
    rex::runahead::Rule& r = rules[k];
    const int n = at[k][0];
    if (n < 5 || n - 4 > int(rex::runahead::Rule::kOffsets)) throw "a run rule with no offset or too many";
    r.step = at[k][1], r.count = uint16_t(at[k][2]), r.skip = uint16_t(at[k][3]), r.mode = uint8_t(at[k][4]), r.offsets = uint8_t(n - 4);
    for (int o = 0; o < n - 4; ++o) r.off[o] = int16_t(at[k][5 + o]);
  }
  return rules;
}();
[[maybe_unused]] static const bool g_runahead_rules = (rex::runahead::Rules(kRunRules.data(), uint32_t(kRunRules.size())), true);
#endif

#include "cpu/banjo_enhancements.h"
#include "me/me_verify.h"

#if defined(RENUT_HOT_NATIVES_O3)  // (2026-12-16) the hand-written natives at -O3 whatever the hot units' options (CMake RENUT_HOT_NATIVES_O3)
#pragma GCC push_options
#pragma GCC optimize("O3", "tree-pre")
#endif
#include "cpu/hot/guard_scratch.h"
#include "cpu/hot/banjo_hand_natives.h"  // the hand-written natives the copies ask first (hot/hand.txt)
#if defined(RENUT_HOT_NATIVES_O3)
#pragma GCC pop_options
#endif
#include "cpu/hot/banjo_merged_loads.h"  // port 438: the merged vector loads' helpers (and their PC check)
// Game-code idea 4 (2026-12-09): the hand-picked copies mark their store cards per run of stores to a page, as the
// bulk shards do (cpu/banjo_hot_card_runs.h; CMake RENUT_HAND_CARD_RUNS, on with SASRT_HOT_CARD_RUNS). They are
// written with the runs (REX_CARD_RUN_DECL, REX_CARD_FLUSH before calls, fences and returns) but this file took the
// generated tree's mark at every store. The hand-written natives above keep marking at each store.
#if defined(RENUT_HAND_CARD_RUNS)
#if __has_include("hot/banjo_hot_options.h")
#include "hot/banjo_hot_options.h"
#endif
#ifndef SASRT_HOT_CARD_RUNS
#define SASRT_HOT_CARD_RUNS
#endif
#include "cpu/banjo_hot_card_runs.h"
#endif
#include "hot/banjo_hot_all.h"  // app/generated/hot: the copies (tools/localize_native.py)

REXCVAR_DECLARE(bool, banjo_cpu_verify);
// sasrt-nx (2026-11-11, port 74; its idea 35): the copies with atomics (port 70) and every copy that reaches a call
// outside itself stop the guard's logged forms there: such a call was "not comparable". When both forms stopped, the
// bytes each wrote before its stop are compared too (the same inputs, the same path: the same stores up to the first
// atomic or outside call). Counted and logged only: a hand-written native in front of a callee can make the two forms
// stop at different points, and another thread can change a counter between the two runs (sasrt-nx's console: 6 of
// 5.07 million differed, one byte each), so a difference here does not switch the copy off.
// blur-nx (2026-11-13, #69 of docs/cpu-near-exact-50-1113.md's second wave): the guard's register compare takes a NaN
// that differs only in its sign bit (a float register, or a vector lane) as the same. The sign of a NaN an arithmetic
// operation makes is the compiler's choice (a negation folded into a multiply-add or not), so the copy and the generated
// code can differ there with the same source: the 4 differences of 2026-11-13's guard race (frsqrte of 0, then inf x 0).
// Counted apart in the [hot] summary. Memory is still compared byte for byte.
REXCVAR_DEFINE_BOOL(banjo_cpu_verify_nan_sign, true, "Banjo/Enhancements",
                    "The guard: a register NaN differing only in its sign bit counts as the same (counted apart); "
                    "false: every bit compared")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
std::atomic<uint64_t> g_guard_nan_sign_only{0};
std::atomic<uint64_t> g_guard_free_stack{0};  // port 1834: compared calls whose only other bytes were under the stack pointer
REXCVAR_DEFINE_BOOL(banjo_hot_guard_prefix, true, "Banjo/Enhancements",
                    "The guard: when the copy and the original both stop (an atomic or a call outside the copy), compare "
                    "the stores each made before it (counted in the [hot] summary; a difference is logged, not acted on)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 439 (2026-11-30; Theft4-NX's guard, its U12 8056393): a difference of those stores was counted at once, so one
// another thread made between the two logged runs (a counter it bumps, a buffer it fills) counted like a wrong copy.
// Now the pass is made again, as for a difference (Check: three passes in a row), and it counts only when every pass
// has it; the ones that went away when made again are counted apart. Safe to make again: both logged forms ran on
// copies of the registers and were rolled back from their logs (Attempt), so nothing has run for real. Only the
// guard's counts change, never what a call returns; false: counted at the first pass, as before.
REXCVAR_DEFINE_BOOL(banjo_hot_guard_free_stack, true, "Banjo/Enhancements",
                    "The guard: bytes a call left different under the stack pointer it was called with are free after its return: "
                    "counted apart, not a difference (cpu/hot/guard_scratch.h). false: a difference, which switches the copy off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_hot_guard_prefix_repeat, true, "Banjo/Enhancements",
                    "The guard: a difference of the stores before a stop (banjo_hot_guard_prefix) is made again like a "
                    "difference and counted only when every pass has it (those that went away counted apart); false: "
                    "counted at the first pass")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx (2026-11-11, port 72; its idea 43 F1-F4): tools/vmx_float_macros.py's fast forms against the exact ones, on
// the console itself (x86 cannot reproduce NEON's estimates). With the key, a thread started at the first hook runs N
// million lanes of random bit patterns (plus the special values) through each pair with the flush mode on (as the
// game's VMX code runs) and logs the largest difference in units in the last place and the special cases that differ
// (NaN, infinity, sign, zero). Only reports; nothing in the game changes. Switch builds with the fast forms only.
REXCVAR_DEFINE_INT32(sasrt_test_vmx_fuzz, 0, "Banjo/Enhancements",
                     "Test: compare the fast VMX estimate and multiply-add forms with the exact ones over N million "
                     "lanes on the console (\"[vmxfuzz]\" lines; 0 off)")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// blur-nx (2026-11-16): the
// functions whose hook the guard never switches off. It still compares them and logs a repeated difference (the first
// few per hook), but the hook stays on. A list of guest addresses or names, comma separated ("8230AD50,822DA210" or
// "sub_8230AD50"); empty: the guard as before.
// ssasr-nx (2026-11-27, the race-start crash: the material cache's entry pool, sub_824619B0, found corrupt): copies whose
// calls are watched (PC builds; the Switch build's copies are in place and never read it). Each guest thread's first
// call is logged, and so is a call that begins while another guest thread is inside the same copy. The copy itself
// runs as it does without the watch (its fast form). Comma-separated sub_ names; empty: none.
REXCVAR_DEFINE_STRING(ssasr_diag_watch_hooks, "", "SSASR/Diagnostics",
                      "Diagnostics (PC builds): native copies (sub_ names, comma-separated) whose calls are watched: "
                      "each guest thread's first call logged, and any call made while another thread is inside it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 982 (rr6-nx's sync, 2026-12-19): copies switched off by address range, one key for a test that needs many off (a
// toml with ~1,700 per-copy keys made Ridge Racer 6 crawl in Ryujinx). app/src/cpu/native_off_ranges.h reads it.
REXCVAR_DEFINE_STRING(banjo_cpu_native_off_ranges, "", "Banjo/Enhancements",
                      "Native copies switched off by the guest address of their function: comma-separated LO-HI ranges "
                      "(both ends included) or single addresses, hexadecimal (0x / sub_ allowed). Empty: none (each copy's "
                      "own key decides, as before)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(banjo_hot_guard_keep, "", "Banjo/Enhancements",
                      "The guard: functions (comma-separated guest addresses or sub_ names) whose native copy it never "
                      "switches off; a difference is logged and the copy stays on")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1167 (clos2-nx, jetstrike94, 2026-12-26: 42 and 20 "differences" of two of its games were such races): see Check.
REXCVAR_DEFINE_INT32(renut_hot_guard_patience, 0, "Renut/Diagnostics",
                     "The guard: a difference that repeated in all its passes is looked at again up to this many times, a "
                     "millisecond apart, before it counts. A wrong copy differs every time; another thread that is writing "
                     "what both read (a decoder filling the buffer a mixer reads) has gone by then. 0 (default): three "
                     "passes at once, as before; off because a real difference then holds the thread for that many "
                     "milliseconds. 20 is plenty for a run with banjo_cpu_verify")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_hot_guard_calls, 64, "Banjo/Enhancements",
                     "Native copies of hot game functions: the first N guarded calls of each thread come one after "
                     "the other (each runs the copy and the recompiled original and compares them)")
    .range(0, 4000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_hot_guard_period, 4096, "Banjo/Enhancements",
                     "Native copies of hot game functions: after the first N, one call in P is guarded (rounded up to a "
                     "power of two, at most 1048576). 0 with banjo_hot_guard_calls = 0: no guard at all, every hook "
                     "calls its copy directly (no countdown; bejeweled3-nx's direct dispatch)")
    .range(0, 1 << 20)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-10-22, bejeweled3-nx's method): the bulk list's copies (app/src/cpu/hot/localized_bulk.txt, hooks
// in app/src/cpu/banjo_hot_shard_<k>.cpp) under one master key; each also has its own (category Banjo/Bulk copies).
REXCVAR_DEFINE_BOOL(banjo_cpu_native_bulk, true, "Banjo/Enhancements",
                    "Bulk localized copies: every game function the console profiles found hot that still ran as "
                    "generated code, as a localized copy (registers in C++ locals; tools/localize_native.py --bulk). "
                    "false = all of them back to the generated code (their own keys: banjo_cpu_native_sub_*)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx (2026-11-12; port 121): see BANJO_HOT_POISON (banjo_hot_guest.h).
REXCVAR_DEFINE_BOOL(banjo_hot_poison_dead, false, "Banjo/Enhancements",
                    "Check (hooked builds): after each unguarded run of a copy, overwrite the registers the guard does "
                    "not compare (dead after the return by LiveOut: tools/reg_liveness.py, leaf_dead_stores.py) with "
                    "garbage, so a wrong LiveOut shows. Diagnostic only; costs a test per call")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1272 (MPayne3-nx, maafeu, 2026-12-26): poison_filter.h.
REXCVAR_DEFINE_STRING(banjo_hot_poison_regs, "", "Banjo/Diagnostics",
                      "With banjo_hot_poison_dead: only these registers get garbage, e.g. \"f0-f13,v32-v63,r11,cr6,ctr\", to halve "
                      "towards the one a crash comes from. Empty: every dead one")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(banjo_hot_poison_hooks, "", "Banjo/Diagnostics",
                      "With banjo_hot_poison_dead: only after the copies at these places of the hook list, e.g. \"0-1113\" (the "
                      "log names a range of at most 64). Empty: after every copy")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_hot_bulk_lines, false, "Banjo/Diagnostics",
                    "Verify runs (2026-11-19): about once a minute the guard's report also has a line per reached bulk "
                    "copy ('[hot] bulk reached <name> on|off: N compared, M not comparable'), to see which copies of a "
                    "new list a run reached")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_hot_count, false, "Banjo/Enhancements",
                    "Measurement (PC): every native copy runs in its counting form and logs/hot_counts.txt gets how "
                    "often each block of statements ran, for tools/hot_arm_compare.py. No guard while it is on")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// The hand-written natives' own keys (app/src/cpu/hot/banjo_hand_natives.h; CPU group). Each stands in front of the
// generated copy of its function in every hook that contains it, so its key switches it off in all of them at once
// (the generated copies then run, as before).
REXCVAR_DEFINE_BOOL(banjo_hand_memcpy, true, "Banjo/Enhancements",
                    "Hand-written native of the game's C runtime memcpy (sa2-nx's): overlapping 16/8/4/2-byte moves "
                    "up to 128 bytes, the host's memcpy above; in front of the generated copy in every hook that "
                    "contains it. Declines overlapping forward smears; checked by those hooks' guards")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_hand_memset, true, "Banjo/Enhancements",
                    "Hand-written native of the game's C runtime memset (sa2-nx's): overlapping stores up to 64 "
                    "bytes, the host's memset above; checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_hand_constants, true, "Banjo/Enhancements",
                    "Hand-written native of Direct3D's two shader float-constant writers (sa2-nx's): a plain copy of "
                    "the vectors and the dirty-mask update instead of the emulated unaligned vector loads; checked "
                    "by the guards of the hooks that contain them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(banjo_hand_state_flush, true, "Banjo/Enhancements",
                    "Hand-written native of the two writers of Direct3D's state flush (dirty register words and "
                    "dirty float-constant blocks into PM4 packets in the command buffer): the runs are copied in "
                    "guest byte order instead of word by word through two byte swaps. Declines a run that needs "
                    "more buffer space; checked by the guards of the hooks that contain them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(banjo_hand_audio_filter, true, "Banjo/Enhancements",
                    "Hand-written native of XAudio's per-voice state-variable filter (sub_82B6B258, the audio "
                    "thread's hottest guest function): the filter state in registers and four channels at a time "
                    "(NEON double lanes) instead of a byte-swapped load and store of every value at every sample; "
                    "bit-identical (the same double multiply-adds rounded to float), checked by the guard of its hook")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(banjo_hand_xaudio_mix, true, "Banjo/Enhancements",
                    "Hand-written native of XAudio's ramped channel mix (XAudio's MixFrameBufferChannel, the loop of "
                    "the audio thread's router: a voice's 256 samples times a gain ramp added to a submix channel): "
                    "the same vector multiplies and adds, sixteen samples a step with no store-card mark per vector "
                    "(one for the range); checked by the guard of the router's hook")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// katamari-nx (2026-10-30): Beautiful Katamari's own hand-written natives (cpu/hot/banjo_hand_natives.h, the end).
REXCVAR_DEFINE_BOOL(katamari_hand_matrix_copy, true, "Katamari/Enhancements",
                    "Hand-written native of the game's 4x4 matrix copy (sub_82759C98, the hottest guest function of "
                    "the PC profile): the 64 bytes moved as they are instead of sixteen float loads and stores. "
                    "Declines a signalling NaN and a forward overlap; checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_matrix_multiply, true, "Katamari/Enhancements",
                    "Hand-written native of the game's two 4x4 matrix multiplies (sub_827598C0 in place, sub_82759780 "
                    "with three operands): the same sixteen dot products on registers, each row loaded and stored once "
                    "instead of the emulated unaligned vector loads and byte-by-byte stores; every register the "
                    "original writes is written. Checked by the guards of the hooks that contain them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_matrix_translation, true, "Katamari/Enhancements",
                    "Hand-written native of the game's translation-matrix builder (sub_82759D20): the 16 words "
                    "written at once. Declines a signalling NaN and an overlap; checked by the guards of its hooks")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(katamari_hand_matrix_identity, true, "Katamari/Enhancements",
                    "Hand-written native of the game's identity-matrix builder (sub_827595D0): the 16 words written "
                    "at once; checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_matrix_compare, true, "Katamari/Enhancements",
                    "Hand-written native of the game's matrix comparison within a tolerance (sub_82759A00): the same "
                    "single-precision differences and compares in registers, the stack temporary written once; "
                    "checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_copy_words, true, "Katamari/Enhancements",
                    "Hand-written native of the C runtime's word copy (sub_827E73A8): overlapping 16/8/4/2-byte moves "
                    "instead of byte and word loops; declines a forward overlap; checked by the guards of its hooks")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_string_hash, true, "Katamari/Enhancements",
                    "Hand-written native of the game's string hash (sub_8266AF60, Jenkins' one-at-a-time): the bytes "
                    "walked through a host pointer with the same 64-bit adds and 32-bit shifts; checked by the guards "
                    "of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_vec4_update, true, "Katamari/Enhancements",
                    "Hand-written native of the game's 4-float parameter set with change detection (sub_8271FAD0): "
                    "the four compares and the writes in registers; checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(katamari_hand_matrix_product, true, "Katamari/Enhancements",
                    "Hand-written native of the game's 4x4 matrix product r3 = r4 x r5 (sub_827596B0): the original's sixteen dot products on locals, one write of the result; checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_vector_set, true, "Katamari/Enhancements",
                    "Hand-written native of the game's four-vector and scale set (sub_8270FE40): sixteen words, the scale and the flag in three writes; checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_sphere_box, true, "Katamari/Enhancements",
                    "Hand-written native of the job threads' sphere test against a box (sub_82316A78): no flush-mode switch in the middle (scalar steps mode-free, vector steps checked for denormals), one write of the stack temporary; checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_rotate_vectors, true, "Katamari/Enhancements",
                    "Hand-written native of the game's 3x3 rotation of N vectors (sub_8275A828): the matrix read once instead of for every vector; checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_transform_points, true, "Katamari/Enhancements",
                    "Hand-written native of the game's 4x4 point transform with the divide by w (sub_8275AA88): the separate-output path, one formula per point; the in-place path stays generated; checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_integrate, true, "Katamari/Enhancements",
                    "Hand-written native of the game's integration step of N bodies (sub_8276E3D8): the array's address read once instead of after every store; checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_sine, true, "Katamari/Enhancements",
                    "Hand-written native of the game's sine (sub_824E97F0): the range reduction and the polynomial without the context and stack traffic, the stack temporaries written once; checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// katamari-nx (2026-11-01, rc10).
REXCVAR_DEFINE_BOOL(katamari_hand_transform_chain, true, "Katamari/Enhancements",
                    "Hand-written native of the objects' world transform (sub_82277E70): after its two real calls, "
                    "the matrix chain (copies, products, rotations, two translate calls) in registers instead of "
                    "through guest memory, every byte and register the original leaves; no guard can repeat it, so it "
                    "checks itself against the matrix natives in the original order (see the _verify key)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_transform_chain_verify, false, "Katamari/Enhancements",
                    "Check every call of katamari_hand_transform_chain against the matrix natives in the original's "
                    "order (slow). Off: the first 2000 calls of the run, then one in 256. A difference logs "
                    "\"[hot] DIFFERENCE sub_82277E70\" and switches the register path off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_box_test, true, "Katamari/Enhancements",
                    "Hand-written native of the visibility manager's box test (sub_82265C08, the hot loop of "
                    "sub_822683D0): the eight corners without the store / 4-byte store / reload of each through the "
                    "stack, the loop's invariant merges once, and the next object of the walk prefetched; checked by "
                    "the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(katamari_hand_translate_multiply, true, "Katamari/Enhancements",
                    "Hand-written native of the game's translate-then-multiply (sub_8223A970): the matrix copy, the "
                    "translation matrix and the product in registers, the frame's bytes as the original leaves them; "
                    "checked by the guards of the hooks that contain it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 438 (2026-11-30; Theft4-NX's theft4_merged_loads_verify, its U31 c2a5bf5): the PC test of the copies' merged
// vector loads (tools/localize_native.py, merge_vector_loads; cpu/hot/banjo_merged_loads.h, Check). The guard compares a
// copy only when it does not reach a call outside itself; this compares every merged load the run makes. Only in a
// build with CMake RENUT_HOT_MERGED_LOADS_VERIFY (on the files that compile copies); elsewhere the key is read by
// nothing.
REXCVAR_DEFINE_BOOL(banjo_hot_merged_loads_verify, false, "Banjo/Enhancements",
                    "Test: every merged lvlx / lvrx / vor load of the copies also makes the original two loads at the "
                    "same addresses and compares the three vectors (\"[hot] DIFFERENCE merged load\"; a count line at "
                    "each power of two and every 2^22 checks). Only in a build with RENUT_HOT_MERGED_LOADS_VERIFY")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#if defined(RENUT_HOT_MERGED_LOADS_VERIFY)
namespace banjo::hot::merged_loads {
bool VerifyKey() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(banjo_hot_merged_loads_verify)); });
  return on;
}
void Checked(bool same, uint32_t e1) {
  static std::atomic<uint64_t> checked{0}, differ{0};
  const uint64_t n = checked.fetch_add(1, std::memory_order_relaxed) + 1;
  if (!same && differ.fetch_add(1, std::memory_order_relaxed) < 16)
    REXLOG_WARN("[hot] DIFFERENCE merged load at {:08X} (the lvlx / lvrx / vor against the merged load)", e1);
  if ((n & (n - 1)) == 0 || (n & ((1ull << 22) - 1)) == 0)  // at 1, 2, 4, ... and every 2^22
    REXLOG_INFO("[hot] merged loads (banjo_hot_merged_loads_verify): {} checked, {} differ", n,
                differ.load(std::memory_order_relaxed));
}
}  // namespace banjo::hot::merged_loads
#endif

#if defined(RENUT_RESET_GUARD)
#include "cpu/reset_guard.h"  // (port 1288; put in front of the loops by tools/reset_guard.py)
#include <rex/trail.h>
REXCVAR_DEFINE_BOOL(renut_reset_guard, true, "Banjo/Enhancements",
                    "Loops that clear the same fields of every object of a list leave out the objects whose 4 KB page nobody has stored to since "
                    "the loop found them clean twice (a second bit in the page's store card). In-run A/B 1022. false: the loops as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_reset_guard_verify, 64, "Banjo/Enhancements",
                     "Every n-th run of such a loop looks at the left-out objects too. One that was written unseen (a writer that marks no "
                     "page, which no test has met): logged ([reset guard]), put right at once, and that loop runs whole from then on. 16: a "
                     "test run. 0: never looked")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1560 (2026-12-27): what the guard itself costs (cpu/reset_guard.h says what each is).
REXCVAR_DEFINE_BOOL(renut_reset_guard_list_front, true, "Banjo/Enhancements",
                    "The reset guard's proof that a list is unwritten asks the page in front of the list only when the list begins in its page's first "
                    "256 bytes. In-run A/B 654. false: always (a list behind a busy page is compared word by word at every run)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1560 (2026-12-27): 32 since the console run C82_G32 (hub, 43 pairs): the game's main thread -0.081 ms a frame,
// lower in 37 of 42 pairs, the drawing thread unchanged. 12, the estimate's choice, had five pairs only and the same mean. (0 from port 1592 until then.)
REXCVAR_DEFINE_INT32(renut_reset_guard_ahead, 32, "Banjo/Enhancements",
                     "The reset guard asks for the objects it looks at this many ahead, over all of a run's pages, into the second-level cache. In-run "
                     "A/B 655. 0: eight ahead within a page, into the first-level cache, as before; at most 64")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// (off since the console run of 2026-12-27, C74_AB: no gain; the list proof above leaves too few armings to save, and a page left alone is looked at whole)
REXCVAR_DEFINE_BOOL(renut_reset_guard_patience, false, "Banjo/Enhancements",
                    "A page the reset guard found written four times in a row is watched at every eighth run only. In-run A/B 656. false: at every run")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_reset_guard_helper, true, "Banjo/Enhancements",
                    "The memory helper (memory_trail) looks at the reset guard's objects half a frame before the game's thread comes to them, where their pages "
                    "are written for the last time that early; the game's thread then leaves them out. In-run A/B 690. false: the game's thread looks at them itself")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1855 (2026-12-28): a quarter of the guard's console samples waited for words of its own.
REXCVAR_DEFINE_BOOL(renut_reset_guard_ask_own, true, "Banjo/Enhancements",
                    "The reset guard asks for its own words in time too (the lines of its list of addresses, the next run's plan and cards); needs "
                    "renut_reset_guard_ahead. Hints only. In-run A/B 691. false: only the objects are asked for, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace rex::reset_guard {
void ReadKeys() {
  g_list_front_seldom = REXCVAR_GET(renut_reset_guard_list_front);
  g_patience = REXCVAR_GET(renut_reset_guard_patience);
  g_ask_own = REXCVAR_GET(renut_reset_guard_ask_own);
  const int32_t ahead = REXCVAR_GET(renut_reset_guard_ahead);
  g_ahead = ahead <= 0 ? 0 : uint32_t(ahead) < kMostAhead ? uint32_t(ahead) : kMostAhead;
  g_verify_every = uint32_t(REXCVAR_GET(renut_reset_guard_verify) > 0 ? REXCVAR_GET(renut_reset_guard_verify) : 0);
  g_on = REXCVAR_GET(renut_reset_guard) && banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, true);
  if (g_on) REXLOG_INFO("[reset guard] on (verify every {})", g_verify_every);
  if (g_on && REXCVAR_GET(renut_reset_guard_helper)) rex::trail::Beside(&AheadWork);  // (port 1852)
}
}  // namespace rex::reset_guard
#endif
// Port of the SDK library natives of Project Gotham Racing 4 (tools/port_natives.py; cpu/hot/sdk/katamari_sdk_natives.h): their
// group switch, a bit a group, set = off: 1 C runtime, 2 maths, 4 printf, 8 XAudio sample loops, 16 XAudio glue, 32 Direct3D-side.
// The word is read at the first call of any of them (banjo_cpu_enhancements off turns them all off, as the other natives). The
// whole set is also a build switch: CMake RENUT_KATAMARI_SDK_NATIVES.
REXCVAR_DEFINE_INT32(katamari_sdk_natives_off, 0, "Katamari/Enhancements",
                     "The XDK library natives ported from Project Gotham Racing 4 (C runtime, XAudio, XAudio2 / XMA, Direct3D's "
                     "XGraphics: the functions that are the same instructions in this game), switched off a group a bit: 1 C "
                     "runtime, 2 maths, 4 printf and parsing, 8 XAudio sample loops, 16 XAudio glue, 32 Direct3D-side (63: all). "
                     "Checked by the guards of the hooks that contain them")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace banjo::renut_gpu {
int g_katamari_sdk_off = -1;  // -1: not read yet
int KatamariSdkInit() {
  int word = int(REXCVAR_GET(katamari_sdk_natives_off)) & 63;
  if (!banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, true)) word = 63;
  if (g_katamari_sdk_off < 0) {
    g_katamari_sdk_off = word;
    REXLOG_INFO("[hot] SDK library natives ported from PGR4 (katamari_sdk_natives_off): groups off {:#x}", word);
  }
  return g_katamari_sdk_off;
}
}  // namespace banjo::renut_gpu

namespace banjo::hand {

uint8_t g_state[kNatives] = {};

namespace {
constexpr const char* kNames[kBaseNatives] = {"memcpy", "memset", "constant writers", "state flush writers",
                                          "XAudio voice filter", "XAudio channel mix", "matrix copy",
                                          "matrix multiplies", "translation matrix", "identity matrix",
                                          "matrix comparison", "word copy", "string hash",
                                          "4-float parameter set", "matrix product", "four-vector set", "sphere-in-box test", "vector rotation", "point transform", "body integration", "sine", "transform chain", "box test", "translate and multiply"};
constexpr const char* kKeys[kBaseNatives] = {"banjo_hand_memcpy", "banjo_hand_memset", "banjo_hand_constants",
                                         "banjo_hand_state_flush", "banjo_hand_audio_filter",
                                         "banjo_hand_xaudio_mix", "katamari_hand_matrix_copy",
                                         "katamari_hand_matrix_multiply", "katamari_hand_matrix_translation",
                                         "katamari_hand_matrix_identity", "katamari_hand_matrix_compare",
                                         "katamari_hand_copy_words", "katamari_hand_string_hash",
                                         "katamari_hand_vec4_update", "katamari_hand_matrix_product", "katamari_hand_vector_set", "katamari_hand_sphere_box", "katamari_hand_rotate_vectors", "katamari_hand_transform_points", "katamari_hand_integrate", "katamari_hand_sine", "katamari_hand_transform_chain", "katamari_hand_box_test", "katamari_hand_translate_multiply"};
bool Own(uint32_t which) {
  return which == kMemcpy           ? bool(REXCVAR_GET(banjo_hand_memcpy))
         : which == kMemset         ? bool(REXCVAR_GET(banjo_hand_memset))
         : which == kConstants      ? bool(REXCVAR_GET(banjo_hand_constants))
         : which == kFlush          ? bool(REXCVAR_GET(banjo_hand_state_flush))
         : which == kAudioFilter    ? bool(REXCVAR_GET(banjo_hand_audio_filter))
         : which == kXAudioMix      ? bool(REXCVAR_GET(banjo_hand_xaudio_mix))
         : which == kMatCopy        ? bool(REXCVAR_GET(katamari_hand_matrix_copy))
         : which == kMatMul         ? bool(REXCVAR_GET(katamari_hand_matrix_multiply))
         : which == kMatTranslation ? bool(REXCVAR_GET(katamari_hand_matrix_translation))
         : which == kMatIdentity    ? bool(REXCVAR_GET(katamari_hand_matrix_identity))
         : which == kMatCompare     ? bool(REXCVAR_GET(katamari_hand_matrix_compare))
         : which == kCopyWords      ? bool(REXCVAR_GET(katamari_hand_copy_words))
         : which == kStringHash     ? bool(REXCVAR_GET(katamari_hand_string_hash))
         : which == kMatProduct     ? bool(REXCVAR_GET(katamari_hand_matrix_product))
         : which == kVecSet         ? bool(REXCVAR_GET(katamari_hand_vector_set))
         : which == kSphereBox      ? bool(REXCVAR_GET(katamari_hand_sphere_box))
         : which == kRotate         ? bool(REXCVAR_GET(katamari_hand_rotate_vectors))
         : which == kTransform      ? bool(REXCVAR_GET(katamari_hand_transform_points))
         : which == kIntegrate      ? bool(REXCVAR_GET(katamari_hand_integrate))
         : which == kSine           ? bool(REXCVAR_GET(katamari_hand_sine))
         : which == kXformChain     ? bool(REXCVAR_GET(katamari_hand_transform_chain))
         : which == kBoxTest        ? bool(REXCVAR_GET(katamari_hand_box_test))
         : which == kXlateMul       ? bool(REXCVAR_GET(katamari_hand_translate_multiply))
                                    : bool(REXCVAR_GET(katamari_hand_vec4_update));
}
// Port 2079: a game's own natives (cpu/hot/own_natives.h; none in the base) have an address for a name; Own() above answers for them with the game's
// own keys, <game>_hand_natives and <game>_hand_off.
std::string NameOf(uint32_t which) {
  return which < kBaseNatives ? std::string(kNames[which]) : fmt::format("sub_{:08X}", kOwnAddresses[which - kBaseNatives]);
}
const char* KeyOf(uint32_t which) { return which < kBaseNatives ? kKeys[which] : "<game>_hand_natives / <game>_hand_off"; }
// banjo_hot_count: calls by size, bucket 0 = size 0, bucket k = sizes [2^(k-1), 2^k).
std::atomic<uint64_t> g_sizes[kNatives][34];
}  // namespace

// May run on several threads at once for the first call: every one of them stores the same value.
uint8_t Init(uint32_t which) {
  const uint8_t state = banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, Own(which)) ? 2 : 1;
  if (g_state[which] == 0)
    REXLOG_INFO("[hot] hand-written native of the {} ({}): {}", NameOf(which), KeyOf(which), state == 2 ? "ON" : "off");
  g_state[which] = state;
  return state;
}

// Port 1291: a build whose natives' keys are fixed (app/CMakeLists.txt, RENUT_NATIVES_FIXED) says at the start which key asks for something else.
void FixedKeysCheck() {
#if defined(RENUT_NATIVES_FIXED_OFF)
  for (uint32_t k = 0; k < kNatives; ++k) {
    const bool wanted = banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, Own(k));
    if (wanted != On(k)) {
      REXLOG_WARN("[hot] {} = {} has no effect: this build holds the native of the {} {} (build it with RENUT_NATIVES_FIXED=OFF)", KeyOf(k), wanted,
                  NameOf(k), On(k) ? "on" : "off");
    }
  }
  int sdk = int(REXCVAR_GET(katamari_sdk_natives_off)) & 63;
  if (!banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, true)) sdk = 63;
  if (unsigned(sdk) != (unsigned(RENUT_NATIVES_SDK_FIXED_OFF) & 63u)) {
    REXLOG_WARN("[hot] katamari_sdk_natives_off = {} has no effect: this build holds {} (build it with RENUT_NATIVES_FIXED=OFF)", sdk,
                unsigned(RENUT_NATIVES_SDK_FIXED_OFF));
  }
  uint32_t off = 0;
  for (uint32_t k = 0; k < kNatives; ++k) off += !On(k);
  REXLOG_INFO("[hot] the hand natives' keys are fixed in this build: {} of {} off, SDK groups off {:#x} (ports 1291, 2079)", off, uint32_t(kNatives),
              unsigned(RENUT_NATIVES_SDK_FIXED_OFF));
#endif
}

void Count(uint32_t which, uint32_t n) {
  g_sizes[which][n ? 32 - __builtin_clz(n) : 0].fetch_add(1, std::memory_order_relaxed);
}

}  // namespace banjo::hand

namespace banjo::hot {

namespace {

Hook* g_hooks = nullptr;  // every hook (static initialisation, one thread)

// The buffers of one guarded call. A guarded call can contain others (the recompiled original calls hooked
// functions, itself among them), so a thread has one of these per nesting depth. Reached only from Check: the
// thread_local costs the guarded calls alone.
struct Scratch {
  WriteLog log;
  std::vector<Region> ranges;
  std::vector<uint8_t> before;
  std::vector<uint8_t> native_out;
  PPCContext in;  // the registers the call came with
  size_t bytes = 0;
};
struct ThreadScratch {
  std::vector<Scratch*> frames;  // live as long as the thread (guest threads are few and long-lived)
  uint32_t depth = 0;
};
ThreadScratch& Thread() {
  static thread_local ThreadScratch* scratch = nullptr;
  if (!scratch) scratch = new ThreadScratch;
  return *scratch;
}
struct ScratchFrame {
  ThreadScratch& thread;
  Scratch& scratch;
  explicit ScratchFrame(ThreadScratch& t) : thread(t), scratch(Take(t)) {}
  ~ScratchFrame() {
    --thread.depth;
    // A guarded call that wrote megabytes (a memset of a loader's buffer among a thread's first calls) leaves its
    // log and its two copies of those bytes behind, about four times what it wrote, for as long as the thread
    // lives. On the console that memory is the same that textures and the driver need: large ones are given back.
    constexpr size_t kKeepBytes = 256u << 10;
    if (size_t(scratch.log.capacity) * sizeof(WriteLog::Entry) > kKeepBytes) {
      std::free(scratch.log.entries);
      scratch.log.entries = nullptr;
      scratch.log.capacity = scratch.log.count = 0;
    }
    if (scratch.ranges.capacity() * sizeof(Region) > kKeepBytes) std::vector<Region>().swap(scratch.ranges);
    if (scratch.before.capacity() > kKeepBytes) std::vector<uint8_t>().swap(scratch.before);
    if (scratch.native_out.capacity() > kKeepBytes) std::vector<uint8_t>().swap(scratch.native_out);
  }
  static Scratch& Take(ThreadScratch& t) {
    if (t.depth == t.frames.size()) t.frames.push_back(new Scratch);
    return *t.frames[t.depth++];
  }
};

bool GuestCodeMatches(const Hook& h, const uint8_t* base) {
  uint64_t fnv = 0xCBF29CE484222325ull;
  for (uint32_t r = 0; r < h.code_ranges; ++r) {
    const uint8_t* p = base + h.code[r].address;
    for (uint32_t i = 0; i < h.code[r].bytes; ++i) {
      fnv ^= p[i];
      fnv *= 0x100000001B3ull;
    }
  }
  if (fnv == h.code_hash) return true;
  REXLOG_WARN("[hot] {} ({}): the game code at {:08X} is not the code the copy was made from (hash {:016X}, expected "
              "{:016X}); it stays off",
              h.name, h.key, h.code[0].address, fnv, h.code_hash);
  return false;
}

const PPCRegister* Gpr(const PPCContext& c, int n) {
  switch (n) {
#define G(i) \
  case i:    \
    return &c.r##i;
    G(0) G(1) G(2) G(3) G(4) G(5) G(6) G(7) G(8) G(9) G(10) G(11) G(12) G(13) G(14) G(15) G(16) G(17) G(18) G(19)
    G(20) G(21) G(22) G(23) G(24) G(25) G(26) G(27) G(28) G(29) G(30) G(31)
#undef G
  }
  return nullptr;
}
const PPCRegister* Fpr(const PPCContext& c, int n) { return &c.f0 + n; }    // f0..f31 are consecutive
const PPCVRegister* Vr(const PPCContext& c, int n) { return &c.v0 + n; }    // v0..v127 are consecutive
const PPCCRRegister* Cr(const PPCContext& c, int n) { return &c.cr0 + n; }  // cr0..cr7 are consecutive

// First difference between two contexts (every register but the hook's skip set), or an empty string. a: the copy;
// b: the original.
// blur-nx (2026-11-13, #69, banjo_cpu_verify_nan_sign): x and y are the same NaN but for the sign bit.
bool NanSignOnly64(uint64_t x, uint64_t y) {
  return (x ^ y) == 0x8000000000000000ull && (x & 0x7FF0000000000000ull) == 0x7FF0000000000000ull &&
         (x & 0x000FFFFFFFFFFFFFull) != 0;
}
bool NanSignOnly128(const PPCVRegister& x, const PPCVRegister& y) {
  for (int k = 0; k < 4; ++k) {
    const uint32_t a = x.u32[k], b = y.u32[k];
    if (a != b && !((a ^ b) == 0x80000000u && (a & 0x7F800000u) == 0x7F800000u && (a & 0x007FFFFFu) != 0))
      return false;
  }
  return true;
}

std::string CompareRegisters(const PPCContext& a, const PPCContext& b, const RegSkip& skip) {
  static std::atomic<int8_t> nan_sign_slot{0};  // port 1178
  const bool nan_sign = ::rex::LatchedFlag(nan_sign_slot, [] { return bool(REXCVAR_GET(banjo_cpu_verify_nan_sign)); });
  for (int i = 0; i < 32; ++i) {
    if ((skip.gpr >> i) & 1) continue;
    if (Gpr(a, i)->u64 != Gpr(b, i)->u64)
      return fmt::format("r{} copy={:#018x} original={:#018x}", i, Gpr(a, i)->u64, Gpr(b, i)->u64);
  }
  for (int i = 0; i < 32; ++i) {
    if ((skip.fpr >> i) & 1) continue;
    if (Fpr(a, i)->u64 != Fpr(b, i)->u64) {
      if (nan_sign && NanSignOnly64(Fpr(a, i)->u64, Fpr(b, i)->u64)) {
        g_guard_nan_sign_only.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      return fmt::format("f{} copy={:#018x} original={:#018x}", i, Fpr(a, i)->u64, Fpr(b, i)->u64);
    }
  }
  for (int i = 0; i < 128; ++i) {
    if ((skip.vr[i >> 6] >> (i & 63)) & 1) continue;
    if (std::memcmp(Vr(a, i)->u8, Vr(b, i)->u8, 16) != 0) {
      if (nan_sign && NanSignOnly128(*Vr(a, i), *Vr(b, i))) {
        g_guard_nan_sign_only.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      const auto* x = Vr(a, i)->u32;
      const auto* y = Vr(b, i)->u32;
      return fmt::format("v{} copy={:08x}{:08x}{:08x}{:08x} original={:08x}{:08x}{:08x}{:08x}", i, x[0], x[1], x[2],
                         x[3], y[0], y[1], y[2], y[3]);
    }
  }
  for (int i = 0; i < 8; ++i) {
    if ((skip.cr >> i) & 1) continue;
    if (Cr(a, i)->raw() != Cr(b, i)->raw())
      return fmt::format("cr{} copy={:x} original={:x}", i, Cr(a, i)->raw(), Cr(b, i)->raw());
  }
  if (!skip.ctr && a.ctr.u64 != b.ctr.u64) return fmt::format("ctr copy={:#x} original={:#x}", a.ctr.u64, b.ctr.u64);
  if (!skip.xer && (a.xer.so != b.xer.so || a.xer.ov != b.xer.ov || a.xer.ca != b.xer.ca)) return "xer";
  if (a.reserved.u64 != b.reserved.u64) return "reserved";
  if (a.lr != b.lr) return fmt::format("lr copy={:#x} original={:#x}", uint64_t(a.lr), uint64_t(b.lr));
  if (a.vscr_sat != b.vscr_sat) return "vscr_sat";
  // Only the guest-visible bits (rounding, flush): the host's sticky exception flags may differ harmlessly.
  constexpr uint32_t kGuest = rex::ppc::FPSCRRegister::GuestMask;
  if ((a.fpscr.csr & kGuest) != (b.fpscr.csr & kGuest))
    return fmt::format("fpscr.csr copy={:#x} original={:#x}", a.fpscr.csr, b.fpscr.csr);
  return {};
}

void AddRanges(const WriteLog& log, std::vector<Region>& ranges) {
  for (uint32_t i = 0; i < log.count; ++i) ranges.push_back({log.entries[i].addr, log.entries[i].len});
}

// Sorted, without overlaps.
void Merge(std::vector<Region>& ranges) {
  rex::ColdSort(ranges.begin(), ranges.end(), [](const Region& a, const Region& b) { return a.addr < b.addr; });
  size_t n = 0;
  for (const Region& r : ranges) {
    if (n && uint64_t(ranges[n - 1].addr) + ranges[n - 1].len >= r.addr) {
      const uint64_t end = std::max(uint64_t(ranges[n - 1].addr) + ranges[n - 1].len, uint64_t(r.addr) + r.len);
      ranges[n - 1].len = uint32_t(end - ranges[n - 1].addr);
    } else {
      ranges[n++] = r;
    }
  }
  ranges.resize(n);
}

// Port 74 (its idea 35): what one logged form wrote (its ranges merged and sorted, their bytes after it; `at` the
// ranges' offsets).
struct Written {
  std::vector<Region> ranges;
  std::vector<size_t> at;
  std::vector<uint8_t> bytes;
};

void CaptureWritten(const WriteLog& log, uint8_t* base, Written& w) {
  w.ranges.clear();
  w.at.clear();
  w.bytes.clear();
  AddRanges(log, w.ranges);
  Merge(w.ranges);
  for (const Region& r : w.ranges) {
    w.at.push_back(w.bytes.size());
    const uint8_t* p = Raw(base, r.addr);
    w.bytes.insert(w.bytes.end(), p, p + r.len);
  }
}

// The kept buffers back to small after a big call (sasrt-nx's batch 2 audit, finding 8, as ScratchFrame's rule).
void TrimWritten(Written& w) {
  if (w.bytes.capacity() > (256u << 10)) {
    w.bytes = {};
    w.ranges = {};
    w.at = {};
  }
}

// tabletennis-nx (2026-12-11): the guard's detail (g_guard_detail).
Written& DetailNative() {
  static thread_local Written w;
  return w;
}
Written& DetailReference() {
  static thread_local Written w;
  return w;
}
std::string WrittenWindow(const Written& w, uint32_t from, uint32_t len) {
  std::string h;
  for (uint32_t b = 0; b < len; ++b) {
    const uint32_t a = from + b;
    std::string byte = "..";
    for (size_t k = 0; k < w.ranges.size(); ++k)
      if (a >= w.ranges[k].addr && a - w.ranges[k].addr < w.ranges[k].len) {
        byte = fmt::format("{:02x}", w.bytes[w.at[k] + (a - w.ranges[k].addr)]);
        break;
      }
    h += (b && !(b & 3) ? " " : "") + byte;
  }
  return h;
}

// The byte at guest address x after the form that wrote `w` (memory as it is now where the form did not write: both
// forms are rolled back when this runs, so that is the state before either). A binary search (finding 7).
uint8_t AfterForm(const Written& w, uint8_t* base, uint32_t x) {
  auto it = std::upper_bound(w.ranges.begin(), w.ranges.end(), x,
                             [](uint32_t v, const Region& r) { return v < r.addr; });
  if (it != w.ranges.begin()) {
    --it;
    if (uint64_t(x) < uint64_t(it->addr) + it->len) return w.bytes[w.at[size_t(it - w.ranges.begin())] + (x - it->addr)];
  }
  return *Raw(base, x);
}

bool PrefixEqual(uint8_t* base, const Written& a, const Written& b, std::string& where) {
  std::vector<Region> all = a.ranges;
  all.insert(all.end(), b.ranges.begin(), b.ranges.end());
  Merge(all);
  for (const Region& r : all) {
    for (uint32_t k = 0; k < r.len; ++k) {
      const uint32_t x = r.addr + k;
      const uint8_t va = AfterForm(a, base, x), vb = AfterForm(b, base, x);
      if (va != vb) {
        where = fmt::format("memory {:#010x} copy={:#04x} original={:#04x}", x, va, vb);
        return false;
      }
    }
  }
  return true;
}

std::atomic<int64_t> g_last_report_ms{0};
int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void WriteCounts() {
  FILE* f = std::fopen("logs/hot_counts.txt", "w");
  if (!f) return;
  std::fprintf(f, "# banjo_hot_count: <function> <block> <entries>   (tools/hot_arm_compare.py)\n");
  for (Hook* h = g_hooks; h; h = h->next) {
    for (uint32_t i = 0; i < h->hit_count; ++i) {
      const uint64_t n = h->hits[i].load(std::memory_order_relaxed);
      if (n) std::fprintf(f, "%s %u %llu\n", h->name, i, static_cast<unsigned long long>(n));
    }
  }
  std::fclose(f);
}

}  // namespace

// pgr4-nx (2026-12-16; blur-nx 2026-11-16): banjo_hot_guest.h. The natives the guard cannot compare decline while a guarded
// call runs on this thread, so the guard compares the exact copy with the original and they run only outside the compares.
#if BANJO_HOT_GUARD_FORMS
bool GuardBusy() noexcept { return Thread().depth != 0; }
#endif

Hook::Hook(const char* name_, const char* key_, PPCFunc* orig_, void (*native_)(PPCContext&, uint8_t*),
           void (*native_logged_)(PPCContext&, uint8_t*, Logged&),
           void (*reference_logged_)(PPCContext&, uint8_t*, Logged&), void (*native_counted_)(PPCContext&, uint8_t*),
           std::atomic<uint64_t>* hits_, uint32_t hit_count_, const CodeRange* code_, uint32_t code_ranges_,
           uint64_t code_hash_, bool (*own_)(), uint32_t slot_, const RegSkip* skip_, bool bulk_)
    : name(name_),
      key(key_),
      orig(orig_),
      native(native_),
      native_logged(native_logged_),
      reference_logged(reference_logged_),
      native_counted(native_counted_),
      hits(hits_),
      hit_count(hit_count_),
      code(code_),
      code_ranges(code_ranges_),
      code_hash(code_hash_),
      own(own_),
      slot(slot_),
      skip(skip_),
      bulk(bulk_) {
  // In list order: the hooks are defined in the order of banjo_hot_list.inc, so append.
  Hook** tail = &g_hooks;
  while (*tail) tail = &(*tail)->next;
  *tail = this;
}

// sasrt-nx (2026-11-11, port 81; machine copies in place): the in-place copies' records
// (banjo_hot_guest.h), in list order within a file. Both pointers are constant-initialised, so a record of any file
// may append before this file's own dynamic initialisation has run.
#if REX_CVAR_TABLE
// Port 1490 (idea 6905): the records are constant data in the section rex_in_place (banjo_hot_guest.h), and the linker keeps
// them because the section's bounds are named here. The order is the one the constructors made: the source files as the
// linker has them, in each the order in the file (which the compiler does not promise for the records themselves).
extern "C" {
extern InPlaceCopy __start_rex_in_place[] __attribute__((weak, visibility("hidden")));
extern InPlaceCopy __stop_rex_in_place[] __attribute__((weak, visibility("hidden")));
}
namespace {
[[gnu::cold, maybe_unused]] std::vector<const InPlaceCopy*> InPlaceCopies() {
  std::vector<std::pair<uint64_t, const InPlaceCopy*>> records;
  std::vector<uint32_t> files;
  for (const InPlaceCopy* c = __start_rex_in_place; c != __stop_rex_in_place; ++c) {
    const size_t file = size_t(std::find(files.begin(), files.end(), c->unit) - files.begin());
    if (file == files.size()) files.push_back(c->unit);
    records.emplace_back(uint64_t(file) << 32 | c->order, c);
  }
  rex::ColdSort(records.begin(), records.end());
  std::vector<const InPlaceCopy*> list;
  list.reserve(records.size());
  for (const auto& r : records) list.push_back(r.second);
  return list;
}
}  // namespace
#else
namespace {
InPlaceCopy* g_in_place_list = nullptr;
InPlaceCopy** g_in_place_tail = &g_in_place_list;

[[maybe_unused]] std::vector<const InPlaceCopy*> InPlaceCopies() {
  std::vector<const InPlaceCopy*> list;
  for (const InPlaceCopy* c = g_in_place_list; c; c = c->next) list.push_back(c);
  return list;
}
}  // namespace

InPlaceCopy::InPlaceCopy(const char* name_, const char* key_, bool on_, bool bulk_, bool (*own_)())
    : name(name_), key(key_), on(on_), bulk(bulk_), own(own_) {
  *g_in_place_tail = this;
  g_in_place_tail = &next;
}
#endif

bool WriteLog::Grow() {
  if (capacity >= kMaxEntries) return false;
  const uint32_t wanted = capacity ? capacity * 2 : 4096;
  auto* grown = static_cast<Entry*>(std::realloc(entries, size_t(wanted) * sizeof(Entry)));
  if (!grown) return false;
  entries = grown;
  capacity = wanted;
  return true;
}

namespace {
// sasrt-nx (2026-11-11, port 72): a background thread started from a guest thread (InitHook runs on one). On the Switch a libnx
// thread: a std::thread created from the SDK's Horizon threads threw std::system_error at detach and terminated the
// game at its start (run gv3, 2026-11-11 02:22; Ryujinx's stack: InitHook -> call_once -> std::thread::detach ->
// __cxa_throw -> terminate), as masseffect_deferred_recording.cpp found for a pthread. Priority 0x3B (an application's
// lowest: 0x3F was refused on the console, gv3's second run), any core.
void StartBackground(void (*fn)(void*), void* arg) {
#if REX_PLATFORM_SWITCH
  static ::Thread threads[4];  // (qualified: the namespace has a Thread of its own)
  static std::atomic<int> used{0};
  const int k = used.fetch_add(1, std::memory_order_relaxed);
  if (k >= 4 || !R_SUCCEEDED(::threadCreate(&threads[k], fn, arg, nullptr, 256 * 1024, 0x3B, -2)) ||
      !R_SUCCEEDED(::threadStart(&threads[k])))
    REXLOG_WARN("[hot] a background thread could not be started ({} of 4)", k + 1);
#else
  std::thread([fn, arg] { fn(arg); }).detach();
#endif
}

}  // namespace

#if defined(REX_VMX_FLOAT_HELPERS)
namespace {
// Port 72: sasrt-nx's fuzz test of its idea 43 (sasrt_test_vmx_fuzz above).
struct FuzzStat {
  uint64_t lanes = 0, differ = 0, special = 0;
  uint32_t max_ulp = 0;
  uint32_t worst_in[3] = {0, 0, 0};
  double max_abs = 0.0;  // sasrt-nx (2026-11-11): vlogefp's measure (its 360 bound is absolute: 1/32)
  uint32_t worst_abs_in = 0;
};
uint32_t UlpApart(uint32_t a, uint32_t b) {
  auto key = [](uint32_t v) { return (v & 0x80000000u) ? 0x80000000u - (v & 0x7FFFFFFFu) : 0x80000000u + v; };
  const uint32_t x = key(a), y = key(b);
  return x > y ? x - y : y - x;
}
void FuzzNote(FuzzStat& st, uint32_t exact, uint32_t fast, uint32_t a, uint32_t b, uint32_t c) {
  ++st.lanes;
  if (exact == fast) return;
  ++st.differ;
  const bool nan_e = (exact & 0x7FFFFFFFu) > 0x7F800000u, nan_f = (fast & 0x7FFFFFFFu) > 0x7F800000u;
  const bool inf_e = (exact & 0x7FFFFFFFu) == 0x7F800000u, inf_f = (fast & 0x7FFFFFFFu) == 0x7F800000u;
  if (nan_e != nan_f || inf_e != inf_f || ((exact ^ fast) & 0x80000000u)) {
    ++st.special;
    return;
  }
  if (nan_e) return;  // both NaN (payloads aside)
  const uint32_t u = UlpApart(exact, fast);
  if (u > st.max_ulp) {
    st.max_ulp = u;
    st.worst_in[0] = a, st.worst_in[1] = b, st.worst_in[2] = c;
  }
  float fe, ff;
  std::memcpy(&fe, &exact, 4);
  std::memcpy(&ff, &fast, 4);
  if (const double d = std::fabs(double(fe) - double(ff)); d > st.max_abs) {
    st.max_abs = d;
    st.worst_abs_in = a;
  }
}
void VmxFuzz(int millions) {
  uint64_t fpcr;
  __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
  __asm__ __volatile__("msr fpcr, %0" ::"r"(fpcr | (1ull << 24)) : "memory");  // FZ, as the game's VMX code runs
  uint64_t s = 0x9E3779B97F4A7C15ull;
  auto next = [&s] {
    s ^= s << 13, s ^= s >> 7, s ^= s << 17;
    return uint32_t(s);
  };
  static const uint32_t kSpecial[] = {0x00000000u, 0x80000000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7F800001u,
                                      0x00000001u, 0x807FFFFFu, 0x00800000u, 0x3F800000u, 0xBF800000u, 0x7F7FFFFFu};
  FuzzStat rs, re, ma, nm, lg;
  const uint64_t n = uint64_t(millions) * 1000000ull / 4 + 3;
  for (uint64_t i = 0; i < n; ++i) {
    alignas(16) uint32_t a[4], b[4], c[4], e[4], f[4];
    for (int k = 0; k < 4; ++k) {
      a[k] = i < 3 ? kSpecial[(i * 4 + k) % 12] : next();
      b[k] = next();
      c[k] = next();
    }
    const simde__m128 va = simde_mm_load_ps(reinterpret_cast<const float*>(a));
    const simde__m128 vb = simde_mm_load_ps(reinterpret_cast<const float*>(b));
    const simde__m128 vc = simde_mm_load_ps(reinterpret_cast<const float*>(c));
    simde_mm_store_ps(reinterpret_cast<float*>(e), simde_mm_div_ps(simde_mm_set1_ps(1), simde_mm_sqrt_ps(va)));
    simde_mm_store_ps(reinterpret_cast<float*>(f), rex_vrsqrtefp_fast_(va));
    for (int k = 0; k < 4; ++k) FuzzNote(rs, e[k], f[k], a[k], 0, 0);
    simde_mm_store_ps(reinterpret_cast<float*>(e), simde_mm_div_ps(simde_mm_set1_ps(1), va));
    simde_mm_store_ps(reinterpret_cast<float*>(f), rex_vrefp_fast_(va));
    for (int k = 0; k < 4; ++k) FuzzNote(re, e[k], f[k], a[k], 0, 0);
    simde_mm_store_ps(reinterpret_cast<float*>(e), simde_mm_add_ps(simde_mm_mul_ps(va, vb), vc));
    simde_mm_store_ps(reinterpret_cast<float*>(f), rex_vmaddfp_fused_(va, vb, vc));
    for (int k = 0; k < 4; ++k) FuzzNote(ma, e[k], f[k], a[k], b[k], c[k]);
    // sasrt-nx (2026-11-11 ~10:00): vnmsubfp fused and the vlogefp estimate.
    simde_mm_store_ps(reinterpret_cast<float*>(e),
                      simde_mm_xor_ps(simde_mm_sub_ps(simde_mm_mul_ps(va, vb), vc),
                                      simde_mm_castsi128_ps(simde_mm_set1_epi32(int(0x80000000)))));
    simde_mm_store_ps(reinterpret_cast<float*>(f), rex_vnmsubfp_fused_(va, vb, vc));
    for (int k = 0; k < 4; ++k) FuzzNote(nm, e[k], f[k], a[k], b[k], c[k]);
    simde_mm_store_ps(reinterpret_cast<float*>(e), rex_vlogefp_exact_(va));
    simde_mm_store_ps(reinterpret_cast<float*>(f), rex_vlogefp_fast_(va));
    for (int k = 0; k < 4; ++k) FuzzNote(lg, e[k], f[k], a[k], 0, 0);
  }
  __asm__ __volatile__("msr fpcr, %0" ::"r"(fpcr) : "memory");
  for (const auto& [name, st] : {std::pair<const char*, const FuzzStat&>{"vrsqrtefp", rs}, {"vrefp", re},
                                 {"vmaddfp (fused)", ma}, {"vnmsubfp (fused)", nm}, {"vlogefp", lg}})
    REXLOG_INFO("[vmxfuzz] {}: {} lanes, {} differ ({:.3f} %), {} in a special case (NaN / infinity / sign); the "
                "largest difference {} ulp (inputs {:#010x} {:#010x} {:#010x}), {:.3g} absolute (input {:#010x})",
                name, st.lanes, st.differ, st.lanes ? 100.0 * double(st.differ) / double(st.lanes) : 0.0, st.special,
                st.max_ulp, st.worst_in[0], st.worst_in[1], st.worst_in[2], st.max_abs, st.worst_abs_in);
}
}  // namespace
#endif
namespace {
// Port 72: the fuzz test's thread, once (sasrt_test_vmx_fuzz): from the first hook's InitHook, and (port 81) in place,
// where no hook runs, from the start-up notes (InPlaceNotes).
void StartVmxFuzzOnce() {
#if defined(REX_VMX_FLOAT_HELPERS)
  static std::once_flag fuzz_once;
  if (const int m = REXCVAR_GET(sasrt_test_vmx_fuzz); m > 0)
    std::call_once(fuzz_once, [m] {
      StartBackground([](void* p) { VmxFuzz(int(reinterpret_cast<intptr_t>(p))); }, reinterpret_cast<void*>(intptr_t(m)));
    });
#endif
}
}  // namespace
// sasrt-nx (2026-11-12, banjo_hot_poison_dead; port 121).
std::atomic<bool> g_poison_dead{false};

// Port 1272 (MPayne3-nx, 2026-12-26): what the two keys choose, read once, at the first poisoned call of a poison run.
struct PoisonFilter {
  PoisonRegs regs;
  bool some_hooks = false;
  std::vector<const RegSkip*> hooks;  // sorted; a hook's own kSkip
};
static const PoisonFilter& PoisonFilterOf() {
  static const PoisonFilter filter = [] {
    PoisonFilter f;
    const std::string regs = REXCVAR_GET(banjo_hot_poison_regs), hooks = REXCVAR_GET(banjo_hot_poison_hooks);
    f.regs = ParsePoisonRegs(regs);
    if (f.regs.skipped)
      REXLOG_WARN("[hot] banjo_hot_poison_regs: {} items of \"{}\" do not read and are left out", f.regs.skipped, regs);
    uint32_t first = 0, last = 0;
    bool bad = false;
    f.some_hooks = ParsePoisonHooks(hooks, &first, &last, &bad);
    if (bad) REXLOG_WARN("[hot] banjo_hot_poison_hooks: \"{}\" does not read: every copy is poisoned", hooks);
    if (f.some_hooks) {
      uint32_t i = 0;
      for (Hook* h = g_hooks; h; h = h->next, ++i) {
        if (i < first || i > last) continue;
        f.hooks.push_back(h->skip);
        if (last - first < 64) REXLOG_INFO("[hot] banjo_hot_poison_hooks: {} {}", i, h->name);
      }
      rex::ColdSort(f.hooks.begin(), f.hooks.end());
      REXLOG_INFO("[hot] banjo_hot_poison_hooks: {} of {} copies poisoned", f.hooks.size(), i);
    }
    return f;
  }();
  return filter;
}

void PoisonDead(PPCContext& ctx, const RegSkip& dead) {
  const PoisonFilter& filter = PoisonFilterOf();
  if (filter.some_hooks && !std::binary_search(filter.hooks.begin(), filter.hooks.end(), &dead)) return;
  RegSkip skip = dead;
  skip.gpr &= filter.regs.gpr;
  skip.fpr &= filter.regs.fpr;
  skip.vr[0] &= filter.regs.vr[0];
  skip.vr[1] &= filter.regs.vr[1];
  skip.cr &= filter.regs.cr;
  skip.ctr = skip.ctr && filter.regs.ctr;
  skip.xer = skip.xer && filter.regs.xer;
  // Cheap per call (it runs after every unguarded copy call): only the set bits are visited, and the one-time log line
  // uses a plain flag (a shared counter bumped on every call slowed sasrt-nx's first Ryujinx run about 4x).
  static std::atomic<bool> told{false};
  if (!told.load(std::memory_order_relaxed)) [[unlikely]] {
    if (!told.exchange(true, std::memory_order_relaxed))
      REXLOG_INFO("[hot] banjo_hot_poison_dead: the copies' dead-after-return registers get garbage from now on");
  }
  for (uint32_t m = skip.gpr; m; m &= m - 1) {
    const int i = __builtin_ctz(m);
    const_cast<PPCRegister*>(Gpr(ctx, i))->u64 = 0xBAD0BAD0BAD00000ull | uint64_t(i);
  }
  for (uint32_t m = skip.fpr; m; m &= m - 1) {
    const int i = __builtin_ctz(m);
    const_cast<PPCRegister*>(Fpr(ctx, i))->u64 = 0x7FF4BAD0BAD00000ull | uint64_t(i);
  }
  for (int w = 0; w < 2; ++w)
    for (uint64_t m = skip.vr[w]; m; m &= m - 1) {
      const int i = w * 64 + __builtin_ctzll(m);
      auto* v = const_cast<PPCVRegister*>(Vr(ctx, i));
      for (int k = 0; k < 4; ++k) v->u32[k] = 0x7FA0BA00u | uint32_t(i);
    }
  // renut-ultimate (2026-12-09, game-code ideas 68 / 89 / 91): the CR fields, CTR and XER the skip set calls dead too
  // (a field with lt, gt and eq all set, which no compare writes; a CTR of 0xBAD0...C7; every XER bit set).
  if (skip.cr) {
    PPCCRRegister* const fields[8] = {&ctx.cr0, &ctx.cr1, &ctx.cr2, &ctx.cr3, &ctx.cr4, &ctx.cr5, &ctx.cr6, &ctx.cr7};
    for (uint32_t m = skip.cr; m; m &= m - 1) {
      PPCCRRegister& f = *fields[__builtin_ctz(m)];
      f.lt = f.gt = f.eq = f.so = 1;
    }
  }
  if (skip.ctr) ctx.ctr.u64 = 0xBAD0BAD0BAD000C7ull;
  // (game-code idea 124: not SO, which no instruction of the tree sets: every compare and record form copies it, so
  // it is 0 in every value XER holds, live or not; tools/reg_liveness.py's xer_so_constant checks that)
  if (skip.xer) ctx.xer.ov = ctx.xer.ca = 1;
}

// ssasr-nx (2026-11-27): ssasr_diag_watch_hooks' watches (at most four hooks).
struct HookWatch {
  const Hook* hook = nullptr;
  std::atomic<int> inside{0};
  std::atomic<uint32_t> owner{0};
  std::atomic<uint64_t> calls{0}, overlaps{0};
  std::mutex mutex;
  uint32_t seen[64] = {};
  uint32_t seen_count = 0;
};
HookWatch g_hook_watches[4];
std::atomic<uint32_t> g_hook_watch_count{0};
std::mutex g_hook_watch_mutex;

bool HookWatchNamed(const char* name) {
  const std::string list = REXCVAR_GET(ssasr_diag_watch_hooks);
  if (list.empty()) return false;
  size_t at = 0;
  while (at <= list.size()) {
    size_t end = list.find(',', at);
    if (end == std::string::npos) end = list.size();
    std::string item = list.substr(at, end - at);
    while (!item.empty() && std::isspace(uint8_t(item.front()))) item.erase(item.begin());
    while (!item.empty() && std::isspace(uint8_t(item.back()))) item.pop_back();
    if (!item.empty() && item == name) return true;
    at = end + 1;
  }
  return false;
}

HookWatch* HookWatchOf(const Hook& h) {
  const uint32_t n = g_hook_watch_count.load(std::memory_order_acquire);
  for (uint32_t i = 0; i < n; ++i)
    if (g_hook_watches[i].hook == &h) return &g_hook_watches[i];
  return nullptr;
}

void Watched(HookWatch& w, Hook& h, PPCContext& ctx, uint8_t* base) {
  const uint32_t me = rex::system::XThread::GetCurrentThreadHandle();
  {
    std::lock_guard lock(w.mutex);
    bool seen = false;
    for (uint32_t i = 0; i < w.seen_count; ++i) seen |= w.seen[i] == me;
    if (!seen && w.seen_count < std::size(w.seen)) {
      w.seen[w.seen_count++] = me;
      REXLOG_INFO("[diag] {} first called on guest thread {:08X} (the {} thread to call it; r3 {:08X} r4 {:08X} r5 "
                  "{:08X}, lr {:08X})",
                  h.name, me, w.seen_count, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, uint32_t(ctx.lr));
    }
  }
  const int before = w.inside.fetch_add(1, std::memory_order_acq_rel);
  const uint32_t other = w.owner.exchange(me, std::memory_order_acq_rel);
  w.calls.fetch_add(1, std::memory_order_relaxed);
  if (before > 0 && other != me) {
    const uint64_t n = w.overlaps.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 32 || n % 1000 == 0)
      REXLOG_WARN("[diag] {} entered on guest thread {:08X} while thread {:08X} is inside it ({} at once; overlap {} "
                  "of {} calls)",
                  h.name, me, other, before + 1, n, w.calls.load(std::memory_order_relaxed));
  }
  h.native(ctx, base);
  w.inside.fetch_sub(1, std::memory_order_acq_rel);
}

namespace {
// Port 982: banjo_cpu_native_off_ranges: is this hook's function in a listed range? (The list read once.) The function's
// address: its sub_ name, else (a named function) the first guest code range the copy was made from.
bool OffByRange(const Hook& h) {
  static const OffRanges ranges = [] {
    OffRanges r = ParseOffRanges(REXCVAR_GET(banjo_cpu_native_off_ranges));
    if (!r.ranges.empty() || r.skipped)
      REXLOG_INFO("[hot] banjo_cpu_native_off_ranges: {} range(s), {} item(s) that did not read", r.ranges.size(),
                  r.skipped);
    return r;
  }();
  if (ranges.ranges.empty()) return false;
  uint32_t address = 0;
  if (h.name && std::string_view(h.name).rfind("sub_", 0) == 0) {
    OffRanges one = ParseOffRanges(h.name);
    if (!one.ranges.empty()) address = one.ranges[0].first;
  }
  if (!address && h.code && h.code_ranges) address = h.code[0].address;
  return address && InOffRanges(ranges, address);
}
}  // namespace

uint8_t InitHook(Hook& h, uint8_t* base) {
  StartVmxFuzzOnce();
  g_poison_dead.store(REXCVAR_GET(banjo_hot_poison_dead), std::memory_order_relaxed);  // sasrt-nx (2026-11-12; port 121)
  // May run on several threads at once for the first call: every one of them stores the same values.
  bool on = banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, h.own());
  if (on && h.bulk && !REXCVAR_GET(banjo_cpu_native_bulk)) on = false;
  if (on && OffByRange(h)) on = false;  // port 982
  if (on && !GuestCodeMatches(h, base)) on = false;
  const bool verify = REXCVAR_GET(banjo_cpu_verify);
  // pokersmash-nx (2026-11-25, its handoff): the poison follows only an unguarded run of a copy (the hook's direct and
  // period paths), and banjo_cpu_verify guards every call: with both on nothing is poisoned and the run looks clean
  // (its Ryujinx run emu5poison was such a run: no "[hot] banjo_hot_poison_dead" line). One warning says so; nothing
  // else changes (as the "no guard forms" warning below).
  if (verify && REXCVAR_GET(banjo_hot_poison_dead)) {
    static std::atomic<bool> said_poison{false};
    if (!said_poison.exchange(true, std::memory_order_relaxed))
      REXLOG_WARN("[hot] banjo_hot_poison_dead does nothing with banjo_cpu_verify on (every call is guarded; the "
                  "poison follows only an unguarded run): turn banjo_cpu_verify off and keep banjo_hot_guard_calls / "
                  "banjo_hot_guard_period for a poison run");
  }
  uint32_t period = 1;
  while (period < uint32_t(std::max(1, REXCVAR_GET(banjo_hot_guard_period))) && period < (1u << kCountdownBits))
    period <<= 1;
  h.verify = verify;
  h.guard_calls = uint32_t(std::clamp(REXCVAR_GET(banjo_hot_guard_calls), 0, 4000));
  h.period = period;
  // No guard at all: the hook calls its copy directly (banjo_hot_guest.h, kDirect). sasrt-nx (2026-11-10, port 78; its
  // idea 27): also when the build has no guard forms (BANJO_HOT_GUARD_FORMS 0: the logged forms are not made), whatever
  // the keys ask. A key that asks for the guard gets one warning; the hooks' lines and the summary say it too.
  const bool forms = h.native_logged && h.reference_logged;
  const bool guard_asked = verify || h.guard_calls || REXCVAR_GET(banjo_hot_guard_period);
  if (!forms && guard_asked) {
    static std::atomic<bool> said{false};
    if (!said.exchange(true, std::memory_order_relaxed))
      REXLOG_WARN("[hot] this build has no guard forms (SASRT_HOT_GUARD_FORMS OFF): banjo_cpu_verify, "
                  "banjo_hot_guard_calls and banjo_hot_guard_period check no native copy, every native copy is called "
                  "directly (an NRO with them: tools/build_switch_guard.bat; a PC build: -DSASRT_HOT_GUARD_FORMS=ON)");
  }
  const bool direct = !forms || !guard_asked;
  uint8_t state = on ? (direct ? kDirect : kOn) : kOff;
  if (on && REXCVAR_GET(banjo_hot_count) && h.native_counted) state = kCount;
  // ssasr-nx (2026-11-27): a watched hook takes the counting state's path (Counted), which hands it to Watched.
  if (on && HookWatchNamed(h.name)) {
    std::lock_guard lock(g_hook_watch_mutex);
    if (!HookWatchOf(h)) {
      const uint32_t n = g_hook_watch_count.load(std::memory_order_relaxed);
      if (n < std::size(g_hook_watches)) {
        g_hook_watches[n].hook = &h;
        g_hook_watch_count.store(n + 1, std::memory_order_release);
        REXLOG_INFO("[diag] {} ({}): its calls watched (ssasr_diag_watch_hooks)", h.name, h.key);
      }
    }
    if (HookWatchOf(h)) state = kCount;
  }
  if (on && h.bulk) {
    // The bulk hooks say so in the summary of the reports (hundreds of first calls would each be a line).
  } else if (on && state == kDirect && h.state.load(std::memory_order_relaxed) == kUninit) {
    REXLOG_INFO("[hot] {} ({}): native copy ON, direct ({})", h.name, h.key,
                forms ? "no guard: banjo_hot_guard_calls = banjo_hot_guard_period = 0"
                      : "this build has no guard forms: SASRT_HOT_GUARD_FORMS OFF");  // port 78, its idea 27
  } else if (on && h.state.load(std::memory_order_relaxed) == kUninit) {
    if (state == kCount) {
      REXLOG_INFO("[hot] {} ({}): native copy ON in its counting form (banjo_hot_count; no guard)", h.name, h.key);
    } else if (verify) {
      REXLOG_INFO("[hot] {} ({}): native copy ON, verify mode (every call runs both and compares)", h.name, h.key);
    } else {
      REXLOG_INFO("[hot] {} ({}): native copy ON (guard: the first {} calls of a thread, then 1 in {})", h.name, h.key,
                  h.guard_calls, period);
    }
  }
  h.state.store(state, std::memory_order_release);
  return state;
}

void Counted(Hook& h, PPCContext& ctx, uint8_t* base) {
  if (HookWatch* w = HookWatchOf(h)) [[unlikely]] {  // ssasr-nx (2026-11-27): ssasr_diag_watch_hooks
    Watched(*w, h, ctx, base);
    return;
  }
  h.native_counted(ctx, base);
  if ((h.uses.fetch_add(1, std::memory_order_relaxed) & 0xFFF) == 0) Report();
}

namespace {

// Port 439: kPrefixDiffer, both forms stopped and their stores before the stop differ (banjo_hot_guard_prefix_repeat).
enum class Outcome { kEqual, kDifferent, kNotComparable, kPathsDiffer, kPrefixDiffer };
constexpr int kGuardPasses = 3;  // Check's passes for a difference to count (port 439: Report names it too)

// tabletennis-nx (2026-12-11): the detail of a memory difference. A DIFFERENCE line named the first differing byte
// only, which cannot tell a wrong copy from a NaN whose sign the two compilations chose differently (the register
// compare already takes those as the same: blur-nx's #69) or from memory another thread changes. On the passes made
// again after a first difference (Check's attempts 2 and 3: never on a call that compared equal) both logged forms'
// written bytes are kept, and the line gets: the 16 bytes around the first difference as they were before the call,
// as the copy wrote them, as the original wrote them and as each logged form wrote them; how many bytes of the written
// ranges differ; and how many of the differing 4-byte words are a NaN in both forms that differs only in its sign.
thread_local bool g_guard_detail = false;
thread_local bool g_detail_native_ok = false, g_detail_reference_ok = false;
struct Written;
Written& DetailNative();
Written& DetailReference();
std::string WrittenWindow(const Written& w, uint32_t from, uint32_t len);

// Port 439: banjo_hot_guard_prefix_repeat, read once (Attempt returns kPrefixDiffer only with it; Report words its line).
bool PrefixRepeat() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(banjo_hot_guard_prefix_repeat)); });
  return on;
}

// One pass of the guard (the steps at the top of this file). kEqual and kDifferent: the recompiled original has run
// for real and `diff` says what differed. kNotComparable / kPathsDiffer / kPrefixDiffer: nothing has run for real yet
// (kPrefixDiffer: `diff` says where the stores before the stop differ).
Outcome Attempt(Hook& h, PPCContext& ctx, uint8_t* base, Scratch& t, std::string& diff) {
  const uint32_t hw_before = ctx.fpscr.getcsr();
  const uint32_t csr_before = ctx.fpscr.csr;
  t.ranges.clear();
  t.in = ctx;

  // 1 and 2: what would be written? Both logged forms, each rolled back.
  PPCContext logged_native = ctx;
  t.log.Reset(base);
  {
    Logged s{t.log};
    h.native_logged(logged_native, base, s);
  }
  const bool native_stopped = t.log.stopped;
  bool overflow = t.log.overflow;
  AddRanges(t.log, t.ranges);
  g_detail_native_ok = g_guard_detail && !native_stopped && !t.log.overflow;  // tabletennis-nx: the detail
  if (g_detail_native_ok) CaptureWritten(t.log, base, DetailNative());
  // port 74, its idea 35
  static std::atomic<int8_t> prefix_slot{0};  // port 1178
  const bool prefix = ::rex::LatchedFlag(prefix_slot, [] { return bool(REXCVAR_GET(banjo_hot_guard_prefix)); });
  static thread_local Written native_written, reference_written;
  if (prefix && native_stopped && !t.log.overflow) CaptureWritten(t.log, base, native_written);
  t.log.RollBack();
  ctx.fpscr.setcsr(hw_before);

  PPCContext logged_reference = ctx;
  t.log.Reset(base);
  {
    Logged s{t.log};
    h.reference_logged(logged_reference, base, s);
  }
  const bool reference_stopped = t.log.stopped;
  overflow |= t.log.overflow;
  AddRanges(t.log, t.ranges);
  g_detail_reference_ok = g_guard_detail && !reference_stopped && !t.log.overflow;  // tabletennis-nx
  if (g_detail_reference_ok) CaptureWritten(t.log, base, DetailReference());
  if (prefix && reference_stopped && !overflow) CaptureWritten(t.log, base, reference_written);
  t.log.RollBack();
  ctx.fpscr.setcsr(hw_before);
  ctx.fpscr.csr = csr_before;

  if (native_stopped || reference_stopped) {
    // A call the guard cannot repeat, or a log past its limit. One of the two stopping and the other not means
    // they took different paths.
    if (native_stopped != reference_stopped && !overflow) {
      diff = fmt::format("the copy {} a call outside itself and the original statements {}",
                         native_stopped ? "reached" : "did not reach", reference_stopped ? "did" : "did not");
      return Outcome::kPathsDiffer;
    }
    if (prefix && native_stopped && reference_stopped && !overflow) {  // port 74, its idea 35
      std::string where;
      const bool equal = PrefixEqual(base, native_written, reference_written, where);
      TrimWritten(native_written);
      TrimWritten(reference_written);
      if (equal) {
        h.prefix_equal.fetch_add(1, std::memory_order_relaxed);
      } else if (PrefixRepeat()) {
        diff = std::move(where);  // port 439: Check makes the pass again before counting it
        return Outcome::kPrefixDiffer;
      } else {
        const uint64_t n = h.prefix_differ.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 2)
          REXLOG_WARN("[hot] {}: the stores before the stop differ (banjo_hot_guard_prefix; not acted on): {}",
                      h.name, where);
      }
    }
    return Outcome::kNotComparable;
  }

  // 3: the compare set, saved; the real copy on a copy of the registers; its bytes out, the saved ones back.
  Merge(t.ranges);
  size_t total = 0;
  for (const Region& r : t.ranges) total += r.len;
  t.bytes = total;
  t.before.resize(total);
  t.native_out.resize(total);
  size_t off = 0;
  for (const Region& r : t.ranges) {
    std::memcpy(t.before.data() + off, Raw(base, r.addr), r.len);
    off += r.len;
  }
  PPCContext nat = ctx;
  h.native(nat, base);
  const uint32_t hw_native = nat.fpscr.getcsr();
  off = 0;
  for (const Region& r : t.ranges) {
    std::memcpy(t.native_out.data() + off, Raw(base, r.addr), r.len);
    std::memcpy(Raw(base, r.addr), t.before.data() + off, r.len);
    off += r.len;
  }
  ctx.fpscr.setcsr(hw_before);
  ctx.fpscr.csr = csr_before;

  // 4: the call for real. (It may contain guarded calls of its own: they use the next scratch frame.)
  const uint32_t sp_in = ctx.r1.u32;
  h.orig(ctx, base);
  const uint32_t hw_orig = ctx.fpscr.getcsr();

  // 5: compare.
  diff = CompareRegisters(nat, ctx, *h.skip);
  if (diff.empty() &&
      (hw_native & rex::ppc::FPSCRRegister::GuestMask) != (hw_orig & rex::ppc::FPSCRRegister::GuestMask))
    diff = fmt::format("host flush mode copy={:#x} original={:#x}", hw_native, hw_orig);
  if (diff.empty()) {
    off = 0;
    const uint32_t sp = ctx.r1.u32 == sp_in && REXCVAR_GET(banjo_hot_guard_free_stack) ? sp_in : 0;  // port 1834
    size_t free_bytes = 0;
    for (const Region& r : t.ranges) {
      const uint8_t* now = Raw(base, r.addr);
      const uint32_t k = std::memcmp(now, t.native_out.data() + off, r.len) == 0
                             ? uint32_t(r.len)
                             : FirstDifference(now, t.native_out.data() + off, r.addr, uint32_t(r.len), sp, free_bytes);
      if (k != r.len) {
        diff = fmt::format("memory {:#010x} (+{} of the written range {:#010x}+{}) copy={:#04x} original={:#04x}",
                           r.addr + k, k, r.addr, r.len, t.native_out[off + k], now[k]);
        // tabletennis-nx (2026-12-11): the detail (see g_guard_detail).
        {
          size_t differing = 0, words = 0, nan_sign_words = 0;
          size_t o2 = 0;
          for (const Region& q : t.ranges) {
            const uint8_t* qn = Raw(base, q.addr);
            for (uint32_t b = 0; b < q.len; ++b) differing += qn[b] != t.native_out[o2 + b];
            for (uint32_t b = (4 - (q.addr & 3)) & 3; b + 4 <= q.len; b += 4) {
              if (std::memcmp(qn + b, t.native_out.data() + o2 + b, 4) == 0) continue;
              ++words;
              auto be = [](const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; };
              const uint32_t x = be(qn + b), y = be(t.native_out.data() + o2 + b);
              const bool nan_x = (x & 0x7F800000u) == 0x7F800000u && (x & 0x007FFFFFu);
              const bool nan_y = (y & 0x7F800000u) == 0x7F800000u && (y & 0x007FFFFFu);
              if (nan_x && nan_y && (x ^ y) == 0x80000000u) ++nan_sign_words;
            }
            o2 += q.len;
          }
          const uint32_t at = r.addr + k;
          uint32_t from = at & ~15u;
          if (from < r.addr) from = r.addr;
          uint32_t len = std::min<uint32_t>(16, r.addr + r.len - from);
          auto hex = [&](const uint8_t* p) {
            std::string h;
            for (uint32_t b = 0; b < len; ++b) h += fmt::format("{}{:02x}", b && !(b & 3) ? " " : "", p[b]);
            return h;
          };
          diff += fmt::format("; detail at {:#010x}: before [{}] copy [{}] original [{}] logged copy [{}] logged "
                              "original [{}]; {} bytes differ, {} words, {} of them a NaN in both differing only in "
                              "its sign",
                              from, hex(t.before.data() + off + (from - r.addr)),
                              hex(t.native_out.data() + off + (from - r.addr)), hex(now + (from - r.addr)),
                              g_detail_native_ok ? WrittenWindow(DetailNative(), from, len) : std::string("-"),
                              g_detail_reference_ok ? WrittenWindow(DetailReference(), from, len) : std::string("-"),
                              differing, words, nan_sign_words);
          // The order test (passes made again only): the copy and then the original run once more from the same
          // inputs, after the original's run, each on a copy of the input registers; their bytes are shown, then the
          // original's result is put back. A difference that follows the order (whatever runs last differs) is memory
          // another thread changed; one that follows the form is the code's.
          if (g_guard_detail) {
            std::vector<uint8_t> orig_out(total), again(total);
            size_t o3 = 0;
            for (const Region& q : t.ranges) {
              std::memcpy(orig_out.data() + o3, Raw(base, q.addr), q.len);
              o3 += q.len;
            }
            auto restore = [&](const std::vector<uint8_t>& from) {
              size_t o4 = 0;
              for (const Region& q : t.ranges) {
                std::memcpy(Raw(base, q.addr), from.data() + o4, q.len);
                o4 += q.len;
              }
            };
            auto window = [&](const std::vector<uint8_t>& v) {
              std::string h;
              const uint8_t* p = v.data() + off + (from - r.addr);
              for (uint32_t b = 0; b < len; ++b) h += fmt::format("{}{:02x}", b && !(b & 3) ? " " : "", p[b]);
              return h;
            };
            auto run_again = [&](bool copy) {
              restore(t.before);
              PPCContext again_ctx = t.in;
              again_ctx.fpscr.setcsr(hw_before);
              if (copy) h.native(again_ctx, base); else h.orig(again_ctx, base);
              size_t o5 = 0;
              for (const Region& q : t.ranges) {
                std::memcpy(again.data() + o5, Raw(base, q.addr), q.len);
                o5 += q.len;
              }
              size_t vs_orig = 0, vs_copy = 0;
              for (size_t b = 0; b < total; ++b) {
                vs_orig += again[b] != orig_out[b];
                vs_copy += again[b] != t.native_out[b];
              }
              return fmt::format("{} again [{}] ({} bytes from the original's, {} from the copy's)",
                                 copy ? "copy" : "original", window(again), vs_orig, vs_copy);
            };
            const std::string copy_again = run_again(true);
            const std::string orig_again = run_again(false);
            restore(orig_out);
            ctx.fpscr.setcsr(hw_orig);
            diff += "; order test: " + copy_again + "; " + orig_again;
          }
        }
        break;
      }
      off += r.len;
    }
    if (free_bytes != 0 && diff.empty() && g_guard_free_stack.fetch_add(1, std::memory_order_relaxed) == 0)
      REXLOG_INFO("[hot] {}: {} bytes differ under the stack pointer {:#010x}, free after the return: not a difference "
                  "(banjo_hot_guard_free_stack; the first call)", h.name, free_bytes, sp_in);
  }
  if (diff.empty()) {
    diff = CompareRegisters(logged_native, ctx, *h.skip);
    if (!diff.empty()) diff = "the copy's logged form: " + diff;
  }
  if (diff.empty()) {
    // (The skip set here too: the recompiled original that just ran reaches the hand-written natives through the
    // hooks of their functions, so it has their registers, not the original statements'.)
    diff = CompareRegisters(logged_reference, ctx, *h.skip);
    if (!diff.empty()) diff = "the original statements' logged form: " + diff;
  }
  return diff.empty() ? Outcome::kEqual : Outcome::kDifferent;
}

}  // namespace

namespace {
// blur-nx (2026-11-16): banjo_hot_guard_keep: is this hook's function on the list? (The list read once.)
bool KeptByGuard(const Hook& h) {
  static const std::vector<std::string> list = [] {
    std::vector<std::string> out;
    const std::string text = REXCVAR_GET(banjo_hot_guard_keep);
    size_t at = 0;
    while (at <= text.size()) {
      size_t comma = text.find(',', at);
      if (comma == std::string::npos) comma = text.size();
      std::string item = text.substr(at, comma - at);
      while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.erase(item.begin());
      while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.pop_back();
      if (item.rfind("sub_", 0) == 0) item = item.substr(4);
      for (char& c : item) c = char(std::toupper(static_cast<unsigned char>(c)));
      if (!item.empty()) out.push_back(item);
      at = comma + 1;
    }
    if (!out.empty()) REXLOG_INFO("[hot] banjo_hot_guard_keep: {} function(s) the guard never switches off", out.size());
    return out;
  }();
  if (list.empty() || !h.name) return false;
  std::string name = h.name;
  if (name.rfind("sub_", 0) == 0) name = name.substr(4);
  for (char& c : name) c = char(std::toupper(static_cast<unsigned char>(c)));
  for (const std::string& item : list)
    if (item == name) return true;
  return false;
}
}  // namespace

void Check(Hook& h, PPCContext& ctx, uint8_t* base, uint32_t& counter) {
  // The next guarded call of this thread: at once while it is still in its first guard_calls (or in verify mode),
  // else after `period` calls. The counter word: banjo_hot_guest.h.
  const uint32_t phase = counter >> kCountdownBits;
  if (h.verify) {
    counter = 0;
    h.uses.fetch_add(1, std::memory_order_relaxed);
  } else if (phase < h.guard_calls) {
    counter = (phase + 1) << kCountdownBits;
    h.uses.fetch_add(1, std::memory_order_relaxed);
  } else {
    counter = (phase << kCountdownBits) | (h.period - 1);
    h.uses.fetch_add(h.period, std::memory_order_relaxed);
  }
  Report();  // at most every 10 s
  if (h.state.load(std::memory_order_relaxed) != kOn) {  // switched off by another thread's check meanwhile
    h.orig(ctx, base);
    return;
  }

  ScratchFrame frame(Thread());
  Scratch& t = frame.scratch;
  const uint32_t hw_entry = ctx.fpscr.getcsr();
  std::string diff;
  // A difference must repeat to count. The copy and the original are functions of the registers and of guest
  // memory; when another thread changes memory they read between the guard's runs (the audio threads read buffers
  // the decoder is filling), the runs differ without either being wrong. So on a difference the inputs are put back
  // (the registers the call came with, the bytes it wrote) and the whole pass is made again, twice at most: a wrong
  // copy differs every time, a race does not.
  constexpr int kAttempts = kGuardPasses;
  // Port 439 (2026-11-30; Theft4-NX's U12 8056393): a prefix difference (kPrefixDiffer, banjo_hot_guard_prefix_repeat)
  // is made again like a difference: nothing has run for real, so the next pass starts from the same registers and the
  // memory as it is now. prefix_differ counts it when every pass has it, prefix_not_repeated when the next pass does
  // not (whatever that pass gives). Theft4 counted every not-comparable pass after the first as not repeated, also one
  // after a real difference: here the previous pass's outcome decides. not_repeated stays "differed (kDifferent /
  // kPathsDiffer) and compared equal when repeated": a prefix difference before an equal pass is not one of those.
  // Diagnostic only: before this port a call's first prefix difference ended it as not comparable, so a call with one
  // is never switched off by its other passes either (Theft4's could be, after a prefix difference and a real one:
  // fewer than three real differences in a row). Without the key no pass gives kPrefixDiffer and all is as before.
  Outcome previous = Outcome::kEqual;  // the pass before this one (kEqual: none; an equal pass ends the loop)
  int prefix_passes = 0;               // passes in a row with a prefix difference, this one included
  bool prefix_seen = false;            // a pass so far gave kPrefixDiffer
  bool differed = false;               // a pass so far gave kDifferent or kPathsDiffer
  // Port 1167 (renut_hot_guard_patience): the passes after the first three, each a millisecond later. Before each the
  // registers and the bytes written are as the call found them, so other threads go on as if it had not begun.
  static const int patience = std::clamp<int>(REXCVAR_GET(renut_hot_guard_patience), 0, 1000);
  const auto again = [&](int attempt) {
    if (attempt >= kAttempts + patience) return false;
    if (attempt >= kAttempts) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return true;
  };
  for (int attempt = 1;; ++attempt) {
    g_guard_detail = attempt > 1;  // tabletennis-nx: the passes made again keep the logged forms' bytes
    const Outcome outcome = Attempt(h, ctx, base, t, diff);
    if (previous == Outcome::kPrefixDiffer && outcome != Outcome::kPrefixDiffer)
      h.prefix_not_repeated.fetch_add(1, std::memory_order_relaxed);
    previous = outcome;
    prefix_passes = outcome == Outcome::kPrefixDiffer ? prefix_passes + 1 : 0;
    prefix_seen |= outcome == Outcome::kPrefixDiffer;
    if (outcome == Outcome::kPrefixDiffer && again(attempt)) continue;
    if (outcome == Outcome::kPrefixDiffer && prefix_passes == attempt) {  // every pass had it
      const uint64_t n = h.prefix_differ.fetch_add(1, std::memory_order_relaxed) + 1;
      if (n <= 2)
        REXLOG_WARN("[hot] {}: the stores before the stop differ ({} passes in a row; banjo_hot_guard_prefix; not "
                    "acted on): {}",
                    h.name, attempt, diff);
    }
    if (outcome == Outcome::kNotComparable || outcome == Outcome::kPrefixDiffer) {
      h.not_comparable.fetch_add(1, std::memory_order_relaxed);
      if (h.verify) {
        h.orig(ctx, base);
      } else {
        h.native(ctx, base);
      }
      return;
    }
    if (outcome == Outcome::kEqual) {
      h.compared.fetch_add(1, std::memory_order_relaxed);
      ::me::native::g_verify_native_checks.fetch_add(1, std::memory_order_relaxed);  // the "[verify]" line
      if (differed) h.not_repeated.fetch_add(1, std::memory_order_relaxed);  // port 439: was attempt > 1
      return;
    }
    differed = true;
    if (attempt < kAttempts + (prefix_seen ? 0 : patience)) {
      if (outcome == Outcome::kDifferent) {  // the original has run: put its inputs back
        ctx = t.in;
        size_t off = 0;
        for (const Region& r : t.ranges) {
          std::memcpy(Raw(base, r.addr), t.before.data() + off, r.len);
          off += r.len;
        }
        ctx.fpscr.setcsr(hw_entry);
      }
      again(attempt);
      continue;
    }
    if (prefix_seen) {  // port 439: not a difference in every pass; not comparable, as the first prefix one made it
      h.not_comparable.fetch_add(1, std::memory_order_relaxed);
      if (outcome == Outcome::kPathsDiffer) h.orig(ctx, base);  // nothing has run for real yet (kDifferent: it has)
      return;
    }
    // It repeated.
    h.compared.fetch_add(1, std::memory_order_relaxed);
    ::me::native::g_verify_native_checks.fetch_add(1, std::memory_order_relaxed);
    const uint64_t nth = h.differences.fetch_add(1, std::memory_order_relaxed) + 1;
    if (KeptByGuard(h)) {
      // blur-nx (2026-11-16): on banjo_hot_guard_keep: logged (the first three of this hook), the copy stays on.
      if (nth <= 3)
        REXLOG_WARN("[hot] difference in {} ({}), kept on (banjo_hot_guard_keep): {}", h.name, h.key, diff);
      if (outcome == Outcome::kPathsDiffer) h.orig(ctx, base);  // nothing has run for real yet
      return;
    }
    h.state.store(kOff, std::memory_order_relaxed);
    ::me::native::VerifyDifference();
    const PPCContext& in = t.in;
    REXLOG_ERROR("[hot] DIFFERENCE {} ({}): {} ({} passes in a row); inputs r3={:#x} r4={:#x} r5={:#x} r6={:#x} "
                 "r7={:#x} f1={:#x} f2={:#x}; {} bytes in {} written ranges; native copy switched off for the rest of "
                 "the run",
                 h.name, h.key, diff, attempt, in.r3.u64, in.r4.u64, in.r5.u64, in.r6.u64, in.r7.u64, in.f1.u64,
                 in.f2.u64, t.bytes, t.ranges.size());
    if (outcome == Outcome::kPathsDiffer) h.orig(ctx, base);  // nothing has run for real yet
    return;
  }
}

#if BANJO_HOT_IN_PLACE
namespace {
// sasrt-nx (2026-11-11, port 81; machine copies in place): the in-run A/B's target 70
// (banjo_renut_ab_target, or in the list banjo_renut_ab_targets; read by name: Renut's renderer defines them).
bool AbAsks70() {
  if (rex::cvar::Query<int32_t>("banjo_renut_ab_target") == 70) return true;
  int n = 0;
  bool digit = false;
  for (const char c : rex::cvar::Query<std::string>("banjo_renut_ab_targets") + ",") {
    if (c >= '0' && c <= '9') {
      n = n * 10 + (c - '0');
      digit = true;
    } else {
      if (digit && n == 70) return true;
      n = 0;
      digit = false;
    }
  }
  return false;
}

// No hook reads a key in this build, so once, at start-up (ForEachKey, for the "[enhancements]" line; or the first
// Report), the log says what the build fixed and names each key that asks for what only a hooked build does, as port
// 78 does for the guard forms. The hand-written natives keep their keys (their own state byte inside the copies), and
// so do the in-run A/B's target 69 and the transform chain's own check (katamari_hand_transform_chain_verify).
void InPlaceNotes() {
  static std::atomic<bool> said{false};
  if (said.exchange(true, std::memory_order_relaxed)) return;
  StartVmxFuzzOnce();  // port 72's test: no InitHook starts it in place
  uint32_t on = 0, bulk_on = 0, kept = 0, against = 0;
  std::string keys;
  for (const InPlaceCopy* c : InPlaceCopies()) {
    on += c->on;
    bulk_on += c->on && c->bulk;
    kept += !c->on;
    if (c->own() != c->on) {
      ++against;
      if (against <= 8) keys += fmt::format("{}{} = {}", against > 1 ? ", " : "", c->key, c->on ? "false" : "true");
    }
  }
  REXLOG_INFO("[hot] native copies IN PLACE (SASRT_HOT_IN_PLACE ON): {} copies are their generated functions ({} of "
              "them bulk), {} marked off in the lists stay generated code; no hook: no per-copy key, no guard, no "
              "counts, no in-run A/B 70 (all of them in a hooked build: tools/build_switch_guard.bat, IN_PLACE=OFF)",
              on, bulk_on, kept);
  if (against)
    REXLOG_WARN("[hot] {} native-copy key(s) set against this build, which does not read them (the copies are in "
                "place: localized.txt and localized_bulk.txt decide, `off` keeps a function generated code): {}{}",
                against, keys, against > 8 ? ", ..." : "");
  if (bulk_on && !REXCVAR_GET(banjo_cpu_native_bulk))
    REXLOG_WARN("[hot] banjo_cpu_native_bulk = false does nothing in this build: its {} bulk copies are in place "
                "(SASRT_HOT_IN_PLACE ON; a hooked build switches them with it)",
                bulk_on);
  if (on && !banjo::EnhancementActive(banjo::EnhancementGroup::kCpu, true))
    REXLOG_WARN("[hot] banjo_cpu_enhancements = false leaves the {} native copies on in this build (in place, "
                "SASRT_HOT_IN_PLACE ON); it still switches the hand-written natives and the other CPU items off",
                on);
  if (REXCVAR_GET(banjo_cpu_verify) || REXCVAR_GET(banjo_hot_guard_calls) || REXCVAR_GET(banjo_hot_guard_period))
    REXLOG_WARN("[hot] this build has the native copies in place (SASRT_HOT_IN_PLACE ON: no hooks, no guard forms): "
                "banjo_cpu_verify, banjo_hot_guard_calls and banjo_hot_guard_period check no native copy (a guard or "
                "verify NRO: tools/build_switch_guard.bat; a PC build: -DSASRT_HOT_IN_PLACE=OFF "
                "-DSASRT_HOT_GUARD_FORMS=ON)");
  if (REXCVAR_GET(banjo_hot_count))
    REXLOG_WARN("[hot] banjo_hot_count counts nothing in this build: the native copies are in place "
                "(SASRT_HOT_IN_PLACE ON), and only a hook runs a copy's counting form");
  if (AbAsks70())
    REXLOG_WARN("[hot] the in-run A/B's target 70 has no off half in this build: the native copies are in place "
                "(SASRT_HOT_IN_PLACE ON) and nothing calls the generated originals; both halves run the copies (a "
                "hooked build: IN_PLACE=OFF, -DSASRT_HOT_IN_PLACE=OFF)");
}
}  // namespace
#endif

void ForEachKey(void (*row)(void* user, const char* key, bool own), void* user) {
  bool bulk = false;
#if BANJO_HOT_IN_PLACE
  // Port 81: each copy as the build made it (its list's choice; the key is not read, InPlaceNotes names one set
  // against it), and the bulk copies' master as on (it cannot switch them off).
  InPlaceNotes();
  for (const InPlaceCopy* c : InPlaceCopies()) {
    if (!c->bulk) {
      row(user, c->key, c->on);
    } else {
      bulk = true;
      if (!c->on) row(user, c->key, false);  // marked off in the bulk list: generated code
    }
  }
  if (bulk) row(user, "banjo_cpu_native_bulk", true);
#else
  for (Hook* h = g_hooks; h; h = h->next) {
    if (!h->bulk) {
      row(user, h->key, h->own());
    } else {
      bulk = true;
      if (!h->own()) row(user, h->key, false);  // a bulk copy switched off by its own key
    }
  }
  if (bulk) row(user, "banjo_cpu_native_bulk", REXCVAR_GET(banjo_cpu_native_bulk));
#endif
  for (uint32_t k = 0; k < ::banjo::hand::kBaseNatives; ++k) row(user, ::banjo::hand::kKeys[k], ::banjo::hand::Own(k));
}

void Report() {
#if BANJO_HOT_IN_PLACE
  // Port 81: nothing is counted in place (no hook: no guard, no counting form). The start-up notes said what the build
  // has; they come here if the "[enhancements]" line never ran.
  InPlaceNotes();
#else
  const int64_t now = NowMs();
  int64_t last = g_last_report_ms.load(std::memory_order_relaxed);
  if (now - last < 10000 || !g_last_report_ms.compare_exchange_strong(last, now, std::memory_order_relaxed)) return;
  if (REXCVAR_GET(banjo_hot_count)) {
    WriteCounts();
    // The hand-written natives' calls by size (for an estimate of what they cost on the A57).
    for (uint32_t k = 0; k < ::banjo::hand::kNatives; ++k) {
      std::string sizes;
      uint64_t calls = 0;
      for (uint32_t b = 0; b < 34; ++b) {
        const uint64_t n = ::banjo::hand::g_sizes[k][b].load(std::memory_order_relaxed);
        if (!n) continue;
        calls += n;
        sizes += b == 0 ? fmt::format(" [0: {}]", n) : fmt::format(" [{}-{}: {}]", 1u << (b - 1), (1ull << b) - 1, n);
      }
      if (calls)
        REXLOG_INFO("[hot] hand-written native of the {}: {} calls so far, by size ({}):{}", ::banjo::hand::NameOf(k),
                    calls,
                    k == ::banjo::hand::kConstants ? "vectors" : k == ::banjo::hand::kFlush ? "words written" : "bytes",
                    sizes);
    }
    return;
  }
  // One line per hook that was reached, so each fits the log's line and a tool reads one function per line.
  uint64_t compared = 0, not_comparable = 0, differences = 0, not_repeated = 0, prefix_equal = 0, prefix_differ = 0,
           prefix_not_repeated = 0;  // port 439
  uint32_t reached = 0, on = 0, direct = 0, bulk_total = 0, bulk_reached = 0, bulk_on = 0;
  // banjo_hot_bulk_lines: every 6th report (about once a minute), so a long run's log stays small.
  static uint32_t report_number = 0;
  const bool bulk_lines = REXCVAR_GET(banjo_hot_bulk_lines) && (report_number++ % 6) == 0;
  for (Hook* h = g_hooks; h; h = h->next) {
    const uint8_t state = h->state.load(std::memory_order_relaxed);
    bulk_total += h->bulk;
    prefix_equal += h->prefix_equal.load(std::memory_order_relaxed);  // port 74, its idea 35 (every hook)
    prefix_differ += h->prefix_differ.load(std::memory_order_relaxed);
    prefix_not_repeated += h->prefix_not_repeated.load(std::memory_order_relaxed);  // port 439
    if (state == kUninit) continue;
    ++reached;
    on += state == kOn || state == kDirect;
    direct += state == kDirect;
    if (h->bulk) {
      ++bulk_reached;
      bulk_on += state == kOn || state == kDirect;
      compared += h->compared.load(std::memory_order_relaxed);
      not_comparable += h->not_comparable.load(std::memory_order_relaxed);
      not_repeated += h->not_repeated.load(std::memory_order_relaxed);
      const uint64_t d = h->differences.load(std::memory_order_relaxed);
      differences += d;
      // A bulk hook has a line of its own only when it found a difference (its copy is off since).
      if (d)
        REXLOG_INFO("[hot] {} (bulk) off after {} difference(s); {} calls compared before", h->name, d,
                    h->compared.load(std::memory_order_relaxed));
      // banjo-nx (2026-11-19, the rebase; a handoff): banjo_hot_bulk_lines, a line per reached bulk copy, so a verify
      // run shows which copies of a new list the guard reached (the guide: verified only with the counts showing it).
      else if (bulk_lines)
        REXLOG_INFO("[hot] bulk reached {} {}: {} compared, {} not comparable", h->name,
                    state == kOn || state == kDirect ? "on" : "off", h->compared.load(std::memory_order_relaxed),
                    h->not_comparable.load(std::memory_order_relaxed));
      continue;
    }
    const uint64_t c = h->compared.load(std::memory_order_relaxed);
    const uint64_t n = h->not_comparable.load(std::memory_order_relaxed);
    const uint64_t d = h->differences.load(std::memory_order_relaxed);
    compared += c;
    not_comparable += n;
    differences += d;
    const uint64_t r = h->not_repeated.load(std::memory_order_relaxed);
    not_repeated += r;
    if (state == kDirect) continue;  // nothing is counted without the guard: the summary says it is on
    REXLOG_INFO("[hot] {} {}: about {} calls so far, {} compared with the original, {} not comparable (they reach a "
                "call outside the copy), {} differences, {} more that did not repeat (inputs changed by another thread)",
                h->name, state == kOn ? "ON" : "off", h->uses.load(std::memory_order_relaxed), c, n, d, r);
  }
  REXLOG_INFO("[hot] native copies: {} reached, {} on ({} direct, no guard); bulk copies (banjo_cpu_native_bulk {}): {} "
              "of {} reached, {} on; {} calls compared so far, {} not comparable ({} of them stopped in both forms "
              "with the same stores before the stop, {} not{}, {} more not when made again), {} differed once and not "
              "when repeated, differences: {} (registers that differed only in a NaN's sign, taken as the same: {}; calls with other "
              "bytes only under the stack pointer: {}){}",
              reached, on, direct, REXCVAR_GET(banjo_cpu_native_bulk) ? "on" : "off", bulk_reached, bulk_total, bulk_on,
              compared, not_comparable, prefix_equal, prefix_differ,
              PrefixRepeat() ? fmt::format(" in {} passes in a row", kGuardPasses) : std::string(),  // port 439
              prefix_not_repeated, not_repeated, differences,
              g_guard_nan_sign_only.load(std::memory_order_relaxed),  // blur-nx (2026-11-13, #69)
              g_guard_free_stack.load(std::memory_order_relaxed),     // port 1834
              // port 78, its idea 27: a build without the guard's forms compares nothing, whatever the keys say.
              BANJO_HOT_GUARD_FORMS ? "" : " (this build has no guard forms, SASRT_HOT_GUARD_FORMS OFF: nothing compared)");
#endif  // BANJO_HOT_IN_PLACE
}

}  // namespace banjo::hot

// The hooks (tools/localize_native.py writes one BANJO_HOT_HOOK line per function of localized.txt).
#include "hot/banjo_hot_list.inc"

// ssasr-nx (2026-11-26, batch 4 row 11): the copies' redundancy census (cpu/banjo_hot_common.h MemoSite,
// REX_SSASR_MEMO_CENSUS): the sites register on their first call; every report lists the 25 with the most calls whose
// arguments repeat one of the copy's last eight sets.
namespace banjo::hot {
namespace {
std::mutex g_memo_mutex;
MemoSite* g_memo_sites = nullptr;
}  // namespace
void MemoRegister(MemoSite* site, uint32_t addr) {
  std::lock_guard<std::mutex> lock(g_memo_mutex);
  if (site->addr) return;
  site->addr = addr;
  site->link = g_memo_sites;
  g_memo_sites = site;
}
void MemoReport() {
  std::vector<MemoSite*> all;
  {
    std::lock_guard<std::mutex> lock(g_memo_mutex);
    for (MemoSite* s = g_memo_sites; s; s = s->link) all.push_back(s);
  }
  if (all.empty()) return;
  rex::ColdSort(all.begin(), all.end(), [](MemoSite* a, MemoSite* b) { return a->repeats.load() > b->repeats.load(); });
  std::string line;
  for (size_t i = 0; i < all.size() && i < 25; ++i)
    line += fmt::format("{}sub_{:08X} {}/{}", i ? ", " : "", all[i]->addr, all[i]->repeats.load(), all[i]->calls.load());
  REXLOG_INFO("[census] ssasr memo (cumulative; calls whose arguments repeat one of the last eight / calls): {}", line);
}
}  // namespace banjo::hot

#if defined(REX_STACK_RANGE_CHECK)
// RENUT_LATE_FORMS_CHECK (game-code ideas 231 and 234; a PC test build): what the Switch's code takes for granted, looked at in
// every function and at every store. A line for each of the first places; none is the answer wanted.
extern "C" void RexStackRangeBroken(unsigned long long r1) noexcept {
  static std::atomic<int> n{0};
  if (const int k = n.fetch_add(1); k < 20)
    REXLOG_WARN("[late forms] r1 is {:016X}: not a stack in [0x10000, 0x7F000000) aligned to 16 (RENUT_STACK_RANGE=OFF for this game)", r1);
}
// tools/stack_vectors.py (game-code idea 268): a vector's stack address from r1 and by its register; a float from the vector and from the stack.
// How many were compared (several threads count without a lock: about right): said every 30 seconds, as a check that looks at nothing is silent too.
extern "C" unsigned long long g_rex_stack_vectors_compared = 0, g_rex_stack_lanes_compared = 0;
static std::atomic<int> g_late_forms_differences{0};
namespace banjo {
void LateFormsTell() {  // from ApplyMasterSwitches
  hot::StartBackground([](void*) {  // (a std::thread here ended the Switch's build at its start, as that function's comment says)
    for (;;) {
      std::this_thread::sleep_for(std::chrono::seconds(30));
      REXLOG_INFO("[late forms] compared so far: {} stack vectors' addresses, {} lanes and words read from a vector; {} differences", g_rex_stack_vectors_compared,
                  g_rex_stack_lanes_compared, g_late_forms_differences.load(std::memory_order_relaxed));
    }
  }, nullptr);
}
}  // namespace banjo
extern "C" void RexStackVectorMismatch(unsigned by_r1, unsigned by_register) noexcept {
  static std::atomic<int> n{0};
  g_late_forms_differences.fetch_add(1, std::memory_order_relaxed);
  if (const int k = n.fetch_add(1); k < 20)
    REXLOG_WARN("[late forms] a stack vector is at {:08X}, not at {:08X} (RENUT_STACK_VECTORS=OFF for this game)", by_register, by_r1);
}
extern "C" void RexStackLaneMismatch(double lane, double loaded) noexcept {
  static std::atomic<int> n{0};
  g_late_forms_differences.fetch_add(1, std::memory_order_relaxed);
  if (const int k = n.fetch_add(1); k < 20)
    REXLOG_WARN("[late forms] a float read from a vector just stored is {}, in the stack {} (RENUT_STACK_VECTORS=OFF for this game)", lane, loaded);
}
extern "C" void RexStackWordMismatch(unsigned lane, unsigned loaded) noexcept {  // game-code idea 273
  static std::atomic<int> n{0};
  g_late_forms_differences.fetch_add(1, std::memory_order_relaxed);
  if (const int k = n.fetch_add(1); k < 20)
    REXLOG_WARN("[late forms] a word read from a vector just stored is {:08X}, in the stack {:08X} (RENUT_STACK_VECTORS=OFF for this game)", lane, loaded);
}
extern "C" void RexCardWindowStore(unsigned ea) noexcept {
  static std::atomic<int> n{0};
  if (const int k = n.fetch_add(1); k < 20)
    REXLOG_WARN("[late forms] a store into the device registers' window, {:08X} (RENUT_CARD_BIT_TEST=OFF for this game)", ea);
}
#endif

# renut - ReXGlue Recompiled Project
#
# This file is yours to edit. 'rexglue migrate' will NOT overwrite it.
# SDK boilerplate lives in generated/rexglue.cmake.

cmake_minimum_required(VERSION 3.25)
# nfsmw-nx (2026-12-02): C too. The base renderer enabled it (gpu.cmake), and a build without that renderer (decision B)
# still has C libraries (the SDK's, the 287 render stack's uam and zstd).
project(renut LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# banjo-nx (from peggle2-nx, 2026-10-13): -mearly-ra=none for everything compiled for the console. devkitA64 GCC 16.1
# runs an AArch64 "early register allocation" pass at -O2 and above (-mearly-ra=all). In Peggle 2's console build it
# dropped 38 of the table lookups of the XDK's streaming copy (the two-register lookup of the NEON vperm helper,
# rex/ppc/intrinsics.h: V2x16QI pseudos that need consecutive registers) and overwrote the register holding a
# constant: large textures came out as garbage on the console only (clang builds the PC code correctly, so no PC check
# can see it). Banjo's ELF of 2026-10-13 shows the same routine complete (159 lookups) and no self-indexed lookup
# anywhere, but the trigger is there. Here, before the SDK is added, so its libraries and any later LTO link get it
# too (a toolchain-file flag would only reach a fresh build folder: CMake caches those). Checked after a build: the
# flag in every compile command, and no `tbl vA, {vB}, vB` in a recompiled function. BANJO_SWITCH_EARLY_RA=ON puts
# the compiler's default back.
option(BANJO_SWITCH_EARLY_RA "Leave GCC's AArch64 early register allocation pass on (Switch; miscompiles, see above)" OFF)
# Line tables (-g1) for the three hot renderer files, so tools/switch_hot_lines.py can say where inside a function a
# console profile's samples fall. -g does not change the generated code: an ELF built with this ON has every function
# at the address of the same sources built with it OFF, so it names the samples of a run of the normal NRO.
option(BANJO_SWITCH_RENDERER_LINES "Switch: line tables for the hot native renderer files (profiling aid)" OFF)
# renut-ultimate (2026-12-13, game-code batch 3): the same for the game's code, the generated files and the machine
# copies, so tools/console_waits.py can name the guest instruction each console sample fell on.
option(BANJO_SWITCH_GAME_LINES "Switch: line tables for the recompiled game code and its copies (profiling aid)" OFF)
# banjo-nx (2026-11-20, the render thread against renut-nx 1.0.2): full debug info (-g, with the inlined functions)
# for Renut's renderer and plume, so a console profile's samples can be named by the source function they fall in
# even where PGO and LTO inlined it (1.0.2's ELF had it; the ultimate build's had none). -g does not change the code.
option(BANJO_SWITCH_RENUT_DEBUG_INFO "Switch: -g for Renut's renderer and plume (profiling aid)" OFF)
# banjo-nx (2026-11-20): the renderer's diagnostic censuses (blur_renut_diag_stage_census, blur_renut_diag_batch_census)
# compiled in. OFF (the Switch's default): their checks are constant false and every census block compiles away; the
# keys do nothing. In Showdown Town the checks with the keys off cost N&B's render thread ~0.1 us a draw.
option(BANJO_SWITCH_DIAG_CENSUS "Switch: compile in the renderer's diagnostic censuses" OFF)
# pgr4-nx (2026-12-10): the censuses compiled into the renderer library (banjo_renut_gpu) alone. BANJO_SWITCH_DIAG_CENSUS
# changes the renut target's flags too, which compiles its four hot shards again (~9 GB each with GCC; four at once ran
# a 64 GB PC out of memory for an hour); every census of the game thread's host code (ssasr_renut_host50_census, the
# setters', the deltas') is in banjo_renut_gpu. The renut target keeps RENUT_DIAG_CENSUS_OFF.
option(BANJO_SWITCH_DIAG_CENSUS_RENDERER "Switch: compile the censuses into banjo_renut_gpu only (not the renut target)" OFF)
# (Set on the renderer's targets below, where they exist: a directory-wide definition recompiled the generated game
# code, ~1,000 files, for a definition it never reads.)
if(REXGLUE_PLATFORM_SWITCH AND NOT BANJO_SWITCH_EARLY_RA)
    add_compile_options(-mearly-ra=none)
    add_link_options(-mearly-ra=none)
endif()
# banjo-nx (package 27, codegen round): atomics inline. GCC's default for AArch64 calls out-of-line helpers
# (__aarch64_cas4_acq, __aarch64_ldadd8_rel, ...) that test for LSE atomics at run time; the A57 has none, so every
# atomic was a call, a load and a branch before the same load-exclusive / store-exclusive loop this writes inline (75
# call sites in the ELF of package 26: shared_ptr counts, the SDK's and the renderers' atomics). The same instructions.
option(BANJO_SWITCH_OUTLINE_ATOMICS "Switch: GCC's out-of-line atomic helpers (its default; OFF writes them inline)" OFF)
if(REXGLUE_PLATFORM_SWITCH AND NOT BANJO_SWITCH_OUTLINE_ATOMICS)
    add_compile_options(-mno-outline-atomics)
endif()

# renut-ultimate (2026-11-07): the SDK's libraries in each Switch build folder (sdk/CMakeLists.txt), so they can be built
# with each folder's LTO and PGO options (BANJO_SWITCH_SDK_OPT below).
if(REXGLUE_PLATFORM_SWITCH)
    set(REXGLUE_OUTPUT_IN_BUILD ON CACHE BOOL "The SDK's libraries and tools in this build folder")
endif()
# sasrt-nx (2026-11-11, port 71): the SDK's small helpers forced inline (sdk/include/rex/ppc/diet_ops.h,
# REX_SMALL_HELPER). Before the SDK's targets (generated/rexglue.cmake adds them), so the switch reaches them too.
option(SASRT_FORCE_INLINE_HELPERS "The SDK's one-instruction helpers forced inline (OFF: REX_NO_FORCED_HELPERS)" ON)
if(NOT SASRT_FORCE_INLINE_HELPERS)
    add_compile_definitions(REX_NO_FORCED_HELPERS)
endif()
# sasrt-nx (2026-11-11, port 72; its idea 43 F1-F4): VMX's estimates and multiply-add / -subtract in their faster AArch64
# forms (tools/vmx_float_macros.py): vrsqrtefp / vrefp as frsqrte / frecpe with two Newton steps, vlogefp as a NEON log2
# estimate, vmaddfp / vnmsubfp as one fused multiply-add. NOT bit-identical to the exact forms the port computed before:
# sasrt-nx's console fuzz (64 M lanes each) put the estimates within 3 ulp (vrsqrtefp) and 1 ulp (vrefp) of exact and the
# fused forms different in 2.4 % of lanes (one rounding, as the 360's own vmaddfp); the 360's estimates are good to about
# 1/4096. ON at the user's word (2026-11-11). AArch64 only: the PC keeps the exact expressions. Global, so the SDK and
# the copies see the same. An existing build folder keeps a cached OFF: cmake -DSASRT_VMX_FAST_ESTIMATES=ON
# -DSASRT_VMX_FUSED_MADD=ON on it.
option(SASRT_VMX_FAST_ESTIMATES "VMX vrsqrtefp / vrefp / vlogefp as AArch64 estimates (not bit-exact)" ON)
option(SASRT_VMX_FUSED_MADD "VMX vmaddfp / vnmsubfp as one fused multiply-add (not bit-exact)" ON)
if(SASRT_VMX_FAST_ESTIMATES)
    add_compile_definitions(REX_VMX_FAST_ESTIMATES)
endif()
if(SASRT_VMX_FUSED_MADD)
    add_compile_definitions(REX_VMX_FUSED_MADD)
endif()
# blur-nx (2026-11-12): the scalar fmadds / fmsubs / fnmadds / fnmsubs rounded once
# in single precision, as the Xenon does (tools/fma_single.py, sdk/include/rex/ppc/fma_single.h), instead of the double
# fused multiply-add rounded again to single: one unit in the last place apart in rare cases (about one operation in a
# few hundred million), and single-precision chains stay in float registers. OFF: the double rounding, as before.
option(BLUR_FMADDS_SINGLE "Scalar fmadds and kin rounded once in single precision (the Xenon's rounding; not bit-exact to the double form)" ON)
if(NOT BLUR_FMADDS_SINGLE)
    add_compile_definitions(REX_FMADDS_DOUBLE_ROUNDING)
endif()
# renut-ultimate (2026-11-16, port 144; tw2de_nx's fix, off by default at the user's word): fnmadd / fnmsub and their
# single forms with the PowerPC's sign of zero and NaN (sdk/include/rex/ppc/fpu_fma.h, tools/fnm_sign.py's
# REX_FNEG_FUSED). GCC folds the generated -std::fma(...) into FNMADD / FMSUB, which give +0 where the 360 gives -0 and
# negate a NaN result (Xenia's hardware-recorded tests: 160 cases). ON: the fused result kept by an empty asm, then
# negated unless NaN (an instruction or two more a site; Katamari: 272 sites). A compile-time switch: retrain the PGO
# profile.
option(TW2DE_FNMADD_SIGN "fnmadd / fnmsub with the PowerPC's sign of zero and NaN (exact; off by default)" OFF)
if(TW2DE_FNMADD_SIGN)
    add_compile_definitions(REX_FNMADD_SIGN_EXACT)
endif()
# renut-ultimate (2026-11-16, port 144; tw2de_nx's, off by default at the user's word): vsl / vsr with a count per byte,
# as the hardware shifts (rex/ppc/intrinsics.h REX_VSHIFT_PER_BYTE; Xenia's hardware-recorded tests: 453 of 475 vsl
# cases with counts that differ between bytes). The same as before for the ISA's uniform counts; on AArch64 five NEON
# instructions each (the default vsl goes through memory). Katamari: 112 vsr sites. Retrain the PGO profile.
option(TW2DE_VSHIFT_PER_BYTE "vsl / vsr with each byte's own shift count, as the hardware (off by default)" OFF)
if(TW2DE_VSHIFT_PER_BYTE)
    add_compile_definitions(REX_VSHIFT_PER_BYTE)
endif()
# blur-nx (2026-11-12, codegen-ideas-3 CG-13): all guest
# float code with the host's flush mode on (rex/ppc/context.h, rex/ppc/diet_ops.h): no `msr fpcr` switch in the game code
# after a thread's first, and the any-mode float helpers as the plain operations. NOT bit-exact: the Xenon's scalar FPU
# keeps denormals (values below FLT_MIN / DBL_MIN), which this flushes to zero as its VMX unit does. The PC census
# (banjo_diag_runtime_census: "[census] CG-13" lines, tools/census_sites.py --denormal) counts the results it changes.
# A compile-time switch: every generated file, the copies and the SDK runtime change with it (retrain the PGO profile).
# renut-ultimate (2026-11-13, port 133): ON by default in the Switch build (each switch is an `msr fpcr` on the console: Katamari's game code does
# about 1.2 million a second on the PC; blur-nx's console +4.6 % fps). OFF by default in the PC build, which stays
# exact: the census counts what the Switch build changes only where the mode still switches
# (tools/cg13_census.ps1). An existing build folder keeps its cached value: -DBLUR_FPCR_ONE_MODE=ON / OFF changes it.
if(REXGLUE_PLATFORM_SWITCH)
    set(_blur_fpcr_one_mode_default ON)
else()
    set(_blur_fpcr_one_mode_default OFF)
endif()
option(BLUR_FPCR_ONE_MODE "All guest float code in the flush mode (no FPCR switches; not bit-exact for scalar denormals)"
       ${_blur_fpcr_one_mode_default})
if(BLUR_FPCR_ONE_MODE)
    add_compile_definitions(REX_FPCR_ONE_MODE)
endif()
# renut-ultimate (2026-11-14, port 140; blur-nx's docs/cpu-near-exact-50-1113.md): the compile-time near-exact switches
# (rex/ppc/diet_ops.h, context.h, tools/near_exact.py), each the code before when off. NOT bit-exact in rare cases:
# #1 REX_NX_SNAN_PASS, #2 REX_NX_FCTI_NO_NAN, #17 REX_NX_DIV_NO_CHECK, #41 REX_NX_FCMP_NO_UN, #42 REX_NX_VMINMAX_FAST,
# #5 REX_NX_XER_SO_ZERO, #19 REX_NX_NO_TRAPS (a trap only logs). OFF in the base: each game runs the PC census
# (banjo_diag_runtime_census, the "[census] near-exact" lines) before turning them on. blur-nx's census took #2 (NaN
# conversions not rare: 80 a second) and #42 (4 % of vector max/min lanes differ) out of the set; BLUR_NX_ONLY names
# switches to use alone (a ;-list, for a bisect; #2 and #42 only this way), BLUR_NX_SKIP leaves some out. Every
# generated file, the copies and the SDK change with them: retrain the PGO profile.
# renut-ultimate (2026-12-09, game-code idea 83; docs/game-code-ideas.md): #1 alone ON by default, as the user's rule has
# what is closer to the Xbox 360 (2026-11-30): the Xenon's lfs / stfs pair keeps a signalling NaN's bits, which
# QuietSingleBits (rex/ppc/diet_ops.h) set the quiet bit of. With it the function is the identity: no compare and
# select at the 14,472 float copies of this tree, and GCC copies the word as it is. The forms self-check expects the
# switch's form (port 184). RENUT_SNAN_PASS=OFF: quieted, as before (BLUR_NEAR_EXACT still turns it on with the rest).
option(RENUT_SNAN_PASS "Float copies keep a signalling NaN's bits, as the Xenon does (closer to the 360)" ON)
if(RENUT_SNAN_PASS)
    add_compile_definitions(REX_NX_SNAN_PASS)
endif()
option(BLUR_NEAR_EXACT "blur-nx's near-exact compile-time switches (not bit-exact in rare cases)" OFF)
set(BLUR_NX_ONLY "" CACHE STRING "With BLUR_NEAR_EXACT: only these switches (a ;-list, for a bisect; empty: all)")
set(BLUR_NX_SKIP "" CACHE STRING "With BLUR_NEAR_EXACT: every switch but these (a ;-list)")
set(_blur_nx_switches REX_NX_SNAN_PASS REX_NX_DIV_NO_CHECK REX_NX_FCMP_NO_UN REX_NX_XER_SO_ZERO REX_NX_NO_TRAPS)
if(BLUR_NEAR_EXACT AND NOT BLUR_NX_ONLY STREQUAL "")
    list(APPEND _blur_nx_switches REX_NX_FCTI_NO_NAN REX_NX_VMINMAX_FAST)
endif()
if(BLUR_NEAR_EXACT)
    foreach(_s ${_blur_nx_switches})
        if((BLUR_NX_ONLY STREQUAL "" OR _s IN_LIST BLUR_NX_ONLY) AND NOT _s IN_LIST BLUR_NX_SKIP)
            if(NOT (_s STREQUAL "REX_NX_SNAN_PASS" AND RENUT_SNAN_PASS))  # game-code idea 83: already on
                add_compile_definitions(${_s})
            endif()
            message(STATUS "near-exact: ${_s}")
        endif()
    endforeach()
endif()
# renut-ultimate (2026-11-14, port 140; blur-nx's #66, exact): the generated tree's store cards by the copies' rule
# (tools/store_cards.py: only the pages whose cards Renut reads, a card written only when not set yet). ON, as in
# blur-nx's every build; OFF: every store marks its card as before.
# nfsmw-nx (2026-12-07): OFF now, gears-nx's plain cards (its gears-notes.md "The plain cards", 2026-11-21: REX_CARD as
# lsr + strb, no test, no branch; its game thread 43-48 -> 37-38 % of a core, the picture the same). NFSMW's game thread
# is one of its three walls in races. Needs its own PGO profile (the generated code's control flow changes).
option(BLUR_CARD_VIEWS_ONLY "The generated tree's store cards only for Renut's views, written only when set (exact)" OFF)
if(BLUR_CARD_VIEWS_ONLY)
    add_compile_definitions(REX_CARD_VIEWS_ONLY)
endif()
# renut-ultimate (2026-12-09, game-code batch 1; docs/game-code-ideas.md). Each is exact; OFF gives the form before.
#   - RENUT_LOOKUP_BASE_RELATIVE (idea 5): the indirect-call dispatch table read at base + constant + 2 * target (the
#     code generator's _indirect_call.inja): one instruction fewer at every indirect call. OFF: REX_LOOKUP_FUNC_PLAIN.
option(RENUT_LOOKUP_BASE_RELATIVE "Indirect calls: the dispatch table read base-relative (exact)" ON)
if(NOT RENUT_LOOKUP_BASE_RELATIVE)
    add_compile_definitions(REX_LOOKUP_FUNC_PLAIN)
endif()
#   - RENUT_GOT_FREE_GLOBALS (idea 18): the globals the game code reads on its hot paths (the card groups, the guest
#     compare-and-swap's flags, the site caches' dirty flag, the A/B word, the hand natives' states) declared hidden on
#     the Switch, so their address is adrp + add, not a load from the GOT (cpu/banjo_hot_common.h, the post-codegen
#     steps' declarations in renut_pch.h). OFF: REX_GLOBALS_VIA_GOT.
option(RENUT_GOT_FREE_GLOBALS "Game code: hot globals reached without the GOT on the Switch (exact)" ON)
if(NOT RENUT_GOT_FREE_GLOBALS)
    add_compile_definitions(REX_GLOBALS_VIA_GOT)
endif()
#   - RENUT_DISPATCH_CHECK_ROUNDED (idea 56): an indirect call's range check against the checked size rounded up to 4 KB
#     (one compare with an encodable immediate; the runtime's table covers it, its tail null). OFF: the exact range
#     (REX_DISPATCH_CHECK_EXACT).
#   - RENUT_CARD_RANGE_ONE_COMPARE (idea 55): "no run" is page 0 and a card mark's page test drops the first range's
#     upper bound (pages are 20 bits): two instructions fewer per mark, the same pages. OFF: REX_CARD_RANGE_PLAIN.
option(RENUT_CARD_RANGE_ONE_COMPARE "Card marks: the page test with one bound fewer (exact)" ON)
if(NOT RENUT_CARD_RANGE_ONE_COMPARE)
    add_compile_definitions(REX_CARD_RANGE_PLAIN)
endif()
#   - RENUT_CARD_GROUP_INDEXED (idea 65): a card group's byte stored through the groups' base and index, the card's
#     zero ordered by a volatile store, not an "m" operand: two adds fewer per mark. OFF: REX_CARD_GROUP_PLAIN_ASM.
option(RENUT_CARD_GROUP_INDEXED "Card marks: the group store with a register index (exact)" ON)
if(NOT RENUT_CARD_GROUP_INDEXED)
    add_compile_definitions(REX_CARD_GROUP_PLAIN_ASM)
endif()
#   - RENUT_GEN_CARD_RUNS (idea 16): the generated functions without a copy mark their store cards by runs (a compare
#     per store, the mark when the page changes and before each return, call and fence: tools/gen_card_runs.py).
#     OFF: RENUT_GEN_CARD_RUNS_OFF (a mark at every store, as before).
option(RENUT_GEN_CARD_RUNS "Generated tree: store-card runs (exact)" ON)
if(NOT RENUT_GEN_CARD_RUNS)
    add_compile_definitions(RENUT_GEN_CARD_RUNS_OFF)
endif()
#   - RENUT_CARD_MARK_OUTLINE (idea 70): the copies' card mark called out of line and cold, a flush with no run pending
#     one test (REX_CARD_MARK_COLD). Port 709 (2026-12-11): OFF, the whole mark inline at each run change and flush as
#     before the batch: on the console the cold call ran at nearly every flush (1.2 % of the main thread in the call
#     alone), and with it inline the threads that run game code took 2-3 % less a frame. (The option was
#     RENUT_CARD_MARK_COLD, ON; renamed so that build folders configured before take the new default.)
option(RENUT_CARD_MARK_OUTLINE "Copies: the card mark out of line and cold, an empty flush one test (exact)" OFF)
if(RENUT_CARD_MARK_OUTLINE)
    add_compile_definitions(REX_CARD_MARK_COLD)
endif()
# Batch 3 (2026-12-13; docs/game-code-ideas.md, ideas 146 on):
#   - RENUT_CARD_DIRECT (idea 160): each card store tests its own address (one compare) and reads its card; no run kept in
#     a register, nothing to flush at calls and returns (cpu/banjo_hot_card_runs.h, the pch's REX_GEN_CARD_RUNS forms).
#     OFF: the runs.
option(RENUT_CARD_DIRECT "Store cards: each store tests its own address, no card run and no flushes (exact)" ON)
if(RENUT_CARD_DIRECT)
    add_compile_definitions(REX_CARD_DIRECT)
endif()
# Batch 4 (2026-12-14; docs/game-code-ideas.md, ideas 231 on):
#   - RENUT_CARD_BIT_TEST (234, 247): a store's card test is its address's sign bit. OFF: the compare with 0x7F000000.
#   - RENUT_CARD_STRAIGHT (262): no test in front of a store's card. OFF: 234's, or the compare.
#   - RENUT_QUIET_CARDS (245; Switch): a card that has to be cleared, one assembly routine that keeps every register
#     (sdk/src/core/quiet_calls_switch.cpp). OFF: seven instructions at each store.
#   - RENUT_INDIRECT_SHARED (244, 246, 248; Switch): calls through pointers with one call a site, the rest shared, and 2,048
#     words of targets in front of the dispatch table (tools/indirect_calls.py). OFF: each site has its own ways out.
#   - RENUT_QUIET_TEXT (233, 249; Switch): the text loops' eight bytes at a time in assembly that uses seven registers
#     (rex/ppc/byte_loops.h). OFF: C++ functions.
#   - RENUT_STACK_RANGE (231; Switch): the compiler is told where guest stacks lie (tools/late_forms.py). OFF: not told.
#   - RENUT_LATE_FORMS_CHECK (PC and Switch): looks, at every function and store, whether what 231 and 234 take for granted holds,
#     and compares every address, float and word of tools/stack_vectors.py (268, 273) with the stack's; logs where it does not hold,
#     and every 30 s how many it compared (cpu/banjo_hot_guest.cpp). For test runs.
option(RENUT_CARD_BIT_TEST "Store cards: the test is the address's sign bit (exact but for the device registers' window)" ON)
if(RENUT_CARD_BIT_TEST)
    add_compile_definitions(REX_CARD_BIT_TEST)
endif()
option(RENUT_CARD_STRAIGHT "Store cards: no test of the address, the card itself is looked at (exact; game-code idea 262)" ON)
if(RENUT_CARD_STRAIGHT)
    add_compile_definitions(REX_CARD_STRAIGHT)
endif()
option(RENUT_VRSQRTEFP_MULX "Switch: vrsqrtefp's zero and infinity by FMULX, no selection (the same bits; game-code idea 266)" ON)
if(NOT RENUT_VRSQRTEFP_MULX)
    add_compile_definitions(REX_VRSQRTEFP_SELECT)
endif()
# Port 2044 (brazuca-nx, xsaja, 2026-12-28; tools/vmx_float_macros.py has the numbers): vrsqrtefp with one Newton step, not two: 20 cycles less a
# square root, as near to the 360's results as two steps are (nearer behind two rounds of the game's own), but other last bits than theirs: ON
# since 2026-12-28. With RENUT_VRSQRTEFP_MULX only. RENUT_RSQRT_AB, for a timing build alone: both forms, A/B 1351.
option(RENUT_RSQRT_ONE_STEP "Switch: vrsqrtefp with one Newton step (last bits differ from the two-step form; as near to the 360)" ON)
option(RENUT_RSQRT_AB "Switch, for timing: vrsqrtefp's two forms side by side, two steps in the off half of A/B 1351" OFF)
if(RENUT_RSQRT_ONE_STEP)
    add_compile_definitions(REX_RSQRT_ONE_STEP)
    if(RENUT_RSQRT_AB)
        add_compile_definitions(REX_RSQRT_AB)
    endif()
endif()
option(RENUT_QUIET_CARDS "Switch: cards cleared by one assembly routine that keeps every register (exact)" ON)
if(RENUT_QUIET_CARDS)
    add_compile_definitions(REX_QUIET_CARDS)
endif()
option(RENUT_INDIRECT_SHARED "Switch: calls through pointers share their slow ways, a small table in front of the big one (exact)" ON)
if(RENUT_INDIRECT_SHARED)
    add_compile_definitions(REX_INDIRECT_SHARED)
endif()
option(RENUT_QUIET_TEXT "Switch: the text loops' shared halves in assembly, seven registers (exact)" ON)
if(RENUT_QUIET_TEXT)
    add_compile_definitions(REX_TEXT_ALL_QUIET)
else()
    add_compile_definitions(REX_TEXT_PLAIN_CALLS)
endif()
#   - RENUT_INTERLOCKED_PAIR (253; Switch): an interlocked add gives its old word and its sum out of the loop (rex/ppc/interlocked.h).
option(RENUT_INTERLOCKED_PAIR "Switch: interlocked adds give both their values out of the loop (exact)" ON)
if(NOT RENUT_INTERLOCKED_PAIR)
    add_compile_definitions(REX_INTERLOCKED_SUM_AGAIN)
endif()
#   - RENUT_TINY_CALLS (254): the copies' calls of functions of a few instructions as the function's text (tools/tiny_calls.py).
option(RENUT_TINY_CALLS "The copies' calls of tiny functions inline (exact)" ON)
if(NOT RENUT_TINY_CALLS)
    add_compile_definitions(REX_TINY_CALLS_OFF)
endif()
#   - RENUT_HIDDEN_SYMBOLS (258; Switch): every declaration after rex/platform.h hidden, so that a variable of another file is
#     read without its address from the global offset table first. An LTO build does that by itself.
option(RENUT_HIDDEN_SYMBOLS "Switch: the program's own symbols hidden (exact)" ON)
if(NOT RENUT_HIDDEN_SYMBOLS)
    add_compile_definitions(REX_DEFAULT_VISIBILITY)
endif()
#   - RENUT_STACK_VECTORS (268): vector accesses of stack slots by the stack pointer, and a float that is read back from a vector just
#     stored from the vector (tools/stack_vectors.py).
option(RENUT_STACK_VECTORS "Vector accesses of stack slots by the stack pointer (exact)" ON)
if(NOT RENUT_STACK_VECTORS)
    add_compile_definitions(REX_STACK_VECTORS_OFF)
endif()
#   - RENUT_FIXED_CTX (game-code idea 267; Switch): the guest registers' address in x27 for good, not an argument every function keeps and
#     saves a register for (rex/ppc/fixed_ctx.h, tools/fixed_ctx.py). Needs the copies in place (SASRT_HOT_IN_PLACE, below).
#     RENUT_FIXED_CTX_CHECK: a test build that compares x27 with the argument in every function of the game.
# NFSMW (2026-12-29): ON since the clean regeneration of the sync to port 2082. It must be: the generated code's
# rex_call_target_kept (tools/batch9/p.py, idea 530) takes the registers from x27 whatever this option says.
option(RENUT_FIXED_CTX "Switch: the guest registers' address in a register of its own (exact)" ON)
option(RENUT_FIXED_CTX_CHECK "Switch test builds: stop where host code enters the game without setting that register" OFF)
if(REXGLUE_PLATFORM_SWITCH AND RENUT_FIXED_CTX)
    add_compile_definitions(RENUT_FIXED_CTX)
    if(RENUT_FIXED_CTX_CHECK)
        add_compile_definitions(RENUT_FIXED_CTX_CHECK)
    endif()
endif()
option(RENUT_STACK_RANGE "Switch: the compiler is told where guest stacks lie and that they are aligned (exact)" ON)
if(NOT RENUT_STACK_RANGE)
    add_compile_definitions(REX_STACK_RANGE_OFF)
endif()
option(RENUT_LATE_FORMS_CHECK "Test builds: log a stack outside its range, a store into the device registers' window, a wrong stack vector or lane" OFF)
if(RENUT_LATE_FORMS_CHECK)
    add_compile_definitions(REX_STACK_RANGE_CHECK REX_CARD_WINDOW_LOOK)
endif()
#   - RENUT_PREFETCH_AHEAD (ideas 174 to 178): the prefetches tools/prefetch_ahead.py writes from a game's rules
#     (app/src/cpu/hot/prefetch_ahead.txt, made from its cache-miss census). OFF: compiled out. Hints only: no state changes.
option(RENUT_PREFETCH_AHEAD "Prefetch what a guest pointer's target is about to miss, by the game's own rules (exact)" ON)
option(RENUT_MISS_CENSUS_PREFETCH "Census build: the prefetch rules go through the model too (what they leave)" OFF)
if(RENUT_PREFETCH_AHEAD AND (NOT RENUT_MISS_CENSUS OR RENUT_MISS_CENSUS_PREFETCH))  # the census counts the misses they would hide
    add_compile_definitions(RENUT_PREFETCH_AHEAD)
endif()
#   - RENUT_SILENT_STORES (idea 215): the stores of a game's list (app/src/cpu/hot/silent_stores.txt, from its census) are made
#     only where they change something, on the Switch (tools/silent_stores.py).
option(RENUT_SILENT_STORES "Stores that mostly change nothing: compared first (exact; the Switch)" ON)
if(NOT RENUT_SILENT_STORES)
    add_compile_definitions(REX_SILENT_STORES_OFF)
endif()
#   - RENUT_RESET_GUARD (port 1288, 2026-12-27, src/cpu/reset_guard.h): the loops of idea 272 leave out the objects whose pages nobody has stored to
#     since they were last found clean (a second bit of the page's store card). tools/post_codegen.py puts it into the code (card_spill.py,
#     reset_guard.py; RENUT_RESET_GUARD=0 in its environment: not). OFF: compiled out, the cards' bytes as before.
option(RENUT_RESET_GUARD "Switch: loops that clear the same fields of every object of a list skip unwritten pages (key renut_reset_guard)" ON)
if(RENUT_RESET_GUARD AND REXGLUE_PLATFORM_SWITCH)
    add_compile_definitions(RENUT_RESET_GUARD)
endif()
#   - RENUT_TRAIL_SHORT_WRITE (port 801, 2026-12-17): the trail entry in four instructions and no branch (tools/prefetch_ahead.py,
#     rex_pf_trail_): a thread nobody follows writes into the idle ring (sdk/src/core/trail.cpp) instead of testing a null pointer, and
#     the rings lie on a megabyte so clearing bit 19 wraps. OFF: REX_TRAIL_CBZ, the six instructions with the test, as before.
option(RENUT_TRAIL_SHORT_WRITE "The trail entry without the null test (port 801); OFF: the test, as before" ON)
if(NOT RENUT_TRAIL_SHORT_WRITE)
    add_compile_definitions(REX_TRAIL_CBZ)
endif()
#   - RENUT_TRAIL_ADDRESSES (batch 10, 5452): the trail entry is the guest address as it stands in the register, and the helper thread makes the
#     line of it (sdk/include/rex/trail.h, Follower::addresses): one shift a visit less on the game's threads, the same lines asked for. The
#     generated renut_pch.h says to the app which form it writes, so a tree generated without the rule goes on with lines. OFF: lines, as before.
option(RENUT_TRAIL_ADDRESSES "The trail holds addresses, the helper makes the lines (batch 10, 5452); OFF: lines, as before" ON)
if(RENUT_TRAIL_ADDRESSES)
    add_compile_definitions(RENUT_TRAIL_ADDRESSES)
endif()
#   - RENUT_KATAMARI_SDK_NATIVES (2026-12-17, tools/port_natives.py): the XDK library natives of Project Gotham Racing 4 (C runtime,
#     XAudio, XAudio2 / XMA, Direct3D's XGraphics) ported for the functions that are the same instructions here
#     (app/src/cpu/hot/sdk/katamari_sdk_*_natives.h; their hand.txt lines come last). OFF: none of the headers is included, the
#     wrappers decline and the recompiled originals run. Run time: toml key katamari_sdk_natives_off, a bit a group.
# nfsmw-nx: OFF, the list holds Beautiful Katamari's addresses.
option(RENUT_KATAMARI_SDK_NATIVES "The SDK library natives ported from PGR4 (tools/port_natives.py); OFF: not included" OFF)
if(RENUT_KATAMARI_SDK_NATIVES)
    add_compile_definitions(RENUT_KATAMARI_SDK_NATIVES=1)
endif()
#   - RENUT_PREFETCH_AB (port 798): a measurement build: the rule groups of app/src/cpu/hot/prefetch_ab.txt switched off and on
#     by the in-run A/B (targets 630 to 639, and 623 to 629 for single rules, port 1520; banjo_renut_ab_targets). A test of a global before each grouped rule; OFF: none.
option(RENUT_PREFETCH_AB "Measurement build: the prefetch rule groups follow the in-run A/B (targets 623-639)" OFF)
if(RENUT_PREFETCH_AB)
    add_compile_definitions(RENUT_PREFETCH_AB)
endif()
#   - RENUT_PREFETCH_FAR (2026-12-16, a measurement of the memory model): the rules' far offsets (into the L2 only, pldl2keep).
#     OFF: those left out (RENUT_PREFETCH_NO_FAR; the near offsets and the trail as they are). The P7 groups with far offsets
#     (g1, g3, g4, g5) gained nothing on the console, where the model says the far offsets are 11 % of the main thread.
option(RENUT_PREFETCH_FAR "The prefetch rules' far offsets (pldl2keep); OFF: left out, a measurement" ON)
if(NOT RENUT_PREFETCH_FAR)
    add_compile_definitions(RENUT_PREFETCH_NO_FAR)
endif()
#   - RENUT_PLAIN_ADD (batch 10, 5424 to 5426; a measurement, OFF): a guest address whose register's upper half is zero on every way is made by
#     `add x, base, x` instead of `add x, base, w, uxtw` (on the A57 one cycle instead of two, and either integer pipe instead of the
#     multi-cycle one, by Arm's table). Exact either way; the predictor cannot see the difference, so one comparison on the console has to
#     say. OFF: the program is the same as without the rule (tools/batch9/cb.py, i5426k).
option(RENUT_PLAIN_ADD "Measurement: guest addresses by a plain 64-bit add where the register's upper half is zero (batch 10, 5426)" OFF)
if(RENUT_PLAIN_ADD)
    add_compile_definitions(RENUT_PLAIN_ADD)
endif()
#   - RENUT_RUNAHEAD (the redesign table's T14, 2026-12-17; ON at the user's word, 2026-12-18: "I want t14 on by default"; an existing
#     build folder keeps its cached value: cmake -DRENUT_RUNAHEAD=ON <folder>): a game's `run` prefetch rules post where
#     their loop is into a ring, and a helper thread on core 3 asks for the entries ahead of it (rex/runahead.h, sdk/src/core/runahead.cpp;
#     the cvar memory_runahead turns the helper on). OFF: the posts are not there at all.
option(RENUT_RUNAHEAD "Switch: the run-ahead helper's posts at a game's `run` rules (T14; exact: prefetches only)" ON)
if(RENUT_RUNAHEAD)
    add_compile_definitions(RENUT_RUNAHEAD)
endif()
#   - RENUT_RUNAHEAD_AB_POSTS (2026-12-18, a measurement build): no post while the in-run A/B has target 660 off, so the A/B weighs the
#     whole of T14 (the posts and the helper's asks) against nothing in one run (a load and a branch a post in both halves).
option(RENUT_RUNAHEAD_AB_POSTS "Measurement build: the run-ahead posts follow the in-run A/B's target 660" OFF)
if(RENUT_RUNAHEAD AND RENUT_RUNAHEAD_AB_POSTS)
    add_compile_definitions(RENUT_RUNAHEAD_AB_POSTS)
endif()
#   - RENUT_HAND_B16_NEON / RENUT_HAND_B16_AB (the redesign table's T4, 2026-12-18): Katamari's hand natives move 16 bytes at a time
#     through a NEON q register instead of an inline memcpy (app/src/cpu/hot/banjo_hand_natives.h, detail::WithB16). _AB, a
#     measurement build: the NEON form except in the off half of the in-run A/B's target 662. Both OFF: the memcpy form, as before.
option(RENUT_HAND_B16_NEON "Katamari's hand natives: 16-byte moves through NEON q registers (T4)" OFF)
option(RENUT_HAND_B16_AB "Measurement build: the T4 form follows the in-run A/B's target 662" OFF)
if(RENUT_HAND_B16_NEON)
    add_compile_definitions(RENUT_HAND_B16_NEON)
endif()
if(RENUT_HAND_B16_AB)
    add_compile_definitions(RENUT_HAND_B16_AB)
endif()
option(RENUT_PREFETCH_AHEAD_L2 "RENUT_PREFETCH_AHEAD's lines into the L2 cache only" OFF)
if(RENUT_PREFETCH_AHEAD_L2)
    add_compile_definitions(RENUT_PREFETCH_AHEAD_L2)
endif()
#   - RENUT_FPCR_SET_AT_START (idea 168): with BLUR_FPCR_ONE_MODE, no test of the flush mode in front of vector code: every
#     guest thread sets it at its start (rex/ppc/context.h). Nothing without the one mode. OFF: the test.
option(RENUT_FPCR_SET_AT_START "One flush mode: set at a thread's start only, not tested at vector code (exact)" ON)
if(RENUT_FPCR_SET_AT_START)
    add_compile_definitions(REX_FPCR_SET_AT_START)
endif()
#   - RENUT_CLOCK_INLINE (idea 169): the guest's time base read inline (rex/chrono/guest_clock.h). OFF: RENUT_CLOCK_CALL.
option(RENUT_CLOCK_INLINE "The guest's time-base reads inline on the Switch (the same count)" ON)
if(NOT RENUT_CLOCK_INLINE)
    add_compile_definitions(RENUT_CLOCK_CALL)
endif()
#   - RENUT_HAND_MATRIX_ROWS (idea 147) / RENUT_HAND_SNAN_VECTOR (idea 148): the hand natives' matrix products without the
#     transposition and pairwise adds (rex/ppc/vec_matrix.h), their signalling-NaN tests on whole vectors. OFF:
#     RENUT_HAND_MATRIX_DOTS / RENUT_HAND_SNAN_WORDS (the dot products, the word tests).
option(RENUT_HAND_MATRIX_ROWS "Hand natives: matrix products row by row, no transposition or pairwise adds (exact)" ON)
if(NOT RENUT_HAND_MATRIX_ROWS)
    add_compile_definitions(RENUT_HAND_MATRIX_DOTS)
endif()
option(RENUT_HAND_SNAN_VECTOR "Hand natives: signalling-NaN tests on whole vectors (exact)" ON)
if(NOT RENUT_HAND_SNAN_VECTOR)
    add_compile_definitions(RENUT_HAND_SNAN_WORDS)
endif()
#   - RENUT_HAND_CHAIN_STRAIGHT (port 1861, ideas 5950 to 5954, 2026-12-28; Switch): Katamari's transform chain (sub_82277E70) in one straight line for
#     each of its paths, every matrix in registers. OFF: RENUT_HAND_CHAIN_GENERIC (one body for all paths).
option(RENUT_HAND_CHAIN_STRAIGHT "Switch: Katamari's transform chain a straight line a path, no register saved (exact)" ON)
if(NOT RENUT_HAND_CHAIN_STRAIGHT)
    add_compile_definitions(RENUT_HAND_CHAIN_GENERIC)
endif()
#   - RENUT_PURE_LFS_SHARED (port 1862, idea 5955, 2026-12-28; Switch): an exact single load's denormal way once (rex/ppc/diet_ops.h, SingleToDoublePure).
#     OFF: REX_PURE_LFS_IN_LINE (ten instructions at each load).
option(RENUT_PURE_LFS_SHARED "Switch: a denormal single's conversion in one shared routine (exact)" ON)
if(NOT RENUT_PURE_LFS_SHARED)
    add_compile_definitions(REX_PURE_LFS_IN_LINE)
endif()
#   - RENUT_HAND_LIVE_ONLY (idea 188): in the form that runs, the hand natives leave the registers something reads after them
#     (app/generated/hand_live_out.h, tools/hand_live_out.py) and not their dead stack frame. OFF: RENUT_HAND_ALL_REGISTERS.
option(RENUT_HAND_LIVE_ONLY "Hand natives: leave the live registers only, no dead stack frame (proven)" ON)
if(NOT RENUT_HAND_LIVE_ONLY)
    add_compile_definitions(RENUT_HAND_ALL_REGISTERS)
endif()
#   - RENUT_NATIVES_FIXED (port 1291, idea 3503, 2026-12-27; Switch): whether a hand native is on is a constant of the build, taken from the
#     game's own settings file (app/<game>_switch_defaults.toml: each key of kKeys in banjo_hot_guest.cpp, and katamari_sdk_natives_off), as the
#     two keys below: every native asked its state byte and the in-run A/B's target first, with a cold call that could have changed the whole
#     context. The start says which key asks for something else ([hot] ... has no effect). OFF: the keys act again (and A/B 69, 661).
#     Port 2079 (Table Tennis): a list of any length, and a game's own natives behind it (cpu/hot/own_natives.h); how they are read: cmake/natives_fixed.cmake.
option(RENUT_NATIVES_FIXED "Switch: the hand natives' keys fixed at build time from the game's settings file (exact)" ON)
if(RENUT_NATIVES_FIXED AND REXGLUE_PLATFORM_SWITCH)
    file(GLOB _renut_nf_toml "${CMAKE_CURRENT_SOURCE_DIR}/*_switch_defaults.toml")
    list(LENGTH _renut_nf_toml _renut_nf_tomls)
    if(NOT _renut_nf_tomls EQUAL 1)
        message(STATUS "RENUT_NATIVES_FIXED: ${_renut_nf_tomls} settings files: the natives ask their keys at run time")
    else()
        include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/natives_fixed.cmake")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_renut_nf_toml}" "${CMAKE_CURRENT_SOURCE_DIR}/src/cpu/banjo_hot_guest.cpp")
        renut_natives_fixed("${_renut_nf_toml}" "${CMAKE_CURRENT_SOURCE_DIR}/src/cpu/banjo_hot_guest.cpp" _renut_nf_definitions _renut_nf_says)
        add_compile_definitions(${_renut_nf_definitions})
        message(STATUS "RENUT_NATIVES_FIXED: ${_renut_nf_says}")
    endif()
endif()
#   - RENUT_GUEST_CAS_FIXED (idea 78) / RENUT_GUEST_FENCES_FIXED (idea 79): the guest compare-and-swap's relaxed form
#     and the guest fences' split forms (the keys' defaults) without their run-time tests. OFF:
#     REX_GUEST_CAS_RUNTIME_SWITCH / REX_GUEST_FENCES_RUNTIME_SWITCH (the keys blur_guest_cas_relaxed and
#     blur_guest_fences_split act again).
option(RENUT_GUEST_CAS_FIXED "Guest compare-and-swap: the relaxed form fixed (no run-time test)" ON)
if(NOT RENUT_GUEST_CAS_FIXED)
    add_compile_definitions(REX_GUEST_CAS_RUNTIME_SWITCH)
endif()
option(RENUT_GUEST_FENCES_FIXED "Guest fences: the split forms fixed (no run-time test)" ON)
if(NOT RENUT_GUEST_FENCES_FIXED)
    add_compile_definitions(REX_GUEST_FENCES_RUNTIME_SWITCH)
endif()
#   - RENUT_DOUBLE_STORES_VECTOR (idea 86): a stfd's double stored from the vector unit (rev64, str d; tools/double_stores.py).
#     OFF: REX_DOUBLE_STORES_INTEGER (fmov to an integer register, rev, str, as before).
#   - RENUT_FLOAT_BE_REG_FORM (idea 87): rex::ppc::FloatToBigEndian swaps the register the value is in (no zeroing
#     move first). OFF: REX_FLOAT_BE_LANE_FORM (the lane form).
option(RENUT_FLOAT_BE_REG_FORM "Single stores swapped in their own register (exact: the same bytes)" ON)
if(NOT RENUT_FLOAT_BE_REG_FORM)
    add_compile_definitions(REX_FLOAT_BE_LANE_FORM)
endif()
#   - RENUT_SINGLE_STORES_VECTOR (idea 88): a plain conversion's single stored from the vector unit
#     (tools/single_stores.py). OFF: REX_SINGLE_STORES_INTEGER (fmov to an integer register, rev, str).
option(RENUT_SINGLE_STORES_VECTOR "Single stores from the vector unit (exact: the same bytes)" ON)
if(NOT RENUT_SINGLE_STORES_VECTOR)
    add_compile_definitions(REX_SINGLE_STORES_INTEGER)
endif()
option(RENUT_DOUBLE_STORES_VECTOR "Double stores from the vector unit (exact: the same bytes)" ON)
if(NOT RENUT_DOUBLE_STORES_VECTOR)
    add_compile_definitions(REX_DOUBLE_STORES_INTEGER)
endif()
option(RENUT_DISPATCH_CHECK_ROUNDED "Indirect calls: the range check as one encodable compare (exact)" ON)
if(NOT RENUT_DISPATCH_CHECK_ROUNDED)
    add_compile_definitions(REX_DISPATCH_CHECK_EXACT)
endif()
#   - RENUT_CARD_RUN_COMPARE (idea 10): a card run's test at each store as one compare with the page shift folded in and
#     the page change out of line (cpu/banjo_hot_card_runs.h). OFF: REX_CARD_RUN_PLAIN_COMPARE.
option(RENUT_CARD_RUN_COMPARE "Store cards: a run's test at each store as one shifted compare (exact)" ON)
if(NOT RENUT_CARD_RUN_COMPARE)
    add_compile_definitions(REX_CARD_RUN_PLAIN_COMPARE)
endif()
# Port 1929 (host code round, 2026-12-28): FFmpeg's WMV3 decoder, which only a movie hook such as src/cpu/katamari_wmv_ffmpeg.cpp calls: 357 KB of
# the NRO and 229 KB of zeroed memory. ON: in the program, as before. A port whose own code has no WMV movies decoded by FFmpeg writes OFF here.
# Code that names AV_CODEC_ID_WMV3 then stops the build with this switch's name, the log says at the start that the decoder is not there, and a
# search for it at run time is an error line.
option(RENUT_WMV3_DECODER "FFmpeg's WMV3 decoder in the program (movies by a hook of the port's own)" ON)
if(NOT RENUT_WMV3_DECODER)
    add_compile_definitions(RENUT_WITHOUT_WMV3)
endif()
include(generated/rexglue.cmake)
# Port 158 (from fnxf_xiii, its note of 2026-10-26): the function registration (generated/renut_register.cpp, one
# function of about 44,000 SetFunction calls, run once at start) without optimisation in the Switch build. GCC's
# optimisation of it was the build's critical path: 1,171 s of a 1,195 s full Switch build (Katamari, 2026-11-18;
# fnxf_xiii: 81 minutes at -O2). Appended to the generated sources' options, so it comes after their -O level and
# wins. Without the precompiled header: GCC does not use a PCH made with optimisation in an -O0 file ("__OPTIMIZE__ not
# defined"); renut_init.h includes renut_pch.h itself. LTO keeps each function's own level. OFF: as before.
option(BANJO_REGISTER_O0 "Switch: the function registration file at -O0, without the PCH (build time)" ON)
if(BANJO_REGISTER_O0 AND REXGLUE_PLATFORM_SWITCH AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/generated/renut_register.cpp")
    set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/generated/renut_register.cpp" APPEND PROPERTY COMPILE_OPTIONS -O0)
    set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/generated/renut_register.cpp" PROPERTY SKIP_PRECOMPILE_HEADERS ON)
endif()

# banjo-nx (from sa2-nx): the optimised codegen. The build re-runs the generator by itself whenever an input in
# codegen.d changes (renut_config.toml with the codegen keys, the xex, the generator binary). That rewrites
# app/generated and would silently drop the post-codegen steps (no-volatile pch + loop barriers, direct calls): they are
# appended to the same command (docs/enhancements.md, "Build-time"). The Switch cross build has no generator target.
if(TARGET renut_codegen)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_SOURCE_DIR}/generated/codegen.build.stamp" APPEND
        COMMAND "${CMAKE_COMMAND}" -E env "REXSDK_DIR=${REXSDK_DIR}"
                "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/post_codegen.py" --from-build)  # tabletennis-nx
endif()
# The codegen flavour (written by tools/post_codegen.py) names the build in the "[enhancements]" log line.
set(BANJO_FLAVOR_FILE "${CMAKE_CURRENT_SOURCE_DIR}/generated/codegen_flavor.txt")
set(BANJO_BUILD_FLAVOR "classic codegen")
if(EXISTS "${BANJO_FLAVOR_FILE}")
    file(READ "${BANJO_FLAVOR_FILE}" BANJO_BUILD_FLAVOR)
    string(STRIP "${BANJO_BUILD_FLAVOR}" BANJO_BUILD_FLAVOR)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BANJO_FLAVOR_FILE}")
endif()
set_source_files_properties(src/cpu/banjo_enhancements.cpp PROPERTIES
    COMPILE_DEFINITIONS "BANJO_BUILD_FLAVOR=\"${BANJO_BUILD_FLAVOR}\"")
# The native game-function replacements reproduce the generated code's host flush mode at exit; with the codegen option
# fp_moves_modeless (renut_config.toml) a floating-point move no longer switches it (src/cpu/banjo_reverb_native.cpp).
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/renut_config.toml" BANJO_FP_MOVES_MODELESS_LINE REGEX "^fp_moves_modeless *= *true")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/renut_config.toml")
if(BANJO_FP_MOVES_MODELESS_LINE)
    set_source_files_properties(src/cpu/banjo_reverb_native.cpp PROPERTIES COMPILE_DEFINITIONS "BANJO_FP_MOVES_MODELESS=1")
endif()



# katamari-nx (2026-10-30): banjo-nx's app without the files written for N&B's addresses (its cheats and mid-asm
# hooks, title update and DLC, the D3D hook layer of banjo-nx's PM4 renderer, its XAudio and hand-written natives, the
# shader harvest): src/katamari_keys.cpp defines the keys of those files that the kept ones still read.
# renut-ultimate (2026-11-20, port 193): the game's name in the build stamp (src/build_stamp.cpp) and the NRO's title. A
# port sets its own here.
set(RENUT_GAME_NAME "Need for Speed Most Wanted")
# nfsmw-nx (2026-12-19): this port's version (the NRO's and the new version's notice, src/nfsmw/nfsmw_actualizacion.cpp).
set(NFSMW_VERSION "2.0.4")

# pokersmash-nx (2026-11-25): the number of bulk-copy shards, set here only. tools/localize_native.py reads this line
# (one app/generated/hot/banjo_hot_bulk_<k>.inc per shard) and each shard k is compiled by src/cpu/banjo_hot_shard_<k>.cpp
# (two lines: shard 0's, with its number). 12 here; Poker Smash's 7,110 copies took 60 (12 shards of 22 MB of C++ each,
# one compile holding about 8 GB; 4.4 MB each at 60). A port that raises it adds the new shard files.
set(BANJO_HOT_SHARD_COUNT 12)
math(EXPR _banjo_hot_last_shard "${BANJO_HOT_SHARD_COUNT} - 1")
set(BANJO_HOT_SHARD_FILES)
foreach(_shard RANGE 0 ${_banjo_hot_last_shard})
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/cpu/banjo_hot_shard_${_shard}.cpp")
        message(FATAL_ERROR "BANJO_HOT_SHARD_COUNT is ${BANJO_HOT_SHARD_COUNT}, but src/cpu/banjo_hot_shard_${_shard}.cpp "
                            "is missing: add it (src/cpu/banjo_hot_shard_0.cpp with its number)")
    endif()
    list(APPEND BANJO_HOT_SHARD_FILES src/cpu/banjo_hot_shard_${_shard}.cpp)
endforeach()
# renut-ultimate (2026-12-16, the codegen predictor's flag sweep, 's OK for flags on the hot units that keep results
# exact): options after the build's own for the hot units alone (banjo_hot_guest.cpp and its shards), e.g. -O2. The predictor
# put -O2 at main -1.4 %, draw -1.7 % against -O3 (in copies of tens of thousands of instructions -O3's extra loop work costs
# instructions and registers). Empty (the default): as before.
set(RENUT_HOT_OPT "" CACHE STRING "Extra options for the hot units after the build's own (e.g. -O2); empty: none")
# The hand-written natives keep -O3 whatever RENUT_HOT_OPT says (a #pragma GCC optimize region around their header): on the console
# -O2 made Beautiful Katamari's n_82277E70::Registers 40 % dearer (9.4 -> 13.3 % of the main thread), while the generated copies
# got a little cheaper. OFF: the natives take the units' options.
option(RENUT_HOT_NATIVES_O3 "The hand-written natives at -O3 whatever the hot units' options" OFF)
if(RENUT_HOT_NATIVES_O3)
    add_compile_definitions(RENUT_HOT_NATIVES_O3)
endif()
# Port 800: app/src/cpu/hot/banjo_hot_opt.inc, a game's own roots at other options (an optimize attribute a root, GCC only; Beautiful
# Katamari's: its job threads' 267 roots at -O2 -fno-tree-pre, on the console all threads -2.5 % of CPU). OFF: no list.
option(RENUT_HOT_OPT_ROOTS "The hot roots of app/src/cpu/hot/banjo_hot_opt.inc at the options it gives them" ON)
if(NOT RENUT_HOT_OPT_ROOTS)
    add_compile_definitions(RENUT_HOT_OPT_ROOTS_OFF)
endif()
if(NOT RENUT_HOT_OPT STREQUAL "")
    separate_arguments(_renut_hot_opt UNIX_COMMAND "${RENUT_HOT_OPT}")
    set_source_files_properties(src/cpu/banjo_hot_guest.cpp ${BANJO_HOT_SHARD_FILES} PROPERTIES COMPILE_OPTIONS "${_renut_hot_opt}")
    message(STATUS "hot units: ${RENUT_HOT_OPT}")
endif()

set(RENUT_SOURCES
    src/main.cpp
    src/build_stamp.cpp  # port 193: the build stamp, the first line of every log (cmake/build_stamp.cmake)
    src/renut_branch_thunks.cpp  # port 688: the `b target` thunks tools/branch_thunks.py lists (nothing without its .inc)
    src/katamari_keys.cpp
    src/nfsmw_prueba.cpp  # nfsmw-nx (2026-12-02): the 287's race test helper (the game's AI drives; game states logged)
    src/game_menu.cpp  # blur-nx (2026-11-18): the game menu (A+B+X+Y+L+R on the Switch, F8 on the PC)
    src/gamer_picture.cpp  # pokersmash-nx (2026-11-25): the gamer picture from a Switch user's icon (keys off here)
    src/shader_prep_screen.cpp  # S4ep2-XBLA-nx: the "Preparing shaders" screen (s4ep2_prepare_shaders_list)
    src/blur_small_alloc.cpp  # blur-nx (2026-11-17, #220; port 151): small C++ allocations per thread (Switch; 32 MB)
    # katamari-nx (2026-10-31): DLC packages in the "dlc" folder next to the NRO installed at start (reNut upstream's).
    src/renut_engine/dlc_install.cpp
    src/renut_engine/guest_fibers.cpp  # port 526 (lp3-nx): the XDK's SwitchToFiber as host fibers (guest_fibers_host, off)
	src/renut_engine/FPS.cpp
    # CPU/GPU profiler ported from UnleashedRecomp-NX (see src/profiler/profiler.h).
    src/profiler/profiler.cpp
    # Native renderer (from masseffect-nx, itself derived from nfsmw-nx): reads the game's PM4 ring and draws with
    # Vulkan instead of the emulated Xenos GPU. On with masseffect_renderer_native = true. docs/native-renderer-plan.md.
    src/me/me_native_system.cpp
    src/me/me_ring_wait.cpp
    src/me/masseffect/masseffect_native_draws.cpp
    src/me/masseffect/masseffect_deferred_recording.cpp
    src/me/masseffect/masseffect_native_targets.cpp
    src/me/masseffect/masseffect_native_shaders.cpp
    src/me/masseffect/masseffect_native_textures_pool.cpp
    src/me/masseffect/masseffect_shader_library.cpp
    src/me/masseffect/me_masseffect_glue.cpp
    # katamari-nx: banjo-nx's PM4 renderer is compiled (the enhancement table reads its keys) but its D3D hook layer
    # (src/me/banjo_me_hooks.cpp, N&B's addresses) is not: masseffect_renderer_native stays false.
    src/me/banjo_renderdoc.cpp
    # On/off switches and the startup summary of every performance enhancement (src/cpu/banjo_enhancements.h).
    src/cpu/banjo_enhancements.cpp
    src/cpu/reset_guard.cpp
    src/cpu/cast_sites.cpp
    # sa2-nx's CPU rounds: the PC side of the post-codegen self-checks and the censuses (empty on the Switch), and
    # the start-up check of every instruction form that only one processor has.
    src/cpu/banjo_codegen_checks.cpp
    src/cpu/banjo_forms_selfcheck.cpp
    # blur-nx (2026-11-11, port 90): timings of a few processor forms at boot (blur_microbench, off).
    src/cpu/blur_microbench.cpp
    # katamari-nx: the native copies of hot game functions (banjo_hot_guest.cpp and its shards), from this game's PC
    # profile (docs/katamari-notes.md, "Hot functions"): src/cpu/hot/localized.txt and hand.txt.
    src/cpu/banjo_hot_guest.cpp
    ${BANJO_HOT_SHARD_FILES}  # BANJO_HOT_SHARD_COUNT, above
    src/profiler/banjo_pc_profiler.cpp
    # PNG captures of the presented game image (nfsmw_captura_cada_s), from nfsmw-nx: for testing.
    src/native/nfsmw_nativo_captura.cpp
)

# Keyboard + mouse needs a desktop window; the Switch gets no-op hooks instead.
if(REXGLUE_PLATFORM_SWITCH)
    list(APPEND RENUT_SOURCES
        src/renut_engine/mnk_controls_switch.cpp
        # Unleashed's sampling CPU profiler and stall watchdog (libnx only).
        src/profiler/cpu_profiler_switch.cpp
        src/profiler/stall_watch_switch.cpp
        # PGO profile collection (BANJO_PGO=generate; empty otherwise). From sa2-nx.
        src/banjo_pgo.cpp)
else()
    list(APPEND RENUT_SOURCES src/renut_engine/mnk_controls.cpp
        # Switch profiler counters the native renderer calls (no-ops on PC).
        src/me/me_pc_stubs.cpp
        # Sampling CPU profiler for PC tests, from nfsmw-nx (nfsmw_perfil_pc_desde_s; logs/perfil_pc.csv).
        src/profiler/nfsmw_perfil_pc.cpp)
endif()

# nfsmw-nx (2026-12-02, rebase, decision B): the Switch build with the 287's app and render stack (cmake/nfsmw_287_app.cmake);
# the base's game layer and renderer are left out. OFF: the base's app as it is (the PC census machine).
option(NFSMW_APP_287 "Switch: the 287's app (src/nfsmw) and render stack (nfsmw_render) in place of the base's" OFF)
# nfsmw-nx (2026-12-09, docs/motor-base-plan.md): NFSMW's app (src/nfsmw: the menu, the audio, the music, the movies)
# on the BASE's renderer (src/renut_engine), with NFSMW's D3D layer (src/nfsmw_motor) in place of Deko3D-NFSMW.
option(NFSMW_MOTOR_BASE "Switch: NFSMW's app on the base's renderer (src/renut_engine), not Deko3D-NFSMW" OFF)
if(NFSMW_MOTOR_BASE)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/nfsmw_287_app.cmake")
    set(BANJO_RENUT_RENDERER ON CACHE BOOL "Build Renut's native renderer in (banjo_renderer = renut)" FORCE)
elseif(NFSMW_APP_287)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/nfsmw_287_app.cmake")
    set(BANJO_RENUT_RENDERER OFF CACHE BOOL "Build Renut's native renderer in (banjo_renderer = renut)" FORCE)
else()
    # nfsmw-nx (2026-12-05): the voices' decoder check (nfsmw_audio_volcado_voces) on the PC census machine too; the
    # 287's app has it in its own list.
    list(APPEND RENUT_SOURCES src/nfsmw/nfsmw_voces_opus.cpp)
endif()

if(WIN32)
list(APPEND RENUT_SOURCES icon/app.rc)
    add_executable(renut WIN32 ${RENUT_SOURCES})
else()
    add_executable(renut ${RENUT_SOURCES})
endif()

# Port 193 (TFU-nx's): the build stamp header, rewritten on every build when its text changes (a custom target with no
# output runs every time; the script leaves the header alone when the commit is the same).
if(REXGLUE_PLATFORM_SWITCH)
    set(RENUT_BUILD_KIND "switch")
else()
    set(RENUT_BUILD_KIND "pc")
endif()
set(RENUT_BUILD_STAMP_DIR "${CMAKE_CURRENT_BINARY_DIR}/build_stamp")
# Port 936 (mua2-nx): the stamp names the last commit that changed code (docs and the NRO's icon and version left out), so a docs-only
# commit relinks nothing. OFF: the stamp is HEAD and any uncommitted edit, as before.
option(RENUT_BUILD_STAMP_CODE_ONLY "Build stamp = the last commit that changed code (docs, *.md, icons and nro_version.cmake left out)" ON)
if(RENUT_BUILD_STAMP_CODE_ONLY)
    set(RENUT_BUILD_STAMP_CODE_ONLY_VALUE 1)
else()
    set(RENUT_BUILD_STAMP_CODE_ONLY_VALUE 0)
endif()
add_custom_target(renut_build_stamp
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${RENUT_BUILD_STAMP_DIR}"
    COMMAND "${CMAKE_COMMAND}" "-DOUT=${RENUT_BUILD_STAMP_DIR}/build_stamp.h" "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}/.."
            "-DKIND=${RENUT_BUILD_KIND}" "-DNAME=${RENUT_GAME_NAME}" "-DCODE_ONLY=${RENUT_BUILD_STAMP_CODE_ONLY_VALUE}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_stamp.cmake"
    BYPRODUCTS "${RENUT_BUILD_STAMP_DIR}/build_stamp.h"
    VERBATIM)
add_dependencies(renut renut_build_stamp)
target_include_directories(renut PRIVATE "${RENUT_BUILD_STAMP_DIR}")
set_source_files_properties(src/build_stamp.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)

# GPU_PLUGINS stages the emulated-GPU backend (rexgpu-xenos.dll) next to the exe.
# It is only used when the gpu_plugin cvar is "xenos"; empty means no GPU at all
# (the game runs but the screen stays black).
rexglue_setup_target(renut GPU_PLUGINS xenos)

# ssasr-nx (2026-11-27): the generated code's pch includes src/title_midasm_hooks.h when a port has one
# (sdk/resources/templates/codegen/pch_h.inja: its title's mid-asm hook functions).
if(TARGET renut_recomp)
    target_include_directories(renut_recomp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
endif()
# banjo-nx (2026-10-17): Ryujinx starts NROs without argv[0]; the SDK then takes the NRO's usual place on the SD
# (sdk/src/core/filesystem_posix.cpp). A console's hbloader always passes the path, so nothing changes there.
if(REXGLUE_PLATFORM_SWITCH AND TARGET rexcore)
    target_compile_definitions(rexcore PRIVATE REX_SWITCH_FALLBACK_EXE="/switch/nfsmw-nx/nfsmw-nx.nro")
endif()

# banjo-nx (2026-10-16): Renut's Direct3D-level renderer as a second renderer, chosen at boot (banjo_renderer = "renut";
# cmake/banjo_renut_gpu.cmake, docs/renut-renderer-port.md). OFF builds banjo-nx's own renderer only.
option(BANJO_RENUT_RENDERER "Build Renut's native renderer in (banjo_renderer = renut)" ON)
if(BANJO_RENUT_RENDERER)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/banjo_renut_gpu.cmake")
else()
    enable_language(C)  # port 1057: the SDK's and the other libraries' C files; with the renderer in, plume's project() turns it on
    target_sources(renut PRIVATE src/renut_off_stubs.cpp)  # port 1057: what the rest calls in the renderer's files
endif()
if(NFSMW_MOTOR_BASE)
    nfsmw_motor_base_setup(renut)
elseif(NFSMW_APP_287)
    nfsmw_287_app_setup(renut)
endif()

# pgr4-nx (2026-12-11 (blacklight_reswitch's LSFG frame generation), "this will be another
# option in the user menu through button combination"): lsfg-deko3d (PalindromicBreadLoaf, GPL-3.0-or-later; its runtime
# subset, as blacklight_reswitch and celosia-nx carry it) and blacklight_reswitch's frame generator at Renut's present
# (src/renut_engine/gpu/backend/lsfg_present.cpp). The shader cache is made from the player's own Lossless.dll on their
# PC and lives only on their SD (<the port's folder>/lsfg/Cache, the web installer's): never in this tree.
if(BANJO_RENUT_RENDERER AND PLUME_DEKO3D)
    set(_lsfg_dir "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/lsfg-deko3d")
    add_library(lsfg_deko3d STATIC
        "${_lsfg_dir}/src/binding.cpp" "${_lsfg_dir}/src/cache_format.cpp" "${_lsfg_dir}/src/cache_load.cpp"
        "${_lsfg_dir}/src/cache_store.cpp" "${_lsfg_dir}/src/dksh.cpp" "${_lsfg_dir}/src/error.cpp"
        "${_lsfg_dir}/src/image_graph.cpp" "${_lsfg_dir}/src/layout.cpp" "${_lsfg_dir}/src/pe_resources.cpp"
        "${_lsfg_dir}/src/schedule.cpp" "${_lsfg_dir}/src/sha256.cpp" "${_lsfg_dir}/src/shader_set.cpp"
        "${_lsfg_dir}/src/spirv_module.cpp")
    target_include_directories(lsfg_deko3d PUBLIC "${_lsfg_dir}/include")
    target_compile_features(lsfg_deko3d PUBLIC cxx_std_20)
    target_link_libraries(banjo_renut_gpu PRIVATE lsfg_deko3d)
    target_sources(banjo_renut_gpu PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/renut_engine/gpu/backend/lsfg_present.cpp"
        # Port 1210 (fh1-nx): the light form's generated frame, drawn at the present (gpu.cmake builds its shader).
        "${CMAKE_CURRENT_SOURCE_DIR}/src/renut_engine/gpu/backend/lsfg_light_draw.cpp")
    target_compile_definitions(banjo_renut_gpu PRIVATE RENUT_LSFG=1)
    # Link only: the game executable compiles nothing of it, so its compile commands (and the recompiled code's hour
    # of objects) stay as they were.
    target_link_libraries(renut PRIVATE "$<LINK_ONLY:lsfg_deko3d>")

    # Port 1120 (nfsmw-nx, spacemarine-nx, evil_within-nx, dmc_devil-nx, mw3-nx, 2026-12-26; GPL-3.0-or-later): that cache
    # made on the console from the player's own Lossless.dll (backend/lsfg_console_cache.h), for a player without the web
    # installer's. SPIRV-Cross: thirdparty/spirv-cross/README-renut.md. OFF leaves all of it out of the NRO.
    option(BANJO_LSFG_PREPARE "Switch: LSFG's shader cache can be made on the console" ON)
    if(BANJO_LSFG_PREPARE)
        set(_spirv_cross_dir "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/spirv-cross")
        set(_lsfg_backend_dir "${CMAKE_CURRENT_SOURCE_DIR}/src/renut_engine/gpu/backend")
        add_library(lsfg_prepare STATIC
            "${_lsfg_backend_dir}/lsfg_dxbc.cpp" "${_lsfg_backend_dir}/lsfg_prepare.cpp"
            "${_lsfg_backend_dir}/lsfg_translate.cpp"
            "${_spirv_cross_dir}/spirv_cfg.cpp" "${_spirv_cross_dir}/spirv_cross.cpp"
            "${_spirv_cross_dir}/spirv_cross_parsed_ir.cpp" "${_spirv_cross_dir}/spirv_glsl.cpp"
            "${_spirv_cross_dir}/spirv_parser.cpp")
        target_include_directories(lsfg_prepare PRIVATE "${_spirv_cross_dir}")
        target_compile_features(lsfg_prepare PUBLIC cxx_std_20)
        target_link_libraries(lsfg_prepare PUBLIC lsfg_deko3d)
        target_sources(banjo_renut_gpu PRIVATE "${_lsfg_backend_dir}/lsfg_console_cache.cpp")
        target_compile_definitions(banjo_renut_gpu PRIVATE RENUT_LSFG_PREPARE=1)
        target_link_libraries(banjo_renut_gpu PRIVATE lsfg_prepare)
        target_link_libraries(renut PRIVATE "$<LINK_ONLY:lsfg_prepare>")
    endif()
endif()

# dmc_devil-nx (DMC-12; its docs/dmc_devil-notes.md: "app/CMakeLists.txt omitted renut_NTJobCode from -ffp-contract=off
# -fno-strict-aliasing -fno-math-errno, triggering strict-aliasing UB (700+ GCC 16 warnings) and FMA contraction in
# sub_880103E0 (MorphTargetBlending) and sub_88011240 (CPUSkinningJob)"): a game's other modules (a library per
# [[modules]] entry of the manifest, generated/dll_targets.cmake; the codegen's template lists them in the global
# property REXGLUE_DLL_MODULE_TARGETS, and a port may name more in RENUT_MODULE_TARGETS) are game code too, and get the
# rules renut_recomp gets below: -ffp-contract=off -fno-strict-aliasing, -fno-math-errno (BANJO_GENERATED_MATH_FLAGS),
# -fomit-frame-pointer (BANJO_SWITCH_OMIT_FRAME_POINTER) and the round definitions. Not -fno-trapping-math: the
# exceptions to it (tools/fp_env_files.py) list only the main tree's FPSCR writers, so a module keeps -ftrapping-math.
# OFF: only renut and renut_recomp, as before. A game without other modules (Katamari): nothing changes either way.
option(DMC_MODULE_TARGET_FLAGS "A game's other modules' targets get the generated-code flags too (dmc_devil-nx)" ON)
set(RENUT_MODULE_TARGETS "" CACHE STRING "Targets of a game's other modules beyond the codegen's list (; separated)")
set(_renut_module_targets)
if(DMC_MODULE_TARGET_FLAGS)
    get_property(_renut_module_targets GLOBAL PROPERTY REXGLUE_DLL_MODULE_TARGETS)
    list(APPEND _renut_module_targets ${RENUT_MODULE_TARGETS})
    if(_renut_module_targets)
        list(REMOVE_DUPLICATES _renut_module_targets)
        list(REMOVE_ITEM _renut_module_targets renut renut_recomp)
    endif()
    if(_renut_module_targets)
        message(STATUS "renut: the game's other modules get the generated-code flags: ${_renut_module_targets}")
    endif()
endif()

# The SDK compiles its own targets with these (sdk/CMakeLists.txt) but they did not reach the app's: without them GCC
# (Switch) fuses separate guest multiplies and adds into FMAs across statements (-ffp-contract=fast is its default),
# so the recompiled game's floating point drifted from the Xbox 360 and from the PC build (x86-64-v2 has no FMA), and
# type-punned guest register/memory accesses relied on strict aliasing. The native game-function replacements are
# checked against the recompiled code built this way.
foreach(_banjo_target renut renut_recomp ${_renut_module_targets})
    if(TARGET ${_banjo_target})
        target_compile_options(${_banjo_target} PRIVATE -ffp-contract=off -fno-strict-aliasing)
    endif()
endforeach()

# banjo-nx (masseffect-nx ships these, futari-nx measured them): the generated game code without errno bookkeeping in
# math functions (sqrt and friends become one instruction instead of a possible libm call) and without assuming a
# floating-point operation can trap. IEEE results are unchanged (no -ffinite-math-only: NaN and infinity checks stay);
# only errno and trap semantics, which the recompiled code never observes. Matters on the Switch (GCC's defaults are
# -fmath-errno -ftrapping-math); clang for the PC mostly assumes them already. -DBANJO_GENERATED_MATH_FLAGS=OFF to drop.
# 2026-10-12 (sa2-nx's audit): only -fno-math-errno. -fno-trapping-math lets GCC run a float operation earlier than the
# code does (out of a branch or a loop), and the recompiled code switches the host's flush mode in between (msr fpcr),
# which the compiler does not know a float operation depends on: an operation moved in front of a mode check would
# compute a denormal operand in the wrong mode. It bought sa2-nx at most 0.5 % of one file. Not exact, so off;
# -DBANJO_GENERATED_NO_TRAPPING_MATH=ON puts it back for a measurement.
option(BANJO_GENERATED_MATH_FLAGS "-fno-math-errno on the generated game code" ON)
option(BANJO_GENERATED_NO_TRAPPING_MATH "-fno-trapping-math on the generated game code (not exact, see the comment)" OFF)
if(BANJO_GENERATED_MATH_FLAGS AND TARGET renut_recomp AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(renut_recomp PRIVATE -fno-math-errno)
    foreach(_renut_module ${_renut_module_targets})  # dmc_devil-nx (DMC_MODULE_TARGET_FLAGS)
        if(TARGET ${_renut_module})
            target_compile_options(${_renut_module} PRIVATE -fno-math-errno)
        endif()
    endforeach()
    # banjo-nx (2026-11-19, the rebase; blur-nx's BLUR_NO_TRAPPING_MATH form, 2026-11-16, CG-26): only with
    # BLUR_FPCR_ONE_MODE (no flush-mode switches left in game code), and the files that write the guest FPSCR keep
    # -ftrapping-math (tools/fp_env_files.py's list, below the round definitions).
    if(BANJO_GENERATED_NO_TRAPPING_MATH AND BLUR_FPCR_ONE_MODE)
        target_compile_options(renut_recomp PRIVATE -fno-trapping-math)
    endif()
endif()
if(BANJO_GENERATED_NO_TRAPPING_MATH AND NOT BLUR_FPCR_ONE_MODE)
    message(WARNING "banjo: BANJO_GENERATED_NO_TRAPPING_MATH needs BLUR_FPCR_ONE_MODE (the flush-mode switches); left off")
endif()

# The localized native copies (src/cpu/banjo_hot_guest.cpp includes generated/hot) are game code compiled in the app:
# the same rules as renut_recomp for that one file (sa2-nx's findings). -fno-math-errno: GCC does not inline between
# two functions that compute with floats and differ in it, and the guard compares a copy with code built that way.
# -ffp-contract=off is already on the whole target (above). On the PC the same census definition as the game code, so
# the any-mode helper counts stay complete.
# 2026-10-22: the bulk shards are the same kind of code (BANJO_HOT_SOURCES: every file that compiles copies).
set(BANJO_HOT_SOURCES src/cpu/banjo_hot_guest.cpp
    ${BANJO_HOT_SHARD_FILES}
)
# S4ep2-XBLA-nx (github.com/FurryLilManChild/S4ep2-XBLA-nx, GPL-3.0, 0.5.0; its ce9ec65d "Make the hot-copy sources wait
# for the code generator on a fresh build"): these include generated/renut_pch.h and generated/hot, so on a fresh tree
# they wait for the code generator and the post-codegen steps appended to its command (its first PC build compiled them
# before it had run: "'renut_pch.h' file not found"). A build-order dependency only: the objects are the same. OFF: as
# before. The Switch cross build has no generator target.
option(S4EP2_HOT_SOURCES_WAIT_CODEGEN "The hot-copy sources wait for the code generator's stamp (a fresh tree's build order)" ON)
if(S4EP2_HOT_SOURCES_WAIT_CODEGEN AND TARGET renut_codegen)
    set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY OBJECT_DEPENDS
                 "${CMAKE_CURRENT_SOURCE_DIR}/generated/codegen.build.stamp")
endif()
if(BANJO_GENERATED_MATH_FLAGS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -fno-math-errno)
    # banjo-nx (2026-11-19; blur-nx's form): the copies as the game code (the guard compares them with it).
    if(BANJO_GENERATED_NO_TRAPPING_MATH AND BLUR_FPCR_ONE_MODE)
        set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -fno-trapping-math)
    endif()
endif()
if(NOT REXGLUE_PLATFORM_SWITCH)
    set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS REX_DIET_CENSUS_ON)
endif()
# sasrt-nx (2026-11-11, port 74; its machine-copy ideas 57, 47, 52 and 39): switches of the localized copies
# (tools/localize_native.py), each ON as in sasrt-nx; OFF compiles the copies as before port 74. The copies' code
# changes with them: retrain the PGO profile (docs/building.md; ninja does not track the .gcda files: build the use step
# clean). The generator's own switches are environment variables at post-codegen (SASRT_LOCALIZE_*, see the tool).
#   - SASRT_HOT_MERGED_STORES (idea 57): an stvlx / stvrx pair, or four stvewx of one vector, as one 16-byte store of
#     the same bytes in the copies' running form when the addresses are adjacent at run time. OFF: the original stores.
#   - SASRT_HOT_LR_ELIDE (idea 47): the 12 bulk shards (not banjo_hot_guest.cpp's hand-picked copies, not the generated
#     tree) compiled with tools/frame_traffic.py's opt-in REX_LR_MOVES_ELIDE: REX_LR_READ gives 0, the link register's
#     save and REX_LR_WRITE are nothing (with C++ returns the value is never used; frame_traffic.py marks only
#     functions where it is not data). The dead word at -8 of a copy's frame keeps its old content (sa2-nx: the link
#     register's half of the three elisions passed its frame-exact capture). The guard compares two forms that both
#     elide. The hand-written natives included by the shards that test REX_LR_MOVES_ELIDE (the XAudio filter's frame,
#     cpu/hot/banjo_hand_natives.h) elide there too. BANJO_GEN_LR_MOVES_ELIDE (below) is the same for all game code.
#   - SASRT_HOT_PREFETCH (idea 52): REX_PREFETCH_GUEST after a pointer-chasing loop's next-pointer load. OFF: nothing.
#   - SASRT_HOT_CARD_RUNS (idea 39): the 12 bulk shards mark the store cards per run of stores to a page (cpu/
#     banjo_hot_prelude.h; only for copies written with the runs). OFF: at every store, as the generated tree does.
option(SASRT_HOT_MERGED_STORES "Localized copies: merged unaligned vector stores (tools/localize_native.py)" ON)
# renut-ultimate (2026-11-11, port 84, 's call): OFF by default. vivapinata-nx's guard found 8 differences from it
# (the link register's save elided in one of a copy's forms and not the other: forms in different translation units,
# only one with the define). ON in a game that has checked its copies with it (a guard run, 0 differences).
option(SASRT_HOT_LR_ELIDE "The bulk copies (every shard): the link register's dead moves left out (REX_LR_MOVES_ELIDE)" OFF)
option(SASRT_HOT_PREFETCH "Localized copies: a prefetch after a loop's next-pointer load (REX_PREFETCH_GUEST)" ON)
option(SASRT_HOT_CARD_RUNS "The bulk copies (every shard): store cards marked per run of stores to a page" ON)
# Port 914 (evil_within-nx dbd9f88a): the renderer's fast-pipeline table (a draw's pipeline found again by its hot key
# from one frame to the next; renut_engine/gpu/render/draw.cpp kFastPipelines, in the banjo_renut_gpu target). 4096 = the
# base's size (an entry is about 320 bytes: 4096 -> 1.3 MB of the heap, 16384 -> 5 MB). A scene with more than 4096
# different pipelines a frame evicts them (the evil_within-nx peer uses 16384). A power of two, 512..65536; anything
# else is refused (the default stays).
set(RENUT_FAST_PIPELINES "4096" CACHE STRING "Renderer: entries of the fast-pipeline table (a power of two, 512..65536)")
set(_fp_ok OFF)
if(RENUT_FAST_PIPELINES MATCHES "^[0-9]+$" AND RENUT_FAST_PIPELINES GREATER_EQUAL 512 AND RENUT_FAST_PIPELINES LESS_EQUAL 65536)
    math(EXPR _fp_bits "${RENUT_FAST_PIPELINES} & (${RENUT_FAST_PIPELINES} - 1)")
    if(_fp_bits EQUAL 0)
        set(_fp_ok ON)
    endif()
endif()
if(_fp_ok)
    if(NOT RENUT_FAST_PIPELINES EQUAL 4096 AND TARGET banjo_renut_gpu)
        target_compile_definitions(banjo_renut_gpu PRIVATE RENUT_FAST_PIPELINES=${RENUT_FAST_PIPELINES})
    endif()
else()
    message(WARNING "RENUT_FAST_PIPELINES=${RENUT_FAST_PIPELINES} is not a power of two from 512 to 65536: 4096 is used")
endif()
if(NOT SASRT_HOT_MERGED_STORES)
    target_compile_definitions(renut PRIVATE SASRT_HOT_MERGED_STORES_OFF)
endif()
if(NOT SASRT_HOT_PREFETCH)
    target_compile_definitions(renut PRIVATE SASRT_HOT_PREFETCH_OFF)
endif()
if(SASRT_HOT_LR_ELIDE)
    foreach(_shard RANGE 0 ${_banjo_hot_last_shard})
        set_property(SOURCE src/cpu/banjo_hot_shard_${_shard}.cpp APPEND PROPERTY COMPILE_DEFINITIONS REX_LR_MOVES_ELIDE)
    endforeach()
endif()
if(SASRT_HOT_CARD_RUNS)
    foreach(_shard RANGE 0 ${_banjo_hot_last_shard})
        set_property(SOURCE src/cpu/banjo_hot_shard_${_shard}.cpp APPEND PROPERTY COMPILE_DEFINITIONS SASRT_HOT_CARD_RUNS)
    endforeach()
endif()
# renut-ultimate (2026-12-09, game-code idea 4): the hand-picked copies (cpu/banjo_hot_guest.cpp, hot/localized.txt)
# mark their store cards per run too, as the bulk shards do (cpu/banjo_hot_card_runs.h). They were written with the
# runs (REX_CARD_RUN_DECL, a flush before calls, fences and returns) but marked at every store. OFF: as before.
option(RENUT_HAND_CARD_RUNS "The hand-picked copies: store cards marked per run of stores to a page" ON)
if(SASRT_HOT_CARD_RUNS AND RENUT_HAND_CARD_RUNS)
    set_property(SOURCE src/cpu/banjo_hot_guest.cpp APPEND PROPERTY COMPILE_DEFINITIONS RENUT_HAND_CARD_RUNS)
endif()
# renut-ultimate (2026-12-09, game-code ideas 20 and 60; cpu/banjo_hot_guest.h): in place, a copy's root function always
# inline into the generated function's symbol (no stub branch to an IPA-SRA clone), and every copy in .text.hot (the
# copies together, not among the cold generated code). OFF: as before.
option(RENUT_HOT_ROOT_INLINE "In-place copies: the root inline into the generated symbol (no stub branch)" ON)
if(NOT RENUT_HOT_ROOT_INLINE)
    target_compile_definitions(renut PRIVATE RENUT_HOT_ROOT_STUB)
endif()
option(RENUT_HOT_COPIES_TEXT_HOT "In-place copies: placed together in .text.hot" ON)
if(NOT RENUT_HOT_COPIES_TEXT_HOT)
    target_compile_definitions(renut PRIVATE RENUT_HOT_COPIES_PLAIN_SECTION)
endif()
# Port 438 (2026-11-30; Theft4-NX's merged unaligned vector loads, its U31 c2a5bf5 and U32 3a08f6a): an lvlx / lvrx /
# vor triple of the copies' running form as one 16-byte load when its two addresses are 16 apart at run time, both
# halves rebuilt exactly (tools/localize_native.py, merge_vector_loads). Decided when the copies are written: the
# generator reads this line (app/generated is shared by every build folder, so like BANJO_HOT_SHARD_COUNT it is a set
# here, not a folder's cached option), and THEFT4_LOCALIZE_MERGED_LOADS=1 or 0 in post-codegen's environment overrides
# it. OFF writes the copies exactly as before, so nothing compiles again and nothing here adds a definition. ON since
# the base's own check on Katamari (2026-11-30: 339 triples in 82 copies; a PC run with RENUT_HOT_MERGED_LOADS_VERIFY
# and the key, 29,360,128 merged loads compared with the two loads they replace, 0 differ; exact, so on by default by
# the user's rule). ON changes the copies' code, so retrain the PGO profile as for the switches above. With copies
# written with them, THEFT4_HOT_MERGED_LOADS_OFF (compile time) compiles the original statements instead.
set(THEFT4_HOT_MERGED_LOADS ON)
# Its test: every merged load also makes the original two loads and compares (the key banjo_hot_merged_loads_verify in
# the run). Only on the files that compile copies (BANJO_HOT_SOURCES), so switching it compiles those again and nothing
# else; OFF (the default and every release): no check and no call in a merged load.
option(RENUT_HOT_MERGED_LOADS_VERIFY "Localized copies: a check of every merged vector load (banjo_hot_merged_loads_verify)" OFF)
if(RENUT_HOT_MERGED_LOADS_VERIFY)
    set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS RENUT_HOT_MERGED_LOADS_VERIFY)
endif()
message(STATUS "renut: merged vector loads ${THEFT4_HOT_MERGED_LOADS} (THEFT4_HOT_MERGED_LOADS, read by "
               "tools/localize_native.py when it writes the copies), their check ${RENUT_HOT_MERGED_LOADS_VERIFY}")
# sasrt-nx (2026-11-10, port 78; its idea 27): the guard's two logged forms of every localized copy (the copy's
# logged form and the original statements' o_* form: about two thirds of the copies' code; sasrt-nx's NRO +9.3 MB,
# +12 %) are made only with SASRT_HOT_GUARD_FORMS. Without them (BANJO_HOT_GUARD_FORMS=0, cpu/banjo_hot_guest.h) every hook calls its
# copy's running form directly, whatever banjo_cpu_verify and banjo_hot_guard_* say, and the log says once that the
# build has no guard forms. sasrt-nx's default is ON, OFF in its -Final build; here it is per platform:
#   - Switch OFF: the everyday build (app/out/switch), the release and PGO folders run no guard (the compiled-in
#     settings set banjo_hot_guard_calls = banjo_hot_guard_period = 0). An instrumented PGO folder gets the same default
#     as its use folder, so the profile is taken on the same code. A Switch NRO for a guard or verify run (Ryujinx or the
#     console with a guard toml): tools/build_switch_guard.bat (app/out/switch-guard).
#   - PC ON: tools/run_pc_verify.ps1 and the guard keys' own defaults (64 / 4096) need the forms.
# An existing folder keeps its cached value (cmake -DSASRT_HOT_GUARD_FORMS=ON|OFF <folder>; build_switch.bat's
# GUARD_FORMS). The running forms' code is the same either way. The definition goes on the files that compile copies
# (BANJO_HOT_SOURCES; sasrt-nx puts it on its whole target), so a change compiles only those again.
if(REXGLUE_PLATFORM_SWITCH)
    set(_sasrt_hot_guard_forms_default OFF)
else()
    set(_sasrt_hot_guard_forms_default ON)
endif()
option(SASRT_HOT_GUARD_FORMS "Localized copies: the guard's logged forms (banjo_cpu_verify, banjo_hot_guard_*); default ON on the PC, OFF on the Switch" ${_sasrt_hot_guard_forms_default})
if(NOT SASRT_HOT_GUARD_FORMS)
    set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS BANJO_HOT_GUARD_FORMS=0)
endif()
#   - RENUT_TRUSTED_CALLS (batch 10, ideas 3603x / 3604x; NOT EXACT, OFF): the copies' virtual calls whose one target is known are made without
#     looking at the object's class table (tools/trusted_calls.py says how sure each site is). 1: a class's function on its own object, the
#     image's class tables agree; 2: any object, the image agrees; 3: the promotions' census alone. A call that is wrong all the same runs
#     another class's function on the object: a crash or a strange object, at a place the census has not met. Only for a game whose whole
#     play-through gave no "DIFFERENCE: trusted call" line in a build with RENUT_TRUSTED_CALLS_VERIFY=ON (the look is made, the call goes
#     right, the site is named). A build with the guard forms always verifies.
set(RENUT_TRUSTED_CALLS OFF CACHE STRING "NOT EXACT: virtual calls without the look: OFF, 1 (own object), 2 (the image agrees), 3 (the census alone)")
set_property(CACHE RENUT_TRUSTED_CALLS PROPERTY STRINGS OFF 1 2 3)
option(RENUT_TRUSTED_CALLS_VERIFY "Test builds: RENUT_TRUSTED_CALLS with the look, a wrong one named in the log" OFF)
if(RENUT_TRUSTED_CALLS)
    if(NOT RENUT_TRUSTED_CALLS MATCHES "^[123]$")
        message(FATAL_ERROR "RENUT_TRUSTED_CALLS is ${RENUT_TRUSTED_CALLS}: OFF, 1, 2 or 3")
    endif()
    set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS RENUT_TRUSTED_CALLS=${RENUT_TRUSTED_CALLS})
    if(RENUT_TRUSTED_CALLS_VERIFY OR SASRT_HOT_GUARD_FORMS)
        set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS RENUT_TRUSTED_CALLS_VERIFY)
    endif()
    message(STATUS "renut: trusted virtual calls up to level ${RENUT_TRUSTED_CALLS} (RENUT_TRUSTED_CALLS, NOT EXACT)")
endif()
#   - RENUT_INTERLOCKED (game-code idea 207): the interlocked loops (lwarx; addi; stwcx.; bne-) as one pair of exclusives on
#     the Switch (tools/interlocked.py, rex/ppc/interlocked.h). Never with the guard forms, whose bodies log each access.
option(RENUT_INTERLOCKED "The interlocked loops as one pair of exclusives on the Switch (exact)" ON)
if(NOT RENUT_INTERLOCKED OR SASRT_HOT_GUARD_FORMS)
    add_compile_definitions(REX_INTERLOCKED_OFF)
endif()
message(STATUS "renut: localized copies' guard forms ${SASRT_HOT_GUARD_FORMS} (SASRT_HOT_GUARD_FORMS)")
# sasrt-nx (2026-11-11, port 81; machine copies in place): sasrt-nx's docs/handoff/inplace_copies.md.
# With SASRT_HOT_IN_PLACE every localized copy's hook is a bare redirect (BANJO_HOT_IN_PLACE=1, cpu/banjo_hot_guest.h):
# the generated function's symbol is the copy's Native, which loses its [[gnu::noinline]] (BANJO_HOT_NATIVE_SPEC,
# written by tools/localize_native.py), so the compiler and LTO may inline a copy into its callers, and the generated
# original loses its last reference (--gc-sections and LTO drop it). No state byte, no guard (it implies no guard
# forms), no run-time key, no in-run A/B 70: a copy its list marks `off` keeps the original, every other one runs, and
# the start-up log names each key set against that (banjo_hot_guest.cpp, InPlaceNotes). The hand-written natives keep
# their keys. sasrt-nx's console race, each form with its own PGO + LTO: game thread -4.1 %, process CPU -2.0 %, NRO
# -4.1 MB. The lists and the copies' code are the same in both forms, so a hooked guard build (tools/
# build_switch_guard.bat, the PC's verify build) checks the in-place code.
# Default (the user: every optimisation on): ON on the Switch wherever the guard forms are OFF (the everyday, release
# and PGO folders), OFF otherwise (the PC verify build, app/out/switch-guard: a guard needs its hooks). An existing
# folder takes the default at its next configure and keeps it (cmake -DSASRT_HOT_IN_PLACE=ON|OFF <folder>;
# build_switch.bat's IN_PLACE). The two forms compile to different code: each has its own PGO profile
# (BANJO_PGO_DIR, BANJO_PGO_DIR_IN_PLACE below). sasrt-nx's list option `inplace_only` (small copies compiled in place
# only) is not taken: sasrt-nx looked at it and dropped it.
if(REXGLUE_PLATFORM_SWITCH AND NOT SASRT_HOT_GUARD_FORMS)
    set(_sasrt_hot_in_place_default ON)
else()
    set(_sasrt_hot_in_place_default OFF)
endif()
# ssasr-nx (2026-11-26, the non-exact batch and batch 4; renut-ultimate: every one OFF): its non-exact switches
# and census builds (docs/off-by-default.md section 13; each needs its census on the port's own race first).
option(SSASR_RELAXED_FLOATS "Float results may differ in their last bits (the picture can change; OFF by default)" OFF)
option(SSASR_NON_EXACT "Non-exact changes that leave float results alone in practice (OFF by default)" OFF)
if(SSASR_RELAXED_FLOATS)
    add_compile_definitions(REX_SSASR_SINGLE_LOOSE REX_VMX_ESTIMATE_ONE_STEP)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        if(TARGET renut_recomp)
            target_compile_options(renut_recomp PRIVATE -ffp-contract=fast -freciprocal-math)
        endif()
        set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_OPTIONS
                     -ffp-contract=fast -freciprocal-math)
    endif()
    message(STATUS "ssasr: SSASR_RELAXED_FLOATS ON (float results may differ in their last bits)")
endif()
# ssasr-nx (2026-11-26, batch 4): two census switches for verify builds, OFF.
#   - SSASR_STALE_CENSUS: the frame elisions' stores write a poison word and every guest load counts the reads of it
#     (tools/ssasr_stale_census.py; "[census] ssasr stale frame words"). A PC census build (REX_DIET_CENSUS_ON).
#   - SSASR_GUARD_RELAXED_FLAGS: SSASR_RELAXED_FLOATS's compiler flags on the copies only, so the guard (the copies
#     against the exact generated originals) shows every difference the flags make. A guard build (PC, or the Switch's
#     guard build for the fused multiply-adds: x86-64-v2 has none).
option(SSASR_STALE_CENSUS "Census build: the frame elisions write a poison word, loads count reads of it" OFF)
option(SSASR_GUARD_RELAXED_FLAGS "Guard build: the relaxed float flags on the copies only" OFF)
# batch 4 row 11: the copies' redundancy census (cpu/banjo_hot_common.h MemoSite; "[census] ssasr memo"). PC only.
option(SSASR_MEMO_CENSUS "Census build: count the copies' calls whose arguments repeat" OFF)
if(SSASR_MEMO_CENSUS)
    set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS REX_SSASR_MEMO_CENSUS)
    message(STATUS "ssasr: SSASR_MEMO_CENSUS ON (a census build)")
endif()
if(SSASR_STALE_CENSUS)
    if(TARGET renut_recomp)
        target_compile_definitions(renut_recomp PRIVATE REX_SSASR_STALE_CENSUS)
    endif()
    set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS REX_SSASR_STALE_CENSUS)
    message(STATUS "ssasr: SSASR_STALE_CENSUS ON (a census build)")
endif()
# renut-ultimate (2026-12-13, game-code batch 3): the cache-miss census (src/cpu/miss_census.h): every guest access of the
# generated code through a model of the Switch's caches, counted per source line (logs/miss_census.txt). PC only; run it
# with the copies off.
option(RENUT_MISS_CENSUS "Census build (PC): model the Switch's data caches under every guest access" OFF)
if(RENUT_MISS_CENSUS)
    if(TARGET renut_recomp)
        target_compile_definitions(renut_recomp PRIVATE RENUT_MISS_CENSUS)
    endif()
    target_sources(renut PRIVATE src/cpu/miss_census.cpp)
    set(RENUT_MISS_L2_WAYS 6 CACHE STRING "Census build: how many of the L2's 16 ways the game's data has to itself")
    set_source_files_properties(src/cpu/miss_census.cpp PROPERTIES COMPILE_DEFINITIONS
        "RENUT_MISS_CENSUS;RENUT_MISS_L2_WAYS=${RENUT_MISS_L2_WAYS}")
    message(STATUS "renut: RENUT_MISS_CENSUS ON (a census build)")
endif()
if(SSASR_GUARD_RELAXED_FLAGS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_OPTIONS
                 -ffp-contract=fast -freciprocal-math)
    message(STATUS "ssasr: SSASR_GUARD_RELAXED_FLAGS ON (the relaxed flags on the copies only)")
endif()
if(SSASR_NON_EXACT)
    # REX_SSASR_NAN_SIGN_FREE: a NaN may take either sign (the inverse array's native stores without its NaN test, and
    # the generated original no longer runs for those arrays).
    # REX_SSASR_FWD_LOOSE: in the copies, a stack word's load back takes the stored value across stores that do not go
    # through r1 (tools/ssasr_copy_rewrites.py; the guard compares).
    # (REX_SSASR_PURE_FLUSH, a denormal single through a float copy pair read as zero, is NOT in the set: the PC census
    # of 2026-11-26 counted 5,651 in the first minutes, and those pairs move any 4 bytes, integers included: a small
    # integer is a denormal single, which the flush would turn into 0.)
    # REX_SSASR_LOOSE_BARRIERS (batch 4, row 24): no loop barrier in loops that write guest memory
    # (tools/ssasr_loose_barriers.py; tools/find_self_loops.py checks the ELF for polls turned into spins).
    add_compile_definitions(REX_SSASR_NAN_SIGN_FREE REX_SSASR_FWD_LOOSE REX_SSASR_LOOSE_BARRIERS)
    message(STATUS "ssasr: SSASR_NON_EXACT ON")
endif()
# ssasr-nx (2026-11-26, batch 4 #41): no in-run A/B in this build
# (renut_engine/gpu/ssasr_no_ab.h): the A/B word a constant 0, so every test of it folds away. Exact (the same as a run
# with banjo_renut_ab off); banjo_renut_ab does nothing in such a build. OFF by default (the A/B stays a tool).
option(SSASR_NO_AB "No in-run A/B: its tests compiled out (a performance build)" OFF)
if(SSASR_NO_AB)
    add_compile_definitions(SSASR_NO_AB)
    message(STATUS "ssasr: SSASR_NO_AB ON (no in-run A/B)")
endif()

option(SASRT_HOT_IN_PLACE "Localized copies in place of the generated functions (no hooks, no guard, no per-copy keys); default ON on the Switch without guard forms" ${_sasrt_hot_in_place_default})
if(SASRT_HOT_IN_PLACE)
    set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS BANJO_HOT_IN_PLACE=1)
    if(SASRT_HOT_GUARD_FORMS)
        set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_DEFINITIONS BANJO_HOT_GUARD_FORMS=0)
        message(WARNING "renut: SASRT_HOT_IN_PLACE ON has no hooks and so no guard: SASRT_HOT_GUARD_FORMS ON is not "
                        "used (a guard or verify build: -DSASRT_HOT_IN_PLACE=OFF, tools/build_switch_guard.bat)")
    endif()
endif()
message(STATUS "renut: localized copies in place ${SASRT_HOT_IN_PLACE} (SASRT_HOT_IN_PLACE)")
if(REXGLUE_PLATFORM_SWITCH AND RENUT_FIXED_CTX AND NOT SASRT_HOT_IN_PLACE)  # the guard runs a copy on other registers
    message(FATAL_ERROR "renut: copies behind hooks (SASRT_HOT_IN_PLACE OFF) need -DRENUT_FIXED_CTX=OFF (game-code idea 267)")
endif()

# sa2-nx's CPU rounds of 2026-10-12 (docs/enhancements.md, "sa2-nx's CPU rounds"): one switch back per post-codegen
# step (tools/post_codegen.py). OFF compiles the statements as they were before the step, on every platform, so a PC
# build can take one step out to find which of them a difference comes from.
option(BANJO_GEN_RO_CONSTANTS "Loads from the image's read-only data as constants" ON)
option(BANJO_GEN_FLOAT_LOADS "Single-precision loads straight into a float register" ON)
# The three stack-frame elisions of tools/frame_traffic.py are OFF: they change what stale data the guest's stack
# frames hold; sa2-nx found a game that reads a frame word it never wrote (characters tinted). NOT exact.
option(BANJO_GEN_LR_MOVES_ELIDE "No moves of the guest link register in prologues and epilogues (NOT exact)" OFF)
option(BANJO_GEN_NV_SAVES_ELIDE "No prologue saves of non-volatile registers that are locals (NOT exact)" OFF)
option(BANJO_GEN_BACK_CHAIN_ELIDE "No back-chain stores of the stack frames (NOT exact for a guest stack walk)" OFF)
option(BANJO_GEN_LEAF_LOCALS "ctx registers of leaf functions with loops as locals" ON)
option(BANJO_GEN_LOOP_LOCALS "ctx registers of call-free loops as locals for the length of the loop" ON)
option(BANJO_GEN_COLD_TRAPS "The trap helper out of line and cold" ON)
option(BANJO_GEN_PROMOTED_CALLS "Guarded direct calls at the promoted indirect call sites" ON)
# From sasrt-nx's codegen round of 2026-10-14 (tools/*.py named below; each tested in sdk/tests).
option(BANJO_GEN_VPERM1 "A vperm of one vector as a one-register lookup (tools/vperm_one_source.py)" ON)
option(BANJO_GEN_FP_SIGN_OPS "fneg / fabs / fnabs as float operations (tools/fp_sign_ops.py)" ON)
option(BANJO_GEN_LEAF_DEAD "Leaf write-backs no caller can read are skipped (tools/leaf_dead_stores.py)" ON)
# The PC test of BANJO_GEN_LEAF_DEAD: a skipped register gets a poison value instead (0xDEADBEEF..., a signalling NaN),
# so a reader the analysis missed breaks the game visibly. Never for a build that ships.
option(BANJO_GEN_LEAF_DEAD_POISON "PC test: poison the skipped leaf write-backs" OFF)
option(BANJO_GEN_DEAD_DEFS "Guest register writes no instruction can read are left out (tools/dead_ctx_defs.py)" ON)
# The PC test of BANJO_GEN_DEAD_DEFS: the register gets a poison value instead. Never for a build that ships.
option(BANJO_GEN_DEAD_DEFS_POISON "PC test: poison the left-out register writes" OFF)
option(BANJO_GEN_SINGLE_FLOATS "Single-precision arithmetic in float where its inputs are singles (tools/single_floats.py)" ON)
option(BANJO_GEN_INLINE_MEMCALLS "memcpy / memset of a constant size up to 64 bytes inline (tools/inline_memcalls.py)" ON)
option(BANJO_GEN_VEC_UNALIGNED "stvlx / stvrx as a few stores instead of byte loops (tools/vec_unaligned_stores.py)" ON)
option(BANJO_GEN_NARROW_LOOP_BARRIER "Loop barriers clobber the guest window only, not all memory (tools/loop_barriers.py, from marathon-nx)" ON)
option(BANJO_GEN_DCBT_PREFETCH "The dcbt / dcbtst hints as host prefetches (generator dcbt_prefetch; OFF: nothing)" ON)
# 2026-10-16 (CPU codegen agent): the vector registers of the loop and leaf locals (tools/loop_locals.py,
# tools/leaf_locals.py) as values instead of references to ctx, so a vector result is not stored to ctx on every loop
# iteration. Measured on all 213 files: -1.42 % weighted by the console's samples, +0.05 % instructions (294 of the 481
# functions it touches cheaper, 54 dearer; the XAudio mixers -15 to -19 %). Safe with -mearly-ra=none (the cause of
# peggle2-nx's fault of 2026-10-13, see loop_locals.py).
option(BANJO_GEN_VECTOR_LOCALS_BY_VALUE "Vector registers of the loop and leaf locals as values, not ctx references" ON)
# 2026-10-16 (CPU codegen agent): read-only constants found over the control-flow graph (tools/ro_constants_cfg.py):
# 2,730 more loads folded, mostly lfs in loops. The PC build compares each with the real load (RexRoCheck).
option(BANJO_GEN_RO_CFG "Read-only constants followed over the control-flow graph (tools/ro_constants_cfg.py)" ON)
# 2026-10-16 (the CPU codegen agent's aggressive round, docs/codegen-enhancements.md steps 23 and 25-29): each has its switch
# back here; the PC build checks the r1 mirror and the redundant link-register write-backs (REX_R1_CHECK,
# REX_LR_WRITE_SAME_CHECK, reported in the [verify] line of banjo_codegen_checks.cpp).
option(BANJO_GEN_FLUSH_HOIST "Loop-header flush-mode checks in front of the loop (tools/flush_hoist.py)" ON)
option(BANJO_HOT_LAZY_LOG10 "The XAudio limiter's localized copy computes log10 only where it is read (tools/limiter_lazy_log10.py)" ON)
option(BANJO_GEN_SWITCH_THREAD "The script interpreters' jump tables as threaded computed gotos (tools/switch_goto.py)" ON)
option(BANJO_GEN_LR_WRITE_SAME "Link-register write-backs proven redundant compile to nothing (tools/lr_preserve.py)" ON)
option(BANJO_GEN_R1_LOCAL "Guest r1 as a local mirror in the chosen functions (tools/r1_local.py)" ON)
# Package 27's codegen round (docs/codegen-enhancements.md): each a post-codegen step with its switch back.
option(BANJO_GEN_VSEL_NEON "VMX vsel as one NEON bit select (tools/vsel_neon.py)" ON)
option(BANJO_GEN_HOT_LAYOUT "The console profile's functions declared hot, gathered by the linker (tools/hot_layout.py)" ON)
option(BANJO_GEN_INLINE_LEAVES "Inline copies of the tiny leaf functions each file calls in another (tools/inline_leaves.py)" ON)
# 2026-10-19 (CPU proposal 1): every guest store outside the stack marks its page's store card (tools/store_cards.py);
# Renut proves its cached vertex and index copies by them (banjo_renut_store_cards). OFF compiles the marks out (Renut
# then hashes as before: app/src/cpu/banjo_hot_guest.cpp tells it).
option(BANJO_GEN_STORE_CARDS "Guest stores outside the stack mark their page's store card (tools/store_cards.py)" ON)
set(_banjo_round_definitions "")
if(NOT BANJO_GEN_VPERM1)
    list(APPEND _banjo_round_definitions REX_VPERM1_OFF)
endif()
if(NOT BANJO_GEN_FP_SIGN_OPS)
    list(APPEND _banjo_round_definitions REX_FP_SIGN_INTEGER)
endif()
if(NOT BANJO_GEN_LEAF_DEAD)
    list(APPEND _banjo_round_definitions REX_LEAF_DEAD_KEEP)
endif()
if(BANJO_GEN_LEAF_DEAD_POISON)
    list(APPEND _banjo_round_definitions REX_LEAF_DEAD_POISON)
endif()
if(NOT BANJO_GEN_DEAD_DEFS)
    list(APPEND _banjo_round_definitions REX_DEAD_DEFS_KEEP)
endif()
if(BANJO_GEN_DEAD_DEFS_POISON)
    list(APPEND _banjo_round_definitions REX_DEAD_DEFS_POISON)
endif()
if(NOT BANJO_GEN_SINGLE_FLOATS)
    list(APPEND _banjo_round_definitions REX_SINGLE_FLOATS_OFF)
endif()
if(NOT BANJO_GEN_INLINE_MEMCALLS)
    list(APPEND _banjo_round_definitions REX_INLINE_MEMCALLS_OFF)
endif()
if(NOT BANJO_GEN_VEC_UNALIGNED)
    list(APPEND _banjo_round_definitions REX_VEC_UNALIGNED_LOOPS)
endif()
if(NOT BANJO_GEN_RO_CONSTANTS)
    list(APPEND _banjo_round_definitions REX_RO_CONSTANTS_OFF)
endif()
if(NOT BANJO_GEN_FLOAT_LOADS)
    list(APPEND _banjo_round_definitions REX_FLOAT_LOADS_INTEGER)
endif()
if(BANJO_GEN_LR_MOVES_ELIDE)
    list(APPEND _banjo_round_definitions REX_LR_MOVES_ELIDE)
endif()
if(BANJO_GEN_NV_SAVES_ELIDE)
    list(APPEND _banjo_round_definitions REX_NV_SAVES_ELIDE)
endif()
if(BANJO_GEN_BACK_CHAIN_ELIDE)
    list(APPEND _banjo_round_definitions REX_BACK_CHAIN_ELIDE)
endif()
if(NOT BANJO_GEN_LOOP_LOCALS)
    list(APPEND _banjo_round_definitions REX_LOOP_LOCALS_OFF)
endif()
if(NOT BANJO_GEN_LEAF_LOCALS)
    list(APPEND _banjo_round_definitions REX_LEAF_LOCALS_OFF)
endif()
if(NOT BANJO_GEN_COLD_TRAPS)
    list(APPEND _banjo_round_definitions "REX_TRAP_ATTR=")
endif()
if(NOT BANJO_GEN_PROMOTED_CALLS)
    list(APPEND _banjo_round_definitions REX_PROMOTED_CALLS_OFF)
endif()
# sasrt-nx (2026-11-12, its idea 2; port 121): the hooked builds (the guard's: the PC, Ryujinx, tools/build_switch_guard.bat)
# check each forwarded stack load against the real one (tools/stack_forward.py, REX_STACK_FWD_VERIFY): the guard compares
# copies with the original statements, which forward the same way, so it cannot see a wrong forward. The in-place
# console builds forward only.
if(NOT SASRT_HOT_IN_PLACE)
    list(APPEND _banjo_round_definitions REX_STACK_FWD_VERIFY)
endif()
if(NOT BANJO_GEN_NARROW_LOOP_BARRIER)
    list(APPEND _banjo_round_definitions REX_LOOP_BARRIER_FULL)
endif()
if(NOT BANJO_GEN_DCBT_PREFETCH)
    list(APPEND _banjo_round_definitions "REX_PREFETCH(x,write)=")
endif()
if(BANJO_GEN_VECTOR_LOCALS_BY_VALUE)
    list(APPEND _banjo_round_definitions REX_VECTOR_LOCALS_BY_VALUE)
endif()
if(NOT BANJO_GEN_RO_CFG)
    list(APPEND _banjo_round_definitions REX_RO_CFG_OFF)
endif()
if(NOT BANJO_GEN_FLUSH_HOIST)
    list(APPEND _banjo_round_definitions REX_FLUSH_HOIST_OFF)
endif()
if(NOT BANJO_HOT_LAZY_LOG10)
    list(APPEND _banjo_round_definitions BANJO_LAZY_LOG10_ON=0)
endif()
if(NOT BANJO_GEN_SWITCH_THREAD)
    list(APPEND _banjo_round_definitions REX_SWITCH_THREAD_OFF)
endif()
if(NOT BANJO_GEN_LR_WRITE_SAME)
    list(APPEND _banjo_round_definitions REX_LR_WRITE_SAME_OFF)
endif()
if(NOT BANJO_GEN_R1_LOCAL)
    list(APPEND _banjo_round_definitions REX_R1_LOCAL_OFF)
endif()
if(NOT BANJO_GEN_VSEL_NEON)
    list(APPEND _banjo_round_definitions REX_VSEL_OFF)
endif()
if(NOT BANJO_GEN_HOT_LAYOUT)
    list(APPEND _banjo_round_definitions REX_HOT_LAYOUT_OFF)
endif()
if(NOT BANJO_GEN_INLINE_LEAVES)
    list(APPEND _banjo_round_definitions REX_INLINE_LEAVES_OFF)
endif()
if(NOT BANJO_GEN_STORE_CARDS)
    list(APPEND _banjo_round_definitions REX_STORE_CARDS_OFF)
endif()
if(NOT REXGLUE_PLATFORM_SWITCH)
    list(APPEND _banjo_round_definitions REX_R1_CHECK REX_LR_WRITE_SAME_CHECK)
endif()
# PC builds of the game code count the executions of the any-mode float helpers (rex/ppc/diet_ops.h), for
# banjo_diag_runtime_census; nothing on the Switch.
if(NOT REXGLUE_PLATFORM_SWITCH AND TARGET renut_recomp)
    target_compile_definitions(renut_recomp PRIVATE REX_DIET_CENSUS_ON)
endif()
if(REXGLUE_PLATFORM_SWITCH)
    # The Switch-only forms of the first round (from sasrt-nx), each with its switch back:
    #   - no frame pointer in the game code: AArch64 GCC keeps the x29 frame chain in every non-leaf function by
    #     default, which costs the set-up instruction and one of the callee-saved registers the recompiled code is
    #     short of (27,354 game functions set one up in the build of 2026-10-12). The console profiler's pc samples
    #     are unaffected; its caller chains (switch_perf.cpp walks x29, bounds-checked) end at a game function.
    #   - flush-mode checks the control flow fixes compile to nothing (tools/flush_mode_flow.py);
    #   - guest compare-and-swap without the trailing `dmb ish` (tools/guest_cas.py; run time:
    #     banjo_cpu_guest_cas_no_barrier);
    #   - guest vector loads and stores reversed with REV64 + EXT (tools/vec_byteswap.py);
    #   - constant word shuffles as one permutation (tools/pch_neon_shuffles.py);
    #   - vperm and the float-to-integer conversions as their NEON instruction (rex/ppc/intrinsics.h).
    option(BANJO_SWITCH_OMIT_FRAME_POINTER "Game code without the x29 frame chain (Switch)" ON)
    option(BANJO_SWITCH_FLUSH_FLOW "Flush-mode checks proven by control flow compile to nothing (Switch)" ON)
    option(BANJO_SWITCH_GUEST_CAS "Guest compare-and-swap without the trailing dmb (Switch)" ON)
    option(BANJO_SWITCH_VEC_BYTESWAP "Guest vector byte reversal as REV64 + EXT (Switch)" ON)
    option(BANJO_SWITCH_NEON_SHUFFLES "Constant word shuffles as one permutation (Switch)" ON)
    option(BANJO_SWITCH_NEON_VMX_HELPERS "vperm and float-to-integer conversions as NEON instructions (Switch)" ON)
    if(NOT BANJO_SWITCH_FLUSH_FLOW)
        list(APPEND _banjo_round_definitions REX_FLUSH_FLOW_OFF)
    endif()
    if(NOT BANJO_SWITCH_GUEST_CAS)
        list(APPEND _banjo_round_definitions REX_GUEST_CAS_LEGACY)
    endif()
    if(NOT BANJO_SWITCH_VEC_BYTESWAP)
        list(APPEND _banjo_round_definitions REX_BSWAP128_TABLE)
    endif()
    if(NOT BANJO_SWITCH_NEON_SHUFFLES)
        list(APPEND _banjo_round_definitions REX_SIMDE_SHUFFLES)
    endif()
    if(NOT BANJO_SWITCH_NEON_VMX_HELPERS)
        list(APPEND _banjo_round_definitions REX_VMX_HELPERS_X86_FORM)
    endif()
    if(BANJO_SWITCH_OMIT_FRAME_POINTER AND TARGET renut_recomp)
        target_compile_options(renut_recomp PRIVATE -fomit-frame-pointer)
        foreach(_renut_module ${_renut_module_targets})  # dmc_devil-nx (DMC_MODULE_TARGET_FLAGS)
            if(TARGET ${_renut_module})
                target_compile_options(${_renut_module} PRIVATE -fomit-frame-pointer)
            endif()
        endforeach()
        # The localized copies are game code too (sa2-nx: the same rule for that file).
        set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -fomit-frame-pointer)
    endif()
    # 2026-12-26 (from the Demon's Souls port's notes): the copies' functions and loops on 64-byte lines, these files only.
    # A place in memory, the same instructions. OFF until a console run says it pays (each function can grow by up to 60 bytes, and the copies already
    # miss the 48 KB instruction cache).
    option(RENUT_HOT_ALIGN64 "Switch: the copied guest functions and their loops start on 64-byte lines" OFF)
    if(RENUT_HOT_ALIGN64)
        set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -falign-functions=64 -falign-loops=64)
    endif()
endif()
foreach(_banjo_target renut_recomp ${_renut_module_targets})  # game-code idea 267: the generated code (rex/ppc/fixed_ctx.h)
    if(TARGET ${_banjo_target})
        target_compile_definitions(${_banjo_target} PRIVATE REX_GUEST_TU=1)
    endif()
endforeach()
foreach(_banjo_target renut_recomp renut ${_renut_module_targets})
    if(TARGET ${_banjo_target} AND _banjo_round_definitions)
        target_compile_definitions(${_banjo_target} PRIVATE ${_banjo_round_definitions})
    endif()
endforeach()
message(STATUS "banjo: sa2-nx's CPU rounds: definitions '${_banjo_round_definitions}'")
# Port 1044 (spongebob-nx F11, Enslaved-NX F11): on the PC a game's other modules are shared libraries, which do not see the program's
# counters and reports of the generated-code checks (src/cpu/banjo_codegen_checks.cpp): each gets its own, or it does not link. Whatever
# DMC_MODULE_TARGET_FLAGS says. A game without other modules (Katamari): nothing.
if(NOT REXGLUE_PLATFORM_SWITCH AND NOT REXGLUE_MODULE_LIBRARY_TYPE STREQUAL "STATIC")
    get_property(_renut_check_targets GLOBAL PROPERTY REXGLUE_DLL_MODULE_TARGETS)
    list(APPEND _renut_check_targets ${RENUT_MODULE_TARGETS})
    list(REMOVE_DUPLICATES _renut_check_targets)
    foreach(_renut_module ${_renut_check_targets})
        if(TARGET ${_renut_module} AND NOT _renut_module MATCHES "^(renut|renut_recomp)$")
            target_sources(${_renut_module} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/cpu/banjo_module_checks.cpp")
        endif()
    endforeach()
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/cpu/banjo_module_checks.cpp" PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
endif()

# banjo-nx (2026-11-19, the rebase; blur-nx's form, 2026-11-16): with BANJO_GENERATED_NO_TRAPPING_MATH, the files that
# write the guest FPSCR (mtfsf and kin: the rounding mode) back to -ftrapping-math, tools/fp_env_files.py's list (a
# source's option comes after its target's on the command line, so it wins): GCC would otherwise move a float
# operation across the mode write. Without the list (no post-codegen run yet) the switch stays off.
if(BANJO_GENERATED_NO_TRAPPING_MATH AND BLUR_FPCR_ONE_MODE AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(_banjo_fp_env_list "${CMAKE_CURRENT_SOURCE_DIR}/generated/fp_env_files.txt")
    if(EXISTS "${_banjo_fp_env_list}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_banjo_fp_env_list}")
        file(STRINGS "${_banjo_fp_env_list}" _banjo_fp_env_files)
        foreach(_banjo_f ${_banjo_fp_env_files})
            set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/${_banjo_f}" APPEND PROPERTY COMPILE_OPTIONS
                         -ftrapping-math)
        endforeach()
        list(LENGTH _banjo_fp_env_files _banjo_fp_env_count)
        message(STATUS "banjo: -fno-trapping-math, but ${_banjo_fp_env_count} FPSCR-writing files keep -ftrapping-math")
    else()
        message(WARNING "banjo: ${_banjo_fp_env_list} is missing (tools/post_codegen.py writes it): the game code "
                "keeps -ftrapping-math")
        if(TARGET renut_recomp)
            target_compile_options(renut_recomp PRIVATE -ftrapping-math)
        endif()
        set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_OPTIONS -ftrapping-math)
    endif()
endif()

# banjo-nx (2026-10-21, 's request): link-time and profile-guided optimisation of the Switch build, from
# sa2-nx (its app/CMakeLists.txt and docs/enhancements.md, "Link-time optimisation of a recompiled program"). Both OFF
# in the everyday build folder (app/out/switch): a release is built in folders of its own (docs/pgo-lto.md).
#   - BANJO_SWITCH_LTO: the recompiled game (renut_recomp), the app (renut), Renut's renderer (banjo_renut_gpu) and
#     plume are compiled to GIMPLE (-flto -fno-fat-lto-objects) and optimised as one program at the link (-flto=N
#     -flto-partition=balanced: N parallel LTRANS jobs, low for the build machine's memory). The SDK libraries and uam
#     stay out. The link repeats -ffp-contract=off and -fno-strict-aliasing (the LTRANS stage must not fuse what the
#     compile stage kept apart), and xxHash is built with XXH_FORCE_MEMORY_ACCESS=0: nfsmw-nx's LTO+PGO builds hit
#     xxHash's default (a strict-aliasing violation) once it was inlined into a cache-key function (garbage keys).
#   - BANJO_PGO=generate: an instrumented NRO that streams its branch counts to pgo/ next to the NRO
#     (src/banjo_pgo.cpp; registered in a section, not by constructors: libgcov's exit-time files do not fit the
#     Switch). Value profiling is off: its shared lists are not safe without atomic updates.
#   - BANJO_PGO=use: the counts merged on the PC (tools/pgo_merge.py) from BANJO_PGO_DIR (pgo/ at the root): one
#     .gcda per object, named by the object's path in the build folder with # for each separator
#     (-fprofile-prefix-path), so the instrumented and the optimised builds may use different build folders. Code the
#     sessions did not run is compiled as without a profile (-fprofile-partial-training); functions changed since the
#     instrumented build keep no profile (-Wno-coverage-mismatch). GCC instruments before its interprocedural inliner,
#     so the instrumented build needs no LTO: only the sources and the compile options must match.
#   - With a profile, the game code's inliner limits (sa2-nx's measurements): max-inline-insns-auto 64 (the
#     compiler's 30 refused call sites that ran billions of times) and inline-unit-growth 12 (without it the higher
#     limit fills the default 40 per cent with code the sessions never ran). Compile options that do not touch a
#     recorded profile.
#   - sasrt-nx (2026-11-11, port 81; machine copies in place): the copies' two forms
#     (SASRT_HOT_IN_PLACE above) compile to different code, so each has a profile of its own: BANJO_PGO_DIR (pgo/)
#     for the hooked form, BANJO_PGO_DIR_IN_PLACE (pgo-inplace/, sasrt-nx's name) for the in-place one. A folder
#     writes (generate) and reads (use) the one of its form; a use build stops at the configure while that folder has
#     no .gcda file.
if(REXGLUE_PLATFORM_SWITCH)
    option(BANJO_SWITCH_LTO "Link-time optimisation of the game code, the app and Renut's renderer (Switch)" OFF)
    set(BANJO_SWITCH_LTO_JOBS "4" CACHE STRING "Parallel LTRANS jobs of the Switch LTO link")
    option(BANJO_SWITCH_IPA_PTA "-fipa-pta at the Switch LTO link (sa2-nx and UnleashedRecomp-NX use it)" OFF)
    set(BANJO_SWITCH_INLINE_AUTO "64" CACHE STRING
        "max-inline-insns-auto of the game code with a profile (empty: the compiler's)")
    set(BANJO_SWITCH_INLINE_UNIT_GROWTH "12" CACHE STRING
        "inline-unit-growth of the game code with a profile (empty: the compiler's)")
    set(BANJO_PGO "" CACHE STRING "Profile-guided optimisation of the Switch build: empty, generate or use")
    set_property(CACHE BANJO_PGO PROPERTY STRINGS "" generate use)
    set(BANJO_PGO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../pgo" CACHE PATH "Folder of the PGO profile (.gcda files)")
    # sasrt-nx (2026-11-11, port 81; machine copies in place): the in-place form's profile.
    set(BANJO_PGO_DIR_IN_PLACE "${CMAKE_CURRENT_SOURCE_DIR}/../pgo-inplace" CACHE PATH
        "Folder of the PGO profile (.gcda files) of the in-place copies' form (SASRT_HOT_IN_PLACE)")
    if(SASRT_HOT_IN_PLACE)
        set(_banjo_pgo_profile "${BANJO_PGO_DIR_IN_PLACE}")
    else()
        set(_banjo_pgo_profile "${BANJO_PGO_DIR}")
    endif()
    set(_banjo_opt_targets renut_recomp renut banjo_renut_gpu plume)
    # renut-ultimate (2026-11-07): the SDK runtime (kernel calls, threads, the audio driver) and FFmpeg (XMA decoding) too,
    # their C and C++ only: about 8 % of busy CPU in the console profile of 3 Nov. They were out only because every build
    # folder shared the SDK's libraries (REXGLUE_OUTPUT_IN_BUILD above).
    option(BANJO_SWITCH_SDK_OPT "The SDK runtime and FFmpeg in the Switch LTO and PGO (renut-ultimate)" ON)
    set(_banjo_sdk_opt_targets)
    if(BANJO_SWITCH_SDK_OPT AND REXGLUE_OUTPUT_IN_BUILD)
        set(_banjo_sdk_opt_targets rexruntime libavcodec libavutil)
    endif()
    # renut-ultimate (2026-11-12, port 89; sasrt-nx's batch B, B1, Blur's finding): the SDK's OBJECT libraries are compiled
    # with their own options, so they had neither LTO nor PGO. sasrt-nx's console race (in place, handheld clocks):
    # process CPU -0.7 %, render thread -1.9 %, its audio worker -4.9 %. Five of their files stay out of LTO
    # (_banjo_sdk_no_lto, below): threading_switch.cpp and switch_perf.cpp define --wrap's __wrap_ functions, which the
    # link must see as ordinary definitions; exception_handler_switch.cpp and fiber_switch.cpp have top-level asm that
    # names C symbols (g_rex_exc_*, rex_fiber_trampoline), invisible to LTO, which would drop them; and so has
    # quiet_calls_switch.cpp (rex_quiet_base, port 764: the first LTO link after it failed on that).
    option(BANJO_SWITCH_SDK_OBJECT_OPT "The SDK's OBJECT libraries in the Switch LTO and PGO too (port 89)" ON)
    set(_banjo_sdk_no_lto)
    if(BANJO_SWITCH_SDK_OPT AND REXGLUE_OUTPUT_IN_BUILD AND BANJO_SWITCH_SDK_OBJECT_OPT)
        list(APPEND _banjo_sdk_opt_targets rexaudio rexcore rexfilesystem rexinput rexui)
        set(_banjo_sdk_no_lto
            "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/src/core/threading_switch.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/src/ui/switch_perf.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/src/core/exception_handler_switch.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/src/core/fiber_switch.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/src/core/fixed_ctx_switch.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/src/core/library_calls_switch.cpp"  # (__wrap_ functions too, port 1489)
            "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/src/core/library_text_switch.cpp"  # (the same, port 1925)
            "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/src/audio/celt_short.cpp"  # (a __wrap_ function too, port 1681)
            "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/src/core/quiet_calls_switch.cpp")
    endif()
    if(BANJO_SWITCH_LTO)
        set(_banjo_lto_compile -flto -fno-fat-lto-objects)
        set(_banjo_lto_link -flto=${BANJO_SWITCH_LTO_JOBS} -flto-partition=balanced -ffp-contract=off
                            -fno-strict-aliasing)
        if(RENUT_FIXED_CTX)  # game-code idea 267: the link has to know the register before its first function (GCC 16)
            list(APPEND _banjo_lto_link -ffixed-x27)
        endif()
        if(BANJO_SWITCH_IPA_PTA)
            list(APPEND _banjo_lto_compile -fipa-pta)
            list(APPEND _banjo_lto_link -fipa-pta)
        endif()
        foreach(target ${_banjo_opt_targets})
            if(TARGET ${target})
                target_compile_options(${target} PRIVATE ${_banjo_lto_compile})
                target_compile_definitions(${target} PRIVATE XXH_FORCE_MEMORY_ACCESS=0)
            endif()
        endforeach()
        foreach(target ${_banjo_sdk_opt_targets})  # renut-ultimate (2026-11-07)
            if(TARGET ${target})
                target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:${_banjo_lto_compile}>")
                target_compile_definitions(${target} PRIVATE XXH_FORCE_MEMORY_ACCESS=0)
            endif()
        endforeach()
        target_link_options(renut PRIVATE ${_banjo_lto_link})
        if(_banjo_sdk_no_lto)  # port 89: after the targets' -flto, so it wins
            set_property(SOURCE ${_banjo_sdk_no_lto} TARGET_DIRECTORY rexcore rexui rexaudio APPEND PROPERTY COMPILE_OPTIONS
                         -fno-lto)
        endif()
        message(STATUS "banjo: Switch LTO (${BANJO_SWITCH_LTO_JOBS} jobs)")
    endif()
    get_filename_component(_banjo_pgo_dir "${_banjo_pgo_profile}" ABSOLUTE)
    file(TO_NATIVE_PATH "${_banjo_pgo_dir}" _banjo_pgo_dir)
    file(TO_NATIVE_PATH "${CMAKE_BINARY_DIR}" _banjo_pgo_prefix)
    if(BANJO_PGO STREQUAL "generate")
        set(_banjo_pgo "-fprofile-generate=${_banjo_pgo_dir}" "-fprofile-prefix-path=${_banjo_pgo_prefix}"
                       -fno-profile-values -fprofile-update=single -fprofile-info-section=gcov_info)
        target_compile_definitions(renut PRIVATE BANJO_PGO_GENERATE=1)
    elseif(BANJO_PGO STREQUAL "use")
        # Port 81: a folder without .gcda files is no profile either (pgo-inplace/ before its first session).
        file(GLOB _banjo_pgo_gcda "${_banjo_pgo_profile}/*.gcda")
        if(NOT _banjo_pgo_gcda)
            if(SASRT_HOT_IN_PLACE)
                message(FATAL_ERROR "BANJO_PGO=use: no profile in ${_banjo_pgo_profile}, the in-place copies' form's "
                        "(SASRT_HOT_IN_PLACE ON). Make one with an instrumented build of this form (docs/building.md, "
                        "section 4), or configure with -DSASRT_HOT_IN_PLACE=OFF (IN_PLACE=OFF) for the hooked form "
                        "and its profile in ${BANJO_PGO_DIR}")
            else()
                message(FATAL_ERROR "BANJO_PGO=use: no profile in ${_banjo_pgo_profile}")
            endif()
        endif()
        # Port 753 (pgr4-nx and the base, 2026-12-12): GCC finds a function in the profile by its source file's path too,
        # so sources at another path than the instrumented build's lose most of their profile without a word
        # (tools/pgo_profile_check.py counts it). tools/pgo_merge.py leaves the path's hash beside the profile.
        option(RENUT_PGO_OTHER_PATH "BANJO_PGO=use: build although the profile was trained at another path" OFF)
        get_filename_component(_banjo_pgo_root "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
        string(SUBSTRING "${_banjo_pgo_root}" 0 1 _banjo_pgo_drive)
        string(SUBSTRING "${_banjo_pgo_root}" 1 -1 _banjo_pgo_rest)
        string(TOUPPER "${_banjo_pgo_drive}" _banjo_pgo_drive)
        string(SHA256 _banjo_pgo_here "${_banjo_pgo_drive}${_banjo_pgo_rest}")
        if(EXISTS "${_banjo_pgo_profile}/source_root.sha256")
            file(STRINGS "${_banjo_pgo_profile}/source_root.sha256" _banjo_pgo_there LIMIT_COUNT 1)
            if(NOT _banjo_pgo_there STREQUAL _banjo_pgo_here)
                set(_banjo_pgo_why "BANJO_PGO=use: the profile in ${_banjo_pgo_profile} was trained by a build of sources "
                        "at another path than ${_banjo_pgo_root}: GCC would drop most of it without a word. Build at that "
                        "path (tools/with_drive.py gives another PC its drive letter), or train again here "
                        "(docs/building.md, section 4). -DRENUT_PGO_OTHER_PATH=ON builds all the same")
                if(RENUT_PGO_OTHER_PATH)
                    message(WARNING ${_banjo_pgo_why})
                else()
                    message(FATAL_ERROR ${_banjo_pgo_why})
                endif()
            endif()
        else()
            message(STATUS "banjo: the profile does not say at which path it was trained (from before port 753): "
                    "python tools/pgo_profile_check.py <this build folder> counts the functions it does not fit")
        endif()
        # -fprofile-correction: the counts were taken without atomic updates (-fprofile-update=single) while several
        # threads ran the same code, so a few increments were lost and some blocks' counts do not add up; GCC
        # smooths them instead of stopping.
        set(_banjo_pgo "-fprofile-use=${_banjo_pgo_dir}" "-fprofile-prefix-path=${_banjo_pgo_prefix}"
                       -fprofile-correction -fno-profile-values -fprofile-partial-training -Wno-missing-profile
                       -Wno-coverage-mismatch)
        set(_banjo_inline_options "")
        if(BANJO_SWITCH_INLINE_AUTO)
            list(APPEND _banjo_inline_options --param=max-inline-insns-auto=${BANJO_SWITCH_INLINE_AUTO})
        endif()
        if(BANJO_SWITCH_INLINE_UNIT_GROWTH)
            list(APPEND _banjo_inline_options --param=inline-unit-growth=${BANJO_SWITCH_INLINE_UNIT_GROWTH})
        endif()
        if(_banjo_inline_options AND TARGET renut_recomp)
            target_compile_options(renut_recomp PRIVATE ${_banjo_inline_options})
            set_property(SOURCE ${BANJO_HOT_SOURCES} APPEND PROPERTY COMPILE_OPTIONS ${_banjo_inline_options})
        endif()
    elseif(BANJO_PGO)
        message(FATAL_ERROR "BANJO_PGO must be empty, generate or use (got ${BANJO_PGO})")
    endif()
    if(BANJO_PGO)
        foreach(target ${_banjo_opt_targets})
            if(TARGET ${target})
                target_compile_options(${target} PRIVATE ${_banjo_pgo})
            endif()
        endforeach()
        foreach(target ${_banjo_sdk_opt_targets})  # renut-ultimate (2026-11-07)
            if(TARGET ${target})
                target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:${_banjo_pgo}>")
            endif()
        endforeach()
        target_link_options(renut PRIVATE ${_banjo_pgo})
        message(STATUS "banjo: PGO ${BANJO_PGO} (${_banjo_pgo_profile})")
    endif()
endif()

# The app includes imgui.h and xxhash.h directly. An installed SDK package puts
# them in its single include folder; when the SDK is built from source
# (REXSDK_DIR) they are private to rexruntime, so add them here.
# SPIR-V initializers of the native renderer's EDRAM transfer / utility shaders (src/me/masseffect/shaders), compiled
# on the host with glslangValidator (tools/build_glslang.bat builds it from the SDK's glslang). For the Switch build
# the same host tool is used: SPIR-V is platform independent.
set(BANJO_GLSLANG_VALIDATOR "${CMAKE_CURRENT_SOURCE_DIR}/../out/glslang/StandAlone/glslangValidator.exe"
    CACHE FILEPATH "Host glslangValidator")
set(BANJO_GENERATED_SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders")
set(BANJO_EDRAM_SHADER_INCLUDES)
foreach(_shader masseffect_edram_7e3_to_rgba8 masseffect_edram_rgba8_to_7e3 masseffect_edram_16f_to_16f me_resolve_exp_bias me_edram_depth_to_rgba8 me_edram_depth_to_16f me_edram_import me_edram_color_to_depth me_edram_depth_to_depth me_edram_depth_to_stencil me_edram_color_to_stencil me_edram_depth_to_depth_msaa2 me_edram_depth_msaa2_to_depth_1x me_edram_depth_to_stencil_msaa2 me_edram_depth_msaa2_to_stencil_1x me_edram_raw64_to_rgba8 me_edram_rgba8_to_raw64 me_edram_raw64_to_16f me_edram_16f_to_raw64 me_edram_raw64_to_raw64 me_edram_depth_to_raw64 me_edram_raw64_to_depth me_depth_resolve_guestspace me_depth_resolve_guestspace_msaa2 me_edram_stencil_to_buffer me_edram_stencil_msaa2_to_buffer me_edram_color_stencil_to_buffer me_edram_color_to_color me_edram_r64_to_r64 sa2_resolve_copy)
    set(_extension comp)
    if(_shader STREQUAL "me_edram_import")
        set(_extension vert)
    elseif(_shader MATCHES "^me_edram_(color_to_depth|depth_to_depth|depth_to_stencil|color_to_stencil|depth_to_depth_msaa2|depth_msaa2_to_depth_1x|depth_to_stencil_msaa2|depth_msaa2_to_stencil_1x|raw64_to_depth|color_to_color|r64_to_r64)$" OR _shader STREQUAL "sa2_resolve_copy")
        set(_extension frag)
    endif()
    set(_source "${CMAKE_CURRENT_SOURCE_DIR}/src/me/masseffect/shaders/${_shader}.${_extension}")
    set(_output "${BANJO_GENERATED_SHADER_DIR}/${_shader}.inc")
    set(_target_flags)
    if(_shader MATCHES "^me_edram_(stencil_to_buffer|color_stencil_to_buffer|stencil_msaa2_to_buffer|depth_to_depth_msaa2|depth_msaa2_to_depth_1x|depth_to_stencil_msaa2|depth_msaa2_to_stencil_1x)$" OR _shader STREQUAL "me_depth_resolve_guestspace_msaa2")
        set(_target_flags --target-env vulkan1.2)
        set(_output "${BANJO_GENERATED_SHADER_DIR}/${_shader}_generated.inc")
    endif()
    add_custom_command(OUTPUT "${_output}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${BANJO_GENERATED_SHADER_DIR}"
        COMMAND "${BANJO_GLSLANG_VALIDATOR}" -V ${_target_flags} -x -o "${_output}" "${_source}"
        DEPENDS "${_source}" VERBATIM)
    list(APPEND BANJO_EDRAM_SHADER_INCLUDES "${_output}")
endforeach()
add_custom_target(banjo_edram_shaders DEPENDS ${BANJO_EDRAM_SHADER_INCLUDES})
add_dependencies(renut banjo_edram_shaders)
target_include_directories(renut PRIVATE
    "${BANJO_GENERATED_SHADER_DIR}"
    src/me
    src/me/masseffect
    src/me/masseffect/shaders
    "${REXSDK_DIR}/src/core")

# CPU-only SDK sources the native renderer reuses (draw-extent estimation, shader microcode interpretation): the
# GPU plugin's private symbols cannot satisfy application-side use.
target_sources(renut PRIVATE
    "${REXSDK_DIR}/src/graphics/register_file.cpp"
    "${REXSDK_DIR}/src/graphics/format/ucode.cpp"
    "${REXSDK_DIR}/src/graphics/pipeline/shader/interpreter.cpp")

# Precompiled SPIR-V of the SDK presenter (vulkan_spirv/guest_output_*): the native renderer draws the game
# image into the presenter output with it.
target_include_directories(renut PRIVATE "${REXSDK_DIR}/src/ui/shaders")
# blur-nx (2026-11-18, the game menu's font option): Dear ImGui's misc/fonts as byte arrays (game_menu_fonts.h). Their
# licences: THIRD_PARTY_NOTICES.md. Port 1920: with Renut's renderer in the program they are app/src/game_menu_fonts_packed.h instead
# (tools/pack_bytes.py: 259 KB of fonts in 121 KB).
if(NOT BANJO_RENUT_RENDERER)
set(_blur_menu_fonts_dir "${REXSDK_DIR}/thirdparty/imgui/misc/fonts")
set(_blur_menu_fonts_text "// Made by app/CMakeLists.txt from ${_blur_menu_fonts_dir} (do not edit).\n#pragma once\n")
foreach(_pair "kMenuFontProggyTiny:ProggyTiny.ttf" "kMenuFontRoboto:Roboto-Medium.ttf" "kMenuFontKarla:Karla-Regular.ttf"
              "kMenuFontCousine:Cousine-Regular.ttf")
    string(REPLACE ":" ";" _parts "${_pair}")
    list(GET _parts 0 _var)
    list(GET _parts 1 _file)
    file(READ "${_blur_menu_fonts_dir}/${_file}" _hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _hex "${_hex}")
    string(APPEND _blur_menu_fonts_text "alignas(4) static const unsigned char ${_var}[] = {${_hex}};\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_blur_menu_fonts_dir}/${_file}")
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/game_menu_fonts/game_menu_fonts.h" "${_blur_menu_fonts_text}")
target_include_directories(renut PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/game_menu_fonts")
endif()

foreach(_dep imgui xxhash renderdoc)
    if(TARGET ${_dep})
        target_include_directories(renut PRIVATE
            $<TARGET_PROPERTY:${_dep},INTERFACE_INCLUDE_DIRECTORIES>)
    endif()
endforeach()

# renut-ultimate (2026-11-23; vivapinata-nx's / banjo-nx's / culdcept-nx's block, credit them): the game's movie player
# calls FFmpeg's WMV3 decoder itself (sdk/thirdparty/FFmpeg/config.h switches it on: config_masseffect_wmv3.h).
# nfsmw-nx (2026-12-01): Katamari's player (src/cpu/katamari_wmv_ffmpeg.cpp, hooks at its addresses) taken out; NFSMW's
# own WMV3 player is grafted from the original project (docs/ultimate-rebase-plan.md, 4.4).
if(TARGET libavcodec)
    target_link_libraries(renut PRIVATE libavcodec libavutil)
endif()

# Base port 259 (rr6-nx / sasrt-nx, 2026-11-21; culdcept-nx's nxvideo): the H.265 movies' decoder on the Switch's NVDEC,
# tools/switch/nxvideo: devkitPro's switch-ffmpeg 7.1 (built with averne's nvtegra backend) linked with the shim into one
# object whose only global symbols are nxv_*, so FFmpeg 7.1's names never meet the SDK's FFmpeg (the XMA audio). Made
# into the static library renut_nxvideo, so only a port whose movie player calls nxv_* takes it into the NRO (the base
# has none: each game's player is its own, as rr6-nx's SFD and sasrt-nx's USM). Built when devkitPro's FFmpeg has
# nvtegra; RENUT_NXVIDEO=1 is then defined for the app.
if(REXGLUE_PLATFORM_SWITCH)
    option(RENUT_NXVIDEO "The H.265 movies' NVDEC decoder (tools/switch/nxvideo)" ON)
    set(_nxv_pl "${DEVKITPRO}/portlibs/switch")
    if(RENUT_NXVIDEO AND EXISTS "${_nxv_pl}/include/libavutil/hwcontext_nvtegra.h")
        set(_nxv_src "${CMAKE_CURRENT_SOURCE_DIR}/../tools/switch/nxvideo")
        set(_nxv_out "${CMAKE_CURRENT_BINARY_DIR}/nxvideo")
        file(MAKE_DIRECTORY "${_nxv_out}")
        set(_nxv_keep)
        # Port 919: a libnx given as LIBNX_ROOT (the toolchain checks the same two files) is searched first.
        set(_nxv_libnx_inc)
        if(NOT "${LIBNX_ROOT}" STREQUAL "" AND NOT "${LIBNX_ROOT}" STREQUAL "${DEVKITPRO}/libnx"
           AND EXISTS "${LIBNX_ROOT}/switch.specs" AND EXISTS "${LIBNX_ROOT}/lib/libnx.a")
            set(_nxv_libnx_inc "-I${LIBNX_ROOT}/include")
        endif()
        foreach(_s nxv_open_with nxv_codec_hevc nxv_codec_h264 nxv_codec_wmv3 nxv_decode nxv_flush nxv_close nxv_is_hw nxv_version nxv_stats nxv_options)  # port 1494
            list(APPEND _nxv_keep "--keep-global-symbol=${_s}")
        endforeach()
        add_custom_command(OUTPUT "${_nxv_out}/nxvideo.o"
            COMMAND "${CMAKE_C_COMPILER}" -O2 -ffunction-sections -fdata-sections -march=armv8-a+crc+crypto
                    -mtune=cortex-a57 -mtp=soft -ftls-model=local-exec -fPIE -D__SWITCH__ -DNX -D_GNU_SOURCE
                    "-I${_nxv_pl}/include" ${_nxv_libnx_inc} "-I${DEVKITPRO}/libnx/include" -c "${_nxv_src}/nxvideo.c" -o "${_nxv_out}/shim.o"
            COMMAND "${CMAKE_LINKER}" -r -o "${_nxv_out}/full.o" "${_nxv_out}/shim.o"
                    --start-group "${_nxv_pl}/lib/libavcodec.a" "${_nxv_pl}/lib/libavutil.a" --end-group
            COMMAND "${CMAKE_OBJCOPY}" ${_nxv_keep} "${_nxv_out}/full.o" "${_nxv_out}/nxvideo.o"
            DEPENDS "${_nxv_src}/nxvideo.c" "${_nxv_src}/nxvideo.h" "${_nxv_src}/nxvideo_less.h" "${_nxv_src}/qpel_one.h"
            COMMENT "nxvideo: FFmpeg 7.1 with nvtegra in one object, only nxv_* global"
            VERBATIM)
        set_source_files_properties("${_nxv_out}/nxvideo.o" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
        add_library(renut_nxvideo STATIC "${_nxv_out}/nxvideo.o")
        set_target_properties(renut_nxvideo PROPERTIES LINKER_LANGUAGE C)
        target_include_directories(renut_nxvideo INTERFACE "${_nxv_src}")
        target_link_libraries(renut PRIVATE renut_nxvideo)
        target_compile_definitions(renut PRIVATE RENUT_NXVIDEO=1)
        message(STATUS "nxvideo: H.265 / NVDEC movies (devkitPro's switch-ffmpeg with nvtegra)")
    endif()
endif()

# Nintendo Switch: renut.nro next to the ELF. On the SD card it goes in
# sdmc:/switch/banjo-nx/ with the extracted disc in game_root/ beside it.
if(REXGLUE_PLATFORM_SWITCH)
    # Link map: which object each function came from, for ranking the profiler's samples per function
    # (tools/switch-cpu-profile.py). It must come from the same build as the NRO that was profiled.
    target_link_options(renut PRIVATE "LINKER:-Map=${CMAKE_BINARY_DIR}/renut.map")
    # pgr4-nx (2026-12-10, 's go-ahead): the render thread's hot functions at fixed places in the A57's L1
    # instruction cache (tools/switch/renut_switch.ld: libnx's switch.ld with them pinned after crt0), so that code
    # added or removed elsewhere no longer moves them (builds of the same renderer read 26.5 and 29.4 ms a frame on the
    # line bench by their placement alone). The toolchain file writes the build's switch.specs at each configure; its
    # linker script is swapped here. Port 704: OFF by default for now (2026-12-10); renut_switch.ld holds pgr4-nx's layout-12 plan with PGR4's sizes: before turning it on for a
    # game, re-size it from that game's own ELF (tools/switch/pin_plan.py --target-elf ... --phases ... --write).
    option(RENUT_PIN_HOT_CODE "Switch: the render thread's hot functions pinned (tools/switch/renut_switch.ld)" OFF)
    if(RENUT_PIN_HOT_CODE)
        set(_renut_pin_ld "${CMAKE_CURRENT_SOURCE_DIR}/../tools/switch/renut_switch.ld")
        get_filename_component(_renut_pin_ld "${_renut_pin_ld}" ABSOLUTE)
        file(READ "${CMAKE_BINARY_DIR}/switch.specs" _renut_specs)
        string(REGEX REPLACE "-T [^ ]*switch\\.ld" "-T ${_renut_pin_ld}" _renut_specs_pinned "${_renut_specs}")
        if(_renut_specs_pinned STREQUAL _renut_specs AND NOT _renut_specs MATCHES "renut_switch\\.ld")
            message(FATAL_ERROR "RENUT_PIN_HOT_CODE: no switch.ld in ${CMAKE_BINARY_DIR}/switch.specs to replace")
        endif()
        file(WRITE "${CMAKE_BINARY_DIR}/switch.specs" "${_renut_specs_pinned}")
        set_property(TARGET renut APPEND PROPERTY LINK_DEPENDS "${_renut_pin_ld}")
    endif()
    # nfsmw-nx: no RENUT_SWITCH_BOLT block here (LLVM BOLT is not taken, docs/base-ports-traidos.txt).
    # RENUT_HOT_DATA (game-code batch 4, idea 259): the runtime's busy variables (app/config/hot_data.txt, made from a console
    # profile by tools/hot_data.py) side by side at the front of .data, by who uses them: the same variables and code, other
    # addresses. After the two steps above, on whatever script they chose. Names a build does not have are ignored.
    option(RENUT_HOT_DATA "Switch: the busy variables of app/config/hot_data.txt on cache lines of their own (exact)" ON)
    if(RENUT_HOT_DATA AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/config/hot_data.txt")
        find_package(Python3 COMPONENTS Interpreter QUIET)
        file(READ "${CMAKE_BINARY_DIR}/switch.specs" _renut_specs)
        string(REGEX MATCH "-T ([^ ]*\\.ld)" _renut_hot_match "${_renut_specs}")
        set(_renut_hot_in "${CMAKE_MATCH_1}")
        set(_renut_hot_out "${CMAKE_BINARY_DIR}/switch-hot.ld")
        # Port 1469 (host code round, 2026-12-27; idea 6675): the destructors of global objects, which nothing on the Switch ever
        # calls (tools/hot_data_ld.py says why), are not kept in the program. Not in a BOLT build, whose tools look for the list.
        option(RENUT_NO_FINI_ARRAY "Switch: leave out the destructors of global objects, which never run there (exact)" ON)
        set(_renut_hot_fini "")
        if(RENUT_NO_FINI_ARRAY AND NOT RENUT_SWITCH_BOLT)
            set(_renut_hot_fini --no-fini-array)
        endif()
        # Port 1562 (memory round 3, 2026-12-27): the functions the render thread runs in a frame (app/config/frame_code.txt, made by
        # tools/hot_code.py) side by side in .text: it asks for them in one burst after a long wait (backend/cold_start.h). The same
        # code, other addresses. Not in a BOLT or a pinned build, which lay the code out themselves.
        option(RENUT_FRAME_CODE "Switch: the render thread's functions of app/config/frame_code.txt together in .text (exact)" ON)
        set(_renut_hot_code "")
        if(RENUT_FRAME_CODE AND NOT RENUT_SWITCH_BOLT AND NOT RENUT_PIN_HOT_CODE AND
           EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/config/frame_code.txt")
            set(_renut_hot_code --code "${CMAKE_CURRENT_SOURCE_DIR}/config/frame_code.txt")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/config/frame_code.txt")
        endif()
        if(Python3_EXECUTABLE AND _renut_hot_in AND NOT _renut_hot_in STREQUAL _renut_hot_out)
            string(REPLACE "%:getenv(DEVKITPRO /libnx/switch.ld)" "${DEVKITPRO}/libnx/switch.ld" _renut_hot_in "${_renut_hot_in}")
            execute_process(
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../tools/hot_data_ld.py" --ld "${_renut_hot_in}"
                        --list "${CMAKE_CURRENT_SOURCE_DIR}/config/hot_data.txt" --out "${_renut_hot_out}" ${_renut_hot_fini}
                        ${_renut_hot_code}
                RESULT_VARIABLE _renut_hot_result OUTPUT_VARIABLE _renut_hot_text ERROR_VARIABLE _renut_hot_text
                OUTPUT_STRIP_TRAILING_WHITESPACE)
            if(NOT _renut_hot_result EQUAL 0)
                message(FATAL_ERROR "RENUT_HOT_DATA: ${_renut_hot_text}")
            endif()
            # Port 825 (tekken6-nx, 2026-12-14): a build folder with a space in its path ("S:/Proyectos/Tekken 6/...") split the
            # specs' -T argument and ld read "S:/Proyectos/Tekken" as a script. The link runs in the build folder, so such a
            # path is given by its name alone. RENUT_HOT_LD_BY_NAME=OFF: always the full path, as before. A path without a
            # space is never changed.
            option(RENUT_HOT_LD_BY_NAME "Switch: switch-hot.ld by name in switch.specs when the build folder's path has a space" ON)
            set(_renut_hot_ref "${_renut_hot_out}")
            if(RENUT_HOT_LD_BY_NAME AND _renut_hot_out MATCHES " ")
                set(_renut_hot_ref "switch-hot.ld")
            endif()
            # (2026-12-19, SASRT's sync: the MATCHES above overwrites CMAKE_MATCH_0 with " ", and the REPLACE then put
            # "-T switch-hot.ld" at every space of the specs: the link failed on a path with a space, port 825's own case.
            # The REGEX MATCH's own result, the whole "-T <path>.ld", is what goes.)
            string(REPLACE "${_renut_hot_match}" "-T ${_renut_hot_ref}" _renut_specs "${_renut_specs}")
            file(WRITE "${CMAKE_BINARY_DIR}/switch.specs" "${_renut_specs}")
            set_property(TARGET renut APPEND PROPERTY LINK_DEPENDS "${_renut_hot_out}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/config/hot_data.txt")
            message(STATUS "${_renut_hot_text} (RENUT_HOT_DATA)")
        else()
            message(STATUS "RENUT_HOT_DATA: no Python or no linker script in switch.specs, the variables stay where they are")
        endif()
    endif()
    # katamari-nx (2026-11-02, the user: only these settings in the toml, the rest hardcoded; sa2-nx's design): the fixed
    # settings compiled in (src/renut_app.h BuiltInConfig), and the player's katamari.toml, written next to the NRO when
    # it is missing (DefaultConfigFile). KATAMARI_BUILTIN_CONFIG=OFF: test builds that read a full renut.toml.
    option(KATAMARI_BUILTIN_CONFIG "Switch: the fixed settings compiled in, the player's options in katamari.toml" ON)
    if(KATAMARI_BUILTIN_CONFIG)
        # ssasr-nx (2026-11-28; port 394): both files parsed here as the runtime will (strict TOML: Python's tomllib). The
        # runtime loads the fixed settings before its log is up, so a file it refuses (a key set twice, say) is refused
        # without a word and the build runs on the code's defaults: ssasr-nx's defaults toml set one key twice for three
        # days and no build in that time had its 219 fixed settings. RENUT_TOML_CHECK=OFF skips it; no Python 3.11+
        # (no tomllib) skips it with a message.
        option(RENUT_TOML_CHECK "Parse the fixed and player tomls at configure time; stop on an invalid one" ON)
        if(RENUT_TOML_CHECK)
            find_package(Python3 COMPONENTS Interpreter QUIET)
            if(NOT Python3_EXECUTABLE)
                message(STATUS "RENUT_TOML_CHECK: no Python 3 found, the tomls are not checked")
            else()
                foreach(_renut_toml katamari_switch_defaults.toml katamari_switch.toml)
                    execute_process(
                        COMMAND "${Python3_EXECUTABLE}" -c "import sys, tomllib; tomllib.load(open(sys.argv[1], 'rb'))"
                                "${CMAKE_CURRENT_SOURCE_DIR}/${_renut_toml}"
                        RESULT_VARIABLE _renut_toml_result ERROR_VARIABLE _renut_toml_error)
                    if(_renut_toml_result EQUAL 0)
                        continue()
                    elseif(_renut_toml_error MATCHES "No module named 'tomllib'")
                        message(STATUS "RENUT_TOML_CHECK: Python ${Python3_VERSION} has no tomllib (3.11+), not checked")
                        break()
                    else()
                        message(FATAL_ERROR "app/${_renut_toml} is not valid TOML (the runtime would ignore all of it):\n"
                                            "${_renut_toml_error}")
                    endif()
                endforeach()
            endif()
        endif()
        file(READ "${CMAKE_CURRENT_SOURCE_DIR}/katamari_switch_defaults.toml" KATAMARI_BUILTIN_TEXT)
        file(READ "${CMAKE_CURRENT_SOURCE_DIR}/katamari_switch.toml" KATAMARI_PLAYER_TEXT)
        configure_file("${CMAKE_CURRENT_SOURCE_DIR}/src/katamari_builtin_config.h.in"
                       "${CMAKE_CURRENT_BINARY_DIR}/builtin_config/katamari_builtin_config.h" @ONLY)
        target_include_directories(renut PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/builtin_config")
        target_compile_definitions(renut PRIVATE KATAMARI_BUILTIN_CONFIG=1)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                     "${CMAKE_CURRENT_SOURCE_DIR}/katamari_switch_defaults.toml"
                     "${CMAKE_CURRENT_SOURCE_DIR}/katamari_switch.toml")
    endif()
    set(RENUT_ICON "${CMAKE_CURRENT_SOURCE_DIR}/../tools/switch/icon/nfsmw_icon.jpg")
    set(RENUT_ICON_ARG)
    if(EXISTS "${RENUT_ICON}")
        set(RENUT_ICON_ARG ICON "${RENUT_ICON}")
    endif()
    # katamari-nx (2026-11-02): author ChanseyIsTheBest, the user's icon (the cover art).
    # 2026-11-05: version 1.0.1, the game's memory and the NRO's code on 2 MB blocks, and the boot's cvars.
    # 2026-11-24 : version 1.0.2, the H.265 / Opus / LZ4-ZXC media, the installer's VFS
    # index, the DLC read in place and the collection screen's tile fix.
    # 2026-12-14: version 1.0.3, the same settings as 1.0.2 on the base's ports up to 765, trained anew.
    # 2026-12-29: version 1.0.4, the base's ports up to 2080; no MSAA and CMAA2 by default, handheld and docked.
    rexglue_switch_add_nro(renut
        NAME "${RENUT_GAME_NAME}"  # port 193: set once, above
        AUTHOR "StevensND"
        VERSION "${NFSMW_VERSION}"
        ${RENUT_ICON_ARG})
endif()

# PC: line tables (CodeView) and a PDB, so the sampling profiler's addresses (nfsmw_perfil_pc) and crashes can be
# named with llvm-symbolizer. Debug info only: the generated code is the same.
if(WIN32)
    target_compile_options(renut PRIVATE -gline-tables-only -gcodeview)
    target_link_options(renut PRIVATE "LINKER:/DEBUG:FULL")
    # tabletennis-nx (2026-12-11): the renderer's library too, so a render-thread crash names its line.
    if(TARGET banjo_renut_gpu)
        target_compile_options(banjo_renut_gpu PRIVATE -gline-tables-only -gcodeview)
    endif()
endif()

if(REXGLUE_PLATFORM_SWITCH AND NOT BANJO_SWITCH_DIAG_CENSUS)  # banjo-nx (2026-11-20), see the option above
    if(NOT BANJO_SWITCH_DIAG_CENSUS_RENDERER AND TARGET banjo_renut_gpu)  # pgr4-nx (2026-12-10), see that option; port 1057: no target with BANJO_RENUT_RENDERER=OFF
        target_compile_definitions(banjo_renut_gpu PRIVATE RENUT_DIAG_CENSUS_OFF)
    endif()
    target_compile_definitions(renut PRIVATE RENUT_DIAG_CENSUS_OFF)
endif()

if(REXGLUE_PLATFORM_SWITCH AND BANJO_SWITCH_RENUT_DEBUG_INFO)
    foreach(_renut_debug_target banjo_renut_gpu plume)
        if(TARGET ${_renut_debug_target})
            target_compile_options(${_renut_debug_target} PRIVATE -g)
        endif()
    endforeach()
    target_link_options(renut PRIVATE -g)  # LTO: the link writes the late debug info of the units compiled with -g
endif()

if(REXGLUE_PLATFORM_SWITCH AND BANJO_SWITCH_GAME_LINES)
    if(TARGET renut_recomp)
        target_compile_options(renut_recomp PRIVATE -g1)
    endif()
    target_compile_options(renut PRIVATE -g1)      # the copies (src/cpu/hot) are sources of the program itself
    target_link_options(renut PRIVATE -g1)         # LTO: the link writes the line tables
endif()

if(REXGLUE_PLATFORM_SWITCH AND BANJO_SWITCH_RENDERER_LINES)
    set_source_files_properties(src/me/me_native_system.cpp src/me/masseffect/masseffect_native_draws.cpp
        src/me/masseffect/masseffect_native_targets.cpp PROPERTIES COMPILE_OPTIONS "-g1")
endif()

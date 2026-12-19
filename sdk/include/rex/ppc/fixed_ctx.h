/**
 * @file        ppc/fixed_ctx.h
 * @brief       The guest registers' address in a register of its own (Switch; game-code idea 267)
 *
 * Every recompiled function gets the PPCContext as its first argument, keeps it in a register over its calls (so it saves that register
 * first and loads it again at its end) and hands it to the next function. In x27 for good there is nothing to hand over, to keep or to
 * save. x27 is a register every function has to leave as it was (the AArch64 calling convention), so host code the game calls does not
 * disturb it; the game's own files (REX_GUEST_TU: tools/fixed_ctx.py, banjo_hot_prelude.h) reserve it with the declaration below.
 *
 * Host code that calls the game may use x27 itself, or call with another PPCContext, so it goes through RexGuestCall (func.h), which
 * sets x27 and puts the old one back: REX_EXTERN does that by itself in host files, and rex::ppc::CallGuest for a function's address.
 * RENUT_FIXED_CTX_CHECK (CMake) compares x27 with the argument in every function and stops with the two names where they differ.
 *
 * NO __restrict, neither on this register nor on a PPCContext argument in a file that declares it: a function that has the registers as a
 * restricted argument (a hand native, a hook) and gets a game function inlined sees them twice, and GCC takes the two for different memory:
 * a value written through one is not read again through the other (the demos of Beautiful Katamari ended in a wild address).
 * cpu/banjo_hot_guest.h makes __restrict mean nothing in those files for that reason.
 *
 * NEVER include this header from a precompiled one: GCC 16 restores the variable from there but not that its register is taken, and uses x27
 * for other values in the functions that need many registers (126 of Beautiful Katamari's, 2026-12-14; a wrong PPCContext somewhere deep in
 * the game). rex/ppc/fixed_ctx_on.h includes it, which the generated files' own headers do last. tools/fixed_ctx_check.py looks through a
 * linked program for it. A link with -flto needs -ffixed-x27 ("global register variable follows a function definition" without it).
 */
#pragma once

#if defined(RENUT_FIXED_CTX) && defined(__SWITCH__) && defined(__aarch64__) && defined(__GNUC__) && !defined(__clang__)
#define REX_FIXED_CTX 1
struct PPCContext;
register PPCContext* rex_ctx_reg asm("x27");
#endif

#if defined(REX_FIXED_CTX) && defined(RENUT_FIXED_CTX_CHECK)
extern "C" [[noreturn]] void RexCtxMismatch(const char* function, const void* argument, const void* fixed, const void* caller);
#define REX_CTX_CHECK(c)                                                                                             \
  do {                                                                                                               \
    if (&(c) != rex_ctx_reg) [[unlikely]] RexCtxMismatch(__func__, &(c), rex_ctx_reg, __builtin_return_address(0)); \
  } while (0)
#else
#define REX_CTX_CHECK(c) ((void)0)
#endif

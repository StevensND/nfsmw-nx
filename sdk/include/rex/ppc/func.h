/**
 * @file        ppc/func.h
 * @brief       Recompiled PPC function signature, mapping table, and definition macros
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @remarks     Split out of rex/ppc/context.h so callers that only need the
 *              PPCFunc type do not pull in PPCContext and its SIMD headers.
 */

#pragma once

#include <cstddef>
#include <cstdint>

//=============================================================================
// PPCFunc Type Definition
//=============================================================================
// Function signature for recompiled PPC functions.
// All recompiled functions take a context reference and memory base pointer.

// Forward declaration of the PPC execution context
struct PPCContext;

// Function signature for recompiled PPC functions
using PPCFunc = void(PPCContext& ctx, uint8_t* base);

namespace rex::runtime {
PPCFunc* ResolveIndirectFunction(uint32_t guest_address);
}  // namespace rex::runtime

//=============================================================================
// PPC Function Macros
//=============================================================================

#define REX_JOIN(x, y) x##y
#define REX_XSTRINGIFY(x) #x
#define REX_STRINGIFY(x) REX_XSTRINGIFY(x)
// REX_FUNC is the bare signature; the declaring site supplies linkage, either
// by writing extern "C" itself or by using REX_EXTERN.
#ifndef REX_CTX_NAME
#define REX_CTX_NAME ctx  // (the first argument's name; rex/ppc/fixed_ctx_on.h changes it in the generated code)
#endif
#define REX_FUNC(x) void x([[maybe_unused]] PPCContext& __restrict REX_CTX_NAME, uint8_t* base)

// Game-code idea 267 (2026-12-14; rex/ppc/fixed_ctx.h): on the Switch the generated code finds the PPCContext in x27, so host code
// enters it through RexGuestCall (sdk/src/core/fixed_ctx_switch.cpp), which sets x27 and puts the old one back. In a host file REX_EXTERN's
// name is an object that does that when it is called, so `__imp__sub_X(ctx, base)` in a hook stays as it is; its address (and it itself where a
// function is asked for) is the function's. Nothing refers to the object: its symbol does not exist.
#if defined(RENUT_FIXED_CTX) && defined(__SWITCH__) && defined(__aarch64__) && defined(__GNUC__) && !defined(__clang__)
extern "C" void RexGuestCall(PPCContext& ctx, uint8_t* base, PPCFunc* function);
template <PPCFunc* F>
struct RexGuestFunction {
  [[gnu::always_inline]] void operator()(PPCContext& ctx, uint8_t* base) const { RexGuestCall(ctx, base, F); }
  [[gnu::always_inline]] constexpr PPCFunc* operator&() const { return F; }
  [[gnu::always_inline]] constexpr operator PPCFunc&() const { return *F; }
};
#if defined(REX_GUEST_TU)  // the generated code and its copies: a plain call
#define REX_EXTERN(x) extern "C" REX_FUNC(x)
#else
#define REX_EXTERN(x)                                                                                     \
  extern "C" void x##_rex_guest(PPCContext& __restrict, uint8_t*) __asm__(REX_XSTRINGIFY(x));             \
  extern const RexGuestFunction<&x##_rex_guest> x __asm__("rex_guest_object_" REX_XSTRINGIFY(x))
#endif
#else
#define REX_EXTERN(x) extern "C" REX_FUNC(x)
#endif
namespace rex::ppc {
// Calls a guest function by its address from host code.
[[gnu::always_inline]] inline void CallGuest(PPCFunc* function, PPCContext& ctx, uint8_t* base) {
#if defined(RENUT_FIXED_CTX) && defined(__SWITCH__) && defined(__aarch64__) && defined(__GNUC__) && !defined(__clang__)
  RexGuestCall(ctx, base, function);
#else
  function(ctx, base);
#endif
}
}  // namespace rex::ppc

// Port 469 (2026-12-01; upstream ReXGlue SDK v0.12's 55dd9b0b56): a guaranteed tail call (tools/tail_calls.py writes
// `REX_MUSTTAIL return sub_X(ctx, base);` for a guest call in tail position). -DREX_MUSTTAIL_OFF: a plain return of the
// call, which the compilers make a tail call where they can.
#if defined(REX_MUSTTAIL_OFF)
#define REX_MUSTTAIL
#elif defined(__clang__)
#define REX_MUSTTAIL [[clang::musttail]]
#elif defined(__GNUC__) && __GNUC__ >= 15
#define REX_MUSTTAIL [[gnu::musttail]]
#else
#define REX_MUSTTAIL
#endif

//=============================================================================
// Function Mapping
//=============================================================================

struct PPCFuncMapping {
  size_t guest;
  PPCFunc* host;
};

extern PPCFuncMapping PPCFuncMappings[];

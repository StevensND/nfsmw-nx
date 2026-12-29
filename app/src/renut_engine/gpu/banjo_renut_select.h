// banjo-nx (2026-10-16): two renderers in one NRO. `banjo_renderer` chooses at boot:
//   "native": banjo-nx's own native renderer (app/src/me), the default and the exact reference;
//   "renut":  Renut's Direct3D-level renderer (github.com/masterspike52/reNut, imported by tools/renut_gpu_import.py
//             into app/src/renut_engine/gpu), which runs N&B's Direct3D natively through plume: no PM4, no EDRAM tiles.
// Every hook of either renderer is always linked; each runs its renderer's code only when that renderer is chosen and
// the game's original function otherwise. At the addresses both hook (banjo_shared_hooks.h) banjo-nx's hook calls
// Renut's side, renut_native_sub_X, when Renut's renderer is chosen.
#pragma once

#include <cstddef>
#include <cstdint>

#include <rex/hook.h>
#include <rex/ppc.h>

namespace banjo::renut_gpu {

// banjo_renderer == "renut", read once (the choice holds for the session). banjo-nx (2026-10-19): inline, a byte load
// after the first call (every Direct3D hook asks).
namespace detail {
extern int8_t g_active;  // 1 renut, -1 not, 0 not read yet
[[gnu::cold]] bool LatchActive();
}  // namespace detail
#if BANJO_SWITCH_NO_VULKAN
// Port 1491 (host code round, 2026-12-27): a Switch build without the Vulkan driver has no other renderer (LatchActive
// answers true whatever banjo_renderer says), so the answer is a constant: no load and test in any hook, no way back to
// the game's own Direct3D in them, and the native Vulkan renderer (app/src/me) is not linked. ConfigureRuntime
// (app_integration.cpp, from the app's OnPreSetup) still says it when banjo_renderer asks for another.
constexpr bool Active() { return true; }
constexpr bool ActiveNow() { return true; }
#else
// Port 1400 (host code round, 2026-12-27): the usual answer (chosen, read before) is one test, the first read out of the way.
inline bool Active() {
  const int8_t a = detail::g_active;
  if (a > 0) [[likely]]
    return true;
  return a == 0 && detail::LatchActive();
}
// The same without the first read: a hook's own test (what it runs when this says no reads the choice, RunInactiveHook).
[[gnu::always_inline]] inline bool ActiveNow() {
  return detail::g_active > 0;
}
#endif

// fable2-nx (2026-11-25, the emulated GPU's refresh rate of 0 and the game stopping after the intro): with Renut's
// renderer not chosen a hook calls the game's original (__imp__sub_X). The generated originals of hooked functions do
// not save and restore the non-volatile registers (the __savegprlr / __restgprlr calls are left out, their callers
// keep them), yet the generated caller of a hooked function reads them back after the call as the hook left them. So
// the original's own use of r14-r31 / f14-f31 leaked into its caller: CDevice::Initialize (sub_82BA0220) left r29 = 16
// in sub_82B69978, which then copied the refresh rate from 16 + 20 instead of XGetVideoMode's answer. The fallback
// keeps them, as the PowerPC ABI promises a caller.
struct PreservedNonVolatiles {
  PPCContext& ctx;
  PPCRegister gpr[18];
  PPCRegister fpr[18];
  explicit PreservedNonVolatiles(PPCContext& c) : ctx(c) {
    const PPCRegister* g = &ctx.r14;
    const PPCRegister* f = &ctx.f14;
    for (int i = 0; i < 18; ++i) {
      gpr[i] = g[i];
      fpr[i] = f[i];
    }
  }
  ~PreservedNonVolatiles() {
    PPCRegister* g = &ctx.r14;
    PPCRegister* f = &ctx.f14;
    for (int i = 0; i < 18; ++i) {
      g[i] = gpr[i];
      f[i] = fpr[i];
    }
  }
};
static_assert(offsetof(PPCContext, r31) - offsetof(PPCContext, r14) == 17 * sizeof(PPCRegister));
static_assert(offsetof(PPCContext, f31) - offsetof(PPCContext, f14) == 17 * sizeof(PPCRegister));

#if defined(RENUT_HOOK_BISECT)
// Port 746: whether the keys renut_hooks_off / renut_hooks_only leave this hook on (banjo_renut_select.cpp).
bool HookEnabled(const char *name);
#endif

// Port 1400 (host code round, 2026-12-27): what a hook does when it does not run Renut's function, one function for all of
// them (each of 370 hooks had its own copy of PreservedNonVolatiles' 36 copied registers and the first read's call: 550 bytes
// and a frame of 368 bytes at every entry). The first call of the session: the choice is read, and the hook starts again if
// it is Renut's renderer; else the game's own function, with the registers its caller keeps kept.
[[gnu::cold]] void RunInactiveHook(PPCContext& ctx, uint8_t* base, PPCFunc* hook, PPCFunc* original);

// Port 1400: a hook's short way, for the calls that are nearly all of them (gpu/d3d/hooks/state.cpp). Run says whether it did
// the call; it is asked before anything else, so its own test has to stand for ActiveNow() too. No short way: nothing.
template <auto Function>
struct QuickHook {
  static constexpr bool kHas = false;
  static bool Run(PPCContext&, uint8_t*) { return false; }
};

}  // namespace banjo::renut_gpu

// katamari-nx (2026-10-30): Renut's hooks are written at N&B's addresses. Until each is moved to Beautiful Katamari's
// function (docs/katamari-notes.md, "Renut's renderer at Katamari's addresses"), KATAMARI_RENUT_HOOKS = 0 compiles the
// handlers but overrides no guest function: an N&B address is an unrelated function in this game.
#ifndef KATAMARI_RENUT_HOOKS
#define KATAMARI_RENUT_HOOKS 0
#endif
// katamari-nx: a hook tools/renut_hook_remap_katamari.py could not place in this game (no counterpart in XDK 2.0.5632,
// or not proven): the handler compiles, nothing is registered.
#define BANJO_RENUT_UNHOOKED_HOOK(subroutine, function) \
  [[maybe_unused]] static constexpr auto banjo_renut_unhooked_##subroutine = &function;
#define BANJO_RENUT_UNHOOKED_HOOK_SHARED(subroutine, function) BANJO_RENUT_UNHOOKED_HOOK(subroutine, function)
#define BANJO_RENUT_UNHOOKED_HOOK_RAW(subroutine) \
  [[maybe_unused]] static void banjo_renut_raw_##subroutine([[maybe_unused]] PPCContext& __restrict ctx, uint8_t* base)
#define BANJO_RENUT_UNHOOKED_HOOK_RAW_SHARED(subroutine) BANJO_RENUT_UNHOOKED_HOOK_RAW(subroutine)
#if !KATAMARI_RENUT_HOOKS
#define BANJO_RENUT_HOOK(subroutine, function) \
  [[maybe_unused]] static constexpr auto banjo_renut_unhooked_##subroutine = &function;
#define BANJO_RENUT_HOOK_RAW(subroutine) \
  [[maybe_unused]] static void banjo_renut_raw_##subroutine([[maybe_unused]] PPCContext& __restrict ctx, uint8_t* base)
#else
// Port 746 (the idea is Project G.E.C.K.'s; written anew): which hook breaks a new game. A build with RENUT_HOOK_BISECT
// (CMake, OFF) reads renut_hooks_off and renut_hooks_only ("sub_XXXXXXXX,sub_YYYYYYYY"): a hook named in the first, or
// not in the second when that is set, runs the game's own function. Nothing of it is in any other build.
#if defined(RENUT_HOOK_BISECT)
#define BANJO_RENUT_HOOK_RUNS(subroutine)                                              \
  ([] {                                                                                \
    static const bool on = ::banjo::renut_gpu::HookEnabled(#subroutine);               \
    return on;                                                                         \
  }() && ::banjo::renut_gpu::ActiveNow())
#define BANJO_RENUT_HOOK_QUICK(function)
#else
#define BANJO_RENUT_HOOK_RUNS(subroutine) (::banjo::renut_gpu::ActiveNow())
#define BANJO_RENUT_HOOK_QUICK(function)                                               \
  if (::banjo::renut_gpu::QuickHook<function>::kHas &&                                 \
      ::banjo::renut_gpu::QuickHook<function>::Run(ctx, base)) [[likely]]              \
    return;
#endif
// Renut's hook at an address banjo-nx does not hook.
#define BANJO_RENUT_HOOK(subroutine, function)                                         \
  REX_EXTERN(__imp__##subroutine);                                                     \
  extern "C" REX_FUNC(subroutine) {                                                    \
    BANJO_RENUT_HOOK_QUICK(function)                                                   \
    if (BANJO_RENUT_HOOK_RUNS(subroutine)) {                                           \
      ::rex::ppc::HostToGuestFunction<function>(ctx, base);                            \
      return;                                                                          \
    }                                                                                  \
    ::banjo::renut_gpu::RunInactiveHook(ctx, base, &subroutine, &__imp__##subroutine); \
  }

// Renut's hook at an address banjo-nx hooks too: its side only, for banjo-nx's hook to call.
#define BANJO_RENUT_HOOK_SHARED(subroutine, function)                                  \
  extern "C" void renut_native_##subroutine(PPCContext& ctx, uint8_t* base) {          \
    ::rex::ppc::HostToGuestFunction<function>(ctx, base);                              \
  }

// Renut's raw hooks (the body follows the macro, as after REX_HOOK_RAW).
#define BANJO_RENUT_HOOK_RAW(subroutine)                                               \
  REX_EXTERN(__imp__##subroutine);                                                     \
  static void banjo_renut_raw_##subroutine(PPCContext& ctx, uint8_t* base);            \
  extern "C" REX_FUNC(subroutine) {                                                    \
    if (BANJO_RENUT_HOOK_RUNS(subroutine)) {                                           \
      banjo_renut_raw_##subroutine(ctx, base);                                         \
      return;                                                                          \
    }                                                                                  \
    ::banjo::renut_gpu::RunInactiveHook(ctx, base, &subroutine, &__imp__##subroutine); \
  }                                                                                    \
  static void banjo_renut_raw_##subroutine([[maybe_unused]] PPCContext& __restrict ctx, uint8_t* base)
#endif  // KATAMARI_RENUT_HOOKS

#define BANJO_RENUT_HOOK_RAW_SHARED(subroutine) \
  extern "C" void renut_native_##subroutine([[maybe_unused]] PPCContext& __restrict ctx, uint8_t* base)

// For banjo-nx's own renderer hooks, first thing in their body: with Renut's renderer chosen, Renut's side at a shared
// address (BANJO_RENUT_YIELD_SHARED) or the game's original (BANJO_RENUT_YIELD), and nothing of banjo-nx's renderer.
#define BANJO_RENUT_YIELD_SHARED(subroutine)                                           \
  if (::banjo::renut_gpu::Active()) {                                                  \
    renut_native_##subroutine(ctx, base);                                              \
    return;                                                                            \
  }
#define BANJO_RENUT_YIELD(subroutine)                                                  \
  if (::banjo::renut_gpu::Active()) {                                                  \
    __imp__##subroutine(ctx, base);                                                    \
    return;                                                                            \
  }

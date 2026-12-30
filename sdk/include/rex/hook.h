/**
 * @file        hook.h
 * @brief       Hook authoring API: macros, typed imports, RAII helpers
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstring>
#include <tuple>
#include <type_traits>

#include <fmt/format.h>

#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/function.h>
#include <rex/system/kernel_state.h>
#include <rex/sys_counters.h>
#include <rex/system/thread_state.h>
#include <rex/types.h>

// PC builds count the calls of every export (rex/sys_counters.h, ExportCensus: which host functions a game calls
// most). Nothing on the Switch.
#if defined(__SWITCH__)
#define REX_EXPORT_CENSUS(name) ((void)0)
#else
#define REX_EXPORT_CENSUS(name)                                                                     \
  do {                                                                                              \
    static std::atomic<uint64_t>* const rex_export_count_ = ::rex::syscount::ExportCounter(name);   \
    rex_export_count_->fetch_add(1, std::memory_order_relaxed);                                     \
  } while (0)
#endif

//=============================================================================
// Hook Macros
//=============================================================================

// Hook a recompiled function with an auto-marshaled native C++ function.
// The native function uses plain types (u32, mapped_u32, etc.) and
// HostToGuestFunction handles register translation automatically.
#ifdef REXGLUE_ENABLE_PROFILING
#include <tracy/Tracy.hpp>
#define REX_HOOK(subroutine, function)                           \
  extern "C" REX_FUNC(subroutine) {                              \
    ZoneNamedN(___tracy_hook_zone, #subroutine, TracyIsStarted); \
    rex::ppc::HostToGuestFunction<function>(ctx, base);          \
  }
#else
#define REX_HOOK(subroutine, function)                  \
  extern "C" REX_FUNC(subroutine) {                     \
    REX_EXPORT_CENSUS(#subroutine);                     \
    rex::ppc::HostToGuestFunction<function>(ctx, base); \
  }
#endif

// Define a raw hook with direct ctx/base access.
#define REX_HOOK_RAW(name) extern "C" REX_FUNC(name)

// Stub: logs a warning when called.
// Port 468 (2026-12-01; upstream ReXGlue SDK v0.12, BSD-3-Clause, its ce511b35e7 and 15e5db88b4): once per stub, not at
// every call (a game calling a missing export every frame wrote and formatted the line each time), and a stub's return
// value evaluated once. -DREX_STUB_WARN_EVERY_CALL: a warning at every call, as before.
#if defined(REX_STUB_WARN_EVERY_CALL)
#define REX_STUB_FIRST_CALL() true
#else
#define REX_STUB_FIRST_CALL()                       \
  ([]() noexcept {                                  \
    static constinit ::std::atomic_flag seen_;      \
    return !seen_.test_and_set(::std::memory_order_relaxed); \
  }())
#endif

// Port 1460 (host code round, 2026-12-27; ideas 6600 and 6601): a stub is three instructions, the export's name and a jump to
// one shared function (252 bytes each before, 2,390 of them: about 600 KB of the Switch's program; every stub had its own
// once-flag, log level test, category guard, spdlog call by the name's length and unwinding). The flag stands in front of the name, so
// that one address says both. The same line at the same first call, r3 as before; a stub a game calls every frame reads
// its flag instead of an atomic exchange (a store) each time.
// Port 1926: StubName, whose name leaves "__imp__" out, is in rex/ppc/export_records.h, and an export's stub has it in its record.
namespace rex::ppc::detail {
// True at a stub's first call (REX_STUB_WARN_EVERY_CALL: at every call).
[[gnu::always_inline]] inline bool StubFirstCall([[maybe_unused]] std::atomic<bool>* seen) noexcept {
#if defined(REX_STUB_WARN_EVERY_CALL)
  return true;
#else
  return !seen->load(std::memory_order_relaxed) && !seen->exchange(true, std::memory_order_relaxed);
#endif
}

// The lines, by the text behind the name or the value returned.
[[gnu::cold, gnu::noinline]] inline void StubWarn(const std::atomic<bool>* seen, const char* text) {
  REXKRNL_WARN("{}{} STUB{}", StubPrefixOf(seen), StubNameOf(seen), text);
}
[[gnu::cold, gnu::noinline]] inline void StubWarnValue(const std::atomic<bool>* seen, uint32_t value) {
  REXKRNL_WARN("{}{} STUB - returning {:#x}", StubPrefixOf(seen), StubNameOf(seen), value);
}

[[gnu::noinline]] inline void StubCalled(std::atomic<bool>* seen) {
  if (StubFirstCall(seen)) [[unlikely]]
    StubWarn(seen, "");
}
}  // namespace rex::ppc::detail

#define REX_STUB_NAME(subroutine)                                                              \
  [[gnu::aligned(1)]] static constinit ::rex::ppc::detail::StubName<::rex::ppc::detail::StubLength(#subroutine)> \
      rex_stub_name_##subroutine{#subroutine}

// The stubs' functions; `stub` is the StubName.
#define REX_STUB_BODY(subroutine, stub)                                  \
  extern "C" REX_FUNC(subroutine) {                                      \
    (void)base;                                                          \
    ::rex::ppc::detail::StubCalled(&stub.seen);                          \
  }

#define REX_STUB_LOG_BODY(subroutine, stub, msg)                         \
  extern "C" REX_FUNC(subroutine) {                                      \
    (void)base;                                                          \
    if (::rex::ppc::detail::StubFirstCall(&stub.seen)) [[unlikely]]      \
      ::rex::ppc::detail::StubWarn(&stub.seen, " - " msg);               \
  }

#define REX_STUB_RETURN_BODY(subroutine, stub, value)                                      \
  extern "C" REX_FUNC(subroutine) {                                                        \
    (void)base;                                                                            \
    const auto rex_stub_value_ = (value);                                                  \
    if (::rex::ppc::detail::StubFirstCall(&stub.seen)) [[unlikely]]                        \
      ::rex::ppc::detail::StubWarnValue(&stub.seen, static_cast<uint32_t>(rex_stub_value_)); \
    ctx.r3.u64 = rex_stub_value_;                                                          \
  }

#define REX_STUB(subroutine) \
  REX_STUB_NAME(subroutine); \
  REX_STUB_BODY(subroutine, rex_stub_name_##subroutine)

#define REX_STUB_LOG(subroutine, msg) \
  REX_STUB_NAME(subroutine);          \
  REX_STUB_LOG_BODY(subroutine, rex_stub_name_##subroutine, msg)

#define REX_STUB_RETURN(subroutine, value) \
  REX_STUB_NAME(subroutine);               \
  REX_STUB_RETURN_BODY(subroutine, rex_stub_name_##subroutine, value)

// Export: hook + register for kernel ordinal lookup. Port 1926: on the Switch a record (rex/ppc/export_records.h), elsewhere a constructor.
#if REX_EXPORT_RECORDS
#define REX_EXPORT_RECORD(name)                                                                                          \
  [[gnu::section("rex_exports"), gnu::used, gnu::aligned(8)]] static constinit ::rex::ppc::detail::ExportRecord<::PPCFunc, \
      ::rex::ppc::detail::StubLength(#name)> rex_export_##name{&name, {#name}}
#define REX_EXPORT_REGISTER(name) REX_EXPORT_RECORD(name);
// In front of a stub's function, whose StubName is the record's.
#define REX_EXPORT_STUB_NAME(name) \
  extern "C" REX_FUNC(name);       \
  REX_EXPORT_RECORD(name)
#define REX_EXPORT_STUB_OF(name) rex_export_##name.stub
#define REX_EXPORT_STUB_REGISTER(name)
#else
#define REX_EXPORT_REGISTER(name) static rex::ppc::detail::PPCFuncRegistrar _ppc_reg_##name(#name, &name);
#define REX_EXPORT_STUB_NAME(name) REX_STUB_NAME(name)
#define REX_EXPORT_STUB_OF(name) rex_stub_name_##name
#define REX_EXPORT_STUB_REGISTER(name) REX_EXPORT_REGISTER(name)
#endif

#define REX_EXPORT(name, function) \
  REX_HOOK(name, function)         \
  REX_EXPORT_REGISTER(name)

#define REX_EXPORT_STUB(name)                       \
  REX_EXPORT_STUB_NAME(name);                       \
  REX_STUB_BODY(name, REX_EXPORT_STUB_OF(name))     \
  REX_EXPORT_STUB_REGISTER(name)

#define REX_EXPORT_STUB_RETURN(name, retval)                      \
  REX_EXPORT_STUB_NAME(name);                                     \
  REX_STUB_RETURN_BODY(name, REX_EXPORT_STUB_OF(name), retval)    \
  REX_EXPORT_STUB_REGISTER(name)

// Port 582: a stub that returns `retval` while `on` (read at its first call: a key), else leaves r3 as REX_STUB does.
#define REX_EXPORT_STUB_RETURN_IF(name, on, retval)                                          \
  REX_EXPORT_STUB_NAME(name);                                                                \
  extern "C" REX_FUNC(name) {                                                                \
    (void)base;                                                                              \
    static const bool rex_stub_on_ = (on);                                                   \
    if (::rex::ppc::detail::StubFirstCall(&REX_EXPORT_STUB_OF(name).seen)) [[unlikely]]      \
      ::rex::ppc::detail::StubWarn(&REX_EXPORT_STUB_OF(name).seen,                           \
                                   rex_stub_on_ ? " - the console's answer" : "");           \
    if (rex_stub_on_)                                                                        \
      ctx.r3.u64 = static_cast<uint32_t>(retval);                                            \
  }                                                                                          \
  REX_EXPORT_STUB_REGISTER(name)

namespace rex {

//=============================================================================
// CallFrame - Lightweight isolated calling context
//=============================================================================
// For side calls that must not disturb the outer hook's register state.
// Stack-allocated, NOT zero-initialized. Only copies the registers a callee
// actually needs from the parent context.

struct CallFrame {
  PPCContext ctx;
  PPCContext& parent_;

  explicit CallFrame(PPCContext& parent) : parent_(parent) {
    ctx.r1 = parent.r1;
    ctx.r13 = parent.r13;
    ctx.fpscr = parent.fpscr;
  }

  ~CallFrame() { parent_.fpscr = ctx.fpscr; }

  operator PPCContext&() { return ctx; }

  CallFrame(const CallFrame&) = delete;
  CallFrame& operator=(const CallFrame&) = delete;
};

}  // namespace rex

namespace rex::ppc {

//=============================================================================
// ImportFunction - Zero-overhead typed callable for recompiled functions
//=============================================================================

template <typename S>
struct ImportFunction;

template <typename R, typename... Args>
struct ImportFunction<R(Args...)> {
  PPCFunc& fn;

  R operator()(PPCContext& ctx, uint8_t* base, Args... args) const {
    auto tpl = std::make_tuple(args...);
    _translate_args_to_guest(ctx, base, tpl);
    CallGuest(&fn, ctx, base);  // (game-code idea 267: rex/ppc/fixed_ctx.h)
    if constexpr (std::is_void_v<R>) {
      return;
    } else if constexpr (is_precise_v<R>) {
      return static_cast<R>(ctx.f1.f64);
    } else {
      return static_cast<R>(ctx.r3.u64);
    }
  }

  R operator()(rex::CallFrame& frame, uint8_t* base, Args... args) const {
    return (*this)(frame.ctx, base, args...);
  }

  /// Auto-isolating call: retrieves ctx/base internally, creates isolated
  /// context with 0x70 frame, calls function, returns result.
  R operator()(Args... args) const {
    auto* ts = rex::runtime::ThreadState::Get();
    PPCContext* parentCtx = ts->context();

    auto* ks = rex::system::kernel_state();
    uint8_t* base = ks->memory()->virtual_membase();

    PPCContext ctx{};
    ctx.r1 = parentCtx->r1;
    ctx.r1.u32 -= 0x70;
    ctx.r13 = parentCtx->r13;
    ctx.fpscr = parentCtx->fpscr;

    auto tpl = std::make_tuple(args...);
    _translate_args_to_guest(ctx, base, tpl);
    CallGuest(&fn, ctx, base);  // (game-code idea 267: rex/ppc/fixed_ctx.h)

    parentCtx->fpscr = ctx.fpscr;

    if constexpr (std::is_void_v<R>) {
      return;
    } else if constexpr (is_precise_v<R>) {
      return static_cast<R>(ctx.f1.f64);
    } else {
      return static_cast<R>(ctx.r3.u64);
    }
  }
};

}  // namespace rex::ppc

namespace rex {

//=============================================================================
// StackFrame - RAII guest stack allocation
//=============================================================================

class [[deprecated("Use rex::ppc::stack_push / stack_guard instead")]] StackFrame {
  PPCContext& ctx_;
  u32 size_;

 public:
  explicit StackFrame(PPCContext& ctx, u32 size) : ctx_(ctx), size_(size) { ctx_.r1.u32 -= size; }

  ~StackFrame() { ctx_.r1.u32 += size_; }

  u32 addr() const { return ctx_.r1.u32; }
  u32 addr(u32 offset) const { return ctx_.r1.u32 + offset; }

  void write_string(u32 offset, const char* str, u8* base) const {
    std::memcpy(rex::memory::GuestPtr(base, addr(offset)), str, std::strlen(str) + 1);
  }

  void write(u32 offset, const void* data, size_t len, u8* base) const {
    std::memcpy(rex::memory::GuestPtr(base, addr(offset)), data, len);
  }

  template <typename... A>
  size_t write_fmt(u32 offset, u8* base, fmt::format_string<A...> fmtstr, A&&... args) const {
    char* dst = rex::memory::GuestPtr<char*>(base, addr(offset));
    auto result = fmt::format_to_n(dst, size_ - offset - 1, fmtstr, std::forward<A>(args)...);
    *result.out = '\0';
    return result.size;
  }

  StackFrame(const StackFrame&) = delete;
  StackFrame& operator=(const StackFrame&) = delete;
};

}  // namespace rex

//=============================================================================
// REX_IMPORT - Typed callable import of a recompiled function
//=============================================================================
// Three explicit arguments, no hidden prefix transformations:
//   symbol:   the exact linker symbol to reference
//   callable: the name of the typed callable variable
//   sig:      the function signature (e.g. u32(u32, u32))
//
// The callable is internal-linkage on purpose: on ELF, a namespace-scope C++
// variable is not name-mangled, so an external-linkage callable named after a
// guest function would collide with the generated weak function alias and
// hijack its function table entry (MSVC decorates variables, hiding the bug).

#define REX_IMPORT(symbol, callable, sig)                          \
  REX_EXTERN(symbol);                                              \
  [[maybe_unused]] static rex::ppc::ImportFunction<sig> callable { \
    symbol                                                         \
  }

//=============================================================================
// Legacy Compat Aliases
//=============================================================================

#define XBOXKRNL_EXPORT(n, f) REX_EXPORT(n, f)
#define XBOXKRNL_EXPORT_STUB(n) REX_EXPORT_STUB(n)
#define XAM_EXPORT(n, f) REX_EXPORT(n, f)
#define XAM_EXPORT_STUB(n) REX_EXPORT_STUB(n)
#define REXCRT_EXPORT(n, f) REX_HOOK(n, f)
#define REXCRT_EXPORT_STUB(n) REX_STUB(n)

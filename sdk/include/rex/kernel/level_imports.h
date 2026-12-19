/**
 * renut-ultimate (2026-12-14; batch 4 of docs/game-code-ideas.md, idea 261): the two interrupt-level changes every spin lock of a
 * game is wrapped in, as code at the call sites of the machine copies (tools/tiny_calls.py, LEVELS): one byte of the caller's own
 * PCR read and written, less code than the call of the import was. The same load and stores as KeRaiseIrqlToDpcLevel_raw and
 * KfLowerIrql_raw (xboxkrnl_threading.cpp, which checks the layout). Tried and dropped: the critical sections and the spin
 * locks themselves at their call sites (a quarter to half a per cent more code for calls too rare to show).
 */
#pragma once

#include <cstdint>

#include <rex/memory.h>
#include <rex/ppc/context.h>

namespace rex::kernel::levels {

inline constexpr uint32_t kPcrIrql = 0x18;  // X_KPCR::current_irql
inline constexpr uint8_t kDispatchLevel = 2;

[[gnu::always_inline]] inline void RaiseToDispatch(PPCContext& ctx, uint8_t* base) {
  uint8_t* const irql = rex::memory::GuestPtr<uint8_t*>(base, ctx.r13.u32 + kPcrIrql);
  const uint8_t old = *irql;
  *irql = kDispatchLevel;
  ctx.r3.u64 = old;
}

[[gnu::always_inline]] inline void Lower(PPCContext& ctx, uint8_t* base) {
  *rex::memory::GuestPtr<uint8_t*>(base, ctx.r13.u32 + kPcrIrql) = uint8_t(ctx.r3.u32);
}

}  // namespace rex::kernel::levels

#define tiny___imp__KeRaiseIrqlToDpcLevel ::rex::kernel::levels::RaiseToDispatch
#define tiny___imp__KfLowerIrql ::rex::kernel::levels::Lower

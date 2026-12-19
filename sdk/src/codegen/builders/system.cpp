/**
 * @file        rexcodegen/builders/system.cpp
 * @brief       PPC system instruction code generation
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "builder_context.h"
#include "helpers.h"
#include "../codegen_flags.h"  // port 670

namespace rex::codegen {

//=============================================================================
// No-ops and Sync Operations
//=============================================================================

bool build_nop(BuilderContext& ctx) {
  // Canonical PPC no-op (ori 0,0,0)
  (void)ctx;
  return true;
}

bool build_attn(BuilderContext& ctx) {
  // Xenon-specific debug breakpoint, no effect in recompiled code
  (void)ctx;
  return true;
}

bool build_sync(BuilderContext& ctx) {
  // PPC sync is a heavyweight ordering point. Emitting a portable C++ fence
  // is required on weakly ordered hosts such as ARM64 (and is harmless on
  // hosts where the hardware memory model is already stronger).
  ctx.println("\tstd::atomic_thread_fence(std::memory_order_seq_cst);");
  return true;
}

bool build_lwsync(BuilderContext& ctx) {
  // lwsync orders the producer/consumer traffic used by many Xenon lock-free
  // queues. acquire-release is the closest portable C++ fence strength.
  ctx.println("\tstd::atomic_thread_fence(std::memory_order_acq_rel);");
  return true;
}

bool build_eieio(BuilderContext& ctx) {
  // Preserve ordering even when an eieio is not consumed as part of a
  // recognized MMIO access sequence.
  ctx.println("\tstd::atomic_thread_fence(std::memory_order_seq_cst);");
  return true;
}

bool build_db16cyc(BuilderContext& ctx) {
  // Xenon-specific 16-cycle delay hint, no effect in recompiled code
  // renut-ultimate (2026-11-16, port 144; tw2de_nx's of 2026-10-22; codegen option spin_hint_yield, off by default):
  // a spin-wait: rex_spin_hint (rex/ppc/context.h) yields the core.
  if (ctx.config().spinHintYield)
    ctx.println("\trex_spin_hint();");
  return true;
}

bool build_cctpl(BuilderContext& ctx) {
  // Xenon-specific cache control thread priority low, no effect in recompiled code
  // Port 144 (spin_hint_yield): or r1,r1,r1 (thread priority low), a spin-wait, as db16cyc.
  if (ctx.config().spinHintYield)
    ctx.println("\trex_spin_hint();");
  return true;
}

bool build_cctpm(BuilderContext& ctx) {
  // Xenon-specific cache control thread priority medium, no effect in recompiled code
  (void)ctx;
  return true;
}

bool build_cctph(BuilderContext& ctx) {
  // Xenon-specific cache control thread priority high, no effect in recompiled code
  (void)ctx;
  return true;
}

//=============================================================================
// Trap Instructions
// PPC trap instructions are assertion/debug checks. The TO field (bits 21-25)
// is a 5-bit mask specifying which conditions trigger: signed lt/gt, eq,
// unsigned lt/gt. We extract TO directly from the instruction word so that
// both generic (tw TO,rA,rB) and simplified (tweq rA,rB) forms work with
// the same builder.
//=============================================================================

bool build_tdi(BuilderContext& ctx) {
  uint32_t to = (ctx.insn.instruction >> 21) & 0x1F;
  uint32_t ra = (ctx.insn.instruction >> 16) & 0x1F;
  int64_t simm = static_cast<int16_t>(ctx.insn.instruction & 0xFFFF);
  emitTrap(ctx, to, fmt::format("{}.s64", ctx.r(ra)), fmt::format("{}.u64", ctx.r(ra)),
           fmt::format("{}ll", simm), fmt::format("{}ull", static_cast<uint64_t>(simm)));
  return true;
}

bool build_twi(BuilderContext& ctx) {
  uint32_t to = (ctx.insn.instruction >> 21) & 0x1F;
  uint32_t ra = (ctx.insn.instruction >> 16) & 0x1F;
  int32_t simm = static_cast<int16_t>(ctx.insn.instruction & 0xFFFF);

  // twi 31, r0, <imm> is an unconditional trap with service code in the immediate
  if (to == 0x1F && ra == 0) {
    uint16_t trap_type = static_cast<uint16_t>(simm);
    ctx.println("\tppc_trap(ctx, base, {});", trap_type);
    return true;
  }

  emitTrap(ctx, to, fmt::format("{}.s32", ctx.r(ra)), fmt::format("{}.u32", ctx.r(ra)),
           fmt::format("{}", simm), fmt::format("{}u", static_cast<uint32_t>(simm)));
  return true;
}

bool build_td(BuilderContext& ctx) {
  uint32_t to = (ctx.insn.instruction >> 21) & 0x1F;
  uint32_t ra = (ctx.insn.instruction >> 16) & 0x1F;
  uint32_t rb = (ctx.insn.instruction >> 11) & 0x1F;
  emitTrap(ctx, to, fmt::format("{}.s64", ctx.r(ra)), fmt::format("{}.u64", ctx.r(ra)),
           fmt::format("{}.s64", ctx.r(rb)), fmt::format("{}.u64", ctx.r(rb)));
  return true;
}

bool build_tw(BuilderContext& ctx) {
  uint32_t to = (ctx.insn.instruction >> 21) & 0x1F;
  uint32_t ra = (ctx.insn.instruction >> 16) & 0x1F;
  uint32_t rb = (ctx.insn.instruction >> 11) & 0x1F;
  emitTrap(ctx, to, fmt::format("{}.s32", ctx.r(ra)), fmt::format("{}.u32", ctx.r(ra)),
           fmt::format("{}.s32", ctx.r(rb)), fmt::format("{}.u32", ctx.r(rb)));
  return true;
}

//=============================================================================
// Cache Operations
//=============================================================================

bool build_dcbf(BuilderContext& ctx) {
  // Hint instruction, access violation callback handlers take care of this on write
  (void)ctx;
  return true;
}

namespace {
// dcbt_prefetch (sa2-nx): the hint as the host's own prefetch of the same address. No effect on any value.
void emit_prefetch(BuilderContext& ctx, int write) {
  if (!ctx.config().dcbtPrefetch) {
    return;
  }
  // dcbt / dcbtst decode as {CT, RA, RB} (thirdparty/disasm/ppc-dis.c), unlike dcbz's {RA, RB}: the address is
  // (RA|0) + RB. banjo-nx (2026-10-16): this read operands 0 and 1, so every prefetch went to RA alone (or r0) instead
  // of RA + RB: "dcbt r31,r6" prefetched r31, "dcbt r0,r8" r0 (often a small number: the null page). A prefetch
  // changes no value either way; 1.85 % of the console's game-thread samples sat on the wrong ones.
  ctx.print("\tREX_PREFETCH(");
  if (ctx.insn.operands[1] != 0)
    ctx.print("{}.u32 + ", ctx.r(ctx.insn.operands[1]));
  ctx.println("{}.u32, {});", ctx.r(ctx.insn.operands[2]), write);
}
}  // namespace

bool build_dcbt(BuilderContext& ctx) {
  // Hint instruction, prefetch has no semantic effect
  emit_prefetch(ctx, 0);
  return true;
}

bool build_dcbtst(BuilderContext& ctx) {
  // Hint instruction, prefetch-for-store has no semantic effect
  emit_prefetch(ctx, 1);
  return true;
}

bool build_dcbz(BuilderContext& ctx) {
  // Port 670 (prototype-nx, xenia-canary 72ce130): the Xbox 360 has no short cache line, a plain dcbz clears the whole
  // 128-byte line (codegen_dcbz_whole_line; false: 32 bytes aligned to 32, as before).
  const bool whole = REXCVAR_GET(codegen_dcbz_whole_line);
  ctx.print("\t{} = (", ctx.ea());
  if (ctx.insn.operands[0] != 0)
    ctx.print("{}.u32 + ", ctx.r(ctx.insn.operands[0]));
  ctx.println("{}.u32) & ~{};", ctx.r(ctx.insn.operands[1]), whole ? 127 : 31);
  ctx.println("\tmemset((void*)REX_RAW_ADDR({}), 0, {});", ctx.ea(), whole ? 128 : 32);
  return true;
}

bool build_dcbzl(BuilderContext& ctx) {
  // Compute EA, align to 128-byte cache line, apply physical offset
  ctx.print("\t{} = (", ctx.ea());
  if (ctx.insn.operands[0] != 0)
    ctx.print("{}.u32 + ", ctx.r(ctx.insn.operands[0]));
  ctx.println("{}.u32) & ~127;", ctx.r(ctx.insn.operands[1]));
  ctx.println("\tmemset((void*)REX_RAW_ADDR({}), 0, 128);", ctx.ea());
  return true;
}

bool build_dcbst(BuilderContext& ctx) {
  // Hint instruction, access violation callback handlers take care of this on write
  (void)ctx;
  return true;
}

//=============================================================================
// Move Register
//=============================================================================

bool build_mr(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = {}.u64;", ctx.r(ctx.insn.operands[0]), ctx.r(ctx.insn.operands[1]));
  emitRecordFormCompare(ctx);

  // Propagates MMIO base flag from source to destination register
  if (ctx.locals.is_mmio_base(ctx.insn.operands[1]))
    ctx.locals.set_mmio_base(ctx.insn.operands[0]);
  else
    ctx.locals.clear_mmio_base(ctx.insn.operands[0]);

  return true;
}

//=============================================================================
// Move Register Field
//=============================================================================

bool build_mcrf(BuilderContext& ctx) {
  // Trivally copy one Control Register Field to another:
  ctx.println("\t{0} = {1};", ctx.cr(ctx.insn.operands[0]), ctx.cr(ctx.insn.operands[1]));
  return true;
}

//=============================================================================
// Move From Special Registers
//=============================================================================

bool build_mfxer(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = ({}.so << 31) | ({}.ov << 30) | ({}.ca << 29);",
              ctx.r(ctx.insn.operands[0]), ctx.xer(), ctx.xer(), ctx.xer());
  return true;
}

bool build_mfctr(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = {}.u64;", ctx.r(ctx.insn.operands[0]), ctx.ctr());
  return true;
}

bool build_mfcr(BuilderContext& ctx) {
  for (size_t i = 0; i < 32; i++) {
    constexpr std::string_view fields[] = {"lt", "gt", "eq", "so"};
    ctx.println("\t{}.u64 {}= {}.{} ? 0x{:X} : 0;", ctx.r(ctx.insn.operands[0]), i == 0 ? "" : "|",
                ctx.cr(i / 4), fields[i % 4], 1u << (31 - i));
  }
  return true;
}

bool build_mfocrf(BuilderContext& ctx) {
  // FXM is a one-hot mask: bit 7 = CR0, bit 6 = CR1, ..., bit 0 = CR7
  uint32_t fxm = ctx.insn.operands[1];
  uint32_t crField = 0;
  for (uint32_t i = 0; i < 8; i++) {
    if (fxm & (0x80u >> i)) {
      crField = i;
      break;
    }
  }
  uint32_t baseShift = 28 - 4 * crField;
  ctx.println("\t{}.u64 = ({}.lt << {}) | ({}.gt << {}) | ({}.eq << {}) | ({}.so << {});",
              ctx.r(ctx.insn.operands[0]), ctx.cr(crField), baseShift + 3, ctx.cr(crField),
              baseShift + 2, ctx.cr(crField), baseShift + 1, ctx.cr(crField), baseShift);
  return true;
}

bool build_mflr(BuilderContext& ctx) {
  if (!ctx.config().skipLr)
    ctx.println("\t{}.u64 = ctx.lr;", ctx.r(ctx.insn.operands[0]));
  return true;
}

bool build_mfmsr(BuilderContext& ctx) {
  if (!ctx.config().skipMsr) {
    // Memory barrier for MSR read
    ctx.println("\tstd::atomic_thread_fence(std::memory_order_seq_cst);");
    // Check global lock and return appropriate value
    // Returns 0x8000 if unlocked (interrupts enabled), 0 if locked
    ctx.println("\t{}.u64 = REX_CHECK_GLOBAL_LOCK();", ctx.r(ctx.insn.operands[0]));
  }
  return true;
}

bool build_mffs(BuilderContext& ctx) {
  // renut-ultimate (2026-11-16, port 144; tw2de_nx's, codegen option fpscr_moves_exact): the upper word is
  // 0xFFF80000 on the 360 (Xenia's instruction tests, xenia-canary pull request #1342); it was 0.
  if (ctx.config().fpscrMovesExact) {
    ctx.println("\t{}.u64 = 0xFFF8000000000000ull | ctx.fpscr.loadFromHost();", ctx.f(ctx.insn.operands[0]));
    return true;
  }
  ctx.println("\t{}.u64 = ctx.fpscr.loadFromHost();", ctx.f(ctx.insn.operands[0]));
  return true;
}

bool build_mftb(BuilderContext& ctx) {
  // Xbox 360 timebase runs at 50 MHz (guest tick frequency)
  // Using REX_QUERY_TIMEBASE() macro provides properly scaled timing from the runtime
  ctx.println("\t{}.u64 = REX_QUERY_TIMEBASE();", ctx.r(ctx.insn.operands[0]));
  return true;
}

bool build_mftbu(BuilderContext& ctx) {
  // Upper 32 bits of timebase
  ctx.println("\t{}.u64 = REX_QUERY_TIMEBASE() >> 32;", ctx.r(ctx.insn.operands[0]));
  return true;
}

//=============================================================================
// Move To Special Registers
//=============================================================================

bool build_mtcr(BuilderContext& ctx) {
  for (size_t i = 0; i < 32; i++) {
    constexpr std::string_view fields[] = {"lt", "gt", "eq", "so"};
    ctx.println("\t{}.{} = ({}.u32 & 0x{:X}) != 0;", ctx.cr(i / 4), fields[i % 4],
                ctx.r(ctx.insn.operands[0]), 1u << (31 - i));
  }
  return true;
}

bool build_mtcrf(BuilderContext& ctx) {
  uint32_t fxm = ctx.insn.operands[0];
  constexpr std::string_view names[] = {"lt", "gt", "eq", "so"};
  for (uint32_t field = 0; field < 8; field++) {
    if (fxm & (0x80u >> field)) {
      uint32_t base_bit = 28 - 4 * field;
      for (int b = 0; b < 4; b++) {
        ctx.println("\t{}.{} = ({}.u32 & 0x{:X}) != 0;", ctx.cr(field), names[b],
                    ctx.r(ctx.insn.operands[1]), 1u << (base_bit + 3 - b));
      }
    }
  }
  return true;
}

bool build_mtctr(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = {}.u64;", ctx.ctr(), ctx.r(ctx.insn.operands[0]));
  return true;
}

bool build_mtlr(BuilderContext& ctx) {
  if (!ctx.config().skipLr)
    ctx.println("\tctx.lr = {}.u64;", ctx.r(ctx.insn.operands[0]));
  return true;
}

bool build_mtmsrd(BuilderContext& ctx) {
  if (!ctx.config().skipMsr) {
    // Memory barrier for MSR write
    ctx.println("\tstd::atomic_thread_fence(std::memory_order_seq_cst);");
    // Update MSR bits
    ctx.println("\tctx.msr = ({}.u32 & 0x8020) | (ctx.msr & ~0x8020);",
                ctx.r(ctx.insn.operands[0]));
    // Global lock mechanism:
    // R13 = enter lock (disable interrupts)
    // Other = leave lock (enable interrupts)
    uint32_t src_reg = ctx.insn.operands[0];
    if (src_reg == 13) {
      ctx.println("\tREX_ENTER_GLOBAL_LOCK();");
    } else {
      ctx.println("\tREX_LEAVE_GLOBAL_LOCK();");
    }
  }
  return true;
}

bool build_mtfsf(BuilderContext& ctx) {
  uint32_t fm = ctx.insn.operands[0];
  uint32_t mask = 0;
  for (int j = 0; j < 8; j++) {
    if (fm & (1 << (7 - j))) {
      // renut-ultimate (2026-11-16, port 144; tw2de_nx's, codegen option fpscr_moves_exact): FM bit 0x80 is FPSCR
      // field 0, bits 0..3 in the PowerPC's numbering (0xF0000000); the default order took 0x0000000F, so a partial
      // mask wrote the wrong fields (`mtfsf 1, f` left the rounding mode alone). A full mask (255) is the same both ways.
      mask |= ctx.config().fpscrMovesExact ? (0xFu << (4 * (7 - j))) : (0xFu << (4 * j));
    }
  }
  if (mask == 0xFFFFFFFF) {
    ctx.println("\tctx.fpscr.storeFromGuest({}.u32);", ctx.f(ctx.insn.operands[1]));
  } else {
    ctx.println(
        "\tctx.fpscr.storeFromGuest((ctx.fpscr.loadFromHost() & 0x{:08X}) | ({}.u32 & 0x{:08X}));",
        ~mask, ctx.f(ctx.insn.operands[1]), mask);
  }
  return true;
}

// renut-ultimate (2026-11-16, port 144; tw2de_nx's): the FPSCR moves that had no builder (REX_UNIMPLEMENTED traps), in
// the table with fpscr_moves_exact or extra_instructions (instruction_dispatch.cpp). This SDK's FPSCR is the host's
// rounding mode (loadFromHost / storeFromGuest): the exception bits are not kept, so they read 0 here and writes of them
// go nowhere, as with mtfsf.
// renut-ultimate (2026-11-19, port 187; found by sasrt-nx's sync): port 144's builders are in their own namespace,
// so a port that has its own build_ldbrx (or any other of these) in rex::codegen still links; the dispatch table
// names them as extra_insn::build_*.
namespace extra_insn {

bool build_mtfsfi(BuilderContext& ctx) {
  const uint32_t field = ctx.insn.operands[0] & 7;
  const uint32_t shift = 28 - 4 * field;
  ctx.println("\tctx.fpscr.storeFromGuest((ctx.fpscr.loadFromHost() & 0x{:08X}) | 0x{:08X});", ~(0xFu << shift),
              (ctx.insn.operands[1] & 0xF) << shift);
  return true;
}

bool build_mtfsb0(BuilderContext& ctx) {
  ctx.println("\tctx.fpscr.storeFromGuest(ctx.fpscr.loadFromHost() & 0x{:08X});",
              ~(0x80000000u >> (ctx.insn.operands[0] & 31)));
  return true;
}

bool build_mtfsb1(BuilderContext& ctx) {
  ctx.println("\tctx.fpscr.storeFromGuest(ctx.fpscr.loadFromHost() | 0x{:08X});",
              0x80000000u >> (ctx.insn.operands[0] & 31));
  return true;
}

// mcrfs crfD, crfS: FPSCR field crfS (0 = bits 0..3) to a CR field.
bool build_mcrfs(BuilderContext& ctx) {
  ctx.println("\t{}.set_raw((ctx.fpscr.loadFromHost() >> {}) & 0xF);", ctx.cr(ctx.insn.operands[0]),
              28 - 4 * (ctx.insn.operands[1] & 7));
  return true;
}

}  // namespace extra_insn

bool build_mtxer(BuilderContext& ctx) {
  ctx.println("\t{}.so = ({}.u64 & 0x80000000) != 0;", ctx.xer(), ctx.r(ctx.insn.operands[0]));
  ctx.println("\t{}.ov = ({}.u64 & 0x40000000) != 0;", ctx.xer(), ctx.r(ctx.insn.operands[0]));
  ctx.println("\t{}.ca = ({}.u64 & 0x20000000) != 0;", ctx.xer(), ctx.r(ctx.insn.operands[0]));
  return true;
}

//=============================================================================
// Clear Left Double Word Immediate
//=============================================================================

bool build_clrldi(BuilderContext& ctx) {
  ctx.println("\t{}.u64 = {}.u64 & 0x{:X};", ctx.r(ctx.insn.operands[0]),
              ctx.r(ctx.insn.operands[1]), (1ull << (64 - ctx.insn.operands[2])) - 1);
  emitRecordFormCompare(ctx);
  return true;
}

}  // namespace rex::codegen

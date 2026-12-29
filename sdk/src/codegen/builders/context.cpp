/**
 * @file        rexcodegen/builders/context.cpp
 * @brief       PPC context instruction code generation
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "builder_context.h"
#include "helpers.h"

#include <algorithm>
#include <cstdlib>

#include <rex/codegen/binary_view.h>
#include <rex/logging.h>

#include "../codegen_logging.h"
#include "../ppc/disasm.h"
#include <rex/system/export_resolver.h>

#include <dis-asm.h>
#include <ppc.h>

namespace rex::codegen {

/// eieio instruction encoding (big-endian). Used for MMIO detection:
/// if the next instruction after a load/store is eieio, the access is MMIO.
static constexpr uint32_t kEieioEncoding = 0xAC06007C;

//=============================================================================
// Convenience Accessors
//=============================================================================

const RecompilerConfig& BuilderContext::config() const {
  return emitCtx.config;
}

// renut-ultimate (2026-11-16, port 144; tw2de_nx's): exact_fp, exact_fp_functions, exact_fp_log, fp_origin_log.
bool BuilderContext::exact_fp() const {
  const auto& c = config();
  return c.exactFp || (!c.exactFpFunctions.empty() && c.exactFpFunctions.count(fn.base()) != 0);
}
bool BuilderContext::exact_fp_log() const {
  return config().exactFpLog && !exact_fp();
}
bool BuilderContext::fp_origin_log() const {
  return config().fpOriginLog;
}

const FunctionGraph& BuilderContext::graph() const {
  return emitCtx.graph;
}

//=============================================================================
// Register Accessors
//=============================================================================

// Localizing a non-volatile assumes the function owns it across its whole body.
// An SEH funclet does not: it inherits its owner's live registers through ctx.
bool BuilderContext::localizeNonVolatiles() const {
  return config().nonVolatileRegistersAsLocalVariables && !fn.sharesRegisters() && !keepsNonVolatilesInCtx();
}

// A __save*/__rest* helper (__savegprlr_N: rN..r31, __savefpr_N: fN..f31, __savevmx_N: vN..v31 or vN..v127)
// whose range covers a non_volatile_as_local_keep register: that register lives in ctx, so the call stays.
bool BuilderContext::helperCoversKeptRegister(const std::string& name) const {
  const auto& cfg = config();
  if (!cfg.nonVolatileKeepR && !cfg.nonVolatileKeepF && !cfg.nonVolatileKeepV[0] && !cfg.nonVolatileKeepV[1])
    return false;
  size_t us = name.rfind('_');
  if (us == std::string::npos)
    return false;
  unsigned n = static_cast<unsigned>(std::strtoul(name.c_str() + us + 1, nullptr, 10));
  char kind = name.find("gprlr") != std::string::npos ? 'r' : name.find("fpr") != std::string::npos ? 'f' : 'v';
  unsigned last = (kind == 'v' && n >= 64) ? 127 : 31;
  for (unsigned i = n; i <= last; ++i)
    if (cfg.nonVolatileKept(kind, i))
      return true;
  return false;
}

// non_volatile_as_local_exclude: the function keeps its non-volatiles in ctx and calls the save/restore
// helpers, whose bodies therefore work on ctx as well (a localized function never calls them).
bool BuilderContext::keepsNonVolatilesInCtx() const {
  const auto& name = fn.name();
  return name.rfind("__save", 0) == 0 || name.rfind("__rest", 0) == 0 ||
         config().nonVolatileLocalExcluded(fn.base());
}

// Same for r0, r2, r11, r12, f0 and v32-v63 (non_argument_as_local). A share_registers callee (an SEH
// funclet, a fragment split off its owner) reads them from ctx, so it cannot keep them in locals; its
// callers hand them over through ctx (emit_call_sharing_registers). So does a function that keeps only
// these in ctx (keepsNonArgumentsInCtx: a callee that takes an argument in r11/r12 such as the stack
// probe, or a caller that passes one through an indirect call such as the C++ EH dispatcher); its
// callers hand them over too (emit_call_handing_non_arguments).
bool BuilderContext::localizeNonArguments() const {
  return config().nonArgumentRegistersAsLocalVariables && !fn.sharesRegisters() && !keepsNonArgumentsInCtx(fn);
}

// sa2-nx (via peggle2-nx): non_argument_as_local_keep, and the save/restore helpers: __savegprlr_N /
// __savefpr_N store the r12 their caller set up (the LR or a frame address), __restfpr_N and the vector
// helpers address through r12 (and r11). Their calls are elided with non_volatile_as_local except in a
// non_volatile_as_local_exclude function, where they are real calls that must find these arguments in ctx.
bool BuilderContext::keepsNonArgumentsInCtx(const FunctionNode& function) const {
  const auto& name = function.name();
  return config().nonArgumentKeep.count(function.base()) != 0 || name.rfind("__save", 0) == 0 ||
         name.rfind("__rest", 0) == 0;
}

// Port 1047 (Street12-NX, sims3-nx, 2026-12-26). share_registers says that a function reads registers its caller holds. Two kinds of
// function do: a piece split off its owner, which works on the owner's frame (the owner's __save* call was not emitted either, so nothing
// may restore from there), and a whole function, one of the shader compiler's or an SEH funclet, that reads a register before it writes
// it. The second kind saves and restores the registers it uses, and its helpers' calls were dropped as well: it returned with its own
// values in ctx, and a caller took them back into its registers (36 calls in Katamari; The Sims 3's shader compiler crashed).
// Such a function starts with the call of its save helper: there the calls stay, on its own frame, as in the guest's code.
bool BuilderContext::sharesButSavesItself() const {
  if (!config().shareRegistersOwnSaves || !fn.sharesRegisters())
    return false;
  for (uint32_t at = 0; at < 16 * 4 && at < fn.size(); at += 4) {
    const uint8_t* p = emitCtx.binary.translate(fn.base() + at);
    if (!p)
      return false;
    const uint32_t word = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
    const uint32_t op = word >> 26;
    if (op != 16 && op != 18 && op != 19)
      continue;
    const auto* target = op == 18 && (word & 1) ? findCallTarget(fn.base() + at) : nullptr;
    return target && target->isFunction() && target->asFunction()->name().rfind("__save", 0) == 0;
  }
  return false;
}

std::string BuilderContext::r(size_t index) {
  if ((localizeNonArguments() && (index == 0 || index == 2 || index == 11 || index == 12)) ||
      (localizeNonVolatiles() && index >= 14 && !config().nonVolatileKept('r', index))) {
    locals.r[index] = true;
    return fmt::format("r{}", index);
  }
  return fmt::format("ctx.r{}", index);
}

std::string BuilderContext::f(size_t index) {
  if ((localizeNonArguments() && index == 0) ||
      (localizeNonVolatiles() && index >= 14 && !config().nonVolatileKept('f', index))) {
    locals.f[index] = true;
    return fmt::format("f{}", index);
  }
  return fmt::format("ctx.f{}", index);
}

std::string BuilderContext::v(size_t index) {
  if ((localizeNonArguments() && (index >= 32 && index <= 63)) ||
      (localizeNonVolatiles() && ((index >= 14 && index <= 31) || (index >= 64 && index <= 127)) &&
       !config().nonVolatileKept('v', index))) {
    locals.v[index] = true;
    return fmt::format("v{}", index);
  }
  return fmt::format("ctx.v{}", index);
}

std::string BuilderContext::cr(size_t index) {
  if (config().crRegistersAsLocalVariables && !fn.sharesRegisters()) {
    locals.cr[index] = true;
    return fmt::format("cr{}", index);
  }
  return fmt::format("ctx.cr{}", index);
}

const char* BuilderContext::ctr() {
  if (config().ctrAsLocalVariable && !fn.sharesRegisters()) {
    locals.ctr = true;
    return "ctr";
  }
  return "ctx.ctr";
}

const char* BuilderContext::xer() {
  if (config().xerAsLocalVariable && !fn.sharesRegisters()) {
    locals.xer = true;
    return "xer";
  }
  return "ctx.xer";
}

const char* BuilderContext::reserved() {
  if (config().reservedRegisterAsLocalVariable) {
    locals.reserved = true;
    return "reserved";
  }
  return "ctx.reserved";
}

const char* BuilderContext::temp() {
  locals.temp = true;
  return "temp";
}

std::string BuilderContext::f_bits(size_t index) {
  locals.f_bits[index] = true;
  return fmt::format("fb{}", index);
}

const char* BuilderContext::v_temp() {
  locals.v_temp = true;
  return "vTemp";
}

const char* BuilderContext::env() {
  locals.env = true;
  return "env";
}

const char* BuilderContext::ea() {
  locals.ea = true;
  return "ea";
}

//=============================================================================
// Output Helpers
//=============================================================================

// Template implementations in header, but we need explicit instantiations
// for common format strings to avoid link errors in some cases

//=============================================================================
// Code Generation Helpers
//=============================================================================

bool BuilderContext::mmio_check_d_form() {
  if (base + 4 < fn.end() && *(data + 1) == kEieioEncoding)
    return true;
  return locals.is_mmio_base(insn.operands[2]);
}

bool BuilderContext::mmio_check_x_form() {
  if (base + 4 < fn.end() && *(data + 1) == kEieioEncoding)
    return true;
  return locals.is_mmio_base(insn.operands[1]) || locals.is_mmio_base(insn.operands[2]);
}

const CallTarget* BuilderContext::findCallTarget(uint32_t site) const {
  // Search in calls (bl instructions)
  for (const auto& edge : fn.calls()) {
    if (edge.site == site) {
      return &edge.target;
    }
  }

  // Search in tail calls (b instructions to other functions)
  for (const auto& edge : fn.tailCalls()) {
    if (edge.site == site) {
      return &edge.target;
    }
  }

  return nullptr;
}

std::string BuilderContext::calleeName(const CallTarget& target) const {
  if (target.isFunction())
    return target.asFunction()->name();
  if (!target.isImport())
    return {};
  const auto& importTarget = std::get<CallTarget::ToImport>(target.value);
  std::string func_name;

  // Try to resolve ordinal to actual function name
  auto at_pos = importTarget.name.find('@');
  if (at_pos != std::string::npos && emitCtx.resolver) {
    auto lib_name = importTarget.name.substr(0, at_pos);
    auto ordinal_str = importTarget.name.substr(at_pos + 1);
    uint16_t ordinal = static_cast<uint16_t>(std::stoul(ordinal_str));

    auto* exp = emitCtx.resolver->GetExportByOrdinal(lib_name + ".xex", ordinal);
    if (!exp)
      exp = emitCtx.resolver->GetExportByOrdinal(lib_name, ordinal);

    if (exp) {
      func_name = "__imp__" + std::string(exp->name);
    }
  }

  if (func_name.empty()) {
    func_name = "__imp__" + importTarget.name;
    std::replace(func_name.begin(), func_name.end(), '@', '_');
    std::replace(func_name.begin(), func_name.end(), '.', '_');
  }
  return func_name;
}

void BuilderContext::emit_function_call(uint32_t address) {
  const auto& cfg = config();

  if (address == cfg.longJmpAddress) {
    // Use custom ppc_longjmp that uses guest address as key (not for storage)
    println("\tppc_longjmp({}.u32, {}.s32);", r(3), r(4));
    return;
  }

  if (address == cfg.setJmpAddress) {
    // Save PPCContext for restoration after longjmp
    println("\t{} = ctx;", env());
    // Registers kept in C++ locals (cr/ctr/xer_as_local, non_volatile_as_local, ...) are not in ctx: copy them
    // into env as well and take them back after a longjmp. The guest's longjmp gives the setjmp caller its
    // registers as they were at the setjmp; C++ leaves a local that changed in between indeterminate. The
    // full set of locals is known only at the end of the function, so FunctionGraph fills in the markers.
    println("\t{}", kSetjmpSaveLocalsMarker);
    // Use custom ppc_setjmp that uses guest address as key
    println("\t{}.s64 = ppc_setjmp({}.u32);", temp(), r(3));
    // Restore PPCContext if returning from longjmp
    println("\tif ({}.s64 != 0) {{ ctx = {}; {} }}", temp(), env(), kSetjmpRestoreLocalsMarker);
    println("\t{} = {};", r(3), temp());
    return;
  }

  // Try to use pre-resolved call target from FunctionGraph
  if (const auto* target = findCallTarget(base)) {
    if (target->isFunction()) {
      auto* targetFn = target->asFunction();
      const auto& name = targetFn->name();

      // Handle save/restore helpers. Gated on the global setting, not this
      // function's localization: a share_registers function still elides them
      // (it works on its owner's frame), unless it has a frame of its own (port
      // 1047, sharesButSavesItself). A non_volatile_as_local_exclude function
      // calls them too; the helper bodies keep ctx for both.
      if (cfg.nonVolatileRegistersAsLocalVariables && !keepsNonVolatilesInCtx() && !sharesButSavesItself() &&
          (name.find("__rest") == 0 || name.find("__save") == 0) && !helperCoversKeptRegister(name)) {
        // print nothing - these are handled by local variable tracking
        return;
      }

      // An SEH funclet runs on its owner's frame and reads whatever non-volatiles
      // the owner left live, so hand it the localized copies through ctx and take
      // them back afterwards. Only registers already localized here can be live at
      // this point, so that set is the whole live-in the funclet can see.
      if (targetFn->sharesRegisters() && localizesAnything()) {
        emitCtx.reference(name);
        // A bl comes back here and the caller goes on with its registers; a b (tail
        // call) is followed by a return, so there is nothing to take back.
        bool isTail = false;
        for (const auto& edge : fn.tailCalls())
          if (edge.site == base)
            isTail = true;
        emit_call_sharing_registers(fmt::format("{}(ctx, base);", name), !isTail, "\t");
        return;
      }

      // A callee that keeps r0/r2/r11/r12/f0/v32-v63 in ctx (non_argument_as_local_keep, or a
      // save/restore helper that is not elided) reads its argument there and leaves its results
      // there: hand over the localized ones, and take them back after a bl.
      if (keepsNonArgumentsInCtx(*targetFn) && localizeNonArguments()) {
        emitCtx.reference(name);
        bool isTail = false;
        for (const auto& edge : fn.tailCalls())
          if (edge.site == base)
            isTail = true;
        emit_call_handing_non_arguments(fmt::format("{}(ctx, base);", name), !isTail, "\t");
        return;
      }

      emitCtx.reference(name);
      println("\t{}(ctx, base);", name);
      return;
    }

    if (target->isImport()) {
      const std::string func_name = calleeName(*target);
      emitCtx.reference(func_name);
      println("\t{}(ctx, base);", func_name);
      return;
    }

    // Unresolved target from graph
    REXCODEGEN_ERROR("Unresolved function 0x{:08X} from 0x{:08X}", address, base);
    println("\t// FATAL: unresolved function 0x{:08X}", address);
    println("\tREX_FATAL(\"Unresolved call from 0x{:08X} to 0x{:08X}\");", base, address);
    return;
  }

  // No pre-resolved target found - this is an error
  REXCODEGEN_ERROR("Unresolved function 0x{:08X} from 0x{:08X} (no CallTarget in FunctionNode)",
                   address, base);
  println("\t// FATAL: unresolved function 0x{:08X} (no CallTarget in FunctionNode)", address);
  println("\tREX_FATAL(\"Unresolved call from 0x{:08X} to 0x{:08X}\");", base, address);
}

bool BuilderContext::localizesAnything() const {
  if (fn.sharesRegisters())
    return false;
  const auto& cfg = config();
  return cfg.nonVolatileRegistersAsLocalVariables || cfg.nonArgumentRegistersAsLocalVariables ||
         cfg.crRegistersAsLocalVariables || cfg.ctrAsLocalVariable || cfg.xerAsLocalVariable;
}

void BuilderContext::emit_call_sharing_registers(const std::string& call, bool copyBack,
                                                 const char* indent) {
  if (!localizesAnything()) {
    println("{}{}", indent, call);
    return;
  }
  // Every register the callee may read: those this function has localized so far. A
  // fragment reads what its owner set up, and the owner set it up before jumping. Copying
  // only those keeps the cost down on indirect tail jumps, which all go through here.
  // With non_argument_as_local that includes r0, r2, r11, r12, f0 and v32-v63: the callee reads
  // them as arguments, and a bl caller takes back whatever the callee leaves in them.
  std::vector<std::string> regs;
  for (size_t i = 0; i < 32; ++i)
    if (locals.r[i])
      regs.push_back(r(i));
  for (size_t i = 0; i < 32; ++i)
    if (locals.f[i])
      regs.push_back(f(i));
  for (size_t i = 0; i < 128; ++i)
    if (locals.v[i])
      regs.push_back(v(i));
  for (size_t i = 0; i < 8; ++i)
    if (locals.cr[i])
      regs.push_back(cr(i));
  if (locals.ctr)
    regs.push_back(ctr());
  if (locals.xer)
    regs.push_back(xer());
  if (regs.empty()) {
    println("{}{}", indent, call);
    return;
  }

  println("{}{{", indent);
  for (const auto& reg : regs)
    println("{}\tconst auto s_{} = ctx.{}; ctx.{} = {};", indent, reg, reg, reg, reg);
  println("{}\t{}", indent, call);
  for (const auto& reg : regs) {
    const bool back = copyBack && (reg[0] == 'r' || reg[0] == 'f' || reg[0] == 'v');
    if (back)
      println("{}\t{} = ctx.{};", indent, reg, reg);
    println("{}\tctx.{} = s_{};", indent, reg, reg);
  }
  println("{}}}", indent);
}

void BuilderContext::emit_call_handing_non_arguments(const std::string& call, bool copyBack,
                                                     const char* indent) {
  // The localized ones so far, as in emit_call_sharing_registers: a value the callee reads here was
  // set up before the call (`li r12,-N` / `addi r12,r31,N` right before the bl).
  std::vector<std::string> regs;
  if (localizeNonArguments()) {
    for (size_t i : {size_t(0), size_t(2), size_t(11), size_t(12)})
      if (locals.r[i])
        regs.push_back(r(i));
    if (locals.f[0])
      regs.push_back(f(0));
    for (size_t i = 32; i < 64; ++i)
      if (locals.v[i])
        regs.push_back(v(i));
  }
  if (regs.empty()) {
    println("{}{}", indent, call);
    return;
  }
  println("{}{{", indent);
  for (const auto& reg : regs)
    println("{}\tconst auto s_{} = ctx.{}; ctx.{} = {};", indent, reg, reg, reg, reg);
  println("{}\t{}", indent, call);
  for (const auto& reg : regs) {
    if (copyBack)
      println("{}\t{} = ctx.{};", indent, reg, reg);
    println("{}\tctx.{} = s_{};", indent, reg, reg);
  }
  println("{}}}", indent);
}

void BuilderContext::emit_conditional_branch(bool not_, std::string_view cond) {
  uint32_t target = insn.operands[1];

  // Use classifyTarget for consistent branch classification
  // false = branch instruction (not a call), so own-base means loop back
  auto kind = graph().classifyTarget(target, base, false, &fn);

  switch (kind) {
    case TargetKind::InternalLabel:
      // Target is within this function - local goto
      println("\tif ({}{}.{}) goto loc_{:08X};", not_ ? "!" : "", cr(insn.operands[0]), cond,
              target);
      break;

    case TargetKind::Function:
    case TargetKind::Import:
      // Conditional tail call to another function - check pre-resolved call target
      if (const auto* callTarget = findCallTarget(base)) {
        if (callTarget->isFunction()) {
          auto* targetFn = callTarget->asFunction();
          emitCtx.reference(targetFn->name());
          println("\tif ({}{}.{}) {{", not_ ? "!" : "", cr(insn.operands[0]), cond);
          if (targetFn->sharesRegisters())
            emit_call_sharing_registers(fmt::format("{}(ctx, base);", targetFn->name()), false,
                                        "\t\t");
          // banjo-nx (2026-10-15): a conditional tail branch to a function that keeps r0/r2/r11/r12/f0/v32-v63 in
          // ctx (non_argument_as_local_keep; typically a fragment split off this function that goes on with its r11)
          // hands the localized ones over too. non_argument_audit.py --with-option found it (sub_82C83DD8).
          else if (keepsNonArgumentsInCtx(*targetFn) && localizeNonArguments())
            emit_call_handing_non_arguments(fmt::format("{}(ctx, base);", targetFn->name()), false, "\t\t");
          else
            println("\t\t{}(ctx, base);", targetFn->name());
          println("\t\treturn;");
          println("\t}}");
        } else if (callTarget->isImport()) {
          const auto& importTarget = std::get<CallTarget::ToImport>(callTarget->value);
          std::string func_name = "__imp__" + importTarget.name;
          std::replace(func_name.begin(), func_name.end(), '@', '_');
          std::replace(func_name.begin(), func_name.end(), '.', '_');
          emitCtx.reference(func_name);
          println("\tif ({}{}.{}) {{", not_ ? "!" : "", cr(insn.operands[0]), cond);
          println("\t\t{}(ctx, base);", func_name);
          println("\t\treturn;");
          println("\t}}");
        }
      } else {
        REXCODEGEN_ERROR("Unresolved conditional branch to 0x{:08X} from 0x{:08X} (no CallTarget)",
                         target, base);
        println("\tif ({}{}.{}) REX_FATAL(\"Unresolved branch from 0x{:08X} to 0x{:08X}\");",
                not_ ? "!" : "", cr(insn.operands[0]), cond, base, target);
      }
      break;

    case TargetKind::Unknown:
      REXCODEGEN_ERROR("Unresolved conditional branch to 0x{:08X} from 0x{:08X}", target, base);
      println("\t// ERROR: conditional branch to unknown address 0x{:08X}", target);
      println("\tif ({}{}.{}) REX_FATAL(\"Unresolved branch from 0x{:08X} to 0x{:08X}\");",
              not_ ? "!" : "", cr(insn.operands[0]), cond, base, target);
      break;
  }
}

void BuilderContext::emit_set_flush_mode(bool enable) {
  auto newState = enable ? CSRState::VMX : CSRState::FPU;
  if (csrState != newState) {
    auto prefix = enable ? "enable" : "disable";
    auto suffix = csrState != CSRState::Unknown ? "Unconditional" : "";
    println("\tctx.fpscr.{}FlushMode{}();", prefix, suffix);

    csrState = newState;
  }
}

void BuilderContext::emit_flush_mode_for_move() {
  if (!config().fpMovesModeless) {
    emit_set_flush_mode(false);
  }
}

bool BuilderContext::single_conversion_any_mode() {
  if (config().fpMovesModeless) {
    if (config().fpModeLookahead) {
      if (conversion_prefers_any_mode()) {
        return true;
      }
    } else if (csrState == CSRState::VMX) {
      return true;
    }
  }
  emit_set_flush_mode(false);
  return false;
}

namespace {
bool IsSingleLoad(const ppc_insn& insn) {
  return insn.opcode != nullptr && (insn.opcode->id == PPC_INST_LFS || insn.opcode->id == PPC_INST_LFSX);
}
bool IsSingleStore(const ppc_insn& insn) {
  return insn.opcode != nullptr && (insn.opcode->id == PPC_INST_STFS || insn.opcode->id == PPC_INST_STFSX);
}
}  // namespace

namespace {
constexpr uint32_t kFloatCopyReach = 64;  // how far back a store looks for its load

// An instruction that touches no float or vector register and no float status, and is no branch, call, system call
// or trap. By the mnemonic: every PowerPC float instruction starts with f, lf, stf, mff or mtf, every vector one
// with v, lv, stv, mfv or mtv, every branch with b; sc, tw and td are the system call and the traps. Anything
// unknown does not qualify.
bool IsPlainIntegerInstruction(const ppc_insn& insn) {
  if (insn.opcode == nullptr || insn.opcode->name == nullptr) {
    return false;
  }
  const std::string_view name = insn.opcode->name;
  for (const std::string_view prefix : {"f", "lf", "stf", "mff", "mtf", "v", "lv", "stv", "mfv", "mtv", "b", "sc",
                                         "tw", "td"}) {
    if (name.substr(0, prefix.size()) == prefix) {
      return false;
    }
  }
  return true;
}

// fp_copy_pairs: the address of the lfs / lfsx whose bits the stfs / stfsx at `store` (its word at `storeData`)
// writes, or 0. Going back from the store inside its block: the first instruction that writes the store's register
// must be an lfs / lfsx of it; before that only other lfs / lfsx / stfs / stfsx (they write their own register or
// none) and plain integer instructions. No label after the load up to the store (a jump would arrive without the
// load), no mid-asm hook from the load to the store (it could change the register).
//
// banjo-nx (fp_copy_forwarding): other instructions may stand between as well, unless they write the store's register
// or branch; an fneg / fabs / fnabs of the register in place is followed through, and `sign` receives what the
// sign operations do to the single's bits: (bits & keep) ^ flip.
bool StartsWith(std::string_view name, std::string_view prefix) {
  return name.substr(0, prefix.size()) == prefix;
}

uint32_t FloatCopyLoadOf(const BuilderContext& ctx, uint32_t store, const uint32_t* storeData,
                         FloatCopySign* sign = nullptr) {
  if (!ctx.config().fpCopyPairs || ctx.labels == nullptr) {
    return 0;
  }
  const bool forwarding = ctx.config().fpCopyForwarding;
  FloatCopySign ops;
  ppc_insn self;
  rex::codegen::ppc::Disassemble(storeData, 4, store, self);
  const auto& hooks = ctx.config().midAsmHooks;
  if (!IsSingleStore(self) || hooks.find(store) != hooks.end() ||
      ctx.labels->find(store) != ctx.labels->end()) {
    return 0;
  }
  uint32_t start = 0xFFFFFFFFu;
  for (const auto& block : ctx.fn.blocks()) {
    if (store >= block.base && store < block.end()) {
      start = block.base;
      break;
    }
  }
  uint32_t address = store - 4;
  const uint32_t* p = storeData - 1;
  for (uint32_t n = 0; address >= start && address < store && n < kFloatCopyReach; ++n, --p, address -= 4) {
    if (hooks.find(address) != hooks.end()) {
      return 0;
    }
    ppc_insn previous;
    rex::codegen::ppc::Disassemble(p, 4, address, previous);
    if (IsSingleLoad(previous)) {
      if (previous.operands[0] == self.operands[0]) {
        if (sign) {
          *sign = ops;
        }
        return address;  // a label AT the load is fine: whoever jumps there runs the load
      }
    } else if (forwarding) {
      if (previous.opcode == nullptr || previous.opcode->name == nullptr) {
        return 0;
      }
      const std::string_view name = previous.opcode->name;
      if (StartsWith(name, "b") || StartsWith(name, "sc") || StartsWith(name, "tw") || StartsWith(name, "td")) {
        return 0;
      }
      // The instructions that write a float register write their first operand: every f* but the compares, every
      // lf*, mffs. (Stores, mtfsf / mtfsb, vector and integer instructions write none.)
      const bool fpr_write =
          (StartsWith(name, "f") && !StartsWith(name, "fcmp")) || StartsWith(name, "lf") || StartsWith(name, "mffs");
      if (fpr_write && previous.operands[0] == self.operands[0]) {
        uint32_t keep, flip;
        if (StartsWith(name, "fneg")) {
          keep = 0xFFFFFFFFu, flip = 0x80000000u;
        } else if (StartsWith(name, "fabs")) {
          keep = 0x7FFFFFFFu, flip = 0;
        } else if (StartsWith(name, "fnabs")) {
          keep = 0x7FFFFFFFu, flip = 0x80000000u;
        } else {
          return 0;
        }
        if (previous.operands[1] != self.operands[0]) {
          return 0;  // from another register
        }
        // This operation comes before the ones found so far: those apply to its result.
        ops = FloatCopySign{keep & ops.keep, (flip & ops.keep) ^ ops.flip};
      }
    } else if (!IsSingleStore(previous) && !IsPlainIntegerInstruction(previous)) {
      return 0;
    }
    if (ctx.labels->find(address) != ctx.labels->end()) {
      return 0;
    }
  }
  return 0;
}

// fp_copy_forwarding: whether a store after the load at `base` in its block writes the bits it loads (the store's
// own test, FloatCopyLoadOf, names this load).
bool FeedsCopyStore(const BuilderContext& ctx, uint32_t load, const uint32_t* loadData) {
  uint32_t end = 0;
  for (const auto& block : ctx.fn.blocks()) {
    if (load >= block.base && load < block.end()) {
      end = block.end();
      break;
    }
  }
  const uint32_t* p = loadData + 1;
  for (uint32_t address = load + 4, n = 0; address < end && n < kFloatCopyReach; address += 4, ++p, ++n) {
    ppc_insn next;
    rex::codegen::ppc::Disassemble(p, 4, address, next);
    if (IsSingleStore(next) && FloatCopyLoadOf(ctx, address, p) == load) {
      return true;
    }
  }
  return false;
}
}  // namespace

bool BuilderContext::float_copy_pair_load() const {
  if (!config().fpCopyPairs || !IsSingleLoad(insn) || has_mid_asm_hook()) {
    return false;
  }
  // fp_copy_forwarding: also whenever one of its stores takes the form (they need the bits local).
  return float_copy_pair_pays() || (config().fpCopyForwarding && FeedsCopyStore(*this, base, data));
}

bool BuilderContext::float_copy_pair_store(FloatCopySign* sign) const {
  // Its load took the copy form: the tracked mode can only have become FPU between the two (nothing there sets
  // VMX mode or forgets the mode), and then this store does not take the form either. fp_copy_forwarding: any mode;
  // the load takes the form because this store names it (FeedsCopyStore).
  return config().fpCopyPairs && (float_copy_pair_pays() || config().fpCopyForwarding) &&
         FloatCopyLoadOf(*this, base, data, sign) != 0;
}

void BuilderContext::emit_flush_mode_for_modeless() {
  if (!config().fpComparesModeless) {
    emit_set_flush_mode(false);
  }
}

namespace {
enum class FloatKind { kOther, kBranch, kVmx, kFpuOnly, kSingleArithmetic };

// What an instruction asks of the flush mode. The lists are the builders that call emit_set_flush_mode(true)
// (vector.cpp) and emit_set_flush_mode(false) (floating_point.cpp); fsel, fcfid, fctiwz and fctidz need no mode
// with fp_compares_modeless, which fp_mode_lookahead builds on.
FloatKind ClassifyFloat(const ppc_insn& insn) {
  if (insn.opcode == nullptr) {
    return FloatKind::kOther;
  }
  switch (insn.opcode->id) {
    // blur-nx (2026-11-11, docs/vector-ideas-2.md VX-01 / VX-03): the conversions and the round to nearest / to zero
    // need no mode (vector.cpp says why), and vcmpeqfp v, v, v (the NaN test) neither: as their builders.
    case PPC_INST_VCFPSXWS128:
    case PPC_INST_VCFPUXWS128:
    case PPC_INST_VCFSX:
    case PPC_INST_VCFUX:
    case PPC_INST_VCSXWFP128:
    case PPC_INST_VCTSXS:
    case PPC_INST_VCTUXS:
    case PPC_INST_VCUXWFP128:
    case PPC_INST_VRFIN:
    case PPC_INST_VRFIN128:
    case PPC_INST_VRFIZ:
    case PPC_INST_VRFIZ128:
      return FloatKind::kOther;
    case PPC_INST_VCMPEQFP:
    case PPC_INST_VCMPEQFP128:
      return insn.operands[1] == insn.operands[2] ? FloatKind::kOther : FloatKind::kVmx;
    case PPC_INST_VADDFP:
    case PPC_INST_VADDFP128:
    case PPC_INST_VCMPBFP:
    case PPC_INST_VCMPBFP128:
    case PPC_INST_VCMPGEFP:
    case PPC_INST_VCMPGEFP128:
    case PPC_INST_VCMPGTFP:
    case PPC_INST_VCMPGTFP128:
    case PPC_INST_VEXPTEFP:
    case PPC_INST_VEXPTEFP128:
    case PPC_INST_VLOGEFP:
    case PPC_INST_VLOGEFP128:
    case PPC_INST_VMADDCFP128:
    case PPC_INST_VMADDFP:
    case PPC_INST_VMADDFP128:
    case PPC_INST_VMAXFP:
    case PPC_INST_VMAXFP128:
    case PPC_INST_VMINFP:
    case PPC_INST_VMINFP128:
    case PPC_INST_VMSUM3FP128:
    case PPC_INST_VMSUM4FP128:
    case PPC_INST_VMULFP128:
    case PPC_INST_VNMSUBFP:
    case PPC_INST_VNMSUBFP128:
    case PPC_INST_VPKD3D128:
    case PPC_INST_VREFP:
    case PPC_INST_VREFP128:
    case PPC_INST_VRFIM:
    case PPC_INST_VRFIM128:
    case PPC_INST_VRFIP:
    case PPC_INST_VRFIP128:
    case PPC_INST_VRSQRTEFP:
    case PPC_INST_VRSQRTEFP128:
    case PPC_INST_VSUBFP:
    case PPC_INST_VSUBFP128:
      return FloatKind::kVmx;
    case PPC_INST_FADD:
    case PPC_INST_FCTID:
    case PPC_INST_FCTIW:
    case PPC_INST_FDIV:
    case PPC_INST_FMADD:
    case PPC_INST_FMADDS:
    case PPC_INST_FMSUB:
    case PPC_INST_FMSUBS:
    case PPC_INST_FMUL:
    case PPC_INST_FNMADD:
    case PPC_INST_FNMADDS:
    case PPC_INST_FNMSUB:
    case PPC_INST_FNMSUBS:
    case PPC_INST_FRES:
    case PPC_INST_FRSQRTE:
    case PPC_INST_FSQRT:
    case PPC_INST_FSQRTS:
    case PPC_INST_FSUB:
      return FloatKind::kFpuOnly;
    case PPC_INST_FADDS:
    case PPC_INST_FSUBS:
    case PPC_INST_FMULS:
    case PPC_INST_FDIVS:
      return FloatKind::kSingleArithmetic;
    default:
      break;
  }
  // Every PowerPC branch mnemonic starts with 'b' (b, bl, bc*, beq..., blr, bctr, bctrl, bdnz...), and nothing else does.
  return insn.opcode->name != nullptr && insn.opcode->name[0] == 'b' ? FloatKind::kBranch : FloatKind::kOther;
}
}  // namespace

BuilderContext::FloatDemand BuilderContext::next_float_demand() const {
  uint32_t end = 0;
  for (const auto& block : fn.blocks()) {
    if (base >= block.base && base < block.end()) {
      end = block.end();
      break;
    }
  }
  // The scalar single operations in a row, this instruction included when it is one: the third one makes the run a
  // switch to FPU mode (two mode writes for the run cost less than three or more operations with their checks).
  uint32_t run = ClassifyFloat(insn) == FloatKind::kSingleArithmetic ? 1 : 0;
  const uint32_t* p = data + 1;
  uint32_t address = base + 4;
  for (uint32_t n = 0; address < end && n < 24; ++n, ++p, address += 4) {
    ppc_insn next;
    rex::codegen::ppc::Disassemble(p, 4, address, next);
    switch (ClassifyFloat(next)) {
      case FloatKind::kVmx:
        return FloatDemand::kVmx;
      case FloatKind::kFpuOnly:
        return FloatDemand::kFpu;
      case FloatKind::kSingleArithmetic:
        if (++run > 2) {
          return FloatDemand::kFpu;
        }
        break;
      case FloatKind::kBranch:
        return FloatDemand::kNone;
      case FloatKind::kOther:
        break;
    }
  }
  return FloatDemand::kNone;
}

namespace {
// What a function's float instructions ask of the mode, counted once per function (the builders run function by
// function on one thread).
struct FloatProfile {
  uint32_t base = 0xFFFFFFFFu;
  uint32_t vmx = 0;           // VMX float instructions
  uint32_t fpu = 0;           // scalar instructions that need FPU mode (arithmetic, with or without any-mode forms)
  uint32_t convertible = 0;   // lfs / stfs forms, frsp, fcmpu / fcmpo
  uint32_t copies = 0;        // ... of those, lfs / lfsx and stores of loaded bits (fp_copy_pairs)
  uint32_t copy_stores = 0;   // ... of those, the stores
};

bool IsConvertible(const ppc_insn& insn) {
  if (insn.opcode == nullptr) {
    return false;
  }
  switch (insn.opcode->id) {
    case PPC_INST_LFS:
    case PPC_INST_LFSU:
    case PPC_INST_LFSUX:
    case PPC_INST_LFSX:
    case PPC_INST_STFS:
    case PPC_INST_STFSU:
    case PPC_INST_STFSUX:
    case PPC_INST_STFSX:
    case PPC_INST_FRSP:
    case PPC_INST_FCMPU:
    case PPC_INST_FCMPO:
      return true;
    default:
      return false;
  }
}

const FloatProfile& ProfileOf(const BuilderContext& ctx) {
  static thread_local FloatProfile profile;
  if (profile.base == ctx.fn.base()) {
    return profile;
  }
  profile = FloatProfile{};
  profile.base = ctx.fn.base();
  for (const auto& block : ctx.fn.blocks()) {
    const auto* p = reinterpret_cast<const uint32_t*>(ctx.emitCtx.binary.translate(block.base));
    if (p == nullptr) {
      continue;
    }
    for (uint32_t address = block.base; address < block.end(); address += 4, ++p) {
      ppc_insn other;
      rex::codegen::ppc::Disassemble(p, 4, address, other);
      switch (ClassifyFloat(other)) {
        case FloatKind::kVmx:
          ++profile.vmx;
          break;
        case FloatKind::kFpuOnly:
        case FloatKind::kSingleArithmetic:
          ++profile.fpu;
          break;
        default:
          if (IsConvertible(other)) {
            ++profile.convertible;
            if (IsSingleLoad(other)) {
              if (ctx.config().midAsmHooks.find(address) == ctx.config().midAsmHooks.end()) {
                ++profile.copies;
              }
            } else if (FloatCopyLoadOf(ctx, address, p) != 0) {
              ++profile.copies;
              ++profile.copy_stores;
            }
          }
          break;
      }
    }
  }
  return profile;
}
}  // namespace

bool BuilderContext::function_has_vmx_float() const {
  return ProfileOf(*this).vmx != 0;
}

bool BuilderContext::function_is_copy_only() const {
  const FloatProfile& profile = ProfileOf(*this);
  return profile.fpu == 0 && profile.copy_stores != 0 && profile.convertible == profile.copies;
}

bool BuilderContext::float_copy_pair_pays() const {
  return csrState == CSRState::VMX ||
         (config().fpCopyOnlyFunctions && csrState == CSRState::Unknown && function_is_copy_only());
}

bool BuilderContext::function_is_mode_free() const {
  const FloatProfile& profile = ProfileOf(*this);
  return profile.fpu == 0 && profile.convertible <= 8;
}

bool BuilderContext::conversion_prefers_any_mode() const {
  if (csrState == CSRState::FPU) {
    return false;  // the plain form is free
  }
  switch (next_float_demand()) {
    case FloatDemand::kVmx:
      return true;
    case FloatDemand::kFpu:
      return false;  // the switch or check is needed anyway: taken here, this instruction stays plain
    case FloatDemand::kNone:
      break;
  }
  // Nothing that needs a mode before the next branch. VMX mode known to be current: the plain form would switch off
  // here for certain (fp_moves_modeless's own rule). Otherwise the any-mode form is a bet on a switch that may come
  // later (fp_mode_lookahead_past_branch; see config.h for what it cost in a mostly scalar game).
  if (csrState == CSRState::VMX) {
    return true;
  }
  return config().fpModeLookaheadPastBranch && (function_has_vmx_float() || function_is_mode_free());
}

bool BuilderContext::compare_any_mode() {
  if (config().fpComparesModeless) {
    if (config().fpModeLookahead) {
      if (conversion_prefers_any_mode()) {
        return true;
      }
    } else if (csrState == CSRState::VMX) {
      return true;
    }
  }
  emit_set_flush_mode(false);
  return false;
}

bool BuilderContext::arithmetic_any_mode() {
  if (config().fpModeLookahead && csrState != CSRState::FPU) {
    const FloatDemand next = next_float_demand();
    if (next == FloatDemand::kVmx || (next == FloatDemand::kNone && csrState == CSRState::VMX)) {
      return true;
    }
  }
  emit_set_flush_mode(false);
  return false;
}

bool BuilderContext::has_mid_asm_hook() const {
  return config().midAsmHooks.find(base) != config().midAsmHooks.end();
}

void BuilderContext::emit_mid_asm_hook() {
  auto midAsmHook = config().midAsmHooks.find(base);
  if (midAsmHook == config().midAsmHooks.end()) {
    return;
  }

  bool returnsBool = midAsmHook->second.returnOnFalse || midAsmHook->second.returnOnTrue ||
                     midAsmHook->second.jumpAddressOnFalse != 0 ||
                     midAsmHook->second.jumpAddressOnTrue != 0;

  print("\t");
  if (returnsBool)
    print("if (");

  // Build call -- no ctx/base prefix, just register arguments resolved through accessors
  print("{}(", midAsmHook->second.name);
  for (auto& reg : midAsmHook->second.registers) {
    if (out.back() != '(')
      out += ", ";

    switch (reg[0]) {
      case 'c':
        if (reg == "ctr")
          out += ctr();
        else
          out += cr(std::atoi(reg.c_str() + 2));
        break;
      case 'x':
        out += xer();
        break;
      case 'r':
        if (reg == "reserved")
          out += reserved();
        else
          out += r(std::atoi(reg.c_str() + 1));
        break;
      case 'f':
        if (reg == "fpscr")
          out += "ctx.fpscr";
        else
          out += f(std::atoi(reg.c_str() + 1));
        break;
      case 'v':
        out += v(std::atoi(reg.c_str() + 1));
        break;
    }
  }

  if (returnsBool) {
    println(")) {{");

    if (midAsmHook->second.returnOnTrue)
      println("\t\treturn;");
    else if (midAsmHook->second.jumpAddressOnTrue != 0)
      println("\t\tgoto loc_{:X};", midAsmHook->second.jumpAddressOnTrue);

    println("\t}}");

    println("\telse {{");

    if (midAsmHook->second.returnOnFalse)
      println("\t\treturn;");
    else if (midAsmHook->second.jumpAddressOnFalse != 0)
      println("\t\tgoto loc_{:X};", midAsmHook->second.jumpAddressOnFalse);

    println("\t}}");
  } else {
    println(");");

    if (midAsmHook->second.ret)
      println("\treturn;");
    else if (midAsmHook->second.jumpAddress != 0)
      println("\tgoto loc_{:X};", midAsmHook->second.jumpAddress);
  }

  // Port 583 (upstream ReXGlue SDK v0.13.0 43c2983, github.com/rexglue/rexglue-sdk, BSD-3-Clause): the hook may change the
  // floating-point mode, so the mode the generator tracks is forgotten and the next FP or VMX instruction sets it again.
  // Before, code after a hook kept the mode from before it. REXGLUE_CODEGEN_MIDASM_KEEP_CSR=1 in the environment: as
  // before. A project with mid-function hooks runs code generation again (upstream's migration note).
  static const bool keep_csr = [] {
    const char *v = std::getenv("REXGLUE_CODEGEN_MIDASM_KEEP_CSR");
    return v && v[0] == '1';
  }();
  if (!keep_csr)
    csrState = CSRState::Unknown;
}

//=============================================================================
// Vector (SIMD) Code Generation Helpers
//=============================================================================

void BuilderContext::emit_vec_fp_binary(const char* simd_op) {
  println(
      "\tsimde_mm_store_ps({}.f32, simde_mm_{}_ps(simde_mm_load_ps({}.f32), "
      "simde_mm_load_ps({}.f32)));",
      v(insn.operands[0]), simd_op, v(insn.operands[1]), v(insn.operands[2]));
}

void BuilderContext::emit_vec_fp_unary_expr(std::string_view simd_expr) {
  auto vD = v(insn.operands[0]);
  auto vA = v(insn.operands[1]);

  // Replace {vA} placeholder in expression with actual register
  std::string expr(simd_expr);
  size_t pos;
  while ((pos = expr.find("{vA}")) != std::string::npos) {
    expr.replace(pos, 4, vA);
  }

  println("\tsimde_mm_store_ps({}.f32, {});", vD, expr);
}

void BuilderContext::emit_vec_int_binary(const char* simd_op, const char* element_type) {
  println(
      "\tsimde_mm_store_si128((simde__m128i*){}.{}, "
      "simde_mm_{}(simde_mm_load_si128((simde__m128i*){}.{}), "
      "simde_mm_load_si128((simde__m128i*){}.{})));",
      v(insn.operands[0]), element_type, simd_op, v(insn.operands[1]), element_type,
      v(insn.operands[2]), element_type);
}

void BuilderContext::emit_vec_int_binary_swapped(const char* simd_op, const char* element_type) {
  // Swapped: op(vB, vA) instead of op(vA, vB) - useful for andnot which has reversed operand
  // semantics
  println(
      "\tsimde_mm_store_si128((simde__m128i*){}.{}, "
      "simde_mm_{}(simde_mm_load_si128((simde__m128i*){}.{}), "
      "simde_mm_load_si128((simde__m128i*){}.{})));",
      v(insn.operands[0]), element_type, simd_op, v(insn.operands[2]), element_type,
      v(insn.operands[1]), element_type);
}

void BuilderContext::emit_vec_var_shift(const char* shift_dir, const char* element_type,
                                        uint32_t mask_value) {
  auto vD = v(insn.operands[0]);
  auto vA = v(insn.operands[1]);
  auto vB = v(insn.operands[2]);
  println("\t{{");
  println("\t\tsimde__m128i a = simde_mm_load_si128((simde__m128i*){}.u8);", vA);
  println("\t\tsimde__m128i b = simde_mm_load_si128((simde__m128i*){}.u8);", vB);
  println("\t\tsimde__m128i shift = simde_mm_and_si128(b, simde_mm_set1_{}(0x{:X}));", element_type,
          mask_value);
  println(
      "\t\tsimde_mm_store_si128((simde__m128i*){}.u8, "
      "rex::ppc::simde_mm_{}_{}"
      "(a, shift));",
      vD, shift_dir, element_type);
  println("\t}}");
}

//=============================================================================
// Memory (Load/Store) Code Generation Helpers
//=============================================================================

std::string BuilderContext::d_form_args(std::string& macro, bool mmio) {
  const uint32_t rA = insn.operands[2];
  const int32_t disp = static_cast<int32_t>(insn.operands[1]);
  const bool split = config().dformDispSplit && !mmio && rA != 0 &&
                     (macro.rfind("REX_LOAD_U", 0) == 0 || macro.rfind("REX_STORE_U", 0) == 0);
  if (split) {
    macro.insert(macro.find('_', 4) + 1, "D_");  // REX_LOAD_U32 -> REX_LOAD_D_U32
    return fmt::format("{}.u32, {}", r(rA), disp);
  }
  if (rA != 0)
    return fmt::format("{}.u32 + {}", r(rA), disp);
  return fmt::format("{}", disp);
}

void BuilderContext::emit_load_d_form(const char* load_macro, const char* dest_type,
                                      bool check_mmio) {
  // D-form: rD = LOAD(rA + D) where operands[0]=rD, operands[1]=D, operands[2]=rA
  // load_macro should be like "REX_LOAD_U8" - we replace REX_LOAD with REX_MM_LOAD for MMIO
  std::string macro = load_macro;
  const bool mmio = check_mmio && mmio_check_d_form();
  if (mmio) {
    // Replace "REX_LOAD_" with "REX_MM_LOAD_"
    if (strncmp(load_macro, "REX_LOAD_", 9) == 0)
      macro = std::string("REX_MM_LOAD_") + (load_macro + 9);
  }
  const std::string args = d_form_args(macro, mmio);
  println("\t{}.{} = {}({});", r(insn.operands[0]), dest_type, macro, args);
}

void BuilderContext::emit_load_x_form(const char* load_macro, const char* dest_type,
                                      bool check_mmio) {
  // X-form: rD = LOAD(rA + rB) where operands[0]=rD, operands[1]=rA, operands[2]=rB
  // load_macro should be like "REX_LOAD_U8" - we replace REX_LOAD with REX_MM_LOAD for MMIO
  const char* macro = load_macro;
  static char mm_macro[64];
  if (check_mmio && mmio_check_x_form()) {
    // Replace "REX_LOAD_" with "REX_MM_LOAD_"
    if (strncmp(load_macro, "REX_LOAD_", 9) == 0) {
      snprintf(mm_macro, sizeof(mm_macro), "REX_MM_LOAD_%s", load_macro + 9);
      macro = mm_macro;
    }
  }

  print("\t{}.{} = {}(", r(insn.operands[0]), dest_type, macro);
  if (insn.operands[1] != 0)
    print("{}.u32 + ", r(insn.operands[1]));
  println("{}.u32);", r(insn.operands[2]));
}

void BuilderContext::emit_store_d_form(const char* store_macro, const char* src_type,
                                       bool check_mmio) {
  // D-form: STORE(rA + D, rS) where operands[0]=rS, operands[1]=D, operands[2]=rA
  // store_macro should be like "REX_STORE_U8" - we replace REX_STORE with REX_MM_STORE for MMIO
  std::string macro = store_macro;
  const bool mmio = check_mmio && mmio_check_d_form();
  if (mmio) {
    // Replace "REX_STORE_" with "REX_MM_STORE_"
    if (strncmp(store_macro, "REX_STORE_", 10) == 0)
      macro = std::string("REX_MM_STORE_") + (store_macro + 10);
  }
  const std::string args = d_form_args(macro, mmio);
  println("\t{}({}, {}.{});", macro, args, r(insn.operands[0]), src_type);
}

void BuilderContext::emit_store_x_form(const char* store_macro, const char* src_type,
                                       bool check_mmio) {
  // X-form: STORE(rA + rB, rS) where operands[0]=rS, operands[1]=rA, operands[2]=rB
  // store_macro should be like "REX_STORE_U8" - we replace REX_STORE with REX_MM_STORE for MMIO
  const char* macro = store_macro;
  static char mm_macro[64];
  if (check_mmio && mmio_check_x_form()) {  // Use X-form specific check (operands[1] is base)
    // Replace "REX_STORE_" with "REX_MM_STORE_"
    if (strncmp(store_macro, "REX_STORE_", 10) == 0) {
      snprintf(mm_macro, sizeof(mm_macro), "REX_MM_STORE_%s", store_macro + 10);
      macro = mm_macro;
    }
  }

  print("\t{}(", macro);
  if (insn.operands[1] != 0)
    print("{}.u32 + ", r(insn.operands[1]));
  println("{}.u32, {}.{});", r(insn.operands[2]), r(insn.operands[0]), src_type);
}

}  // namespace rex::codegen

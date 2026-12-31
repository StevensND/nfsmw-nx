/**
 * @file        rex/codegen/builder_context.h
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <fmt/core.h>

#include <rex/codegen/config.h>
#include <rex/codegen/function_graph.h>

struct ppc_insn;

namespace rex::codegen {

class FunctionNode;

/// A setjmp site leaves these two markers in the body; FunctionGraph::emit replaces them once the
/// function's whole set of C++-local registers is known (BuilderContext::emit_function_call).
inline constexpr std::string_view kSetjmpSaveLocalsMarker = "/*REX_SETJMP_SAVE_LOCALS*/";
inline constexpr std::string_view kSetjmpRestoreLocalsMarker = "/*REX_SETJMP_RESTORE_LOCALS*/";

struct RecompilerLocalVariables {
  bool ctr{};
  bool xer{};
  bool reserved{};
  bool cr[8]{};
  bool r[32]{};
  bool f[32]{};
  bool v[128]{};
  bool env{};
  bool temp{};
  bool f_bits[32]{};
  bool v_temp{};
  bool ea{};

  /// Tracks which GPRs contain MMIO base addresses (bit N = rN is MMIO base)
  /// Set when lis loads a value with upper 16 bits >= 0x7F00 (address >= 0x7F000000)
  /// or when oris sets upper bits >= 0xC800 (address >= 0xC8000000)
  uint32_t mmio_base_regs{0};

  void set_mmio_base(size_t reg) {
    if (reg < 32)
      mmio_base_regs |= (1u << reg);
  }
  void clear_mmio_base(size_t reg) {
    if (reg < 32)
      mmio_base_regs &= ~(1u << reg);
  }
  bool is_mmio_base(size_t reg) const { return reg < 32 && (mmio_base_regs & (1u << reg)); }
};

/**
 * @brief CSR (Control/Status Register) flush mode state.
 *
 * Tracks the current MXCSR configuration for floating-point operations:
 * - **Unknown**: Initial state or after function call. Next FP/VMX instruction
 *   will emit a conditional mode check.
 * - **FPU**: Denormals preserved (flush-to-zero disabled). Used by scalar
 *   floating-point instructions (fadd, fmul, etc.)
 * - **VMX**: Denormals flushed to zero. Used by vector floating-point
 *   instructions (vaddfp, vmaddfp, etc.)
 */
enum class CSRState { Unknown, FPU, VMX };

/**
 * @brief Context passed to instruction builders during code generation.
 */
/// banjo-nx (fp_copy_forwarding): what the fneg / fabs / fnabs between an lfs and its stfs do to the single's bits:
/// (bits & keep) ^ flip.
struct FloatCopySign {
  uint32_t keep = 0xFFFFFFFFu;
  uint32_t flip = 0;
};

struct BuilderContext {
  /// Raw output buffer for code generation
  std::string& out;

  /// Emission context (binary, config, graph, resolver)
  const EmitContext& emitCtx;

  /// The function currently being recompiled (FunctionNode from graph)
  const FunctionNode& fn;

  /// The decoded instruction being processed (opcode, operands, disassembly)
  const ppc_insn& insn;

  /// Address of the current instruction in guest memory
  uint32_t base;

  /// Pointer to raw instruction data in the image
  const uint32_t* data;

  /// Tracks which registers need local variable declarations
  RecompilerLocalVariables& locals;

  /// Current CSR state for flush mode (FPU vs VMX)
  CSRState& csrState;

  /// Pointer to active jump table for bctr dispatch, or nullptr
  const JumpTable* activeJumpTable = nullptr;

  /// The addresses of the function that get a label (jump targets), or nullptr when the caller did not give them.
  const std::unordered_set<size_t>* labels = nullptr;

  /// Get the recompiler configuration
  const RecompilerConfig& config() const;

  /// renut-ultimate (2026-11-16, port 144; tw2de_nx's): exact_fp here (the option, or this function in
  /// exact_fp_functions), and the two diagnostics (rex/codegen/config.h).
  bool exact_fp() const;
  bool exact_fp_log() const;
  bool fp_origin_log() const;

  /// Get the function graph (single source of truth for function info)
  const FunctionGraph& graph() const;

  //=========================================================================
  // Register Accessors
  //=========================================================================

  /**
   * @brief Whether non-volatiles may be localized in the current function.
   * False when the function shares registers with an intra-function bl partner.
   */
  bool localizeNonVolatiles() const;

  /**
   * @brief Get expression for general-purpose register access.
   * @param index Register index (0-31)
   * @return "rN" for local variables, "ctx.rN" for context access
   */
  std::string r(size_t index);

  /**
   * @brief Get expression for floating-point register access.
   * @param index Register index (0-31)
   * @return "fN" for local variables, "ctx.fN" for context access
   */
  std::string f(size_t index);

  /**
   * @brief Get expression for vector register access.
   * @param index Register index (0-127, Xbox 360 extended VMX128)
   * @return "vN" for local variables, "ctx.vN" for context access
   */
  std::string v(size_t index);

  /**
   * @brief Get expression for condition register field access.
   * @param index CR field index (0-7)
   * @return "crN" for local variables, "ctx.crN" for context access
   */
  std::string cr(size_t index);

  /// Get expression for count register ("ctr" or "ctx.ctr")
  const char* ctr();

  /// Get expression for XER register ("xer" or "ctx.xer")
  const char* xer();

  /// Get expression for reservation register (used by lwarx/stwcx)
  const char* reserved();

  /// Get expression for scalar temporary variable (always "temp")
  const char* temp();

  /// Get expression for vector temporary variable (always "vTemp")
  const char* v_temp();
  /// fp_copy_pairs: the local that carries the bits an lfs loaded into float register `index` to its stores.
  std::string f_bits(size_t index);

  /// Get expression for setjmp environment storage (always "env")
  const char* env();

  /// Get expression for effective address temporary (always "ea")
  const char* ea();

  //=========================================================================
  // Output Helpers
  //=========================================================================

  /**
   * @brief Print formatted text to the output buffer (no newline).
   * @tparam Args Format argument types (deduced)
   * @param fmt Format string with {} placeholders
   * @param args Values to substitute into placeholders
   */
  template <class... Args>
  void print(fmt::format_string<Args...> fmt, Args&&... args) {
    fmt::vformat_to(std::back_inserter(out), fmt.get(), fmt::make_format_args(args...));
  }

  /**
   * @brief Print formatted text to output buffer with newline.
   * @tparam Args Format argument types (deduced)
   * @param fmt Format string with {} placeholders
   * @param args Values to substitute into placeholders
   */
  template <class... Args>
  void println(fmt::format_string<Args...> fmt, Args&&... args) {
    fmt::vformat_to(std::back_inserter(out), fmt.get(), fmt::make_format_args(args...));
    out += '\n';
  }

  //=========================================================================
  // Code Generation Helpers
  //=========================================================================

  /**
   * @brief Check if current D-form load/store targets MMIO address.
   *
   * Checks: next instruction is eieio, or operands[2] (base register) is MMIO base.
   *
   * @return true if this is an MMIO access
   */
  bool mmio_check_d_form();

  /**
   * @brief Check if current X-form load/store targets MMIO address.
   *
   * Checks: next instruction is eieio, or operands[1]/operands[2] is MMIO base.
   *
   * @return true if this is an MMIO access
   */
  bool mmio_check_x_form();

  /**
   * @brief Find pre-resolved call target for an instruction site.
   * @param site Address of the call/branch instruction
   * @return Pointer to CallTarget if found, nullptr otherwise
   *
   * Searches the FunctionNode's calls and tailCalls for a matching site.
   */
  const CallTarget* findCallTarget(uint32_t site) const;

  /// The name emit_function_call() calls the target by ("__imp__XexGetProcedureAddress"); empty for one that is neither a
  /// function nor an import.
  std::string calleeName(const CallTarget& target) const;

  /**
   * @brief Emit C++ code for a function call.
   * @param address Target function address
   *
   * Uses pre-resolved CallTarget from FunctionNode when available.
   * Falls back to symbol lookup for backward compatibility.
   * Handles special cases like setjmp/longjmp and __restgprlr_N functions.
   */
  void emit_function_call(uint32_t address);

  /**
   * @brief Hand this function's localized registers to a callee that reads them from ctx.
   *
   * A share_registers callee (an SEH funclet, or a tail fragment the analyzer split off
   * its owner) reads its owner's live non-volatiles, cr fields, ctr and xer from ctx. With
   * those localized, ctx does not hold them: copy them in before the call. ctx is put back
   * afterwards, because a share_registers function higher up the stack keeps its own
   * non-volatiles there and the callee's epilogue restores nothing it can see.
   * Nothing is emitted in a function that does not localize anything.
   * @param call        the C++ statement(s) that make the call
   * @param copyBack    also take r/f/v back from ctx into the locals (bl, not tail)
   * @param indent      leading tabs of the emitted lines
   */
  /// non_volatile_as_local_exclude (or a __save*/__rest* helper): non-volatiles stay in ctx.
  bool keepsNonVolatilesInCtx() const;
  /// A save/restore helper whose register range covers a non_volatile_as_local_keep register.
  bool helperCoversKeptRegister(const std::string& name) const;

  /// Port 1047: a share_registers function with a frame of its own: its first branch, within its first 16 instructions, calls a
  /// __save* helper. (A fragment of its owner has no such start.)
  bool sharesButSavesItself() const;

  void emit_call_sharing_registers(const std::string& call, bool copyBack, const char* indent);

  /// True if this function keeps anything in locals that a sharing callee would need.
  bool localizesAnything() const;

  /// True if r0/r2/r11/r12/f0/v32-v63 are locals here (non_argument_as_local, and the function
  /// does not share its registers).
  bool localizeNonArguments() const;

  /// True if a function keeps r0/r2/r11/r12/f0/v32-v63 in ctx under non_argument_as_local: a
  /// non_argument_as_local_keep entry, or an SDK __save* / __rest* helper (they take r12/r11 arguments).
  bool keepsNonArgumentsInCtx(const FunctionNode& function) const;

  /**
   * @brief Hand this function's localized r0/r2/r11/r12/f0/v32-v63 to a callee that keeps them in ctx.
   *
   * The non_argument_as_local counterpart of emit_call_sharing_registers for a callee that only keeps
   * these registers in ctx (keepsNonArgumentsInCtx): the callee may read an argument there (the stack
   * probe's frame size in r12) and leaves its results there. The localized ones are copied in before
   * the call and, for a bl, taken back afterwards; ctx is put back as before. Nothing is emitted in a
   * function that does not localize them. (sa2-nx, via peggle2-nx.)
   * @param call        the C++ statement(s) that make the call
   * @param copyBack    take the registers back from ctx into the locals (bl, not tail)
   * @param indent      leading tabs of the emitted lines
   */
  void emit_call_handing_non_arguments(const std::string& call, bool copyBack, const char* indent);

  /**
   * @brief Emit C++ code for a conditional branch.
   * @param not_ If true, invert the condition
   * @param cond Condition field name ("eq", "lt", "gt")
   *
   * Emits either `goto loc_X` for intra-function branches or a function
   * call for inter-function branches.
   */
  void emit_conditional_branch(bool not_, std::string_view cond);

  /**
   * @brief Emit CSR flush mode change if needed.
   * @param enable true for VMX mode (flush-to-zero), false for FPU mode
   */
  void emit_set_flush_mode(bool enable);

  /// A floating-point move (lfd/stfd forms, stfiwx, fmr, fabs, fnabs, fneg): only bits move, so with
  /// fp_moves_modeless no flush-mode switch is emitted (sa2-nx round 7). Otherwise FPU mode as before.
  void emit_flush_mode_for_move();

  /// fp_copy_pairs: this lfs / lfsx takes the copy form: its bits go to the register's bits local and the register
  /// gets its value through rex::ppc::SingleToDoublePure, with no mode statement. Every lfs / lfsx does where the
  /// form pays (float_copy_pair_pays) and no mid-asm hook stands at it.
  bool float_copy_pair_load() const;
  /// fp_copy_pairs: where the copy forms are taken. VMX mode known to be current (the plain form would switch off
  /// and back; certain to pay), and with fp_copy_only_functions also an unknown mode in a copy-only function (a
  /// bet: see RecompilerConfig::fpCopyOnlyFunctions for what it cost in SA2).
  bool float_copy_pair_pays() const;
  /// fp_copy_pairs: a function with no instruction that needs FPU mode whose every lfs / stfs form is an
  /// lfs / lfsx or a store of loaded bits (a structure or matrix copy). With the copy forms it has no mode
  /// statement at all.
  bool function_is_copy_only() const;

  /// fp_copy_pairs: this stfs / stfsx writes loaded bits: its register still holds what an lfs / lfsx of the
  /// same block put there (see RecompilerConfig::fpCopyPairs), and the form pays. It writes
  /// rex::ppc::QuietSingleBits of the register's bits local, without a conversion and without a mode statement.
  bool float_copy_pair_store(FloatCopySign* sign = nullptr) const;

  /// An lfs/stfs form: true when the conversion must go through rex::ppc::SingleToDoubleAnyMode /
  /// DoubleToSingleAnyMode (fp_moves_modeless with VMX mode current: no switch); otherwise switches to FPU mode as
  /// before and returns false (the plain conversion).
  bool single_conversion_any_mode();

  /// fp_compares_modeless (sasrt-nx): an instruction whose result the flush mode cannot change (fcfid: integer
  /// to double; fctiwz / fctidz: truncation, a denormal gives 0 either way; fsel through its bit test): no switch
  /// and no check, and the tracked mode stays what it was. Without the option FPU mode as before.
  void emit_flush_mode_for_modeless();

  /// fcmpu / fcmpo / frsp: true when the any-mode form must be emitted (fp_compares_modeless with VMX mode current:
  /// no switch); otherwise switches to FPU mode as before and returns false (the plain form).
  bool compare_any_mode();

  /// fp_mode_lookahead: what the code after this instruction needs, in address order within its block: kVmx when
  /// the next instruction that needs a particular flush mode is a VMX float instruction, kFpu when it is a scalar
  /// instruction without an any-mode form or the third scalar single operation in a row (a run that long switches
  /// once instead), kNone when a branch, a call, the end of the block or 24 instructions come first. Instructions
  /// with any-mode forms (float loads and stores, frsp, fcmpu) and instructions the mode cannot change do not count.
  /// The answer only chooses between two exact forms of the current instruction.
  enum class FloatDemand { kNone, kFpu, kVmx };
  FloatDemand next_float_demand() const;

  /// fp_mode_lookahead: whether the function has a VMX float instruction at all. A function without one is scalar
  /// code: its float loads, stores and compares keep the plain forms behind one mode check, as before the option
  /// (unless it is mode-free, below).
  bool function_has_vmx_float() const;

  /// fp_mode_lookahead: a function with no instruction that needs FPU mode (no scalar arithmetic at all: getters,
  /// setters, float copies, compares) and at most 8 float loads / stores / frsp / fcmpu. With their any-mode forms
  /// such a function never touches the mode, whatever its caller left; with the plain forms it switched to FPU
  /// mode for nothing when called from vector code, and the caller switched back.
  bool function_is_mode_free() const;

  /// fp_mode_lookahead: an lfs / stfs / frsp / fcmpu takes its any-mode form: the mode is not known to be FPU, and
  /// the next instruction that needs a mode is a VMX one, or there is none before the next branch and the function
  /// mixes scalar and vector float code (where the mode flips; in a scalar function the single check is cheaper
  /// than a test per conversion).
  bool conversion_prefers_any_mode() const;

  /// fadds / fsubs / fmuls / fdivs: true when the any-mode form must be emitted (fp_mode_lookahead, the mode is not
  /// known to be FPU, and vector code follows after at most one more such operation: no switch, the tracked mode
  /// stays); otherwise switches to FPU mode as before and returns false.
  bool arithmetic_any_mode();

  /// Emit mid-asm hook if configured for current address
  void emit_mid_asm_hook();

  /// Check if mid-asm hook exists for current address
  bool has_mid_asm_hook() const;

  /// Clear active jump table pointer (used after processing a switch)
  void reset_switch_table() { activeJumpTable = nullptr; }

  //=========================================================================
  // Vector (SIMD) Code Generation Helpers
  //=========================================================================

  /**
   * @brief Emit binary float vector operation: vD = op(vA, vB)
   * @param simd_op The SIMDE function name (e.g., "add_ps", "sub_ps", "mul_ps")
   *
   * Emits: simde_mm_store_ps(vD.f32, simde_mm_OP(load(vA.f32), load(vB.f32)));
   * Uses operands[0]=vD, operands[1]=vA, operands[2]=vB from current instruction.
   */
  void emit_vec_fp_binary(const char* simd_op);

  /**
   * @brief Emit unary float vector operation: vD = op(vA)
   * @param simd_expr SIMDE expression for the operation (will be wrapped in store)
   *
   * Use when the operation is more complex than a single function call.
   * Emits: simde_mm_store_ps(vD.f32, EXPR);
   * Uses operands[0]=vD, operands[1]=vA from current instruction.
   * Example: emit_vec_fp_unary_expr("simde_mm_sqrt_ps(simde_mm_load_ps({vA}.f32))")
   */
  void emit_vec_fp_unary_expr(std::string_view simd_expr);

  /**
   * @brief Emit binary integer vector operation: vD = op(vA, vB)
   * @param simd_op The SIMDE function name (e.g., "add_epi16", "and_si128")
   * @param element_type The vector element type suffix (e.g., "u8", "s16", "u32")
   *
   * Emits: simde_mm_store_si128((simde__m128i*)vD.TYPE, simde_mm_OP(load(vA), load(vB)));
   * Uses operands[0]=vD, operands[1]=vA, operands[2]=vB from current instruction.
   */
  void emit_vec_int_binary(const char* simd_op, const char* element_type);

  /**
   * @brief Emit binary integer vector operation with swapped operands: vD = op(vB, vA)
   * @param simd_op The SIMDE function name
   * @param element_type The vector element type suffix
   *
   * Same as emit_vec_int_binary but swaps vA and vB order (useful for andnot, etc.)
   */
  void emit_vec_int_binary_swapped(const char* simd_op, const char* element_type);

  /**
   * @brief Emit variable shift: vD = rex::ppc::simde_mm_{shift_dir}_{element_type}(vA, vB & mask)
   * @param shift_dir The shift direction ("sllv", "srlv", or "srav")
   * @param element_type The SIMDE element type suffix ("epi16")
   * @param mask_value Shift amount mask (e.g., 0xF for 16-bit)
   *
   * Uses the custom rex:: variable shift helpers (simde_mm_{sllv,srlv,srav}_epi16).
   * Uses operands[0]=vD, operands[1]=vA, operands[2]=vB from current instruction.
   */
  void emit_vec_var_shift(const char* shift_dir, const char* element_type, uint32_t mask_value);

  //=========================================================================
  // Memory (Load/Store) Code Generation Helpers
  //=========================================================================

  /**
   * @brief Emit load with D-form addressing: rD = LOAD(rA + offset)
   * @param load_macro The load macro name (e.g., "REX_LOAD_U8", "REX_LOAD_U32")
   * @param dest_type The destination type suffix (e.g., "u64", "s64")
   * @param check_mmio If true, uses mmio_load() to detect memory-mapped I/O
   *
   * Uses operands[0]=rD, operands[1]=offset (D), operands[2]=rA from current instruction.
   * If rA (operands[2]) is 0, omits the base register addition.
   */
  void emit_load_d_form(const char* load_macro, const char* dest_type, bool check_mmio = true);

  /**
   * @brief Address arguments of a D-form access (operands[1]=D, operands[2]=rA).
   * @param macro In: REX_LOAD_x or REX_STORE_x name. Out: the name to print. With dform_disp_split (and rA != 0,
   *        not MMIO) it becomes REX_LOAD_D_x or REX_STORE_D_x and the result is "rA.u32, D"; otherwise the
   *        result is "rA.u32 + D" ("D" when rA == 0).
   */
  std::string d_form_args(std::string& macro, bool mmio);

  /**
   * @brief Emit load with X-form addressing: rD = LOAD(rA + rB)
   * @param load_macro The load macro name
   * @param dest_type The destination type suffix
   * @param check_mmio If true, uses mmio_load_x_form() to detect memory-mapped I/O
   *
   * Uses operands[0]=rD, operands[1]=rA, operands[2]=rB from current instruction.
   * If rA (operands[1]) is 0, omits the first register addition.
   */
  void emit_load_x_form(const char* load_macro, const char* dest_type, bool check_mmio = true);

  /**
   * @brief Emit store with D-form addressing: STORE(rA + offset, rS)
   * @param store_macro The store macro name (e.g., "REX_STORE_U8")
   * @param src_type The source type suffix (e.g., "u8", "u32")
   * @param check_mmio If true, uses mmio_store() to detect memory-mapped I/O
   *
   * Uses operands[0]=rS, operands[1]=offset (D), operands[2]=rA from current instruction.
   */
  void emit_store_d_form(const char* store_macro, const char* src_type, bool check_mmio = true);

  /**
   * @brief Emit store with X-form addressing: STORE(rA + rB, rS)
   * @param store_macro The store macro name
   * @param src_type The source type suffix
   * @param check_mmio If true, uses mmio_store() to detect memory-mapped I/O
   *
   * Uses operands[0]=rS, operands[1]=rA, operands[2]=rB from current instruction.
   */
  void emit_store_x_form(const char* store_macro, const char* src_type, bool check_mmio = true);
};
}  // namespace rex::codegen
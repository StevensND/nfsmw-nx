// renut-ultimate (2026-12-14, game-code idea 267; rex/ppc/fixed_ctx.h): the way from host code into the generated code, which finds the
// guest registers (PPCContext) in x27 instead of taking them as an argument and keeping them.
//
// RexGuestCall(ctx, base, function): x27 = ctx, function(ctx, base), the caller's x27 back. x27 is a register a function has to leave as it
// found it, and the generated code never writes it, so it lasts over everything the game calls: the hooks, the kernel's functions, a guest
// thread's switch to another and back, a host fiber's (both save it). A hook that calls the game again comes through here again, also
// with a PPCContext of its own. The .cfi lines let an exception thrown in a hook pass through.
//
// In assembly because x27 may not be declared in host code. Not in an LTO link (app/CMakeLists.txt, _banjo_sdk_no_lto): its symbol is
// in top-level assembly.
#include <rex/platform.h>

#if REX_PLATFORM_SWITCH && defined(__aarch64__)
__asm__(
    ".pushsection .text.hot.rex_guest_call, \"ax\", %progbits\n"
    ".p2align 4\n"
    ".globl RexGuestCall\n"
    ".type RexGuestCall, %function\n"
    "RexGuestCall:\n"
    "  .cfi_startproc\n"
    "  stp x27, x30, [sp, #-16]!\n"
    "  .cfi_def_cfa_offset 16\n"
    "  .cfi_offset 27, -16\n"
    "  .cfi_offset 30, -8\n"
    "  mov x27, x0\n"
    "  blr x2\n"
    "  ldp x27, x30, [sp], #16\n"
    "  .cfi_restore 30\n"
    "  .cfi_restore 27\n"
    "  .cfi_def_cfa_offset 0\n"
    "  ret\n"
    "  .cfi_endproc\n"
    ".size RexGuestCall, . - RexGuestCall\n"
    ".popsection\n");

#if defined(RENUT_FIXED_CTX_CHECK)
#include <cstdlib>
#include <rex/logging.h>

// A function of the game found another PPCContext in x27 than in its argument: host code called it without RexGuestCall.
extern "C" [[noreturn, gnu::cold]] void RexCtxMismatch(const char* function, const void* argument, const void* fixed, const void* caller) {
  extern char __start__[];  // (the program's first byte: the caller's place in its symbol list)
  REXLOG_CRITICAL("[fixed ctx] {}: its argument is {}, x27 holds {}; called from +{:#x}", function, argument, fixed,
                  reinterpret_cast<uintptr_t>(caller) - reinterpret_cast<uintptr_t>(__start__));
  rex::FlushLogging();
  std::abort();
}
#endif
#endif

// Port 1044 (spongebob-nx F11 and Enslaved-NX F11, 2026-12-26): the PC checks of the generated code, for a game's other modules.
//
// On the PC a game's other guest modules (a manifest's [[modules]], generated/dll_targets.cmake) are shared libraries, and a DLL does not
// see the program's own variables and functions. What the post-codegen steps leave in the PC's generated code (banjo_codegen_checks.cpp:
// the counters and the reports of a wrong proof) is in the program, so a module with such a check did not link. Each module gets these:
// the same names, the same "[enhancements] DIFFERENCE" lines through the runtime's log, which program and modules share. The censuses
// count nothing in a module (their tables, keys and reports are the program's); their names are here so that census builds link too.
//
// Added to each module's target by app/CMakeLists.txt; not on the Switch (its modules are linked into the program, and its generated code
// has none of these checks). tools/tests/module_checks_test.py compares the names with banjo_codegen_checks.cpp's.
#include <atomic>
#include <cstdint>

#include <rex/logging.h>

#if !defined(__SWITCH__)

namespace {
// The first 16 of each kind are logged, as in the program.
bool First(std::atomic<uint64_t>& kind) { return kind.fetch_add(1, std::memory_order_relaxed) < 16; }
std::atomic<uint64_t> g_flush_flow, g_r1, g_lr_write, g_stack_fwd, g_call_fwd, g_ro, g_promoted;
}  // namespace

extern "C" {
volatile unsigned long long g_rex_ro_checked = 0;
volatile unsigned long long g_rex_promoted_calls = 0;
unsigned char g_rex_indirect_census = 0;  // (never set: no census in a module)
unsigned char g_rex_cas_census = 0;       // (the same)
volatile unsigned long long g_rex_flush_flow_checked = 0;
volatile unsigned long long g_rex_r1_checked = 0;
volatile unsigned long long g_rex_lr_write_checked = 0;
volatile unsigned long long g_rex_stack_fwd_checked = 0;
volatile unsigned long long g_rex_call_fwd_checked = 0;
volatile unsigned long long g_rex_diet_census[6] = {};
volatile unsigned long long g_rex_nx_census[64] = {};

void RexIndirectCensus(unsigned, unsigned, unsigned) noexcept {}
void RexNxCasCensus(const void*) {}
void RexStaleHit(uint32_t, uint64_t, int) {}

void RexFlushFlowMismatch(int on) noexcept {
  if (First(g_flush_flow))
    REXLOG_ERROR("[enhancements] DIFFERENCE (module): flush-mode flow: a check proven redundant had to switch the mode {} (return "
                 "address {})",
                 on ? "on" : "off", static_cast<const void*>(__builtin_return_address(0)));
}

void RexR1Mismatch(unsigned long long expected, unsigned long long got) noexcept {
  if (First(g_r1))
    REXLOG_ERROR("[enhancements] DIFFERENCE (module): r1 mirror: a callee returned with r1 {:#x}, the caller's mirror holds {:#x} "
                 "(return address {})",
                 got, expected, static_cast<const void*>(__builtin_return_address(0)));
}

void RexLrWriteMismatch(unsigned long long held, unsigned long long written) noexcept {
  if (First(g_lr_write))
    REXLOG_ERROR("[enhancements] DIFFERENCE (module): link-register write-back proven redundant: ctx.lr {:#x}, the epilogue writes "
                 "{:#x} (return address {})",
                 held, written, static_cast<const void*>(__builtin_return_address(0)));
}

[[gnu::noinline]] void RexStackFwdMismatch(unsigned address) noexcept {
  if (First(g_stack_fwd))
    REXLOG_ERROR("[enhancements] DIFFERENCE (module): stack forwarding: the vector load of the stack slot at {:08X} does not read the "
                 "four words its stores wrote (return address {})",
                 address, static_cast<const void*>(__builtin_return_address(0)));
}

[[gnu::noinline]] void RexCallFwdMismatch(unsigned address, unsigned long long kept, unsigned long long loaded) noexcept {
  if (First(g_call_fwd))
    REXLOG_ERROR("[enhancements] DIFFERENCE (module): call reload forwarding: the reload of {:08X} after a call reads {:X}, the value "
                 "kept from before the call is {:X} (return address {})",
                 address, loaded, kept, static_cast<const void*>(__builtin_return_address(0)));
}

void RexRoMismatch(unsigned address) noexcept {
  if (First(g_ro))
    REXLOG_ERROR("[enhancements] DIFFERENCE (module): read-only constants: guest memory at {:08X} does not hold the constant the "
                 "generated code uses",
                 address);
}

void RexPromotedMismatch(unsigned target) noexcept {
  if (First(g_promoted))
    REXLOG_ERROR("[enhancements] DIFFERENCE (module): promoted indirect call: the dispatch table's entry for {:08X} is not the "
                 "function the generated code calls",
                 target);
}
}  // extern "C"

thread_local int g_rex_poison_store = 0;

#endif

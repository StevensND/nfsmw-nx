/**
 * @file        rex/core/exception_handler_switch.cpp
 * @brief       ExceptionHandler for Horizon, on top of a single __libnx_exception_handler
 *
 * How a fault arrives on Horizon, which is not how it does on POSIX
 *
 * All measured on the console (see docs/platform-notes.md), not assumed:
 *
 *  - There are no signals. A fault reaches __libnx_exception_handler, which libnx calls
 *    as a normal function on a stack of its own.
 *  - Returning from it kills the process. To continue, RexResumeFromException
 *    (resume_ctx.h) raises a trap exception and the entry below returns the corrected
 *    context with svcReturnFromException.
 *  - The ESR carries the WnR bit (read or write) but arrives with ISV = 0: it gives
 *    neither the register nor the size. Emulating an access requires decoding.
 *  - libnx accepts a single handler. What on POSIX are separate signal handlers (this
 *    one and the SEH one) must all go through here.
 *
 * The decision order, and why
 *
 *  0. Uncommitted guest physical memory -> 4 MB is committed and the access retried.
 *     Physical memory is no longer committed in full at startup: on Horizon those
 *     512 MB are counted once for each of the 360's five views and the kernel ends
 *     up refusing allocations (see xmemory.cpp).
 *
 *  1. Read from a watched guest page -> emulated through the shadow and never reaches
 *     the SDK. It has to be like this: on Switch a read-only page is unmapped, and if
 *     the fault reached the MMIO handler, it would see kReadOnly, conclude that another
 *     thread already removed the watch and retry the instruction... which would fault
 *     again, forever.
 *
 *  2. The handlers installed by the SDK (MMIO, write watching), in installation order,
 *     as on POSIX.
 *
 *     If one reports "handled" and leaves the PC where it was (that is, asks for a
 *     retry), whether the page ended up mapped is checked right then. If it did not,
 *     the retry would loop forever, so it is emulated through the shadow. This covers
 *     the case where remapping from the handler does not work on Horizon, without
 *     relying on heuristics.
 *
 *  3. SEH, if in use. See seh_switch.cpp.
 *
 *  4. Fatal: registers, address and stack to <NRO folder>/logs/rex/rex_crash.log, and
 *     error 2345-0102 on screen.
 *
 * Faults on several threads at once, and why they broke the game
 *
 * libnx has one exception stack and one dump, both global. With a single thread that
 * works; here it does not. The profiler counts hundreds or thousands of faults per
 * second spread over twenty-odd threads, so two coincide every so often, and then:
 *
 *  - the second thread writes its dump over the first one's, and the first resumes
 *    with the second one's registers (silent guest corruption, impossible to track);
 *  - both run on the same stack and overwrite each other's frames.
 *
 * Measured on the console while loading a race: two threads inside the handler with
 * their sp 0xD0 apart, one waiting for the guest memory lock and the other with a
 * mutex pointer turned into 1. The latter killed the process (report in
 * rex_crash.log, 2345-0102).
 *
 * Fix: REX_EXC_SLOTS stack + dump sets. The entry takes a free one with
 * ldaxr/stlxr, points the dump and sp at it, and stores the slot number in pad[0] of
 * the dump. On resume, the trap branch reads it from the copy and releases the slot:
 * at that point the thread no longer runs on that stack, so another one can take it
 * without overwriting anything. If none is free it waits; waiting is better than
 * corrupting.
 */

#include <rex/platform.h>

#if REX_PLATFORM_SWITCH

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <utility>

#include <rex/exception_handler.h>

#include <switch.h>

#include "guest_memory_switch.h"
#include "resume_ctx.h"
#include "rex_decode.h"
#include "crash_format.h"             // port 2073
#include "commit_first_touch_rule.h"  // port 960
#include "transient_fault_rule.h"     // port 1260

/* Provided by seh_switch.cpp. Returns true if it redirected execution. */
extern "C" bool RexSwitchSehHandleFault(ThreadExceptionDump* ctx);

/* Performance profiler counters (switch_perf.cpp). */
extern "C" void RexSwitchPerfCount(unsigned id);
// rexglue log folder, ending in '/' (switch_crash_hooks.c).
extern "C" const char* RexSwitchLogDir(void);
extern "C" size_t RexLogUnwrittenTail(char* out, size_t cap);  // logging.cpp (log_file_writer)

/*
 * The exception slots: one stack and one dump per thread faulting at the same time. See the header.
 * The sizes are powers of two on purpose, so the assembly reaches slot N with a shift rather than a
 * multiplication.
 *
 * Eight is plenty: measurements never showed more than two threads inside the handler at once, and
 * they are 512 KB of .bss, which take no space in the NRO.
 */
#define REX_EXC_SLOTS 8
#define REX_EXC_STACK 0x10000   /* 64 KB per slot -> shift of 16 */
#define REX_EXC_DUMP 0x400  /* the dump takes 0x340 -> shift of 10 */

extern "C" {
alignas(16) uint8_t g_rex_exc_stacks[REX_EXC_SLOTS][REX_EXC_STACK];
alignas(16) uint8_t g_rex_exc_dumped[REX_EXC_SLOTS][REX_EXC_DUMP];
alignas(16) uint32_t g_rex_exc_busy[REX_EXC_SLOTS];
/*
 * NEON across the user exception windows.
 *
 * Measured in the Horizon kernel sources (mesosphere kern_k_scheduler_asm.s): when a thread that is
 * inside a user exception handler is preempted outside an SVC, only the callee-saved FPU registers
 * (q8-q15) are saved; q0-q7 and q16-q31 come back from a stale save area. The entry below runs in
 * that state until its first svcReturnFromException, and the resume branch runs in it again until
 * the last one. Mass Effect crashed on a guest pointer that a recompiled function held in v29 across
 * three emulated reads: it came back as {0, 0x3ECCCCCD}.
 *
 * With g_rex_exc_neon_fix set, the entry stores NEON first thing (the kernel lets only one thread of
 * the process be in a user exception at a time, so one buffer is enough) and dumps from that copy,
 * and the resume branch reloads NEON from the dump copy right before svcReturnFromException. That
 * narrows both windows to a few instructions; RexSwitchNeonProbe measures the effect.
 */
alignas(16) uint8_t g_rex_exc_neon_tmp[512];
uint32_t g_rex_exc_neon_fix = 1;

/*
 * Set by the guest memory layer (xmemory.cpp). Called from the fault handler, in normal mode, when a
 * watched page has been read through emulation kHotReadThreshold times in a row: it treats the page
 * as written (the GPU caches drop that one page and re-upload it on next use) so it is mapped again
 * and further reads stop faulting. Returns whether a watch was removed.
 */
bool (*g_rex_hot_read_hook)(uint64_t host_address) = nullptr;
uint64_t g_rex_hot_read_unwatches = 0;

/*
 * kanelynch-nx (2026-12-05): the emulated-read census (the title's cvar switch_read_fault_census, read by name in
 * switch_perf.cpp). Kane & Lynch's first console profile had ~95,000 emulated reads a second with the hot-read
 * unwatch in place: pages watched again as fast as they are read. Per 10 s the profile names the guest pages read
 * through the shadow most often and the host code that read them, and how often the unwatch hook removed a watch.
 * Only one thread of the process is inside a user exception at a time (above), so the tables need no atomics.
 */
uint32_t g_rex_read_census = 0;
// Port 960 (renut-ultimate, 2026-12-19): step (3) also commits the guest window's uncommitted physical memory that
// RexGmQueryProtect answers as found with no access (commit_first_touch_rule.h). 1 from the start; the app's key
// switch_commit_on_first_touch (LatchUltimateSwitches) may turn it off.
uint32_t g_rex_commit_first_touch = 1;

/*
 * Port 991 (nfsmw-nx, StevensND, and tekken6-nx, xsaja; 2026-12-26): libnx's own definition of this word is weak and 0,
 * and with it the entry below gives up on every fault while a debug handle is open on the process. The watches of guest
 * memory fault on purpose, so the game closed at the next write to a watched page as soon as Switch Frame Tap, a cheat
 * tool (dmnt:cht, EdiZon, Breeze) or any other debugger attached. 1: faults are handled as without one. The kernel comes
 * here first either way; a fault nobody can handle still ends in the crash report. switch_exceptions_with_debugger =
 * false puts libnx's 0 back (memory_switch.cpp, before the first watch).
 */
uint32_t __nx_exception_ignoredebug = 1;
// Port 1260: a fault on the host's own memory that the kernel's own list contradicts is tried again (TransientFaultRetry).
// memory_switch.cpp sets it from switch_transient_fault_retry.
uint32_t g_rex_transient_fault_retry = 1;
uint32_t g_rex_transient_fault_repair = 0;  // port 1292
struct RexReadCensusSlot {
  uint64_t key;
  uint32_t count;
};
RexReadCensusSlot g_rex_read_pages[2048];
RexReadCensusSlot g_rex_read_pcs[2048];
uint64_t g_rex_read_census_total = 0, g_rex_read_census_unwatched = 0, g_rex_read_census_dropped = 0;
}

namespace {
void ReadCensusAdd(RexReadCensusSlot* table, uint64_t key) {
  const uint64_t h = (key * 0x9E3779B97F4A7C15ull) >> 53;  // 11 bits
  for (uint32_t probe = 0; probe < 16; ++probe) {
    RexReadCensusSlot& s = table[(h + probe) & 2047];
    if (s.count == 0) {
      s.key = key;
      s.count = 1;
      return;
    }
    if (s.key == key) {
      ++s.count;
      return;
    }
  }
  ++g_rex_read_census_dropped;
}
}  // namespace

extern "C" void RexReadCensusDump(FILE* f) {
  if (!g_rex_read_census || !f) return;
  const auto top = [&](RexReadCensusSlot* table, const char* what, bool pc) {
    RexReadCensusSlot best[16] = {};
    for (uint32_t i = 0; i < 2048; ++i) {
      const RexReadCensusSlot s = table[i];
      if (!s.count) continue;
      for (int k = 0; k < 16; ++k) {
        if (s.count > best[k].count) {
          for (int m = 15; m > k; --m) best[m] = best[m - 1];
          best[k] = s;
          break;
        }
      }
      table[i] = {};
    }
    std::fprintf(f, "     read census, %s:", what);
    for (const auto& b : best) {
      if (!b.count) break;
      if (pc)
        std::fprintf(f, " image+0x%" PRIx64 " x%u;", b.key, b.count);
      else
        std::fprintf(f, " %08" PRIx64 " x%u;", b.key << 12, b.count);
    }
    std::fprintf(f, "\n");
  };
  std::fprintf(f, "     read census (switch_read_fault_census): %" PRIu64 " emulated reads, %" PRIu64
               " of them unwatched their page, %" PRIu64 " not tallied (tables full)\n",
               g_rex_read_census_total, g_rex_read_census_unwatched, g_rex_read_census_dropped);
  top(g_rex_read_pages, "guest pages", false);
  top(g_rex_read_pcs, "the reading code", true);
  g_rex_read_census_total = g_rex_read_census_unwatched = g_rex_read_census_dropped = 0;
}

static_assert(sizeof(ThreadExceptionDump) <= REX_EXC_DUMP,
              "the dump no longer fits in the slot");
static_assert(REX_EXC_SLOTS == 8, "the assembly compares against 8 by hand");

/*
 * The exception entry, replacing libnx's
 *
 * libnx defines __libnx_exception_entry as a weak symbol, and crt0 jumps to it with x0 = exception
 * type and x1 = kernel frame. This is libnx 4.12's one instruction by instruction (read from the
 * linked binary), with one extra branch at the start: if the frame's pc is RexResumeTrap, the
 * exception is the resume from resume_ctx.h, not a fault. Then x0-x8, lr, sp, pc and pstate are
 * copied into the frame from the dump x8 points to, and it returns with svcReturnFromException
 * without touching x9-x29 or NEON, which already hold their values.
 *
 * The rest is libnx's: bail out if a debugger is attached (unless __nx_exception_ignoredebug), copy
 * the frame and the live registers to __nx_exceptiondump, and return from the kernel to
 * RexExceptionReturnEntry on the exception stack with x0 pointing to the dump.
 *
 * renut-ultimate port 738 (pgr4-nx, 2026-12-12): in a .text.unlikely section, the group libnx's switch.ld (and the
 * RENUT_SWITCH_BOLT layout's switch-bolt.ld, which keeps libnx's .text) puts right after crt0. Not .crt0 itself: crt0
 * comes from libnx.a, after the game's objects, so a .crt0 of ours went in front of it and _start was no longer at
 * offset 0. crt0 reaches this entry with a plain `b`, whose range is 128 MB: in a bigger binary (pgr4-nx's
 * instrumented PGO build, 221 MB, the entry at 163 MB) the linker put a veneer in between (adrp x16 / add x16 / br x16),
 * so every exception reached here with x16 already overwritten by the entry's address, the dump kept that value and
 * the resume gave it back: a handled fault (a dcbz128 on a watched page, in sub_826A4F50's copy loop) left the game's
 * code with x16 wrong, and its next load read a host address as a guest one. For the same reason the way out is the
 * svc itself (svcReturnFromException is `svc 0x28`), not a `bl` that can need a veneer of its own. Check a build with
 * tools/tests/exception_entry_reach_test.py.
 */
__asm__(".pushsection .text.unlikely.rex_exception_entry, \"ax\", %progbits\n"
        ".balign 4\n"
        ".global __libnx_exception_entry\n"
        ".type __libnx_exception_entry, %function\n"
        "__libnx_exception_entry:\n"
        "    cbz  x1, .Lrex_exc_abort\n"
        "    adrp x2, g_rex_exc_neon_fix\n"
        "    ldr  w3, [x2, :lo12:g_rex_exc_neon_fix]\n"
        "    cbz  w3, .Lrex_exc_neon_saved\n"
        "    adrp x2, g_rex_exc_neon_tmp\n"
        "    add  x2, x2, :lo12:g_rex_exc_neon_tmp\n"
        "    stp  q0, q1, [x2, #0]\n"
        "    stp  q2, q3, [x2, #32]\n"
        "    stp  q4, q5, [x2, #64]\n"
        "    stp  q6, q7, [x2, #96]\n"
        "    stp  q8, q9, [x2, #128]\n"
        "    stp  q10, q11, [x2, #160]\n"
        "    stp  q12, q13, [x2, #192]\n"
        "    stp  q14, q15, [x2, #224]\n"
        "    stp  q16, q17, [x2, #256]\n"
        "    stp  q18, q19, [x2, #288]\n"
        "    stp  q20, q21, [x2, #320]\n"
        "    stp  q22, q23, [x2, #352]\n"
        "    stp  q24, q25, [x2, #384]\n"
        "    stp  q26, q27, [x2, #416]\n"
        "    stp  q28, q29, [x2, #448]\n"
        "    stp  q30, q31, [x2, #480]\n"
        ".Lrex_exc_neon_saved:\n"
        "    ldr  x2, [x1, #88]\n"
        "    adrp x3, RexResumeTrap\n"
        "    add  x3, x3, :lo12:RexResumeTrap\n"
        "    cmp  x2, x3\n"
        "    b.eq .Lrex_exc_resume\n"
        /* debugger? svcGetInfo(InfoType_DebuggerAttached) preserving x9-x21 */
        "    stp  x9,  x10, [sp, #-16]!\n"
        "    stp  x11, x12, [sp, #-16]!\n"
        "    stp  x13, x14, [sp, #-16]!\n"
        "    stp  x15, x16, [sp, #-16]!\n"
        "    stp  x17, x18, [sp, #-16]!\n"
        "    stp  x19, x20, [sp, #-16]!\n"
        "    str  x21, [sp, #-16]!\n"
        "    stp  x0,  x1,  [sp, #-16]!\n"
        "    sub  sp, sp, #16\n"
        "    mov  x0, sp\n"
        "    mov  x1, #8\n"
        "    mov  w2, wzr\n"
        "    mov  x3, #0\n"
        "    bl   svcGetInfo\n"
        "    mov  w6, w0\n"
        "    ldr  x7, [sp], #16\n"
        "    ldp  x0,  x1,  [sp], #16\n"
        "    ldr  x21, [sp], #16\n"
        "    ldp  x19, x20, [sp], #16\n"
        "    ldp  x17, x18, [sp], #16\n"
        "    ldp  x15, x16, [sp], #16\n"
        "    ldp  x13, x14, [sp], #16\n"
        "    ldp  x11, x12, [sp], #16\n"
        "    ldp  x9,  x10, [sp], #16\n"
        "    cbnz w6, .Lrex_exc_abort\n"
        "    adrp x6, __nx_exception_ignoredebug\n"
        "    ldr  w5, [x6, :lo12:__nx_exception_ignoredebug]\n"
        "    cbnz w5, .Lrex_exc_dump\n"
        "    cbnz x7, .Lrex_exc_abort\n"
        /*
         * Take a free slot. Only x3-x7 are touched: x0 holds the exception type and x1
         * the kernel frame, and both are needed below.
         */
        ".Lrex_exc_dump:\n"
        "    adrp x6, g_rex_exc_busy\n"
        "    add  x6, x6, :lo12:g_rex_exc_busy\n"
        "    mov  w7, wzr\n"
        ".Lrex_exc_requests:\n"
        "    add  x5, x6, x7, lsl #2\n"
        "    ldaxr w4, [x5]\n"
        "    cbnz w4, .Lrex_exc_next\n"
        "    mov  w3, #1\n"
        "    stlxr w4, w3, [x5]\n"
        "    cbz  w4, .Lrex_exc_taken\n"
        "    b    .Lrex_exc_requests\n"
        ".Lrex_exc_next:\n"
        "    clrex\n"
        "    add  w7, w7, #1\n"
        "    cmp  w7, #8\n"
        "    b.lo .Lrex_exc_requests\n"
        /*
         * All taken: go back to the first one and wait. A thread stalled here is far
         * less harmful than two writing to the same dump.
         */
        "    mov  w7, wzr\n"
        "    b    .Lrex_exc_requests\n"
        ".Lrex_exc_taken:\n"
        /*
         * This slot's dump, with the slot number in pad[0], which the resume branch
         * reads from the copy to release it.
         */
        "    adrp x2, g_rex_exc_dumped\n"
        "    add  x2, x2, :lo12:g_rex_exc_dumped\n"
        "    add  x2, x2, x7, lsl #10\n"
        "    mov  x5, x2\n"
        "    str  w0,  [x2], #4\n"
        "    str  w7,  [x2], #4\n"
        "    str  wzr, [x2], #4\n"
        "    str  wzr, [x2], #4\n"
        "    ldp  x3, x4, [x1]\n"
        "    str  x5, [x1], #16\n"
        "    stp  x3, x4, [x2], #16\n"
        "    ldp  x3, x4, [x1], #16\n"
        "    stp  x3, x4, [x2], #16\n"
        "    ldp  x3, x4, [x1], #16\n"
        "    stp  x3, x4, [x2], #16\n"
        "    ldp  x3, x4, [x1], #16\n"
        "    stp  x3, x4, [x2], #16\n"
        "    ldr  x3, [x1], #8\n"
        "    str  x3, [x2], #8\n"
        "    str  x9, [x2], #8\n"
        "    stp  x10, x11, [x2], #16\n"
        "    stp  x12, x13, [x2], #16\n"
        "    stp  x14, x15, [x2], #16\n"
        "    stp  x16, x17, [x2], #16\n"
        "    stp  x18, x19, [x2], #16\n"
        "    stp  x20, x21, [x2], #16\n"
        "    stp  x22, x23, [x2], #16\n"
        "    stp  x24, x25, [x2], #16\n"
        "    stp  x26, x27, [x2], #16\n"
        "    str  x28, [x2], #8\n"
        "    str  x29, [x2], #8\n"
        "    ldr  x3, [x1], #8\n"
        "    str  x3, [x2], #8\n"
        /* Top of this slot's stack: base + (slot + 1) * 64 KB. */
        "    adrp x4, g_rex_exc_stacks\n"
        "    add  x4, x4, :lo12:g_rex_exc_stacks\n"
        "    add  x7, x7, #1\n"
        "    add  x4, x4, x7, lsl #16\n"
        "    ldr  x3, [x1]\n"
        "    str  x4, [x1], #8\n"
        "    str  x3, [x2], #8\n"
        "    adrp x4, RexExceptionReturnEntry\n"
        "    add  x4, x4, :lo12:RexExceptionReturnEntry\n"
        "    ldr  x3, [x1]\n"
        "    str  x4, [x1], #8\n"
        "    str  x3, [x2], #8\n"
        "    str  xzr, [x2], #8\n"
        "    adrp x3, g_rex_exc_neon_fix\n"
        "    ldr  w3, [x3, :lo12:g_rex_exc_neon_fix]\n"
        "    cbz  w3, .Lrex_exc_neon_live\n"
        "    adrp x3, g_rex_exc_neon_tmp\n"
        "    add  x3, x3, :lo12:g_rex_exc_neon_tmp\n"
        "    ldp  q0, q1, [x3, #0]\n"
        "    ldp  q2, q3, [x3, #32]\n"
        "    ldp  q4, q5, [x3, #64]\n"
        "    ldp  q6, q7, [x3, #96]\n"
        "    ldp  q8, q9, [x3, #128]\n"
        "    ldp  q10, q11, [x3, #160]\n"
        "    ldp  q12, q13, [x3, #192]\n"
        "    ldp  q14, q15, [x3, #224]\n"
        "    ldp  q16, q17, [x3, #256]\n"
        "    ldp  q18, q19, [x3, #288]\n"
        "    ldp  q20, q21, [x3, #320]\n"
        "    ldp  q22, q23, [x3, #352]\n"
        "    ldp  q24, q25, [x3, #384]\n"
        "    ldp  q26, q27, [x3, #416]\n"
        "    ldp  q28, q29, [x3, #448]\n"
        "    ldp  q30, q31, [x3, #480]\n"
        ".Lrex_exc_neon_live:\n"
        "    stp  q0,  q1,  [x2], #32\n"
        "    stp  q2,  q3,  [x2], #32\n"
        "    stp  q4,  q5,  [x2], #32\n"
        "    stp  q6,  q7,  [x2], #32\n"
        "    stp  q8,  q9,  [x2], #32\n"
        "    stp  q10, q11, [x2], #32\n"
        "    stp  q12, q13, [x2], #32\n"
        "    stp  q14, q15, [x2], #32\n"
        "    stp  q16, q17, [x2], #32\n"
        "    stp  q18, q19, [x2], #32\n"
        "    stp  q20, q21, [x2], #32\n"
        "    stp  q22, q23, [x2], #32\n"
        "    stp  q24, q25, [x2], #32\n"
        "    stp  q26, q27, [x2], #32\n"
        "    stp  q28, q29, [x2], #32\n"
        "    stp  q30, q31, [x2], #32\n"
        "    ldr  w3, [x1], #4\n"
        "    str  w3, [x2], #4\n"
        "    ldr  w3, [x1], #4\n"
        "    str  w3, [x2], #4\n"
        "    ldr  w3, [x1], #4\n"
        "    str  w3, [x2], #4\n"
        "    ldr  w3, [x1], #4\n"
        "    str  w3, [x2], #4\n"
        "    ldr  x3, [x1], #8\n"
        "    str  x3, [x2], #8\n"
        "    mov  w0, wzr\n"
        "    b    .Lrex_exc_end\n"
        /* resume: frame <- copied dump (x8 of the frame) */
        ".Lrex_exc_resume:\n"
        "    ldr  x2, [x1, #64]\n"
        /*
         * Release the slot. The thread no longer runs on the exception stack here
         * (it is inside the kernel, about to return to the faulting code), so another
         * thread can take it without overwriting anything. The mask is in case the
         * copied dump were damaged.
         */
        "    ldr  w3, [x2, #4]\n"
        "    and  w3, w3, #7\n"
        "    adrp x4, g_rex_exc_busy\n"
        "    add  x4, x4, :lo12:g_rex_exc_busy\n"
        "    add  x4, x4, x3, lsl #2\n"
        "    stlr wzr, [x4]\n"
        "    ldp  x3, x4, [x2, #16]\n"
        "    stp  x3, x4, [x1, #0]\n"
        "    ldp  x3, x4, [x2, #32]\n"
        "    stp  x3, x4, [x1, #16]\n"
        "    ldp  x3, x4, [x2, #48]\n"
        "    stp  x3, x4, [x1, #32]\n"
        "    ldp  x3, x4, [x2, #64]\n"
        "    stp  x3, x4, [x1, #48]\n"
        "    ldr  x3, [x2, #80]\n"
        "    str  x3, [x1, #64]\n"
        "    ldp  x3, x4, [x2, #256]\n"
        "    stp  x3, x4, [x1, #72]\n"
        "    ldr  x3, [x2, #272]\n"
        "    str  x3, [x1, #88]\n"
        "    ldr  w3, [x2, #800]\n"
        "    str  w3, [x1, #96]\n"
        "    adrp x3, g_rex_exc_neon_fix\n"
        "    ldr  w3, [x3, :lo12:g_rex_exc_neon_fix]\n"
        "    cbz  w3, .Lrex_exc_resume_go\n"
        "    add  x3, x2, #288\n"
        "    ldp  q0, q1, [x3, #0]\n"
        "    ldp  q2, q3, [x3, #32]\n"
        "    ldp  q4, q5, [x3, #64]\n"
        "    ldp  q6, q7, [x3, #96]\n"
        "    ldp  q8, q9, [x3, #128]\n"
        "    ldp  q10, q11, [x3, #160]\n"
        "    ldp  q12, q13, [x3, #192]\n"
        "    ldp  q14, q15, [x3, #224]\n"
        "    ldp  q16, q17, [x3, #256]\n"
        "    ldp  q18, q19, [x3, #288]\n"
        "    ldp  q20, q21, [x3, #320]\n"
        "    ldp  q22, q23, [x3, #352]\n"
        "    ldp  q24, q25, [x3, #384]\n"
        "    ldp  q26, q27, [x3, #416]\n"
        "    ldp  q28, q29, [x3, #448]\n"
        "    ldp  q30, q31, [x3, #480]\n"
        ".Lrex_exc_resume_go:\n"
        "    mov  w0, wzr\n"
        "    b    .Lrex_exc_end\n"
        ".Lrex_exc_abort:\n"
        "    mov  w0, #0xf801\n"
        ".Lrex_exc_end:\n"
        "    svc  0x28\n"  /* svcReturnFromException, inline: a bl to it could need an x16 veneer */
        "    b    .\n"
        ".size __libnx_exception_entry, .-__libnx_exception_entry\n"
        "\n"
        ".balign 4\n"
        ".type RexExceptionReturnEntry, %function\n"
        "RexExceptionReturnEntry:\n"
        "    bl   __libnx_exception_handler\n"
        "    mov  w0, wzr\n"
        "    mov  x1, #0\n"
        "    mov  x2, #0\n"
        "    bl   svcBreak\n"
        "    b    .\n"
        ".size RexExceptionReturnEntry, .-RexExceptionReturnEntry\n"
        ".popsection\n");

/*
 * A first boot went back to the HOME menu right after creating the GPU threads: no error on
 * screen, no Atmosphere report and the log cut off abruptly. The previous stop (a brk inside the
 * handler, with the data in x24..x27 for the report) left nothing to read. So the fault is written
 * right here, to <NRO folder>/logs/rex/rex_crash.log.
 *
 * It is written with the fs service directly, not with stdio: the faulting thread may have been left
 * halfway inside newlib, holding its locks.
 *
 * abort and exit use it too, see switch_crash_hooks.c. That is why ctx can be null: then there
 * are no registers, only the stack from 'stack'.
 */
// renut-ultimate (2026-11-12, port 89; sasrt-nx): a variable, as switch_code_blocks.cpp and guest_memory_switch.cpp
// declare it: in one LTO link lto1 refuses a function and a variable of the same name. Only its address is used.
extern "C" char _start;

namespace {

/*
 * Port 1260 (MPayne3-nx, maafeu, 2026-12-26; transient_fault_rule.h says what was wrong): the faults being tried again, one
 * entry a thread, and the figures for the log.
 *
 * g_tlb_page is a page of our own that nobody reads or writes. It is made read-only at the start, so that it is a memory
 * block of its own in the kernel's list; taking its permission away and giving it back then needs no new block (the peer's
 * second console run had the kernel out of them, 0xCE01), and with each such change the kernel drops all of this process's
 * translations on every core. It lies in the .bss and not in the heap as the peer's: the homebrew loader gives the next
 * program (and this one, started again by port 205) the same heap as it is, and a read-only page left in it would be that
 * program's crash. The .bss is unmapped with the program, whatever its permission.
 */
constinit rex::switch_fault::TransientFaults g_transient;
std::atomic<uint64_t> g_transient_faults{0}, g_transient_tries{0};
std::atomic<uint32_t> g_transient_longest{0};
std::atomic<uint64_t> g_transient_last_pc{0}, g_transient_last_far{0};
alignas(0x1000) uint8_t g_tlb_page[0x1000];
std::atomic<bool> g_tlb_page_ready{false};

uint64_t NowNs() { return armTicksToNs(armGetSystemTick()); }
uint64_t ThisThread() { return reinterpret_cast<uint64_t>(armGetTls()); }

Result DropTranslations() {
  Result rc = svcSetMemoryPermission(g_tlb_page, sizeof(g_tlb_page), Perm_None);
  if (R_FAILED(rc)) return rc;
  for (int i = 0; i < 8; ++i) {  // readable again whatever it takes: port 935's way back copies the .bss
    rc = svcSetMemoryPermission(g_tlb_page, sizeof(g_tlb_page), Perm_R);
    if (R_SUCCEEDED(rc)) break;
  }
  return rc;
}

// Port 1292: the heap page's permission taken away in part and given back, so that the kernel writes its entry again
// (transient_fault_rule.h). While it is read-only for a moment, another thread that writes to it faults and finds "read-only" in the
// kernel's list: g_repair_page tells it to try again. The last 2 MB block where a page needed it: its others are not waited for.
std::atomic<uint64_t> g_repair_page{0}, g_repair_block{0};
std::atomic<uint64_t> g_transient_repairs{0};

Result RepairPage(const MemoryInfo& mi, uint64_t far) {
  const uint64_t page = far & ~uint64_t(0xFFF);
  if (!rex::switch_fault::TransientRepairAllowed(mi.type, MemType_Heap, mi.attr, mi.perm, mi.ipc_refcount, mi.device_refcount)) return 1;
  uint64_t none = 0;
  if (!g_repair_page.compare_exchange_strong(none, page, std::memory_order_acq_rel)) return 2;  // another thread is at it
  void* const at = reinterpret_cast<void*>(page);
  Result rc = svcSetMemoryPermission(at, 0x1000, Perm_R);
  if (R_SUCCEEDED(rc)) {
    for (int i = 0; i < 8; ++i) {
      rc = svcSetMemoryPermission(at, 0x1000, Perm_Rw);
      if (R_SUCCEEDED(rc)) break;
    }
    g_repair_block.store(page >> 21, std::memory_order_relaxed);
    g_transient_repairs.fetch_add(1, std::memory_order_relaxed);
  }
  g_repair_page.store(0, std::memory_order_release);
  return rc;
}

// True: the access is to be made again. See transient_fault_rule.h. The handler runs as normal code on the faulting
// thread, so the wait holds up this thread alone (and who waits for a lock it holds, half a second at most).
bool TransientFaultRetry(uint64_t pc, uint64_t far, uint32_t esr, bool is_write) {
  using namespace rex::switch_fault;
  if (!g_rex_transient_fault_retry || !TransientFaultStatus(esr)) return false;
  MemoryInfo mi{};
  u32 page_info = 0;
  if (g_repair_page.load(std::memory_order_acquire) == (far & ~uint64_t(0xFFF))) return true;  // port 1292: a moment read-only
  if (R_FAILED(svcQueryMemory(&mi, &page_info, far)) ||
      !TransientPageAllows(mi.type != MemType_Unmapped, (mi.perm & Perm_R) != 0, (mi.perm & Perm_W) != 0, is_write)) {
    return false;
  }
  TransientFault* const e = g_transient.Find(ThisThread(), true);
  if (!e) return false;
  const uint32_t tries = TransientFaults::Note(*e, pc, far, NowNs());
  if (tries == 0) return false;  // it stays: the report
  if (tries == 1) {
    g_transient_last_pc.store(pc, std::memory_order_relaxed);
    g_transient_last_far.store(far, std::memory_order_relaxed);
    g_transient_faults.fetch_add(1, std::memory_order_release);
  }
  g_transient_tries.fetch_add(1, std::memory_order_relaxed);
  if (tries > g_transient_longest.load(std::memory_order_relaxed))  // a lost race leaves the other thread's figure
    g_transient_longest.store(tries, std::memory_order_relaxed);
  if (TransientFlushAt(tries) && g_tlb_page_ready.load(std::memory_order_acquire)) {
    e->flush_result = DropTranslations();
    ++e->flushes;
  }
  if (g_rex_transient_fault_repair && far >> 21 && TransientRepairAt(tries, g_repair_block.load(std::memory_order_relaxed) == far >> 21)) {
    e->repair_result = RepairPage(mi, far);
    ++e->repairs;
  }
  if (tries > kTransientAtOnce) svcSleepThread(kTransientSleepNs);
  return true;
}

struct CrashBuf {
  char data[16384];
  size_t len = 0;
};

__attribute__((format(printf, 2, 3))) void Append(CrashBuf& b, const char* fmt, ...) {
  if (b.len + 1 >= sizeof(b.data)) {
    return;
  }
  va_list ap;
  va_start(ap, fmt);
  const int n = rex::crash::VFormat(b.data + b.len, sizeof(b.data) - b.len, fmt, ap);  // port 2073: no printf in a crash
  va_end(ap);
  if (n > 0) {
    b.len = std::min(sizeof(b.data) - 1, b.len + static_cast<size_t>(n));
  }
}

/* Region of 'addr' if it is readable and spans 'bytes'. */
bool QueryReadable(uint64_t addr, size_t bytes, MemoryInfo* out) {
  u32 page_info = 0;
  if (R_FAILED(svcQueryMemory(out, &page_info, addr))) {
    return false;
  }
  return out->type != MemType_Unmapped && (out->perm & Perm_R) &&
         addr + bytes <= out->addr + out->size;
}

/*
 * Port 1292: which pages around a fault the processor really cannot read, although the kernel lists them as readable. Asked
 * of the kernel: svcWaitSynchronization copies its list of handles from the caller's memory with the caller's rights and
 * answers "invalid pointer" (0xCC01) where that faults; anywhere else the word there is no handle, or one that is waited for with no
 * time. Nothing is changed and nothing can fault here. At most the fault's own 2 MB block, 512 questions.
 */
void AppendUnreadable(CrashBuf& b, const MemoryInfo& mi, uint64_t far) {
  const uint64_t block = far & ~uint64_t(0x1FFFFF);
  const uint64_t lo = std::max(mi.addr, block), hi = std::min(mi.addr + mi.size, block + 0x200000);
  Append(b, "unreadable for the processor in 0x%" PRIx64 "..0x%" PRIx64 ":", lo, hi);
  uint64_t from = 0;
  int runs = 0, pages = 0;
  for (uint64_t p = lo; p <= hi; p += 0x1000) {
    s32 index = -1;
    const bool bad = p < hi && svcWaitSynchronization(&index, reinterpret_cast<const Handle*>(p), 1, 0) == 0xCC01;
    if (bad) {
      ++pages;
      if (!from) from = p;
    } else if (from) {
      if (++runs <= 24) Append(b, " 0x%" PRIx64 "+0x%" PRIx64, from - block, p - from);
      from = 0;
    }
  }
  Append(b, "%s (%d pages, %d runs)\n", pages ? "" : " none", pages, runs);
}

/*
 * Without frame pointers (GCC omits them at -O2 on aarch64) there is no chain to follow. The stack
 * is walked and the values that fall in the executable's code right after a BL or BLR are recorded:
 * they are almost certainly return addresses. Some may be leftovers from an earlier call; the order
 * matters more than any single line.
 */
void ScanStack(CrashBuf& b, uint64_t stack, uint64_t base, uint64_t text_lo, uint64_t text_hi) {
  stack &= ~uint64_t(7);
  MemoryInfo mi;
  if (!QueryReadable(stack, 8, &mi)) {
    Append(b, "unreadable stack at 0x%016" PRIx64 "\n", stack);
    return;
  }
  const uint64_t end = std::min(mi.addr + mi.size, stack + 0x10000);
  Append(b, "possible returns on the stack (0x%016" PRIx64 "):\n", stack);
  int hits = 0;
  for (uint64_t p = stack; p + 8 <= end && hits < 48; p += 8) {
    const uint64_t v = *reinterpret_cast<const uint64_t*>(p);
    if (v < text_lo + 4 || v >= text_hi || (v & 3)) {
      continue;
    }
    const uint32_t prev = *reinterpret_cast<const uint32_t*>(v - 4);
    const bool bl = (prev & 0xFC000000u) == 0x94000000u;
    const bool blr = (prev & 0xFFFFFC1Fu) == 0xD63F0000u;
    if (!bl && !blr) {
      continue;
    }
    Append(b, "  sp+0x%05" PRIx64 "  image+0x%" PRIx64 "\n", p - stack, v - base);
    ++hits;
  }
}

void WriteCrashFile(const char* data, size_t len) {
  FsFileSystem* fs = nullptr;
  char path[FS_MAX_PATH];
  // In <NRO folder>/logs/rex/ (switch_crash_hooks.c computes it at startup, without allocating here).
  // If that path cannot be translated, the default one.
  char file_path[FS_MAX_PATH];
  rex::crash::Format(file_path, sizeof(file_path), "%srex_crash.log", RexSwitchLogDir());
  if ((fsdevTranslatePath(file_path, &fs, path) < 0 || !fs) &&
      (fsdevTranslatePath("sdmc:/switch/rex_crash.log", &fs, path) < 0 || !fs)) {
    return;
  }
  fsFsCreateFile(fs, path, 0, 0);  // fails if it already exists, which is fine
  FsFile f;
  if (R_FAILED(fsFsOpenFile(fs, path, FsOpenMode_Write | FsOpenMode_Append, &f))) {
    return;
  }
  s64 size = 0;
  fsFileGetSize(&f, &size);
  fsFileWrite(&f, size, data, len, FsWriteOption_Flush);
  fsFileClose(&f);
}

}  // namespace

// Port 1260: once, before the game's threads (memory_switch.cpp, RexApplyFaultKeys). The kernel's answer to the page made
// read-only and to one change of it, 0: the lasting faults' way out works.
extern "C" uint32_t RexTransientFaultInit(void) {
  if (g_tlb_page_ready.load(std::memory_order_relaxed)) return 0;
  Result rc = svcSetMemoryPermission(g_tlb_page, sizeof(g_tlb_page), Perm_R);
  if (R_SUCCEEDED(rc)) rc = DropTranslations();
  g_tlb_page_ready.store(R_SUCCEEDED(rc), std::memory_order_release);
  return rc;
}

// Port 1260, for the log: the faults that were tried again, their tries, the most one needed, and the last one's place.
extern "C" uint64_t RexTransientFaults(uint64_t* tries, uint32_t* longest, uint64_t* pc_in_image, uint64_t* far) {
  const uint64_t n = g_transient_faults.load(std::memory_order_acquire);
  *tries = g_transient_tries.load(std::memory_order_relaxed);
  *longest = g_transient_longest.load(std::memory_order_relaxed);
  *pc_in_image = g_transient_last_pc.load(std::memory_order_relaxed) - reinterpret_cast<uint64_t>(&_start);
  *far = g_transient_last_far.load(std::memory_order_relaxed);
  return n;
}
extern "C" uint64_t RexTransientRepairs(void) { return g_transient_repairs.load(std::memory_order_relaxed); }  // port 1292

// blur-nx (2026-11-18): sdk/src/ui/switch_crash_hooks.c's (weak: an executable without the crash hooks has none).
extern "C" __attribute__((weak)) const char* RexSwitchStderrRecent(size_t* len);

extern "C" const char* RexAppBuildStamp(void);  // port 193: switch_crash_hooks.c (weak), app/src/build_stamp.cpp
extern "C" int RexCrashCurrentGuestBacktrace(uint32_t* out_addrs, int max_frames);

extern "C" void RexSwitchCrashLog(const char* reason, const ThreadExceptionDump* ctx,
                                  uint64_t stack, uint64_t pc) {
  // A second fault while the first is being written (on this thread or another)
  // does not write: the first one is what explains what happened.
  static std::atomic_flag busy = ATOMIC_FLAG_INIT;
  if (busy.test_and_set()) {
    return;
  }
  static CrashBuf b;
  b.len = 0;

  const uint64_t base = reinterpret_cast<uint64_t>(&_start);
  uint64_t text_lo = base, text_hi = base;
  MemoryInfo mi;
  if (QueryReadable(base, 4, &mi)) {
    text_lo = mi.addr;
    text_hi = mi.addr + mi.size;
  }
  u64 tid = 0;
  svcGetThreadId(&tid, CUR_THREAD_HANDLE);

  Append(b, "==== %s ====\n", reason ? reason : "?");
  Append(b, "%s\n", RexAppBuildStamp());  // port 193 (TFU-nx's): ties the report to its NRO and ELF
  Append(b, "thread %" PRIu64 ", image 0x%016" PRIx64 " (code up to 0x%016" PRIx64 ")\n", tid,
         base, text_hi);
  Append(b, "pc 0x%016" PRIx64 " = image+0x%" PRIx64 "\n", pc, pc - base);
  // Port 2047 (brazuca-nx, xsaja, 2026-12-28): the report goes to the file in stages, these first lines at once. All that follows reads the
  // broken thread's memory and can fault or hang: the peer had a crash that left the file created and empty.
  size_t saved = 0;
  const auto Save = [&saved] {
    WriteCrashFile(b.data + saved, b.len - saved);
    saved = b.len;
  };
  Save();

  if (ctx) {
    const uint32_t esr = ctx->esr;
    Append(b, "lr 0x%016" PRIx64 " = image+0x%" PRIx64 "\n", ctx->lr.x, ctx->lr.x - base);
    Append(b, "esr 0x%08x (EC 0x%02x)  far 0x%016" PRIx64 "  error_desc 0x%x  pstate 0x%08x\n",
           esr, esr >> 26, ctx->far.x, ctx->error_desc, ctx->pstate);
    if (QueryReadable(pc, 4, &mi) && (mi.perm & Perm_X)) {
      Append(b, "instruction 0x%08x\n", *reinterpret_cast<const uint32_t*>(pc));
    }
    MemoryInfo fm;
    u32 page_info = 0;
    if (R_SUCCEEDED(svcQueryMemory(&fm, &page_info, ctx->far.x))) {
      Append(b,
             "far in region 0x%016" PRIx64 "+0x%" PRIx64 " type 0x%x permissions 0x%x\n",
             fm.addr, fm.size, fm.type, fm.perm);
      // Port 1292: what the kernel's list says besides, and the regions on both sides.
      Append(b, "its attributes 0x%x, held by %u service calls and %u devices\n", fm.attr, fm.ipc_refcount, fm.device_refcount);
      MemoryInfo nb;
      if (fm.addr && R_SUCCEEDED(svcQueryMemory(&nb, &page_info, fm.addr - 1))) {
        Append(b, "before it 0x%016" PRIx64 "+0x%" PRIx64 " type 0x%x permissions 0x%x attributes 0x%x\n", nb.addr, nb.size, nb.type, nb.perm, nb.attr);
      }
      if (R_SUCCEEDED(svcQueryMemory(&nb, &page_info, fm.addr + fm.size))) {
        Append(b, "behind it 0x%016" PRIx64 "+0x%" PRIx64 " type 0x%x permissions 0x%x attributes 0x%x\n", nb.addr, nb.size, nb.type, nb.perm, nb.attr);
      }
      if (fm.type != MemType_Unmapped && (fm.perm & Perm_R)) AppendUnreadable(b, fm, ctx->far.x);
    }
    // Port 1260: a page the kernel lists as mapped for this access, and still the fault: it was tried again first.
    if (const auto* tf = g_transient.Find(ThisThread(), false);
        tf && tf->tries && tf->pc == pc && tf->address == ctx->far.x) {
      Append(b,
             "the kernel lists the page as mapped for this access, so it was made again %u times in %" PRIu64
             " ms, and it still faulted (the translations dropped %u times, last result 0x%x)\n",
             tf->tries, (tf->last_ns - tf->first_ns) / 1000000, tf->flushes, tf->flush_result);
      if (tf->repairs) Append(b, "its permission given afresh %u times (port 1292), last result 0x%x\n", tf->repairs, tf->repair_result);
    }
    const uint64_t gm = reinterpret_cast<uint64_t>(RexGmBase());
    if (gm && ctx->far.x >= gm && ctx->far.x < gm + RexGmSize()) {
      Append(b, "far inside the guest memory: 0x%08" PRIx64 "\n", ctx->far.x - gm);
    }
    for (int i = 0; i < 29; ++i) {
      Append(b, "x%-2d 0x%016" PRIx64 "%s", i, ctx->cpu_gprs[i].x, (i % 3 == 2) ? "\n" : "  ");
    }
    Append(b, "fp  0x%016" PRIx64 "  sp  0x%016" PRIx64 "\n", ctx->fp.x, ctx->sp.x);
    Save();
  }

  // Frame chain: the ELF keeps x29 as the frame pointer (the Atmosphere report of
  // the first abort walked it completely). More reliable than the scan below,
  // which remains as a fallback for when the chain breaks.
  Append(b, "frame chain:\n");
  uint64_t frame = ctx ? ctx->fp.x : stack;
  for (int i = 0; i < 40 && (frame & 7) == 0 && QueryReadable(frame, 16, &mi); ++i) {
    const uint64_t next = reinterpret_cast<const uint64_t*>(frame)[0];
    const uint64_t ret = reinterpret_cast<const uint64_t*>(frame)[1];
    if (ret >= text_lo && ret < text_hi) {
      Append(b, "  #%02d image+0x%" PRIx64 "\n", i, ret - base);
    } else {
      Append(b, "  #%02d 0x%016" PRIx64 "\n", i, ret);
    }
    if (next <= frame) {
      break;
    }
    frame = next;
  }

  ScanStack(b, ctx ? ctx->sp.x : stack, base, text_lo, text_hi);
  {
    uint32_t guest_frames[24];
    const int n_guest = RexCrashCurrentGuestBacktrace(guest_frames, 24);
    if (n_guest > 0) {
      Append(b, "guest backtrace (PPC LR + stack):\n");
      for (int i = 0; i < n_guest; ++i) {
        Append(b, "  #%02d 0x%08x\n", i, guest_frames[i]);
      }
    }
  }
  Append(b, "\n");
  Save();
  // blur-nx (2026-11-18): with every log off, stderr is kept in memory (switch_crash_hooks.c): its last lines go into
  // the crash report, the one file a release writes.
  size_t recent_len = 0;
  const char* recent = RexSwitchStderrRecent ? RexSwitchStderrRecent(&recent_len) : nullptr;
  if (recent && recent_len) {
    static const char kHead[] = "==== stderr before the crash (kept in memory: logging is off) ====\n";
    WriteCrashFile(kHead, sizeof(kHead) - 1);
    WriteCrashFile(recent, recent_len);
    WriteCrashFile("\n", 1);
  }
  // The log's last lines, which its writer thread had not put in the log file yet (log_file_writer).
  static char tail[12288];
  const size_t tail_len = RexLogUnwrittenTail(tail, sizeof(tail));
  if (tail_len) {
    static const char kHead[] = "log lines not yet in the log file (newest last):\n";
    WriteCrashFile(kHead, sizeof(kHead) - 1);
    WriteCrashFile(tail, tail_len);
    WriteCrashFile("\n", 1);
  }
  busy.clear();
}

// The table of the loads made through a guess (SkipSpeculativeLoad below); the linker gives a section of this name its ends.
extern "C" __attribute__((weak, visibility("hidden"))) const int32_t __start_rex_spec_load[];
extern "C" __attribute__((weak, visibility("hidden"))) const int32_t __stop_rex_spec_load[];
// Port 1485: a word for each of them that the runtime itself brings into every program (the self-test's, the run-ahead helper's
// look: sdk/src/core/runahead.cpp), so that the self-test can tell whether the game's code has any.
extern "C" __attribute__((weak, visibility("hidden"))) const int32_t __start_rex_spec_load_own[];
extern "C" __attribute__((weak, visibility("hidden"))) const int32_t __stop_rex_spec_load_own[];

namespace rex::arch {

static_assert(sizeof(vec128_t) == 16, "vec128_t is no longer 16 bytes");
static_assert(sizeof(FpuRegister) == 16, "FpuRegister is no longer 16 bytes");

namespace {

// As on POSIX: few, because they are walked on every fault.
constexpr size_t kMaxHandlerCount = 8;
std::pair<ExceptionHandler::Handler, void*> handlers_[kMaxHandlerCount];

constexpr uint32_t kEsrEcShift = 26;
constexpr uint32_t kEcDataAbortMask = 0b111110;
constexpr uint32_t kEcDataAbort = 0b100100;  // 0x24 (lower EL) and 0x25 (same EL)
constexpr uint32_t kEcUnknown = 0x00;        // undefined instructions arrive here

bool InGuestWindow(uint64_t addr) {
  const uint8_t* base = RexGmBase();
  if (!base) {
    return false;
  }
  const uint64_t b = reinterpret_cast<uint64_t>(base);
  return addr >= b && addr < b + RexGmSize();
}

/*
 * Emulates the access of the instruction at PC by reading or writing through the shadow, and
 * advances the PC. Returns false if it could not: unrecognized instruction, no backing, or an
 * access that crosses into another backing chunk (the shadow is not contiguous across chunks, so it
 * cannot be emulated in one go).
 */
/*
 * Every emulated read is a round trip through a user exception, and each one risks the NEON state
 * of the faulting thread (see g_rex_exc_neon_fix): measured with RexSwitchNeonProbe, 3.6 % of the
 * emulated reads came back with q0-q7/q16-q31 corrupted under preemption, 1.2 % with the entry
 * fix. Mass Effect's CPU reads GPU-watched memory (vertex buffers for collision) ~390,000 times a
 * second, so the reads themselves have to go. A page read kHotReadThreshold times in a row is
 * unwatched exactly (only that page); the GPU re-uploads it when it next uses it.
 */
// 16 cut the menu from thousands of emulated reads per second to tens, but the NEON loss still
// came back after ~7 minutes of play (bursts of 60,000/s remained during videos). Every read of a
// watched page is a risk, so the first one already unwatches it.
constexpr uint32_t kHotReadThreshold = 1;
struct HotReadEntry {
  std::atomic<uint32_t> page{0};
  std::atomic<uint32_t> count{0};
};
HotReadEntry g_hot_reads[4096];

void NoteWatchedRead(uint64_t far) {
  auto hook = g_rex_hot_read_hook;
  if (!hook) {
    return;
  }
  if (kHotReadThreshold <= 1) {
    if (hook(far)) {
      __atomic_fetch_add(&g_rex_hot_read_unwatches, 1, __ATOMIC_RELAXED);
    }
    return;
  }
  const uint64_t page = far >> 12;
  HotReadEntry& e = g_hot_reads[(page ^ (page >> 12)) & 4095];
  const uint32_t tag = static_cast<uint32_t>(page);
  if (e.page.load(std::memory_order_relaxed) != tag) {
    e.page.store(tag, std::memory_order_relaxed);
    e.count.store(1, std::memory_order_relaxed);
    return;
  }
  if (e.count.fetch_add(1, std::memory_order_relaxed) + 1 < kHotReadThreshold) {
    return;
  }
  e.count.store(0, std::memory_order_relaxed);
  if (hook(far)) {
    __atomic_fetch_add(&g_rex_hot_read_unwatches, 1, __ATOMIC_RELAXED);
  }
}

bool EmulateViaShadow(ThreadExceptionDump* ctx) {
  const uint32_t insn = *reinterpret_cast<const uint32_t*>(ctx->pc.x);
  RexAccess acc;
  if (!RexDecodeAccess(ctx, insn, &acc)) {
    return false;
  }
  const size_t total = static_cast<size_t>(acc.bytes) * (acc.rt2 != 0xFF ? 2 : 1);
  void* ini = RexGmShadowFor(acc.address);
  void* end = RexGmShadowFor(acc.address + total - 1);
  if (!ini || !end || static_cast<uint8_t*>(end) != static_cast<uint8_t*>(ini) + total - 1) {
    return false;
  }
  RexEmulateAccess(ctx, &acc, ini);
  ctx->pc.x += 4;
  return true;
}

void FillContext(HostThreadContext& tc, const ThreadExceptionDump* ctx) {
  for (int i = 0; i < 29; ++i) {
    tc.x[i] = ctx->cpu_gprs[i].x;
  }
  tc.x[29] = ctx->fp.x;
  tc.x[30] = ctx->lr.x;
  tc.sp = ctx->sp.x;
  tc.pc = ctx->pc.x;
  tc.pstate = ctx->pstate;

  // The Horizon dump has no FPSR or FPCR. They are thread registers and the
  // handler runs on the same thread, so they are read live.
  uint64_t fpsr = 0, fpcr = 0;
  __asm__ volatile("mrs %0, fpsr\n mrs %1, fpcr" : "=r"(fpsr), "=r"(fpcr));
  tc.fpsr = static_cast<uint32_t>(fpsr);
  tc.fpcr = static_cast<uint32_t>(fpcr);

  for (int i = 0; i < 32; ++i) {
    std::memcpy(&tc.v[i], &ctx->fpu_gprs[i], sizeof(vec128_t));
  }
}

/*
 * Copies to the dump what the SDK handler changed. Only the registers it marked as modified, as on
 * POSIX.
 */
void WriteBack(const Exception& ex, const HostThreadContext& tc, ThreadExceptionDump* ctx) {
  uint32_t xm = ex.modified_x_registers();
  while (xm) {
    const unsigned i = static_cast<unsigned>(__builtin_ctz(xm));
    xm &= xm - 1;
    if (i < 29) {
      ctx->cpu_gprs[i].x = tc.x[i];
    } else if (i == 29) {
      ctx->fp.x = tc.x[29];
    } else {
      ctx->lr.x = tc.x[30];
    }
  }
  uint32_t vm = ex.modified_v_registers();
  while (vm) {
    const unsigned i = static_cast<unsigned>(__builtin_ctz(vm));
    vm &= vm - 1;
    std::memcpy(&ctx->fpu_gprs[i], &tc.v[i], sizeof(FpuRegister));
  }
  ctx->sp.x = tc.sp;
  ctx->pc.x = tc.pc;
  ctx->pstate = static_cast<u32>(tc.pstate);
}

// renut-ultimate (2026-12-13, game-code ideas 174 to 177): the loads a prefetch's look-ahead makes through a guessed pointer
// (tools/prefetch_ahead.py, rex_pf_peek_): each has its place in the table rex_spec_load. One that faults gets 0 and the
// program goes on behind it: nothing is committed for a guess. A fault is a way through the kernel, some thousand cycles, and
// they are not as rare as hoped: builds B8 and B9 had 1,000 to 4,000 a second in Beautiful Katamari's demos, a list's last
// entries again and again. So a page that is there and only not mapped in this view is mapped (the next time there is no
// fault), and the faults are counted by load, for the report (RexSpecLoadReport, logs/rex/rex_profile.log): a rule whose
// guesses fault is a bad rule. No such loads in the program: no table.
struct SpecFaults {
  std::atomic<uint32_t> skipped{0}, mapped{0};
  uint32_t last = 0, before = 0;  // guest addresses, the last two
};
SpecFaults g_spec_faults[256];
std::atomic<uint32_t> g_spec_skips{0};  // port 1852: all of them

bool SkipSpeculativeLoad(ThreadExceptionDump* ctx) {
  const int32_t* const first = __start_rex_spec_load;
  const int32_t* const last = __stop_rex_spec_load;
  if (!first) return false;
  for (const int32_t* e = first; e < last; ++e) {
    if (reinterpret_cast<uint64_t>(e) + uint64_t(int64_t(*e)) != ctx->pc.x) continue;
    SpecFaults& n = g_spec_faults[std::min<ptrdiff_t>(e - first, 255)];
    n.before = n.last;
    n.last = uint32_t(ctx->far.x - reinterpret_cast<uint64_t>(RexGmBase()));
    if (InGuestWindow(ctx->far.x) && RexGmFaultIn(ctx->far.x)) {
      n.mapped.fetch_add(1, std::memory_order_relaxed);
      return true;  // the load is made again
    }
    n.skipped.fetch_add(1, std::memory_order_relaxed);
    g_spec_skips.fetch_add(1, std::memory_order_relaxed);
    const uint32_t insn = *reinterpret_cast<const uint32_t*>(ctx->pc.x);  // ldr wT, [...]
    if (const uint32_t t = insn & 31; t < 29) ctx->cpu_gprs[t].x = 0;
    else if (t == 29) ctx->fp.x = 0;
    else if (t == 30) ctx->lr.x = 0;
    ctx->pc.x += 4;
    return true;
  }
  return false;
}

/*
 * Port 990 (Enslaved-NX, BlackDes1, and clos2-nx, jetstrike94; 2026-12-26; guest_memory_switch.cpp says what was wrong):
 * the access is to committed memory that this view should have and the kernel will not give it now (or it is there and
 * faults all the same). The SDK's handler below must not get it: it sees an accessible page and answers "again", for ever.
 * The memory itself is always reachable through the shadow, so the access is made there and the game goes on: the same
 * value, only slower. An access that cannot be made that way (an atomic one, see rex_decode.h) is tried again every 200 us;
 * after 5 s, or when the kernel was out of memory blocks for 5 s, the program ends with a report that says so.
 */
[[noreturn]] void ServeRefusedFault(ThreadExceptionDump* ctx, uint64_t far, uint32_t failure) {
  if (failure != REX_GM_ERR_OUT_OF_BLOCKS) {
    if (EmulateViaShadow(ctx)) {
      RexSwitchPerfCount(3);
      RexResumeFromException(ctx);
    }
    if (RexGmRefusedWait(far)) RexResumeFromException(ctx);
  }
  static char reason[128];
  rex::crash::Format(reason, sizeof(reason), "guest memory could not be mapped into a view, result 0x%X (%04u-%04u)", failure,
                     2000 + (failure & 0x1FF), (failure >> 9) & 0x1FFF);
  RexSwitchCrashLog(reason, ctx, ctx->sp.x, ctx->pc.x);
  diagAbortWithResult(failure == REX_GM_ERR_STUCK ? MAKERESULT(Module_Libnx, 102) : failure);
  __builtin_unreachable();
}

[[noreturn]] void HandleSwitchException(ThreadExceptionDump* ctx) {
  const uint64_t pc = ctx->pc.x;
  const uint64_t far = ctx->far.x;
  const uint32_t esr = ctx->esr;
  const uint32_t ec = esr >> kEsrEcShift;
  const bool data_abort = (ec & kEcDataAbortMask) == kEcDataAbort;
  const bool is_write = data_abort && ((esr >> 6) & 1);
  const bool in_window = data_abort && InGuestWindow(far);

  /*
   * The hot path, from five locks down to two
   *
   * Measured in a race: up to 113,000 read faults per second, and the thread that suffered most went
   * to 76% of a core. What took the time was not resolving the fault: it was asking.
   *
   * A read fault on a watched page used to go through here like this:
   *   1. RexGmFaultIn          -> lock, checks permissions, says no
   *   2. RexGmWindowToOffset   -> lock, looks up the view again
   *   3. RexGmQueryProtect     -> lock, looks up view and chunk again
   *   4. RexGmQueryProtect     -> lock, the same for the third time
   *   5. RexGmShadowFor        -> lock, looks up view and chunk again
   *
   * Five locks and a dozen tree lookups to always answer the same thing. And with three threads
   * faulting at once on the same lock, they queued up: total CPU stayed at 250% of 300% without any of
   * them reaching 100%.
   *
   * Now it asks once, at the top, and the common case (reading from a watched page) is resolved right
   * there with the shadow. Two remain: the query and the shadow.
   */
  if (data_abort && !is_write && SkipSpeculativeLoad(ctx)) {
    RexResumeFromException(ctx);
  }

  if (data_abort && in_window) {
    size_t long_value = 0x1000;
    RexGmAccess access = REX_GM_NONE;
    const bool has_permission =
        RexGmQueryProtect(reinterpret_cast<uint8_t*>(far), &long_value, &access);

    /*
     * (1) Read from a watched page. By far the common case, so it goes first and asks nothing
     * again. It is still emulated through the shadow: see below for why treating it as a write
     * does not work.
     */
    if (!is_write && has_permission && access == REX_GM_READ && EmulateViaShadow(ctx)) {
      RexSwitchPerfCount(1);
      if (g_rex_read_census) {  // kanelynch-nx (2026-12-05): switch_read_fault_census
        const uint64_t before = g_rex_hot_read_unwatches;
        ++g_rex_read_census_total;
        ReadCensusAdd(g_rex_read_pages, (far - reinterpret_cast<uint64_t>(RexGmBase())) >> 12);
        ReadCensusAdd(g_rex_read_pcs, (ctx->pc.x - 4) - reinterpret_cast<uint64_t>(&_start));
        NoteWatchedRead(far);
        g_rex_read_census_unwatched += g_rex_hot_read_unwatches - before;
      } else {
        NoteWatchedRead(far);
      }
      RexResumeFromException(ctx);
    }

    /* (2) Committed, but not yet mapped in this view. */
    uint32_t map_failure = 0;  // port 990
    switch (RexGmFaultInResult(far, &map_failure)) {
      case REX_GM_FAULT_RETRY:
        RexSwitchPerfCount(18);
        RexResumeFromException(ctx);
      case REX_GM_FAULT_REFUSED:
        ServeRefusedFault(ctx, far, map_failure);
      case REX_GM_FAULT_OTHER:
        break;
    }

    /*
     * (3) Uncommitted physical memory: it is committed and mapped.
     *
     * Guest physical memory is no longer committed in full at startup (see xmemory.cpp): it is
     * committed the first time it is touched. One 4 MB chunk per fault means at most 128 chunks, which
     * with the 360's five views are about 640 mappings (1 MB chunks gave about 2,500); with 64 KB pages
     * it would be 40,000 and the kernel runs out of blocks. The same instruction is retried, without touching the PC.
     */
    // Port 960: a page the query answered as found with no access and nothing committed behind it is this case too
    // (inside the window it always is: the step never ran there, and the first touch was fatal on the console).
    if (rex::switch_fault::CommitStepTakes(has_permission, access == REX_GM_NONE,
                                           has_permission && access == REX_GM_NONE && RexGmIsCommitted(far),
                                           g_rex_commit_first_touch != 0)) {
      constexpr size_t kPhysicalIni = 0x100000000ull;
      constexpr size_t kPhysicalEnd = 0x120000000ull;
      constexpr size_t kChunk = 0x400000;  // 4 MB: fewer chunks and fewer mappings
      size_t offset = 0;
      if (RexGmWindowToOffset(far, &offset) && offset >= kPhysicalIni && offset < kPhysicalEnd) {
        if (RexGmCommit(offset & ~(kChunk - 1), kChunk, REX_GM_WRITE)) {
          const RexGmFault answer = RexGmFaultInResult(far, &map_failure);
          if (answer == REX_GM_FAULT_RETRY) {
            RexSwitchPerfCount(17);
            RexResumeFromException(ctx);
          }
          if (answer == REX_GM_FAULT_REFUSED) ServeRefusedFault(ctx, far, map_failure);  // port 990
        }
      }
    }
  }

  // --- 0b. host memory the kernel lists as mapped for this access: made again ----
  // Port 1260 (TransientFaultRetry above). Never inside the guest window: its pages have their own steps (990) above.
  if (data_abort && !in_window && TransientFaultRetry(pc, far, esr, is_write)) RexResumeFromException(ctx);

  // --- 1. read from a watched page: emulated through the shadow -------------
  //
  // On Switch there is no such thing as a read-only page: as soon as the GPU watches a
  // chunk of physical memory, that chunk is unmapped, and then every guest read of it
  // faults. And reading does not remove the watch, so it faults again, and again, as
  // long as the game keeps reading from there. Measured in a race: 83,000 emulated
  // reads per second, more than half a core.
  //
  // Treating the read as a write was tried, and it does not work. The cost went away
  // (83,000 faults/s dropped to 21, and CPU from 292% to 118%) but the game froze while
  // loading a race, with all its threads asleep waiting for something that never came.
  // The reason is in PhysicalHeap::TriggerCallbacks: reporting a write does not only
  // unwatch the page that faulted but up to 4 MB around it (unwatch_exact_range =
  // false), and it also tells the GPU caches that the range changed. With that, write
  // watching was left almost empty (the SDK handler's faults dropped from 240/s to
  // 11/s) and coherence between the guest and the GPU broke.
  //
  // So it is still emulated through the shadow, which is correct even if expensive.
  // This is now resolved above, in point (1) of the hot path, without asking again.
  // The reasoning stays written here because it explains why it cannot be done any
  // other way.

  // --- 2. SDK handlers ----------------------------------------------
  HostThreadContext tc;
  FillContext(tc, ctx);
  Exception ex;
  bool classified = true;
  if (data_abort) {
    ex.InitializeAccessViolation(&tc, far,
                                 is_write ? Exception::AccessViolationOperation::kWrite
                                          : Exception::AccessViolationOperation::kRead);
  } else if (ec == kEcUnknown) {
    ex.InitializeIllegalInstruction(&tc);
  } else {
    classified = false;
  }

  if (classified) {
    for (size_t i = 0; i < kMaxHandlerCount && handlers_[i].first; ++i) {
      if (!handlers_[i].first(&ex, handlers_[i].second)) {
        continue;
      }
      WriteBack(ex, tc, ctx);

      // Did it ask for a retry? Then the page must already be mapped, or the retry
      // would keep faulting forever.
      if (in_window && ctx->pc.x == pc) {
        size_t len = 0x1000;
        RexGmAccess a = REX_GM_NONE;
        const bool ok = RexGmQueryProtect(reinterpret_cast<uint8_t*>(far), &len, &a);
        // A read can be retried on REX_GM_READ: it will fault again, but it will land
        // in step 1 and be emulated. A write needs WRITE.
        const bool retryable = ok && (is_write ? a == REX_GM_WRITE : a != REX_GM_NONE);
        if (!retryable) {
          if (EmulateViaShadow(ctx)) {
            RexSwitchPerfCount(3);
            RexResumeFromException(ctx);
          }
          break;  // neither retryable nor emulable: goes on to SEH and to fatal
        }
      }
      RexSwitchPerfCount(2);
      RexResumeFromException(ctx);
    }
  }

  // --- 3. SEH ----------------------------------------------------------------
  if (RexSwitchSehHandleFault(ctx)) {
    RexSwitchPerfCount(4);
    RexResumeFromException(ctx);
  }

  // --- 4. fatal --------------------------------------------------------------
  // The report goes to <NRO folder>/logs/rex/rex_crash.log. diagAbortWithResult is a system call,
  // not another exception: it ends with error 2345-0102.
  (void)far;
  (void)esr;
  RexSwitchCrashLog(data_abort ? "memory access fault" : "CPU exception", ctx,
                    ctx->sp.x, pc);
  diagAbortWithResult(MAKERESULT(Module_Libnx, 102));
}

}  // namespace

// The faults of the look-aheads' loads since the last call, the most first, a line each.
// Port 1852: how many such loads have been given 0 so far, on any thread. The same number before and after a thread's own loads: each of them read the memory.
extern "C" uint32_t RexSpecLoadSkips(void) noexcept { return g_spec_skips.load(std::memory_order_relaxed); }

extern "C" void RexSpecLoadReport(FILE* f) {
  static uint32_t seen[256][2];
  const int32_t* const first = __start_rex_spec_load;
  if (!first) return;
  const size_t n = std::min<size_t>(size_t(__stop_rex_spec_load - first), 256);
  uint32_t all = 0, mapped = 0, now[256][2];
  for (size_t i = 0; i < n; ++i) {
    const uint32_t s = g_spec_faults[i].skipped.load(std::memory_order_relaxed), m = g_spec_faults[i].mapped.load(std::memory_order_relaxed);
    now[i][0] = s - seen[i][0];
    now[i][1] = m - seen[i][1];
    seen[i][0] = s;
    seen[i][1] = m;
    all += now[i][0];
    mapped += now[i][1];
  }
  std::fprintf(f, "     look-aheads' reads (%zu in the program): %u could not be made, %u mapped a page\n", n, all, mapped);
  for (int k = 0; k < 6; ++k) {
    size_t top = 0;
    for (size_t i = 1; i < n; ++i)
      if (now[i][0] > now[top][0]) top = i;
    if (!now[top][0]) break;
    std::fprintf(f, "       pc image+0x%llx: %u, at guest %08X, %08X\n",
                 (unsigned long long)(reinterpret_cast<uint64_t>(first + top) + uint64_t(int64_t(first[top])) - reinterpret_cast<uint64_t>(&_start)), now[top][0],
                 g_spec_faults[top].last, g_spec_faults[top].before);
    now[top][0] = 0;
  }
}

// One such load where nothing is (behind the last physical view's end), for the log at the start: 0, or the program is gone and
// the crash report says where. The only place the handler's way out is taken on purpose.
// Port 1155 (kanelynch-nx, spongebob-nx, burnout-nx, 2026-12-26): not tried, and 0xFFFFFFFE, where it could only do harm:
// in a program without another such load (its one entry is this function's own; a game with no prefetch rules, which every
// new port is), and without a loader's process handle (an emulator: Ryujinx gives the program no exception and ended it
// here, 25 s into a run).
// Port 1485 (host code round, 2026-12-27): "another such load" is one of the game's code. The run-ahead helper's look, which is in
// every program, counted as one, so the test was made in games without a rule too. count_own (renut_prefetch_selftest_rules_only
// = false): as before.
extern "C" uint32_t RexSpecLoadSelfTest(uint32_t count_own) {
  if (!RexGmBase()) return 0xFFFFFFFFu;
  const ptrdiff_t own = count_own ? 1 : __stop_rex_spec_load_own - __start_rex_spec_load_own;
  if (__stop_rex_spec_load - __start_rex_spec_load <= own || envGetOwnProcessHandle() == INVALID_HANDLE) return 0xFFFFFFFEu;
  uint32_t v = 0xFFFFFFFFu;
  __asm__ __volatile__(
      "1:\tldr %w0, [%1]\n\t.pushsection rex_spec_load, \"a\", %%progbits\n\t.balign 4\n\t.word 1b - .\n\t.popsection\n\t"
      ".pushsection rex_spec_load_own, \"a\", %%progbits\n\t.balign 4\n\t.word 1b - .\n\t.popsection"
      : "=r"(v)
      : "r"(reinterpret_cast<const uint8_t*>(RexGmBase()) + 0xFFE00000u));
  return v;
}

void ExceptionHandler::Install(Handler fn, void* data) {
  // There is nothing to install in the system: __libnx_exception_handler exists
  // once linked. This only records the handler.
  for (size_t i = 0; i < kMaxHandlerCount; ++i) {
    if (!handlers_[i].first) {
      handlers_[i].first = fn;
      handlers_[i].second = data;
      return;
    }
  }
  assert_always("Too many exception handlers installed");
}

void ExceptionHandler::Uninstall(Handler fn, void* data) {
  for (size_t i = 0; i < kMaxHandlerCount; ++i) {
    if (handlers_[i].first == fn && handlers_[i].second == data) {
      for (; i < kMaxHandlerCount - 1; ++i) {
        handlers_[i] = handlers_[i + 1];
      }
      handlers_[i].first = nullptr;
      handlers_[i].second = nullptr;
      break;
    }
  }
}

}  // namespace rex::arch


/*
 * NEON probe (diagnostic, only with <log folder>/neon_probe.flag on the SD card).
 *
 * Loads a known pattern into q0-q31, reads a watched guest page (every read is an emulated fault,
 * the same path as the game's reads of GPU-watched memory) and checks that q0-q31 come back intact.
 * A higher-priority thread on the same core wakes every few microseconds and dirties NEON, so the
 * faulting thread is preempted inside the exception windows now and then. It runs twice, without
 * and with g_rex_exc_neon_fix, and writes the counts to <log folder>/neon_probe.log.
 */
namespace {

struct NeonProbeState {
  volatile bool stop = false;
  const uint8_t* page = nullptr;
  uint64_t iterations = 0;
  uint64_t bad_iterations = 0;
  uint64_t bad_regs[32] = {};
  uint64_t duration_ns = 0;
};

uint32_t NeonProbeOnce(const uint8_t* page, const uint8_t* pat, uint8_t* out) {
  uint32_t v;
  __asm__ volatile(
      "ldp q0, q1, [%[p], #0]\n"
      "ldp q2, q3, [%[p], #32]\n"
      "ldp q4, q5, [%[p], #64]\n"
      "ldp q6, q7, [%[p], #96]\n"
      "ldp q8, q9, [%[p], #128]\n"
      "ldp q10, q11, [%[p], #160]\n"
      "ldp q12, q13, [%[p], #192]\n"
      "ldp q14, q15, [%[p], #224]\n"
      "ldp q16, q17, [%[p], #256]\n"
      "ldp q18, q19, [%[p], #288]\n"
      "ldp q20, q21, [%[p], #320]\n"
      "ldp q22, q23, [%[p], #352]\n"
      "ldp q24, q25, [%[p], #384]\n"
      "ldp q26, q27, [%[p], #416]\n"
      "ldp q28, q29, [%[p], #448]\n"
      "ldp q30, q31, [%[p], #480]\n"
      "ldr %w[v], [%[a]]\n"
      "stp q0, q1, [%[o], #0]\n"
      "stp q2, q3, [%[o], #32]\n"
      "stp q4, q5, [%[o], #64]\n"
      "stp q6, q7, [%[o], #96]\n"
      "stp q8, q9, [%[o], #128]\n"
      "stp q10, q11, [%[o], #160]\n"
      "stp q12, q13, [%[o], #192]\n"
      "stp q14, q15, [%[o], #224]\n"
      "stp q16, q17, [%[o], #256]\n"
      "stp q18, q19, [%[o], #288]\n"
      "stp q20, q21, [%[o], #320]\n"
      "stp q22, q23, [%[o], #352]\n"
      "stp q24, q25, [%[o], #384]\n"
      "stp q26, q27, [%[o], #416]\n"
      "stp q28, q29, [%[o], #448]\n"
      "stp q30, q31, [%[o], #480]\n"
      : [v] "=&r"(v)
      : [p] "r"(pat), [a] "r"(page), [o] "r"(out)
      : "memory", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31");
  return v;
}

void NeonProbeWaker(void* arg) {
  auto* st = static_cast<NeonProbeState*>(arg);
  uint32_t j = 0x5A5A0000;
  while (!st->stop) {
    ++j;
    __asm__ volatile(
        "dup v0.4s, %w[j]\n"
        "dup v1.4s, %w[j]\n"
        "dup v2.4s, %w[j]\n"
        "dup v3.4s, %w[j]\n"
        "dup v4.4s, %w[j]\n"
        "dup v5.4s, %w[j]\n"
        "dup v6.4s, %w[j]\n"
        "dup v7.4s, %w[j]\n"
        "dup v8.4s, %w[j]\n"
        "dup v9.4s, %w[j]\n"
        "dup v10.4s, %w[j]\n"
        "dup v11.4s, %w[j]\n"
        "dup v12.4s, %w[j]\n"
        "dup v13.4s, %w[j]\n"
        "dup v14.4s, %w[j]\n"
        "dup v15.4s, %w[j]\n"
        "dup v16.4s, %w[j]\n"
        "dup v17.4s, %w[j]\n"
        "dup v18.4s, %w[j]\n"
        "dup v19.4s, %w[j]\n"
        "dup v20.4s, %w[j]\n"
        "dup v21.4s, %w[j]\n"
        "dup v22.4s, %w[j]\n"
        "dup v23.4s, %w[j]\n"
        "dup v24.4s, %w[j]\n"
        "dup v25.4s, %w[j]\n"
        "dup v26.4s, %w[j]\n"
        "dup v27.4s, %w[j]\n"
        "dup v28.4s, %w[j]\n"
        "dup v29.4s, %w[j]\n"
        "dup v30.4s, %w[j]\n"
        "dup v31.4s, %w[j]\n"
        :
        : [j] "r"(j)
        : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31");
    svcSleepThread(20000);
  }
}

void NeonProbeWorker(void* arg) {
  auto* st = static_cast<NeonProbeState*>(arg);
  alignas(16) uint32_t pat[128];
  alignas(16) uint32_t out[128];
  const uint64_t t0 = armTicksToNs(armGetSystemTick());
  for (uint64_t i = 0; !st->stop; ++i) {
    for (uint32_t k = 0; k < 128; ++k) {
      pat[k] = static_cast<uint32_t>(i) * 0x9E3779B1u + k * 0x85EBCA77u + 1;
    }
    NeonProbeOnce(st->page, reinterpret_cast<const uint8_t*>(pat), reinterpret_cast<uint8_t*>(out));
    ++st->iterations;
    if (std::memcmp(pat, out, sizeof(pat)) != 0) {
      ++st->bad_iterations;
      for (int r = 0; r < 32; ++r) {
        if (std::memcmp(pat + r * 4, out + r * 4, 16) != 0) {
          ++st->bad_regs[r];
        }
      }
    }
    if (armTicksToNs(armGetSystemTick()) - t0 > 3000000000ull) {
      break;
    }
  }
  st->duration_ns = armTicksToNs(armGetSystemTick()) - t0;
}

void NeonProbePhase(const uint8_t* page, uint32_t fix, FILE* log) {
  g_rex_exc_neon_fix = fix;
  NeonProbeState st;
  st.page = page;
  Thread waker, worker;
  const int core = 2;
  if (R_FAILED(threadCreate(&waker, NeonProbeWaker, &st, nullptr, 0x10000, 0x20, core)) ||
      R_FAILED(threadCreate(&worker, NeonProbeWorker, &st, nullptr, 0x10000, 0x2C, core))) {
    std::fprintf(log, "fix=%u: threadCreate failed\n", fix);
    return;
  }
  threadStart(&worker);
  threadStart(&waker);
  threadWaitForExit(&worker);
  st.stop = true;
  threadWaitForExit(&waker);
  threadClose(&worker);
  threadClose(&waker);
  std::fprintf(log, "fix=%u: %" PRIu64 " emulated reads in %" PRIu64 " ms, %" PRIu64
               " with NEON corrupted\n", fix, st.iterations, st.duration_ns / 1000000,
               st.bad_iterations);
  for (int r = 0; r < 32; ++r) {
    if (st.bad_regs[r]) {
      std::fprintf(log, "  q%-2d corrupted %" PRIu64 " times\n", r, st.bad_regs[r]);
    }
  }
}

}  // namespace

extern "C" void RexSwitchNeonProbe(void) {
  char path[FS_MAX_PATH];
  std::snprintf(path, sizeof(path), "%sneon_probe.flag", RexSwitchLogDir());
  FILE* flag = std::fopen(path, "r");
  if (!flag) {
    return;
  }
  std::fclose(flag);
  std::snprintf(path, sizeof(path), "%sneon_probe.log", RexSwitchLogDir());
  FILE* log = std::fopen(path, "w");
  if (!log) {
    return;
  }
  uint8_t* base = RexGmBase();
  uint8_t* page = base ? base + 0x9FFF0000u : nullptr;
  size_t offset = 0;
  if (!page || !RexGmWindowToOffset(reinterpret_cast<uint64_t>(page), &offset) ||
      !RexGmCommit(offset & ~size_t(0xFFF), 0x1000, REX_GM_WRITE)) {
    std::fprintf(log, "could not commit the probe page\n");
    std::fclose(log);
    return;
  }
  (void)*reinterpret_cast<volatile uint32_t*>(page);  // map it into this view
  if (!RexGmProtect(page, 0x1000, REX_GM_READ, nullptr)) {
    std::fprintf(log, "could not watch the probe page\n");
    std::fclose(log);
    return;
  }
  const uint32_t saved = g_rex_exc_neon_fix;
  NeonProbePhase(page, 0, log);
  NeonProbePhase(page, 1, log);
  g_rex_exc_neon_fix = saved;
  RexGmProtect(page, 0x1000, REX_GM_WRITE, nullptr);
  std::fclose(log);
}

/*
 * The libnx entry point.
 *
 * Careful when linking: in libnx this symbol is weak, and a weak reference does not pull an object
 * out of a static library. There is no problem here because it lives in the same object as
 * ExceptionHandler::Install, which the MMIO handler references strongly, so the whole object comes
 * in. If it is ever split out, it has to go directly into the executable, like runtime_switch.cpp.
 */
extern "C" void __libnx_exception_handler(ThreadExceptionDump* ctx) {
  rex::arch::HandleSwitchException(ctx);
}

#endif  // REX_PLATFORM_SWITCH

/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <cstdlib>

#include <rex/assert.h>
#include <rex/cvar.h>
#include <rex/kernel.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/system/thread_state.h>
#include <rex/thread.h>
#if REX_PLATFORM_SWITCH
#include <switch.h>
#endif

// Port 1258 (tekken6-nx).
REXCVAR_DEFINE_BOOL(kernel_initial_r2, true, "Kernel",
                    "A guest thread starts with r2 = 0x20000000, the console's reserved register, as in Xenia; the compiler never "
                    "uses it, a title's own start-up code may look at it. false: 0, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::runtime {

thread_local ThreadState* thread_state_ = nullptr;

ThreadState::ThreadState(uint32_t thread_id, uint32_t stack_base, uint32_t pcr_address,
                         memory::Memory* memory)
    : memory_(memory), pcr_address_(pcr_address), thread_id_(thread_id) {
  if (thread_id_ == UINT_MAX) {
    // System thread. Assign the system thread ID with a high bit
    // set so people know what's up.
    uint32_t system_thread_handle = rex::thread::current_thread_system_id();
    thread_id_ = 0x80000000 | system_thread_handle;
  }

  // Set initial registers
  context_->r1.u64 = stack_base;    // Stack pointer
  if (REXCVAR_GET(kernel_initial_r2)) context_->r2.u64 = 0x20000000;  // port 1258
  context_->r13.u64 = pcr_address;  // PCR address

  // Note(tomc): the rexglue abi passes memory base via 'base' parameter to each function call,
  // so we don't need to store it in the context like JIT did.
}

ThreadState::~ThreadState() {
  if (thread_state_ == this) {
    thread_state_ = nullptr;
  }
}

void ThreadState::Bind(ThreadState* thread_state) {
  thread_state_ = thread_state;
}

ThreadState* ThreadState::Exchange(ThreadState* thread_state) {
  ThreadState*& bound = thread_state_;
  ThreadState* const before = bound;
  bound = thread_state;
  return before;
}

ThreadState* ThreadState::Get() {
  return thread_state_;
}

uint32_t ThreadState::GetThreadID() {
  auto* thread_state = Get();
  return thread_state ? thread_state->thread_id_ : 0xFFFFFFFF;
}

}  // namespace rex::runtime

namespace {
inline bool CrashHostReadable([[maybe_unused]] const void* ptr, [[maybe_unused]] size_t bytes) {
#if REX_PLATFORM_SWITCH
  MemoryInfo mi;
  u32 page_info = 0;
  const uint64_t addr = reinterpret_cast<uint64_t>(ptr);
  if (R_FAILED(svcQueryMemory(&mi, &page_info, addr))) return false;
  return (mi.perm & Perm_R) && addr >= mi.addr && (addr + bytes) <= (mi.addr + mi.size);
#else
  return ptr != nullptr;
#endif
}

inline uint32_t CrashReadBeU32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
}  // namespace

// Lock-free, allocation-free guest PPC backtrace for crash logs.
extern "C" int RexCrashCurrentGuestBacktrace(uint32_t* out_addrs, int max_frames) {
  if (!out_addrs || max_frames <= 0) return 0;
  auto* ts = rex::runtime::ThreadState::Get();
  if (!ts || !ts->memory()) return 0;
  const uint8_t* mem = ts->memory()->virtual_membase();
  if (!mem) return 0;
  const auto* ctx = ts->context();
  int count = 0;
  if (ctx->lr >= 0x82000000u && ctx->lr < 0x90000000u) {
    out_addrs[count++] = uint32_t(ctx->lr);
  }
  uint32_t sp = ctx->r1.u32;
  for (int depth = 0; depth < 32 && count < max_frames; ++depth) {
    if (sp < 0x70000000u || sp >= 0x7FFFFFF0u || (sp & 3u) != 0) break;
    if (!CrashHostReadable(mem + sp, 4)) break;
    const uint32_t prev_sp = CrashReadBeU32(mem + sp);
    if (prev_sp <= sp || prev_sp >= 0x7FFFFFFFu || (prev_sp - sp) > 0x40000u || (prev_sp & 3u) != 0) break;
    if (prev_sp >= 8u && CrashHostReadable(mem + (prev_sp - 8u), 4)) {
      const uint32_t saved_lr = CrashReadBeU32(mem + (prev_sp - 8u));
      if (saved_lr >= 0x82000000u && saved_lr < 0x90000000u) {
        out_addrs[count++] = saved_lr;
      }
    }
    sp = prev_sp;
  }
  return count;
}

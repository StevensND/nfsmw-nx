/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <algorithm>
#include <rex/latched_switch.h>  // port 459
#include <array>  // port 59: the multiple waits' objects
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/dbg.h>
#include <rex/kernel/xboxkrnl/private.h>
#include <rex/kernel/xboxkrnl/threading.h>
#include <rex/logging.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/system/kernel_state.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/thread_state.h>
#include <rex/system/user_module.h>
#include <rex/system/wait_trace.h>  // port 1185
#include <rex/system/util/handle_words.h>  // port 1670
#include <rex/system/util/string_utils.h>
#include <rex/system/xevent.h>
#include <rex/system/xmutant.h>
#include <rex/system/xsemaphore.h>
#include <rex/system/xthread.h>
#include <rex/system/xtimer.h>
#include <rex/system/xtypes.h>
#include <rex/thread/atomic.h>
#include <rex/thread/mutex.h>
#include <rex/thread/semaphore_word.h>  // game-code batch 4, ideas 255-257
#include <rex/thread/yield_rules.h>  // port 2031
#include <rex/latched_switch.h>  // port 2031
#include <rex/kernel/guest_block_hook.h>  // ssasr-nx (the thread batch F3)
#include <rex/kernel/level_imports.h>  // game-code batch 4, idea 261
#include <rex/system/kernel_exact_rules.h>  // port 579
#include "event_words.h"  // port 1672

// Ports 579 (upstream ReXGlue SDK v0.13.0's kernel fixes, github.com/rexglue/rexglue-sdk, BSD-3-Clause): each on, as the console does; false: as before.
// Port 615 (f3-nx v1.0.2, YottaImoto/F3NX 5c276b60, its xboxkrnl_threading.cpp; Gamebryo reads its TLS slots all the time):
// KeTlsGetValue as a raw export that reads the slot from the guest memory base it is given (XThread::GetTLSValueFast),
// without the marshalling wrapper and the memory lookup. The same value (GetTLSValue's bound and read); a call from a
// thread with no XThread answers 0. false: the wrapped KeTlsGetValue_entry, as before.
REXCVAR_DEFINE_BOOL(kernel_tls_get_value_fast, true, "Kernel",
                    "KeTlsGetValue read straight from the guest memory base (the same value, less work a call; "
                    "f3-nx). false: the marshalled export, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(kernel_rwlock_writer_wake, true, "Kernel",
                    "Port 579 (upstream v0.13.0 a22bd97): the exclusive owner releasing a read/write lock with no reader "
                    "waiting wakes the waiting writer (the base drove the readers' count to -1 and woke nobody: the "
                    "writer waited forever). false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(kernel_wait_all_duplicates, true, "Kernel",
                    "Port 579 (upstream 6514222): a wait for all that names one object twice (by any handle) fails with "
                    "STATUS_INVALID_PARAMETER_MIX, and more than 64 objects with STATUS_INVALID_PARAMETER, as on the "
                    "console. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(kernel_suspend_counts_exact, true, "Kernel",
                    "Port 579 (upstream 3dfaf6d): a thread's suspend count stops at 127 (STATUS_SUSPEND_COUNT_EXCEEDED; "
                    "the base's 8-bit count wrapped to 0), NtSuspendThread writes the count only when it succeeds, and "
                    "KeResumeThread returns the previous count, not a status. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(kernel_suspend_counts_signed, true, "Kernel",
                    "Port 978 (rr6-nx's sync, 2026-12-19; with kernel_suspend_counts_exact): the 8-bit suspend count read "
                    "as signed. On Windows a resume of a running thread takes the count below 0 (255 = -1: a resume "
                    "waiting); a suspend from there is allowed and stops the thread only when the count becomes positive, "
                    "and a resume wakes the host thread only when the count was positive. Before, the count stuck at 127 "
                    "or 255 and a worker resumed by itself slept for good (Ridge Racer 6's PC 'Now Loading' hang, about "
                    "one run in four). The Switch's counts never go below 0. false: port 579 as taken")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(kernel_release_counts_exact, true, "Kernel",
                    "Port 579 (upstream f668146): NtReleaseSemaphore writes the previous count only when it succeeds, and "
                    "NtCancelTimer writes its state as the one byte the caller gave (the base wrote 4 bytes, 3 of them "
                    "past it). false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(thread_suspend_log, false, "Kernel",
                    "Diagnostic (culdcept-nx, 2026-11-19): log every NtResumeThread and every NtSuspendThread a thread "
                    "makes on itself ([suspend] lines: the thread, the counts, the guest caller)");

namespace rex::kernel::xboxkrnl {
using namespace rex::system;
using rex::runtime::current_ppc_context;

// r13 + 0x100: pointer to thread local state
// Thread local state:
//   0x058: kernel time
//   0x14C: thread id
//   0x150: if >0 then error states don't get set
//   0x160: last error

// GetCurrentThreadId:
// lwz       r11, 0x100(r13)
// lwz       r3, 0x14C(r11)

// RtlGetLastError:
// lwz r11, 0x150(r13)
// if (r11 == 0) {
//   lwz r11, 0x100(r13)
//   stw r3, 0x160(r11)
// }

// RtlSetLastError:
// lwz r11, 0x150(r13)
// if (r11 == 0) {
//   lwz r11, 0x100(r13)
//   stw r3, 0x160(r11)
// }

// RtlSetLastNTError:
// r3 = RtlNtStatusToDosError(r3)
// lwz r11, 0x150(r13)
// if (r11 == 0) {
//   lwz r11, 0x100(r13)
//   stw r3, 0x160(r11)
// }

template <typename T>
object_ref<T> LookupNamedObject(KernelState* kernel_state, uint32_t obj_attributes_ptr) {
  // If the name exists and its type matches, we can return that (ref+1)
  // with a success of NAME_EXISTS.
  // If the name exists and its type doesn't match, we do NAME_COLLISION.
  // Otherwise, we add like normal.
  if (!obj_attributes_ptr) {
    return nullptr;
  }
  auto obj_attributes =
      kernel_state->memory()->TranslateVirtual<X_OBJECT_ATTRIBUTES*>(obj_attributes_ptr);
  assert_true(obj_attributes->name_ptr != 0);
  auto name = util::TranslateAnsiStringAddress(kernel_state->memory(), obj_attributes->name_ptr);
  if (!name.empty()) {
    X_HANDLE handle = X_INVALID_HANDLE_VALUE;
    X_RESULT result = kernel_state->object_table()->GetObjectByName(name, &handle);
    if (XSUCCEEDED(result)) {
      // Found something! It's been retained, so return.
      auto obj = kernel_state->object_table()->LookupObject<T>(handle);
      if (obj) {
        // The caller will do as it likes.
        obj->ReleaseHandle();
        return obj;
      }
    }
  }
  return nullptr;
}

u32 ExCreateThread_entry(mapped_u32 handle_ptr, u32 stack_size, mapped_u32 thread_id_ptr,
                         u32 xapi_thread_startup, mapped_void start_address,
                         mapped_void start_context, u32 creation_flags) {
  REXKRNL_IMPORT_TRACE(
      "ExCreateThread", "stack={:#x} xapi_startup={:#x} start={:#x} context={:#x} flags={:#x}",
      (uint32_t)stack_size, (uint32_t)xapi_thread_startup, start_address.guest_address(),
      start_context.guest_address(), (uint32_t)creation_flags);
  // http://jafile.com/uploads/scoop/main.cpp.txt
  // DWORD
  // LPHANDLE Handle,
  // DWORD    StackSize,
  // LPDWORD  ThreadId,
  // LPVOID   XapiThreadStartup, ?? often 0
  // LPVOID   StartAddress,
  // LPVOID   StartContext,
  // DWORD    CreationFlags // 0x80?

  // Determine target process based on creation flags.
  uint32_t guest_process = REX_KERNEL_STATE()->GetTitleProcess();
  if (creation_flags & 2) {
    REXKRNL_WARN("[ExCreateThread] Guest is creating a system thread!");
    guest_process = REX_KERNEL_STATE()->GetSystemProcess();
  }

  // Inherit default stack size
  uint32_t actual_stack_size = stack_size;

  if (actual_stack_size == 0) {
    actual_stack_size = REX_KERNEL_STATE()->GetExecutableModule()->stack_size();
  }

  // Stack must be aligned to 16kb pages
  actual_stack_size = std::max((uint32_t)0x4000, ((actual_stack_size + 0xFFF) & 0xFFFFF000));

  auto thread = object_ref<XThread>(new XThread(
      REX_KERNEL_STATE(), actual_stack_size, xapi_thread_startup, start_address.guest_address(),
      start_context.guest_address(), creation_flags, true, false, guest_process));

  X_STATUS result = thread->Create();
  if (XFAILED(result)) {
    // Failed!
    REXKRNL_ERROR("Thread creation failed: {:08X}", result);
    return result;
  }

  if (XSUCCEEDED(result)) {
    if (handle_ptr) {
      if (creation_flags & 0x80) {
        *handle_ptr = thread->guest_object();
      } else {
        *handle_ptr = thread->handle();
      }
    }
    if (thread_id_ptr) {
      *thread_id_ptr = thread->thread_id();
    }
  }
  REXKRNL_IMPORT_RESULT("ExCreateThread", "{:#x} handle={:#x} tid={}", result,
                        handle_ptr ? (uint32_t)*handle_ptr : 0,
                        thread_id_ptr ? (uint32_t)*thread_id_ptr : 0);
  return result;
}

u32 ExTerminateThread_entry(u32 exit_code) {
  XThread* thread = XThread::GetCurrentThread();

  // NOTE: this kills us right now. We won't return from it.
  return thread->Exit(exit_code);
}

u32 NtResumeThread_entry(u32 handle, mapped_u32 suspend_count_ptr) {
  X_RESULT result = X_STATUS_INVALID_HANDLE;
  uint32_t suspend_count = 0;

  auto thread = REX_KERNEL_OBJECTS()->LookupObject<XThread>(handle);
  if (thread) {
    REXKRNL_TRACE("[NtResumeThread] handle={:08X} thread={}", uint32_t(handle), thread->name());
    result = thread->Resume(&suspend_count);
    if (REXCVAR_GET(thread_suspend_log)) {
      auto* ctx = current_ppc_context();
      REXKRNL_INFO("[suspend] NtResumeThread {:08X} (id {}) by id {}: previous count {}, now {}; caller lr {:08X}",
                   uint32_t(handle), thread->thread_id(),
                   XThread::GetCurrentThread() ? XThread::GetCurrentThread()->thread_id() : 0u, suspend_count,
                   thread->suspend_count(), ctx ? uint32_t(ctx->lr) : 0u);
    }
  } else {
    REXKRNL_WARN("[NtResumeThread] handle={:08X} NOT FOUND", uint32_t(handle));
  }
  if (suspend_count_ptr) {
    *suspend_count_ptr = suspend_count;
  }

  REXKRNL_TRACE("[NtResumeThread] -> {:#x} suspend_count={}", result, suspend_count);
  return result;
}

u32 KeResumeThread_entry(mapped_void thread_ptr) {
  X_STATUS result = X_STATUS_SUCCESS;
  auto thread = XObject::GetNativeObject<XThread>(REX_KERNEL_STATE(), thread_ptr);
  // Port 579 (kernel_suspend_counts_exact): KeResumeThread returns the previous suspend count (0 for none found).
  static std::atomic<int8_t> counts_exact_slot{0};  // port 1178
  const bool counts_exact =
      ::rex::LatchedFlag(counts_exact_slot, [] { return bool(REXCVAR_GET(kernel_suspend_counts_exact)); });
  if (counts_exact) {
    uint32_t previous = 0;
    if (thread)
      thread->Resume(&previous);
    else
      REXKRNL_WARN("[KeResumeThread] ptr={:08X} NOT FOUND", thread_ptr.guest_address());
    return previous;
  }
  if (thread) {
    REXKRNL_TRACE("[KeResumeThread] ptr={:08X} thread={}", thread_ptr.guest_address(),
                  thread->name());
    result = thread->Resume();
  } else {
    REXKRNL_WARN("[KeResumeThread] ptr={:08X} NOT FOUND", thread_ptr.guest_address());
    result = X_STATUS_INVALID_HANDLE;
  }

  REXKRNL_TRACE("[KeResumeThread] -> {:#x}", result);
  return result;
}

u32 NtSuspendThread_entry(u32 handle, mapped_u32 suspend_count_ptr) {
  X_RESULT result = X_STATUS_SUCCESS;
  uint32_t suspend_count = 0;

  auto thread = REX_KERNEL_OBJECTS()->LookupObject<XThread>(handle);
  if (thread) {
    if (thread->type() != XObject::Type::Thread) {
      return X_STATUS_OBJECT_TYPE_MISMATCH;
    }

    auto guest_thread = thread->guest_object<X_KTHREAD>();
    if (guest_thread->terminated) {
      return X_STATUS_THREAD_IS_TERMINATING;
    }

    REXKRNL_TRACE("[NtSuspendThread] handle={:08X} thread={}", uint32_t(handle), thread->name());
#if REX_PLATFORM_LINUX || REX_PLATFORM_MAC
    auto* current_thread = XThread::GetCurrentThread();
    bool is_self_suspend = current_thread && current_thread == thread.get();
    if (is_self_suspend) {
      REXKRNL_TRACE("[NtSuspendThread] self-suspend for thread={:08X}", uint32_t(handle));
      if (REXCVAR_GET(thread_suspend_log)) {
        auto* ctx = current_ppc_context();
        REXKRNL_INFO("[suspend] NtSuspendThread {:08X} (id {}) on itself: count {}; caller lr {:08X}", uint32_t(handle),
                     thread->thread_id(), thread->suspend_count(), ctx ? uint32_t(ctx->lr) : 0u);
      }
      suspend_count = thread->SelfSuspend();
      result = X_STATUS_SUCCESS;
      if (REXCVAR_GET(thread_suspend_log))
        REXKRNL_INFO("[suspend] {:08X} (id {}) runs again (it was {} before its suspend)", uint32_t(handle),
                     thread->thread_id(), suspend_count);
    } else {
      result = thread->Suspend(&suspend_count);
    }
#else
    if (REXCVAR_GET(thread_suspend_log)) {
      auto* ctx = current_ppc_context();
      REXKRNL_INFO("[suspend] NtSuspendThread {:08X} (id {}) by id {}: count {}; caller lr {:08X}", uint32_t(handle),
                   thread->thread_id(), XThread::GetCurrentThread() ? XThread::GetCurrentThread()->thread_id() : 0u,
                   thread->suspend_count(), ctx ? uint32_t(ctx->lr) : 0u);
    }
    result = thread->Suspend(&suspend_count);
    if (REXCVAR_GET(thread_suspend_log))
      REXKRNL_INFO("[suspend] {:08X} (id {}) runs again or was suspended (count before {})", uint32_t(handle),
                   thread->thread_id(), suspend_count);
#endif
  } else {
    REXKRNL_WARN("[NtSuspendThread] handle={:08X} NOT FOUND", uint32_t(handle));
    result = X_STATUS_INVALID_HANDLE;
  }

  // Port 579 (kernel_suspend_counts_exact): a refused suspend leaves the caller's count alone.
  static std::atomic<int8_t> counts_exact_slot{0};  // port 1178
  const bool counts_exact =
      ::rex::LatchedFlag(counts_exact_slot, [] { return bool(REXCVAR_GET(kernel_suspend_counts_exact)); });
  if (suspend_count_ptr && (!counts_exact || XSUCCEEDED(result))) {
    *suspend_count_ptr = suspend_count;
  }

  REXKRNL_TRACE("[NtSuspendThread] -> {:#x} suspend_count={}", result, suspend_count);
  return result;
}

namespace {

void UpdateGuestStackPointers(X_KTHREAD* kthread, X_KPCR* pcr, PPCContext* ctx, uint32_t sp,
                              uint32_t stack_alloc_base, uint32_t stack_base,
                              uint32_t stack_limit) {
  kthread->stack_alloc_base = stack_alloc_base;
  kthread->stack_base = stack_base;
  kthread->stack_limit = stack_limit;
  pcr->stack_base_ptr = stack_base;
  pcr->stack_end_ptr = stack_limit;
  ctx->r1.u64 = sp;
}

}  // namespace

void KeSetCurrentStackPointers_entry(mapped_void stack_ptr, ppc_ptr_t<X_KTHREAD> thread,
                                     mapped_void stack_alloc_base, mapped_void stack_base,
                                     mapped_void stack_limit) {
  auto current_thread = XThread::GetCurrentThread();
  auto context = current_thread->thread_state()->context();
  auto pcr =
      REX_KERNEL_MEMORY()->TranslateVirtual<X_KPCR*>(static_cast<uint32_t>(context->r13.u64));

  UpdateGuestStackPointers(thread, pcr, context, stack_ptr.guest_address(),
                           stack_alloc_base.value(), stack_base.value(), stack_limit.value());
}

u32 KeSetAffinityThread_entry(mapped_void thread_ptr, u32 affinity,
                              mapped_u32 previous_affinity_ptr) {
  REXKRNL_IMPORT_TRACE("KeSetAffinityThread", "thread={:#x} affinity={:#x}",
                       thread_ptr.guest_address(), (uint32_t)affinity);
  // The Xbox 360, according to disassembly of KeSetAffinityThread, unlike
  // Windows NT, stores the previous affinity via the pointer provided as an
  // argument, not in the return value - the return value is used for the
  // result.
  if (!affinity) {
    return X_STATUS_INVALID_PARAMETER;
  }
  auto thread = XObject::GetNativeObject<XThread>(REX_KERNEL_STATE(), thread_ptr);
  if (!thread) {
    REXKRNL_IMPORT_WARN("KeSetAffinityThread", "invalid thread handle ptr={:#x}",
                        thread_ptr.guest_address());
    return X_STATUS_INVALID_HANDLE;
  }
  if (previous_affinity_ptr) {
    *previous_affinity_ptr = uint32_t(1) << thread->active_cpu();
  }
  thread->SetAffinity(affinity);
  REXKRNL_IMPORT_RESULT("KeSetAffinityThread", "0x0");
  return X_STATUS_SUCCESS;
}

u32 KeQueryBasePriorityThread_entry(mapped_void thread_ptr) {
  REXKRNL_IMPORT_TRACE("KeQueryBasePriorityThread", "thread={:#x}", thread_ptr.guest_address());
  int32_t priority = 0;

  auto thread = XObject::GetNativeObject<XThread>(REX_KERNEL_STATE(), thread_ptr);
  if (thread) {
    priority = thread->QueryPriority();
  }

  REXKRNL_IMPORT_RESULT("KeQueryBasePriorityThread", "{}", priority);
  return priority;
}

u32 KeSetBasePriorityThread_entry(mapped_void thread_ptr, u32 increment) {
  REXKRNL_IMPORT_TRACE("KeSetBasePriorityThread", "thread={:#x} increment={}",
                       thread_ptr.guest_address(), (int32_t)increment);
  int32_t prev_priority = 0;
  auto thread = XObject::GetNativeObject<XThread>(REX_KERNEL_STATE(), thread_ptr);

  if (thread) {
    prev_priority = thread->QueryPriority();
    thread->SetPriority(increment);
  }
  REXKRNL_IMPORT_RESULT("KeSetBasePriorityThread", "prev_priority={}", prev_priority);

  return prev_priority;
}

u32 KeSetDisableBoostThread_entry(ppc_ptr_t<X_KTHREAD> thread_ptr, u32 disabled) {
  auto old_boost_disabled = reinterpret_cast<std::atomic_uint8_t*>(&thread_ptr->boost_disabled)
                                ->exchange(static_cast<uint8_t>(disabled));
  return old_boost_disabled;
}

u32 KeGetCurrentProcessType_entry() {
  auto current_thread = XThread::GetCurrentThread();
  auto context = current_thread->thread_state()->context();
  auto pcr =
      REX_KERNEL_MEMORY()->TranslateVirtual<X_KPCR*>(static_cast<uint32_t>(context->r13.u64));

  if (pcr->prcb_data.dpc_active) {
    return pcr->processtype_value_in_dpc;
  }

  auto thread = REX_KERNEL_MEMORY()->TranslateVirtual<X_KTHREAD*>(pcr->prcb_data.current_thread);
  return thread->process_type;
}

void KeSetCurrentProcessType_entry(u32 type) {
  // One of X_PROCTYPE_?
  assert_true(type <= 2);

  REX_KERNEL_STATE()->set_process_type(type);

  auto current_thread = XThread::GetCurrentThread();
  auto context = current_thread->thread_state()->context();
  auto pcr =
      REX_KERNEL_MEMORY()->TranslateVirtual<X_KPCR*>(static_cast<uint32_t>(context->r13.u64));

  if (pcr->prcb_data.dpc_active) {
    pcr->processtype_value_in_dpc = static_cast<uint8_t>(type);
  }
}

u32 KeQueryPerformanceFrequency_entry() {
  uint64_t result = chrono::Clock::guest_tick_frequency();
  return static_cast<uint32_t>(result);
}

u32 KeDelayExecutionThread_entry(u32 processor_mode, u32 alertable, mapped_u64 interval_ptr) {
  rex::kernel::RunGuestBlockHook();  // ssasr-nx (the thread batch F3): a held draw run published first
#if defined(__SWITCH__)
  XThread* const thread = XThread::Current();  // (port 1912: GetCurrentThread's, in line)
#else
  XThread* const thread = XThread::GetCurrentThread();
#endif

  if (alertable) {
    thread->DeliverAPCs();
  }

  X_STATUS result;
  {
    ::rex::system::waitreg::WaitTraceSpan span("sleep");  // port 1185
    result = thread->Delay(processor_mode, alertable, *interval_ptr);
  }

  if (alertable && result == X_STATUS_USER_APC) {
    thread->DeliverAPCs();
  }

  return result;
}

u32 NtYieldExecution_entry() {
  rex::kernel::RunGuestBlockHook();  // ssasr-nx (the thread batch F3): a held draw run published first
  rex::thread::MaybeYield();
  return X_STATUS_SUCCESS;
}

void KeQuerySystemTime_entry(mapped_u64 time_ptr) {
  uint64_t time = chrono::Clock::QueryGuestSystemTime();
  if (time_ptr) {
    *time_ptr = time;
  }
}

// https://msdn.microsoft.com/en-us/library/ms686801
u32 KeTlsAlloc_entry() {
  uint32_t slot = REX_KERNEL_STATE()->AllocateTLS(current_ppc_context());
  if (slot != X_TLS_OUT_OF_INDEXES) {
    XThread::GetCurrentThread()->SetTLSValue(slot, 0);
  }
  REXKRNL_IMPORT_RESULT("KeTlsAlloc", "slot={}", slot);
  return slot;
}

// https://msdn.microsoft.com/en-us/library/ms686804
u32 KeTlsFree_entry(u32 tls_index) {
  REXKRNL_IMPORT_TRACE("KeTlsFree", "slot={}", (uint32_t)tls_index);
  if (tls_index == X_TLS_OUT_OF_INDEXES) {
    REXKRNL_IMPORT_RESULT("KeTlsFree", "0 (invalid)");
    return 0;
  }

  REX_KERNEL_STATE()->FreeTLS(current_ppc_context(), tls_index);
  REXKRNL_IMPORT_RESULT("KeTlsFree", "1");
  return 1;
}

// https://msdn.microsoft.com/en-us/library/ms686812
u32 KeTlsGetValue_entry(u32 tls_index) {
  // xboxkrnl doesn't actually have an error branch - it always succeeds, even
  // if it overflows the TLS.
  uint32_t value = 0;
  if (XThread::GetCurrentThread()->GetTLSValue(tls_index, &value)) {
    return value;
  }

  return 0;
}

// https://msdn.microsoft.com/en-us/library/ms686818
u32 KeTlsSetValue_entry(u32 tls_index, u32 tls_value) {
  REXKRNL_IMPORT_TRACE("KeTlsSetValue", "slot={} value={:#x}", (uint32_t)tls_index,
                       (uint32_t)tls_value);
  // xboxkrnl doesn't actually have an error branch - it always succeeds, even
  // if it overflows the TLS.
  if (XThread::GetCurrentThread()->SetTLSValue(tls_index, tls_value)) {
    REXKRNL_IMPORT_RESULT("KeTlsSetValue", "1");
    return 1;
  }

  REXKRNL_IMPORT_RESULT("KeTlsSetValue", "0");
  return 0;
}

void KeInitializeEvent_entry(ppc_ptr_t<X_KEVENT> event_ptr, u32 event_type, u32 initial_state) {
  event_ptr.Zero();
  event_ptr->header.type = event_type;
  event_ptr->header.signal_state = (uint32_t)initial_state;
  auto ev = XObject::GetNativeObject<XEvent>(REX_KERNEL_STATE(), event_ptr, event_type);
  if (!ev) {
    assert_always();
    return;
  }
}

// Port 678 (prototype-nx, 2026-12-06, the goal of 30 fps at 50 % crowd: the draw thread waits ~17 ms a frame on other
// threads): a census of the guest's blocking waits and of who signals what. Every 10 s: the waits by thread, caller (two return
// addresses up the guest stack) and object, with their time, and for the objects waited on longest, the threads and
// callers that signalled them. Diagnostic only: the waits and signals run as before.
REXCVAR_DEFINE_BOOL(prototype_kernel_wait_census, false, "Threading",
                    "Port 678 (prototype-nx; diagnostic, off): log every 10 s the guest's blocking waits (thread, caller, object, time) and who signals those "
                    "objects")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace wait_census {
struct Entry {
  uint64_t key = 0;   // thread id << 48 ^ caller << 16 ^ object
  uint32_t thread = 0, lr1 = 0, lr2 = 0;
  const void *object = nullptr;
  uint64_t count = 0, ns = 0;
  std::string name;
};
std::mutex g_mutex;
std::vector<Entry> g_waits, g_signals;
uint64_t g_next_report_ns = 0;
// Port 1462 (idea 6613): at every event, release and wait: one byte, and the call only while it is on or not read yet.
std::atomic<int8_t> g_on{0};
[[gnu::noinline, gnu::cold]] bool OnSlow() {
  return ::rex::LatchedFlag(g_on, [] { return bool(REXCVAR_GET(prototype_kernel_wait_census)); });
}
[[gnu::always_inline]] inline bool On() { return LoadPlain(g_on) >= 0 && OnSlow(); }
uint64_t NowNs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}
// The caller of the kernel import's wrapper and its caller: the guest back chain (0(r1)) and each frame's saved LR at
// -8 of the frame above it (the 360 compiler's prologue).
void Callers(uint32_t &lr1, uint32_t &lr2, uint32_t &tid, std::string *name) {
  lr1 = lr2 = 0;
  tid = 0;
  if (!XThread::IsInThread())  // a host thread (GetCurrentThread asserts there)
    return;
  auto *thread = XThread::GetCurrentThread();
  if (!thread || !thread->is_guest_thread())
    return;
  tid = thread->thread_id();
  if (name)
    *name = thread->name();
  if (!thread->thread_state() || !thread->thread_state()->context())
    return;
  auto *ctx = thread->thread_state()->context();
  auto *mem = REX_KERNEL_MEMORY();
  // Only inside this thread's own stack, above its stack pointer (run103: the outermost frame's back chain is the
  // stack's top, an unmapped page above it).
  const uint32_t lo = uint32_t(ctx->r1.u32), hi = thread->guest_stack_top();
  const auto read = [&](uint32_t va) -> uint32_t {
    if (va < lo || hi == 0 || va > hi || hi - va < 4)  // (no va + 4: it wraps near 4 GiB)
      return 0;
    return rex::byte_swap(*reinterpret_cast<const uint32_t *>(mem->TranslateVirtual(va)));
  };
  lr1 = uint32_t(ctx->lr);
  const uint32_t f1 = read(uint32_t(ctx->r1.u32));
  const uint32_t f2 = f1 ? read(f1) : 0;
  lr2 = f2 ? read(f2 - 8) : 0;
  if (f1 && !lr2)
    lr2 = read(f1 - 8);
}
void Add(std::vector<Entry> &table, const void *object, uint64_t ns) {
  uint32_t lr1, lr2, tid;
  std::string name;
  Callers(lr1, lr2, tid, &name);
  const uint64_t key = (uint64_t(tid) << 48) ^ (uint64_t(lr1) << 16) ^ (uint64_t(lr2) * 0x9E3779B1u) ^
                       uint64_t(reinterpret_cast<uintptr_t>(object));
  std::lock_guard lock(g_mutex);
  for (auto &e : table)
    if (e.key == key) {
      ++e.count;
      e.ns += ns;
      return;
    }
  if (table.size() >= 4096)
    return;
  Entry e;
  e.key = key;
  e.thread = tid;
  e.lr1 = lr1;
  e.lr2 = lr2;
  e.object = object;
  e.count = 1;
  e.ns = ns;
  e.name = std::move(name);
  table.push_back(std::move(e));
}
// The entry of the most `what` among those `wanted` that no line has named yet (its count is not 0 before that); null: none.
// (Port 1467, idea 6655: a line at a time, where two std::sorts ordered up to 4096 entries of 80 bytes for the first 24 and 3.)
template <typename Wanted>
Entry *TakeMost(std::vector<Entry> &table, uint64_t Entry::*what, Wanted &&wanted) {
  Entry *most = nullptr;
  for (Entry &e : table)
    if (e.count && wanted(e) && (!most || e.*what > most->*what))
      most = &e;
  return most;
}
void Report(uint64_t now) {
  std::vector<Entry> waits, signals;
  {
    std::lock_guard lock(g_mutex);
    if (now < g_next_report_ns)
      return;
    const bool first = g_next_report_ns == 0;
    g_next_report_ns = now + 10000000000ull;
    waits.swap(g_waits);
    signals.swap(g_signals);
    if (first)
      return;
  }
  std::string line;
  for (int i = 0; i < 24; ++i) {
    Entry *const wait = TakeMost(waits, &Entry::ns, [](const Entry &) { return true; });
    if (!wait)
      break;
    const Entry &w = *wait;
    line += fmt::format("\n  wait {:.1f} ms x{} | {} (t{}) at {:08X} <- {:08X} on {}", double(w.ns) / 1e6, w.count,
                        w.name, w.thread, w.lr1, w.lr2, w.object);
    wait->count = 0;
    // (Several waits may be on one object: each names its three signallers.)
    Entry *named[3] = {};
    for (Entry *&s : named) {
      s = TakeMost(signals, &Entry::count, [&](const Entry &g) {
        return g.object == w.object && &g != named[0] && &g != named[1];
      });
      if (!s)
        break;
      line += fmt::format("\n      signalled x{} by {} (t{}) at {:08X} <- {:08X}", s->count, s->name, s->thread, s->lr1, s->lr2);
    }
  }
  REXLOG_INFO("[kernel_wait_census] the guest's blocking waits in the last 10 s, longest first:{}", line);
}
}  // namespace wait_census

uint32_t xeKeSetEvent(X_KEVENT* event_ptr, uint32_t increment, uint32_t wait) {
  auto ev = XObject::GetNativeObject<XEvent>(REX_KERNEL_STATE(), event_ptr);
  if (!ev) {
    assert_always();
    return 0;
  }

  return ev->Set(increment, !!wait);
}

// Port 1462 (idea 6619): the census's notes of a signal (kernel_wait_census, a diagnostic) out of the exports.
[[gnu::noinline, gnu::cold]] static void CensusSignalAt(void* event_ptr) {
  if (auto ev = XObject::GetNativeObject<XEvent>(REX_KERNEL_STATE(), event_ptr))
    wait_census::Add(wait_census::g_signals, ev.get(), 0);
}
[[gnu::noinline, gnu::cold]] static void CensusSignalOf(uint32_t handle) {
  if (auto ev = REX_KERNEL_OBJECTS()->LookupObject<XEvent>(handle))
    wait_census::Add(wait_census::g_signals, ev.get(), 0);
}

u32 KeSetEvent_entry(ppc_ptr_t<X_KEVENT> event_ptr, u32 increment, u32 wait) {
  if (wait_census::On()) [[unlikely]]  // prototype-nx (2026-12-06)
    CensusSignalAt(event_ptr);
  return xeKeSetEvent(event_ptr, increment, wait);
}

u32 KePulseEvent_entry(ppc_ptr_t<X_KEVENT> event_ptr, u32 increment, u32 wait) {
  auto ev = XObject::GetNativeObject<XEvent>(REX_KERNEL_STATE(), event_ptr);
  if (!ev) {
    assert_always();
    return 0;
  }

  return ev->Pulse(increment, !!wait);
}

u32 KeResetEvent_entry(ppc_ptr_t<X_KEVENT> event_ptr) {
  auto ev = XObject::GetNativeObject<XEvent>(REX_KERNEL_STATE(), event_ptr);
  if (!ev) {
    assert_always();
    return 0;
  }

  return ev->Reset();
}

u32 NtCreateEvent_entry(mapped_u32 handle_ptr, ppc_ptr_t<X_OBJECT_ATTRIBUTES> obj_attributes_ptr,
                        u32 event_type, u32 initial_state) {
  // Check for an existing timer with the same name.
  auto existing_object =
      LookupNamedObject<XEvent>(REX_KERNEL_STATE(), obj_attributes_ptr.guest_address());
  if (existing_object) {
    if (existing_object->type() == XObject::Type::Event) {
      if (handle_ptr) {
        existing_object->RetainHandle();
        *handle_ptr = existing_object->handle();
      }
      return X_STATUS_OBJECT_NAME_EXISTS;
    } else {
      return X_STATUS_INVALID_HANDLE;
    }
  }

  auto ev = object_ref<XEvent>(new XEvent(REX_KERNEL_STATE()));
  ev->Initialize(!event_type, !!initial_state);

  // obj_attributes may have a name inside of it, if != NULL.
  if (obj_attributes_ptr) {
    ev->SetAttributes(obj_attributes_ptr.guest_address());
  }

  if (handle_ptr) {
    *handle_ptr = ev->handle();
  }
  return X_STATUS_SUCCESS;
}

uint32_t xeNtSetEvent(uint32_t handle, rex::be<uint32_t>* previous_state_ptr) {
  X_STATUS result = X_STATUS_SUCCESS;

  auto ev = REX_KERNEL_OBJECTS()->LookupObject<XEvent>(handle);
  if (ev) {
    int32_t was_signalled = ev->Set(0, false);
    if (previous_state_ptr) {
      *previous_state_ptr = static_cast<uint32_t>(was_signalled);
    }
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }

  return result;
}

u32 NtSetEvent_entry(u32 handle, mapped_u32 previous_state_ptr) {
  if (wait_census::On()) [[unlikely]]  // prototype-nx (2026-12-06)
    CensusSignalOf(handle);
  return xeNtSetEvent(handle, previous_state_ptr);
}

u32 NtPulseEvent_entry(u32 handle, mapped_u32 previous_state_ptr) {
  X_STATUS result = X_STATUS_SUCCESS;

  auto ev = REX_KERNEL_OBJECTS()->LookupObject<XEvent>(handle);
  if (ev) {
    int32_t was_signalled = ev->Pulse(0, false);
    if (previous_state_ptr) {
      *previous_state_ptr = static_cast<uint32_t>(was_signalled);
    }
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }

  return result;
}

uint32_t xeNtClearEvent(uint32_t handle) {
  X_STATUS result = X_STATUS_SUCCESS;

  auto ev = REX_KERNEL_OBJECTS()->LookupObject<XEvent>(handle);
  if (ev) {
    ev->Reset();
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }

  return result;
}

u32 NtClearEvent_entry(u32 handle) {
  return xeNtClearEvent(handle);
}

// https://msdn.microsoft.com/en-us/library/windows/hardware/ff552150(v=vs.85).aspx
void KeInitializeSemaphore_entry(ppc_ptr_t<X_KSEMAPHORE> semaphore_ptr, u32 count, u32 limit) {
  semaphore_ptr->header.type = 5;  // SemaphoreObject
  semaphore_ptr->header.signal_state = (uint32_t)count;
  semaphore_ptr->limit = (uint32_t)limit;

  auto sem = XObject::GetNativeObject<XSemaphore>(REX_KERNEL_STATE(), semaphore_ptr,
                                                  5 /* SemaphoreObject */);
  if (!sem) {
    assert_always();
    return;
  }
}

uint32_t xeKeReleaseSemaphore(X_KSEMAPHORE* semaphore_ptr, uint32_t increment, uint32_t adjustment,
                              uint32_t wait) {
  auto sem = XObject::GetNativeObject<XSemaphore>(REX_KERNEL_STATE(), semaphore_ptr);
  if (!sem) {
    assert_always();
    return 0;
  }

  // TODO(benvanik): increment thread priority?
  // TODO(benvanik): wait?

  int32_t previous_count = 0;
  [[maybe_unused]] bool success =
      sem->ReleaseSemaphore(static_cast<int32_t>(adjustment), &previous_count);
  return static_cast<uint32_t>(previous_count);
}

u32 KeReleaseSemaphore_entry(ppc_ptr_t<X_KSEMAPHORE> semaphore_ptr, u32 increment, u32 adjustment,
                             u32 wait) {
  return xeKeReleaseSemaphore(semaphore_ptr, increment, adjustment, wait);
}

u32 NtCreateSemaphore_entry(mapped_u32 handle_ptr, mapped_void obj_attributes_ptr, u32 count,
                            u32 limit) {
  // Check for an existing semaphore with the same name.
  auto existing_object =
      LookupNamedObject<XSemaphore>(REX_KERNEL_STATE(), obj_attributes_ptr.guest_address());
  if (existing_object) {
    if (existing_object->type() == XObject::Type::Semaphore) {
      if (handle_ptr) {
        existing_object->RetainHandle();
        *handle_ptr = existing_object->handle();
      }
      return X_STATUS_OBJECT_NAME_EXISTS;
    } else {
      return X_STATUS_INVALID_HANDLE;
    }
  }

  auto sem = object_ref<XSemaphore>(new XSemaphore(REX_KERNEL_STATE()));
  if (!sem->Initialize((int32_t)count, (int32_t)limit)) {
    if (handle_ptr) {
      *handle_ptr = 0;
    }
    sem->ReleaseHandle();
    return X_STATUS_INVALID_PARAMETER;
  }

  // obj_attributes may have a name inside of it, if != NULL.
  if (obj_attributes_ptr) {
    sem->SetAttributes(obj_attributes_ptr.guest_address());
  }

  if (handle_ptr) {
    *handle_ptr = sem->handle();
  }

  return X_STATUS_SUCCESS;
}

u32 NtReleaseSemaphore_entry(u32 sem_handle, u32 release_count, mapped_u32 previous_count_ptr) {
  X_STATUS result = X_STATUS_SUCCESS;
  int32_t previous_count = 0;

  auto sem = REX_KERNEL_OBJECTS()->LookupObject<XSemaphore>(sem_handle);
  if (sem) {
    if (wait_census::On()) [[unlikely]]  // prototype-nx (2026-12-06)
      wait_census::Add(wait_census::g_signals, sem.get(), 0);
    bool success = sem->ReleaseSemaphore(static_cast<int32_t>(release_count), &previous_count);
    if (!success) {
      result = X_STATUS_SEMAPHORE_LIMIT_EXCEEDED;
    }
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }
  // Port 579 (kernel_release_counts_exact): a release past the limit leaves the caller's previous count alone.
  static std::atomic<int8_t> release_exact_slot{0};  // port 1178
  const bool release_exact =
      ::rex::LatchedFlag(release_exact_slot, [] { return bool(REXCVAR_GET(kernel_release_counts_exact)); });
  if (previous_count_ptr && (!release_exact || XSUCCEEDED(result))) {
    *previous_count_ptr = (uint32_t)previous_count;
  }

  return result;
}

u32 NtCreateMutant_entry(mapped_u32 handle_out, ppc_ptr_t<X_OBJECT_ATTRIBUTES> obj_attributes,
                         u32 initial_owner) {
  // Check for an existing timer with the same name.
  auto existing_object =
      LookupNamedObject<XMutant>(REX_KERNEL_STATE(), obj_attributes.guest_address());
  if (existing_object) {
    if (existing_object->type() == XObject::Type::Mutant) {
      if (handle_out) {
        existing_object->RetainHandle();
        *handle_out = existing_object->handle();
      }
      return X_STATUS_OBJECT_NAME_EXISTS;
    } else {
      return X_STATUS_INVALID_HANDLE;
    }
  }

  auto mutant = object_ref<XMutant>(new XMutant(REX_KERNEL_STATE()));
  mutant->Initialize(initial_owner ? true : false);

  // obj_attributes may have a name inside of it, if != NULL.
  if (obj_attributes) {
    mutant->SetAttributes(obj_attributes.guest_address());
  }

  if (handle_out) {
    *handle_out = mutant->handle();
  }

  return X_STATUS_SUCCESS;
}

u32 NtReleaseMutant_entry(u32 mutant_handle, u32 unknown) {
  // This doesn't seem to be supported.
  // int32_t previous_count_ptr = SHIM_GET_ARG_32(2);

  // Whatever arg 1 is all games seem to set it to 0, so whether it's
  // abandon or wait we just say false. Which is good, cause they are
  // both ignored.
  assert_zero(unknown);
  uint32_t priority_increment = 0;
  bool abandon = false;
  bool wait = false;

  X_STATUS result = X_STATUS_SUCCESS;

  auto mutant = REX_KERNEL_OBJECTS()->LookupObject<XMutant>(mutant_handle);
  if (mutant) {
    result = mutant->ReleaseMutant(priority_increment, abandon, wait);
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }

  return result;
}

u32 NtCreateTimer_entry(mapped_u32 handle_ptr, mapped_void obj_attributes_ptr, u32 timer_type) {
  // timer_type = NotificationTimer (0) or SynchronizationTimer (1)

  // Check for an existing timer with the same name.
  auto existing_object =
      LookupNamedObject<XTimer>(REX_KERNEL_STATE(), obj_attributes_ptr.guest_address());
  if (existing_object) {
    if (existing_object->type() == XObject::Type::Timer) {
      if (handle_ptr) {
        existing_object->RetainHandle();
        *handle_ptr = existing_object->handle();
      }
      return X_STATUS_OBJECT_NAME_EXISTS;
    } else {
      return X_STATUS_INVALID_HANDLE;
    }
  }

  auto timer = object_ref<XTimer>(new XTimer(REX_KERNEL_STATE()));
  timer->Initialize(timer_type);

  // obj_attributes may have a name inside of it, if != NULL.
  if (obj_attributes_ptr) {
    timer->SetAttributes(obj_attributes_ptr.guest_address());
  }

  if (handle_ptr) {
    *handle_ptr = timer->handle();
  }

  return X_STATUS_SUCCESS;
}

void KeInitializeTimerEx_entry(ppc_ptr_t<X_KTIMER> timer_ptr, u32 timer_type, u32 proc_type) {
  assert_true(timer_type == 0 || timer_type == 1);
  assert_true(proc_type < 3);
  // Other fields are unmodified; they must carry through multiple calls.
  timer_ptr->header.process_type = static_cast<uint8_t>(proc_type & 0xFF);
  timer_ptr->header.inserted = 0;
  timer_ptr->header.type = static_cast<uint8_t>(timer_type + 8);
  timer_ptr->header.signal_state = 0;
  // Initialize wait list to point to itself (empty list).
  uint32_t wait_list_addr =
      timer_ptr.guest_address() + offsetof(X_DISPATCH_HEADER, wait_list_flink);
  timer_ptr->header.wait_list_flink = wait_list_addr;
  timer_ptr->header.wait_list_blink = wait_list_addr;
  timer_ptr->due_time = 0;
  timer_ptr->period = 0;
}

u32 NtSetTimerEx_entry(u32 timer_handle, mapped_u64 due_time_ptr,
                       mapped_void routine_ptr /*PTIMERAPCROUTINE*/, u32 unk_one,
                       mapped_void routine_arg, u32 resume, u32 period_ms, u32 unk_zero) {
  assert_true(unk_one == 1);
  assert_true(unk_zero == 0);

  uint64_t due_time = *due_time_ptr;

  X_STATUS result = X_STATUS_SUCCESS;

  auto timer = REX_KERNEL_OBJECTS()->LookupObject<XTimer>(timer_handle);
  if (timer) {
    result = timer->SetTimer(due_time, period_ms, routine_ptr.guest_address(),
                             routine_arg.guest_address(), resume ? true : false);
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }

  return result;
}

u32 NtCancelTimer_entry(u32 timer_handle, mapped_u32 current_state_ptr) {
  X_STATUS result = X_STATUS_SUCCESS;

  auto timer = REX_KERNEL_OBJECTS()->LookupObject<XTimer>(timer_handle);
  if (timer) {
    result = timer->Cancel();
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }
  if (current_state_ptr) {
    // Port 579 (kernel_release_counts_exact): the state is a BOOLEAN, one byte; 4 bytes wrote past it.
    static std::atomic<int8_t> release_exact_slot{0};  // port 1178
    const bool release_exact =
        ::rex::LatchedFlag(release_exact_slot, [] { return bool(REXCVAR_GET(kernel_release_counts_exact)); });
    if (release_exact)
      *reinterpret_cast<uint8_t *>(current_state_ptr.host_address()) = 0;
    else
      *current_state_ptr = 0;
  }

  return result;
}

uint32_t xeKeWaitForSingleObject(void* object_ptr, uint32_t wait_reason, uint32_t processor_mode,
                                 uint32_t alertable, uint64_t* timeout_ptr) {
  rex::kernel::RunGuestBlockHook();  // ssasr-nx (the thread batch F3): a held draw run published first
  auto object = XObject::GetNativeObject<XObject>(REX_KERNEL_STATE(), object_ptr);

  if (!object) {
    // The only kind-of failure code (though this should never happen)
    assert_always();
    return X_STATUS_ABANDONED_WAIT_0;
  }
  // mua-nx (2026-12-04, kevent_guest_reset): a reset the game wrote into the event's header by hand.
  if (object->type() == XObject::Type::Event) {
    static_cast<XEvent*>(object.get())->SyncGuestReset();
  }

  X_STATUS result = object->Wait(wait_reason, processor_mode, alertable, timeout_ptr);

  if (alertable && result == X_STATUS_USER_APC) {
    XThread::GetCurrentThread()->DeliverAPCs();
  }

  return result;
}

// Port 734: see threading.h.
namespace {
std::atomic<GuestWaitObserver> g_guest_wait_observer{nullptr};
}  // namespace

void SetGuestWaitObserver(GuestWaitObserver observer) {
  g_guest_wait_observer.store(observer, std::memory_order_release);
}

u32 KeWaitForSingleObject_entry(mapped_void object_ptr, u32 wait_reason, u32 processor_mode,
                                u32 alertable, mapped_u64 timeout_ptr) {
  if (const GuestWaitObserver observer = LoadPlain(g_guest_wait_observer)) [[unlikely]]
    observer(object_ptr.guest_address());  // port 734
  uint64_t timeout = timeout_ptr ? static_cast<uint64_t>(*timeout_ptr) : 0u;
  // REXKRNL_IMPORT_TRACE("KeWaitForSingleObject", "obj={:#x} reason={} mode={} alertable={}
  // timeout={}",
  // object_ptr.guest_address, (uint32_t)wait_reason,
  //(uint32_t)processor_mode, (uint32_t)alertable,
  // timeout_ptr ? (int64_t)timeout : -1);
  auto result = xeKeWaitForSingleObject(object_ptr, wait_reason, processor_mode, alertable,
                                        timeout_ptr ? &timeout : nullptr);
  // REXKRNL_IMPORT_RESULT("KeWaitForSingleObject", "{:#x}", result);
  return result;
}

// Game-code batch 4, ideas 256 and 257 (2026-12-14): the two imports a game's job system calls most, without the full
// path when there is nothing for it to do. Beautiful Katamari's threads make 30,000-200,000 handle lookups a second,
// nearly all for a poll of the job semaphore or its release; each took the handle's object and its reference, two walks
// through the wait layers' hooks and checks, a clock read and the condition's mutex: about ten atomic operations and 700
// instructions, where three atomic operations do. rex/kernel/guest_block_hook.h's gate holds every reason not to.
REXCVAR_DEFINE_BOOL(kernel_wait_fast, true, "Threading",
                    "NtWaitForSingleObjectEx on a semaphore that has a unit and NtReleaseSemaphore nobody waits for, at the "
                    "import: the same result without a lookup, a reference or the wait layers (exact; needs "
                    "thread_semaphore_fast). false: every call the full way")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(prototype_poll_keeps_draw_run, true, "Threading",
                    "Port 673 (prototype-nx, 2026-12-04; the draws and their order are the same, only when a run is "
                    "handed on moves): a zero-timeout NtWaitForSingleObjectEx that takes its object leaves the thread's "
                    "open draw run open (published only when the poll times out); false: published before every wait")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 678's census around a wait.
[[gnu::noinline, gnu::cold]] static X_STATUS CensusWait(XObject* object, uint32_t wait_mode, uint32_t alertable,
                                                        uint64_t* timeout) {
  const uint64_t t0 = wait_census::NowNs();
  const X_STATUS result = object->Wait(3, wait_mode, alertable, timeout);
  const uint64_t t1 = wait_census::NowNs();
  wait_census::Add(wait_census::g_waits, object, t1 - t0);
  wait_census::Report(t1);
  return result;
}

u32 NtWaitForSingleObjectEx_entry(u32 object_handle, u32 wait_mode, u32 alertable,
                                  mapped_u64 timeout_ptr) {
  // Port 673 (prototype-nx, 2026-12-04, run49: the job pump polls its semaphore with a zero timeout ~10,900 times a second on
  // main, and each poll published main's open draw run, cutting the runs of 6 short): a poll that takes its object
  // never blocks, so the run stays open; a poll that times out publishes it before it returns (the thread may spin on
  // it). The draws and their order are the same; only when a run is handed on moves.
  uint64_t timeout = timeout_ptr ? static_cast<uint64_t>(*timeout_ptr) : 1u;
  static std::atomic<int8_t> keep_run_slot{0};  // port 1178
  const bool poll = timeout == 0 &&
      ::rex::LatchedFlag(keep_run_slot, [] { return bool(REXCVAR_GET(prototype_poll_keeps_draw_run)); });
  if (!poll)
    rex::kernel::RunGuestBlockHook();  // ssasr-nx (the thread batch F3): a held draw run published first
  // Port 1462 (idea 6614): the hook after a failed poll once (port 673: a poll that took nothing publishes the run, whether
  // the handle names an object or not), the census in a function of its own.
  X_STATUS result = X_STATUS_INVALID_HANDLE;
  auto object = REX_KERNEL_OBJECTS()->LookupObject<XObject>(object_handle);
  if (object) [[likely]] {
    uint64_t* const wait_for = timeout_ptr ? &timeout : nullptr;
    if (!poll && wait_census::On()) [[unlikely]]
      result = CensusWait(object.get(), wait_mode, alertable, wait_for);
    else
      result = object->Wait(3, wait_mode, alertable, wait_for);
  }
  if (poll && result != X_STATUS_SUCCESS)
    rex::kernel::RunGuestBlockHook();
  if (alertable && result == X_STATUS_USER_APC) {
    XThread::GetCurrentThread()->DeliverAPCs();
  }

  return result;
}

// Game-code batch 4, ideas 256 and 257: the imports.
namespace {
// Once, at the first full wait: the keys that decide whether the gate ever opens.
[[gnu::cold, gnu::noinline]] void OpenWaitGate() {
  static std::atomic<bool> read{false};
  if (read.exchange(true)) return;
  if (wait_census::On()) rex::kernel::SetWaitGate(rex::kernel::kWaitGateCensus, true);
  if (REXCVAR_GET(kernel_wait_fast) && REXCVAR_GET(prototype_poll_keeps_draw_run) &&
      rex::system::util::ObjectTable::PeekAllowed())
    rex::kernel::SetWaitGate(rex::kernel::kWaitGateNotReady, false);
}

// (Port 1672: Entry: NtWaitForSingleObjectEx's or KeWaitForSingleObject's; Nothing: what it answers when there is no object.)
template <auto Entry, uint32_t Nothing>
[[gnu::noinline]] void FullWait(PPCContext& ctx, uint8_t* base) {
  const uint32_t gate = rex::kernel::g_wait_gate.load(std::memory_order_acquire);
  if (gate & rex::kernel::kWaitGateNotReady) [[unlikely]]
    OpenWaitGate();
  rex::ppc::HostToGuestFunction<Entry>(ctx, base);
  // This thread has now been through a wait's hooks and the core layout of that generation (a handle that names
  // nothing never got that far).
  if (ctx.r3.u32 != Nothing) {
    ctx.host_counters[PPCContext::kWaitGateSlot] = gate & rex::kernel::kWaitGateGeneration;
    uint32_t& stripe = ctx.host_counters[PPCContext::kHandleStripeSlot];
    if (stripe == 0) {
      static std::atomic<uint32_t> next{0};
      stripe = 8u | (next.fetch_add(1, std::memory_order_relaxed) & 7u);
    }
  }
}
void FullWaitForSingleObjectEx(PPCContext& ctx, uint8_t* base) {
  FullWait<NtWaitForSingleObjectEx_entry, X_STATUS_INVALID_HANDLE>(ctx, base);
}
}  // namespace

// renut-ultimate (2026-12-18, A/B 745): the object table from the kernel fast line (kernel_state's, kept once known).
[[gnu::always_inline]] inline rex::system::util::ObjectTable* FastObjectTable() {
  rex::kernel::KernelFastLine& k = *OneAddress(&rex::kernel::g_kernel_fast);
  void* t = LoadPlain(k.table);
  if (!t || (LoadPlain(k.off) & 1u)) [[unlikely]] {
    const bool keep = !t;  // (the off half asks every time and stores nothing: no store to the line at every call)
    t = REX_KERNEL_OBJECTS();
    if (keep)
      k.table.store(t, std::memory_order_relaxed);
  }
  return static_cast<rex::system::util::ObjectTable*>(t);
}

// Port 1462 (idea 6615): a unit of the semaphore if there is one, else the full wait, which this only jumps to.
// Port 1670 (host code round 2, 2026-12-27; ideas 7700 to 7704): the word straight from the handle (handle_words.h): one
// atomic change instead of three and four cache lines instead of eight; the object table's way below is for the handles that
// are not in that array, of which most games have none.
[[gnu::noinline]] static void TakeByTableOrWait(PPCContext& ctx, uint8_t* base) {
  if (FastObjectTable()->Peek(ctx.r3.u32, ctx.host_counters[PPCContext::kHandleStripeSlot],  // (A/B 745)
                              [](XObject* object) {
                                rex::thread::SemaphoreWord* word = object->fast_semaphore();
                                return word != nullptr && word->TryTake();
                              })) {
    ctx.r3.u64 = X_STATUS_SUCCESS;
    return;
  }
  FullWaitForSingleObjectEx(ctx, base);
}
// Port 1674 (host code round 2, 2026-12-27; ideas 7753 and 7754): a wait that finds nothing goes on with the word it has: an event
// that is not signalled is waited for right there, a poll of either ends here. They were a look-up in the object table with a
// reference, and five functions down to the same word again. The thread's draw run was published already if the wait may
// block (NtWaitForSingleObjectEx_raw); a poll that finds nothing publishes it before it returns.
[[gnu::noinline]] static void NotSignalled(PPCContext& ctx, uint8_t* base, rex::thread::EventWord& word) {
  X_STATUS status;
  uint64_t timeout;
  const uint32_t timeout_ptr = ctx.r6.u32;
  if (timeout_ptr) timeout = *rex::memory::GuestPtr<const rex::be<uint64_t>*>(base, timeout_ptr);
  if (!rex::kernel::WordWaitsOn() || !XObject::WaitOnWord(word, timeout_ptr ? &timeout : nullptr, &status)) [[unlikely]]
    return FullWaitForSingleObjectEx(ctx, base);
  if (timeout_ptr && timeout == 0 && status != X_STATUS_SUCCESS) rex::kernel::RunGuestBlockHookFast();
  ctx.r3.u64 = status;
}
// Port 1677 (idea 7784): a wait that has time sleeps on the semaphore's word likewise.
[[gnu::noinline]] static void NoUnit(PPCContext& ctx, uint8_t* base, rex::thread::SemaphoreWord& word) {
  const uint32_t timeout_ptr = ctx.r6.u32;
  uint64_t timeout = 1;
  if (timeout_ptr) timeout = *rex::memory::GuestPtr<const rex::be<uint64_t>*>(base, timeout_ptr);
  if (timeout != 0) {
    X_STATUS status;
    if (!rex::kernel::SemaphoreSleepsOn() || !XObject::WaitOnWord(word, timeout_ptr ? &timeout : nullptr, &status)) [[unlikely]]
      return FullWaitForSingleObjectEx(ctx, base);
    ctx.r3.u64 = status;
    return;
  }
  if (!word.Empty() || !rex::kernel::WordWaitsOn() || !XObject::EndEmptyPoll()) [[unlikely]]
    return FullWaitForSingleObjectEx(ctx, base);
  rex::kernel::RunGuestBlockHookFast();
  ctx.r3.u64 = X_STATUS_TIMEOUT;
}

// Port 1672 (idea 7721): a signalled event likewise, its word on the line the look at the handle has just read.
[[gnu::always_inline]] static inline void TakeOrWait(PPCContext& ctx, uint8_t* base) {
  const rex::system::util::HandleWords& words = *OneAddress(&rex::system::util::g_handle_words);
  const rex::system::util::HandleWords::Entry* const entry = words.Of(ctx.r3.u32);
  if (entry) [[likely]] {
    if (rex::thread::SemaphoreWord* const word = LoadPlain(entry->semaphore)) [[likely]] {
      if (word->TryTake()) [[likely]] {
        ctx.r3.u64 = X_STATUS_SUCCESS;
        return;
      }
      return NoUnit(ctx, base, *word);
    }
    if (rex::thread::EventWord* const word = LoadPlain(entry->event)) {
      if (word->TryTake()) {
        ctx.r3.u64 = X_STATUS_SUCCESS;
        return;
      }
      return NotSignalled(ctx, base, *word);
    }
  }
  if (LoadPlain(words.semaphores_elsewhere)) [[unlikely]]
    return TakeByTableOrWait(ctx, base);
  // (Idea 7703: an event, a thread or a timer no longer asks the object table for a semaphore first.)
  FullWaitForSingleObjectEx(ctx, base);
}
// With a hook to run first (draws held open): the call, and the stack it needs, out of the usual way.
[[gnu::noinline]] static void HookThenTakeOrWait(PPCContext& ctx, uint8_t* base) {
  rex::kernel::RunGuestBlockHookFast();  // (A/B 746)
  TakeOrWait(ctx, base);
}
// The off halves of A/B 1170 (kWaitGateHandleWordsOff) and 1171 (kWaitGateEventWordsOff), which keep the gate shut for the way
// above; every other reason: the full wait.
[[gnu::noinline]] static void ShutGateWait(PPCContext& ctx, uint8_t* base) {
  constexpr uint32_t kHalves = rex::kernel::kWaitGateHandleWordsOff | rex::kernel::kWaitGateEventWordsOff;
  const uint32_t gate = LoadPlain(rex::kernel::g_wait_gate);
  if ((gate & kHalves) == 0 || ctx.r5.u32 != 0 || (gate & ~kHalves) != ctx.host_counters[PPCContext::kWaitGateSlot])
    return FullWaitForSingleObjectEx(ctx, base);
  if (ctx.r6.u32 == 0 || *rex::memory::GuestPtr<const uint64_t*>(base, ctx.r6.u32) != 0)
    rex::kernel::RunGuestBlockHookFast();
  if (gate & rex::kernel::kWaitGateHandleWordsOff)
    return TakeByTableOrWait(ctx, base);
  rex::thread::SemaphoreWord* const word = rex::system::util::g_handle_words.SemaphoreOf(ctx.r3.u32);
  if (word && word->TryTake()) {
    ctx.r3.u64 = X_STATUS_SUCCESS;
    return;
  }
  FullWaitForSingleObjectEx(ctx, base);
}

// (handle r3, mode r4, alertable r5, timeout r6)
[[gnu::always_inline]] static inline void NtWaitForSingleObjectEx_raw(PPCContext& ctx, uint8_t* base) {
  // (Idea 7702: a plain look at the gate. Equal to this thread's number it orders nothing: the thread did that generation's
  // work itself; unequal, the full wait reads it again, with acquire.)
  if (LoadPlain(rex::kernel::g_wait_gate) == ctx.host_counters[PPCContext::kWaitGateSlot] && ctx.r5.u32 == 0) [[likely]] {
    // A wait that may block publishes the thread's open draw run first, a poll only when it finds nothing
    // (prototype_poll_keeps_draw_run), as the entry does. Zero is zero in either byte order.
    if ((ctx.r6.u32 == 0 || *rex::memory::GuestPtr<const uint64_t*>(base, ctx.r6.u32) != 0) &&
        rex::kernel::HasGuestBlockHookFast()) [[unlikely]] {
      HookThenTakeOrWait(ctx, base);
      return;
    }
    TakeOrWait(ctx, base);
    return;
  }
  ShutGateWait(ctx, base);
}

// Port 1462 (idea 6616): the full release, jumped to from both ways out of the fast one.
[[gnu::noinline]] static void FullReleaseSemaphore(PPCContext& ctx, uint8_t* base) {
  rex::ppc::HostToGuestFunction<NtReleaseSemaphore_entry>(ctx, base);
}
// Port 1677 (idea 7783): threads sleep on the word, or a wait on several objects has its say (the full release's).
[[gnu::noinline]] static void ReleaseToBlocked(PPCContext& ctx, uint8_t* base, rex::thread::SemaphoreWord& word) {
  int32_t previous;
  if (!XObject::ReleaseToBlocked(word, ctx.r4.u32, &previous)) return FullReleaseSemaphore(ctx, base);
  if (ctx.r5.u32 != 0) *rex::memory::GuestPtr<rex::be<uint32_t>*>(base, ctx.r5.u32) = uint32_t(previous);
  ctx.r3.u64 = X_STATUS_SUCCESS;
}

// Port 1670 (idea 7701): what the release's straight way does not answer: the object table's word (a handle that is not in
// handle_words.h, A/B 1170's off half), else the full release. That a word in the array refused is no reason to ask it again.
[[gnu::noinline]] static void ReleaseByTable(PPCContext& ctx, uint8_t* base) {
  constexpr uint32_t kReasons = rex::kernel::kWaitGateNotReady | rex::kernel::kWaitGateCensus |
                                rex::kernel::kWaitGateNotes;
  const uint32_t gate = LoadPlain(rex::kernel::g_wait_gate);
  const uint32_t units = ctx.r4.u32;
  if ((gate & kReasons) == 0 && units - 1u < rex::thread::SemaphoreWord::kMost &&
      ((gate & rex::kernel::kWaitGateHandleWordsOff) != 0 ||
       LoadPlain(rex::system::util::g_handle_words.semaphores_elsewhere))) {
    int32_t previous = 0;
    if (FastObjectTable()->Peek(ctx.r3.u32, ctx.host_counters[PPCContext::kHandleStripeSlot],  // (A/B 745)
                                   [units, &previous](XObject* object) {
                                     rex::thread::SemaphoreWord* word = object->fast_semaphore();
                                     return word != nullptr &&
                                            word->TryGive(units, &previous) == rex::thread::SemaphoreWord::Give::kDone;
                                   })) {
      if (ctx.r5.u32 != 0)
        *rex::memory::GuestPtr<rex::be<uint32_t>*>(base, ctx.r5.u32) = uint32_t(previous);
      ctx.r3.u64 = X_STATUS_SUCCESS;
      return;
    }
  }
  FullReleaseSemaphore(ctx, base);
}

// (handle r3, count r4, previous count r5)
[[gnu::always_inline]] static inline void NtReleaseSemaphore_raw(PPCContext& ctx, uint8_t* base) {
  constexpr uint32_t kReasons = rex::kernel::kWaitGateNotReady | rex::kernel::kWaitGateCensus |
                                rex::kernel::kWaitGateNotes | rex::kernel::kWaitGateHandleWordsOff;
  const uint32_t units = ctx.r4.u32;
  if ((LoadPlain(rex::kernel::g_wait_gate) & kReasons) == 0 &&
      units - 1u < rex::thread::SemaphoreWord::kMost) [[likely]] {
    if (rex::thread::SemaphoreWord* const word = rex::system::util::g_handle_words.SemaphoreOf(ctx.r3.u32)) [[likely]] {
      int32_t previous;
      if (word->TryGive(units, &previous) == rex::thread::SemaphoreWord::Give::kDone) [[likely]] {
        if (ctx.r5.u32 != 0)
          *rex::memory::GuestPtr<rex::be<uint32_t>*>(base, ctx.r5.u32) = uint32_t(previous);
        ctx.r3.u64 = X_STATUS_SUCCESS;
        return;
      }
      return ReleaseToBlocked(ctx, base, *word);
    }
  }
  ReleaseByTable(ctx, base);
}

// Port 1672 (host code round 2, 2026-12-27; ideas 7720 to 7727): the calls on an event, and those on an object in the game's own
// memory, straight at the import: the word that answers them comes from the handle (rex/system/util/handle_words.h), for a KEVENT
// or a KSEMAPHORE from the handle its header carries. NtSetEvent was a look-up in the object table with a reference taken and
// given back, a virtual call and the event's mutex (six atomic changes); KeSetEvent took the kernel's global region besides.
// Whatever is not usual (a header the kernel has not met, a closed word, an object of another kind, a note to take, A/B
// 1171's off half) is the full call's, which begins from the beginning.
namespace {
template <auto Entry>
[[gnu::noinline]] void FullCall(PPCContext& ctx, uint8_t* base) {
  rex::ppc::HostToGuestFunction<Entry>(ctx, base);
}
// Port 1914 (host code round, 2026-12-28; idea 9530): a call on an event that its word did not take: the word is closed, and the event itself is
// asked by the word's owner; or it is gone, or there is no word (null), and it is the full call. The answers as for an open word.
template <auto Entry, bool kSet, uint32_t kAnswer>
[[gnu::noinline]] void EventCallLong(PPCContext& ctx, uint8_t* base, rex::thread::EventWord* word) {
  if (!word || !XObject::ChangeClosedEvent(*word, kSet)) [[unlikely]]
    return FullCall<Entry>(ctx, base);
  ctx.r3.u64 = kAnswer;
}
// (On its own for the previous state: tools/import_reads.py finds here which registers an import reads.)
[[gnu::noinline]] void NtSetEventLong(PPCContext& ctx, uint8_t* base, rex::thread::EventWord* word) {
  if (!word || !XObject::ChangeClosedEvent(*word, true)) [[unlikely]]
    return FullCall<NtSetEvent_entry>(ctx, base);
  if (ctx.r4.u32 != 0) *rex::memory::GuestPtr<rex::be<uint32_t>*>(base, ctx.r4.u32) = 1u;
  ctx.r3.u64 = X_STATUS_SUCCESS;
}

}  // namespace

// (handle r3, previous state r4: always 1, as XEvent::Set answers)
static void NtSetEvent_raw(PPCContext& ctx, uint8_t* base) {
  rex::thread::EventWord* word = nullptr;
  if (EventCallsOpen() && SetWord(word = rex::system::util::g_handle_words.EventOf(ctx.r3.u32))) [[likely]] {
    if (ctx.r4.u32 != 0) *rex::memory::GuestPtr<rex::be<uint32_t>*>(base, ctx.r4.u32) = 1u;
    ctx.r3.u64 = X_STATUS_SUCCESS;
    return;
  }
  NtSetEventLong(ctx, base, word);
}
// (handle r3)
static void NtClearEvent_raw(PPCContext& ctx, uint8_t* base) {
  rex::thread::EventWord* word = nullptr;
  if (EventCallsOpen()) [[likely]] {
    word = rex::system::util::g_handle_words.EventOf(ctx.r3.u32);
    if (word && word->Reset()) [[likely]] {
      ctx.r3.u64 = X_STATUS_SUCCESS;
      return;
    }
  }
  EventCallLong<NtClearEvent_entry, false, X_STATUS_SUCCESS>(ctx, base, word);
}
// (event r3, increment r4, wait r5: neither is looked at)
static void KeSetEvent_raw(PPCContext& ctx, uint8_t* base) {
  rex::thread::EventWord* word = nullptr;
  if (EventCallsOpen() && SetWord(word = EventOfHeader(base, ctx.r3.u32))) [[likely]] {
    ctx.r3.u64 = 1;
    return;
  }
  EventCallLong<KeSetEvent_entry, true, 1u>(ctx, base, word);
}
// (event r3)
static void KeResetEvent_raw(PPCContext& ctx, uint8_t* base) {
  rex::thread::EventWord* word = nullptr;
  if (EventCallsOpen()) [[likely]] {
    word = EventOfHeader(base, ctx.r3.u32);
    if (word && word->Reset()) [[likely]] {
      ctx.r3.u64 = 1;
      return;
    }
  }
  EventCallLong<KeResetEvent_entry, false, 1u>(ctx, base, word);
}
// (semaphore r3, increment r4, units r5, wait r6; the count before it)
static void KeReleaseSemaphore_raw(PPCContext& ctx, uint8_t* base) {
  const uint32_t units = ctx.r5.u32;
  if (EventCallsOpen() && units - 1u < rex::thread::SemaphoreWord::kMost) [[likely]] {
    uint32_t type;
    int32_t previous;
    const auto* const entry = EntryOfHeader(base, ctx.r3.u32, &type);
    rex::thread::SemaphoreWord* const word = entry && type == 5 ? LoadPlain(entry->semaphore) : nullptr;
    if (word && (word->TryGive(units, &previous) == rex::thread::SemaphoreWord::Give::kDone ||
                 XObject::ReleaseToBlocked(*word, units, &previous))) [[likely]] {  // port 1677
      ctx.r3.u64 = uint32_t(previous);
      return;
    }
  }
  FullCall<KeReleaseSemaphore_entry>(ctx, base);
}
// Port 1674 (idea 7755): NotSignalled above, for an event in the game's own memory (timeout r7). Port 1677 (idea 7785): and NoUnit.
template <typename Word>
[[gnu::noinline]] static void KeventNotSignalled(PPCContext& ctx, uint8_t* base, Word& word) {
  X_STATUS status;
  uint64_t timeout;
  const uint32_t timeout_ptr = ctx.r7.u32;
  if (timeout_ptr) timeout = *rex::memory::GuestPtr<const rex::be<uint64_t>*>(base, timeout_ptr);
  const bool on = std::is_same_v<Word, rex::thread::EventWord> ? rex::kernel::WordWaitsOn() : rex::kernel::SemaphoreSleepsOn();
  if (!on || !XObject::WaitOnWord(word, timeout_ptr ? &timeout : nullptr, &status)) [[unlikely]]
    return FullWait<KeWaitForSingleObject_entry, X_STATUS_ABANDONED_WAIT_0>(ctx, base);
  ctx.r3.u64 = status;
}
// (object r3, reason r4, mode r5, alertable r6, timeout r7) A wait that has its object at once. A thread's open draw run is
// published before every one of these waits (the full call does it).
static void KeWaitForSingleObject_raw(PPCContext& ctx, uint8_t* base) {
  if (LoadPlain(rex::kernel::g_wait_gate) == ctx.host_counters[PPCContext::kWaitGateSlot] && ctx.r6.u32 == 0 &&
      !rex::kernel::HasGuestBlockHookFast() && !LoadPlain(g_guest_wait_observer)) [[likely]] {
    uint32_t type;
    if (const auto* const entry = EntryOfHeader(base, ctx.r3.u32, &type)) [[likely]] {
      bool taken = false;
      if (type <= 1) {
        if (rex::thread::EventWord* const word = LoadPlain(entry->event)) {
          taken = word->TryTake();
          if (!taken) return KeventNotSignalled(ctx, base, *word);  // port 1674
        }
      } else if (type == 5) {
        if (rex::thread::SemaphoreWord* const word = LoadPlain(entry->semaphore)) {
          taken = word->TryTake();
          if (!taken) return KeventNotSignalled(ctx, base, *word);  // port 1677
        }
      }
      if (taken) {
        ctx.r3.u64 = X_STATUS_SUCCESS;
        return;
      }
    }
  }
  FullWait<KeWaitForSingleObject_entry, X_STATUS_ABANDONED_WAIT_0>(ctx, base);
}

// port 59 (2026-11-10, from LostOdysseyRecomp 299ac550): no heap allocation per call: up to 64 objects
// (the 360's MAXIMUM_WAIT_OBJECTS) on the stack, more on the heap as before (newlib's malloc has one lock
// for every thread).
// Port 1462 (idea 6617): only the objects there are: the 64 references were cleared at every multiple wait and looked
// through again at its end, whatever its count (2 in most games).
class WaitObjects {
 public:
  explicit WaitObjects(uint32_t room) : at_(room > kInline ? new XObject*[room] : inline_) {}
  ~WaitObjects() {
    while (count_ != 0) at_[--count_]->Release();
    if (at_ != inline_) [[unlikely]] delete[] at_;
  }
  WaitObjects(const WaitObjects&) = delete;
  WaitObjects& operator=(const WaitObjects&) = delete;
  void Add(object_ref<XObject>&& object) { at_[count_++] = object.release(); }
  // Port 1675 (idea 7767): all of them at once. false: one of the headers has to be asked for alone (nothing was added).
  bool AddNative(const rex::be<uint32_t>* objects, uint32_t count) {
    if (!rex::kernel::WaitListsOn() || !XObject::GetNativeObjects(REX_KERNEL_STATE(), objects, count, at_)) [[unlikely]]
      return false;
    count_ = count;
    for (uint32_t n = 0; n < count; ++n) {
      if (at_[n]->type() == XObject::Type::Event) static_cast<XEvent*>(at_[n])->SyncGuestReset();
    }
    return true;
  }
  // Those the handles name; false: one names nothing.
  bool AddNamed(const rex::be<uint32_t>* names, uint32_t count) {
    uint32_t handles[kInline];
    if (count > kInline || !rex::kernel::WaitListsOn()) [[unlikely]] {
      for (uint32_t n = 0; n < count; ++n) {
        auto object = REX_KERNEL_OBJECTS()->LookupObject<XObject>(uint32_t(names[n]));
        if (!object) return false;
        Add(std::move(object));
      }
      return true;
    }
    for (uint32_t n = 0; n < count; ++n) handles[n] = names[n];
    XObject* found[kInline];
    REX_KERNEL_OBJECTS()->LookupObjects(handles, count, found);
    for (uint32_t n = 0; n < count; ++n) {
      if (found[n]) at_[count_++] = found[n];
    }
    return count_ == count;
  }

  // The wait for all of them, and the calls queued for this thread that ended it.
  X_STATUS Wait(uint32_t wait_type, uint32_t wait_reason, uint32_t processor_mode, uint32_t alertable, uint64_t* timeout) {
    const X_STATUS result =
        XObject::WaitMultiple(count_, at_, wait_type, wait_reason, processor_mode, alertable, timeout);
    if (alertable && result == X_STATUS_USER_APC) {
      XThread::GetCurrentThread()->DeliverAPCs();
    }
    return result;
  }
  const void* const* raw() const { return reinterpret_cast<const void* const*>(at_); }

 private:
  static constexpr uint32_t kInline = 64;
  XObject** at_;
  uint32_t count_ = 0;
  XObject* inline_[kInline];
};

u32 KeWaitForMultipleObjects_entry(u32 count, mapped_u32 objects_ptr, u32 wait_type,
                                   u32 wait_reason, u32 processor_mode, u32 alertable,
                                   mapped_u64 timeout_ptr, mapped_void wait_block_array_ptr) {
  rex::kernel::RunGuestBlockHook();  // ssasr-nx (the thread batch F3): a held draw run published first
  assert_true(wait_type <= 1);
  if (const GuestWaitObserver observer = LoadPlain(g_guest_wait_observer)) [[unlikely]] {
    for (uint32_t n = 0; n < count && n < 64; n++)  // port 734 (64: the 360's MAXIMUM_WAIT_OBJECTS)
      observer(uint32_t(objects_ptr[n]));
  }

  WaitObjects objects(count);
  const bool at_once = objects.AddNative(reinterpret_cast<const rex::be<uint32_t>*>(objects_ptr.host_address()), count);
  for (uint32_t n = at_once ? count : 0; n < count; n++) {
    auto object_ptr = REX_KERNEL_MEMORY()->TranslateVirtual(objects_ptr[n]);
    auto object_ref = XObject::GetNativeObject<XObject>(REX_KERNEL_STATE(), object_ptr);
    if (!object_ref) {
      return X_STATUS_INVALID_PARAMETER;
    }
    if (object_ref->type() == XObject::Type::Event) {  // mua-nx (2026-12-04): kevent_guest_reset
      static_cast<XEvent*>(object_ref.get())->SyncGuestReset();
    }

    objects.Add(std::move(object_ref));
  }

  uint64_t timeout = timeout_ptr ? static_cast<uint64_t>(*timeout_ptr) : 0u;
  return objects.Wait(wait_type, wait_reason, processor_mode, alertable, timeout_ptr ? &timeout : nullptr);
}

uint32_t xeNtWaitForMultipleObjectsEx(uint32_t count, rex::be<uint32_t>* handles,
                                      uint32_t wait_type, uint32_t wait_mode, uint32_t alertable,
                                      uint64_t* timeout_ptr) {
  rex::kernel::RunGuestBlockHook();  // ssasr-nx (the thread batch F3): a held draw run published first
  assert_true(wait_type <= 1);

  WaitObjects objects(count);
  if (!objects.AddNamed(handles, count)) return X_STATUS_INVALID_PARAMETER;  // (port 1675)
  // Port 579 (kernel_wait_all_duplicates, upstream 6514222): the console's limits.
  static std::atomic<int8_t> wait_exact_slot{0};  // port 1178
  const bool wait_exact =
      ::rex::LatchedFlag(wait_exact_slot, [] { return bool(REXCVAR_GET(kernel_wait_all_duplicates)); });
  if (wait_exact) {
    if (count > rex::kernel_exact::kMaxWaitObjects)
      return X_STATUS_INVALID_PARAMETER;
    if (wait_type == 0) {  // WaitAll
      if (rex::kernel_exact::HasDuplicatePointer(objects.raw(), count))
        return X_STATUS_INVALID_PARAMETER_MIX;
    }
  }

  return objects.Wait(wait_type, 6, wait_mode, alertable, timeout_ptr);
}

u32 NtWaitForMultipleObjectsEx_entry(u32 count, mapped_u32 handles, u32 wait_type, u32 wait_mode,
                                     u32 alertable, mapped_u64 timeout_ptr) {
  uint64_t timeout = timeout_ptr ? static_cast<uint64_t>(*timeout_ptr) : 0u;
  return xeNtWaitForMultipleObjectsEx(count, handles, wait_type, wait_mode, alertable,
                                      timeout_ptr ? &timeout : nullptr);
}

// Port 398 (tekken6-nx v1.0.1, xsaja/tekken6-nx, GPL-3.0; kernel_sigwait_alertable_r6): the arguments are
// (SignalHandle r3, WaitHandle r4, WaitMode r5, Alertable r6, Timeout r7), as NtWaitForSingleObjectEx's (handle,
// wait_mode, alertable, timeout) with the signal handle in front. r5 (WaitMode, 1 in the games' calls) was taken as
// Alertable, so every SignalObjectAndWait waited alertable (in slices, and could return USER_APC).
REXCVAR_DEFINE_BOOL(kernel_sigwait_alertable_r6, true, "Kernel",
                    "NtSignalAndWaitForSingleObjectEx takes Alertable from r6, its 4th argument (r5 is WaitMode), as "
                    "the 360 does (tekken6-nx). false: r5 taken as Alertable, as before (every SignalObjectAndWait "
                    "alertable)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
u32 NtSignalAndWaitForSingleObjectEx_entry(u32 signal_handle, u32 wait_handle, u32 r5_wait_mode,
                                           u32 r6_alertable, mapped_u64 timeout_ptr) {
  rex::kernel::RunGuestBlockHook();  // ssasr-nx (the thread batch F3): a held draw run published first
  X_STATUS result = X_STATUS_SUCCESS;
  static std::atomic<int8_t> alertable_from_r6_latch{0};  // port 459: latched without a guard  // port 398
  const bool alertable_from_r6 = ::rex::LatchedFlag(alertable_from_r6_latch, [&] { return bool(REXCVAR_GET(kernel_sigwait_alertable_r6)); });
  const u32 alertable = alertable_from_r6 ? r6_alertable : r5_wait_mode;

  auto signal_object = REX_KERNEL_OBJECTS()->LookupObject<XObject>(signal_handle);
  auto wait_object = REX_KERNEL_OBJECTS()->LookupObject<XObject>(wait_handle);
  if (signal_object && wait_object) {
    uint64_t timeout = timeout_ptr ? static_cast<uint64_t>(*timeout_ptr) : 0u;
    result = XObject::SignalAndWait(signal_object.get(), wait_object.get(), 3, 1, alertable,
                                    timeout_ptr ? &timeout : nullptr);
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }

  if (alertable && result == X_STATUS_USER_APC) {
    XThread::GetCurrentThread()->DeliverAPCs();
  }

  return result;
}

// Guest-memory IRQL helpers - read/write current_irql directly from PCR.
// Take PPCContext* explicitly so they work from any thread (including host threads
// during InitializeGuestObject, dispatch thread creation, etc.).
static unsigned char xeKfRaiseIrql(PPCContext* ctx, unsigned char new_irql) {
  auto* mem = rex::system::kernel_state()->memory();
  auto pcr = mem->TranslateVirtual<X_KPCR*>(static_cast<uint32_t>(ctx->r13.u64));
  uint8_t old_irql = pcr->current_irql;
  pcr->current_irql = new_irql;
  return old_irql;
}

static void xeKfLowerIrql(PPCContext* ctx, unsigned char new_irql) {
  auto* mem = rex::system::kernel_state()->memory();
  auto pcr = mem->TranslateVirtual<X_KPCR*>(static_cast<uint32_t>(ctx->r13.u64));
  pcr->current_irql = new_irql;
}

// Guest-memory spinlock helpers - store PCR address as owner (matching xenia).
// PPCContext* provides r13 (PCR address) without needing XThread::GetCurrentThread.
// renut-ultimate (2026-11-20, port 201): deadpool-nx's (github.com/BanhMi93P/deadpool-nx, GPL-3.0, its 8c90b5ca). A
// host thread with no guest context queuing an APC (XThread::EnqueueApc) passes the target thread's context: the IRQL
// was raised and lowered in the target's PCR (r13), while that thread may be running, and the target's PCR stood as the
// lock's owner. With a context that is not the calling thread's own, the IRQL is left alone and the owner is
// 0xFFFFFFFF (no guest PCR); the guest's own calls are as before.
static bool IsCurrentGuestContext(PPCContext* ctx) {
  return ctx && runtime::ThreadState::Get() && runtime::current_ppc_context() == ctx;
}

// Port 2031 (juiced2-nx, EN07Z, 2026-12-28; timing only): rex/thread/yield_rules.h's SpinSeesFree. Juiced 2's two XAudio
// threads meet at one lock: each gave its core up at the first miss, 5,250 kernel calls and 170 sleeps of a millisecond a
// second (the peer's emulator), in a sound budget of 5.3 ms. Its answer was switch_yield_spin, for every yield of the
// process; here only the spin locks look again.
REXCVAR_DEFINE_INT32(kernel_spinlock_spin, 256, "Kernel",
                     "A guest spin lock that is taken is looked at this many times (about a microsecond) before the thread "
                     "yields, and again after each yield. 0: a yield at the first miss, as before")
    .range(0, 100000);

namespace {
// The waiting of both acquire forms: until 'lock' is worth another try.
[[gnu::noinline]] void WaitForSpinLock(const X_KSPINLOCK* lock) {
  static std::atomic<int64_t> slot{std::numeric_limits<int64_t>::min()};
  const uint32_t turns = uint32_t(std::max(::rex::LatchedInt(slot, [] { return REXCVAR_GET(kernel_spinlock_spin); }), 0));
  const volatile uint32_t* const word = reinterpret_cast<const volatile uint32_t*>(&lock->prcb_of_owner.value);
  if (!rex::thread::SpinSeesFree([word] { return *word != 0; }, turns)) rex::thread::MaybeYield();
}
}  // namespace

uint32_t xeKeKfAcquireSpinLock(PPCContext* ctx, X_KSPINLOCK* lock, bool change_irql) {
  const bool own = IsCurrentGuestContext(ctx);
  uint32_t old_irql = (change_irql && own) ? xeKfRaiseIrql(ctx, IRQL_DISPATCH) : 0;
  uint32_t pcr_addr = own ? static_cast<uint32_t>(ctx->r13.u64) : 0xFFFFFFFFu;
  const uint32_t self = rex::byte_swap(pcr_addr);
  if (own) {
    assert_true(lock->prcb_of_owner.value != self);  // self-deadlock detection
  }
  while (!rex::thread::atomic_cas(0u, self, &lock->prcb_of_owner.value)) {
    WaitForSpinLock(lock);  // port 2031
  }
  return old_irql;
}

void xeKeKfReleaseSpinLock(PPCContext* ctx, X_KSPINLOCK* lock, uint32_t old_irql,
                           bool change_irql) {
  const bool own = IsCurrentGuestContext(ctx);  // port 201
  if (own) {
    assert_true(lock->prcb_of_owner == static_cast<uint32_t>(ctx->r13.u64));
  }
  rex::thread::atomic_store_release(0u, &lock->prcb_of_owner.value);
  if (change_irql && own && old_irql < IRQL_DISPATCH) {
    xeKfLowerIrql(ctx, static_cast<unsigned char>(old_irql));
  }
}

// Guest-memory APC helpers
void xeKeInitializeApc(XAPC* apc, uint32_t thread_ptr, uint32_t kernel_routine,
                       uint32_t rundown_routine, uint32_t normal_routine, uint32_t apc_mode,
                       uint32_t normal_context) {
  apc->thread_ptr = thread_ptr;
  apc->kernel_routine = kernel_routine;
  apc->rundown_routine = rundown_routine;
  apc->normal_routine = normal_routine;
  apc->type = 18;  // ApcObject
  if (normal_routine) {
    apc->apc_mode = apc_mode;
    apc->normal_context = normal_context;
  } else {
    apc->apc_mode = 0;
    apc->normal_context = 0;
  }
  apc->enqueued = 0;
}

uint32_t xeKeInsertQueueApc(XAPC* apc, uint32_t arg1, uint32_t arg2, uint32_t priority_increment,
                            PPCContext* ctx) {
  uint32_t thread_guest_pointer = apc->thread_ptr;
  if (!thread_guest_pointer) {
    return 0;
  }
  auto* mem = rex::system::kernel_state()->memory();
  auto target_thread = mem->TranslateVirtual<X_KTHREAD*>(thread_guest_pointer);
  auto old_irql = xeKeKfAcquireSpinLock(ctx, &target_thread->apc_lock);
  uint32_t result;
  if (!target_thread->may_queue_apcs || apc->enqueued) {
    result = 0;
  } else {
    apc->arg1 = arg1;
    apc->arg2 = arg2;

    auto& which_list = target_thread->apc_lists[apc->apc_mode];

    if (apc->normal_routine) {
      which_list.InsertTail(apc, mem);
    } else {
      // Kernel-mode APCs without normal_routine go before those with one.
      XAPC* insertion_pos = nullptr;
      for (auto&& sub_apc : which_list.IterateForward(mem)) {
        insertion_pos = &sub_apc;
        if (sub_apc.normal_routine) {
          break;
        }
      }
      if (!insertion_pos) {
        which_list.InsertHead(apc, mem);
      } else {
        util::XeInsertHeadList(insertion_pos->list_entry.blink_ptr, &apc->list_entry, mem);
      }
    }

    apc->enqueued = 1;
    result = 1;
  }
  xeKeKfReleaseSpinLock(ctx, &target_thread->apc_lock, old_irql);
  return result;
}

u32 KfAcquireSpinLock_entry(mapped_u32 lock_ptr) {
  auto lock = reinterpret_cast<X_KSPINLOCK*>(lock_ptr.host_address());
  return xeKeKfAcquireSpinLock(current_ppc_context(), lock);
}

void KfReleaseSpinLock_entry(mapped_u32 lock_ptr, u32 old_irql) {
  auto lock = reinterpret_cast<X_KSPINLOCK*>(lock_ptr.host_address());
  xeKeKfReleaseSpinLock(current_ppc_context(), lock, old_irql);
}

void KeAcquireSpinLockAtRaisedIrql_entry(mapped_u32 lock_ptr) {
  auto lock = reinterpret_cast<X_KSPINLOCK*>(lock_ptr.host_address());
  xeKeKfAcquireSpinLock(current_ppc_context(), lock, false);
}

u32 KeTryToAcquireSpinLockAtRaisedIrql_entry(mapped_u32 lock_ptr) {
  auto lock = reinterpret_cast<X_KSPINLOCK*>(lock_ptr.host_address());
  auto* ctx = current_ppc_context();
  uint32_t pcr_addr = static_cast<uint32_t>(ctx->r13.u64);
  if (!rex::thread::atomic_cas(0u, rex::byte_swap(pcr_addr), &lock->prcb_of_owner.value)) {
    return 0;
  }
  return 1;
}

void KeReleaseSpinLockFromRaisedIrql_entry(mapped_u32 lock_ptr) {
  auto lock = reinterpret_cast<X_KSPINLOCK*>(lock_ptr.host_address());
  xeKeKfReleaseSpinLock(current_ppc_context(), lock, 0, false);
}

void KeEnterCriticalRegion_entry() {
  XThread::GetCurrentThread()->EnterCriticalRegion();
}

void KeLeaveCriticalRegion_entry() {
  XThread::GetCurrentThread()->LeaveCriticalRegion();
}

u32 KeRaiseIrqlToDpcLevel_entry() {
  return xeKfRaiseIrql(current_ppc_context(), IRQL_DISPATCH);
}

void KfLowerIrql_entry(u32 old_value) {
  xeKfLowerIrql(current_ppc_context(),
                static_cast<unsigned char>(static_cast<uint32_t>(old_value)));
}

u32 KfRaiseIrql_entry(u32 new_irql) {
  return xeKfRaiseIrql(current_ppc_context(),
                       static_cast<unsigned char>(static_cast<uint32_t>(new_irql)));
}

// banjo-nx (2026-10-23, batch 6): raw bodies of the IRQL and spinlock exports (XAudio's router makes four of these calls
// for every voice and frame on the audio thread): the caller's context as it comes, not current_ppc_context (a
// thread-pointer read and a call into the thread state) and no argument shim; the PCR at the caller's r13 and the lock at
// its r3 by the base, as the shims translate them. The same reads and writes, the same results in r3.
// (the machine copies have this and KeRaiseIrqlToDpcLevel_raw inline: rex/kernel/level_imports.h, game-code idea 261)
static_assert(offsetof(X_KPCR, current_irql) == rex::kernel::levels::kPcrIrql &&
              IRQL_DISPATCH == rex::kernel::levels::kDispatchLevel);
void KfLowerIrql_raw(PPCContext& ctx, uint8_t* base) {
  auto* pcr = rex::memory::GuestPtr<X_KPCR*>(base, static_cast<uint32_t>(ctx.r13.u64));
  pcr->current_irql = static_cast<uint8_t>(ctx.r3.u32);
}

void KeRaiseIrqlToDpcLevel_raw(PPCContext& ctx, uint8_t* base) {
  auto* pcr = rex::memory::GuestPtr<X_KPCR*>(base, static_cast<uint32_t>(ctx.r13.u64));
  const uint8_t old_irql = pcr->current_irql;
  pcr->current_irql = IRQL_DISPATCH;
  ctx.r3.u64 = static_cast<uint32_t>(old_irql);
}

void KfRaiseIrql_raw(PPCContext& ctx, uint8_t* base) {
  auto* pcr = rex::memory::GuestPtr<X_KPCR*>(base, static_cast<uint32_t>(ctx.r13.u64));
  const uint8_t old_irql = pcr->current_irql;
  pcr->current_irql = static_cast<uint8_t>(ctx.r3.u32);
  ctx.r3.u64 = static_cast<uint32_t>(old_irql);
}

// Port 422 (2026-11-30; Theft4-NX's direct spin locks, its U25 commit 877c7a52): the four spin-lock raw bodies below
// are reached from the generated code only (REX_HOOK_RAW at the end of this file), with the calling thread's own
// context, where port 201's IsCurrentGuestContext is always true but costs two ThreadState::Get a call (Theft4's
// console profile of its audio mixer: the spin-lock calls ~6 % of the samples, most of it that check). With the key
// they take the PCR at the caller's r13 directly: the same IRQL reads and writes, the same owner word, the same r3,
// and the lock word through the same rex::thread::atomic_cas / atomic_store_release as xeKeKf* (their ordering and
// g_rex_atomic_legacy_barrier as before; Theft4's own acquire / release atomics are not taken). The host paths
// (xeKeKf* from XThread::EnqueueApc and the _entry shims) keep port 201's check. Off the Switch the check stays as a
// debug check of what the direct path assumes (r13 is the calling thread's PCR): a context that is not the thread's own
// and whose r13 is not the thread's either is logged once and takes port 201's path. A copy of the thread's own
// context (rex::CallFrame, e.g. the game menu's guest calls in cvar_menu.cpp: r13 copied from the thread's) passes, so
// the PC runs what the Switch runs there (port 201 gave it the owner 0xFFFFFFFF and no IRQL change). Key off: xeKeKf*,
// as before.
REXCVAR_DEFINE_BOOL(kernel_spinlock_raw_direct, true, "Kernel",
                    "The spin-lock exports' raw bodies (called from the game's code with its own context) take the PCR "
                    "from the caller's r13 without port 201's own-context check, two thread-state lookups a call; "
                    "off the Switch a check still runs: an r13 that is not the calling thread's PCR is logged once and "
                    "takes port 201's path. false: through xeKeKfAcquireSpinLock / xeKeKfReleaseSpinLock, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
// Port 422: true when the raw body may take the caller's r13 as its own PCR.
// Port 455 (2026-11-30; found by the review of the day's ports): the key latched in a plain byte (2: not read yet), not
// a function-local static: the SDK builds with thread-safe statics, so that was a load-acquire and a branch on every
// guest spin-lock call. A late latch is the same: both paths do the same on the caller's own context.
// Port 1676 (idea 7772): 1 says besides that no legacy barrier is wanted; 3: the direct way with it (AcquireByKey's).
std::atomic<uint8_t> g_spin_direct{2};
[[gnu::noinline]] bool LatchSpinDirect() {
  const bool on = REXCVAR_GET(kernel_spinlock_raw_direct);
  g_spin_direct.store(!on ? 0 : rex::thread::LegacyBarrierOn() ? 3 : 1, std::memory_order_relaxed);
  return on;
}
// (Port 1462, idea 6618: off the usual way: the key's first read, the key off, and on the PC the check.)
[[gnu::noinline]] bool RawSpinDirectSlow([[maybe_unused]] PPCContext& ctx) {
  const uint8_t latched = g_spin_direct.load(std::memory_order_relaxed);
  const bool direct = latched == 2 ? LatchSpinDirect() : latched != 0;
  if (!direct) return false;
#if !defined(__SWITCH__)
  if (!IsCurrentGuestContext(&ctx)) [[unlikely]] {
    runtime::ThreadState* const ts = runtime::ThreadState::Get();
    const PPCContext* const own = ts ? ts->context() : nullptr;
    if (!own || static_cast<uint32_t>(own->r13.u64) != static_cast<uint32_t>(ctx.r13.u64)) {
      static std::atomic<bool> logged{false};
      if (!logged.exchange(true, std::memory_order_relaxed))
        REXKRNL_WARN("kernel_spinlock_raw_direct: a spin-lock export reached with r13 {:08X}, not the calling "
                     "thread's PCR ({:08X}): port 201's path taken (logged once)",
                     static_cast<uint32_t>(ctx.r13.u64), own ? static_cast<uint32_t>(own->r13.u64) : 0u);
      return false;
    }
  }
#endif
  return true;
}

[[gnu::always_inline]] inline bool RawSpinDirect([[maybe_unused]] PPCContext& ctx) {
#if defined(__SWITCH__)
  return LoadPlain(g_spin_direct) == 1;
#else
  return RawSpinDirectSlow(ctx);
#endif
}

// xeKeKfAcquireSpinLock's lock word for its own context (pcr_addr: the caller's r13).
[[gnu::noinline]] void RawSpinWait(X_KSPINLOCK* lock, uint32_t self) {  // (it was taken a moment ago)
  do {
    WaitForSpinLock(lock);  // port 2031
  } while (!rex::thread::atomic_cas(0u, self, &lock->prcb_of_owner.value));
}
template <bool kPlain>  // (port 1676: g_spin_direct is 1)
[[gnu::always_inline]] inline void RawSpinAcquire(X_KSPINLOCK* lock, uint32_t pcr_addr) {
  const uint32_t self = rex::byte_swap(pcr_addr);
  assert_true(lock->prcb_of_owner.value != self);  // self-deadlock detection
  if (!(kPlain ? rex::thread::atomic_cas_plain(0, int32_t(self), reinterpret_cast<volatile int32_t*>(&lock->prcb_of_owner.value))
               : rex::thread::atomic_cas(0u, self, &lock->prcb_of_owner.value))) [[unlikely]]
    RawSpinWait(lock, self);
}

// xeKeKfReleaseSpinLock's lock word for its own context.
[[gnu::always_inline]] inline void RawSpinRelease(X_KSPINLOCK* lock, [[maybe_unused]] uint32_t pcr_addr) {
  assert_true(lock->prcb_of_owner == pcr_addr);
  rex::thread::atomic_store_release(0u, &lock->prcb_of_owner.value);
}

// The four bodies on the caller's own PCR (port 422).
template <bool kPlain>
[[gnu::always_inline]] inline void DirectAcquire(PPCContext& ctx, uint8_t* base, X_KSPINLOCK* lock, bool change_irql) {
  const uint32_t pcr_addr = static_cast<uint32_t>(ctx.r13.u64);
  if (!change_irql) {  // (r3 left as it was, as before)
    RawSpinAcquire<kPlain>(lock, pcr_addr);
    return;
  }
  // xeKfRaiseIrql(IRQL_DISPATCH), then the lock. (Port 1462: the old level into r3 before the lock: nothing between them
  // reads r3, and the wait for a taken lock is then the last thing done here.)
  auto* pcr = rex::memory::GuestPtr<X_KPCR*>(base, pcr_addr);
  const uint8_t old_irql = pcr->current_irql;
  pcr->current_irql = IRQL_DISPATCH;
  ctx.r3.u64 = static_cast<uint32_t>(old_irql);
  RawSpinAcquire<kPlain>(lock, pcr_addr);
}
[[gnu::always_inline]] inline void DirectRelease(PPCContext& ctx, uint8_t* base, X_KSPINLOCK* lock, bool change_irql) {
  const uint32_t pcr_addr = static_cast<uint32_t>(ctx.r13.u64);
  RawSpinRelease(lock, pcr_addr);
  if (change_irql && ctx.r4.u32 < IRQL_DISPATCH)  // the lock, then xeKfLowerIrql below IRQL_DISPATCH
    rex::memory::GuestPtr<X_KPCR*>(base, pcr_addr)->current_irql = static_cast<uint8_t>(ctx.r4.u32);
}
// The key not read yet, or off (or, on the PC, a context that is not the thread's): one function for each pair.
[[gnu::noinline, gnu::cold]] void AcquireByKey(PPCContext& ctx, uint8_t* base, X_KSPINLOCK* lock, bool change_irql) {
  if (RawSpinDirectSlow(ctx)) {
    DirectAcquire<false>(ctx, base, lock, change_irql);
    return;
  }
  const uint32_t old_irql = xeKeKfAcquireSpinLock(&ctx, lock, change_irql);
  if (change_irql) ctx.r3.u64 = old_irql;
}
[[gnu::noinline, gnu::cold]] void ReleaseByKey(PPCContext& ctx, uint8_t* base, X_KSPINLOCK* lock, bool change_irql) {
  if (RawSpinDirectSlow(ctx))
    DirectRelease(ctx, base, lock, change_irql);
  else
    xeKeKfReleaseSpinLock(&ctx, lock, change_irql ? ctx.r4.u32 : 0, change_irql);
}
[[gnu::always_inline]] inline void SpinAcquireExport(PPCContext& ctx, uint8_t* base, bool change_irql) {
  auto* lock = rex::memory::GuestPtr<X_KSPINLOCK*>(base, ctx.r3.u32);
  if (RawSpinDirect(ctx)) [[likely]]
    DirectAcquire<REX_PLATFORM_SWITCH != 0>(ctx, base, lock, change_irql);
  else
    AcquireByKey(ctx, base, lock, change_irql);
}
[[gnu::always_inline]] inline void SpinReleaseExport(PPCContext& ctx, uint8_t* base, bool change_irql) {
  auto* lock = rex::memory::GuestPtr<X_KSPINLOCK*>(base, ctx.r3.u32);
  if (RawSpinDirect(ctx)) [[likely]]
    DirectRelease(ctx, base, lock, change_irql);
  else
    ReleaseByKey(ctx, base, lock, change_irql);
}
}  // namespace

static void KfAcquireSpinLock_raw(PPCContext& ctx, uint8_t* base) { SpinAcquireExport(ctx, base, true); }
static void KfReleaseSpinLock_raw(PPCContext& ctx, uint8_t* base) { SpinReleaseExport(ctx, base, true); }
static void KeAcquireSpinLockAtRaisedIrql_raw(PPCContext& ctx, uint8_t* base) { SpinAcquireExport(ctx, base, false); }
static void KeReleaseSpinLockFromRaisedIrql_raw(PPCContext& ctx, uint8_t* base) { SpinReleaseExport(ctx, base, false); }

void NtQueueApcThread_entry(u32 thread_handle, mapped_void apc_routine,
                            mapped_void apc_routine_context, mapped_void arg1, mapped_void arg2) {
  auto mem = REX_KERNEL_MEMORY();
  auto thread = REX_KERNEL_OBJECTS()->LookupObject<XThread>(thread_handle);

  if (!thread) {
    REXKRNL_ERROR("NtQueueApcThread: Incorrect thread handle! Might cause crash");
    return;
  }

  if (!apc_routine) {
    REXKRNL_ERROR("NtQueueApcThread: Incorrect apc routine! Might cause crash");
    return;
  }

  uint32_t apc_ptr = mem->SystemHeapAlloc(XAPC::kSize);
  if (!apc_ptr) {
    return;
  }
  XAPC* apc = mem->TranslateVirtual<XAPC*>(apc_ptr);
  xeKeInitializeApc(apc, thread->guest_object(), XAPC::kDummyKernelRoutine, 0,
                    apc_routine.guest_address(), 1 /* user apc mode */,
                    apc_routine_context.guest_address());

  if (!xeKeInsertQueueApc(apc, arg1.guest_address(), arg2.guest_address(), 0,
                          current_ppc_context())) {
    mem->SystemHeapFree(apc_ptr);
    return;
  }
  // Match Edge/Canary behavior: callback is only a wakeup hint.
  // APC delivery happens via alertable wait handling.
  thread->thread()->QueueUserCallback([]() {});
}

void KeInitializeApc_entry(ppc_ptr_t<XAPC> apc, mapped_void thread_ptr, mapped_void kernel_routine,
                           mapped_void rundown_routine, mapped_void normal_routine,
                           u32 processor_mode, mapped_void normal_context) {
  xeKeInitializeApc(apc.host_address(), thread_ptr.guest_address(), kernel_routine.guest_address(),
                    rundown_routine.guest_address(), normal_routine.guest_address(), processor_mode,
                    normal_context.guest_address());
}

u32 KeInsertQueueApc_entry(ppc_ptr_t<XAPC> apc, mapped_void arg1, mapped_void arg2,
                           u32 priority_increment) {
  return xeKeInsertQueueApc(apc.host_address(), arg1.guest_address(), arg2.guest_address(),
                            priority_increment, current_ppc_context());
}

u32 KeRemoveQueueApc_entry(ppc_ptr_t<XAPC> apc) {
  uint32_t thread_guest_pointer = apc->thread_ptr;
  if (!thread_guest_pointer) {
    return 0;
  }
  auto* ctx = current_ppc_context();
  auto mem = REX_KERNEL_MEMORY();
  auto target_thread = mem->TranslateVirtual<X_KTHREAD*>(thread_guest_pointer);
  auto old_irql = xeKeKfAcquireSpinLock(ctx, &target_thread->apc_lock);

  bool result = false;
  if (apc->enqueued) {
    apc->enqueued = 0;
    util::XeRemoveEntryList(&apc->list_entry, mem);
    result = true;
  }

  xeKeKfReleaseSpinLock(ctx, &target_thread->apc_lock, old_irql);
  return result ? 1 : 0;
}

u32 KiApcNormalRoutineNop_entry(u32 unk0 /* output? */, u32 unk1 /* 0x13 */) {
  return 0;
}

void KeInitializeDpc_entry(ppc_ptr_t<XDPC> dpc, mapped_void routine, mapped_void context) {
  dpc->Initialize(routine.guest_address(), context.guest_address());
}

u32 KeInsertQueueDpc_entry(ppc_ptr_t<XDPC> dpc, u32 arg1, u32 arg2) {
  assert_always("DPC does not dispatch yet; going to hang!");

  uint32_t list_entry_ptr = dpc.guest_address() + 4;

  // Lock dispatcher.
  auto global_lock = rex::thread::global_critical_region::AcquireDirect();
  auto dpc_list = REX_KERNEL_STATE()->dpc_list();

  // If already in a queue, abort.
  if (dpc_list->IsQueued(list_entry_ptr)) {
    return 0;
  }

  // Prep DPC.
  dpc->arg1 = (uint32_t)arg1;
  dpc->arg2 = (uint32_t)arg2;

  dpc_list->Insert(list_entry_ptr);

  return 1;
}

u32 KeRemoveQueueDpc_entry(ppc_ptr_t<XDPC> dpc) {
  bool result = false;

  uint32_t list_entry_ptr = dpc.guest_address() + 4;

  auto global_lock = rex::thread::global_critical_region::AcquireDirect();
  auto dpc_list = REX_KERNEL_STATE()->dpc_list();
  if (dpc_list->IsQueued(list_entry_ptr)) {
    dpc_list->Remove(list_entry_ptr);
    result = true;
  }

  return result ? 1 : 0;
}

// https://github.com/Cxbx-Reloaded/Cxbx-Reloaded/blob/51e4dfcaacfdbd1a9692272931a436371492f72d/import/OpenXDK/include/xboxkrnl/xboxkrnl.h#L1372
struct X_ERWLOCK {
  be<int32_t> lock_count;              // 0x0
  be<uint32_t> writers_waiting_count;  // 0x4
  be<uint32_t> readers_waiting_count;  // 0x8
  be<uint32_t> readers_entry_count;    // 0xC
  X_KEVENT writer_event;               // 0x10
  X_KSEMAPHORE reader_semaphore;       // 0x20
  X_KSPINLOCK spin_lock;               // 0x34
};
static_assert_size(X_ERWLOCK, 0x38);

void ExInitializeReadWriteLock_entry(ppc_ptr_t<X_ERWLOCK> lock_ptr) {
  lock_ptr->lock_count = -1;
  lock_ptr->writers_waiting_count = 0;
  lock_ptr->readers_waiting_count = 0;
  lock_ptr->readers_entry_count = 0;
  // Create GuestPointers to struct members with correct guest addresses
  ppc_ptr_t<X_KEVENT> event_ptr(&lock_ptr->writer_event,
                                lock_ptr.guest_address() + offsetof(X_ERWLOCK, writer_event));
  ppc_ptr_t<X_KSEMAPHORE> sem_ptr(&lock_ptr->reader_semaphore,
                                  lock_ptr.guest_address() + offsetof(X_ERWLOCK, reader_semaphore));
  KeInitializeEvent_entry(event_ptr, 1, 0);
  KeInitializeSemaphore_entry(sem_ptr, 0, 0x7FFFFFFF);
  lock_ptr->spin_lock.prcb_of_owner = 0;
}

void ExAcquireReadWriteLockExclusive_entry(ppc_ptr_t<X_ERWLOCK> lock_ptr) {
  auto* ctx = current_ppc_context();
  auto old_irql = xeKeKfAcquireSpinLock(ctx, &lock_ptr->spin_lock);

  int32_t lock_count = ++lock_ptr->lock_count;
  if (!lock_count) {
    xeKeKfReleaseSpinLock(ctx, &lock_ptr->spin_lock, old_irql);
    return;
  }

  lock_ptr->writers_waiting_count++;

  xeKeKfReleaseSpinLock(ctx, &lock_ptr->spin_lock, old_irql);
  xeKeWaitForSingleObject(&lock_ptr->writer_event, 7, 0, 0, nullptr);
}

u32 ExTryToAcquireReadWriteLockExclusive_entry(ppc_ptr_t<X_ERWLOCK> lock_ptr) {
  auto* ctx = current_ppc_context();
  auto old_irql = xeKeKfAcquireSpinLock(ctx, &lock_ptr->spin_lock);

  uint32_t result;
  if (lock_ptr->lock_count < 0) {
    lock_ptr->lock_count = 0;
    result = 1;
  } else {
    result = 0;
  }

  xeKeKfReleaseSpinLock(ctx, &lock_ptr->spin_lock, old_irql);
  return result;
}

void ExAcquireReadWriteLockShared_entry(ppc_ptr_t<X_ERWLOCK> lock_ptr) {
  auto* ctx = current_ppc_context();
  auto old_irql = xeKeKfAcquireSpinLock(ctx, &lock_ptr->spin_lock);

  int32_t lock_count = ++lock_ptr->lock_count;
  if (!lock_count || (lock_ptr->readers_entry_count && !lock_ptr->writers_waiting_count)) {
    lock_ptr->readers_entry_count++;
    xeKeKfReleaseSpinLock(ctx, &lock_ptr->spin_lock, old_irql);
    return;
  }

  lock_ptr->readers_waiting_count++;

  xeKeKfReleaseSpinLock(ctx, &lock_ptr->spin_lock, old_irql);
  xeKeWaitForSingleObject(&lock_ptr->reader_semaphore, 7, 0, 0, nullptr);
}

u32 ExTryToAcquireReadWriteLockShared_entry(ppc_ptr_t<X_ERWLOCK> lock_ptr) {
  auto* ctx = current_ppc_context();
  auto old_irql = xeKeKfAcquireSpinLock(ctx, &lock_ptr->spin_lock);

  uint32_t result;
  if (lock_ptr->lock_count < 0 ||
      (lock_ptr->readers_entry_count && !lock_ptr->writers_waiting_count)) {
    lock_ptr->lock_count++;
    lock_ptr->readers_entry_count++;
    result = 1;
  } else {
    result = 0;
  }

  xeKeKfReleaseSpinLock(ctx, &lock_ptr->spin_lock, old_irql);
  return result;
}

void ExReleaseReadWriteLock_entry(ppc_ptr_t<X_ERWLOCK> lock_ptr) {
  auto* ctx = current_ppc_context();
  auto old_irql = xeKeKfAcquireSpinLock(ctx, &lock_ptr->spin_lock);

  int32_t lock_count = --lock_ptr->lock_count;

  if (lock_count < 0) {
    lock_ptr->readers_entry_count = 0;
    xeKeKfReleaseSpinLock(ctx, &lock_ptr->spin_lock, old_irql);
    return;
  }

  // Port 579 (kernel_rwlock_writer_wake, upstream v0.13.0 a22bd97): the exclusive owner (no readers in) gives the lock
  // to the waiting readers, or else to a waiting writer; the readers' count is decremented only when readers hold it.
  // Before, the owner with no reader waiting drove the count to -1 and returned without waking the writer.
  static std::atomic<int8_t> writer_wake_slot{0};  // port 1178
  const bool writer_wake =
      ::rex::LatchedFlag(writer_wake_slot, [] { return bool(REXCVAR_GET(kernel_rwlock_writer_wake)); });
  if (!lock_ptr->readers_entry_count) {
    auto readers_waiting_count = lock_ptr->readers_waiting_count;
    if (readers_waiting_count) {
      lock_ptr->readers_waiting_count = 0;
      lock_ptr->readers_entry_count = readers_waiting_count;
      xeKeKfReleaseSpinLock(ctx, &lock_ptr->spin_lock, old_irql);
      xeKeReleaseSemaphore(&lock_ptr->reader_semaphore, 1, readers_waiting_count, 0);
      return;
    }
    if (!writer_wake) {
      auto readers_entry_count = --lock_ptr->readers_entry_count;  // as before
      if (readers_entry_count) {
        xeKeKfReleaseSpinLock(ctx, &lock_ptr->spin_lock, old_irql);
        return;
      }
    }
  } else if (--lock_ptr->readers_entry_count) {  // other readers still hold it
    xeKeKfReleaseSpinLock(ctx, &lock_ptr->spin_lock, old_irql);
    return;
  }

  lock_ptr->writers_waiting_count--;
  xeKeKfReleaseSpinLock(ctx, &lock_ptr->spin_lock, old_irql);
  xeKeSetEvent(&lock_ptr->writer_event, 1, 0);
}

// NOTE: This function is very commonly inlined, and probably won't be called!
u32 InterlockedPushEntrySList_entry(ppc_ptr_t<X_SLIST_HEADER> plist_ptr,
                                    ppc_ptr_t<X_SINGLE_LIST_ENTRY> entry) {
  assert_not_null(plist_ptr);
  assert_not_null(entry);

  alignas(8) X_SLIST_HEADER old_hdr = *plist_ptr;
  alignas(8) X_SLIST_HEADER new_hdr = {};
  uint32_t old_head = 0;
  do {
    old_hdr = *plist_ptr;
    new_hdr.depth = old_hdr.depth + 1;
    new_hdr.sequence = old_hdr.sequence + 1;

    old_head = old_hdr.next.next;
    entry->next = old_hdr.next.next;
    new_hdr.next.next = entry.guest_address();
  } while (!rex::thread::atomic_cas(*(uint64_t*)(&old_hdr), *(uint64_t*)(&new_hdr),
                                    reinterpret_cast<uint64_t*>(plist_ptr.host_address())));

  return old_head;
}

u32 InterlockedPopEntrySList_entry(ppc_ptr_t<X_SLIST_HEADER> plist_ptr) {
  assert_not_null(plist_ptr);

  uint32_t popped = 0;
  alignas(8) X_SLIST_HEADER old_hdr = {0};
  alignas(8) X_SLIST_HEADER new_hdr = {0};
  do {
    old_hdr = *plist_ptr;
    auto next = REX_KERNEL_MEMORY()->TranslateVirtual<X_SINGLE_LIST_ENTRY*>(old_hdr.next.next);
    if (!old_hdr.next.next) {
      return 0;
    }
    popped = old_hdr.next.next;

    new_hdr.depth = old_hdr.depth - 1;
    new_hdr.next.next = next->next;
    new_hdr.sequence = old_hdr.sequence;
  } while (!rex::thread::atomic_cas(*(uint64_t*)(&old_hdr), *(uint64_t*)(&new_hdr),
                                    reinterpret_cast<uint64_t*>(plist_ptr.host_address())));

  return popped;
}

u32 InterlockedFlushSList_entry(ppc_ptr_t<X_SLIST_HEADER> plist_ptr) {
  assert_not_null(plist_ptr);

  alignas(8) X_SLIST_HEADER old_hdr = *plist_ptr;
  alignas(8) X_SLIST_HEADER new_hdr = {0};
  uint32_t first = 0;
  do {
    old_hdr = *plist_ptr;
    first = old_hdr.next.next;
    new_hdr.next.next = 0;
    new_hdr.depth = 0;
    new_hdr.sequence = 0;
  } while (!rex::thread::atomic_cas(*(uint64_t*)(&old_hdr), *(uint64_t*)(&new_hdr),
                                    reinterpret_cast<uint64_t*>(plist_ptr.host_address())));

  return first;
}

REX_EXPORT_STUB(__imp__KeInsertByKeyDeviceQueue);
REX_EXPORT_STUB(__imp__KeInsertDeviceQueue);
REX_EXPORT_STUB(__imp__KeInsertHeadQueue);
REX_EXPORT_STUB(__imp__KeInsertQueue);
REX_EXPORT_STUB(__imp__KeReleaseMutant);
REX_EXPORT_STUB(__imp__KeRemoveByKeyDeviceQueue);
REX_EXPORT_STUB(__imp__KeRemoveDeviceQueue);
REX_EXPORT_STUB(__imp__KeRemoveEntryDeviceQueue);
REX_EXPORT_STUB(__imp__KeRemoveQueue);
REX_EXPORT_STUB(__imp__KeSetEventBoostPriority);
REX_EXPORT_STUB(__imp__KiApcNormalRoutineNop_);

u32 KeSuspendThread_entry(mapped_void kthread_ptr) {
  auto thread = XObject::GetNativeObject<XThread>(REX_KERNEL_STATE(), kthread_ptr);
  uint32_t old_suspend_count = 0;

  if (thread) {
    old_suspend_count = thread->suspend_count();
    uint32_t discarded = 0;
    thread->Suspend(&discarded);
  }

  return old_suspend_count;
}

}  // namespace rex::kernel::xboxkrnl

REX_EXPORT(__imp__ExCreateThread, rex::kernel::xboxkrnl::ExCreateThread_entry)
REX_EXPORT(__imp__ExTerminateThread, rex::kernel::xboxkrnl::ExTerminateThread_entry)
REX_EXPORT(__imp__NtResumeThread, rex::kernel::xboxkrnl::NtResumeThread_entry)
REX_EXPORT(__imp__KeResumeThread, rex::kernel::xboxkrnl::KeResumeThread_entry)
REX_EXPORT(__imp__NtSuspendThread, rex::kernel::xboxkrnl::NtSuspendThread_entry)
REX_EXPORT(__imp__KeSuspendThread, rex::kernel::xboxkrnl::KeSuspendThread_entry)
REX_EXPORT(__imp__KeSetCurrentStackPointers, rex::kernel::xboxkrnl::KeSetCurrentStackPointers_entry)
REX_EXPORT(__imp__KeSetAffinityThread, rex::kernel::xboxkrnl::KeSetAffinityThread_entry)
REX_EXPORT(__imp__KeQueryBasePriorityThread, rex::kernel::xboxkrnl::KeQueryBasePriorityThread_entry)
REX_EXPORT(__imp__KeSetBasePriorityThread, rex::kernel::xboxkrnl::KeSetBasePriorityThread_entry)
REX_EXPORT(__imp__KeSetDisableBoostThread, rex::kernel::xboxkrnl::KeSetDisableBoostThread_entry)
REX_EXPORT(__imp__KeGetCurrentProcessType, rex::kernel::xboxkrnl::KeGetCurrentProcessType_entry)
REX_EXPORT(__imp__KeSetCurrentProcessType, rex::kernel::xboxkrnl::KeSetCurrentProcessType_entry)
REX_EXPORT(__imp__KeQueryPerformanceFrequency,
           rex::kernel::xboxkrnl::KeQueryPerformanceFrequency_entry)
REX_EXPORT(__imp__KeDelayExecutionThread, rex::kernel::xboxkrnl::KeDelayExecutionThread_entry)
REX_EXPORT(__imp__NtYieldExecution, rex::kernel::xboxkrnl::NtYieldExecution_entry)
REX_EXPORT(__imp__KeQuerySystemTime, rex::kernel::xboxkrnl::KeQuerySystemTime_entry)
REX_EXPORT(__imp__KeTlsAlloc, rex::kernel::xboxkrnl::KeTlsAlloc_entry)
REX_EXPORT(__imp__KeTlsFree, rex::kernel::xboxkrnl::KeTlsFree_entry)
// Port 1468 (host code round, 2026-12-27; idea 6656): out of line, and the current thread read in line below.
[[gnu::cold, gnu::noinline]] static void KeTlsGetValueLong(PPCContext& ctx) {
  ctx.r3.u64 = rex::kernel::xboxkrnl::KeTlsGetValue_entry(ctx.r3.u32);
}
// Port 615 (kernel_tls_get_value_fast): raw, the slot read straight from the guest memory base.
REX_HOOK_RAW(__imp__KeTlsGetValue) {
  REX_EXPORT_CENSUS("__imp__KeTlsGetValue");
  static std::atomic<int8_t> fast_slot{0};  // port 1178
  const bool fast = ::rex::LatchedFlag(fast_slot, [] { return bool(REXCVAR_GET(kernel_tls_get_value_fast)); });
  if (!fast) [[unlikely]] {
    return KeTlsGetValueLong(ctx);
  }
  const rex::system::XThread* const thread = rex::system::XThread::Current();
  ctx.r3.u64 = thread ? thread->GetTLSValueFast(ctx.r3.u32, base) : 0u;
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KeTlsGetValue("__imp__KeTlsGetValue",
                                                                         &__imp__KeTlsGetValue);
REX_EXPORT(__imp__KeTlsSetValue, rex::kernel::xboxkrnl::KeTlsSetValue_entry)
REX_EXPORT(__imp__KeInitializeEvent, rex::kernel::xboxkrnl::KeInitializeEvent_entry)
// Port 1672: raw (KeSetEvent_raw and the five beside it).
REX_HOOK_RAW(__imp__KeSetEvent) {
  REX_EXPORT_CENSUS("__imp__KeSetEvent");
  rex::kernel::xboxkrnl::KeSetEvent_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KeSetEvent("__imp__KeSetEvent", &__imp__KeSetEvent);
REX_EXPORT(__imp__KePulseEvent, rex::kernel::xboxkrnl::KePulseEvent_entry)
REX_HOOK_RAW(__imp__KeResetEvent) {
  REX_EXPORT_CENSUS("__imp__KeResetEvent");
  rex::kernel::xboxkrnl::KeResetEvent_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KeResetEvent("__imp__KeResetEvent", &__imp__KeResetEvent);
REX_EXPORT(__imp__NtCreateEvent, rex::kernel::xboxkrnl::NtCreateEvent_entry)
REX_HOOK_RAW(__imp__NtSetEvent) {
  REX_EXPORT_CENSUS("__imp__NtSetEvent");
  rex::kernel::xboxkrnl::NtSetEvent_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__NtSetEvent("__imp__NtSetEvent", &__imp__NtSetEvent);
REX_EXPORT(__imp__NtPulseEvent, rex::kernel::xboxkrnl::NtPulseEvent_entry)
REX_HOOK_RAW(__imp__NtClearEvent) {
  REX_EXPORT_CENSUS("__imp__NtClearEvent");
  rex::kernel::xboxkrnl::NtClearEvent_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__NtClearEvent("__imp__NtClearEvent", &__imp__NtClearEvent);
REX_EXPORT(__imp__KeInitializeSemaphore, rex::kernel::xboxkrnl::KeInitializeSemaphore_entry)
REX_HOOK_RAW(__imp__KeReleaseSemaphore) {
  REX_EXPORT_CENSUS("__imp__KeReleaseSemaphore");
  rex::kernel::xboxkrnl::KeReleaseSemaphore_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KeReleaseSemaphore("__imp__KeReleaseSemaphore", &__imp__KeReleaseSemaphore);
REX_EXPORT(__imp__NtCreateSemaphore, rex::kernel::xboxkrnl::NtCreateSemaphore_entry)
// Game-code batch 4, ideas 256 and 257: raw (NtReleaseSemaphore_raw, NtWaitForSingleObjectEx_raw).
REX_HOOK_RAW(__imp__NtReleaseSemaphore) {
  REX_EXPORT_CENSUS("__imp__NtReleaseSemaphore");
  rex::kernel::xboxkrnl::NtReleaseSemaphore_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__NtReleaseSemaphore("__imp__NtReleaseSemaphore", &__imp__NtReleaseSemaphore);
REX_EXPORT(__imp__NtCreateMutant, rex::kernel::xboxkrnl::NtCreateMutant_entry)
REX_EXPORT(__imp__NtReleaseMutant, rex::kernel::xboxkrnl::NtReleaseMutant_entry)
REX_EXPORT(__imp__NtCreateTimer, rex::kernel::xboxkrnl::NtCreateTimer_entry)
REX_EXPORT(__imp__NtSetTimerEx, rex::kernel::xboxkrnl::NtSetTimerEx_entry)
REX_EXPORT(__imp__NtCancelTimer, rex::kernel::xboxkrnl::NtCancelTimer_entry)
REX_EXPORT(__imp__KeInitializeTimerEx, rex::kernel::xboxkrnl::KeInitializeTimerEx_entry)
REX_HOOK_RAW(__imp__KeWaitForSingleObject) {
  REX_EXPORT_CENSUS("__imp__KeWaitForSingleObject");
  rex::kernel::xboxkrnl::KeWaitForSingleObject_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KeWaitForSingleObject("__imp__KeWaitForSingleObject", &__imp__KeWaitForSingleObject);
REX_HOOK_RAW(__imp__NtWaitForSingleObjectEx) {
  REX_EXPORT_CENSUS("__imp__NtWaitForSingleObjectEx");
  rex::kernel::xboxkrnl::NtWaitForSingleObjectEx_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__NtWaitForSingleObjectEx("__imp__NtWaitForSingleObjectEx", &__imp__NtWaitForSingleObjectEx);
REX_EXPORT(__imp__KeWaitForMultipleObjects, rex::kernel::xboxkrnl::KeWaitForMultipleObjects_entry)
REX_EXPORT(__imp__NtWaitForMultipleObjectsEx,
           rex::kernel::xboxkrnl::NtWaitForMultipleObjectsEx_entry)
REX_EXPORT(__imp__NtSignalAndWaitForSingleObjectEx,
           rex::kernel::xboxkrnl::NtSignalAndWaitForSingleObjectEx_entry)
// banjo-nx (2026-10-23, batch 6): raw (KfAcquireSpinLock_raw).
REX_HOOK_RAW(__imp__KfAcquireSpinLock) {
  rex::kernel::xboxkrnl::KfAcquireSpinLock_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KfAcquireSpinLock("__imp__KfAcquireSpinLock", &__imp__KfAcquireSpinLock);
// banjo-nx (2026-10-23, batch 6): raw (KfReleaseSpinLock_raw).
REX_HOOK_RAW(__imp__KfReleaseSpinLock) {
  rex::kernel::xboxkrnl::KfReleaseSpinLock_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KfReleaseSpinLock("__imp__KfReleaseSpinLock", &__imp__KfReleaseSpinLock);
// banjo-nx (2026-10-23, batch 6): raw (KeAcquireSpinLockAtRaisedIrql_raw).
REX_HOOK_RAW(__imp__KeAcquireSpinLockAtRaisedIrql) {
  rex::kernel::xboxkrnl::KeAcquireSpinLockAtRaisedIrql_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KeAcquireSpinLockAtRaisedIrql("__imp__KeAcquireSpinLockAtRaisedIrql", &__imp__KeAcquireSpinLockAtRaisedIrql);
REX_EXPORT(__imp__KeTryToAcquireSpinLockAtRaisedIrql,
           rex::kernel::xboxkrnl::KeTryToAcquireSpinLockAtRaisedIrql_entry)
// banjo-nx (2026-10-23, batch 6): raw (KeReleaseSpinLockFromRaisedIrql_raw).
REX_HOOK_RAW(__imp__KeReleaseSpinLockFromRaisedIrql) {
  rex::kernel::xboxkrnl::KeReleaseSpinLockFromRaisedIrql_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KeReleaseSpinLockFromRaisedIrql("__imp__KeReleaseSpinLockFromRaisedIrql", &__imp__KeReleaseSpinLockFromRaisedIrql);
REX_EXPORT(__imp__KeEnterCriticalRegion, rex::kernel::xboxkrnl::KeEnterCriticalRegion_entry)
REX_EXPORT(__imp__KeLeaveCriticalRegion, rex::kernel::xboxkrnl::KeLeaveCriticalRegion_entry)
// banjo-nx (2026-10-23, batch 6): raw (KeRaiseIrqlToDpcLevel_raw).
REX_HOOK_RAW(__imp__KeRaiseIrqlToDpcLevel) {
  rex::kernel::xboxkrnl::KeRaiseIrqlToDpcLevel_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KeRaiseIrqlToDpcLevel("__imp__KeRaiseIrqlToDpcLevel", &__imp__KeRaiseIrqlToDpcLevel);
// banjo-nx (2026-10-23, batch 6): raw (KfLowerIrql_raw).
REX_HOOK_RAW(__imp__KfLowerIrql) {
  rex::kernel::xboxkrnl::KfLowerIrql_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KfLowerIrql("__imp__KfLowerIrql", &__imp__KfLowerIrql);
REX_EXPORT(__imp__NtQueueApcThread, rex::kernel::xboxkrnl::NtQueueApcThread_entry)
REX_EXPORT(__imp__KeInitializeApc, rex::kernel::xboxkrnl::KeInitializeApc_entry)
REX_EXPORT(__imp__KeInsertQueueApc, rex::kernel::xboxkrnl::KeInsertQueueApc_entry)
REX_EXPORT(__imp__KeRemoveQueueApc, rex::kernel::xboxkrnl::KeRemoveQueueApc_entry)
REX_EXPORT(__imp__KiApcNormalRoutineNop, rex::kernel::xboxkrnl::KiApcNormalRoutineNop_entry)
REX_EXPORT(__imp__KeInitializeDpc, rex::kernel::xboxkrnl::KeInitializeDpc_entry)
REX_EXPORT(__imp__KeInsertQueueDpc, rex::kernel::xboxkrnl::KeInsertQueueDpc_entry)
REX_EXPORT(__imp__KeRemoveQueueDpc, rex::kernel::xboxkrnl::KeRemoveQueueDpc_entry)
REX_EXPORT(__imp__ExInitializeReadWriteLock, rex::kernel::xboxkrnl::ExInitializeReadWriteLock_entry)
REX_EXPORT(__imp__ExAcquireReadWriteLockExclusive,
           rex::kernel::xboxkrnl::ExAcquireReadWriteLockExclusive_entry)
REX_EXPORT(__imp__ExTryToAcquireReadWriteLockExclusive,
           rex::kernel::xboxkrnl::ExTryToAcquireReadWriteLockExclusive_entry)
REX_EXPORT(__imp__ExAcquireReadWriteLockShared,
           rex::kernel::xboxkrnl::ExAcquireReadWriteLockShared_entry)
REX_EXPORT(__imp__ExTryToAcquireReadWriteLockShared,
           rex::kernel::xboxkrnl::ExTryToAcquireReadWriteLockShared_entry)
REX_EXPORT(__imp__ExReleaseReadWriteLock, rex::kernel::xboxkrnl::ExReleaseReadWriteLock_entry)
REX_EXPORT(__imp__InterlockedPushEntrySList, rex::kernel::xboxkrnl::InterlockedPushEntrySList_entry)
REX_EXPORT(__imp__InterlockedPopEntrySList, rex::kernel::xboxkrnl::InterlockedPopEntrySList_entry)
REX_EXPORT(__imp__InterlockedFlushSList, rex::kernel::xboxkrnl::InterlockedFlushSList_entry)

REX_EXPORT_STUB(__imp__KeAlertResumeThread);
REX_EXPORT_STUB(__imp__KeAlertThread);
REX_EXPORT_STUB(__imp__KeBoostPriorityThread);
REX_EXPORT_STUB(__imp__KeCancelTimer);
REX_EXPORT_STUB(__imp__KeConnectInterrupt);
REX_EXPORT_STUB(__imp__KeContextFromKframes);
REX_EXPORT_STUB(__imp__KeContextToKframes);
REX_EXPORT_STUB(__imp__KeDisconnectInterrupt);
REX_EXPORT_STUB(__imp__KeFlushCacheRange);
REX_EXPORT_STUB(__imp__KeFlushCurrentEntireTb);
REX_EXPORT_STUB(__imp__KeFlushEntireTb);
REX_EXPORT_STUB(__imp__KeFlushMultipleTb);
REX_EXPORT_STUB(__imp__KeFlushUserModeCurrentTb);
REX_EXPORT_STUB(__imp__KeFlushUserModeTb);
REX_EXPORT_STUB(__imp__KeInitializeDeviceQueue);
REX_EXPORT_STUB(__imp__KeInitializeInterrupt);
REX_EXPORT_STUB(__imp__KeInitializeMutant);
REX_EXPORT_STUB(__imp__KeInitializeQueue);
// REX_EXPORT_STUB(__imp__KeInitializeTimerEx); -- implemented below
REX_EXPORT_STUB(__imp__KeIpiGenericCall);
REX_EXPORT_STUB(__imp__KeQueryBackgroundProcessors);
REX_EXPORT_STUB(__imp__KeQueryInterruptTime);
REX_EXPORT_STUB(__imp__KeRegisterDriverNotification);
REX_EXPORT_STUB(__imp__KeRestoreVectorUnitState);
REX_EXPORT_STUB(__imp__KeRetireDpcList);
REX_EXPORT_STUB(__imp__KeRundownQueue);
REX_EXPORT_STUB(__imp__KeSaveVectorUnitState);
REX_EXPORT_STUB(__imp__KeSetBackgroundProcessors);
REX_EXPORT_STUB(__imp__KeSetPriorityClassThread);
REX_EXPORT_STUB(__imp__KeSetPriorityThread);
REX_EXPORT_STUB(__imp__KeSetTimer);
REX_EXPORT_STUB(__imp__KeSetTimerEx);
REX_EXPORT_STUB(__imp__KeStallExecutionProcessor);
REX_EXPORT_STUB(__imp__KeSweepDcacheRange);
REX_EXPORT_STUB(__imp__KeSweepIcacheRange);
REX_EXPORT_STUB(__imp__KeTestAlertThread);
// banjo-nx (2026-10-23, batch 6): raw (KfRaiseIrql_raw).
REX_HOOK_RAW(__imp__KfRaiseIrql) {
  rex::kernel::xboxkrnl::KfRaiseIrql_raw(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KfRaiseIrql("__imp__KfRaiseIrql", &__imp__KfRaiseIrql);

// mk9-nx (2026-10-20; port 56): Mortal Kombat calls these ~40 times a second each (one game thread around its
// floating-point work). The recompiled code keeps each guest thread's floating-point state in its own host context, so
// there is nothing to save or restore: both succeed (STATUS_SUCCESS in r3; the logging stub left the caller's buffer
// pointer there) without a log line per call.
REX_HOOK_RAW(__imp__KeSaveFloatingPointState) {
  (void)base;
  ctx.r3.u64 = 0;
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KeSaveFloatingPointState("__imp__KeSaveFloatingPointState",
                                                                                    &__imp__KeSaveFloatingPointState);
REX_HOOK_RAW(__imp__KeRestoreFloatingPointState) {
  (void)base;
  ctx.r3.u64 = 0;
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__KeRestoreFloatingPointState(
    "__imp__KeRestoreFloatingPointState", &__imp__KeRestoreFloatingPointState);

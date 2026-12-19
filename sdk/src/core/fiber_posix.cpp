/**
 * @file        rex/core/fiber_posix.cpp
 * @brief       POSIX backend for rex::thread::Fiber (makecontext/swapcontext)
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#if defined(__APPLE__) && !defined(_XOPEN_SOURCE)
// Darwin hides the deprecated ucontext API unless a POSIX/XSI feature level
// is requested before <ucontext.h> is included. fiber.h includes ucontext.h,
// so the feature macro must be set in this translation unit first.
#define _XOPEN_SOURCE 700
#endif

#include <rex/platform.h>
#if REX_PLATFORM_LINUX || REX_PLATFORM_MAC

#include <rex/thread/fiber.h>

#include <cassert>

#include <rex/cvar.h>
#include <rex/logging.h>

// renut-ultimate port 893 (upstream rexglue-sdk 3dcc18b, via ncaa14-nx 2026-12-07): see Fiber::SwitchTo and Destroy.
REXCVAR_DEFINE_BOOL(fiber_guard_no_context, true, "Threading",
                    "Fiber::SwitchTo from a thread with no fiber context (after ConvertFiberToThread or a self DeleteFiber) "
                    "is refused with a log line instead of faulting in swapcontext, and Fiber::Destroy clears the "
                    "thread-local current-fiber pointer only when it points at the fiber destroyed (it may be called from "
                    "a thread that does not own the fiber). false: as before (Linux and macOS hosts)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::thread {

thread_local Fiber* Fiber::tls_current_ = nullptr;

Fiber* Fiber::ConvertCurrentThread() {
  auto* f = new Fiber();
  if (getcontext(&f->context_) == -1) {
    delete f;
    return nullptr;
  }
  f->is_thread_fiber_ = true;
  tls_current_ = f;
  return f;
}

Fiber* Fiber::Create(size_t stack_size, void (*entry)(void*), void* arg) {
  auto* f = new Fiber();
  f->entry_ = entry;
  f->arg_ = arg;
  f->stack_.resize(stack_size);

  if (getcontext(&f->context_) == -1) {
    delete f;
    return nullptr;
  }
  f->context_.uc_stack.ss_sp = f->stack_.data();
  f->context_.uc_stack.ss_size = f->stack_.size();
  f->context_.uc_link = nullptr;
  // Trampoline reads entry_/arg_ from tls_current_ — no pointer splitting needed.
  makecontext(&f->context_, &Fiber::Trampoline, 0);
  return f;
}

/*static*/ void Fiber::Trampoline() {
  // tls_current_ was updated by SwitchTo before swapcontext returned here.
  Fiber* f = tls_current_;
  f->entry_(f->arg_);
}

void Fiber::SwitchTo(Fiber* target) {
  Fiber* from = tls_current_;
  // Port 893: nowhere to save the state of a thread with no fiber context: refuse the switch.
  if (!from && target && REXCVAR_GET(fiber_guard_no_context)) {
    REXLOG_ERROR(
        "Fiber::SwitchTo with no current fiber - refusing the switch. The calling thread has no fiber context, "
        "probably after ConvertFiberToThread or a self DeleteFiber.");
    return;
  }
  tls_current_ = target;
  swapcontext(&from->context_, &target->context_);
}

void Fiber::Destroy() {
  // Thread fibers are destroyed from the owning thread itself.
  // Port 893: Destroy() may also be called from a thread that does not own the fiber, so the thread-local pointer is
  // cleared only when it points here (it cleared another thread's own view of its thread fiber).
  if (REXCVAR_GET(fiber_guard_no_context)) {
    if (tls_current_ == this) {
      tls_current_ = nullptr;
    }
  } else if (is_thread_fiber_) {
    tls_current_ = nullptr;
  } else {
    assert(this != tls_current_ && "Destroy called on the currently running fiber");
  }
  // No POSIX equivalent of ConvertFiberToThread; stack_ is freed by the vector destructor.
  delete this;
}

}  // namespace rex::thread

#endif  // REX_PLATFORM_LINUX || REX_PLATFORM_MAC

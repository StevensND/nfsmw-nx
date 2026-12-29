/**
 * @file        rex/core/threading_switch.cpp
 * @brief       Thread shim for Horizon: affinity, priority and suspension
 *
 * See threading_switch.h for why this layer exists and for the priority
 * scheme, which is what decides whether the game stutters or not.
 */

#include <rex/switch_forwarder_rule.h>  // port 805
#include <rex/platform.h>

#if REX_PLATFORM_SWITCH

#include "threading_switch.h"
#include "name_prefixes.h"  // port 1313 (tested: tools/tests/name_prefixes_test.cpp)

/*
 * switch.h is included here, privately. This file uses none of the rex::thread
 * types, so libnx polluting the global namespace (Thread, Timer, Event,
 * Handle...) does no harm. The header above does not include it, precisely so
 * that threading_posix.cpp does not suffer from it.
 */
#include <switch.h>

#include <errno.h>
#include <malloc.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>

#include <atomic>   // banjo-nx (2026-10-27): the system core
#include <cstring>  // banjo-nx (2026-10-20, from sa2-nx): RexSwitchSetThreadMaskOf
#include <mutex>
#include <string>        // blur-nx (2026-11-12): switch_thread_priorities
#include <string_view>
#include <unordered_map>
#include <vector>

#include <rex/cvar.h>  // banjo-nx (2026-10-27): banjo_system_core
#include <rex/thread/mutex_in_line.h>  // port 1464
#include <sys/stat.h>   // banjo-nx (2026-10-27): mkdir (RexSwitchEnsureForwarderNpdm)
#include <cstdio>
#include <cstdlib>
#include <string>

// asura-nx (v1.0.0), both off by default (Asura's own layout, measured on no other game):
// (a) a thread whose core mask is the system core alone is not moved by RexSwitchSetCurrentThreadMask;
// (b) the main (UI) thread leaves core 0 when other cores are granted (asura-nx: "so UI/ImGui never preempts Main
//     XThread (0x30)"); read at each RexSwitchInitSystemCore, which runs again once the toml is loaded.
REXCVAR_DEFINE_BOOL(asura_switch_keep_system_core_threads, false, "Banjo/Threads",
                    "A thread on the system core alone is not moved by the guest core layout (asura-nx). false: as "
                    "before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(asura_switch_ui_thread_off_core0, false, "Banjo/Threads",
                    "The main (UI) thread leaves core 0 when other cores are granted (asura-nx). false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-10-27, the user's request; NetherSX2_nx's 4-core mode, MIT, NaGaa95). See threading_switch.h.
REXCVAR_DEFINE_INT32(banjo_system_core, 1, "Banjo/Threads",
                     "When the process is granted all four cores (a forwarder whose NPDM allows CPU 0-3, as "
                     "NetherSX2_nx's): 0 = leave core 3 to the system, 1 = audio, the XMA decoder, the XAudio mixer "
                     "thread and shader compiles each pinned to core 3, every other thread on cores 0-2 "
                     "(NetherSX2_nx's layout), 2 = as 1 and the other threads allowed on core 3 too. No effect with "
                     "the usual three cores")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-10-27, after the first four-core console run: audio stutters with core 3 at 1-2 % idle; the system
// takes about half of it, our tenants took 41-55 %): the XMA Decoder off core 3 by default (it decodes ahead into
// buffers), and the XAudio mixer above the game threads' priority there.
REXCVAR_DEFINE_BOOL(banjo_system_core_xma, false, "Banjo/Threads",
                    "Four-core mode: the XMA Decoder thread on the system core too (it took 5-13 % of it in the city; "
                    "off: it runs with the game threads on cores 0-2)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_system_core_mixer_priority, 0x2D, "Banjo/Threads",
                     "Four-core mode: the XAudio mixer threads' priority on the system core (0x2D: below the audio "
                     "output (0x2A) and the Audio Worker (0x2B), above anything at the game threads' 0x3B; -1 keeps the "
                     "guest priority)")
    .range(-1, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-10-27, the user's request): the forwarder whose NPDM Banjo writes (RexSwitchEnsureForwarderNpdm).
REXCVAR_DEFINE_STRING(banjo_forwarder_program_id, "05D6EA1333487000", "Banjo/Threads",
                      "Program id (16 hex digits) of the forwarder that launches the game, or \"auto\" (any id outside the "
                      "01... range of the system and retail titles). Running under that id, the game "
                      "writes sdmc:/atmosphere/contents/<id>/exefs/main.npdm (an NPDM granting CPU 0-3, Atmosphere's "
                      "ExeFS file replacement) when it is missing or different; the next launch of the forwarder gets "
                      "all four cores (banjo_system_core). Under any other id (a game's, through title takeover) "
                      "nothing is written. Empty: never")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// blur-nx (2026-11-18): off, the forwarder's NPDM this program wrote is removed
// (only that file, byte for byte ours), so the forwarder's next launch has the three cores a homebrew launch gets.
REXCVAR_DEFINE_BOOL(four_core_mode, true, "Banjo/Threads",
                    "Four cores (CPU 0-3) when started from the forwarder banjo_forwarder_program_id names: its NPDM is "
                    "written at start (the forwarder's next launch gets them). Highly recommended. false: that NPDM "
                    "is removed (if it is the one written here), three cores from the forwarder's next launch")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// blur-nx (2026-11-12, CPU batch 3; codegen-ideas-3 CG-01): see RexSwitchApplyNamedPriority.
REXCVAR_DEFINE_STRING(switch_thread_priorities, "", "Threading",
                      "Host priorities for named threads, set when a thread takes its name: a comma-separated list "
                      "of NAME_PREFIX=PRIORITY (0x1C-0x3B; lower runs first; the game's threads are at 0x3B, the audio "
                      "threads at 0x2A-0x2D). Example: \"Game Master=0x3A,JQ Worker 0=0x3A\". Empty: no change")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// blur-nx (2026-11-12, CPU batch 3; codegen-ideas-3 CG-02): see RexSwitchApplyNamedPriority.
REXCVAR_DEFINE_STRING(switch_thread_cores, "", "Threading",
                      "Host core masks for named threads, set when a thread takes its name: a comma-separated list of "
                      "NAME_PREFIX=MASK or MASK@CORE (bits 0-3 = cores 0-3, within the process's cores; CORE the preferred "
                      "one, the lowest without it). 0xF@3 is for a heavy game thread on the fourth core: preferred there, but "
                      "free to move when the system or the audio has it; without @3, core 3 leaves a mask of several cores. "
                      "Example: \"JQ Worker 3=0xC,XT@82225E10=0xF@3\". Empty: no change")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// blur-nx (2026-11-13, #60 of Blur's docs/cpu-near-exact-50-1113.md; timing only): see RexSwitchApplyNamedPriority.
REXCVAR_DEFINE_STRING(switch_yield_backoff_exempt, "", "Threading",
                      "Named threads that never take switch_yield_backoff's sleep (a comma-separated list of name "
                      "prefixes, set when a thread takes its name): a frame-chain thread polling for a job keeps "
                      "yielding instead of sleeping (~1 ms on Horizon). Example: \"Game Master,JQ Worker 0\". Empty: none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1313 (PES18-NX, JohnJames29, 2026-12-27): see RexSwitchReaderGivesPriorityBack.
REXCVAR_DEFINE_STRING(switch_thread_priorities_until_read, "", "Threading",
                      "Threads that lose the priority switch_thread_priorities gave them at their first file read (NtReadFile), back "
                      "to 0x3B: a comma-separated list of name prefixes (\"@82xxxxxx\": by start address). For a table entry that "
                      "takes in more than it should: CRI ADX2 starts its mixer, which needs the priority, and its file reader at one "
                      "address, and the reader raised too held PES 2018's main thread up for 50-110 ms at each burst of reads. "
                      "Empty: none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// deadpool-nx (v1.0.2, f09e21e7; its deadpool_system_core_max_pct, 20 there): the XMA decoder on the system core
// (banjo_system_core_xma) sleeps after its passes to stay under this share of the core. 0 = off.
REXCVAR_DEFINE_INT32(system_core_duty_cap_pct, 0, "Banjo/Threads",
                     "deadpool-nx: with the XMA decoder on the system core (banjo_system_core_xma), the most of that core "
                     "it may take, in percent (1-50; it sleeps after a pass to stay under it, in 250 us quanta). 0 = no "
                     "cap (as before). A cap too low starves the decoder: sound breaks up")
    .range(0, 50)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_system_core_test, false, "Banjo/Debug",
                    "Test of banjo_system_core's layout without a four-core launch: the process's highest core (2 with "
                    "the usual three) is treated as the system core, so the moves, the hooks and the mask wrap run in "
                    "an emulator. Slower on a console (the game keeps two cores)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {

/*
 * Registry pthread_t -> Horizon Handle.
 *
 * libnx exposes no way to get the handle of another thread, and the SDK
 * changes the priority and affinity of other threads, so it has to be tracked
 * by hand.
 *
 * Not a hot path: it is touched when threads are created and destroyed, never
 * per frame. A plain mutex is more than enough.
 */
struct Register {
  std::mutex m;
  std::unordered_map<uintptr_t, RexSwitchHandle> map;
};

Register& register_value() {
  static Register r;
  return r;
}

}  // namespace

extern "C" {
/* libnx: the heap size asked for when there is no loader heap override (runtime_switch.cpp sets it). */
extern size_t __nx_heap_size;
}

extern "C" {

void RexSwitchRegisterCurrentThread(void) {
  auto& r = register_value();
  std::lock_guard<std::mutex> lock(r.m);
  r.map[reinterpret_cast<uintptr_t>(pthread_self())] = threadGetCurHandle();
}

void RexSwitchUnregisterCurrentThread(void) {
  auto& r = register_value();
  std::lock_guard<std::mutex> lock(r.m);
  r.map.erase(reinterpret_cast<uintptr_t>(pthread_self()));
}

RexSwitchHandle RexSwitchHandleFor(pthread_t thread) {
  if (pthread_equal(thread, pthread_self()))
    return threadGetCurHandle();

  auto& r = register_value();
  std::lock_guard<std::mutex> lock(r.m);
  auto it = r.map.find(reinterpret_cast<uintptr_t>(thread));
  return it == r.map.end() ? REX_SWITCH_INVALID_HANDLE : it->second;
}

/* --- affinity ---------------------------------------------------------- */

int pthread_getaffinity_np(pthread_t thread, size_t size, cpu_set_t* set) {
  if (set == nullptr || size < sizeof(cpu_set_t))
    return EINVAL;

  RexSwitchHandle h = RexSwitchHandleFor(thread);
  if (h == REX_SWITCH_INVALID_HANDLE)
    return ESRCH;

  s32 preferred = 0;
  u64 mask = 0;
  if (R_FAILED(svcGetThreadCoreMask(&preferred, &mask, h)))
    return EINVAL;

  set->bits = mask;
  return 0;
}

int pthread_setaffinity_np(pthread_t thread, size_t size, const cpu_set_t* set) {
  if (set == nullptr || size < sizeof(cpu_set_t))
    return EINVAL;

  RexSwitchHandle h = RexSwitchHandleFor(thread);
  if (h == REX_SWITCH_INVALID_HANDLE)
    return ESRCH;

  /*
   * Horizon also wants a preferred core. The lowest one in the mask is
   * taken; -1 would mean "whatever it already had", which is not what the
   * POSIX API being imitated asks for.
   */
  s32 preferred = -1;
  for (int i = 0; i < 4; i++) {
    if (set->bits & (1ull << i)) { preferred = i; break; }
  }
  if (preferred < 0)
    return EINVAL;  /* empty mask: POSIX does not allow it either */

  /*
   * Only 4 cores exist. Asking for more is not a caller error (the SDK
   * passes 64-bit masks), so it is trimmed silently.
   */
  const u32 mask = static_cast<u32>(set->bits & 0xF);

  if (R_FAILED(svcSetThreadCoreMask(h, preferred, mask)))
    return EPERM;
  return 0;
}

/*
 * --- priority ------------------------------------------------------------
 *
 * sched_param::sched_priority is passed straight through as the Horizon
 * priority, without inverting the scale. This is deliberate: callers using the
 * REX_SWITCH_PRIO_* constants expect Horizon numbers, where lower means higher
 * priority. Inverting it here to look like POSIX would only turn the priority
 * scheme upside down, which is exactly the bug that causes stutter and audio
 * dropouts.
 */

int pthread_getschedparam(pthread_t thread, int* policy, struct sched_param* param) {
  RexSwitchHandle h = RexSwitchHandleFor(thread);
  if (h == REX_SWITCH_INVALID_HANDLE)
    return ESRCH;

  s32 prio = 0;
  if (R_FAILED(svcGetThreadPriority(&prio, h)))
    return EINVAL;

  if (policy) *policy = SCHED_FIFO;
  if (param) param->sched_priority = prio;
  return 0;
}

int pthread_setschedparam(pthread_t thread, int policy, const struct sched_param* param) {
  (void)policy;
  if (param == nullptr)
    return EINVAL;

  RexSwitchHandle h = RexSwitchHandleFor(thread);
  if (h == REX_SWITCH_INVALID_HANDLE)
    return ESRCH;

  if (R_FAILED(svcSetThreadPriority(h, static_cast<u32>(param->sched_priority))))
    return EPERM;
  return 0;
}

int pthread_attr_setschedpolicy(pthread_attr_t* attr, int policy) {
  (void)attr;
  (void)policy;
  /* Horizon has a single policy. Accepting and doing nothing is correct. */
  return 0;
}

/* --- robust mutexes: they do not exist --------------------------------- */

int pthread_mutexattr_setrobust(pthread_mutexattr_t* attr, int robustness) {
  (void)attr;
  /*
   * PTHREAD_MUTEX_STALLED is accepted (the real behavior), and ROBUST is
   * accepted without providing it: the SDK uses it as a safeguard against a
   * thread dying while holding the mutex, which should not happen in the guest.
   */
  if (robustness != PTHREAD_MUTEX_STALLED && robustness != PTHREAD_MUTEX_ROBUST)
    return EINVAL;
  return 0;
}

int pthread_mutex_consistent(pthread_mutex_t* mutex) {
  (void)mutex;
  return 0;
}

int pthread_mutexattr_getrobust(const pthread_mutexattr_t* attr, int* robustness) {
  (void)attr;
  if (robustness) *robustness = PTHREAD_MUTEX_STALLED;
  return 0;
}

/*
 * --- suspension ----------------------------------------------------------
 *
 * The SDK suspends threads by sending them a signal. Horizon does not deliver
 * signals, so that cannot work however much shimming is added: the system
 * mechanism has to be used.
 *
 * A difference in semantics worth knowing: svcSetThreadActivity stops the
 * thread wherever it is, not at a safe point chosen by the thread itself. For
 * what the SDK does with this (suspending guest threads, which is what the
 * original console did) that is correct. For any use that needs the thread to
 * stop at a specific place, it is not.
 */

int RexSwitchPauseThread(pthread_t thread) {
  RexSwitchHandle h = RexSwitchHandleFor(thread);
  if (h == REX_SWITCH_INVALID_HANDLE)
    return ESRCH;
  if (pthread_equal(thread, pthread_self()))
    return EDEADLK;  /* pausing oneself cannot be undone */
  return R_SUCCEEDED(svcSetThreadActivity(h, ThreadActivity_Paused)) ? 0 : EPERM;
}

int RexSwitchResumeThread(pthread_t thread) {
  RexSwitchHandle h = RexSwitchHandleFor(thread);
  if (h == REX_SWITCH_INVALID_HANDLE)
    return ESRCH;
  return R_SUCCEEDED(svcSetThreadActivity(h, ThreadActivity_Runnable)) ? 0 : EPERM;
}

/*
 * Port 1822. libnx's locks are the kernel's: who gives back a lock that others wait for has the kernel write one of them into it as the
 * owner, and a condition's signal does so with the mutex. A stopped thread is chosen like any other, and the lock is taken for as
 * long as the thread is stopped. svcArbitrateLock is `svc 0x1A` (x1: the lock's word), svcWaitProcessWideKeyAtomic `svc 0x1C` (x0: the
 * mutex's word); a thread in a call stands behind its svc.
 */
int RexSwitchPausedInLockWait(pthread_t thread, const pthread_mutex_t* mutex) {
  const RexSwitchHandle h = RexSwitchHandleFor(thread);
  ThreadContext ctx;
  if (h == REX_SWITCH_INVALID_HANDLE || R_FAILED(svcGetThreadContext3(&ctx, h)))
    return 0;
  const u64 pc = ctx.pc.x;
  if (pc < 4096 || (pc & 3) != 0)
    return 0;
  const u32 call = *reinterpret_cast<const u32*>(pc - 4);
  constexpr u32 kSvc = 0xD4000001u;
  return call == (kSvc | 0x1Au << 5) ||
         (call == (kSvc | 0x1Cu << 5) && mutex != nullptr && ctx.cpu_gprs[0].x == reinterpret_cast<u64>(&mutex->normal));
}

/* --- priority of the current thread ------------------------------------ */

uint32_t RexSwitchCurrentThreadId(void) {
  /* The current thread's handle serves as a unique id, stable while it lives. */
  return static_cast<uint32_t>(threadGetCurHandle());
}

/*
 * threadGetSelf only returns something for threads that libnx created with threadCreate. Ours
 * come from pthread_create (rex::thread::Thread::Create -> PosixThread), so if the TLS does not carry
 * libnx's ThreadVars, this used to be a silent no-op: the priority was not applied and the log said
 * it was, because it only printed the cvar value.
 *
 * CUR_THREAD_HANDLE (0xFFFF8000) is the pseudo-handle that the Horizon kernel always understands as
 * "the calling thread", wherever it came from. The result is returned so that it can be checked in
 * the log instead of assumed.
 */
bool RexSwitchSetCurrentThreadPriorityOk(int priority) {
  Thread* yo = threadGetSelf();
  Handle h = (yo != nullptr) ? yo->handle : CUR_THREAD_HANDLE;
  if (R_SUCCEEDED(svcSetThreadPriority(h, static_cast<u32>(priority)))) {
    return true;
  }
  if (h != CUR_THREAD_HANDLE) {
    return R_SUCCEEDED(svcSetThreadPriority(CUR_THREAD_HANDLE, static_cast<u32>(priority)));
  }
  return false;
}

void RexSwitchSetCurrentThreadPriority(int priority) {
  (void)RexSwitchSetCurrentThreadPriorityOk(priority);
}

// gears-nx (2026-11-20): for a caller that must know where the thread may run before changing its priority (never
// above the game threads' 0x3B on the system core 3: docs/gears-notes.md).
unsigned RexSwitchCurrentThreadCoreMask(void) {
  s32 preferred = 0;
  u64 mask = 0;
  if (R_FAILED(svcGetThreadCoreMask(&preferred, &mask, CUR_THREAD_HANDLE))) return 0;
  return unsigned(mask & 0xF);
}

unsigned RexSwitchCurrentThreadHandle(void) {
  Thread* yo = threadGetSelf();
  return yo != nullptr ? unsigned(yo->handle) : 0u;
}

int RexSwitchCurrentThreadPriority(void) {
  s32 priority = 0;
  if (R_FAILED(svcGetThreadPriority(&priority, CUR_THREAD_HANDLE))) return -1;
  return int(priority);
}

bool RexSwitchSetThreadPriorityOf(unsigned handle, int priority) {
  return handle != 0 && R_SUCCEEDED(svcSetThreadPriority(Handle(handle), u32(priority)));
}

// A deliberate placement: __wrap_svcSetThreadCoreMask would take the system core out of a mask of more than one core
// (the console run cpu2: an XAudio thread asked for 0xF preferring 3 and kept 0x7), so this calls the real one.
Result __real_svcSetThreadCoreMask(Handle handle, s32 preferred_core, u32 affinity_mask);
bool RexSwitchSetCurrentThreadCores(int preferred, unsigned mask) {
  const u32 m = u32(mask) & RexSwitchProcessCoreMask();
  if (m == 0 || preferred < 0 || preferred > 3 || !(m & (1u << preferred))) return false;
  return R_SUCCEEDED(__real_svcSetThreadCoreMask(CUR_THREAD_HANDLE, preferred, m));
}

/*
 * Preferred core of the current thread.
 *
 * All our threads run with "preferred core -1", which on Horizon means the process default core:
 * the same one for all of them. With the ring at 94.7 % of a core and the game's main thread at
 * 88.2 %, both prefer the same place and the kernel has to keep moving them. Each migration throws
 * away the thread's L1 and part of its L2, and that does not show in the mean: it shows in the
 * variance, which is exactly what the player notices.
 *
 * The mask is not touched. The thread's existing mask is passed, so this only says "start here",
 * not "you may only run here": if the core is busy, the kernel can still move the thread. That is
 * why it cannot cause starvation, which is what makes real affinity pinning dangerous.
 *
 * Returns false if the kernel does not accept it (for example if the core is not in the process
 * mask: that is the "Too few processor cores" error seen when trying to use the fourth core).
 */
bool RexSwitchSetCurrentThreadCore(int core) {
  Thread* yo = threadGetSelf();
  Handle h = (yo != nullptr) ? yo->handle : CUR_THREAD_HANDLE;
  s32 preferred = 0;
  u64 mask = 0;
  if (R_FAILED(svcGetThreadCoreMask(&preferred, &mask, h))) {
    if (h == CUR_THREAD_HANDLE ||
        R_FAILED(svcGetThreadCoreMask(&preferred, &mask, CUR_THREAD_HANDLE))) {
      return false;
    }
    h = CUR_THREAD_HANDLE;
  }
  if (core >= 0 && (mask & (u64(1) << core)) == 0) {
    return false;  // that core is not this process's: do not force it
  }
  // Port 1222 (fh1-nx, KazekiKitten, d4dcb89b, 2026-12-26): the real call, as the comment above says ("the mask is not
  // touched"). Through the wrap, a thread that was given the system core on purpose lost it here, and with it the
  // preference when that core was the one asked for.
  return R_SUCCEEDED(__real_svcSetThreadCoreMask(h, core, u32(mask)));
}

/*
 * The real pin, with the mask reduced to a single core.
 *
 * Measured: a preferred core is not enough. Horizon accepts it and moves the thread anyway (0.24
 * migrations per loop, wherever it is set). This takes the other cores away from the thread.
 *
 * Different from RexSwitchSetCurrentThreadCore and more dangerous: if that core saturates, the
 * thread does not get to run. That is why it sits behind a cvar that is off by default and is
 * checked in the log. See docs/platform-notes.md (Threads).
 */
// Port 995 (Transformers3DOTM-NX, mzy1996, 2026-12-26): the cores a guest layout may name. Both mask setters below cut the
// mask with a fixed 0x7, so with banjo_system_core = 2 ("the other threads allowed on core 3 too") a layout that named core
// 3 lost it and that core stayed for our own threads alone. Now the application's cores as banjo_system_core has them
// (RexSwitchAppCoreMask): 0x7 with its default 1, with 0 and with the usual three cores, as before; 0xF with 2.
static u64 RexSwitchLayoutCores() {
  const u64 cores = RexSwitchAppCoreMask();
  return cores ? cores : 0x7;
}

// banjo-nx (2026-10-20, from sa2-nx): the core layout's mask setters (RexSetGuestThreadCoreLayout, xthread.cpp).
bool RexSwitchSetThreadMaskOf(void* native_handle, int preferred, unsigned long long mask) {
  pthread_t thread;
  static_assert(sizeof(thread) == sizeof(native_handle));
  std::memcpy(&thread, &native_handle, sizeof(thread));
  const RexSwitchHandle h = RexSwitchHandleFor(thread);
  const u64 m = u64(mask) & RexSwitchLayoutCores();
  if (h == REX_SWITCH_INVALID_HANDLE || m == 0 || preferred < 0 || !(m & (u64(1) << preferred))) return false;
  return R_SUCCEEDED(svcSetThreadCoreMask(h, preferred, m));
}

bool RexSwitchSetCurrentThreadMask(int preferred, unsigned long long mask) {
  Thread* yo = threadGetSelf();
  Handle h = (yo != nullptr) ? yo->handle : CUR_THREAD_HANDLE;
  s32 current_preferred = 0;
  u64 current = 0;
  if (R_FAILED(svcGetThreadCoreMask(&current_preferred, &current, h))) {
    if (h == CUR_THREAD_HANDLE ||
        R_FAILED(svcGetThreadCoreMask(&current_preferred, &current, CUR_THREAD_HANDLE))) {
      return false;
    }
    h = CUR_THREAD_HANDLE;
  }
  // asura-nx (asura_switch_keep_system_core_threads): a thread on the system core alone stays there.
  if (REXCVAR_GET(asura_switch_keep_system_core_threads)) {
    const int sys_core = RexSwitchSystemCore();
    if (sys_core >= 0 && current == (u64(1) << sys_core)) {
      return false;
    }
  }
  const u64 m = u64(mask) & RexSwitchLayoutCores();  // the process's cores that game threads may use (port 995)
  if (m == 0 || preferred < 0 || !(m & (u64(1) << preferred))) {
    return false;
  }
  return R_SUCCEEDED(svcSetThreadCoreMask(h, preferred, m));
}

/*
 * The real pin, with the mask reduced to a single core.
 *
 * Measured: a preferred core is not enough. Horizon accepts it and moves the thread anyway (0.24
 * migrations per loop, wherever it is set). This takes the other cores away from the thread.
 *
 * Different from RexSwitchSetCurrentThreadCore and more dangerous: if that core saturates, the
 * thread does not get to run. That is why it sits behind a cvar that is off by default and is
 * checked in the log. See docs/platform-notes.md (Threads).
 */
bool RexSwitchPinCurrentThreadToCore(int core) {
  if (core < 0) {
    return false;
  }
  // banjo-nx (2026-10-27): the system core is not in a thread's mask (__wrap_svcSetThreadCoreMask takes it out), so
  // the check below would refuse it; when the process has it, the pin goes there.
  if (core == RexSwitchSystemCore()) {
    return RexSwitchMoveCurrentThreadToSystemCore(-1);
  }
  Thread* yo = threadGetSelf();
  Handle h = (yo != nullptr) ? yo->handle : CUR_THREAD_HANDLE;
  s32 preferred = 0;
  u64 mask = 0;
  if (R_FAILED(svcGetThreadCoreMask(&preferred, &mask, h))) {
    if (h == CUR_THREAD_HANDLE ||
        R_FAILED(svcGetThreadCoreMask(&preferred, &mask, CUR_THREAD_HANDLE))) {
      return false;
    }
    h = CUR_THREAD_HANDLE;
  }
  const u64 that_only = u64(1) << core;
  if ((mask & that_only) == 0) {
    return false;  // that core is not this process's
  }
  return R_SUCCEEDED(svcSetThreadCoreMask(h, core, that_only));
}

bool RexSwitchUnpinCurrentThread(int core) {
  // banjo-nx (2026-10-27): the app cores (the process's without the system core: RexSwitchAppCoreMask).
  const u64 process_mask = RexSwitchAppCoreMask();
  if (process_mask == 0) {
    return false;
  }
  Thread* yo = threadGetSelf();
  const Handle h = (yo != nullptr) ? yo->handle : CUR_THREAD_HANDLE;
  // -1 is the kernel's "don't care" (what an unpinned thread shows); -2 would take the process's ideal core AND reduce
  // the mask to it.
  const s32 preferred = (core >= 0 && (process_mask & (u64(1) << core)) != 0) ? s32(core) : s32(-1);
  if (R_SUCCEEDED(svcSetThreadCoreMask(h, preferred, process_mask))) {
    return true;
  }
  return h != CUR_THREAD_HANDLE && R_SUCCEEDED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, preferred, process_mask));
}

/*
 * Which core the calling thread is running on right now. This is what allows counting migrations:
 * it is read on every loop iteration and counted each time it changes. There is no syscall to ask
 * it about another thread, so each thread has to look at itself.
 */
int RexSwitchCurrentCore(void) { return int(svcGetCurrentProcessorNumber()); }

void RexSwitchDescribeThreadFailure(size_t stack_size, char* out, size_t out_len) {
  if (out == nullptr || out_len == 0) {
    return;
  }
  // 1. libnx allocates stack + TLS + reent as one block with memalign(0x1000, ...); 64 KB covers TLS and reent.
  const size_t block = ((stack_size + 0xFFF) & ~size_t(0xFFF)) + 0x10000;
  void* probe = memalign(0x1000, block);
  const bool heap_ok = probe != nullptr;
  free(probe);
  const struct mallinfo mi = mallinfo();
  // With a loader (hbloader) the heap is the loader's, whatever __nx_heap_size says.
  const size_t heap_total = envHasHeapOverride() ? size_t(envGetHeapOverrideSize()) : __nx_heap_size;
  // 2. Room for the stack's mirror in the stack region (then svcMapMemory).
  virtmemLock();
  void* const mirror = virtmemFindStack(block, 0x4000);
  virtmemUnlock();
  // 3. A kernel thread slot (svcCreateThread).
  s64 threads_now = -1;
  s64 threads_cap = -1;
  u64 limit = 0;
  if (R_SUCCEEDED(svcGetInfo(&limit, InfoType_ResourceLimit, CUR_PROCESS_HANDLE, 0)) && limit != 0) {
    svcGetResourceLimitCurrentValue(&threads_now, Handle(limit), LimitableResource_Threads);
    svcGetResourceLimitLimitValue(&threads_cap, Handle(limit), LimitableResource_Threads);
    svcCloseHandle(Handle(limit));
  }
  snprintf(out, out_len,
           "heap %s a %zu KB block (heap %zu MB, arena %zu MB, in use %zu MB, free %zu MB in %zu chunks); "
           "stack region %s; kernel threads %lld of %lld",
           heap_ok ? "has" : "has NO", block >> 10, heap_total >> 20, size_t(mi.arena) >> 20,
           size_t(mi.uordblks) >> 20, size_t(mi.fordblks) >> 20, size_t(mi.ordblks),
           mirror != nullptr ? "has room" : "is FULL", (long long)threads_now, (long long)threads_cap);
}

/*
 * --- the system core (banjo-nx, 2026-10-27; NetherSX2_nx's 4-core mode, MIT, NaGaa95) ------------------------
 *
 * NetherSX2_nx (source/pthr.c, core_init_once): with four cores granted the top one is kept for background
 * threads, each pinned there alone (pthr_pin_bg_core: svcSetThreadCoreMask(CUR_THREAD_HANDLE, bg, 1 << bg)),
 * and the heavy threads keep the first three; with three or fewer, nothing changes. Its forwarder widens the main
 * thread to the whole grant before the NRO starts (launcher/fwd/main.c, restoreMainThreadAffinity), and libnx's
 * pthread_create gives every new thread the whole grant too (newlib.o, __syscall_thread_create:
 * svcSetThreadCoreMask(handle, -1, InfoType_CoreMask)). The game's threads would then land on core 3 at random,
 * sharing it with the system's threads and with ours; __wrap_svcSetThreadCoreMask (--wrap, like threadCreate's)
 * takes core 3 out of every mask of more than one core, unless banjo_system_core is 2.
 */
namespace {
std::atomic<int> g_sys_state{0};  // 0: not read yet, 1: read
std::atomic<unsigned> g_process_mask{0x7};
std::atomic<int> g_system_core{-1};     // 3 when granted and banjo_system_core >= 1
std::atomic<int> g_system_mode{0};
std::atomic<unsigned> g_strip_mask{0};  // bits taken out of multi-core masks
std::mutex g_sys_mutex;

void ReadSystemCore(bool with_cvar) {
  u64 mask = 0;
  if (R_FAILED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) || mask == 0) {
    mask = 0x7;  // NetherSX2_nx's fallback: an application's usual three cores
  }
  mask &= 0xF;
  // The top core, when four are granted (NetherSX2_nx: core_count >= 4 -> bg_core = the last of the list); with
  // banjo_system_core_test, the highest of any two or more.
  const bool test = with_cvar && REXCVAR_GET(banjo_system_core_test) && __builtin_popcountll(mask) >= 2;
  const int top = (__builtin_popcountll(mask) >= 4 || test) ? 63 - __builtin_clzll(mask) : -1;
  // Before the cvars are parsed (a thread made before main): the default layout.
  const int mode = top < 0 ? 0 : (with_cvar ? int(REXCVAR_GET(banjo_system_core)) : 1);
  g_process_mask.store(unsigned(mask), std::memory_order_relaxed);
  g_system_mode.store(mode, std::memory_order_relaxed);
  g_system_core.store(mode >= 1 ? top : -1, std::memory_order_relaxed);
  g_strip_mask.store((top >= 0 && mode <= 1) ? (1u << top) : 0u, std::memory_order_relaxed);
  g_sys_state.store(1, std::memory_order_release);
}

inline void EnsureSystemCore() {
  if (g_sys_state.load(std::memory_order_acquire) == 0) {
    std::lock_guard<std::mutex> lock(g_sys_mutex);
    if (g_sys_state.load(std::memory_order_relaxed) == 0) ReadSystemCore(false);
  }
}

#include "forwarder_npdm.inc"  // kForwarderNpdm (tools/forwarder)
char g_npdm_status[256] = "not checked";

// RexSwitchSampleCoreIdle's last sample of each core (the report takes the difference between two of its reads).
struct IdleSample {
  std::atomic<u64> idle{0}, at{0};
};
IdleSample g_idle[4];
// nfsmw-nx: masks __wrap_svcSetThreadCoreMask trimmed (RexSwitchCoreMasksTrimmed).
std::atomic<uint32_t> g_masks_trimmed{0};
}  // namespace

Result __real_svcSetThreadCoreMask(Handle handle, s32 preferred_core, u32 affinity_mask);
Result __wrap_svcSetThreadCoreMask(Handle handle, s32 preferred_core, u32 affinity_mask) {
  EnsureSystemCore();
  const u32 strip = g_strip_mask.load(std::memory_order_relaxed);
  // A mask of more than one core loses the system core (an app core stays); a request for the system core alone
  // (our background threads) goes through.
  if (strip != 0 && (affinity_mask & strip) != 0 && (affinity_mask & ~strip) != 0) {
    affinity_mask &= ~strip;
    if (preferred_core >= 0 && (strip & (1u << preferred_core)) != 0) preferred_core = -1;
    g_masks_trimmed.fetch_add(1, std::memory_order_relaxed);  // nfsmw-nx: RexSwitchCoreMasksTrimmed
  }
  return __real_svcSetThreadCoreMask(handle, preferred_core, affinity_mask);
}

// nfsmw-nx (its SDK of 08/10, rebase 2026-12-02): NFSMW's core 3 (app/src/nfsmw/nfsmw_nucleo3.cpp puts one thread
// there, alone, when the process has the core). The masks the wrap above trimmed so far, and the one legitimate
// request for core 3 alone: straight to the kernel (a single-core mask goes through the wrap unchanged anyway).
extern "C" uint32_t RexSwitchCoreMasksTrimmed(void) { return g_masks_trimmed.load(std::memory_order_relaxed); }

extern "C" uint32_t RexSwitchPinCurrentThreadToCore3(int32_t* preferred_before, uint64_t* mask_before,
                                                     int32_t* preferred_after, uint64_t* mask_after) {
  s32 pref = -1;
  u64 mask = 0;
  svcGetThreadCoreMask(&pref, &mask, CUR_THREAD_HANDLE);
  if (preferred_before) *preferred_before = pref;
  if (mask_before) *mask_before = mask;
  if (preferred_after) *preferred_after = pref;
  if (mask_after) *mask_after = mask;
  if ((RexSwitchProcessCoreMask() & 0x8u) == 0) {
    return 0xFFFFFFFFu;  // the process has no core 3: nothing is touched
  }
  const Result rc = __real_svcSetThreadCoreMask(CUR_THREAD_HANDLE, 3, 0x8u);
  if (R_SUCCEEDED(svcGetThreadCoreMask(&pref, &mask, CUR_THREAD_HANDLE))) {
    if (preferred_after) *preferred_after = pref;
    if (mask_after) *mask_after = mask;
  }
  return uint32_t(rc);
}

// nfsmw-nx (its SDK of 08/10, rebase 2026-12-03): a thread made by threadCreate with cpuid -2 ("the process's default
// core") never goes through svcSetThreadCoreMask, so the wrap above never sees it: the kernel gives it that one core
// alone. With a default core of 3 (an NPDM other than tools/forwarder's, whose default_cpu_id is 0) such a thread, and
// the main thread too, would run on core 3 alone, with the system's threads. This takes the thread to the game's cores
// (RexSwitchAppCoreMask: 0-2 with banjo_system_core 0/1; 0-3 with 2). Only a mask of exactly core 3 alone is touched:
// a thread asking for core 3 on purpose (cpuid 3 in threadCreate, RexSwitchPinCurrentThreadToCore3, the system core's
// background threads, which pin themselves after they start) is never passed here or does so later. Used by
// __wrap_threadCreate and the profiler thread (switch_perf.cpp) and by the constructor below for the main thread.
extern "C" void RexSwitchKeepThreadOffCore3(uint32_t handle) {
  EnsureSystemCore();
  const unsigned process = g_process_mask.load(std::memory_order_relaxed);
  if ((process & 0x8u) == 0) {
    return;  // the process has no core 3
  }
  s32 pref = -1;
  u64 mask = 0;
  if (R_FAILED(svcGetThreadCoreMask(&pref, &mask, Handle(handle))) || mask != 0x8u) {
    return;
  }
  const u32 target = u32(process & ~g_strip_mask.load(std::memory_order_relaxed) & 0xFu);
  if (target != 0 && target != 0x8u && R_SUCCEEDED(__real_svcSetThreadCoreMask(Handle(handle), -1, target))) {
    g_masks_trimmed.fetch_add(1, std::memory_order_relaxed);
  }
}

// nfsmw-nx (its SDK of 08/10, rebase 2026-12-03): the main thread already exists when none of the above runs; it is
// corrected before main (RexSwitchInitSystemCore only trims a main thread mask of several cores).
__attribute__((constructor)) static void RexSwitchKeepMainThreadOffCore3(void) {
  RexSwitchKeepThreadOffCore3(uint32_t(CUR_THREAD_HANDLE));
}

int RexSwitchInitSystemCore(void) {
  {
    std::lock_guard<std::mutex> lock(g_sys_mutex);
    ReadSystemCore(true);
  }
  // The main thread: NetherSX2_nx's forwarder hands it over with the whole grant (restoreMainThreadAffinity).
  const u32 strip = g_strip_mask.load(std::memory_order_relaxed);
  if (REXCVAR_GET(asura_switch_ui_thread_off_core0)) {
    // asura-nx: keep main (UI) (priority 0x2C) off Core 0 when other app cores exist so UI/ImGui never preempts Main
    // XThread (0x30).
    s32 preferred = 0;
    u64 mask = 0;
    if (R_SUCCEEDED(svcGetThreadCoreMask(&preferred, &mask, CUR_THREAD_HANDLE)) && mask != 0) {
      u64 ui_mask = (mask & ~u64(strip)) ? (mask & ~u64(strip)) : mask;
      if ((ui_mask & 1ull) != 0 && (ui_mask & ~1ull) != 0) {
        ui_mask &= ~1ull;
      }
      const s32 ui_pref = (ui_mask & 4ull) ? 2 : __builtin_ctzll(ui_mask);
      if (ui_mask != mask || preferred == 0 || (strip != 0 && preferred >= 0 && ((strip >> preferred) & 1u))) {
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, ui_pref, u32(ui_mask));  // (leaves Core 0 dedicated to Main XThread)
      }
    }
  } else if (strip != 0) {
    s32 preferred = 0;
    u64 mask = 0;
    if (R_SUCCEEDED(svcGetThreadCoreMask(&preferred, &mask, CUR_THREAD_HANDLE)) && (mask & strip) != 0 &&
        (mask & ~u64(strip)) != 0) {
      svcSetThreadCoreMask(CUR_THREAD_HANDLE, -1, u32(mask));  // (the wrap takes the system core out)
    }
  }
  return g_system_core.load(std::memory_order_relaxed);
}

unsigned RexSwitchProcessCoreMask(void) {
  EnsureSystemCore();
  return g_process_mask.load(std::memory_order_relaxed);
}

int RexSwitchSystemCore(void) {
  EnsureSystemCore();
  return g_system_core.load(std::memory_order_relaxed);
}

int RexSwitchSystemCoreMode(void) {
  EnsureSystemCore();
  return g_system_mode.load(std::memory_order_relaxed);
}

unsigned RexSwitchAppCoreMask(void) {
  EnsureSystemCore();
  return g_process_mask.load(std::memory_order_relaxed) & ~g_strip_mask.load(std::memory_order_relaxed);
}

bool RexSwitchSetCurrentThreadCoresWithSystem(int preferred, unsigned mask) {
  EnsureSystemCore();
  mask &= g_process_mask.load(std::memory_order_relaxed);
  if (mask == 0) return false;
  if (preferred < 0 || (mask & (1u << preferred)) == 0) preferred = -1;
  return R_SUCCEEDED(__real_svcSetThreadCoreMask(CUR_THREAD_HANDLE, preferred, mask));
}

// Port 758 (NFSMW-Renut): see threading_switch.h.
namespace {
std::atomic<unsigned> g_system_core_thread{0};
}
void RexSwitchNoteSystemCoreThread(unsigned handle) { g_system_core_thread.store(handle, std::memory_order_release); }
void RexSwitchForgetSystemCoreThread(unsigned handle) {
  g_system_core_thread.compare_exchange_strong(handle, 0u, std::memory_order_acq_rel);
}
unsigned RexSwitchSystemCoreThread(void) { return g_system_core_thread.load(std::memory_order_acquire); }
bool RexSwitchShareSystemCoreOf(unsigned handle, unsigned mask) {
  const int core = RexSwitchSystemCore();
  mask &= RexSwitchProcessCoreMask();
  if (!handle || core < 0 || ((mask >> core) & 1u) == 0) return false;
  // Katamari's draw thread, its mask 0xF and core 3 preferred, stayed on the others (core 3 idle 61 % as before): first that
  // core alone, then the rest with it. Should the second call fail it would be left pinned there: its old mask then.
  s32 preferred = -1;
  u64 before = 0;
  if (R_FAILED(svcGetThreadCoreMask(&preferred, &before, handle))) return false;
  if (R_FAILED(__real_svcSetThreadCoreMask(handle, core, 1u << core))) return false;
  if (R_FAILED(__real_svcSetThreadCoreMask(handle, core, mask))) {
    (void)__real_svcSetThreadCoreMask(handle, preferred, u32(before));
    return false;
  }
  RexSwitchNoteSystemCoreThread(handle);
  return true;
}
bool RexSwitchShareSystemCore(void) {
  return RexSwitchShareSystemCoreOf(RexSwitchCurrentThreadHandle(), RexSwitchProcessCoreMask());
}

bool RexSwitchMoveCurrentThreadToSystemCore(int priority) {
  const int core = RexSwitchSystemCore();
  if (core < 0) return false;
  if (R_FAILED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core))) return false;
  if (priority >= 0) (void)RexSwitchSetCurrentThreadPriorityOk(priority);
  return true;
}

int RexSwitchSystemCoreDutyCapPct(void) {
  static const int pct = int(REXCVAR_GET(system_core_duty_cap_pct));
  return pct;
}

void RexSwitchThrottleSystemCoreSlice(uint64_t active_ticks) {
  int max_pct = RexSwitchSystemCoreDutyCapPct();
  if (max_pct <= 0) return;
  if (max_pct > 50) max_pct = 50;
  const int sys_core = RexSwitchSystemCore();
  if (sys_core < 0 || int(svcGetCurrentProcessorNumber()) != sys_core) return;
  thread_local u64 tl_active_ticks = 0;
  tl_active_ticks += active_ticks;
  const u64 kQuantumTicks = armNsToTicks(250000ull);
  if (tl_active_ticks >= kQuantumTicks) {
    const u64 sleep_ticks = (tl_active_ticks * u64(100 - max_pct)) / u64(max_pct);
    const u64 sleep_ns = armTicksToNs(sleep_ticks);
    tl_active_ticks = 0;
    if (sleep_ns > 0) svcSleepThread(s64(sleep_ns));
  }
}

// Only the calling thread's own core can be asked (no handle; sub-type: that core).
static void SampleThisCoreIdle(u64 now) {
  const int core = int(svcGetCurrentProcessorNumber());
  if (core < 0 || core >= 4) return;
  IdleSample& s = g_idle[core];
  u64 idle = 0;
  if (R_FAILED(svcGetInfo(&idle, InfoType_IdleTickCount, INVALID_HANDLE, u64(core)))) return;
  s.idle.store(idle, std::memory_order_relaxed);
  s.at.store(now, std::memory_order_release);
}

void RexSwitchSampleCoreIdle(void) {
  // banjo-nx (2026-10-27, ARM pass): the 100 ms test first, on the system counter (no system call); the core is asked
  // only when a sample is due (the caller loops every 5 ms).
  static std::atomic<u64> last_try{0};
  const u64 now = armGetSystemTick();
  if (now - last_try.load(std::memory_order_relaxed) < armNsToTicks(100000000ull)) return;  // 100 ms
  last_try.store(now, std::memory_order_relaxed);
  SampleThisCoreIdle(now);
}

void RexSwitchSampleEveryCoreIdle(void) {
  s32 preferred = -1;
  u64 mask = 0;
  const u32 cores = RexSwitchProcessCoreMask();
  const u32 from = svcGetCurrentProcessorNumber();
  if (cores == 0 || from > 3 || R_FAILED(svcGetThreadCoreMask(&preferred, &mask, CUR_THREAD_HANDLE)) || mask == 0) return;
  for (u32 i = 1; i <= 4; ++i) {  // (its own core last: it is back where it was)
    const u32 core = (from + i) & 3;
    if ((cores & (1u << core)) == 0) continue;
    if (R_SUCCEEDED(__real_svcSetThreadCoreMask(CUR_THREAD_HANDLE, s32(core), 1u << core))) SampleThisCoreIdle(armGetSystemTick());
  }
  (void)__real_svcSetThreadCoreMask(CUR_THREAD_HANDLE, preferred, u32(mask));
}

// renut-nx (2026-11-01, the public build; blur-nx took it from banjo-nx on 2026-11-11, the user's request to work the
// forwarder's id out from the NRO): whether 'program' is the id Sphaira's "Install Forwarder" gives a forwarder of this
// NRO (sphaira source/owo.cpp, forwarder_path_hash and the tid functions): the first 8 bytes of the SHA-256 of the NRO
// path written twice (the forwarder's arguments default to the path) as 05xxxxxxxxxxx000, or, in its native-game mode,
// 01xxxxxxxxxxx000 with bit 12 clear; the path with "sdmc:" and without (its older installs). Checked against banjo-nx's
// user's forwarder: "sdmc:/switch/banjo-nx/banjo-nx.nro" gives 05D6EA1333487000; "sdmc:/switch/blur-nx/blur-nx.nro"
// gives 05A5D8E1BAA3E000. A retail game's id (title takeover) never matches, so its NPDM is never replaced.
extern "C" int __system_argc;      // libnx: the NRO's path in argv[0] (as filesystem_posix.cpp)
extern "C" char** __system_argv;
static bool SphairaForwarderOfThisNro(u64 program) {
  if (__system_argc <= 0 || !__system_argv || !__system_argv[0] || !__system_argv[0][0]) return false;
  // Port 1469 (host code round, 2026-12-27; idea 6671): the text in one buffer (the console's paths end at 0x301 bytes), where
  // strings were joined.
  const char* rooted = __system_argv[0];
  if (std::strncmp(rooted, "sdmc:", 5) == 0) rooted += 5;
  for (const char* device : {"sdmc:", ""}) {
    char hashed[2048];
    const int size = std::snprintf(hashed, sizeof(hashed), "%s%s%s%s", device, rooted, device, rooted);
    if (size < 0 || size >= int(sizeof(hashed))) return false;
    u64 digest[4] = {};
    sha256CalculateHash(digest, hashed, size_t(size));
    const u64 h = digest[0];
    if (program == (0x0500000000000000ull | (h & 0x00FFFFFFFFFFF000ull)) ||
        program == (0x0100000000000000ull | (h & 0x00FFFFFFFFFFE000ull)))
      return true;
  }
  return false;
}

static int ForwarderNpdm(bool four_cores);
int RexSwitchEnsureForwarderNpdm(void) { return ForwarderNpdm(REXCVAR_GET(four_core_mode)); }
// blur-nx (2026-11-18): the game menu's four-core option, applied when the menu closes (the next launch takes it).
int RexSwitchApplyFourCoreMode(int on) { return ForwarderNpdm(on != 0); }

// What became of it, for the core report (port 1469, idea 6671: the text's two halves side by side, no strings joined).
static int NpdmStatus(int result, const char* what, const char* path = "", const char* end = "") {
  std::snprintf(g_npdm_status, sizeof(g_npdm_status), "%s%s%s", what, path, end);
  return result;
}

static int ForwarderNpdm(bool four_cores) {
  const std::string want_text = REXCVAR_GET(banjo_forwarder_program_id);
  if (want_text.empty()) return NpdmStatus(0, "off (banjo_forwarder_program_id empty)");
  u64 program = 0;
  const bool have_program = R_SUCCEEDED(svcGetInfo(&program, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0));
  // Port 2075 (tf2rotf-nx): an installed title has an NPDM of its own; a forwarder's in its place would take its rights away.
  if (have_program && rex::switchrt::IsInstalledTitle(envIsNso(), program))
    return NpdmStatus(0, "not written: an installed title keeps its own");
  // Port 805 (tekken6-nx, 2026-11-27, for the release): "auto" takes whatever forwarder launched the game, so every player's
  // forwarder gets the four cores without knowing its id. A forwarder is any id outside the 01xx... range of the
  // system's and the retail games' programs: under title takeover (a game's id) nothing is written, as before.
  const bool automatic = rex::switchrt::IsAutoSetting(want_text);
  u64 want = automatic ? rex::switchrt::AutomaticForwarderTarget(have_program ? program : 0)
                       : std::strtoull(want_text.c_str(), nullptr, 16);
  // renut-nx (2026-11-01, the public build): also a forwarder Sphaira made for this NRO (SphairaForwarderOfThisNro):
  // its id depends on the NRO's path, so a forwarder of the NRO in another folder works as well.
  // Port 805: "auto" with an id that cannot be a forwarder (a retail title's, or 0) writes nothing; a Sphaira forwarder of
  // this NRO is taken as with a fixed id.
  const bool sphaira = have_program && program != 0 && (automatic || program != want) && SphairaForwarderOfThisNro(program);
  if (automatic && sphaira) want = program;  // its 01... id is a forwarder's too
  if (!have_program || want == 0 || (program != want && !sphaira)) {
    std::snprintf(g_npdm_status, sizeof(g_npdm_status), "not written: running as %016llX, not the forwarder %016llX",
                  (unsigned long long)program, (unsigned long long)want);
    return 0;
  }
  // The NPDM with this program id in ACI0 and in ACID's range.
  unsigned char npdm[sizeof(kForwarderNpdm)];
  std::memcpy(npdm, kForwarderNpdm, sizeof(npdm));
  std::memcpy(npdm + kForwarderNpdmAci0 + 0x10, &program, 8);
  std::memcpy(npdm + kForwarderNpdmAcid + 0x210, &program, 8);
  std::memcpy(npdm + kForwarderNpdmAcid + 0x218, &program, 8);
  char dir[96], path[128];
  std::snprintf(dir, sizeof(dir), "sdmc:/atmosphere/contents/%016llX/exefs", (unsigned long long)program);
  std::snprintf(path, sizeof(path), "%s/main.npdm", dir);
  // Already there, the same bytes?
  bool ours = false;
  if (FILE* f = std::fopen(path, "rb")) {
    unsigned char have[sizeof(npdm) + 1];
    const size_t n = std::fread(have, 1, sizeof(have), f);
    std::fclose(f);
    ours = n == sizeof(npdm) && std::memcmp(have, npdm, sizeof(npdm)) == 0;
    if (ours && four_cores) return NpdmStatus(1, "in place: ", path);
  }
  // blur-nx (2026-11-18, four_core_mode off): this program's NPDM removed; anything else there is left alone.
  if (!four_cores) {
    if (!ours) return NpdmStatus(0, "off (four_core_mode false; none of ours at ", path, ")");
    if (std::remove(path) == 0)
      return NpdmStatus(3, "removed (four_core_mode false; three cores from the forwarder's next launch): ", path);
    return NpdmStatus(-1, "could NOT be removed: ", path);
  }
  char part[96];
  for (const char* sub : {"sdmc:/atmosphere", "sdmc:/atmosphere/contents"}) mkdir(sub, 0777);
  std::snprintf(part, sizeof(part), "sdmc:/atmosphere/contents/%016llX", (unsigned long long)program);
  mkdir(part, 0777);
  mkdir(dir, 0777);
  FILE* f = std::fopen(path, "wb");
  const bool ok = f && std::fwrite(npdm, 1, sizeof(npdm), f) == sizeof(npdm);
  if (f) std::fclose(f);
  return ok ? NpdmStatus(2, "written (launch the forwarder again for four cores): ", path)
            : NpdmStatus(-1, "could NOT be written: ", path);
}

bool RexSwitchSystemCoreXma(void) { return RexSwitchSystemCore() >= 0 && REXCVAR_GET(banjo_system_core_xma); }
int RexSwitchSystemCoreMixerPriority(void) { return REXCVAR_GET(banjo_system_core_mixer_priority); }

void RexSwitchSystemCoreDescribe(char* out, size_t out_len) {
  if (!out || !out_len) return;
  std::snprintf(out, out_len,
                "process cores 0x%X, system core %d (banjo_system_core %d; game threads on 0x%X); forwarder NPDM %s",
                RexSwitchProcessCoreMask(), RexSwitchSystemCore(), RexSwitchSystemCoreMode(), RexSwitchAppCoreMask(),
                g_npdm_status);
}

bool RexSwitchCoreIdleSample(int core, unsigned long long* idle_ticks, unsigned long long* at_ticks) {
  if (core < 0 || core >= 4) return false;
  const IdleSample& s = g_idle[core];
  const u64 at = s.at.load(std::memory_order_acquire);
  if (at == 0) return false;
  *idle_ticks = s.idle.load(std::memory_order_relaxed);
  *at_ticks = at;
  return true;
}

// sasrt-nx (2026-11-10; port 65, thread_event_address_wait): threading_posix.cpp's events wait on an address
// (address_event_core.h); these keep libnx's names out of that file.
bool RexSwitchWaitIfEqual(volatile uint32_t* word, uint32_t value, int64_t ns) {
  const Result rc = svcWaitForAddress((void*)word, ArbitrationType_WaitIfEqual, (s64)(s32)value, ns);
  return R_VALUE(rc) != KERNELRESULT(TimedOut);
}
void RexSwitchWakeAddress(volatile uint32_t* word, int32_t count) {
  svcSignalToAddress((void*)word, SignalType_Signal, 0, count);
}

}  // extern "C"

/*
 * blur-nx (2026-11-12, CPU batch 3; codegen-ideas-3 CG-01): switch_thread_priorities. Every guest thread runs at one
 * priority (0x3B: ignore_thread_priorities), and Horizon time-slices a core's threads of that priority in 10 ms
 * slices, so a thread on the frame's critical path that wakes up behind a long audio job waits for the slice to end.
 * This table gives named threads a priority of their own when they take their name (RexSwitchPerfSetThreadName: a
 * thread naming itself, which is how the guest's threads and the SDK's are named). A thread above 0x3B is not
 * time-sliced with its peers: it runs until it waits. The guest's polling waits sleep 100 us after 16 quick yields
 * (MaybeYield's switch_yield_backoff), so a raised thread that spins on a job a lower one holds still lets it run.
 */
// The same for cores (codegen-ideas-3 CG-02): switch_thread_cores gives a named thread a core mask of its own (within the
// process's cores; the lowest core of the mask preferred), through svcSetThreadCoreMask's wrap (banjo_system_core's
// rules still apply: in mode 1 a mask of several cores loses core 3).
namespace {
struct NamedValue {
  std::string prefix;
  long value = 0;
  int preferred = -1;
};
std::vector<NamedValue> g_named_priority, g_named_cores;
std::vector<std::string> g_named_exempt;  // blur-nx (2026-11-13, #60): switch_yield_backoff_exempt's prefixes
std::vector<std::string> g_named_until_read;  // port 1313: switch_thread_priorities_until_read's
std::atomic<uint32_t> g_named_applied{0};

// Port 1469 (host code round, 2026-12-27; idea 6672): the lists are read where they stand, without a string for every entry.
// The piece from `at` to the next comma; `at` goes behind it.
[[gnu::noinline]] std::string_view NextPiece(const std::string& spec, size_t& at) {
  const std::string_view piece = std::string_view(spec).substr(at, spec.find(',', at) - at);
  at += piece.size() + 1;
  return piece;
}
[[gnu::noinline]] std::string_view WithoutBlanks(std::string_view s) {
  // (One blank or none: GCC wrote both loops sixteen letters at a time, 888 bytes.)
#pragma GCC novector
#pragma GCC unroll 1
  while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
#pragma GCC novector
#pragma GCC unroll 1
  while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
  return s;
}

// "PREFIX=VALUE,PREFIX=VALUE": each value read by strtol (0x.. hex; it ends at the comma by itself); entries outside
// [lo, hi] are dropped.
void ParseNamed(const std::string& spec, long lo, long hi, std::vector<NamedValue>& out) {
  size_t at = 0;
  while (at < spec.size()) {
    const std::string_view item = NextPiece(spec, at);
    const size_t eq = item.rfind('=');
    if (eq == std::string_view::npos) continue;
    const std::string_view prefix = WithoutBlanks(item.substr(0, eq));
    const char* const number = item.data() + eq + 1;
    char* tail = nullptr;
    const long v = std::strtol(number, &tail, 0);
    if (prefix.empty() || tail == number || v < lo || v > hi) continue;
    int pref = -1;
    if (tail && *tail == '@') {
      char* ptail = nullptr;
      const long pv = std::strtol(tail + 1, &ptail, 0);
      if (ptail != tail + 1 && pv >= 0 && pv <= 3 && ((v & (1L << pv)) != 0)) {
        pref = int(pv);
      }
    }
    NamedValue& named = out.emplace_back();
    named.prefix = prefix;
    named.value = v;
    named.preferred = pref;
  }
}

void ParseNamedTables() {
  // An application's priorities (its NPDM: 0x1C-0x3B for the usual one); the audio threads sit at 0x2A-0x2D.
  ParseNamed(REXCVAR_GET(switch_thread_priorities), 0x1C, 0x3B, g_named_priority);
  ParseNamed(REXCVAR_GET(switch_thread_cores), 0x1, 0xF, g_named_cores);
  rex::thread::ParsePrefixes(REXCVAR_GET(switch_yield_backoff_exempt), g_named_exempt);  // blur-nx (2026-11-13, #60)
  rex::thread::ParsePrefixes(REXCVAR_GET(switch_thread_priorities_until_read), g_named_until_read);  // port 1313
}

// ssasr-nx (2026-11-26; renut-ultimate's key): the named tables parsed again when the keys' text changes (the first
// threads name themselves before the toml is read, so its entries never applied to them).
REXCVAR_DEFINE_BOOL(ssasr_thread_tables_reparse, true, "Switch",
                    "switch_thread_priorities / _cores / switch_yield_backoff_exempt parsed again whenever their "
                    "text changes (the toml's entries then apply to threads named before it was read); false: "
                    "parsed once, as before");

const NamedValue* FindNamed(const std::vector<NamedValue>& table, const char* name) {
  for (const NamedValue& n : table) {
    // ssasr-nx (2026-11-26, the non-exact batch row 16): an entry starting with '@' matches anywhere in the name. A guest
    // thread the game leaves unnamed is named "XThread<id>@<start address>" (xthread.cpp), so "@8237XXXX=0x8" places
    // it by the function it starts in (its id differs from run to run).
    if (!n.prefix.empty() && n.prefix[0] == '@') {
      if (std::strstr(name, n.prefix.c_str()) != nullptr) return &n;
      continue;
    }
    if (std::strncmp(name, n.prefix.c_str(), n.prefix.size()) == 0) return &n;
  }
  return nullptr;
}
}  // namespace

// Port 1464 (rex/thread/mutex_in_line.h): whether libnx's mutex is what that header takes it for: a mutex locked through the
// library holds this thread's tag, read where the header reads it, and nothing after the unlock. Before main, on its thread
// (0 until then: the library's calls).
static uint8_t MutexInLineWorks() {
  std::mutex probe;
  uint32_t* const word = rex::thread::LockWord(probe);
  const uint32_t before = *static_cast<volatile uint32_t*>(word);
  probe.lock();
  const uint32_t held = *static_cast<volatile uint32_t*>(word);
  probe.unlock();
  const uint32_t after = *static_cast<volatile uint32_t*>(word);
  const uint32_t tag = rex::thread::LockTag();
  // Port 1463: the same of a recursive one, with its count.
  std::recursive_mutex levels;
  const volatile auto& native = levels.native_handle()->recursive;
  bool counts = native.lock == 0 && native.counter == 0;
  levels.lock();
  counts = counts && native.lock == tag && native.counter == 1;
  levels.lock();
  counts = counts && native.lock == tag && native.counter == 2;
  levels.unlock();
  levels.unlock();
  counts = counts && native.lock == 0 && native.counter == 0;
  return counts && before == 0 && held == tag && after == 0 && tag != 0 && (tag & 0x40000000u) == 0;
}
uint8_t rex::thread::g_mutex_in_line = MutexInLineWorks();

extern "C" {

// blur-nx (2026-11-13, #60): the calling thread is exempt from the yield backoff (MaybeYield reads it).
thread_local bool g_rex_yield_backoff_exempt = false;
// Port 1313: this thread was raised by switch_thread_priorities and is in switch_thread_priorities_until_read.
static thread_local bool t_raised_until_read = false;

int RexSwitchApplyNamedPriority(unsigned handle, const char* name) {
  if (!handle || !name) return -1;
  // ssasr-nx (2026-11-26): the first threads name themselves before the config file is read (the SDK's own threads at
  // start-up), so the tables parsed then were empty for the rest of the run and the toml's entries never applied
  // (the console race of 18:30: the main thread at 0x3B, the audio thread on cores 0-2). Parsed again whenever the
  // keys' text changes. The lock is held for the rest of the call (the tables are read below).
  static std::mutex reparse_mutex;
  static std::string seen_pri, seen_cores, seen_exempt;
  const std::string &pri = REXCVAR_GET(switch_thread_priorities), &cores = REXCVAR_GET(switch_thread_cores),
                    &exempt = REXCVAR_GET(switch_yield_backoff_exempt);
  std::lock_guard<std::mutex> named_lock(reparse_mutex);
  static bool parsed = false;  // (port 1469: under this lock, no once_flag of its own)
  if (!parsed) {
    parsed = true;
    ParseNamedTables();
  }
  static const bool reparse = REXCVAR_GET(ssasr_thread_tables_reparse);  // renut-ultimate: false, parsed once
  if (reparse && (pri != seen_pri || cores != seen_cores || exempt != seen_exempt)) {
    seen_pri = pri;
    seen_cores = cores;
    seen_exempt = exempt;
    g_named_priority.clear();
    g_named_cores.clear();
    g_named_exempt.clear();
    g_named_until_read.clear();
    ParseNamedTables();
  }
  // blur-nx (2026-11-13, #60): switch_yield_backoff_exempt, for the thread naming itself.
  if (!g_named_exempt.empty() && handle == threadGetCurHandle()) {
    for (const std::string& prefix : g_named_exempt)
      if (std::strncmp(name, prefix.c_str(), prefix.size()) == 0) g_rex_yield_backoff_exempt = true;
  }
  if (g_named_priority.empty() && g_named_cores.empty()) return -1;
  int result = -1;  // (the exemption above needs no table of these)
  if (const NamedValue* c = FindNamed(g_named_cores, name)) {
    const u32 mask = u32(c->value) & RexSwitchProcessCoreMask();
    if (mask != 0) {
      int pref = c->preferred;
      if (pref < 0 || ((mask & (1u << pref)) == 0u)) {
        pref = __builtin_ctz(mask);
      }
      // Port 758 (NFSMW-Renut, StevensND, 2026-12-10): "Name=0xF@3", the system core asked for by name with others beside
      // it: all of them, that one preferred. Through the wrapped call below the system core left every such mask, so a thread
      // could only be pinned there alone, waiting its turn behind the system, the audio and Renut's command stage.
      const int sys = RexSwitchSystemCore();
      const bool share = sys >= 0 && c->preferred == sys && ((mask >> sys) & 1u) != 0 && (mask & (mask - 1)) != 0;
      if (share ? RexSwitchShareSystemCoreOf(handle, mask) : R_SUCCEEDED(svcSetThreadCoreMask(handle, pref, mask)))
        g_named_applied.fetch_add(1, std::memory_order_relaxed);
    }
  }
  if (const NamedValue* p = FindNamed(g_named_priority, name)) {
    if (R_SUCCEEDED(svcSetThreadPriority(handle, int(p->value)))) {
      g_named_applied.fetch_add(1, std::memory_order_relaxed);
      result = int(p->value);
      if (!g_named_until_read.empty() && handle == threadGetCurHandle()) {  // port 1313
        t_raised_until_read = false;
        for (const std::string& prefix : g_named_until_read)
          if (result < 0x3B && rex::thread::NameMatches(name, prefix)) t_raised_until_read = true;
      }
    }
  }
  return result;
}

bool RexSwitchReaderGivesPriorityBack(void) {
  if (!t_raised_until_read) [[likely]] return false;
  t_raised_until_read = false;
  return R_SUCCEEDED(svcSetThreadPriority(threadGetCurHandle(), 0x3B));
}

unsigned RexSwitchNamedPrioritiesApplied(void) { return g_named_applied.load(std::memory_order_relaxed); }


}  // extern "C"

#endif  /* REX_PLATFORM_SWITCH */

// Port 1489 (renut-ultimate, host code round, 2026-12-27): the library's small calls that run all the time, in one step each.
//
// std::mutex: lock() was pthread_mutex_lock -> __libc_lock_acquire -> __syscall_lock_acquire -> mutexLock, 27 instructions in four functions on
// four lines for one exclusive pair, unlock() and try_lock() alike: 0.27 ms a frame over all threads of Beautiful Katamari's hub. The link
// sends every such call of the program here (--wrap, sdk/cmake/rexglue_switch.cmake). The usual case is made at once with libnx's own
// instructions on the same word: a free lock taken, a lock with no waiter given back, a level of a recursive one that this thread holds.
// Everything else (a taken lock, a waiter to hand it to, the kinds and errors std::mutex has not) goes to the library as before, and both ways
// may meet on one lock.
//
// std::chrono::steady_clock and system_clock: now() was clock_gettime -> __syscall_clock_gettime, 60 instructions with a time split into seconds
// and nanoseconds and put together again. The same clock (libnx answers both from the one counter and the start's real time), finer: libnx
// rounds down to 52 ns.
//
// Neither trusts what it knows of the library: before the first static constructor Look() makes each call once the library's way and compares.
// Until then, and where something differs, every call is the library's. tools/tests/library_calls_test.py reads the same facts out of libnx.
//
// Port 1698 (host code round, 2026-12-27): std::condition_variable's notify_one() and notify_all() with nobody waiting. Each was four functions and
// a call to the kernel, which took its scheduler's lock to find no thread. The kernel keeps the answer in the condition's own word: a wait writes 1
// there before it gives the lock back, a signal that leaves nobody writes 0. Whoever notifies has held that lock since it changed what the waiters
// look at (before or after: without that a notify could be missed the library's way too), so it sees the 1 of every thread that waits. Looked for at
// the start like the rest: a kernel that does not keep the word is asked every time.
//
// Port 1699 (host code round, 2026-12-27): the ways that do call the kernel. A wait was std::condition_variable::wait -> pthread_cond_wait ->
// __libc_cond_wait -> __syscall_cond_wait -> condvarWaitTimeout -> svcWaitProcessWideKeyAtomic, a notify four functions, a taken lock and a lock to
// hand over four; each function on a line of its own, and a thread that comes back from a wait has none of them in its cache any more. The same
// call of libnx or of the kernel, one step from here, where Look() has found the words as expected.
//
// REXGLUE_SWITCH_LIBRARY_CALLS=OFF (CMake): without this file and without the link's --wrap, every call is the library's.
//
// Not in the link-time optimisation (app/CMakeLists.txt, _banjo_sdk_no_lto): the link must see the __wrap_ functions as ordinary ones.
#include <errno.h>
#include <pthread.h>
#include <switch.h>
#include <time.h>

#include <chrono>
#include <cstdint>

#include <rex/sys_counters.h>  // port 1698

#include "library_calls_rule.h"

extern "C" {
int __real_pthread_mutex_lock(pthread_mutex_t* mutex);
int __real_pthread_mutex_unlock(pthread_mutex_t* mutex);
int __real_pthread_mutex_trylock(pthread_mutex_t* mutex);
int __real_pthread_cond_signal(pthread_cond_t* cond);
int __real_pthread_cond_broadcast(pthread_cond_t* cond);
int __real_pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex);
Result __real_eventWait(Event* event, u64 timeout);
}

namespace {

// All that the calls read, on one line.
struct alignas(32) Known {
  uint64_t clock_start;  // the library's nanoseconds at the counter's 0; 0: not known (or not the library's clock)
  uint64_t ns_per_tick;
  bool locks;  // the lock's word and the thread's handle are where they are expected
  bool waits;  // port 1698: the kernel keeps in a condition's word whether anybody waits
  bool events;       // port 1699: eventWait's short way (false in the off half of A/B 1190 only)
  bool waits_found;  // what Look() found for 'waits'
};
constinit Known g_known{0, rex::library::kNsPerTick, false, false, true, false};

constexpr uint32_t kWaiters = 0x40000000u;  // in a lock's word beside the holder's handle

// The thread's kernel handle, as mutexLock writes it: in libnx's ThreadVars (0x20 bytes at the end of the thread's 0x200).
[[gnu::always_inline]] inline uint32_t ThisThread() {
  const uint8_t* region;
  __asm__ __volatile__("mrs %0, tpidrro_el0" : "=r"(region));
  return *reinterpret_cast<const volatile uint32_t*>(region + 0x1E4);
}

// The word from `from` to `to`, if it is that (mutexLock's and mutexUnlock's own pair and order).
[[gnu::always_inline]] inline bool Change(uint32_t* word, uint32_t from, uint32_t to) {
  uint32_t seen;
  __asm__ goto(
      "1: ldaxr %w[seen], [%[word]]\n"
      "   cmp   %w[seen], %w[from]\n"
      "   b.ne  %l[other]\n"
      "   stlxr %w[seen], %w[to], [%[word]]\n"
      "   cbnz  %w[seen], 1b\n"
      : [seen] "=&r"(seen)
      : [word] "r"(word), [from] "rI"(from), [to] "rZ"(to)
      : "cc", "memory"
      : other);
  return true;
other:
  return false;
}

inline uint32_t* WordOf(pthread_mutex_t* m) { return reinterpret_cast<uint32_t*>(&m->normal); }
inline RMutex* RecursiveOf(pthread_mutex_t* m) { return reinterpret_cast<RMutex*>(&m->recursive); }
static_assert(sizeof(Mutex) == 4 && sizeof(RMutex) == 8);
inline uint32_t* WordOf(pthread_cond_t* c) { return reinterpret_cast<uint32_t*>(&c->cond); }  // port 1698
static_assert(sizeof(CondVar) == 4 && sizeof(pthread_cond_t::cond) == 4);

// Port 1698: a notify, done here: nothing with nobody waiting, else the kernel's signal (port 1699) for one waiter or all of them (-1).
[[gnu::always_inline]] inline bool Notify(pthread_cond_t* c, int32_t count) {
  if (!g_known.waits || !c) [[unlikely]] return false;
  if (__atomic_load_n(WordOf(c), __ATOMIC_RELAXED) == 0)
    REX_SYS_COUNT(rex::syscount::kSwitchNotifyNobody, 1);
  else
    svcSignalProcessWideKey(WordOf(c), count);
  return true;
}

// A recursive lock taken, or taken once more (rmutexLock, rmutexTryLock).
[[gnu::always_inline]] inline bool TakeLevel(RMutex* r) {
  const uint32_t me = ThisThread();
  if ((__atomic_load_n(&r->lock, __ATOMIC_RELAXED) & ~kWaiters) != me && !Change(&r->lock, 0, me)) return false;
  r->counter = r->counter + 1;
  return true;
}

}  // namespace

extern "C" int __wrap_pthread_mutex_lock(pthread_mutex_t* mutex) {
  if (g_known.locks && mutex) [[likely]] {
    if (mutex->type == PTHREAD_MUTEX_NORMAL) {
      if (!Change(WordOf(mutex), 0, ThisThread())) [[unlikely]] mutexLock(WordOf(mutex));  // (port 1699: __syscall_lock_acquire's step)
      return 0;
    }
    if (mutex->type == PTHREAD_MUTEX_RECURSIVE) {
      if (!TakeLevel(RecursiveOf(mutex))) [[unlikely]] rmutexLock(RecursiveOf(mutex));
      return 0;
    }
  }
  return __real_pthread_mutex_lock(mutex);
}

extern "C" int __wrap_pthread_mutex_trylock(pthread_mutex_t* mutex) {
  if (g_known.locks && mutex) [[likely]] {
    if (mutex->type == PTHREAD_MUTEX_NORMAL) return Change(WordOf(mutex), 0, ThisThread()) ? 0 : EBUSY;
    if (mutex->type == PTHREAD_MUTEX_RECURSIVE) return TakeLevel(RecursiveOf(mutex)) ? 0 : EBUSY;
  }
  return __real_pthread_mutex_trylock(mutex);
}

extern "C" int __wrap_pthread_mutex_unlock(pthread_mutex_t* mutex) {
  if (g_known.locks && mutex) [[likely]] {
    if (mutex->type == PTHREAD_MUTEX_NORMAL) {
      if (!Change(WordOf(mutex), ThisThread(), 0)) [[unlikely]] mutexUnlock(WordOf(mutex));  // (somebody waits; port 1699)
      return 0;
    }
    if (mutex->type == PTHREAD_MUTEX_RECURSIVE) {
      RMutex* const r = RecursiveOf(mutex);
      if (r->counter != 1) {
        r->counter = r->counter - 1;
        return 0;
      }
      r->counter = 0;
      if (!Change(&r->lock, ThisThread(), 0)) [[unlikely]] mutexUnlock(&r->lock);  // (somebody waits: rmutexUnlock's own next step)
      return 0;
    }
  }
  return __real_pthread_mutex_unlock(mutex);
}

extern "C" int __wrap_pthread_cond_signal(pthread_cond_t* cond) { return Notify(cond, 1) ? 0 : __real_pthread_cond_signal(cond); }
extern "C" int __wrap_pthread_cond_broadcast(pthread_cond_t* cond) { return Notify(cond, -1) ? 0 : __real_pthread_cond_broadcast(cond); }

// Port 1699: a wait without an end on an ordinary lock (std::condition_variable::wait); the kernel gives the lock back and takes it again. An
// error is the library's EIO, a time that ends (there is none) its ETIMEDOUT with the lock taken.
extern "C" int __wrap_pthread_cond_wait(pthread_cond_t* cond, pthread_mutex_t* mutex) {
  if (g_known.waits && g_known.locks && cond && mutex && mutex->type == PTHREAD_MUTEX_NORMAL) [[likely]] {
    const Result ended = svcWaitProcessWideKeyAtomic(WordOf(mutex), WordOf(cond), ThisThread(), UINT64_MAX);
    if (R_SUCCEEDED(ended)) [[likely]] return 0;
    if (R_VALUE(ended) != KERNELRESULT(TimedOut)) return EIO;
    mutexLock(WordOf(mutex));
    return ETIMEDOUT;
  }
  return __real_pthread_cond_wait(cond, mutex);
}

// A/B 1190 (port 1699, banjo_renut_tuning.cpp): the waits, the notifies and the waits for one event the library's way in the off half. Both ways are the
// same system calls on the same words, so a wait begun one way may be ended the other.
extern "C" void RexLibraryCallsWaits(bool on) {
  g_known.waits = on && g_known.waits_found;
  g_known.events = on;
}

// Port 1698 (idea 7939): libnx's eventWait is its wait for any number of handles, timers and events of its own (waitObjects: 224 bytes of stack and
// two arrays, 1.4 KB of code, about 170 instructions) with one handle. Its callers wait once a sound buffer, a refresh, a buffer of the display, a
// fence. The same two system calls and the same answers: a wait that was called off goes on, and one whose signal another thread took does too.
extern "C" Result __wrap_eventWait(Event* event, u64 timeout) {
  if (!g_known.events) [[unlikely]] return __real_eventWait(event, timeout);
  const Handle handle = event->revent;
  const bool clears = event->autoclear;
  const uint64_t from = armGetSystemTick();
  for (u64 left = timeout;;) {
    const Result waited = svcWaitSynchronizationSingle(handle, left);
    if (R_SUCCEEDED(waited)) [[likely]] {
      if (!clears) return 0;
      const Result cleared = svcResetSignal(handle);
      if (R_VALUE(cleared) != KERNELRESULT(InvalidState)) [[likely]] return cleared;
    } else if (R_VALUE(waited) != KERNELRESULT(Cancelled)) {
      return waited;
    }
    if (timeout != UINT64_MAX) {
      const uint64_t gone = rex::library::NsOfTicks(armGetSystemTick() - from);
      left = gone < timeout ? timeout - gone : 0;
    }
  }
}

// libnx's one answer for CLOCK_MONOTONIC and CLOCK_REALTIME.
[[gnu::cold, gnu::noinline]] static uint64_t LibraryNs(clockid_t clock) {
  timespec t{};
  clock_gettime(clock, &t);
  return uint64_t(t.tv_sec) * 1000000000u + uint64_t(t.tv_nsec);
}

[[gnu::always_inline]] static inline uint64_t NowNs(clockid_t clock) {
  const uint64_t start = g_known.clock_start, per_tick = g_known.ns_per_tick;
  if (!start) [[unlikely]] return LibraryNs(clock);
  return start + rex::library::NsOfTicks(armGetSystemTick(), per_tick);
}

namespace std::chrono {
inline namespace _V2 {
steady_clock::time_point steady_clock::now() noexcept { return time_point(duration(NowNs(CLOCK_MONOTONIC))); }
system_clock::time_point system_clock::now() noexcept { return time_point(duration(NowNs(CLOCK_REALTIME))); }
}  // namespace _V2
}  // namespace std::chrono

// Each call once the library's way, before any other static constructor; what is not as expected stays the library's.
[[gnu::constructor(101), gnu::cold]] static void Look() {
  pthread_mutex_t plain = PTHREAD_MUTEX_INITIALIZER, recursive = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
  const volatile uint32_t* const p = WordOf(&plain);
  const volatile RMutex* const r = RecursiveOf(&recursive);
  bool as_known = *p == 0 && r->lock == 0 && r->counter == 0;
  __real_pthread_mutex_lock(&plain);
  __real_pthread_mutex_lock(&recursive);
  as_known = as_known && *p == ThisThread() && *p != 0 && r->lock == ThisThread() && r->counter == 1;
  __real_pthread_mutex_lock(&recursive);
  as_known = as_known && r->lock == ThisThread() && r->counter == 2;
  __real_pthread_mutex_unlock(&recursive);
  __real_pthread_mutex_unlock(&recursive);
  __real_pthread_mutex_unlock(&plain);
  g_known.locks = as_known && *p == 0 && r->lock == 0 && r->counter == 0;

  // Port 1698: a wait that ends by itself leaves the 1, the signal after it finds nobody and takes it away; twice, one signal of each kind.
  pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
  Mutex lock = 0;
  const volatile uint32_t* const w = WordOf(&cond);
  bool keeps = *w == 0;
  for (int all = 0; all < 2; ++all) {
    mutexLock(&lock);
    const Result ended = condvarWaitTimeout(WordOf(&cond), &lock, 1000);
    keeps = keeps && R_VALUE(ended) == KERNELRESULT(TimedOut) && *w == 1;
    mutexUnlock(&lock);
    (all ? __real_pthread_cond_broadcast : __real_pthread_cond_signal)(&cond);
    keeps = keeps && *w == 0;
  }
  g_known.waits = g_known.waits_found = keeps;

  // The library's time less the counter's, from the closest of some pairs of readings; never early, so no time read before goes back.
  uint64_t least = ~uint64_t(0), start = 0;
  for (int i = 0; i < 8; ++i) {
    const uint64_t before = armGetSystemTick(), library = LibraryNs(CLOCK_MONOTONIC), after = armGetSystemTick();
    if (!library) return;  // (libnx was not told the time at its start: its clocks fail, and so do the timed waits that ask them)
    if (after - before < least) least = after - before, start = library - rex::library::NsOfTicks(before);
  }
  const uint64_t real = LibraryNs(CLOCK_REALTIME) - (start + rex::library::NsOfTicks(armGetSystemTick()));
  // (One clock for both, and a counter of 19.2 MHz: otherwise the library's calls. A thread put aside in between looks like two clocks.)
  if (int64_t(real) > -2000000 && int64_t(real) < 2000000 && armGetSystemTickFreq() == 19200000) g_known.clock_start = start;
}

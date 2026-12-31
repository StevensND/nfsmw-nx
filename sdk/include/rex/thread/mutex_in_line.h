/**
 * Port 1464 (host code round, 2026-12-27; idea 6630): a std::mutex taken and given back without a call, on the Switch.
 *
 * std::mutex::lock there is pthread_mutex_lock -> __libc_lock_acquire -> __syscall_lock_acquire -> mutexLock: about 30
 * instructions in four functions on four lines for one exclusive pair that writes the thread's kernel handle into the lock's
 * word, and as many again to take it out. The same pair stands here, on the same word, with the same value and the same
 * order (acquire and release); whatever is not the free lock's case goes to the library as before: a taken lock to
 * std::mutex::lock (Horizon's arbitration, which lends the holder the waiter's priority), a word that names a waiter to
 * std::mutex::unlock (which hands the lock over). So a lock taken here may be waited for, or given back, there, and the other
 * way round, and a std::condition_variable may be waited on with it.
 *
 * The thread's handle is read where libnx keeps it (its ThreadVars, at the end of the thread's local region). That place is
 * libnx's own affair, so threading_switch.cpp locks a mutex once through the library, before main, and looks: g_mutex_in_line
 * is set only when the word holds exactly what LockTag reads and is 0 after the unlock. Otherwise, and before that, every
 * call here is the library's. tools/tests/mutex_in_line_test.py checks both against libnx's own instructions.
 *
 * Everywhere else: std::mutex.
 */
#pragma once

#include <cstdint>
#include <mutex>

#include <rex/hot_data.h>

namespace rex::thread {

#if defined(__SWITCH__) && defined(__aarch64__)
#define REX_MUTEX_IN_LINE 1

REX_IN_PROGRAM extern uint8_t g_mutex_in_line;  // threading_switch.cpp: 1 when the check above has passed

inline constexpr uint32_t kLockTagAt = 0x1E4;  // ThreadVars (0x20 bytes at the region's end, 0x200): the magic, then the handle

// The kernel handle of the thread that runs, as mutexLock writes it. (Asked at every use: guest fibers move between threads.)
[[gnu::always_inline]] inline uint32_t LockTag() {
  const uint8_t* region;
  __asm__ __volatile__("mrs %0, tpidrro_el0" : "=r"(region));
  return *reinterpret_cast<const volatile uint32_t*>(region + kLockTagAt);
}
[[gnu::always_inline]] inline uint32_t* LockWord(std::mutex& mutex) { return &mutex.native_handle()->normal; }

// The word from `from` to `to`, if it is that (libnx's own instructions, leaving by the pair's own branch; `memory`: what the
// lock guards is read and written between the two, as around the library's calls).
[[gnu::always_inline]] inline bool ChangeLockWord(uint32_t* word, uint32_t from, uint32_t to) {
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

// The library's calls, one copy of each (they cannot fail for a mutex of this kind, so no caller needs the way of an error).
[[gnu::cold, gnu::noinline]] inline bool TryLockInLibrary(std::mutex& mutex) noexcept { return mutex.try_lock(); }
[[gnu::cold, gnu::noinline]] inline void LockInLibrary(std::mutex& mutex) noexcept { mutex.lock(); }
[[gnu::cold, gnu::noinline]] inline void UnlockInLibrary(std::mutex& mutex) noexcept { mutex.unlock(); }

[[gnu::always_inline]] inline bool TryLock(std::mutex& mutex) {
  if (!g_mutex_in_line) [[unlikely]] return TryLockInLibrary(mutex);
  return ChangeLockWord(LockWord(mutex), 0, LockTag());
}
[[gnu::always_inline]] inline void Lock(std::mutex& mutex) {
  if (g_mutex_in_line) [[likely]] {
    if (ChangeLockWord(LockWord(mutex), 0, LockTag())) [[likely]] return;
  }
  LockInLibrary(mutex);
}
[[gnu::always_inline]] inline void Unlock(std::mutex& mutex) {
  if (g_mutex_in_line) [[likely]] {
    if (ChangeLockWord(LockWord(mutex), LockTag(), 0)) [[likely]] return;
  }
  UnlockInLibrary(mutex);
}

// Port 1463 (idea 6629): a std::recursive_mutex's first level (libnx's RMutex: the same word, then the count, which only the
// holder reads and writes). TryLockFirst: false when anybody holds it, this thread included: then the library's calls, which
// count the levels. UnlockFirst gives back what TryLockFirst took; levels taken and given back in between are the library's
// affair and leave the count at 1.
[[gnu::always_inline]] inline bool TryLockFirst(std::recursive_mutex& mutex) {
  auto& native = mutex.native_handle()->recursive;
  if (!g_mutex_in_line) [[unlikely]] return false;
  if (!ChangeLockWord(&native.lock, 0, LockTag())) [[unlikely]] return false;
  native.counter = 1;
  return true;
}
[[gnu::always_inline]] inline void UnlockFirst(std::recursive_mutex& mutex) {
  auto& native = mutex.native_handle()->recursive;
  native.counter = 0;
  if (!ChangeLockWord(&native.lock, LockTag(), 0)) [[unlikely]] __libc_lock_release(&native.lock);  // (somebody waits)
}
#else
[[gnu::always_inline]] inline bool TryLock(std::mutex& mutex) { return mutex.try_lock(); }
[[gnu::always_inline]] inline void Lock(std::mutex& mutex) { mutex.lock(); }
[[gnu::always_inline]] inline void Unlock(std::mutex& mutex) { mutex.unlock(); }
#endif

// std::lock_guard with them.
class MutexHold {
 public:
  [[gnu::always_inline]] explicit MutexHold(std::mutex& mutex) : mutex_(mutex) { Lock(mutex_); }
  [[gnu::always_inline]] ~MutexHold() { Unlock(mutex_); }
  MutexHold(const MutexHold&) = delete;
  MutexHold& operator=(const MutexHold&) = delete;

 private:
  std::mutex& mutex_;
};

}  // namespace rex::thread

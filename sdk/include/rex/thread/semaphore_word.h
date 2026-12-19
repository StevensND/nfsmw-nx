/**
 * renut-ultimate (2026-12-14; batch 4 of docs/game-code-ideas.md, ideas 255-257): a semaphore's count and the threads that
 * may have to be told about it in one atomic word, so that a wait that finds a unit, a poll that finds none and a release
 * nobody is waiting for are one compare-and-swap (or one load) each, without the condition's mutex.
 *
 * The low half is the count (0 .. 0x7FFFFFFF), the high half the number of threads inside a slow section: a Wait() from
 * before it takes the condition's mutex until it returns, and a whole WaitMultiple call that includes the semaphore
 * (PosixConditionBase's SlowEnter / SlowLeave, port 403's for mutants).
 *  - Nobody in a slow section: the count changes by TryTake and TryGive alone. A give has nobody to wake: a thread that
 *    enters its slow section after it reads the count afterwards (both are changes of this one word, so one of them is
 *    first), and so sees the units given.
 *  - Somebody in a slow section: TryTake and TryGive refuse and the caller takes the mutex. The count is then changed by
 *    TakeLocked / GiveLocked only, under the mutex, so what a thread in its slow section read under the mutex still holds
 *    when it takes (WaitMultiple's "all signalled, then take each").
 * Header only: the kernel's imports (xboxkrnl_threading.cpp) use it without a virtual call; tested by
 * tools/tests/semaphore_word_test.cpp.
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace rex::thread {

class SemaphoreWord {
 public:
  static constexpr uint64_t kSlowOne = 1ull << 32;
  static constexpr uint32_t kMost = 0x7FFFFFFFu;

  SemaphoreWord(uint32_t count, uint32_t maximum) : word_(count), maximum_(maximum) {}
  SemaphoreWord(const SemaphoreWord&) = delete;
  SemaphoreWord& operator=(const SemaphoreWord&) = delete;

  // One unit, if there is one and nobody is in a slow section.
  [[gnu::always_inline]] inline bool TryTake() {
#if defined(__aarch64__) && defined(__GNUC__) && !defined(REX_SEMAPHORE_WORD_PLAIN)
    // (the word less one is below 2^31 exactly when no thread is counted in the high half and the count is not 0: one
    // subtraction and one test inside the exclusive pair, where a compare-exchange loop reads the word twice)
    uint64_t next;
    uint32_t failed;
    asm volatile(
        "1: ldaxr %x[next], [%[word]]\n"
        "   sub %x[next], %x[next], #1\n"
        "   tst %x[next], #0xffffffff80000000\n"
        "   b.ne 2f\n"
        "   stlxr %w[failed], %x[next], [%[word]]\n"
        "   cbnz %w[failed], 1b\n"
        "   b 3f\n"
        "2: clrex\n"
        "   mov %w[failed], #1\n"
        "3:\n"
        : [next] "=&r"(next), [failed] "=&r"(failed)
        : [word] "r"(&word_)
        : "cc", "memory");
    return failed == 0;
#else
    uint64_t s = word_.load(std::memory_order_relaxed);
    while (s - 1 <= kMost - 1) {
      if (word_.compare_exchange_weak(s, s - 1, std::memory_order_seq_cst, std::memory_order_relaxed)) return true;
    }
    return false;
#endif
  }

  // Exactly nothing to take now (whoever waits): a poll's answer.
  [[gnu::always_inline]] inline bool Empty() const { return uint32_t(word_.load(std::memory_order_acquire)) == 0; }

  enum class Give { kDone, kLimit, kSlow };
  // n units (1 .. kMost), if nobody is in a slow section: kDone (the count before in *previous), kLimit (it would pass
  // the maximum: nothing changed), kSlow (take the mutex).
  [[gnu::always_inline]] inline Give TryGive(uint32_t n, int32_t* previous) {
    uint64_t s = word_.load(std::memory_order_relaxed);
    do {
      if ((s >> 32) != 0) return Give::kSlow;
      if (n > maximum_ - uint32_t(s)) return Give::kLimit;
    } while (!word_.compare_exchange_weak(s, s + n, std::memory_order_seq_cst, std::memory_order_relaxed));
    if (previous) *previous = int32_t(uint32_t(s));
    return Give::kDone;
  }

  void Enter() { word_.fetch_add(kSlowOne, std::memory_order_seq_cst); }
  void Leave() { word_.fetch_sub(kSlowOne, std::memory_order_seq_cst); }

  // Under the condition's mutex, inside a slow section.
  uint32_t Count() const { return uint32_t(word_.load(std::memory_order_seq_cst)); }
  // The count after it. Never below 0 (a WaitAll that names one semaphore twice and finds one unit).
  uint32_t TakeLocked() {
    uint64_t s = word_.load(std::memory_order_relaxed);
    while (uint32_t(s) != 0) {
      if (word_.compare_exchange_weak(s, s - 1, std::memory_order_seq_cst, std::memory_order_relaxed)) return uint32_t(s) - 1;
    }
    return 0;
  }
  // Under the condition's mutex (TryGive said kSlow; the slow sections may have ended since, hence the loop).
  bool GiveLocked(uint32_t n, int32_t* previous) {
    uint64_t s = word_.load(std::memory_order_relaxed);
    do {
      if (n > maximum_ - uint32_t(s)) return false;
    } while (!word_.compare_exchange_weak(s, s + n, std::memory_order_seq_cst, std::memory_order_relaxed));
    if (previous) *previous = int32_t(uint32_t(s));
    return true;
  }

 private:
  std::atomic<uint64_t> word_;
  const uint32_t maximum_;
};

}  // namespace rex::thread

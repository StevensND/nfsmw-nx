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
 * Port 1462 (host code round, 2026-12-27; ideas 6611, 6612): on the Switch both are one exclusive pair that leaves by its own
 * branch: no answer kept in a register to be tested again, the word read once for a give too (it was a load, then a
 * compare-exchange of what the load saw), and no clrex on the way out of a pair that stores nothing (the next store-exclusive
 * has a load-exclusive of its own before it, as in the compiler's own compare-exchange). tools/tests/semaphore_word_asm_test.py
 * runs the instructions below against the plain form.
 *
 * Port 1677 (host code round 2, 2026-12-27; ideas 7780 to 7787): the threads that wait for a unit sleep on this word too (address(),
 * svcWaitForAddress), not on the condition's variable under its mutex. The high half therefore has four parts:
 *   bits  0..30  the count (bit 31 stays 0: what a unit taken from nothing would borrow from)
 *   bits 32..42  threads in a slow section
 *   bit   43     retired (port 1670): the semaphore is gone, no new caller gets anything
 *   bits 44..52  threads blocked here: asleep on the high half, or about to look at the word
 *   bits 53..63  a number that goes up with every release that finds a thread blocked, and with an interrupt; back to 0
 *                when the last blocked thread leaves, so an idle semaphore's high half is 0 and a give has one comparison
 *  - A thread is counted as blocked by the same change that found no unit (Enter), then sleeps while the high half is what it
 *    saw. A release afterwards changes the number, so it either does not go to sleep or is asleep and is woken: one of
 *    them for each unit, chosen by the kernel (the highest priority first), as the condition's variable did.
 *  - A woken thread takes a unit like any other and may find it gone to a thread that came by, as before; then it sleeps on.
 *  - While a thread is in a slow section units are taken under the mutex only, by the blocked threads as well.
 * Nobody needs to pass a wake on: a unit is left over only when every thread still blocked has yet to look at the word.
 *
 * Header only: the kernel's imports (xboxkrnl_threading.cpp) use it without a virtual call; tested by
 * tools/tests/semaphore_word_test.cpp.
 */
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

#include <rex/hot_data.h>

namespace rex::thread {

enum class SemaphoreStep : uint8_t {
  kTaken,    // a unit
  kNothing,  // Resume with `leave`: no longer counted, no unit
  kBlocked,  // counted as blocked: sleep while the word's high half is *seen
  kMutex,    // there are units, and a thread in a slow section: once more under the mutex (`held`). Nothing was changed
  kRefused,  // Enter: retired, or no room for another blocked thread. Nothing was changed
};
enum class HeldStep : uint8_t { kEnter, kResume, kLeave };  // (WaitOnSemaphoreWord's under_mutex)

class SemaphoreWord {
 public:
  static constexpr uint64_t kSlowOne = 1ull << 32;
  static constexpr uint32_t kMost = 0x7FFFFFFFu;
  static constexpr uint64_t kRetired = 1ull << 43;
  static constexpr uint64_t kShut = kRetired | (kRetired - kSlowOne);  // bits 32..43: a take needs the mutex, or gets nothing
  static constexpr uint64_t kBlockedOne = 1ull << 44;
  static constexpr uint32_t kMostBlocked = 511;
  static constexpr uint64_t kWakeOne = 1ull << 53;

  static constexpr uint32_t Blocked(uint64_t s) { return uint32_t(s >> 44) & kMostBlocked; }

  // lasting: made by LastingWords (rex/thread/lasting_words.h), so its address may be kept where nobody counts who has it.
  SemaphoreWord(uint32_t count, uint32_t maximum, bool lasting = false)
      : word_(count), maximum_(maximum), lasting_(lasting) {}
  SemaphoreWord(const SemaphoreWord&) = delete;
  SemaphoreWord& operator=(const SemaphoreWord&) = delete;

  // One unit, if there is one and nobody is in a slow section.
  [[gnu::always_inline]] inline bool TryTake() {
#if defined(__aarch64__) && defined(__GNUC__) && !defined(REX_SEMAPHORE_WORD_PLAIN)
    // (the word less one has bits 31..43 all 0 exactly when no thread is in a slow section, the word is not retired and the
    // count is not 0, or the subtraction would have borrowed: one subtraction and one test inside the exclusive pair,
    // where a compare-exchange loop reads the word twice)
    uint64_t next;
    uint32_t failed;
    asm goto(
        "1: ldaxr %x[next], [%[word]]\n"
        "   sub %x[next], %x[next], #1\n"
        "   tst %x[next], #0xfff80000000\n"
        "   b.ne %l[none]\n"
        "   stlxr %w[failed], %x[next], [%[word]]\n"
        "   cbnz %w[failed], 1b\n"
        : [next] "=&r"(next), [failed] "=&r"(failed)
        : [word] "r"(&word_)
        : "cc", "memory"
        : none);
    return true;
  none:
    return false;
#else
    uint64_t s = word_.load(std::memory_order_relaxed);
    while (uint32_t(s) != 0 && (s & kShut) == 0) {
      if (word_.compare_exchange_weak(s, s - 1, std::memory_order_seq_cst, std::memory_order_relaxed)) return true;
    }
    return false;
#endif
  }

  // Exactly nothing to take now (whoever waits): a poll's answer.
  [[gnu::always_inline]] inline bool Empty() const { return uint32_t(word_.load(std::memory_order_acquire)) == 0; }

  enum class Give { kDone, kLimit, kSlow };
  // n units (1 .. kMost), if nobody is in a slow section or blocked: kDone (the count before in *previous), kLimit (it would
  // pass the maximum: nothing changed), kSlow (GiveBlocked, or take the mutex).
  [[gnu::always_inline]] inline Give TryGive(uint32_t n, int32_t* previous) {
#if defined(__aarch64__) && defined(__GNUC__) && !defined(REX_SEMAPHORE_WORD_PLAIN)
    // (a thread counted in the high half makes the sum pass every maximum: one comparison for both refusals)
    uint64_t seen, next;
    uint32_t failed;
    asm goto(
        "1: ldaxr %x[seen], [%[word]]\n"
        "   add %x[next], %x[seen], %x[n]\n"
        "   cmp %x[next], %x[most]\n"
        "   b.hi %l[refused]\n"
        "   stlxr %w[failed], %x[next], [%[word]]\n"
        "   cbnz %w[failed], 1b\n"
        : [seen] "=&r"(seen), [next] "=&r"(next), [failed] "=&r"(failed)
        : [word] "r"(&word_), [n] "r"(uint64_t(n)), [most] "r"(uint64_t(maximum_))
        : "cc", "memory"
        : refused);
    if (previous) *previous = int32_t(uint32_t(seen));
    return Give::kDone;
  refused:
    return (seen >> 32) != 0 ? Give::kSlow : Give::kLimit;
#else
    uint64_t s = word_.load(std::memory_order_relaxed);
    do {
      if ((s >> 32) != 0) return Give::kSlow;
      if (n > maximum_ - uint32_t(s)) return Give::kLimit;
    } while (!word_.compare_exchange_weak(s, s + n, std::memory_order_seq_cst, std::memory_order_relaxed));
    if (previous) *previous = int32_t(uint32_t(s));
    return Give::kDone;
#endif
  }

  // The same where TryGive said kSlow: threads are blocked, nobody is in a slow section. *wake of them to be woken at address()
  // afterwards. kSlow: take the mutex.
  Give GiveBlocked(uint32_t n, int32_t* previous, int32_t* wake) { return GiveCounted(n, previous, wake, kShut); }

  // What the blocked threads sleep on. (AArch64 and x86 keep a number's low half first.)
  std::atomic<uint32_t>* address() { return reinterpret_cast<std::atomic<uint32_t>*>(&word_) + 1; }

  using Step = SemaphoreStep;
  // The start of a wait that has time: a unit, or this thread counted as blocked.
  Step Enter(uint32_t* seen, bool held) {
    uint64_t s = LoadPlain(word_), next;
    do {
      if (uint32_t(s) != 0) {
        if ((s & (held ? kRetired : kShut)) != 0) [[unlikely]] return (s & kRetired) != 0 ? Step::kRefused : Step::kMutex;
        next = s - 1;
      } else {
        if ((s & kRetired) != 0 || Blocked(s) == kMostBlocked) [[unlikely]] return Step::kRefused;
        next = s + kBlockedOne;
      }
    } while (!word_.compare_exchange_weak(s, next, std::memory_order_seq_cst, std::memory_order_relaxed));
    *seen = uint32_t(next >> 32);
    return uint32_t(s) != 0 ? Step::kTaken : Step::kBlocked;
  }
  // A blocked thread that runs again: a unit, or on to sleep. `leave`: its time is over or it was interrupted; then it is not
  // counted afterwards, whatever it found. (Of a retired word too: what was given before the semaphore went.)
  Step Resume(uint32_t* seen, bool leave, bool held) {
    uint64_t s = word_.load(std::memory_order_acquire), next;
    do {
      if (uint32_t(s) != 0) {
        if (!held && (s & (kRetired - kSlowOne)) != 0) [[unlikely]] return Step::kMutex;
        next = s - 1 - kBlockedOne;
      } else if (leave) {
        next = s - kBlockedOne;
      } else {
        *seen = uint32_t(s >> 32);
        return Step::kBlocked;
      }
      if (Blocked(next) == 0) next &= kWakeOne - 1;  // (nobody else compares the number any more)
    } while (!word_.compare_exchange_weak(s, next, std::memory_order_seq_cst, std::memory_order_acquire));
    return uint32_t(s) != 0 ? Step::kTaken : Step::kNothing;
  }
  // A blocked thread's interrupt flag has been raised: whoever is about to sleep looks again. true: wake them all.
  bool Interrupt() {
    std::atomic_thread_fence(std::memory_order_seq_cst);  // (the flag before the look: Enter counts, then reads the flag)
    uint64_t s = word_.load(std::memory_order_seq_cst);
    do {
      if (Blocked(s) == 0) return false;
    } while (!word_.compare_exchange_weak(s, s + kWakeOne, std::memory_order_seq_cst, std::memory_order_relaxed));
    return true;
  }

  // Port 1670: the semaphore is gone. Whoever still comes with the address of a lasting word is refused, as if a thread were
  // in a slow section for ever, and goes the long way, which finds no such handle.
  void Retire() { word_.fetch_or(kRetired, std::memory_order_seq_cst); }
  bool lasting() const { return lasting_; }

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
  // Under the condition's mutex (TryGive said kSlow; the slow sections may have ended since, hence the loop). *wake as in
  // GiveBlocked.
  bool GiveLocked(uint32_t n, int32_t* previous, int32_t* wake) { return GiveCounted(n, previous, wake, 0) == Give::kDone; }

  // For a thread that waits here without a reference to the semaphore's object (rex/thread/unheld_wait.h): the object. Set before
  // the word's address can be read by others, read and cleared under WordOwners' mutex.
  void SetOwner(void* owner) { owner_ = owner; }
  void* owner() const { return owner_; }

 private:
  Give GiveCounted(uint32_t n, int32_t* previous, int32_t* wake, uint64_t refuse) {
    uint64_t s = word_.load(std::memory_order_relaxed), next;
    do {
      if ((s & refuse) != 0) [[unlikely]] return Give::kSlow;
      if (n > maximum_ - uint32_t(s)) return Give::kLimit;
      next = s + n;
      if (Blocked(s) != 0) next += kWakeOne;
    } while (!word_.compare_exchange_weak(s, next, std::memory_order_seq_cst, std::memory_order_relaxed));
    *wake = int32_t(std::min(n, Blocked(s)));
    if (previous) *previous = int32_t(uint32_t(s));
    return Give::kDone;
  }

  std::atomic<uint64_t> word_;
  const uint32_t maximum_;
  const bool lasting_;
  void* owner_ = nullptr;  // port 1677
};

// A blocked thread looks again after this long unwoken: a net, no part of the protocol.
inline constexpr int64_t kSemaphoreSafetyNs = 1'000'000'000;

// A wait of `timeout` (more than none; max(): no end) for a unit. kNothingDone: the word would not have this thread (Step::kRefused).
// `interrupt`: ends the wait as its timeout does (an alertable wait), unless a unit is there.
// under_mutex(step, seen, deadline): Enter (seen, held) or Resume (seen, leave, held) once more, as `step` says, under the mutex that
// the slow sections go by, and its answer; kNothing from kEnter: the mutex was not free in time.
enum class SemaphoreWait : uint8_t { kNothingDone, kSuccess, kTimeout };
template <typename Arbiter, typename Clock = std::chrono::steady_clock, typename UnderMutex>
[[gnu::always_inline]] inline SemaphoreWait WaitOnSemaphoreWord(SemaphoreWord& word, const std::atomic<bool>* interrupt,
                                                                std::chrono::milliseconds timeout, int64_t safety_ns,
                                                                UnderMutex under_mutex) {
  using Step = SemaphoreWord::Step;
  uint32_t seen = 0;
  Step step = word.Enter(&seen, false);
  if (step == Step::kTaken) return SemaphoreWait::kSuccess;
  const bool infinite = timeout == std::chrono::milliseconds::max();
  auto deadline = Clock::time_point::max();
  int64_t ns = safety_ns;
  if (!infinite) [[unlikely]] {
    deadline = Clock::now() + timeout;
    if (timeout < std::chrono::nanoseconds(safety_ns)) ns = std::chrono::nanoseconds(timeout).count();
  }
  if (step == Step::kMutex) [[unlikely]] {
    step = under_mutex(HeldStep::kEnter, &seen, deadline);
    if (step == Step::kTaken) return SemaphoreWait::kSuccess;
    if (step == Step::kNothing) return SemaphoreWait::kTimeout;
  }
  if (step == Step::kRefused) [[unlikely]] return SemaphoreWait::kNothingDone;
  // (Counted first, then the flag: whoever raises it calls Interrupt afterwards, and finds this thread or is found by it.)
  bool leave = interrupt && interrupt->load(std::memory_order_seq_cst);
  for (;;) {
    if (!leave) Arbiter::WaitIfEqual(word.address(), seen, ns);
    step = word.Resume(&seen, leave, false);
    if (step == Step::kMutex) [[unlikely]] step = under_mutex(leave ? HeldStep::kLeave : HeldStep::kResume, &seen, deadline);
    if (step == Step::kTaken) [[likely]] return SemaphoreWait::kSuccess;
    if (step == Step::kNothing) return SemaphoreWait::kTimeout;
    leave = interrupt && interrupt->load(std::memory_order_acquire);
    if (!infinite) {
      const int64_t left = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - Clock::now()).count();
      if (left <= 0) leave = true;
      ns = std::min(left, safety_ns);
    }
  }
}

}  // namespace rex::thread

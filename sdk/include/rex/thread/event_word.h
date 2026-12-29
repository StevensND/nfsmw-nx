/**
 * Port 1671 (host code round 2, 2026-12-27; ideas 7710 to 7716): an event's whole state in one atomic word, so that a set, a
 * reset, a wait on a signalled event and each end of a blocking wait are one atomic change each.
 *
 * Port 65's event (sdk/src/core/address_event_core.h) keeps its state in five fields under a std::mutex: a set or a reset
 * took the lock and gave it back (two exclusive pairs of 26 ns on the console), a wait that blocked did it twice. Here the
 * same machine is one 64-bit word:
 *   bits  0..31  gen: a blocked thread sleeps on it (svcWaitForAddress, "while equal"); changed whenever threads are released
 *   bit   32     the event is signalled
 *   bit   33     manual reset (never changes)
 *   bit   34     gone (closed too): the event is destroyed; the bits say what it left for the threads still blocked (port 1674)
 *   bit   35     closed, for good: the state lies in address_event_core.h's fields under the event's mutex, as before
 *   bits 36..49  threads blocked
 *   bits 50..63  of those, released by a set and not yet run (grants)
 * The rules are port 65's, one by one: a set of an auto-reset event that finds a thread blocked and not released yet releases
 * one (a grant) and leaves the event unsignalled; a set of a manual-reset event releases every thread blocked and leaves it
 * signalled; a released thread takes a grant first, then the signal, then its interrupt, then its timeout; it looks again
 * every 100 ms unwoken.
 *
 * Every change is one compare-and-swap of the word, also where the value stays as it was (a set of a signalled event, a
 * wait on a manual-reset one): the mutex put all operations on an event into one order that carried each thread's writes to
 * the next, and so does this. Only a look that finds nothing to take and goes to sleep, or asks for the state, just reads.
 *
 * Closed: what one word cannot do (a wait on several objects, which must see them all at one moment; the armed wait of
 * SignalObjectAndWait, the pulses and the strict grants of port 404, the pulse latch, an interrupted alertable wait) closes
 * the word once, under the mutex, and copies the state over; from then on every operation takes the mutex as before. The
 * closing changes gen and wakes the sleepers, which go on in the other form, still counted.
 *
 * Header only; tools/tests/event_word_test.cpp drives it with Windows' WaitOnAddress.
 */
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

#include <rex/hot_data.h>

#include <rex/thread/hand_over_numbers.h>  // port 1913

namespace rex::thread {

class alignas(64) EventWord {  // (a line of its own: the word is what several threads write)
 public:
  static constexpr uint64_t kSignal = 1ull << 32;
  static constexpr uint64_t kManual = 1ull << 33;
  static constexpr uint64_t kGone = 1ull << 34;
  static constexpr int kClosedBit = 35;
  static constexpr uint64_t kClosed = 1ull << kClosedBit;
  static constexpr uint64_t kBlockedOne = 1ull << 36;
  static constexpr uint64_t kGrantOne = 1ull << 50;
  static constexpr uint32_t kMostThreads = 0x3FFF;

  static constexpr uint32_t Gen(uint64_t s) { return uint32_t(s); }
  static constexpr uint32_t Blocked(uint64_t s) { return uint32_t(s >> 36) & kMostThreads; }
  static constexpr uint32_t Grants(uint64_t s) { return uint32_t(s >> 50); }

  EventWord(bool manual_reset, bool signalled, bool closed)
      : word_((manual_reset ? kManual : 0) | (signalled ? kSignal : 0) | (closed ? kClosed : 0)) {}
  EventWord(const EventWord&) = delete;
  EventWord& operator=(const EventWord&) = delete;

  // Lasting: its address stands where threads read it without telling anybody (rex/system/util/handle_words.h), so the
  // memory is never given back: the event closes the word when it goes.
  bool lasting() const { return lasting_.load(std::memory_order_acquire); }
  void MakeLasting() { lasting_.store(true, std::memory_order_release); }
  bool closed() const { return (word_.load(std::memory_order_relaxed) & kClosed) != 0; }
  // What the blocked threads sleep on. (AArch64 and x86 keep a number's low half first.)
  std::atomic<uint32_t>* address() { return reinterpret_cast<std::atomic<uint32_t>*>(&word_); }

  // The states after a step. (Pure; the test compares them with address_event_core.h's.)
  static constexpr uint64_t AfterTake(uint64_t s) { return s & kManual ? s : s & ~kSignal; }  // s is signalled
  static constexpr uint64_t AfterSet(uint64_t s, int32_t* wake) {
    *wake = 0;
    const uint32_t blocked = Blocked(s), grants = Grants(s);
    if (blocked <= grants) return s | kSignal;
    if (s & kManual) {
      *wake = -1;
      s = (s | kSignal) + uint64_t(blocked - grants) * kGrantOne;
    } else {
      *wake = 1;
      s += kGrantOne;
    }
    return NextGen(s);
  }

  // Each: false when the word is closed (nothing was done: take the mutex).
  // Set: *wake threads to wake at address() afterwards (0, 1, or -1: all).
  [[gnu::always_inline]] bool Set(int32_t* wake) {
#if defined(__aarch64__) && defined(__GNUC__) && !defined(REX_EVENT_WORD_PLAIN)
    // (nobody blocked and not closed, the usual case: everything from bit 35 up is 0)
    uint64_t next;
    uint32_t failed;
    asm goto(
        "1: ldaxr %x[next], [%[word]]\n"
        "   tst %x[next], #0xfffffff800000000\n"
        "   orr %x[next], %x[next], #0x100000000\n"
        "   b.ne %l[other]\n"
        "   stlxr %w[failed], %x[next], [%[word]]\n"
        "   cbnz %w[failed], 1b\n"
        : [next] "=&r"(next), [failed] "=&r"(failed)
        : [word] "r"(&word_)
        : "cc", "memory"
        : other);
    *wake = 0;
    return true;
  other:
#endif
    return SetSlow(wake);
  }
  // Port 1913 (idea 9521): Set where a thread is known to be blocked here, which Set's first try only finds out.
  bool SetWaited(int32_t* wake) { return SetSlow(wake); }
  [[gnu::always_inline]] bool Reset() {
#if defined(__aarch64__) && defined(__GNUC__) && !defined(REX_EVENT_WORD_PLAIN)
    uint64_t next;
    uint32_t failed;
    asm goto(
        "1: ldaxr %x[next], [%[word]]\n"
        "   tbnz %x[next], #35, %l[shut]\n"
        "   and %x[next], %x[next], #0xfffffffeffffffff\n"
        "   stlxr %w[failed], %x[next], [%[word]]\n"
        "   cbnz %w[failed], 1b\n"
        : [next] "=&r"(next), [failed] "=&r"(failed)
        : [word] "r"(&word_)
        : "memory"
        : shut);
    return true;
  shut:
    return false;
#else
    uint64_t s = word_.load(std::memory_order_relaxed);
    do {
      if (s & kClosed) return false;
    } while (!word_.compare_exchange_weak(s, s & ~kSignal, std::memory_order_seq_cst, std::memory_order_relaxed));
    return true;
#endif
  }
  // The signal, if there is one (and it is taken: an auto-reset event's). false: none, or closed; nothing was changed.
  [[gnu::always_inline]] bool TryTake() {
#if defined(__aarch64__) && defined(__GNUC__) && !defined(REX_EVENT_WORD_PLAIN)
    // (bit 33 moved to bit 32 is what the signal becomes: manual reset keeps it)
    uint64_t seen, next;
    uint32_t failed;
    asm goto(
        "1: ldaxr %x[seen], [%[word]]\n"
        "   tbz %x[seen], #32, %l[none]\n"
        "   tbnz %x[seen], #35, %l[none]\n"
        "   lsr %x[next], %x[seen], #33\n"
        "   bfi %x[seen], %x[next], #32, #1\n"
        "   stlxr %w[failed], %x[seen], [%[word]]\n"
        "   cbnz %w[failed], 1b\n"
        : [seen] "=&r"(seen), [next] "=&r"(next), [failed] "=&r"(failed)
        : [word] "r"(&word_)
        : "memory"
        : none);
    return true;
  none:
    return false;
#else
    uint64_t s = word_.load(std::memory_order_relaxed);
    do {
      if ((s & (kSignal | kClosed)) != kSignal) return false;
    } while (!word_.compare_exchange_weak(s, AfterTake(s), std::memory_order_seq_cst, std::memory_order_relaxed));
    return true;
#endif
  }

  enum class Step : uint8_t {
    kClosed,    // take the mutex (a thread that was counted as blocked still is)
    kTaken,     // the signal was there, and is taken
    kGranted,   // a set released this thread
    kNothing,   // Look: not signalled. Leave: no longer counted, nothing taken
    kBlocked,   // counted as blocked: sleep while the word's gen is *seen
  };
  // A wait of no time.
  Step Look() {
    uint64_t s = word_.load(std::memory_order_relaxed), next;
    do {
      if (s & kClosed) return Step::kClosed;
      next = s & kSignal ? AfterTake(s) : s;
    } while (!word_.compare_exchange_weak(s, next, std::memory_order_seq_cst, std::memory_order_relaxed));
    return s & kSignal ? Step::kTaken : Step::kNothing;
  }
  // The start of a wait: the signal, or this thread counted as blocked.
  [[gnu::always_inline]] Step Enter(uint32_t* seen) {
    uint64_t s = LoadPlain(word_), next;
    do {
      if (s & kClosed) [[unlikely]] return Step::kClosed;
      next = s & kSignal ? AfterTake(s) : s + kBlockedOne;
    } while (!word_.compare_exchange_weak(s, next, std::memory_order_seq_cst, std::memory_order_relaxed));
    *seen = Gen(s);
    return s & kSignal ? Step::kTaken : Step::kBlocked;
  }
  // A blocked thread that runs again: a grant, the signal, or on to sleep. `leave`: its time is over or it was interrupted;
  // then it is not counted afterwards, whatever it found. *seen: the gen it goes by (kBlocked: the one to sleep on).
  [[gnu::always_inline]] Step Resume(uint32_t* seen, bool leave) {
    uint64_t s = word_.load(std::memory_order_acquire), next;
    Step step;
    do {
      if (s & kClosed) [[unlikely]] return Step::kClosed;
      if (Grants(s) != 0) [[likely]] {
        next = s - kGrantOne - kBlockedOne;
        step = Step::kGranted;
      } else if (s & kSignal) {
        next = AfterTake(s) - kBlockedOne;
        step = Step::kTaken;
      } else if (leave) {
        next = s - kBlockedOne;
        step = Step::kNothing;
      } else {
        *seen = Gen(s);
        return Step::kBlocked;
      }
    } while (!word_.compare_exchange_weak(s, next, std::memory_order_seq_cst, std::memory_order_acquire));
    *seen = Gen(s);
    return step;
  }

  // Under the event's mutex: closed from now on. What the state was (kClosed set: it had been closed before). Whoever
  // sleeps here must be woken (all of them), once the caller has the state in its own fields and the mutex is free.
  uint64_t Close() {
    uint64_t s = word_.load(std::memory_order_relaxed);
    while (!(s & kClosed) &&
           !word_.compare_exchange_weak(s, NextGen(s) | kClosed, std::memory_order_seq_cst, std::memory_order_relaxed)) {
    }
    return s;
  }
  // The state, for whoever only asks (not closed).
  uint64_t State() const { return word_.load(std::memory_order_seq_cst); }

  // Port 1674 (rex/thread/unheld_wait.h): the object whose event this is, for a thread that waits here without a reference to
  // it. Set before the word is made lasting, read and cleared under WordOwners' mutex.
  void SetOwner(void* owner) { owner_ = owner; }
  void* owner() const { return owner_; }
  // Port 1913 (idea 9520): a critical section's numbers, when this is the event its threads sleep on (hand_over_numbers.h).
  HandOverNumbers& hand_over() { return hand_over_; }
  // The event is destroyed: closed, and what is left of it (the signal, the releases given and not yet taken) stays here for
  // the threads still counted as blocked. `was`: what Close() said; `signal`, `blocked`, `grants`: the event's own fields,
  // which are the state when the word had been closed before. True: there are such threads (wake them all).
  bool Bury(uint64_t was, bool signal, uint32_t blocked, uint32_t grants) {
    uint64_t s = word_.load(std::memory_order_relaxed);
    if (was & kClosed)
      s = (s & (kManual | 0xFFFFFFFFu)) | (signal ? kSignal : 0) | uint64_t(blocked) * kBlockedOne | uint64_t(grants) * kGrantOne;
    word_.store(s | kClosed | kGone, std::memory_order_seq_cst);  // (closed: nobody else writes it)
    return Blocked(s) != 0;
  }
  bool gone() const { return (word_.load(std::memory_order_acquire) & kGone) != 0; }
  // A thread counted as blocked when the event went: a release given before that, or the signal it was left with. false:
  // there is nothing for it, and nobody can set the event any more.
  bool TakeFromGone() {
    uint64_t s = word_.load(std::memory_order_acquire), next;
    do {
      if (Grants(s) != 0)
        next = s - kGrantOne - kBlockedOne;
      else if (s & kSignal)
        next = AfterTake(s) - kBlockedOne;
      else
        return false;
    } while (!word_.compare_exchange_weak(s, next, std::memory_order_seq_cst, std::memory_order_acquire));
    return true;
  }

 private:
  static constexpr uint64_t NextGen(uint64_t s) { return (s & ~uint64_t(0xFFFFFFFFu)) | uint32_t(uint32_t(s) + 1u); }
  [[gnu::noinline]] bool SetSlow(int32_t* wake) {
    uint64_t s = word_.load(std::memory_order_relaxed), next;
    do {
      if (s & kClosed) return false;
      next = AfterSet(s, wake);
    } while (!word_.compare_exchange_weak(s, next, std::memory_order_seq_cst, std::memory_order_relaxed));
    return true;
  }

  std::atomic<uint64_t> word_;
  std::atomic<bool> lasting_{false};
  void* owner_ = nullptr;  // port 1674
  HandOverNumbers hand_over_;  // port 1913 (in what the line had left)
};
static_assert(sizeof(EventWord) == 64);

// A wait on an open word until it is released, interrupted or over: timeout (more than none; max(): no end) from now on.
// *deadline: when it is over, for the caller to go on by. `interrupt` as in PosixCondition<Event>.
// kClosed: *start has the mark this thread began waiting at and it is counted as blocked (*counted), or neither.
// `late`: set when the grant it took was made before it began to wait (port 405's count).
enum class OpenWaitResult : uint8_t { kSuccess, kTimeout, kClosed };
template <typename Arbiter, typename Clock = std::chrono::steady_clock>
[[gnu::always_inline]] inline OpenWaitResult WaitOnOpenWord(EventWord& word, const std::atomic<bool>* interrupt,
                                                            std::chrono::milliseconds timeout,
                                                            typename Clock::time_point* deadline, int64_t safety_ns,
                                                            uint32_t* start, bool* counted, bool* late) {
  using Step = EventWord::Step;
  uint32_t seen;
  *counted = false;
  Step step = word.Enter(&seen);
  if (step != Step::kBlocked) [[unlikely]] return step == Step::kTaken ? OpenWaitResult::kSuccess : OpenWaitResult::kClosed;
  *start = seen;
  // (Idea 7714: the clock is read once before the sleep, not three times: the first sleep is as long as the timeout itself.)
  const bool infinite = timeout == std::chrono::milliseconds::max();
  int64_t ns = safety_ns;
  if (!infinite) [[unlikely]] {
    *deadline = Clock::now() + timeout;
    if (timeout < std::chrono::nanoseconds(safety_ns)) ns = std::chrono::nanoseconds(timeout).count();
  }
  // (Counted first, then the flag: whoever raises it closes the word afterwards, and finds this thread or is found by it.)
  bool leave = interrupt && interrupt->load(std::memory_order_seq_cst);
  while (!leave) {
    Arbiter::WaitIfEqual(word.address(), seen, ns);
    step = word.Resume(&seen, false);
    if (step != Step::kBlocked) [[likely]] break;
    leave = interrupt && interrupt->load(std::memory_order_acquire);
    if (!infinite) {
      const int64_t left = std::chrono::duration_cast<std::chrono::nanoseconds>(*deadline - Clock::now()).count();
      if (left <= 0) leave = true;
      ns = left < safety_ns ? left : safety_ns;
    }
  }
  if (leave) [[unlikely]] step = word.Resume(&seen, true);
  switch (step) {
    case Step::kGranted:
      *late = seen == *start;  // (gen changes with every grant)
      return OpenWaitResult::kSuccess;
    case Step::kTaken:
      return OpenWaitResult::kSuccess;
    case Step::kClosed:
      *counted = true;
      return OpenWaitResult::kClosed;
    default:
      return OpenWaitResult::kTimeout;
  }
}

}  // namespace rex::thread

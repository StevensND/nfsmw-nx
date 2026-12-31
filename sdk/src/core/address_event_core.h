/**
 * sasrt-nx (2026-11-10, thread_event_address_wait).
 *
 * The blocking part of an event (PosixCondition<Event>, threading_posix.cpp) as an address wait instead of the
 * mutex's condition variable. On Horizon a condition variable's wake gives the woken thread the mutex at once
 * (svcSignalProcessWideKey takes the mutex tag for it) although the thread may not run for a while: with cores 0-2
 * busy a woken guest thread (priority 0x3B) waits for its core. A thread setting the same event meanwhile blocks on
 * the mutex behind a thread that does not run: the handheld race (run P1) had the game's main thread in
 * pthread_mutex_lock at PosixEvent::Set+0x20 (the event's own mutex) for 5.5 % of its samples, ~2.3 ms a frame.
 * Here a blocked thread sleeps on a 32-bit word (svcWaitForAddress, "wait if equal") and takes the event's mutex only
 * once it runs again; the setter changes the word under the mutex and wakes the address after releasing it.
 *
 * The 360's semantics, which the condition variable kept only because the second Set waited for the first waiter:
 * a Set of an auto-reset event that finds a thread blocked releases one blocked thread (a grant) and leaves the event
 * unsignalled; a manual-reset Set releases every thread blocked at that moment (so a Reset right after, or Pulse,
 * cannot strand them) and leaves it signalled. A blocked thread that runs again takes a grant first, then the signal,
 * then an interrupt (an alertable wait's queued callback), then its timeout. blocked and grants are guarded by the
 * owner's mutex; the word (gen) changes only under it, so a thread that read it there and then sleeps "while equal"
 * cannot miss a change. Blocked threads re-check every safety_ns even unwoken (a net; a re-check that finds itself
 * released without a wake is counted).
 *
 * Header only, templated on the arbiter (Horizon's svcWaitForAddress / svcSignalToAddress on the console; the host
 * test tools/test_address_event.cpp runs the same code with WaitOnAddress).
 */
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace rex::thread::detail {

enum class AddressWaitResult { kSignaled, kGranted, kInterrupted, kTimeout };

template <typename Arbiter>
class AddressEventCore {
 public:
  // Port 404 (2026-11-30; thread_event_pulse_exact, off): strict grants. Without it a released
  // thread that runs takes any grant left (a grant is a count): a thread that started waiting after a Set, and wakes
  // before the thread the Set released (the 100 ms re-check, a spurious return), takes that thread's release and the
  // other sleeps on (tools/tests/pulse_event_test.cpp's ping-pong: both threads parked for ever). Strict, a thread
  // takes only a grant made after it started waiting (the newest grant's mark against its own; a thread waiting
  // before the newest grant is a thread it could release), and a grant with more than one thread blocked wakes them
  // all (Horizon wakes the highest priority sleeper of an address, which may not be one it is for). Counts, not a
  // queue: of the threads that were waiting, which one is released is not first-come.
  // Port 997 (thread_signal_wait_exact): or under the owner's mutex at any time. Every wait notes its start mark and every
  // grant its own whether strict or not, and without strict grants a grant taken by a late thread only leaves more threads
  // that waited before the newest grant than there are grants: whoever a grant left is for can still take it.
  void SetStrict(bool on) { strict_ = on; }

  // Port 1671 (rex/thread/event_word.h): under the owner's mutex, the state an open word had when it was closed. There gen
  // changes with a grant and with nothing else, so it is the newest grant's too. The threads blocked go on in Block, `resume`.
  void Adopt(uint32_t gen, uint32_t blocked, uint32_t grants) {
    gen_.store(gen, std::memory_order_relaxed);
    last_grant_gen_ = gen;
    blocked_ += blocked;
    grants_ += grants;
  }

  // Under the owner's mutex: a Set. Returns the threads to wake once the mutex is released (0, 1, or -1 for all).
  int32_t SetLocked(bool manual_reset, bool& signal) {
    int32_t wake = 0;
    if (manual_reset) {
      __atomic_store_n(&signal, true, __ATOMIC_SEQ_CST);  // port 400 (sleeping-dogs-nx): ordered with the waiter's check
      if (blocked_ > grants_) {
        grants_ = blocked_;
        wake = -1;
      }
    } else if (blocked_ > grants_) {
      ++grants_;  // released directly: the event stays unsignalled
      wake = 1;
    } else {
      __atomic_store_n(&signal, true, __ATOMIC_SEQ_CST);  // port 400 (sleeping-dogs-nx): ordered with the waiter's check
    }
    if (wake) {
      Bump();
      wake = NoteGrantLocked(wake);
    }
    return wake;
  }

  // Under the owner's mutex: an alertable waiter's callback was queued. Every blocked thread re-checks.
  int32_t InterruptLocked() {
    if (!blocked_) return 0;
    Bump();
    return -1;
  }

  void Wake(int32_t count) { Arbiter::Wake(&gen_, count); }

  // Port 404 (2026-11-30; tekken6-nx's exact PulseEvent, thread_event_pulse_exact; under the owner's mutex): a pulse
  // releases what a Set would (a manual-reset pulse every thread blocked or armed now, an auto-reset one a single
  // thread) and leaves the signal as it was; with nobody blocked that is not released already it does nothing (the
  // 360 drops a pulse nobody waits for). Returns the threads to wake once the mutex is released.
  int32_t PulseLocked(bool manual_reset) {
    if (blocked_ <= grants_) return 0;
    int32_t wake;
    if (manual_reset) {
      grants_ = blocked_;
      wake = -1;
    } else {
      ++grants_;
      wake = 1;
    }
    Bump();
    return NoteGrantLocked(wake);
  }

  // Port 404, SignalObjectAndWait (under the owner's mutex; with strict grants): the thread counts as blocked before
  // it signals the other object, so a Set or a pulse that lands before it blocks still releases it (a grant). Returns
  // its mark (armed_gen). An armed thread then either reaches its wait (TakeGrantLocked first; then LeaveLocked, or
  // Block(..., counted = true, armed_gen)) or does not wait at all (DisarmLocked). grants_ <= blocked_ throughout.
  uint32_t ArmLocked() {
    ++blocked_;
    return gen_.load(std::memory_order_relaxed);
  }
  // An armed thread at its wait: takes a grant made since its arm, when one is left.
  bool TakeGrantLocked(uint32_t armed_gen) {
    if (!grants_ || !GrantForLocked(armed_gen, true)) return false;
    --grants_;
    --blocked_;
    return true;
  }
  // An armed thread whose wait ends without blocking, after TakeGrantLocked found nothing for it (the grants left are
  // other blocked threads').
  void LeaveLocked() { --blocked_; }
  // Port 997: an armed thread whose Block just ended with its timeout or an interrupt, before the lock is released: it
  // waits on (an alertable wait's next slice), so it is counted again, with the mark it had. Nothing can have come between.
  void RearmLocked() { ++blocked_; }
  // An armed thread that does not wait (its signal failed, or a user callback ran first) stops counting as blocked.
  // A grant it could have taken goes on: an auto-reset one becomes the signal (any waiter may take it; the blocked
  // ones are woken to look), a manual-reset one is dropped (every thread it was for has its own). Returns true when
  // the signal was set (the caller tells WaitMultiple callers) and the threads to wake in `wake`.
  bool DisarmLocked(bool manual_reset, bool& signal, uint32_t armed_gen, int32_t* wake) {
    *wake = 0;
    --blocked_;
    bool pass_on = false;
    if (grants_ && GrantForLocked(armed_gen, true)) {
      --grants_;
      pass_on = true;
    } else if (grants_ > blocked_) {  // a net: never more grants than blocked threads
      --grants_;
      pass_on = true;
    }
    if (!pass_on || manual_reset) return false;
    __atomic_store_n(&signal, true, __ATOMIC_SEQ_CST);
    if (blocked_) {
      Bump();
      *wake = -1;
    }
    return true;
  }

  // With the owner's mutex held (lock), the event found unsignalled, the interrupt not raised and the timeout not
  // over: blocks until released. Returns with the lock held again. kSignaled: the caller consumes the signal (an
  // auto-reset event's post_execution); kGranted: nothing to consume. `counted` (port 404): the thread is armed
  // (ArmLocked, its mark armed_gen) and counted already, and TakeGrantLocked found nothing for it in the same hold of
  // the lock. With strict grants it takes only a grant made after it started waiting (its arm, or here).
  // `late_grant` (port 405, optional): set when the grant it returns with was made before this thread began waiting
  // (possible only without strict grants: the case thread_event_pulse_exact fixes; the census counts it).
  // `resume` (port 1671): the thread was asleep elsewhere and has just been woken: it looks before it sleeps.
  template <typename Lock, typename Clock = std::chrono::steady_clock>
  [[gnu::always_inline]] AddressWaitResult Block(Lock& lock, const bool& signal, const std::atomic<bool>* interrupt, bool infinite,
                          typename Clock::time_point deadline, int64_t safety_ns, bool counted = false,
                          uint32_t armed_gen = 0, bool* late_grant = nullptr, bool resume = false) {
    if (!counted) ++blocked_;
    const uint32_t start = counted ? armed_gen : gen_.load(std::memory_order_relaxed);
    for (;;) {
      const uint32_t seen = gen_.load(std::memory_order_relaxed);
      bool woken = true;
      if (!resume) [[likely]] {
        lock.unlock();
        int64_t ns = safety_ns;
        if (!infinite) {
          const auto now = Clock::now();
          const int64_t left =
              now >= deadline ? 0 : std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count();
          if (left < ns) ns = left;
        }
        woken = Arbiter::WaitIfEqual(&gen_, seen, ns);
        lock.lock();
      }
      resume = false;
      if (grants_ && GrantForLocked(start, strict_)) {
        if (late_grant) *late_grant = !GrantForLocked(start, true);  // port 405
        --grants_;
        --blocked_;
        if (!woken && gen_.load(std::memory_order_relaxed) == seen) NoteSafety();
        return AddressWaitResult::kGranted;
      }
      if (signal) {
        --blocked_;
        if (!woken && gen_.load(std::memory_order_relaxed) == seen) NoteSafety();
        return AddressWaitResult::kSignaled;
      }
      if (interrupt && interrupt->load(std::memory_order_acquire)) {
        --blocked_;
        return AddressWaitResult::kInterrupted;
      }
      if (!infinite && Clock::now() >= deadline) {
        --blocked_;
        return AddressWaitResult::kTimeout;
      }
    }
  }

  // For tests and the profiler: under the owner's mutex.
  uint32_t blocked_locked() const { return blocked_; }
  uint32_t grants_locked() const { return grants_; }
  static uint64_t safety_releases() { return safety_releases_.load(std::memory_order_relaxed); }

 private:
  // Port 1464 (host code round, 2026-12-27; idea 6643): gen_ changes only under the owner's mutex, so a load and a store do (it
  // was an exclusive pair); Block's readers and the kernel's compare see the old or the new value, as before.
  void Bump() { gen_.store(gen_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }
  static void NoteSafety() { safety_releases_.fetch_add(1, std::memory_order_relaxed); }
  // Port 404: a grant was made (gen_ bumped). Strict, with more than one thread blocked every one is woken.
  int32_t NoteGrantLocked(int32_t wake) {
    last_grant_gen_ = gen_.load(std::memory_order_relaxed);
    if (strict_ && wake == 1 && blocked_ > 1) return -1;
    return wake;
  }
  // Port 404: a grant is for a thread that started waiting at mark `start` when the newest grant came after it.
  // `strict` false: any grant left is (the base's rule).
  bool GrantForLocked(uint32_t start, bool strict) const {
    return !strict || static_cast<int32_t>(last_grant_gen_ - start) > 0;
  }

  std::atomic<uint32_t> gen_{0};  // the address the blocked threads sleep on; changed under the owner's mutex
  uint32_t blocked_ = 0;          // threads inside Block
  uint32_t grants_ = 0;           // of those, released by a Set and not yet run (always <= blocked_)
  uint32_t last_grant_gen_ = 0;   // port 404: gen_ as of the newest grant
  bool strict_ = false;           // port 404: SetStrict
  static inline std::atomic<uint64_t> safety_releases_{0};
};

}  // namespace rex::thread::detail

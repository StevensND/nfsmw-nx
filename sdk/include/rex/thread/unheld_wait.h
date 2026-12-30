/**
 * Port 1674 (host code round 2, 2026-12-27; ideas 7750 to 7757): a wait that blocks on an event's word (rex/thread/event_word.h)
 * by a thread that holds no reference to the event.
 *
 * A wait took a reference to the object first (two to four atomic changes, and the kernel's global region for an object in the
 * game's memory) so that the event could not go while a thread slept in it. The word itself never goes (handle_words.h only
 * names lasting words), so the thread may sleep on the word alone. What is left is the two ways a word ends:
 *  - closed (a wait on several objects, an interrupted wait: event_word.h): the state is the event's from then on, and the
 *    thread, still counted as blocked, goes on there. For that it needs the event: it asks the word for its owner and takes a
 *    reference now.
 *  - gone: the event was destroyed. SetEvent followed by CloseHandle is common, and the thread the set released may not have
 *    run yet: the word keeps what was given (EventWord::Bury). With nothing left for it a thread waits its time out, or for
 *    ever, as it did in an event that nobody could name any more.
 * The owner is read, and cleared by its destructor, under one mutex, taken only at those two ends: while it is held an owner
 * that is on its way out cannot get on, so the count may be looked at, and one that is 0 stays 0.
 *
 * Header only; tools/tests/event_word_test.cpp drives it.
 */
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>

#include <rex/thread/event_word.h>
#include <rex/thread/semaphore_word.h>

namespace rex::thread {

struct WordOwners {
  // In the owner's destructor, first of all: `destroy` ends the event (whose word is buried by it).
  template <typename Word, typename Destroy>
  static void Leave(Word& word, Destroy destroy) {
    std::lock_guard<std::mutex> lock(mutex_);
    word.SetOwner(nullptr);  // (first: a word that is not lasting goes with the event)
    destroy();
  }
  // The owner, with a reference taken (TryRetain), or null: it is gone, and the word is buried.
  template <typename Owner, typename Word>
  static Owner* Retain(Word& word) {
    for (;;) {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        Owner* const owner = static_cast<Owner*>(word.owner());
        if (!owner || owner->TryRetain()) return owner;
      }
      // (its last reference has just been given back: it is on its way to Leave. A sleep, so that a thread of lower
      // priority on this core gets there.)
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
  }

 private:
  static inline std::mutex mutex_;
};

enum class UnheldWait : uint8_t { kNothingDone, kSuccess, kTimeout };

// Waits on `word`, which is lasting, for `timeout` (more than none; max(): no end). kNothingDone: it was closed already.
// go_on(owner, start, infinite, deadline): the rest of the wait in the closed event (true: released); *late as in WaitOnOpenWord.
template <typename Arbiter, typename Owner, typename GoOn>
[[gnu::always_inline]] inline UnheldWait WaitUnheld(EventWord& word, std::chrono::milliseconds timeout, int64_t safety_ns, GoOn go_on,
                                                    bool* late) {
  auto deadline = std::chrono::steady_clock::time_point::max();
  uint32_t start = 0;
  bool counted = false;
  const OpenWaitResult result =
      WaitOnOpenWord<Arbiter>(word, nullptr, timeout, &deadline, safety_ns, &start, &counted, late);
  if (result == OpenWaitResult::kSuccess) [[likely]] return UnheldWait::kSuccess;
  if (result == OpenWaitResult::kTimeout) return UnheldWait::kTimeout;
  if (!counted) return UnheldWait::kNothingDone;
  const bool infinite = timeout == std::chrono::milliseconds::max();
  return [&]() __attribute__((noinline, cold)) {
    if (Owner* const owner = WordOwners::Retain<Owner>(word)) {
      const bool released = go_on(*owner, start, infinite, deadline);
      owner->Release();
      return released ? UnheldWait::kSuccess : UnheldWait::kTimeout;
    }
    if (word.TakeFromGone()) return UnheldWait::kSuccess;
    for (;;) {
      int64_t ns = safety_ns;
      if (!infinite) {
        const int64_t left =
            std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) return UnheldWait::kTimeout;
        if (left < ns) ns = left;
      }
      Arbiter::WaitIfEqual(word.address(), EventWord::Gen(word.State()), ns);
    }
  }();
}

// Port 1677 (idea 7784): the same on a semaphore's word, which is lasting. It has no closed form; its object is asked for only while
// a wait on several objects has the say over the units (which holds a reference to it, so it is there). A semaphore that went
// leaves its count in the word for the threads still blocked; with nothing left for them they wait their time out.
// held(owner, step, seen, deadline): Semaphore::StepUnderMutex.
template <typename Arbiter, typename Owner, typename Held>
[[gnu::always_inline]] inline UnheldWait WaitUnheld(SemaphoreWord& word, std::chrono::milliseconds timeout, int64_t safety_ns, Held held) {
  const SemaphoreWait result = WaitOnSemaphoreWord<Arbiter>(
      word, nullptr, timeout, safety_ns,
      [&](HeldStep at, uint32_t* seen, std::chrono::steady_clock::time_point deadline) __attribute__((noinline, cold)) {
        if (Owner* const owner = WordOwners::Retain<Owner>(word)) {
          const SemaphoreStep step = held(*owner, at, seen, deadline);
          owner->Release();
          return step;
        }
        return at == HeldStep::kEnter ? SemaphoreStep::kRefused : word.Resume(seen, at == HeldStep::kLeave, false);
      });
  return result == SemaphoreWait::kSuccess ? UnheldWait::kSuccess
         : result == SemaphoreWait::kTimeout ? UnheldWait::kTimeout
                                             : UnheldWait::kNothingDone;
}

}  // namespace rex::thread

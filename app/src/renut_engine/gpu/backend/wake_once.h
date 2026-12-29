// Port 1177 (mf2_nx, MasaGratoR, 2026-12-26: its mf2_renut_wake_apart): one kernel wake for one sleep of the render thread.
//
// The render thread says it is going to sleep (waiting), looks at the ring once more and sleeps; a push publishes its item,
// then reads waiting, and wakes it when set. The flag was cleared only by the render thread once it ran again, tens of
// microseconds after the signal, and until then every push that asks (past the wake batch: every one) made another
// svcSignalToAddress, on the game's thread. Now the push that wakes also takes the flag (an exchange): the pushes behind
// it find it clear and go on.
//
// Why no wake is lost. All of these are sequentially consistent (a relaxed publish has a full fence behind it), so they
// have one order. The sleeper, before EVERY sleep: reads the wake word (W), sets waiting (T), looks at the ring (L), sleeps
// while the word is W. A push: publishes (P), reads waiting (R). It does not wake only if R read clear, that is
//   - from before T (the sleeper's own clear, or an exchange before T): then P < R < T < L, and the look sees the item;
//   - from another push's exchange X after T: X's word++ comes after X, so after W: the sleep on W ends at once, or is ended by
//     the signal behind the word++, and the sleeper starts over with a new T and L.
// The word must be read before T: read after it, it can hold X's word++ already while the look came before P, and the sleep
// that follows has nobody left to end it (tools/tests/wake_once_test.py finds that order). With a condition variable the
// mutex stands in for the word: T and L under it, X's notify after it was taken once.
//
// The sleeper sets waiting before every sleep whatever the key says, so the key (and its A/B) may change while it sleeps.
#pragma once

#include <atomic>
#include <cstdint>
#if defined(__SWITCH__)
extern "C" bool RexSwitchWaitIfEqual(volatile uint32_t *word, uint32_t value, int64_t ns);  // sdk/src/core/threading_switch.cpp
extern "C" void RexSwitchWakeAddress(volatile uint32_t *word, int32_t count);
#else
#include <condition_variable>
#include <mutex>
#endif

namespace renut::gpu::render_thread {

// Port 1658 (host code round 2, 2026-12-27): a word to sleep on, with the kernel's own look at it before the sleep: no mutex on either side, and on
// the console one system call a sleep and one a wake. A sleep may end for nothing: who sleeps looks again, in a loop that reads the word first.
class WakeWord {
public:
  uint32_t Read() const { return word_.load(std::memory_order_seq_cst); }
  std::atomic<uint32_t> &Word() { return word_; }
#if defined(__SWITCH__)
  static_assert(sizeof(std::atomic<uint32_t>) == sizeof(uint32_t));
  void Sleep(uint32_t was) { RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t *>(&word_), was, -1); }  // until a wake, if the word is 'was' still
  void Wake(bool all) {
    word_.fetch_add(1, std::memory_order_seq_cst);
    RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t *>(&word_), all ? -1 : 1);
  }

private:
#else
  void Sleep(uint32_t was) {
    std::unique_lock lock(mutex_);
    if (word_.load(std::memory_order_seq_cst) == was)
      cv_.wait(lock);
  }
  void Wake(bool all) {
    word_.fetch_add(1, std::memory_order_seq_cst);
    { std::lock_guard lock(mutex_); }  // (not between a sleeper's look at the word and its sleep)
    if (all)
      cv_.notify_all();
    else
      cv_.notify_one();
  }

private:
  std::mutex mutex_;
  std::condition_variable cv_;
#endif
  std::atomic<uint32_t> word_{0};
};

// The sleeper's side with an address wait: returns when 'ready' does. 'sleep(w)' sleeps while the word is w (or shorter).
template <typename Ready, typename Sleep>
inline void SleepOnWord(std::atomic<bool> &waiting, std::atomic<uint32_t> &word, Ready &&ready, Sleep &&sleep) {
  for (;;) {
    const uint32_t w = word.load(std::memory_order_seq_cst);
    waiting.store(true, std::memory_order_seq_cst);
    if (ready())
      return;
    sleep(w);
    if (ready())  // port 1650: looked at first after a sleep. The waker has taken the flag, and set again it had the next push wake a thread that runs
      return;
  }
}

// With a condition variable, its mutex held: 'sleep' waits on it (letting go of the mutex), with or without a time limit.
template <typename Ready, typename Sleep>
inline void SleepOnCondition(std::atomic<bool> &waiting, Ready &&ready, Sleep &&sleep) {
  for (;;) {
    waiting.store(true, std::memory_order_seq_cst);
    if (ready())
      return;
    sleep();
    if (ready())  // (port 1650: as above)
      return;
  }
}

// A push that has published, read waiting as set and wants the sleeper awake: whether it is the one to wake it.
inline bool TakeWake(std::atomic<bool> &waiting, bool once) {
  return !once || waiting.exchange(false, std::memory_order_seq_cst);
}

}  // namespace renut::gpu::render_thread

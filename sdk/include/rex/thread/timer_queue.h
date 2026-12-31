/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>

// This is a platform independent implementation of a timer queue similar to
// Windows CreateTimerQueueTimer with WT_EXECUTEINTIMERTHREAD.

namespace rex::thread {

class TimerQueue;

struct TimerQueueWaitItem {
  using clock = std::chrono::steady_clock;

  TimerQueueWaitItem(std::function<void(void*)> callback, void* userdata, TimerQueue* parent_queue,
                     clock::time_point due, clock::duration interval)
      : callback_(std::move(callback)),
        userdata_(userdata),
        parent_queue_(parent_queue),
        due_(due),
        interval_(interval),
        state_(State::kIdle) {}

  // Cancel the pending wait item. No callbacks will be running after this call.
  // The function blocks if a callback is running and returns only after the
  // callback has finished (except when called from the corresponding callback
  // itself, where it will mark the wait item for disarmament and return
  // immediately). Deadlocks are possible when a lock is held during disamament
  // and the corresponding callback is running concurrently, trying to acquire
  // said lock.
  void Disarm();

  friend TimerQueue;

 private:
  enum class State : uint_least8_t {
    kIdle = 0,                // Waiting for the due time
    kInCallback,              // Callback is being executed
    kInCallbackSelfDisarmed,  // Callback is being executed and disarmed itself
    kDisarmed                 // Disarmed, waiting for destruction
  };
  static_assert(std::atomic<State>::is_always_lock_free);

  std::function<void(void*)> callback_;
  void* userdata_;
  TimerQueue* parent_queue_;
  clock::time_point due_;
  clock::duration interval_;  // zero if not recurring
  std::atomic<State> state_;
  // Port 1465: the queue's (timer_queue.cpp).
  void LeaveCallback(State state);
  std::atomic<bool> waited_for_{false};  // Disarm waits, or has waited, for a callback's end
  TimerQueueWaitItem* next_ = nullptr;
  std::shared_ptr<TimerQueueWaitItem> queued_;  // itself, from QueueTimer until it is out of the queue
};

std::weak_ptr<TimerQueueWaitItem> QueueTimerOnce(std::function<void(void*)> callback,
                                                 void* userdata,
                                                 TimerQueueWaitItem::clock::time_point due);

// Callback is first executed at due, then again repeatedly after interval
// passes (unless interval == 0). The first callback will be scheduled at
// `max(now - interval, due)` to mitigate callback flooding.
std::weak_ptr<TimerQueueWaitItem> QueueTimerRecurring(std::function<void(void*)> callback,
                                                      void* userdata,
                                                      TimerQueueWaitItem::clock::time_point due,
                                                      TimerQueueWaitItem::clock::duration interval);

// Port 1673 (host code round 2, 2026-12-27; ideas 7740 to 7743): one function called at one steady interval on a thread of its own:
// the kernel's millisecond (KeTimeStampBundle), the only timer most games have, which was a thousand wake-ups a second of the
// timer queue's thread on the game's cores with all that a general timer needs (0.14 ms a frame). Here a call is a sleep, a
// look at the counter and the function; and with the system core granted (four cores) it is there, not on the game's.
// The calls keep to the interval: a late one does not move the next; more than a second behind (the console slept), they
// go on from now, as the timer queue's.
class IntervalThread {
 public:
  // nullptr: not on this platform, switched off (switch_interval_thread) or no thread to be had: use a timer.
  static std::unique_ptr<IntervalThread> Start(std::chrono::milliseconds interval, void (*call)(void*), void* arg);
  // The function is not running and is not called again once this has returned.
  virtual ~IntervalThread() = default;
};

}  // namespace rex::thread

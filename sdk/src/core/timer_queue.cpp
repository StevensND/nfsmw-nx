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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

#include <rex/assert.h>
#include <rex/thread.h>
#include <rex/thread/timer_queue.h>
#include <rex/cvar.h>

#if REX_PLATFORM_SWITCH
#include "threading_switch.h"
#endif

#include "wake_point.h"  // port 1465

#if defined(__SWITCH__)
#include <rex/cvar.h>

#include <switch.h>

#include "interval_steps.h"  // port 1673
#include "threading_switch.h"

extern "C" void RexSwitchPerfSetThreadName(uint32_t handle, const char* name) __attribute__((weak));  // sdk/src/ui/switch_perf.cpp

// Port 1002 (nfsmw-nx, StevensND, 2026-12-26; timing only): see TimerQueue::FollowPriorityKey.
REXCVAR_DEFINE_INT32(switch_timer_thread_priority, 0x2C, "Threading",
                     "Switch (nfsmw-nx; timing only): the host priority (Horizon's: lower is higher; 0x2C-0x3B) of the thread "
                     "that fires the timers (guest timers, the kernel's own). It runs in turn with the game threads at 0x3B: "
                     "with all cores busy nfsmw-nx's ~1,200 timers a second fired 2-5 ms late, up to 98 ms; at 0x2C on time, "
                     "for 1.5 % of a core. 0 = as before: a timer's callback then runs before any game thread, and one that "
                     "takes long would hold the game up; a console run first")
    .range(0, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(switch_interval_thread, true, "Threading",
                    "Port 1673 (Switch; timing only): the kernel's millisecond tick (KeTimeStampBundle) on a small thread of its "
                    "own, on the system core when that is granted, at 0x2C there; without it on the game's cores at the timer "
                    "thread's priority, as before. false: a timer of the timer thread's")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#endif

namespace rex::thread {

using WaitItem = TimerQueueWaitItem;

// Timers are handed to a single dispatch thread, which sleeps until a new timer arrives or the earliest pending one is due. It
// does not wake up while there is nothing to do.
//
// This used to be a disruptorplus ring buffer with a spin-wait strategy, which
// kept yielding and sleeping for 1 ms in a loop even with no timer queued: in
// the order of a thousand wake-ups per second competing with the guest, which
// matters on machines with few cores.
//
// Port 1465 (host code round, 2026-12-27; ideas 6644, 6645): the kernel's time stamp alone ticks once a millisecond, and one
// tick took a std::condition_variable_any with a stop token (two mutexes, a callback registered with the token and taken out
// again, the steady clock turned into the system's and back), a list of shared pointers with a node allocated and freed at
// every repeat, and two sorts and merges of lists that hold one or two items. Now the items are the list's nodes and keep
// themselves alive while they are queued (queued_), new ones are pushed without a lock, and the thread sleeps on a WakePoint.
// The same timers fire in the same order: sorted by time; of two at the same time the one queued before, except that of those
// taken over at once (new ones, repeating ones) the last comes first.
class TimerQueue {
 public:
  using clock = WaitItem::clock;
  static_assert(clock::is_steady);

 public:
  TimerQueue() : dispatch_thread_([this] { TimerThreadMain(); }) {}

  ~TimerQueue() {
    // Wakes the dispatch thread out of its wait and joins it before the members it uses are destroyed.
    stopping_.store(true, std::memory_order_release);
    wake_.Poke();
    dispatch_thread_.join();
    Drop(queue_);
    Drop(pending_.load(std::memory_order_acquire));
  }

  void TimerThreadMain() {
    set_current_thread_name("rex::thread::TimerQueue");

    while (!stopping_.load(std::memory_order_acquire)) {
      FollowPriorityKey();
      // Wait for new wait items or for the earliest one to be due, then take the new ones over.
      if (pending_.load(std::memory_order_relaxed) == nullptr) {
        wake_.ParkUntil(queue_ ? queue_->due_ : clock::time_point::max(), [this] {
          return pending_.load(std::memory_order_acquire) != nullptr || stopping_.load(std::memory_order_acquire);
        });
      }
      InsertAll(pending_.exchange(nullptr, std::memory_order_acquire));

      // Invoke the callbacks that are due. (Repeating items go back into the list after that: none fires twice in a row
      // before new ones are looked at.)
      WaitItem* again = nullptr;
      auto now = clock::now();
      while (queue_ && queue_->due_ <= now) {
        WaitItem* const item = queue_;
        queue_ = item->next_;
        if (Fire(*item, now)) {
          item->next_ = again;
          again = item;
        } else {
          item->queued_.reset();  // (its last owner, often)
        }
      }
      InsertAll(again);
    }
  }

  std::weak_ptr<WaitItem> QueueTimer(std::shared_ptr<WaitItem> wait_item) {
    auto wait_item_weak = std::weak_ptr<WaitItem>(wait_item);
    WaitItem* const item = wait_item.get();

    // Mitigate callback flooding
    item->due_ = std::max(clock::now() - item->interval_, item->due_);

    item->queued_ = std::move(wait_item);
    WaitItem* head = pending_.load(std::memory_order_relaxed);
    do {
      item->next_ = head;
    } while (!pending_.compare_exchange_weak(head, item, std::memory_order_release, std::memory_order_relaxed));
    wake_.Poke();

    return wait_item_weak;
  }

  std::thread::id dispatch_thread_id() const { return dispatch_thread_.get_id(); }

 private:
  // Port 1002 (switch_timer_thread_priority): on this thread itself, before each wait. It starts in this file's static
  // initialisation, before the settings are read, so a key read once at its start would never be the toml's (and
  // switch_thread_priorities, applied when a thread takes its name, never reaches it).
  static void FollowPriorityKey() {
#if defined(__SWITCH__)
    static int32_t applied = 0;  // this thread only
    const int32_t wanted = REXCVAR_GET(switch_timer_thread_priority);
    if (wanted == applied || wanted < 0x2C || wanted > 0x3B) return;
    applied = wanted;  // (refused: not asked for again)
    (void)RexSwitchSetCurrentThreadPriorityOk(wanted);
#endif
  }

  // The items of a list, one after the other, into queue_: each behind those that are due no later.
  void InsertAll(WaitItem* item) {
    while (item) {
      WaitItem* const next = item->next_;
      WaitItem** at = &queue_;
      while (*at && (*at)->due_ <= item->due_) at = &(*at)->next_;
      item->next_ = *at;
      *at = item;
      item = next;
    }
  }

  // Whether it goes back into the queue. `now`: the time after its callback.
  static bool Fire(WaitItem& item, clock::time_point& now) {
    // Ensure that it isn't disarmed
    auto state = WaitItem::State::kIdle;
    if (!item.state_.compare_exchange_strong(state, WaitItem::State::kInCallback, std::memory_order_acq_rel)) {
      // Specifically, kInCallback is illegal here
      assert_true(WaitItem::State::kDisarmed == state);
      return false;
    }
    // Possibility to dispatch to a thread pool here
    assert_not_null(item.callback_);
    item.callback_(item.userdata_);
    now = clock::now();

    if (item.interval_ != clock::duration::zero() &&
        item.state_.load(std::memory_order_acquire) != WaitItem::State::kInCallbackSelfDisarmed) {
      // Item is recurring and didn't self-disarm during callback:
      item.due_ += item.interval_;
      // katamari-nx (2026-11-01): more than a second behind (the Switch slept, or the process was
      // suspended), the timer goes on from now instead of firing once for every interval it missed: after
      // a 6.5-hour sleep on the console that replay held 66-88 % of a core for minutes. Timers less late
      // than that (a busy moment) still catch up as before.
      if (now - item.due_ > std::chrono::seconds(1)) [[unlikely]] {
        item.due_ += ((now - item.due_) / item.interval_ + 1) * item.interval_;
      }
      item.LeaveCallback(WaitItem::State::kIdle);
      return true;
    }
    item.LeaveCallback(WaitItem::State::kDisarmed);
    return false;
  }

  static void Drop(WaitItem* item) {
    while (item) {
      WaitItem* const next = item->next_;
      item->queued_.reset();
      item = next;
    }
  }

  detail::WakePoint wake_;
  std::atomic<bool> stopping_{false};
  // Wait items queued by the public API and not yet taken by the dispatch thread, the newest first.
  std::atomic<WaitItem*> pending_{nullptr};
  // The active timers, ascending due_. Only the dispatch thread touches it, so it needs no lock.
  WaitItem* queue_ = nullptr;

  // Declared last: it uses the members above.
  std::thread dispatch_thread_;
};

rex::thread::TimerQueue timer_queue_;

// (idea 6645) std::atomic's notify_all is a call into the library's table of waiters, asleep or not. Disarm says that it is
// about to wait before it looks at the state for the last time, and the state changes before that is asked here (both
// sequentially consistent): one of the two sees the other.
void TimerQueueWaitItem::LeaveCallback(State state) {
  state_.store(state, std::memory_order_seq_cst);
  if (waited_for_.load(std::memory_order_seq_cst)) [[unlikely]]
    state_.notify_all();
}

void TimerQueueWaitItem::Disarm() {
  State state;

  // Special case for calling from a callback itself
  if (std::this_thread::get_id() == parent_queue_->dispatch_thread_id()) {
    state = State::kInCallback;
    if (state_.compare_exchange_strong(state, State::kInCallbackSelfDisarmed,
                                       std::memory_order_acq_rel)) {
      // If we are self disarming from the callback set this special state and
      // exit
      return;
    }
    // Normal case can handle the rest
  }

  state = State::kIdle;
  // Classes which hold WaitItems will often call Disarm to cancel them during
  // destruction. This may lead to race conditions when the dispatch thread
  // executes a callback which accesses memory that is freed simultaneously due
  // to this. Therefore, we need to guarantee that no callbacks will be running
  // once Disarm has returned.
  while (!state_.compare_exchange_weak(state, State::kDisarmed, std::memory_order_acq_rel)) {
    if (state == State::kDisarmed) {
      break;
    }
    if (state == State::kInCallback || state == State::kInCallbackSelfDisarmed) {
      // Wait for callback to complete - dispatch thread will notify
      waited_for_.store(true, std::memory_order_seq_cst);
      if (state_.load(std::memory_order_seq_cst) == state)
        state_.wait(state, std::memory_order_acquire);
    }
    state = State::kIdle;
  }
}

std::weak_ptr<WaitItem> QueueTimerOnce(std::function<void(void*)> callback, void* userdata,
                                       WaitItem::clock::time_point due) {
  return timer_queue_.QueueTimer(std::make_shared<WaitItem>(
      std::move(callback), userdata, &timer_queue_, due, WaitItem::clock::duration::zero()));
}

std::weak_ptr<WaitItem> QueueTimerRecurring(std::function<void(void*)> callback, void* userdata,
                                            WaitItem::clock::time_point due,
                                            WaitItem::clock::duration interval) {
  return timer_queue_.QueueTimer(
      std::make_shared<WaitItem>(std::move(callback), userdata, &timer_queue_, due, interval));
}

// ---- port 1673: IntervalThread
#if defined(__SWITCH__)
namespace {
class SwitchIntervalThread final : public IntervalThread {
 public:
  SwitchIntervalThread(std::chrono::milliseconds interval, void (*call)(void*), void* arg)
      : steps_{armNsToTicks(uint64_t(std::chrono::nanoseconds(interval).count())), armGetSystemTickFreq()}, call_(call), arg_(arg) {}
  bool Begin() {
    // (0x3B, the timer thread's: in turn with the game's threads where it shares their cores)
    if (R_FAILED(threadCreate(&thread_, &Main, this, nullptr, 0x4000, 0x3B, -2))) return false;
    svcSetThreadCoreMask(thread_.handle, -1, RexSwitchAppCoreMask());
    if (R_FAILED(threadStart(&thread_))) {
      threadClose(&thread_);
      return false;
    }
    running_ = true;
    return true;
  }
  ~SwitchIntervalThread() override {
    if (!running_) return;
    stop_.store(true, std::memory_order_release);
    threadWaitForExit(&thread_);  // (it is awake again after one interval at most)
    threadClose(&thread_);
  }

 private:
  static void Main(void* self) { static_cast<SwitchIntervalThread*>(self)->Loop(); }
  void Loop() {
    if (RexSwitchPerfSetThreadName) RexSwitchPerfSetThreadName(threadGetCurHandle(), "millisecond");
    if (!RexSwitchMoveCurrentThreadToSystemCore(0x2C)) {
      const int32_t wanted = REXCVAR_GET(switch_timer_thread_priority);  // (port 1002: the game's cores, the key's priority)
      if (wanted >= 0x2C && wanted < 0x3B) (void)RexSwitchSetCurrentThreadPriorityOk(wanted);
    }
    uint64_t due = armGetSystemTick();
    while (!stop_.load(std::memory_order_acquire)) {
      call_(arg_);
      uint64_t now = armGetSystemTick();
      due = steps_.Next(due, now);
      // (More than one behind: called again at once, as often as it was missed, as the timer queue does.)
      while (int64_t(due - now) > 0) {
        svcSleepThread(int64_t(armTicksToNs(due - now)));
        now = armGetSystemTick();
      }
    }
  }

  const detail::IntervalSteps steps_;
  void (*const call_)(void*);
  void* const arg_;
  std::atomic<bool> stop_{false};
  bool running_ = false;
  ::Thread thread_{};
};
}  // namespace

std::unique_ptr<IntervalThread> IntervalThread::Start(std::chrono::milliseconds interval, void (*call)(void*), void* arg) {
  if (!REXCVAR_GET(switch_interval_thread) || interval.count() <= 0) return nullptr;
  auto thread = std::make_unique<SwitchIntervalThread>(interval, call, arg);
  if (!thread->Begin()) return nullptr;
  return thread;
}
#else
std::unique_ptr<IntervalThread> IntervalThread::Start(std::chrono::milliseconds, void (*)(void*), void*) { return nullptr; }
#endif

}  // namespace rex::thread

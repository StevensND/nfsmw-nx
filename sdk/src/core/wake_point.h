/**
 * Port 1465 (host code round, 2026-12-27; idea 6640): where one thread sleeps until others poke it: a WaitForMultipleObjects
 * caller, an alertable wait, the timer thread.
 *
 * ParkUntil(deadline, ready) is std::condition_variable::wait_until(lock, deadline, ready): it returns true once `ready` says
 * so, or what it says when the time is over. `ready` looks at `seq`, which counts the pokes, or at something that is written
 * before the poke. One thread parks, any number poke.
 *
 * On the Switch the thread sleeps on seq itself, as an event's waiter does on its own word (address_event_core.h, port 65),
 * without a mutex and a condition variable. A poke took the mutex, woke the thread and only then let go of the mutex, so the
 * thread ran into it and slept again (two more system calls), and the calls that make and end the two were spent at every wait,
 * asleep or not. No wake is lost:
 *  - the kernel puts the thread to sleep only while seq is still what was read before `ready` said no, and whatever makes
 *    `ready` say yes is written before the poke changes seq;
 *  - the thread writes `parked` before the kernel looks at seq, and a poke changes seq before it looks at `parked` (all
 *    sequentially consistent), so one of the two sees the other: a poke that finds nobody parked needs no system call.
 * tools/tests/wake_point_test.cpp.
 */
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>

#if !defined(__SWITCH__)
#include <condition_variable>
#include <mutex>
#else
#include "threading_switch.h"
#endif

namespace rex::thread::detail {

inline constexpr std::chrono::hours kLongestPark{1};  // one sleep at most: a far-off deadline never reaches a conversion

// Arbiter: WaitIfEqual(word, value, ns), false when the time was over; Wake(word, count), -1: all (address_event_core.h's).
template <typename Arbiter>
struct AddressWakePoint {
  std::atomic<uint32_t> seq{0};
  std::atomic<uint32_t> parked{0};

  void Poke() {
    if (Bump()) Arbiter::Wake(&seq, -1);
  }
  // Port 1675: Poke without its system call: true: the owner may be asleep on seq and has to be woken.
  bool Bump() {
    seq.fetch_add(1, std::memory_order_seq_cst);
    return parked.load(std::memory_order_seq_cst) != 0;
  }
  // Port 1675: one sleep of at most `ns`, unless there is something already; the caller looks again whatever it says (true: woken
  // or ready). For a caller that has its time as a length and loops itself: ParkUntil read the clock again for it.
  template <typename Ready>
  bool ParkFor(int64_t ns, Ready ready) {
    const uint32_t seen = seq.load(std::memory_order_acquire);
    if (ready()) return true;
    parked.store(1, std::memory_order_seq_cst);
    std::atomic_thread_fence(std::memory_order_seq_cst);  // before the kernel's look at seq
    const bool woken = Arbiter::WaitIfEqual(&seq, seen, ns);
    parked.store(0, std::memory_order_relaxed);
    return woken || ready();
  }
  template <typename Ready>
  bool ParkUntil(std::chrono::steady_clock::time_point deadline, Ready ready) {
    for (;;) {
      const uint32_t seen = seq.load(std::memory_order_acquire);
      if (ready()) return true;
      const auto left = deadline - std::chrono::steady_clock::now();
      if (left <= left.zero()) return ready();
      parked.store(1, std::memory_order_seq_cst);
      std::atomic_thread_fence(std::memory_order_seq_cst);  // before the kernel's look at seq
      const bool woken = Arbiter::WaitIfEqual(
          &seq, seen, std::chrono::duration_cast<std::chrono::nanoseconds>(std::min<decltype(left)>(left, kLongestPark)).count());
      parked.store(0, std::memory_order_relaxed);
      if (!woken && left <= kLongestPark) return ready();
    }
  }
};

#if defined(__SWITCH__)
struct HorizonArbiter {  // threading_switch.cpp
  static bool WaitIfEqual(std::atomic<uint32_t>* word, uint32_t value, int64_t ns) {
    return RexSwitchWaitIfEqual(reinterpret_cast<volatile uint32_t*>(word), value, ns);
  }
  static void Wake(std::atomic<uint32_t>* word, int32_t count) {
    RexSwitchWakeAddress(reinterpret_cast<volatile uint32_t*>(word), count);
  }
};
using WakePoint = AddressWakePoint<HorizonArbiter>;
#else
struct WakePoint {
  std::atomic<uint32_t> seq{0};
  std::mutex m;
  std::condition_variable cv;

  void Poke() {
    std::lock_guard<std::mutex> lock(m);
    seq.fetch_add(1, std::memory_order_relaxed);
    cv.notify_all();
  }
  template <typename Ready>
  bool ParkFor(int64_t ns, Ready ready) {
    return ParkUntil(std::chrono::steady_clock::now() + std::chrono::nanoseconds(ns), ready);
  }
  template <typename Ready>
  bool ParkUntil(std::chrono::steady_clock::time_point deadline, Ready ready) {
    std::unique_lock<std::mutex> park(m);
    while (!ready()) {
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) return false;
      cv.wait_until(park, deadline - now > kLongestPark ? now + kLongestPark : deadline);
    }
    return true;
  }
};
#endif

}  // namespace rex::thread::detail

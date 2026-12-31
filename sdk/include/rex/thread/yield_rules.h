/**
 * When a polling thread gives its core up: the decisions behind three keys, apart from the threading files so that both of
 * them (threading_posix.cpp, threading_posix_horizon_waits.cpp), xthread.cpp and the host test
 * (tools/tests/yield_rules_test.cpp) use the same ones. Timing only: a guest thread sees the same results either way.
 */
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace rex::thread {

// Port 998 (cars2-nx, Bizzerowasnotavailable, 2026-12-26; switch_spin_hint_every): whether this spin-wait hint yields. A
// hint on the 360 is 16 cycles, and a lock may give many between two looks (Cars 2: 100, half a microsecond); one hint in
// `every` yields, the others are the CPU's own hint. 0 and 1: every hint yields.
inline bool SpinHintYields(uint32_t& count, uint32_t every) {
  if (every <= 1) return true;
  if (++count < every) return false;
  count = 0;
  return true;
}

// Port 999 (smwos-nx, Zumoly, 2026-12-26; switch_smart_nap): one Sleep(0) of a low priority thread. The first after 200 us of
// anything else, and one after the title reported progress (RexProgressBump) since the last, is a yield; the others sleep on
// the progress word until it moves, 100 us at most. The caller keeps `state` per thread. Arbiter::WaitIfEqual(word, value,
// ns) sleeps while *word == value; `sleepers` tells RexProgressBump that a wake is needed.
struct SmartNapState {
  std::chrono::steady_clock::time_point previous{};
  uint32_t seen = 0;
};
inline bool SmartNapYields(const SmartNapState& state, std::chrono::steady_clock::time_point now, uint32_t progress) {
  return now - state.previous > std::chrono::microseconds(200) || progress != state.seen;
}
template <typename Arbiter, typename Yield>
void SmartNap(SmartNapState& state, std::atomic<uint32_t>& progress, std::atomic<uint32_t>& sleepers, Yield yield) {
  const uint32_t at = progress.load(std::memory_order_acquire);
  if (SmartNapYields(state, std::chrono::steady_clock::now(), at)) {
    yield();
  } else {
    sleepers.fetch_add(1, std::memory_order_seq_cst);
    Arbiter::WaitIfEqual(&progress, at, 100'000);  // a bump since `at` was read: no sleep
    sleepers.fetch_sub(1, std::memory_order_relaxed);
  }
  state.seen = at;  // a bump during the sleep or since: one more look without sleeping
  state.previous = std::chrono::steady_clock::now();
}

// Port 1000 (sleeping-dogs-nx, BanhMi93P, 2026-12-26; switch_yield_exempt_limit): whether a thread named in
// switch_yield_backoff_exempt sleeps at its quick yield number `in_a_row` after all. 0: never.
inline bool ExemptYieldSleeps(uint32_t in_a_row, uint32_t limit) { return limit != 0 && in_a_row > limit; }

// Port 1006 (Enslaved-NX, BlackDes1, 2026-12-26; thread_self_close_min_age_ms): how long a thread that closes its own handle
// waits first, so that it is at least min_age_ms old by then. 0: not at all; never more than min_age_ms, whatever the clock says.
inline std::chrono::microseconds SelfCloseWait(std::chrono::microseconds age, uint32_t min_age_ms) {
  const std::chrono::microseconds least = std::chrono::milliseconds(min_age_ms);
  if (age.count() < 0) return least;
  return age < least ? least - age : std::chrono::microseconds(0);
}

// Port 2031 (juiced2-nx, EN07Z, 2026-12-28; kernel_spinlock_spin): a guest spin lock found taken is looked at `turns` times
// more before its waiter gives the core up. `taken()` reads the lock word without taking it. true: it was seen free (or not
// asked: 0 turns), try again; false: still taken, yield. A lock's holder on the other core is done within a microsecond, a
// yield is a kernel call of about two that may hand the core to another thread for its whole slice, and the sixteenth in a row
// is a sleep of 100 us that lasts up to a millisecond (switch_yield_backoff).
template <typename Taken>
[[gnu::always_inline]] inline bool SpinSeesFree(Taken taken, uint32_t turns) {
  for (uint32_t i = 0; i < turns; ++i) {
    if (!taken()) return true;
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__)
    __builtin_ia32_pause();
#endif
  }
  return false;
}

}  // namespace rex::thread

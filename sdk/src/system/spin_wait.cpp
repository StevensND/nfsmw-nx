/**
 * @file        system/spin_wait.cpp
 * @brief       Port 1188 (mf2_nx, MasaGratoR, 2026-12-05): see rex/ppc/spin_wait.h.
 *
 * The peer's own half of this (mf2_spin_barrier.cpp) is not in its repository: written anew. Its loops waited while the word was
 * zero; here a loop waits while the word is what the loop just read, which holds for any condition: a loop that reads one
 * word and does nothing else does the same for the same word.
 */
#include <atomic>
#include <cstdint>
#include <limits>
#include <thread>

#include <rex/cvar.h>
#include <rex/latched_switch.h>
#include <rex/platform.h>
#include <rex/ppc/spin_wait.h>

#if REX_PLATFORM_SWITCH
#include "../core/threading_switch.h"
#endif

REXCVAR_DEFINE_INT32(guest_spin_wait_us, 1000, "Kernel",
                     "The polling loops listed in app/spin_waits.txt (tools/spin_waits.py; none by default): the longest sleep "
                     "between two reads of the word, in microseconds. It bounds what a store that wakes nobody costs. 0: the "
                     "loops only yield. Read at start")
    .range(0, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
std::atomic<uint32_t> g_waiting{0};  // threads asleep in RexWaitWhileSame
}

extern "C" void RexWaitWhileSame(const void* at, uint32_t seen, uint32_t bytes) {
  static std::atomic<int64_t> us_slot{std::numeric_limits<int64_t>::min()};
  const int64_t us = ::rex::LatchedInt(us_slot, [] { return int64_t(REXCVAR_GET(guest_spin_wait_us)); });
  const rex::ppc::SpinField f = rex::ppc::SpinFieldAt(reinterpret_cast<uintptr_t>(at), bytes);
  if (us <= 0 || !f.whole) {
    std::this_thread::yield();
    return;
  }
  auto* word = reinterpret_cast<uint32_t*>(f.word);
  // Counted before the word is read: a store after which nobody is counted (RexWakeWaiters) is one this read sees.
  g_waiting.fetch_add(1, std::memory_order_seq_cst);
  const uint32_t now = __atomic_load_n(word, __ATOMIC_SEQ_CST);
  if (rex::ppc::SpinFieldOf(now, f, bytes) == seen) {
#if REX_PLATFORM_SWITCH
    // The kernel compares the word again before it sleeps. Back at once with the word as it was: it refused (memory it does
    // not wait on), and the loop goes on as one that yields.
    if (RexSwitchWaitIfEqual(word, now, us * 1000) && __atomic_load_n(word, __ATOMIC_RELAXED) == now)
      std::this_thread::yield();
#else
    std::this_thread::yield();
#endif
  }
  g_waiting.fetch_sub(1, std::memory_order_relaxed);
}

extern "C" void RexWakeWaiters(const void* at) {
  std::atomic_thread_fence(std::memory_order_seq_cst);  // the store before this call, then the count
  if (!g_waiting.load(std::memory_order_relaxed)) [[likely]]
    return;
#if REX_PLATFORM_SWITCH
  RexSwitchWakeAddress(reinterpret_cast<uint32_t*>(reinterpret_cast<uintptr_t>(at) & ~uintptr_t(3)), -1);
#else
  (void)at;
#endif
}

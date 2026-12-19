/**
 * ssasr-nx (2026-11-27, the thread batch F3): a function the kernel calls on a guest thread that is about to block or
 * give up its core (an object wait, a delay, a yield). The renderer sets it to publish draws the thread holds open
 * (render_thread.cpp's draw runs), so that a thread never blocks while its open run holds up the submit worker and the
 * work other threads queued after it. Null: nothing (one relaxed load a wait).
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace rex::kernel {

inline std::atomic<void (*)()> g_guest_block_hook{nullptr};

// renut-ultimate (2026-12-18, the draw thread's host code; renut_host_round3, A/B 745 / 746): one line for the kernel
// imports' fast paths: the object table, once known (kernel_state() is a call, and object_table() a load behind it, at
// every NtWaitForSingleObjectEx / NtReleaseSemaphore), and a copy of g_guest_block_hook (kept beside it by
// SetGuestBlockHook). 'off' bit 0: A/B 745's off half (the call), bit 1: 746's (the hook's own line); set by the app
// once a frame. The same table and the same hook either way.
struct alignas(64) KernelFastLine {
  std::atomic<void *> table{nullptr};
  std::atomic<void (*)()> hook{nullptr};
  std::atomic<uint32_t> off{0};
};
inline KernelFastLine g_kernel_fast;

inline void SetGuestBlockHook(void (*hook)()) {
  g_guest_block_hook.store(hook, std::memory_order_relaxed);
  g_kernel_fast.hook.store(hook, std::memory_order_relaxed);
}

[[gnu::always_inline]] inline void RunGuestBlockHook() {
  if (void (*hook)() = g_guest_block_hook.load(std::memory_order_relaxed)) [[unlikely]]
    hook();
}

// (A/B 746) the same from the kernel fast line.
[[gnu::always_inline]] inline void RunGuestBlockHookFast() {
  const KernelFastLine &k = g_kernel_fast;
  if (k.off.load(std::memory_order_relaxed) & 2u) [[unlikely]] {
    RunGuestBlockHook();
    return;
  }
  if (void (*hook)() = k.hook.load(std::memory_order_relaxed)) [[unlikely]]
    hook();
}

// renut-ultimate (2026-12-14; batch 4 of docs/game-code-ideas.md, idea 256): the one word the kernel imports' fast
// paths look at (NtWaitForSingleObjectEx on a semaphore that has a unit, NtReleaseSemaphore nobody waits for). Low 24
// bits: the guest core layout's generation plus 1; a thread whose context carries the same number has been through a full
// wait since the layout last changed (ApplyGuestCoreLayoutAtWait). High bits: reasons to take the full path, set and
// cleared by whoever has one. Any of them set: no context's number equals the word.
enum : uint32_t {
  kWaitGateNotReady = 1u << 31,   // before the first full wait has read the keys; for good with kernel_wait_fast off
  kWaitGateCensus = 1u << 30,     // prototype_kernel_wait_census records every wait and release
  kWaitGateNotes = 1u << 29,      // the stall watch notes them (rex/system/wait_registry.h)
  kWaitGateTerminate = 1u << 28,  // the title is being ended: threads leave at their next wait
  kWaitGateCallbacks = 1u << 27,  // GPU callbacks inserted and not run: a thread entering a wait runs them
  kWaitGateGeneration = 0x00FFFFFFu,
};
inline std::atomic<uint32_t> g_wait_gate{kWaitGateNotReady | 1u};

inline void SetWaitGate(uint32_t reason, bool on) {
  if (on)
    g_wait_gate.fetch_or(reason, std::memory_order_seq_cst);
  else
    g_wait_gate.fetch_and(~reason, std::memory_order_seq_cst);
}
// A new core layout: every thread's next wait is a full one.
inline void NextWaitGateGeneration() {
  uint32_t g = g_wait_gate.load(std::memory_order_relaxed), n;
  do {
    n = (g + 1u) & kWaitGateGeneration;
    n = (g & ~kWaitGateGeneration) | (n ? n : 1u);
  } while (!g_wait_gate.compare_exchange_weak(g, n, std::memory_order_seq_cst, std::memory_order_relaxed));
}

}  // namespace rex::kernel

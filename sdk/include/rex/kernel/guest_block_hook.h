/**
 * ssasr-nx (2026-11-27, the thread batch F3): a function the kernel calls on a guest thread that is about to block or
 * give up its core (an object wait, a delay, a yield). The renderer sets it to publish draws the thread holds open
 * (render_thread.cpp's draw runs), so that a thread never blocks while its open run holds up the submit worker and the
 * work other threads queued after it. Null: nothing (one relaxed load a wait).
 */
#pragma once

#include <atomic>
#include <cstdint>

#include <rex/hot_data.h>  // port 1461: the four words below without the offset table's load, plain loads as one instruction

namespace rex::kernel {

REX_IN_PROGRAM inline std::atomic<void (*)()> g_guest_block_hook{nullptr};

// renut-ultimate (2026-12-18, the draw thread's host code; renut_host_round3, A/B 745 / 746): one line for the kernel
// imports' fast paths: the object table, once known (kernel_state() is a call, and object_table() a load behind it, at
// every NtWaitForSingleObjectEx / NtReleaseSemaphore), and a copy of g_guest_block_hook (kept beside it by
// SetGuestBlockHook). 'off' bit 0: A/B 745's off half (the call), bit 1: 746's (the hook's own line); set by the app
// once a frame. The same table and the same hook either way.
// Port 1171: bits 2 and 3: the off halves of A/B 1000 (kernel_poll_waits_object) and 1001 (kernel_poll_no_yield).
struct alignas(64) KernelFastLine {
  std::atomic<void *> table{nullptr};
  std::atomic<void (*)()> hook{nullptr};
  std::atomic<uint32_t> off{0};
};
REX_IN_PROGRAM inline KernelFastLine g_kernel_fast;

inline void SetGuestBlockHook(void (*hook)()) {
  g_guest_block_hook.store(hook, std::memory_order_relaxed);
  g_kernel_fast.hook.store(hook, std::memory_order_relaxed);
}

[[gnu::always_inline]] inline void RunGuestBlockHook() {
  if (void (*hook)() = LoadPlain(g_guest_block_hook)) [[unlikely]]
    hook();
}

// (A/B 746) the same from the kernel fast line.
[[gnu::always_inline]] inline void RunGuestBlockHookFast() {
  const KernelFastLine &k = *OneAddress(&g_kernel_fast);
  if (LoadPlain(k.off) & 2u) [[unlikely]] {
    RunGuestBlockHook();
    return;
  }
  if (void (*hook)() = LoadPlain(k.hook)) [[unlikely]]
    hook();
}

// Port 1462: whether RunGuestBlockHookFast has one to run (or asks the hook's own line, A/B 746's off half).
[[gnu::always_inline]] inline bool HasGuestBlockHookFast() {
  const KernelFastLine &k = *OneAddress(&g_kernel_fast);
  return LoadPlain(k.hook) != nullptr || (LoadPlain(k.off) & 2u) != 0;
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
  kWaitGateHandleWordsOff = 1u << 26,  // port 1670: A/B 1170's off half (the object table as before, not handle_words.h)
  kWaitGateEventWordsOff = 1u << 25,  // port 1672: A/B 1171's off half (events the way before)
  kWaitGateGeneration = 0x00FFFFFFu,
};
REX_IN_PROGRAM inline std::atomic<uint32_t> g_wait_gate{kWaitGateNotReady | 1u};

inline void SetWaitGate(uint32_t reason, bool on) {
  if (on)
    g_wait_gate.fetch_or(reason, std::memory_order_seq_cst);
  else
    g_wait_gate.fetch_and(~reason, std::memory_order_seq_cst);
}
// Port 1670 (2026-12-27): g_kernel_fast.off, once a frame; and A/B 1170's half where the imports look anyway.
enum : uint32_t {
  kKernelOffHandleWords = 16u,
  kKernelOffEventWords = 32u,  // (1672: A/B 1171)
  kKernelOffWordWaits = 64u,   // (1674: A/B 1172; asked where a wait is about to block)
  kKernelOffWaitLists = 128u,  // (1675: A/B 1173; asked once a wait on several objects)
  kKernelOffSemaphoreSleeps = 256u,  // (1677: A/B 1174; asked where a wait for a semaphore is about to block)
};
[[gnu::always_inline]] inline bool WordWaitsOn() { return (LoadPlain(g_kernel_fast.off) & kKernelOffWordWaits) == 0; }
[[gnu::always_inline]] inline bool SemaphoreSleepsOn() {
  return (LoadPlain(g_kernel_fast.off) & kKernelOffSemaphoreSleeps) == 0;
}
[[gnu::always_inline]] inline bool WaitListsOn() { return (LoadPlain(g_kernel_fast.off) & kKernelOffWaitLists) == 0; }
inline void SetKernelFastOff(uint32_t off) {
  if (((g_kernel_fast.off.load(std::memory_order_relaxed) ^ off) & kKernelOffHandleWords) != 0) [[unlikely]]
    SetWaitGate(kWaitGateHandleWordsOff, (off & kKernelOffHandleWords) != 0);
  if (((g_kernel_fast.off.load(std::memory_order_relaxed) ^ off) & kKernelOffEventWords) != 0) [[unlikely]]
    SetWaitGate(kWaitGateEventWordsOff, (off & kKernelOffEventWords) != 0);
  g_kernel_fast.off.store(off, std::memory_order_relaxed);
}
// Port 1463 (host code round, 2026-12-27; idea 6620): a wait asks this on its way in and out before XThread::CheckTitleTermination,
// which looks the thread up: the same answer (TerminateTitle sets its flag, then this bit, then wakes the threads that wait).
[[gnu::always_inline]] inline bool TitleIsEnding() { return (LoadPlain(g_wait_gate) & kWaitGateTerminate) != 0; }
// A new core layout: every thread's next wait is a full one.
inline void NextWaitGateGeneration() {
  uint32_t g = g_wait_gate.load(std::memory_order_relaxed), n;
  do {
    n = (g + 1u) & kWaitGateGeneration;
    n = (g & ~kWaitGateGeneration) | (n ? n : 1u);
  } while (!g_wait_gate.compare_exchange_weak(g, n, std::memory_order_seq_cst, std::memory_order_relaxed));
}

}  // namespace rex::kernel

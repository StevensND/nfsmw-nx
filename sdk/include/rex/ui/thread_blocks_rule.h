/**
 * @file    rex/ui/thread_blocks_rule.h
 * @brief   Port 1261 (MPayne3-nx, maafeu, 2026-12-26): a thread that the kernel cannot make for want of memory blocks waits.
 *
 * svcMapMemory (a new thread's stack) answers 0xCE01, 2001-0103, when the kernel is out of the blocks it lists memory with.
 * They are the whole console's and come back: a program torn down, a service done, the kernel's own list merged.
 * RexGmCommit waits that answer out; a thread's creation did not, and the std::thread that followed threw: 55 s into the
 * peer's run the game was closed by std::terminate for a helper that writes the pipeline list.
 *
 * All of the program's threads come through switch_perf.cpp's __wrap_threadCreate (pthread_create and std::thread too), so
 * the wait is there: 100 ms apart, 5 s at most. Once a whole wait was for nothing the next ones are 200 ms, so that a
 * console that stays out of blocks does not make every further try stand for 5 s; a success makes them long again.
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace rex::ui {

inline constexpr uint32_t kThreadOutOfBlocks = 0xCE01;
inline constexpr uint32_t kThreadBlockWaits = 50;       // of kThreadBlockWaitNs
inline constexpr uint32_t kThreadBlockWaitsAgain = 2;   // after a wait that was for nothing
inline constexpr int64_t kThreadBlockWaitNs = 100000000;

// create() makes the thread and gives the kernel's result (0: made), sleep(ns) waits. The last result; *waits: how many.
template <class Create, class Sleep>
uint32_t CreateThreadWaitingForBlocks(bool wait, std::atomic<bool>& in_vain, uint32_t* waits, Create&& create, Sleep&& sleep) {
  *waits = 0;
  uint32_t rc = create();
  if (rc != kThreadOutOfBlocks || !wait) return rc;
  const uint32_t limit = in_vain.load(std::memory_order_relaxed) ? kThreadBlockWaitsAgain : kThreadBlockWaits;
  while (rc == kThreadOutOfBlocks && *waits < limit) {
    ++*waits;
    sleep(kThreadBlockWaitNs);
    rc = create();
  }
  in_vain.store(rc == kThreadOutOfBlocks, std::memory_order_relaxed);
  return rc;
}

}  // namespace rex::ui

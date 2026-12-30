#pragma once
/**
 * Port 2001 (splatterhouse-nx, youlaX, 2026-12-24; its test 9's menu that never came out of a black screen): how the kernel's dispatch
 * thread waits for an item. Its wait was an `if`: a condition variable may come back without a notify (libnx's does when its thread
 * is interrupted), and the thread then took the front of an empty list: the list's own end block as a std::function. From there on the list
 * is broken, so overlapped operations stay pending for ever, or the game stops.
 */
#include <cstddef>

namespace rex::system {

/** Waits until 'queue' has an item or 'running' ends. True: an item is there (what was queued before the end is still done, as before).
 * The caller holds 'lock'. */
template <typename Queue, typename Running, typename Condition, typename Lock>
[[nodiscard]] bool WaitForItem(const Queue& queue, const Running& running, Condition& condition, Lock& lock) {
  while (queue.empty() && running) condition.wait(lock);
  return !queue.empty();
}

}  // namespace rex::system

/**
 * @file    rex/system/poll_streak.h
 * @brief   Port 1171 (mf2_nx, MasaGratoR's kernel_poll_block_after, 2026-12-26; reworked): when a guest thread's
 *          zero-timeout wait (a poll) waits on its object for a moment instead of answering at once. Used by
 *          system/xobject.cpp; checked by tools/tests/poll_streak_test.cpp.
 *
 * A job system polls its kernel objects with a timeout of 0 in a loop. Each poll that finds nothing costs a walk through
 * the wait layers and a yield, and from the 17th quick one on MaybeYield puts the thread to sleep for a blind 100 us
 * (switch_yield_backoff): long enough to miss the signal it polls for, short enough to wake ten thousand times a second.
 * A thread that does nothing but poll one object may as well wait for that object: it runs the moment the object is
 * signaled, with the answer its next poll would have had, or gives up after a millisecond with the timeout the poll had
 * coming.
 *
 * "Nothing but polling" is: `after` polls in a row of the same object (or the same set of objects) that timed out, each
 * begun within `gap_ns` of the end of the one before (its yield included, so a yield that gave the core away does not
 * break the row, and the time between two polls is the guest's own code). Anything else in between ends the row: a poll
 * of another object, a poll that took its object, a wait with a timeout, work longer than the gap. So a loop that polls
 * two objects in turn is never held up, and one that polls an object while it watches a word of memory is, by up to a
 * millisecond a turn: that is why the key is off by default. (A poll that takes a semaphore's unit at the import,
 * kernel_wait_fast, is not seen here: it ends the row only through the time its work takes.)
 */
#pragma once

#include <cstdint>

namespace rex::system {

struct PollRule {
  uint32_t after = 0;  // 0: never waits
  int64_t gap_ns = 0;
};

struct PollStreak {
  const void* object = nullptr;
  uint32_t count = 0;    // polls of `object` in a row that timed out
  int64_t ended_ns = 0;  // the last one's end

  // A poll of `object` begins: whether it waits on it.
  bool Begin(const PollRule& rule, const void* polled, int64_t now) {
    if (rule.after == 0 || polled == nullptr) return false;
    if (polled != object || now - ended_ns > rule.gap_ns || now < ended_ns) {
      object = polled;
      count = 0;
    }
    return count >= rule.after;
  }
  // It ended (after its yield, if it made one).
  void End(bool timed_out, int64_t now) {
    if (!timed_out)
      count = 0;
    else if (count != UINT32_MAX)
      ++count;
    ended_ns = now;
  }
  // The thread waited with a timeout, or on something else.
  void Break() { count = 0; }
};

// The set of a WaitForMultipleObjects as one key (order counts: the same loop passes the same list). Never null.
template <typename Pointer>
const void* PollKeyOf(Pointer const* objects, uint32_t count, bool wait_any) {
  if (count == 1) return objects[0];
  uintptr_t h = uintptr_t(count) * 2u + (wait_any ? 1u : 0u);
  for (uint32_t i = 0; i < count; ++i) h = (h ^ uintptr_t(objects[i])) * uintptr_t(0x9E3779B97F4A7C15ull);
  return reinterpret_cast<const void*>(h | 1u);  // odd: no object's address
}

}  // namespace rex::system

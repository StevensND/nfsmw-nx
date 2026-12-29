/**
 * Port 1002 (tekken6-nx, xsaja, 2026-12-26): the host priority a guest thread takes for what it waits on. Every guest thread
 * runs at one host priority (0x3B on the Switch), whatever the game asked for (KeSetBasePriorityThread:
 * ignore_thread_priorities), so with fewer cores than the 360's six threads a short wake-up (a sound thread) or a thread the
 * main one is waiting for gets its turn behind busy workers. Two keys, both off (timing only):
 *   guest_thread_priority_raise   threads the game itself raised a little (1 to guest_thread_priority_raise_max);
 *   guest_frame_chain_priority    threads that block on, or release, the semaphore the main thread blocks on most often.
 * The rules here, apart from the kernel (tools/tests/guest_wait_priority_test.cpp); xobject.cpp applies them from the waits of
 * the thread itself. Lower numbers are higher priorities, Horizon's way.
 *
 * tekken6-nx put a thread that lost its reason back to 0x3B, over whatever a layout or a named priority had given it. Here
 * a thread goes back to its own priority, and is never lowered below it.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include <rex/platform.h>

namespace rex::system {

struct GuestWaitPriorityKeys {
  int32_t raise = 0;      // 0: off
  int32_t raise_max = 0;  // the highest guest priority `raise` is for
  int32_t chain = 0;      // 0: off
};

// `own`: the thread's host priority without these keys. Never a lower one (a larger number).
inline int32_t GuestWaitHostPriority(const GuestWaitPriorityKeys& keys, int32_t own, int32_t guest_priority, bool in_chain) {
  int32_t host = own;
  if (keys.raise > 0 && guest_priority > 0 && guest_priority <= keys.raise_max && keys.raise < host) host = keys.raise;
  if (keys.chain > 0 && in_chain && keys.chain < host) host = keys.chain;
  return host;
}

// The object the main thread blocks on most often, chosen again every kEvery of its waits (one thread notes).
class MostWaitedObject {
 public:
  static constexpr uint32_t kEvery = 600;
  // Returns the object chosen now, or 0 when this wait chooses none (the one before stays).
  uint64_t Note(uint64_t object) {
    Entry* at = nullptr;
    for (Entry& e : entries_) {
      if (e.object == object) {
        at = &e;
        break;
      }
      if (!at || e.count < at->count) at = &e;  // (the least waited gives its place up when all are taken)
    }
    if (at->object != object) *at = Entry{object, 0};
    ++at->count;
    if (++waits_ < kEvery) return 0;
    const Entry* most = &entries_[0];
    for (const Entry& e : entries_)
      if (e.count > most->count) most = &e;
    const uint64_t chosen = most->object;
    entries_ = {};
    waits_ = 0;
    return chosen;
  }

 private:
  struct Entry {
    uint64_t object = 0;
    uint32_t count = 0;
  };
  std::array<Entry, 16> entries_{};
  uint32_t waits_ = 0;
};

class XObject;
// Called by a guest thread before it blocks on `object` (nullptr: on several, or on none these keys follow) or releases it
// (released). Nothing with both keys off, and elsewhere than on the Switch.
#if REX_PLATFORM_SWITCH
void NoteGuestWaitPriority(const XObject* object, bool released);
#else
inline void NoteGuestWaitPriority(const XObject*, bool) {}
#endif

}  // namespace rex::system

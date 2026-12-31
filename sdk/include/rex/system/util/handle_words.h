/**
 * Port 1670 (host code round 2, 2026-12-27; ideas 7700 to 7703): from a handle straight to the word that answers the call.
 *
 * NtWaitForSingleObjectEx on a semaphore that has a unit and NtReleaseSemaphore nobody waits for are one atomic change of the
 * semaphore's word (rex/thread/semaphore_word.h). The way there was four times that: the object table's address, a count
 * into a reader stripe and out of it (two more atomic changes, 18 to 26 ns each on the console), the writers' flag, the
 * table's size and place, its entry, the object and the word: eight cache lines. Here it is one array in the program itself,
 * a word's address for each handle, and the word.
 *
 * No reader announces itself, because nothing it can reach goes away: the words are lasting ones (rex/thread/lasting_words.h).
 * The entry is written when the semaphore is ready and its handle still names it, and taken out when the handle is, both under
 * the kernel's global critical region (ObjectTable::PublishSemaphore, RemoveHandleLocked). A call that began before the
 * handle was closed may change the word after it: so may one that looked the object up (it holds a reference), here and on
 * the 360. A call that begins after NtClose has returned to a thread that told the caller so finds the entry gone.
 *
 * What is not in the array (a handle past its end, a word that is no lasting one, a second object table) sets
 * semaphores_elsewhere, and the imports ask the object table as before.
 *
 * Port 1672 (ideas 7720 to 7727): an event's word (rex/thread/event_word.h) beside the semaphore's, on the same cache line: a
 * handle's entry says what it is and where its state lies. An event is entered at its kUsesBeforePublished'th set or reset,
 * so that the events a game makes for one file read and closes again take no lasting word (there are kMostEvents). What it
 * may not do by its word alone (a reset the game writes by hand, kevent_guest_reset) is never entered. The games' own
 * KEVENTs and KSEMAPHOREs carry their handle in their header, so the Ke calls come here too (OfHeader).
 */
#pragma once

#include <atomic>
#include <cstdint>

#include <rex/types.h>  // byte_swap
#include <rex/hot_data.h>
#include <rex/thread/event_word.h>
#include <rex/thread/semaphore_word.h>

namespace rex::system::util {

struct HandleWords {
  static constexpr uint32_t kHandles = 4096;
  static constexpr uint32_t kFirstHandle = 0xF8000000u;  // XObject::kHandleBase (object_table.cpp compares them)
  // (The low two bits of a handle say nothing, as in the object table.)
  static constexpr uint32_t SlotOf(uint32_t handle) { return (handle - kFirstHandle) >> 2; }

  static constexpr uint32_t kMostEvents = 8192;
  static constexpr uint32_t kUsesBeforePublished = 4;

  struct Entry {  // at most one of the two is set
    std::atomic<rex::thread::SemaphoreWord*> semaphore;
    std::atomic<rex::thread::EventWord*> event;
  };
  Entry entry[kHandles];
  std::atomic<bool> semaphores_elsewhere;

  // The entry of a handle, or null. (The address in it orders the reads through it: no acquire needed.)
  [[gnu::always_inline]] const Entry* Of(uint32_t handle) const {
    const uint32_t slot = SlotOf(handle);
    return slot < kHandles ? &entry[slot] : nullptr;
  }
  [[gnu::always_inline]] rex::thread::SemaphoreWord* SemaphoreOf(uint32_t handle) const {
    const Entry* const e = Of(handle);
    return e ? LoadPlain(e->semaphore) : nullptr;
  }
  [[gnu::always_inline]] rex::thread::EventWord* EventOf(uint32_t handle) const {
    const Entry* const e = Of(handle);
    return e ? LoadPlain(e->event) : nullptr;
  }

  // The entry of the object a dispatcher header in the game's memory stands for: `header` its four words, `object` its guest
  // address (0: none), `signature` as XObject::StashHandle writes it before the handle is read. Null: not known by its header.
  // The header's type byte goes to *type; XObject::GetNativeObject answers a type 0 or 1 with an event and a 5 with a
  // semaphore, so the caller looks at that member for that type and at nothing else.
  [[gnu::always_inline]] const Entry* OfHeader(const uint32_t* header, uint32_t object, uint32_t signature, uint32_t* type) const {
    if (object == 0 || (object & 3u) != 0) [[unlikely]]
      return nullptr;
    if (std::atomic_ref<uint32_t>(const_cast<uint32_t&>(header[2])).load(std::memory_order_acquire) != rex::byte_swap(signature)) [[unlikely]]
      return nullptr;
    *type = *reinterpret_cast<const uint8_t*>(header);
    return Of(rex::byte_swap(header[3]));
  }
};
alignas(64) REX_IN_PROGRAM inline constinit HandleWords g_handle_words{};

}  // namespace rex::system::util

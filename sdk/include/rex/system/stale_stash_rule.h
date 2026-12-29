/**
 * @file    rex/system/stale_stash_rule.h
 * @brief   Port 534 (wwe2k14-nx, its 7a289a92; hardened): when a dispatcher header's stashed handle is answered
 *          (XObject::GetNativeObject). Checked by tools/tests/stale_stash_rule_test.cpp.
 *
 * A kernel object first met in guest memory gets a host object whose handle is stashed in the header (the signature
 * in wait_list_flink, the handle in wait_list_blink). Memory that once held one keeps its stash when the game puts a
 * new object there without a KeInitialize / RtlInitialize call (copied, or placed by its own allocator), so the handle
 * can name a freed object or one made since for something else, and the typed callers cast without checking: WWE 2K14
 * with its DLC deadlocked in Wwise (a critical section's release signalled another object), then crashed when a
 * release "set" a file object. With `kernel_stale_stash_check` a stash on an event, mutant or semaphore header is
 * answered only when it names a live object of that kind; otherwise a new object replaces it. Threads, timers and the
 * rest are stashed by their own objects and answered as before. (A critical section's initialisation also clears the
 * wait list words, as KeInitializeEvent's zeroing does: xboxkrnl_rtl.cpp.)
 *
 * Port 1003 (burnout-nx, JediSolar1, 2026-12-26: with the key on, XDK OpenMP's worker thread had a stash replaced and the
 * first fork failed): a header the host made for its object (XObject::CreateNative: NtCreateSemaphore's, NtCreateEvent's, an
 * enumerator's) has type 0 whatever the object is, so a semaphore taken by its pointer (ObReferenceObjectByHandle, then
 * KeReleaseSemaphore, KeWaitForSingleObject or ObDereferenceObject) looked like an event header naming a semaphore: a new
 * event replaced it, and its waiters and releasers no longer met. Such a header names its own object (`own`: the object's
 * guest address is this header) and is answered while that object lives, whatever its type says.
 */
#pragma once

#include <cstdint>

namespace rex::system {

enum class StashKind : uint8_t { kUnchecked = 0, kEvent, kMutant, kSemaphore };

// The kind a dispatcher header's type names (0 and 1: notification and synchronisation events, 2 a mutant, 5 a
// semaphore); anything else is not checked.
constexpr StashKind StashKindOfHeader(int32_t header_type) {
  switch (header_type) {
    case 0:
    case 1:
      return StashKind::kEvent;
    case 2:
      return StashKind::kMutant;
    case 5:
      return StashKind::kSemaphore;
    default:
      return StashKind::kUnchecked;
  }
}

// Whether the stashed object is answered: always with the key off or an unchecked kind (as before, a dead handle's
// null included); a checked kind only with a live object of that kind, or the live object this header was made for (own).
constexpr bool StashAnswers(bool on, StashKind want, bool live, StashKind have, bool own) {
  return !on || want == StashKind::kUnchecked || (live && (have == want || own));
}

}  // namespace rex::system

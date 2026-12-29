/**
 * Port 1672 (host code round 2, 2026-12-27; ideas 7720 to 7727): what the imports that go straight to an event's word share
 * (xboxkrnl_threading.cpp, xboxkrnl_rtl.cpp): the word from a handle or from a header in the game's memory
 * (rex/system/util/handle_words.h), and the set with its wake.
 */
#pragma once

#include <atomic>
#include <cstdint>

#include <rex/hot_data.h>
#include <rex/kernel/guest_block_hook.h>
#include <rex/system/util/handle_words.h>
#include <rex/system/xobject.h>
#include <rex/thread/event_word.h>

#if defined(__SWITCH__)
extern "C" [[gnu::nothrow]] uint32_t svcSignalToAddress(void* address, uint32_t type, int32_t value, int32_t count);  // (libnx's)
#endif

namespace rex::kernel::xboxkrnl {

#if defined(__SWITCH__)
[[gnu::always_inline]] inline void WakeWaiters(rex::thread::EventWord& word, int32_t count) {
  svcSignalToAddress(word.address(), 0, 0, count);  // (port 1911: RexSwitchWakeAddress without the hop; 0: SignalType_Signal)
}
#else
inline void WakeWaiters(rex::thread::EventWord&, int32_t) {}  // (no event has such a word there)
#endif

constexpr uint32_t kEventCallReasons = rex::kernel::kWaitGateNotReady | rex::kernel::kWaitGateCensus |
                                       rex::kernel::kWaitGateNotes | rex::kernel::kWaitGateEventWordsOff;
[[gnu::always_inline]] inline bool EventCallsOpen() {
  return (LoadPlain(rex::kernel::g_wait_gate) & kEventCallReasons) == 0;
}
[[gnu::always_inline]] inline bool SetWord(rex::thread::EventWord* word) {
  int32_t wake;
  if (!word || !word->Set(&wake)) [[unlikely]]
    return false;
  if (wake) WakeWaiters(*word, wake);
  return true;
}
[[gnu::always_inline]] inline const rex::system::util::HandleWords::Entry* EntryOfHeader(uint8_t* base, uint32_t object,
                                                                                         uint32_t* type) {
  return rex::system::util::g_handle_words.OfHeader(rex::memory::GuestPtr<const uint32_t*>(base, object), object,
                                                    uint32_t(rex::system::kXObjSignature), type);
}
[[gnu::always_inline]] inline rex::thread::EventWord* EventOfHeader(uint8_t* base, uint32_t object) {
  uint32_t type;
  const auto* const entry = EntryOfHeader(base, object, &type);
  return entry && type <= 1 ? LoadPlain(entry->event) : nullptr;
}

}  // namespace rex::kernel::xboxkrnl

#pragma once
/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <atomic>

#include <rex/system/xobject.h>
#include <rex/system/xtypes.h>
#include <rex/thread.h>

namespace rex::system {

// https://www.nirsoft.net/kernel_struct/vista/KEVENT.html
struct X_KEVENT {
  X_DISPATCH_HEADER header;
};
static_assert_size(X_KEVENT, 0x10);

class XEvent : public XObject {
 public:
  static const XObject::Type kObjectType = XObject::Type::Event;

  explicit XEvent(KernelState* kernel_state);
  ~XEvent() override;

  void Initialize(bool manual_reset, bool initial_state);
  void InitializeNative(void* native_ptr, X_DISPATCH_HEADER* header);

  void Query(uint32_t* out_type, uint32_t* out_state);

  int32_t Set(uint32_t priority_increment, bool wait);
  int32_t Pulse(uint32_t priority_increment, bool wait);
  int32_t Reset();
  void Clear();

  // mua-nx (2026-12-04, kevent_guest_reset): before a wait on a manual-reset event the game keeps in its own memory, a
  // signal state the game set to 0 by hand (an inlined KeResetEvent: Marvel: Ultimate Alliance's stream thread,
  // sub_8248C688) resets the host event too.
  // Port 1463 (host code round, 2026-12-27; idea 6627): native_header_ is only set for the events all of this is about.
  void SyncGuestReset() {
    if (native_header_) [[unlikely]] SyncHeaderReset();
  }

  bool Save(stream::ByteStream* stream);
  static object_ref<XEvent> Restore(KernelState* kernel_state, stream::ByteStream* stream);

 protected:
  friend class XObject;  // port 1463: XObject::Wait asks an event for its handle directly
  rex::thread::WaitHandle* GetWaitHandle() override { return event_.get(); }

 private:
  // mua-nx (2026-12-04): the guest header's signal state follows Set / Pulse / Reset while the header still carries
  // this event's stash (so a 0 there before a wait is the game's own reset).
  void WriteGuestState(uint32_t state) {
    if (native_header_) [[unlikely]] WriteHeaderState(state);
  }
  // Port 1672: its word for the imports (rex/system/util/handle_words.h), once it has been set or reset a few times. Races of
  // two threads here cost one try more or less.
  void NoteUse() {
#if defined(__SWITCH__)
    if (!fast_event() && uses_.load(std::memory_order_relaxed) <= kMostUses) CountUse();
#endif
  }
  void CountUse();
  static constexpr uint8_t kMostUses = 64;  // a try at each from the fourth to this one, then no more
  std::atomic<uint8_t> uses_{0};
  void SyncHeaderReset();
  bool Signaled();  // port 1298
  void WriteHeaderState(uint32_t state);
  bool GuestHeaderUsable() const;
  bool manual_reset_ = false;
  X_DISPATCH_HEADER* native_header_ = nullptr;  // the game's KEVENT header, for a native manual-reset event
  std::unique_ptr<rex::thread::Event> event_;
  std::atomic<bool> pulse_latch_checked_{false};  // tekken6-nx (thread_pulse_latch_names)
};

}  // namespace rex::system

/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <atomic>

#include <rex/logging.h>
#include <rex/stream.h>
#include <rex/sys_counters.h>
#include <rex/system/wait_registry.h>
#include <rex/system/xevent.h>
#include <rex/system/xthread.h>
#include <rex/thread_pulse_latch.h>
#include <rex/cvar.h>

#include <cstdio>
#include <string>
#include <vector>

// Port 812 (mua-nx 53c8f885, 2026-12-04, kevent_guest_reset): Marvel: Ultimate Alliance's stream thread resets its
// manual-reset KEVENT by writing 0 to the header's signal state itself (an inlined KeResetEvent) and then waits on it with no
// timeout. The host event never saw that reset, stayed signaled, and the wait returned at once: the thread ran on through
// stale request slots, re-reading old chunks of the level's .zss into the music's XMA buffers while the decoder read them.
REXCVAR_DEFINE_BOOL(kevent_guest_reset, false, "Kernel",
                    "mua-nx: a manual-reset event the game keeps in its own memory follows a reset the game writes "
                    "into its header by hand (an inlined KeResetEvent) before each wait: the header's signal state "
                    "is kept in step with Set / Pulse / Reset, and a 0 there before a wait resets the host event. "
                    "Off by default: it writes guest memory (the header of every such event); a game's toml turns it "
                    "on. false: the header is not read or written after initialisation, as before");

REXCVAR_DEFINE_STRING(thread_pulse_latch_names, "", "Threading",
                      "Comma-separated guest event names whose PulseEvent is latched when nobody waits: the next "
                      "WaitForSingleObject or SignalObjectAndWait on the event takes the latch and returns at once. "
                      "Tekken 6's rain jobs pulse RainCondvar without holding RainMutex and wait on it with no "
                      "predicate: a pulse that landed before the waiter was armed froze the rain stages at 0 fps "
                      "(tekken6-nx's toml sets RainCondvar). Empty (the default) = off: a pulse with no waiter does "
                      "nothing, as Windows. At most 64 pulses are kept per event. Needs thread_event_pulse_exact "
                      "(the Switch's address-wait events)");

namespace rex::system {

namespace {
// Port 803 (tekken6-nx, thread_pulse_latch_names): is `name` in the cvar's list? Parsed once (rex/thread_pulse_latch.h).
bool PulseLatchWanted(const std::string& name) {
  static const std::vector<std::string> names = rex::thread::ParsePulseLatchNames(REXCVAR_GET(thread_pulse_latch_names));
  return !names.empty() && rex::thread::PulseLatchListed(names, name);
}

// One stderr line per latch event: the first 20, then every 100th.
void PulseLatchReport(const char* name, int kind, uint64_t total) {
  if (total > 20 && total % 100 != 0) return;
  if (kind == 0) {
    std::fprintf(stderr, "[pulse_latch] %s: pulse with no waiter latched (%llu total)\n", name,
                 static_cast<unsigned long long>(total));
  } else {
    std::fprintf(stderr, "[pulse_latch] %s: consumed by guest thread %u (%llu total)\n", name,
                 XThread::IsInThread() ? XThread::GetCurrentThreadId() : 0u,
                 static_cast<unsigned long long>(total));
  }
}
}  // namespace

XEvent::XEvent(KernelState* kernel_state) : XObject(kernel_state, kObjectType) {}

XEvent::~XEvent() = default;

void XEvent::Initialize(bool manual_reset, bool initial_state) {
  assert_false(event_);

  this->CreateNative<X_KEVENT>();

  if (manual_reset) {
    event_ = rex::thread::Event::CreateManualResetEvent(initial_state);
  } else {
    event_ = rex::thread::Event::CreateAutoResetEvent(initial_state);
  }
  assert_not_null(event_);
}

void XEvent::InitializeNative(void* native_ptr, X_DISPATCH_HEADER* header) {
  assert_false(event_);

  switch (header->type) {
    case 0x00:  // EventNotificationObject (manual reset)
      manual_reset_ = true;
      break;
    case 0x01:  // EventSynchronizationObject (auto reset)
      manual_reset_ = false;
      break;
    default:
      assert_always();
      return;
  }

  bool initial_state = header->signal_state ? true : false;
  if (manual_reset_) {
    event_ = rex::thread::Event::CreateManualResetEvent(initial_state);
  } else {
    event_ = rex::thread::Event::CreateAutoResetEvent(initial_state);
  }
  assert_not_null(event_);
  native_header_ = header;  // port 812: kevent_guest_reset
}

// Port 812 (mua-nx, kevent_guest_reset): only a manual-reset native event, and only while its header still carries this
// event's stash (memory the game freed and reused is not written).
bool XEvent::GuestHeaderUsable() const {
  static const bool on = REXCVAR_GET(kevent_guest_reset);
  if (!on || !native_header_ || !manual_reset_) return false;
  return native_header_->wait_list_flink == kXObjSignature && native_header_->wait_list_blink == handle();
}

void XEvent::WriteGuestState(uint32_t state) {
  if (GuestHeaderUsable()) native_header_->signal_state = state;
}

void XEvent::SyncGuestReset() {
  if (!GuestHeaderUsable() || native_header_->signal_state != 0) return;
  // The header says reset. If the host event is still signaled, the game reset it by hand: follow it.
  if (rex::thread::Wait(event_.get(), false, std::chrono::milliseconds(0)) == rex::thread::WaitResult::kSuccess) {
    // A Set from another thread between the zero wait and here wrote 1 to the header first: then it is not a reset.
    if (native_header_->signal_state != 0) return;
    event_->Reset();  // a manual-reset event stays signaled through the zero wait above, so reset it here
    static std::atomic<uint32_t> told{0};
    if (told.fetch_add(1, std::memory_order_relaxed) < 8)
      REXSYS_INFO("[kevent_guest_reset] event {:08X}: reset by the game in its header, host event reset to match",
                  handle());
  }
}

void XEvent::Query(uint32_t* out_type, uint32_t* out_state) {
  if (out_type) {
    *out_type = manual_reset_ ? 0x00 : 0x01;
  }
  if (out_state) {
    // Query the live host event, not the stale guest header
    auto result = rex::thread::Wait(event_.get(), false, std::chrono::milliseconds(0));
    if (result == rex::thread::WaitResult::kSuccess) {
      *out_state = 1;
      // Re-signal since we consumed the signal by waiting
      event_->Set();
    } else {
      *out_state = 0;
    }
  }
}

int32_t XEvent::Set(uint32_t priority_increment, bool wait) {
  REX_SYS_CENSUS(rex::syscount::kCensusEventSet, 1);
  // blur-nx (2026-11-14, rex/system/wait_registry.h): the stall dumps' record of this set.
  waitreg::NoteSignalOf(this, waitreg::kSet);
  WriteGuestState(1);  // port 812: kevent_guest_reset (before the host set: a waiter that wakes sees 1)
  event_->Set();
  return 1;
}

int32_t XEvent::Pulse(uint32_t priority_increment, bool wait) {
  REX_SYS_CENSUS(rex::syscount::kCensusEventPulse, 1);                  // port 405
  REX_SYS_SWITCH_COUNT(rex::syscount::kSwitchEventPulse, 1);            // port 405
  waitreg::NoteSignalOf(this, waitreg::kPulse);
  // tekken6-nx (2026-11-21, thread_pulse_latch_names): the name is matched once, at the first pulse (the name is set
  // after Initialize, by SetAttributes).
  if (!pulse_latch_checked_.load(std::memory_order_acquire) &&
      !pulse_latch_checked_.exchange(true, std::memory_order_acq_rel)) {
    if (PulseLatchWanted(name())) {
      event_->EnablePulseLatch(name().c_str(), &PulseLatchReport);
      std::fprintf(stderr, "[pulse_latch] %s: latch enabled (handle %08X)\n", name().c_str(), handle());
    }
  }
  event_->Pulse();
  WriteGuestState(0);  // port 812: kevent_guest_reset (a pulse leaves the event reset)
  return 1;
}

int32_t XEvent::Reset() {
  waitreg::NoteSignalOf(this, waitreg::kReset);
  event_->Reset();
  WriteGuestState(0);  // port 812
  return 1;
}

void XEvent::Clear() {
  waitreg::NoteSignalOf(this, waitreg::kReset);
  event_->Reset();
  WriteGuestState(0);  // port 812
}

bool XEvent::Save(stream::ByteStream* stream) {
  REXSYS_DEBUG("XEvent {:08X} ({})", handle(), manual_reset_ ? "manual" : "auto");
  SaveObject(stream);

  bool signaled = true;
  auto result = rex::thread::Wait(event_.get(), false, std::chrono::milliseconds(0));
  if (result == rex::thread::WaitResult::kSuccess) {
    signaled = true;
  } else if (result == rex::thread::WaitResult::kTimeout) {
    signaled = false;
  } else {
    assert_always();
  }

  if (signaled) {
    // Reset the event in-case it's an auto-reset.
    event_->Set();
  }

  stream->Write<bool>(signaled);
  stream->Write<bool>(manual_reset_);

  return true;
}

object_ref<XEvent> XEvent::Restore(KernelState* kernel_state, stream::ByteStream* stream) {
  auto evt = new XEvent(nullptr);
  evt->kernel_state_ = kernel_state;

  evt->RestoreObject(stream);
  bool signaled = stream->Read<bool>();
  evt->manual_reset_ = stream->Read<bool>();

  if (evt->manual_reset_) {
    evt->event_ = rex::thread::Event::CreateManualResetEvent(false);
  } else {
    evt->event_ = rex::thread::Event::CreateAutoResetEvent(false);
  }
  assert_not_null(evt->event_);

  if (signaled) {
    evt->event_->Set();
  }

  return object_ref<XEvent>(evt);
}

}  // namespace rex::system

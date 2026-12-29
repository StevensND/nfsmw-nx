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

#include <rex/assert.h>
#include <rex/cvar.h>
#include <rex/latched_switch.h>  // port 1178
#include <rex/logging.h>
#include <rex/stream.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xnotifylistener.h>

// Port 523 (lp3-nx): a listener asked for one notification id it does not hold, while it holds others, stops being
// signalled until the next notification arrives (the others are kept: a get-any still returns them).
REXCVAR_DEFINE_BOOL(lp3_notify_unmatched_reset, true, "Kernel",
                    "XNotifyGetNext asking a listener for one id it does not hold, while other notifications wait in it, "
                    "clears the listener's signal (the notifications are kept; the next one sets it again). Wwise asks "
                    "only for XN_XMP_PLAYBACKCONTROLLERCHANGED and waits on the listener with its own events: left "
                    "signalled by the other ids, the listener won every wait and Lost Planet 3's sound thread spun at "
                    "100 % (lp3-nx). false: as Xenia, signalled while anything waits")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::system {

XNotifyListener::XNotifyListener(KernelState* kernel_state) : XObject(kernel_state, kObjectType) {}

constinit std::atomic<uint32_t> XNotifyListener::waiting_anywhere_{0};

XNotifyListener::~XNotifyListener() {
  waiting_anywhere_.fetch_sub(waiting_.load(std::memory_order_relaxed), std::memory_order_relaxed);  // port 1694
}

void XNotifyListener::Initialize(uint64_t mask, uint32_t max_version) {
  assert_false(wait_handle_);

  wait_handle_ = rex::thread::Event::CreateManualResetEvent(false);
  assert_not_null(wait_handle_);
  mask_ = mask;
  max_version_ = max_version;

  kernel_state_->RegisterNotifyListener(this);
}

void XNotifyListener::EnqueueNotification(XNotificationID id, uint32_t data) {
  auto key = XNotificationKey(id);
  // Ignore if the notification doesn't match our mask.
  if ((mask_ & uint64_t(1ULL << key.mask_index)) == 0) {
    return;
  }
  // Ignore if the notification is too new.
  if (key.version > max_version_) {
    return;
  }
  auto global_lock = global_critical_region_.Acquire();
  notifications_.push_back(std::pair<XNotificationID, uint32_t>(id, data));
  CountWaiting();
  wait_handle_->Set();
}

bool XNotifyListener::DequeueWaiting(XNotificationID* out_id, uint32_t* out_data) {
  auto global_lock = global_critical_region_.Acquire();
  bool dequeued = false;
  if (notifications_.size()) {
    dequeued = true;
    auto it = notifications_.begin();
    *out_id = it->first;
    *out_data = it->second;
    notifications_.erase(it);
    CountWaiting();
    if (!notifications_.size()) {
      wait_handle_->Reset();
    }
  }
  return dequeued;
}

bool XNotifyListener::DequeueWaiting(XNotificationID id, uint32_t* out_data) {
  auto global_lock = global_critical_region_.Acquire();
  if (!notifications_.size()) {
    return false;
  }
  bool dequeued = false;
  for (auto it = notifications_.begin(); it != notifications_.end(); ++it) {
    if (it->first != id) {
      continue;
    }
    dequeued = true;
    *out_data = it->second;
    notifications_.erase(it);
    CountWaiting();
    if (!notifications_.size()) {
      wait_handle_->Reset();
    }
    break;
  }
  // Port 523 (lp3-nx, lp3_notify_unmatched_reset): none of that id, others waiting: the signal cleared, the others kept.
  static std::atomic<int8_t> unmatched_reset_slot{0};  // port 1178
  const bool unmatched_reset =
      ::rex::LatchedFlag(unmatched_reset_slot, [] { return bool(REXCVAR_GET(lp3_notify_unmatched_reset)); });
  if (!dequeued && unmatched_reset && wait_handle_) {
    wait_handle_->Reset();
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1, std::memory_order_relaxed) < 4)
      REXSYS_INFO("[notify] listener {:08X}: asked for id {:#x}, {} other notification(s) waiting (the first {:#x}): "
                  "its signal cleared, the notifications kept (lp3_notify_unmatched_reset)",
                  handle(), uint32_t(id), notifications_.size(), uint32_t(notifications_.front().first));
  }
  return dequeued;
}

bool XNotifyListener::Save(stream::ByteStream* stream) {
  SaveObject(stream);

  stream->Write(mask_);
  stream->Write(max_version_);
  stream->Write(notifications_.size());
  for (auto pair : notifications_) {
    stream->Write<uint32_t>(pair.first);
    stream->Write<uint32_t>(pair.second);
  }

  return true;
}

object_ref<XNotifyListener> XNotifyListener::Restore(KernelState* kernel_state,
                                                     stream::ByteStream* stream) {
  auto notify = new XNotifyListener(nullptr);
  notify->kernel_state_ = kernel_state;

  notify->RestoreObject(stream);

  auto mask = stream->Read<uint64_t>();
  auto max_version = stream->Read<uint32_t>();
  notify->Initialize(mask, max_version);

  auto notification_count_ = stream->Read<size_t>();
  for (size_t i = 0; i < notification_count_; i++) {
    std::pair<XNotificationID, uint32_t> pair;
    pair.first = stream->Read<uint32_t>();
    pair.second = stream->Read<uint32_t>();
    notify->notifications_.push_back(pair);
  }
  notify->CountWaiting();

  return object_ref<XNotifyListener>(notify);
}

}  // namespace rex::system

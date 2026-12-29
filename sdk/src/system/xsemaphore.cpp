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

#include <rex/logging.h>
#include <rex/stream.h>
#include <rex/sys_counters.h>
#include <rex/system/guest_wait_priority.h>
#include <rex/system/kernel_state.h>
#include <rex/system/wait_registry.h>
#include <rex/system/xsemaphore.h>
#include <rex/thread/unheld_wait.h>  // port 1677

namespace rex::system {

XSemaphore::XSemaphore(KernelState* kernel_state) : XObject(kernel_state, kObjectType) {}

// Port 1677 (rex/thread/unheld_wait.h): a thread may be waiting on the word without a reference to this object, as on an event's: the
// word forgets its owner before anything of the object goes.
XSemaphore::~XSemaphore() {
  if (rex::thread::SemaphoreWord* const word = fast_semaphore(); word && word->lasting())
    rex::thread::WordOwners::Leave(*word, [this] { semaphore_.reset(); });
}

// Game-code batch 4, idea 256: the count's word for the imports; port 1670: and for each handle the object has.
void XSemaphore::PublishFastWord() {
  if (!semaphore_) return;
  fast_semaphore_ = semaphore_->fast_word();
  if (fast_semaphore_) fast_semaphore_->SetOwner(static_cast<XObject*>(this));  // port 1677 (before its address is given out)
  if (fast_semaphore_ && kernel_state_) kernel_state_->object_table()->PublishWord(this);
}

bool XSemaphore::Initialize(int32_t initial_count, int32_t maximum_count) {
  assert_false(semaphore_);

  CreateNative(sizeof(X_KSEMAPHORE));

  maximum_count_ = maximum_count;
  semaphore_ = rex::thread::Semaphore::Create(initial_count, maximum_count);
  PublishFastWord();
  return !!semaphore_;
}

bool XSemaphore::InitializeNative(void* native_ptr, X_DISPATCH_HEADER* header) {
  assert_false(semaphore_);

  auto semaphore = reinterpret_cast<X_KSEMAPHORE*>(native_ptr);
  maximum_count_ = semaphore->limit;
  semaphore_ = rex::thread::Semaphore::Create(semaphore->header.signal_state, semaphore->limit);
  PublishFastWord();
  return !!semaphore_;
}

bool XSemaphore::ReleaseSemaphore(int32_t release_count, int32_t* out_previous_count) {
  REX_SYS_CENSUS(rex::syscount::kCensusSemRelease, 1);
  int32_t previous_count = 0;
  // blur-nx (2026-11-14, rex/system/wait_registry.h): the stall dumps' record of this release.
  waitreg::NoteSignalOf(this, waitreg::kRelease);
  NoteGuestWaitPriority(this, true);  // port 1002 (off): a releaser of the main thread's semaphore
  bool success = semaphore_->Release(release_count, &previous_count);
  if (out_previous_count) {
    *out_previous_count = previous_count;
  }
  return success;
}

bool XSemaphore::Save(stream::ByteStream* stream) {
  if (!SaveObject(stream)) {
    return false;
  }

  // Get the free number of slots from the semaphore.
  uint32_t free_count = 0;
  while (rex::thread::Wait(semaphore_.get(), false, std::chrono::milliseconds(0)) ==
         rex::thread::WaitResult::kSuccess) {
    free_count++;
  }

  REXSYS_DEBUG("XSemaphore {:08X} (count {}/{})", handle(), free_count, maximum_count_);

  // Restore the semaphore back to its previous count.
  semaphore_->Release(free_count, nullptr);

  stream->Write(maximum_count_);
  stream->Write(free_count);

  return true;
}

object_ref<XSemaphore> XSemaphore::Restore(KernelState* kernel_state, stream::ByteStream* stream) {
  auto sem = new XSemaphore(nullptr);
  sem->kernel_state_ = kernel_state;

  if (!sem->RestoreObject(stream)) {
    return nullptr;
  }

  sem->maximum_count_ = stream->Read<uint32_t>();
  auto free_count = stream->Read<uint32_t>();
  REXSYS_DEBUG("XSemaphore {:08X} (count {}/{})", sem->handle(), free_count, sem->maximum_count_);

  sem->semaphore_ = rex::thread::Semaphore::Create(free_count, sem->maximum_count_);
  assert_not_null(sem->semaphore_);

  return object_ref<XSemaphore>(sem);
}

}  // namespace rex::system

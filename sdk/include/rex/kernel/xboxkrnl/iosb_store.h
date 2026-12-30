// Port 1012 (tw2de_nx 3e6437219, 2026-12-26): an I/O status block written so that a guest thread which polls it on
// another core never sees the new status with the old byte count. Tested by tools/tests/iosb_store_test.cpp.
#pragma once

#include <atomic>
#include <cstdint>

namespace rex::kernel::xboxkrnl {

// 'iosb' has the big-endian fields 'status' and 'information' (X_IO_STATUS_BLOCK). NT's I/O manager writes the count
// first too. 'status_last' false: the status first and no fence, as before the port.
template <typename Iosb>
inline void StoreIoStatus(Iosb* iosb, uint32_t status, uint32_t information, bool status_last) {
  if (!iosb) {
    return;
  }
  if (!status_last) {
    iosb->status = status;
    iosb->information = information;
    return;
  }
  iosb->information = information;
  std::atomic_thread_fence(std::memory_order_release);  // the bytes read and the count, before the status
  iosb->status = status;
}

}  // namespace rex::kernel::xboxkrnl

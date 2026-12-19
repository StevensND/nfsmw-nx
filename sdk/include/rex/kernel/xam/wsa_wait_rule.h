// Port 605 (2026-12-08; kanelynch-nx c06723c): NetDll_WSAWaitForMultipleEvents' rules (xam_net.cpp,
// net_overlapped_exact), pure, with a host test (tools/tests/wsa_wait_rule_test.cpp). Winsock's semantics: fWaitAll
// picks NT's wait type (NT: 0 = all, 1 = any), the timeout is in milliseconds (0xFFFFFFFF: none) and the result is
// WSA_WAIT_EVENT_0 + the index, WSA_WAIT_TIMEOUT, WSA_WAIT_IO_COMPLETION or WSA_WAIT_FAILED.
#pragma once

#include <algorithm>
#include <cstdint>

namespace rex::kernel::xam::wsa_wait {

constexpr uint32_t kInfinite = 0xFFFFFFFFu;
constexpr uint32_t kWaitTimeout = 258;       // WSA_WAIT_TIMEOUT
constexpr uint32_t kWaitIoCompletion = 192;  // WSA_WAIT_IO_COMPLETION
constexpr uint32_t kWaitFailed = 0xFFFFFFFFu;  // WSA_WAIT_FAILED
constexpr uint32_t kSliceMs = 10;            // a slice of the wait (the offline sockets' receives polled before each)

// The NT statuses the rule reads (ntstatus.h): STATUS_WAIT_0 + n, STATUS_ABANDONED_WAIT_0 + n, STATUS_USER_APC,
// STATUS_ALERTED, STATUS_TIMEOUT.
constexpr uint32_t kStatusAbandoned0 = 0x80, kStatusUserApc = 0xC0, kStatusAlerted = 0x101, kStatusTimeout = 0x102;

constexpr uint32_t NtWaitType(uint32_t wait_all) { return wait_all ? 0u : 1u; }

// The next slice's length; left_ms is what is left of a finite timeout.
constexpr uint32_t SliceMs(bool forever, uint32_t left_ms) { return forever ? kSliceMs : std::min(left_ms, kSliceMs); }

struct Step {
  bool done = false;      // false: wait another slice
  bool failed = false;    // done with WSA_WAIT_FAILED (the caller sets the error from the status)
  uint32_t value = 0;     // the result when done
};

// One slice's NT status. A timeout of a slice goes on (finite: left_ms counts down, the last slice's timeout ends it).
inline Step OnStatus(uint32_t status, bool forever, uint32_t& left_ms, uint32_t slice_ms) {
  if (status == kStatusTimeout) {
    if (!forever) {
      left_ms -= std::min(left_ms, slice_ms);
      if (left_ms == 0) return {true, false, kWaitTimeout};
    }
    return {};
  }
  if (status == kStatusAlerted || status == kStatusUserApc) return {true, false, kWaitIoCompletion};
  if (status & 0x80000000u) return {true, true, kWaitFailed};
  if (status < 64) return {true, false, status};  // WSA_WAIT_EVENT_0 + the index
  if (status >= kStatusAbandoned0 && status < kStatusAbandoned0 + 64) return {true, false, status};  // as Windows
  return {true, false, 0};
}

}  // namespace rex::kernel::xam::wsa_wait

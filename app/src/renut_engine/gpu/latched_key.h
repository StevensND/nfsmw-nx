// Port 1441 (host code round, 2026-12-27): a switch latched from its key, as one byte: 0 not latched yet, 1 off, 2 on.
//
// The latched structs (banjo_renut_tuning.h's Latched, ultimate.h's, ssasr_host50.h's, host_batch.h's) each kept a 'ready'
// flag beside plain bools: every read loaded the flag, tested it, then loaded the switch and tested that. Here the byte
// itself says whether it was latched: one load, and one test when the switch has its usual value (kUsually, the key's
// default; both values are right, the other one costs a second test). A byte not latched yet calls the struct's latch
// function (out of line, cold), as the unset flag did, and is read again: the first read still sees the settings
// file's value. That latch function has to write every switch of its struct (tools/tests/latched_key_test.py): the read
// goes back to its beginning after it (two instructions at each place, not five and a copy of the test). A second thread that reads meanwhile finds either the value or 0 and latches too; a flag read without
// an acquire before its value could show "off" for a switch that is on.
// A copy (a lambda that returns the switch) latches first: a copy of a 0 could never be latched.
#pragma once

#include <cstdint>

namespace renut::gpu {

template <void (*LatchAll)(), bool kUsually = true>
struct LatchedKey {
  uint8_t v = 0;

  LatchedKey() = default;
  [[gnu::always_inline]] LatchedKey(const LatchedKey &other) : v(bool(other) ? 2 : 1) {}
  [[gnu::always_inline]] LatchedKey &operator=(const LatchedKey &other) { return *this = bool(other); }

  [[gnu::always_inline]] operator bool() const {
    for (;;) {
      const uint8_t now = v;
      if constexpr (kUsually) {
        if (now & 2)
          return true;
        if (now & 1) [[likely]]
          return false;
      } else {
        if (now & 1)
          return false;
        if (now & 2) [[likely]]
          return true;
      }
      LatchAll();
    }
  }
  // On, or not latched yet: for a call that asks again itself (RENUT_COUNTED): one test and no way to the latch function.
  [[gnu::always_inline]] bool MaybeOn() const { return !(v & 1); }
  [[gnu::always_inline]] LatchedKey &operator=(bool on) {
    v = on ? 2 : 1;
    return *this;
  }
};

}  // namespace renut::gpu

// Port 459 (2026-11-30; a sweep of the tree for hot-path costs): a key read once and kept in a
// constant-initialised atomic word, read relaxed. A function-local `static const bool x = REXCVAR_GET(...)` in a file
// built with thread-safe statics (the SDK, and the app's files outside -fno-threadsafe-statics) costs a load-acquire of
// its guard and a branch at every call; this costs a plain load. Exact for init-only keys: a late latch (two threads
// at the first call both reading the key) stores the same value. The app's renut::gpu::LatchedSwitch
// (backend/latched_switch.h) is the same for a bool.
#pragma once

#include <atomic>
#include <cstdint>
#include <limits>

#include <rex/hot_data.h>  // port 1462: the read as one instruction less (LoadPlain)

namespace rex {

// 0: not read yet; 1: true; -1: false.
template <typename F>
[[gnu::always_inline]] inline bool LatchedFlag(std::atomic<int8_t>& slot, F&& compute) {
  int8_t v = LoadPlain(slot);
  if (v == 0) [[unlikely]] {
    v = compute() ? 1 : -1;
    slot.store(v, std::memory_order_relaxed);
  }
  return v > 0;
}

// An int32_t (or anything that fits one), INT64_MIN: not read yet.
template <typename F>
[[gnu::always_inline]] inline int32_t LatchedInt(std::atomic<int64_t>& slot, F&& compute) {
  int64_t v = LoadPlain(slot);
  if (v == std::numeric_limits<int64_t>::min()) [[unlikely]] {
    v = int64_t(int32_t(compute()));
    slot.store(v, std::memory_order_relaxed);
  }
  return int32_t(v);
}

}  // namespace rex

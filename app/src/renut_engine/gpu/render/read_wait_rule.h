/**
 * @file    gpu/render/read_wait_rule.h
 * @brief   Port 549 (fnxf_xiii-2, 2026-11-10; hardened): when a file read into guest memory first lets the memexports
 *          recorded before it write that memory (render/draw.cpp BeforeGuestFileRead). Checked by
 *          tools/tests/read_wait_rule_test.cpp.
 *
 * The game frees memory its GPU kernels wrote (FF XIII-2's save menu cards) and reads the next file into it; on the
 * console the kernels were done long before the read, here they ran after it and the old picture came back over the new.
 * Only while memexports are in use: a draw with exports recorded within the last `window_ms`.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr int64_t kReadWaitWindowMs = 2000;

// The read waits: the key on, something read, and the last export draw recorded at most window_ms before now (a time
// from before the last export, as when the clock went back, does not count: no wait).
constexpr bool ReadWaitWanted(bool on, uint32_t bytes, int64_t now_ms, int64_t last_export_ms,
                              int64_t window_ms = kReadWaitWindowMs) {
  if (!on || !bytes || window_ms <= 0)
    return false;
  const int64_t age = now_ms - last_export_ms;
  return age >= 0 && age <= window_ms;
}

}  // namespace renut::gpu

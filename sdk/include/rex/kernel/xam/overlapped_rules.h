// Ports 1010 and 1011 (2026-12-26): the pure rules of two races between a deferred overlapped call and its caller.
// Tested by tools/tests/overlapped_rules_test.cpp.
#pragma once

#include <cstdint>

namespace rex::kernel::xam {

// Port 1010 (kanelynch-nx, spongebob-nx): is a guest output pointer in the calling thread's own stack? Such an output
// must be written before the call returns: the caller's frame is gone after it. 'r1' is the caller's stack pointer,
// 'limit' / 'base' the thread's stack (low / high address, KTHREAD). When r1 lies outside them (a fiber's stack the
// kernel was not told of) nothing is known about the stack, and any output counts as being on it (the safe answer).
constexpr bool OutputOnCallerStack(uint32_t output, uint32_t r1, uint32_t limit, uint32_t base) {
  if (output == 0) {
    return false;
  }
  if (limit == 0 || base <= limit || r1 < limit || r1 >= base) {
    return true;
  }
  return output >= limit && output < base;
}

// Port 1011 (tw2de_nx): what is left to wait before a headless dialog answers. 'min_ms' is
// xam_ui_min_answer_ms, 'delay_ms' what every deferred call waits already (kernel_deferred_overlapped_delay_ms).
constexpr int32_t HeadlessAnswerWaitMs(int32_t min_ms, int32_t delay_ms) {
  constexpr int32_t kMost = 1000;  // the one dispatch thread sleeps: a typing error must not stop it for minutes
  if (min_ms > kMost) {
    min_ms = kMost;
  }
  const int32_t left = min_ms - (delay_ms > 0 ? delay_ms : 0);
  return left > 0 ? left : 0;
}

}  // namespace rex::kernel::xam

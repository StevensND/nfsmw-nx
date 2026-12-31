// Port 1271 (MPayne3-nx, maafeu, 2026-12-26; switch_thread_name_trampoline): the address an unnamed guest thread is named
// by (XT@<address>#<id>). An engine that starts every thread of its own at one function (RAGE's trampoline, which calls
// the thread's function from the structure it is handed) gives them all one name, so the profile and the keys
// switch_thread_cores / switch_thread_priorities cannot tell them apart; the structure's first word can.
// tools/tests/thread_name_rule_test.cpp.
#pragma once

#include <cstdint>

namespace rex::system {

// first_word: reads the guest word at an address, false when it cannot be read. is_function: whether a guest address is a
// registered function's. Whatever does not hold: the start address, as before.
template <typename FirstWord, typename IsFunction>
uint32_t ThreadNameStart(uint32_t trampoline, uint32_t start, uint32_t context, FirstWord&& first_word,
                         IsFunction&& is_function) {
  if (trampoline == 0 || start != trampoline || context == 0 || (context & 3) != 0) return start;
  uint32_t function = 0;
  if (!first_word(context, &function)) return start;
  return function != 0 && (function & 3) == 0 && is_function(function) ? function : start;
}

}  // namespace rex::system

/**
 * @file        kernel/xam/keyboard_rules.h
 * @brief       Port 830 (pes13-nx): when the Switch's system keyboard may be opened, and the pad keyboard's grid
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * pes13-nx (2026-12-10, GPL-3.0, f44d36ae): on a console the whole system fell (fatal in `hid`, 0x10801, kernel
 * LimitReached) whenever the system keyboard (swkbd) opened with too little free in the System memory pool (it failed
 * with 3.2 and 3.375 MB free, worked with 3.6 MB and more). Below a limit the game's own keyboard is shown instead.
 * Pure rules, no platform code, so tools/tests/keyboard_rules_test.cpp can check them.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace rex::kernel::xam {

// What SwitchSystemPoolFree() answers when the pool cannot be read (no such SVC for this process, a failed call).
inline constexpr uint64_t kSystemPoolUnknown = UINT64_MAX;

// May the system keyboard be opened? min_free 0 turns the check off; an unreadable pool is no reason to refuse (the
// keyboard worked before this check existed).
constexpr bool SystemKeyboardAllowed(uint64_t system_pool_free, uint32_t min_free) {
  return min_free == 0 || system_pool_free == kSystemPoolUnknown || system_pool_free >= min_free;
}

// Free bytes of a pool from its two counters; unknown when the counters make no sense (used above total).
constexpr uint64_t PoolFreeBytes(uint64_t total, uint64_t used) {
  return used > total ? kSystemPoolUnknown : total - used;
}

// The pad keyboard's most characters: the game's buffer holds length - 1, the dialog is made with length + 1.
constexpr size_t PadKeyboardMaxChars(size_t dialog_max_length) {
  return dialog_max_length > 2 ? dialog_max_length - 2 : 1;
}

// Moves a cursor by one step round a row of 'size' keys (size 0 stays at 0). step is -1 or +1.
constexpr int PadKeyboardWrap(int index, int step, int size) {
  return size <= 0 ? 0 : (index + step % size + size) % size;
}

// Port 1033 (burnout-nx, 2026-12-26): XamShowKeyboardUI's flags are the sets of characters the game takes, or'd together. A
// field for a name that also takes digits (0x64: gamertag, numeric, alphabet) got a number pad: no name could be typed.
inline constexpr uint32_t kVkbdDigitSets = 0x08 | 0x10 | 0x20;  // phone, IP address, numeric
// Full, e-mail, gamertag, alphabet, subscription; the Japanese, Korean, Chinese and Russian sets.
inline constexpr uint32_t kVkbdLetterSets = 0x01 | 0x02 | 0x04 | 0x40 | 0x100 | 0x0001F000;

// digits_only (switch_keyboard_numpad_digits_only): false, any set of digits gets the number pad, as before.
constexpr bool KeyboardNumberPad(uint32_t flags, bool digits_only) {
  return (flags & kVkbdDigitSets) != 0 && !(digits_only && (flags & kVkbdLetterSets));
}

}  // namespace rex::kernel::xam

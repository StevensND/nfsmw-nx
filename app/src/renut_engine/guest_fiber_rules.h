/**
 * @file    renut_engine/guest_fiber_rules.h
 * @brief   Port 526 (lp3-nx, 2026-11-24): the pure decisions of renut_engine/guest_fibers.cpp, apart so
 *          tools/tests/guest_fiber_rules_test.cpp can check them.
 */
#pragma once

#include <cstdint>
#include <string_view>

namespace renut::guest_fibers {

// A guest address a thread object or a fiber context can be at: word-aligned, above the first 64 KB and below the top
// 64 KB (the guest's null page and its kernel's top). Anything else is not read: the game's own code runs instead.
inline bool PlausibleGuestAddress(uint32_t a) {
  return a >= 0x10000u && a < 0xFFFF0000u && (a & 3u) == 0;
}

// "8330FE20", "0x8330FE20" or "sub_8330FE20" (any case): the address; 0 for empty or bad text, or one that is not
// plausible.
inline uint32_t ParseGuestAddress(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
    s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
    s.remove_suffix(1);
  if (s.size() > 4 && (s.substr(0, 4) == "sub_" || s.substr(0, 4) == "SUB_"))
    s.remove_prefix(4);
  else if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
    s.remove_prefix(2);
  if (s.empty() || s.size() > 8)
    return 0;
  uint32_t v = 0;
  for (char c : s) {
    uint32_t d;
    if (c >= '0' && c <= '9')
      d = uint32_t(c - '0');
    else if (c >= 'a' && c <= 'f')
      d = uint32_t(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F')
      d = uint32_t(c - 'A' + 10);
    else
      return 0;
    v = (v << 4) | d;
  }
  return PlausibleGuestAddress(v) ? v : 0;
}

// A context that has a host fiber, switched out with r1 'stored_r1' written at +48; the game's context now holds
// 'guest_r1' there. Different: the game made a new fiber in that memory (CreateFiber wrote a new stack pointer after a
// DeleteFiber), and the old host fiber must not be resumed (lp3-nx's version resumed it).
inline bool ContextRemade(bool have_record, uint64_t stored_r1, uint64_t guest_r1) {
  return have_record && stored_r1 != guest_r1;
}

// What a new fiber runs. Its context's lr ('entry') is where the XDK's SwitchToFiber would return to: for a fiber
// made by CreateFiber, a start stub inside the game's code (Lost Planet 3: 0x8330FE20, `mr r3,r31; bl 0x83300CF8`)
// that recompiled code cannot be entered at. With the stub and its call set and 'entry' the stub, the call runs with
// r3 = r31 (*run = stub_call, true); otherwise the function at 'entry' runs (*run = entry, false). 0 for no plausible
// address (the switch is then left to the game's code).
inline bool ChooseStart(uint32_t entry, uint32_t stub, uint32_t stub_call, uint32_t *run) {
  if (stub && stub_call && entry == stub) {
    *run = stub_call;
    return true;
  }
  *run = PlausibleGuestAddress(entry) ? entry : 0;
  return false;
}

}  // namespace renut::guest_fibers

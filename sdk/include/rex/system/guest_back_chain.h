/**
 * @file    rex/system/guest_back_chain.h
 * @brief   Port 1303 (PES18-NX, JohnJames29, 2026-12-27): the callers of a guest function by its stack's back chain, for the log
 *          before a stop. The Xbox 360 compilers' frames hold the caller's r1 in their first word and the caller's return
 *          address 8 bytes under that r1. Only words inside the thread's own stack are read, each frame above the last one, so
 *          a broken chain ends the walk. Tested by tools/tests/guest_back_chain_test.cpp.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace rex::system {

// The return addresses from r1 up, nearest first, at most 'most'; how many there are. [end, top): the thread's stack (the KPCR's
// stack_end_ptr at r13 + 0x74 and stack_base_ptr at r13 + 0x70). 'read' gives the word at a guest address inside it.
template <typename Read>
size_t WalkGuestBackChain(uint32_t r1, uint32_t end, uint32_t top, Read&& read, uint32_t* out, size_t most) {
  size_t n = 0;
  if (top <= end || top - end > 0x4000000u || top < 16) return 0;  // (no thread has a stack of 64 MB)
  uint32_t sp = r1;
  while (n < most) {
    if (sp < end || sp > top - 4 || (sp & 3)) break;
    const uint32_t up = read(sp);
    if (up <= sp || (up & 3) || up > top || up - sp < 8 || up - 8 < end) break;
    out[n++] = read(up - 8);
    sp = up;
  }
  return n;
}

}  // namespace rex::system

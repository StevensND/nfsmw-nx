/**
 * Port 1004 (spongebob-nx and kanelynch-nx, iqbalriz, from gtav-nx 45de3d7b, 2026-12-26; hardened): the handle the host keeps
 * in the object header in front of a guest block it made (XObject::CreateNative), read from the block's guest address.
 * Checked by tools/tests/object_header_rule_test.cpp.
 *
 * A block starts a page of its own (Memory::SystemHeapAlloc) with the header, the object right after it. An address without
 * room for that header before it on its page is therefore none, and for the others nothing but the page the caller reads
 * anyway is read. The caller accepts the object the handle names only when it names this very address (guest_object()).
 */
#pragma once

#include <cstdint>

namespace rex::system {

// 0: no handle there. `read` takes a guest address and gives the big-endian word there in the host's order; `handle_back`:
// how far in front of the object the handle is.
template <typename Read>
uint32_t HandleInFront(uint32_t object_address, uint32_t header_size, uint32_t handle_back, uint32_t handle_base, Read read) {
  if ((object_address & 0xFFFu) < header_size || handle_back < 4 || handle_back > header_size) return 0;
  const uint32_t handle = read(object_address - handle_back);
  return handle >= handle_base && handle != 0xFFFFFFFFu ? handle : 0;
}

}  // namespace rex::system

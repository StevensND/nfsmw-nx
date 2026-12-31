#pragma once
// Port 1222 (fh1-nx, KazekiKitten, 2026-12-26): what NetDll_select takes from a guest set. A set of more than 64 wrote past
// the host's 64 places (only an assert stood there, and the shipped build has none), and a handle that is no socket cut the
// set short without a word: the sockets behind it were never waited for. The console answers WSAENOTSOCK then.
#include <cstdint>

namespace rex::kernel::xam {

constexpr uint32_t kSelectSetMost = 64;          // the console's FD_SETSIZE: fd_array's size
constexpr uint32_t kSelectNoSocket = 0xFFFFFFFF;  // INVALID_SOCKET ends the set, as before

// handle_at(i): the guest's i-th handle; take(place, handle): puts that socket into the host's place, false if it is none.
// Returns how many were taken, -1 when one of them is no socket.
template <class HandleAt, class Take>
int LoadSelectSet(uint32_t guest_count, HandleAt&& handle_at, Take&& take) {
  const uint32_t count = guest_count < kSelectSetMost ? guest_count : kSelectSetMost;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t handle = handle_at(i);
    if (handle == kSelectNoSocket) return int(i);
    if (!take(i, handle)) return -1;
  }
  return int(count);
}

// Port 2074 (tf2rotf-nx, mzy1996, 2026-12-28; the fix 24 of its Transformers3DOTM-NX): a select with no socket in any of its
// sets. Winsock, whose rules XNet follows and which the PC build asks, answers WSAEINVAL at once. The Switch's sleeps: with no
// time given for ever, a thread of the game that never comes back.
constexpr uint32_t kWsaEInval = 10022;
constexpr bool SelectOfNothing(uint32_t readable, uint32_t writable, uint32_t failed) {
  return (readable | writable | failed) == 0;
}

}  // namespace rex::kernel::xam

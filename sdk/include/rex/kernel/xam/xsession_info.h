/**
 * @file    rex/kernel/xam/xsession_info.h
 * @brief   Port 528 (mw3-nx v1.0.1, 2026-12-02; hardened): the XSESSION_INFO a host session's create fills, and the
 *          XNKID / XNKEY XNetCreateKey makes. Pure parts, checked by tools/tests/xsession_info_test.cpp.
 *
 * XSessionCreate (XGI message 0x000B0010) fills the caller's XSESSION_INFO when it creates a host session
 * (XSESSION_CREATE_HOST, flag 0x1): the session id (XNKID, 8 bytes), the host's address (XNADDR, 36 bytes) and the key
 * exchange key (XNKEY, 16 bytes), and a 64-bit nonce. The SDK only logged the call, so a title saw a zero session id:
 * Modern Warfare 3's Session_CreateComplete then failed the private match / system link session with
 * XBOXLIVE_LIVEERROR. The id is a system-link XNKID (its top nibble 0, XNET_XNKID_SYSTEM_LINK), the address the one
 * XNetGetTitleXnAddr gives (127.0.0.1, MAC CC:CC:CC:CC:CC:CC), so the two agree.
 */
#pragma once

#include <cstdint>
#include <cstring>

namespace rex::kernel::xam {

constexpr uint32_t kXSessionInfoBytes = 60;     // XNKID 8 + XNADDR 36 + XNKEY 16
constexpr uint32_t kXSessionInfoAddrAt = 8;     // XNADDR: ina 4, inaOnline 4, wPortOnline 2, abEnet 6, abOnline 20
constexpr uint32_t kXSessionInfoKeyAt = 44;
constexpr uint32_t kXSessionCreateHost = 0x1;   // XSESSION_CREATE_HOST

inline bool XnkidIsZero(const uint8_t *kid) {
  for (int i = 0; i < 8; ++i)
    if (kid[i])
      return false;
  return true;
}

// A system-link XNKID from a counter: "\nRX" then the low 40 bits of 'id' (never all zero: 'id' starts at 1).
inline void MakeSystemLinkXnkid(uint8_t *kid, uint64_t id) {
  kid[0] = 0x0A;  // top nibble 0: XNET_XNKID_SYSTEM_LINK
  kid[1] = 0x52;
  kid[2] = 0x58;
  for (int i = 0; i < 5; ++i)
    kid[3 + i] = uint8_t(id >> (32 - 8 * i));
}

// The loopback XNADDR (as NetDll_XNetGetTitleXnAddr_entry gives it): ina 127.0.0.1 in network order, no online address
// or port, MAC CC x 6, abOnline zero.
inline void MakeLoopbackXnaddr(uint8_t *addr) {
  std::memset(addr, 0, 36);
  addr[0] = 127;
  addr[3] = 1;
  std::memset(addr + 10, 0xCC, 6);
}

// Whether XSessionCreate fills the info: a host session's, or one whose id the title left zero (it has none to join;
// mw3-nx's rule, which Modern Warfare 3's offline sessions need).
inline bool SessionInfoWanted(uint32_t flags, const uint8_t *info) {
  return (flags & kXSessionCreateHost) || XnkidIsZero(info);
}

// The 60 bytes: id from 'id', the loopback address, the 16 key bytes given.
inline void FillSessionInfo(uint8_t *info, uint64_t id, const uint8_t *key16) {
  MakeSystemLinkXnkid(info, id);
  MakeLoopbackXnaddr(info + kXSessionInfoAddrAt);
  std::memcpy(info + kXSessionInfoKeyAt, key16, 16);
}

// A key never all zero (a title may test it): byte 0 forced on when the source gave zeros.
inline void NonZeroKey(uint8_t *key16) {
  for (int i = 0; i < 16; ++i)
    if (key16[i])
      return;
  key16[0] = 1;
}

// The nonce: "REXNON" and the id's low 16 bits, as mw3-nx makes it (non-zero; a title only checks it is set).
inline uint64_t SessionNonce(uint64_t id) { return 0x5245584E4F4E0000ull | (id & 0xFFFFull); }

}  // namespace rex::kernel::xam

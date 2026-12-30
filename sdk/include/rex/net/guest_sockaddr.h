// Port 1034 (burnout-nx, 2026-12-26): between the guest's Winsock structures and the host's sockets. The guest's sockaddr_in is a
// 16-bit family, then the port and the address, big-endian; BSD's (libnx, macOS) starts with a length byte and an 8-bit
// family, and int options and timeouts have their own shapes. Pure: tools/tests/guest_sockaddr_test.cpp.
#pragma once

#include <cstdint>
#include <cstring>

namespace rex::net {

// The host's sockaddr_in for a port and an IPv4 address (numbers, not network order).
template <typename In>
In NativeIn(uint16_t port, uint32_t address) {
  In out;
  std::memset(&out, 0, sizeof(out));
  if constexpr (requires(In& in) { in.sin_len; }) out.sin_len = static_cast<decltype(out.sin_len)>(sizeof(In));
  out.sin_family = 2;  // AF_INET, the same number on every host and in the guest
  const uint8_t p[2] = {uint8_t(port >> 8), uint8_t(port)};
  const uint8_t a[4] = {uint8_t(address >> 24), uint8_t(address >> 16), uint8_t(address >> 8), uint8_t(address)};
  static_assert(sizeof(out.sin_port) == 2 && sizeof(out.sin_addr) == 4);
  std::memcpy(&out.sin_port, p, 2);
  std::memcpy(&out.sin_addr, a, 4);
  return out;
}

template <typename In>
uint16_t PortOf(const In& in) {
  uint8_t p[2];
  std::memcpy(p, &in.sin_port, 2);
  return uint16_t(p[0] << 8 | p[1]);
}
template <typename In>
uint32_t AddressOf(const In& in) {
  uint8_t a[4];
  std::memcpy(a, &in.sin_addr, 4);
  return uint32_t(a[0]) << 24 | uint32_t(a[1]) << 16 | uint32_t(a[2]) << 8 | a[3];
}

// The guest's sockaddr after its family: the port and the address in network order, then eight zeros.
template <typename In>
In NativeInFromSaData(const char (&sa_data)[14]) {
  uint8_t b[6];
  std::memcpy(b, sa_data, 6);
  return NativeIn<In>(uint16_t(b[0] << 8 | b[1]),
                      uint32_t(b[2]) << 24 | uint32_t(b[3]) << 16 | uint32_t(b[4]) << 8 | b[5]);
}
template <typename In>
void SaDataFromNativeIn(const In& in, char (&sa_data)[14]) {
  std::memset(sa_data, 0, 14);
  std::memcpy(sa_data, &in.sin_port, 2);
  std::memcpy(sa_data + 2, &in.sin_addr, 4);
}

// A guest socket option (Winsock's numbers) and how its value is laid out there.
enum class GuestOption {
  kUnknown,  // handed to the host as it is, as before
  kInt,      // a 32-bit number
  kLinger,   // two 16-bit numbers: on, seconds
  kDontLinger,
  kTimeout,  // milliseconds (a timeval on a POSIX host)
};
constexpr GuestOption GuestOptionKind(uint32_t level, uint32_t name) {
  if (level == 6) return name == 1 ? GuestOption::kInt : GuestOption::kUnknown;  // IPPROTO_TCP, TCP_NODELAY
  if (level != 0xFFFF) return GuestOption::kUnknown;                             // SOL_SOCKET
  switch (name) {
    case 0x0004:  // SO_REUSEADDR
    case 0x0008:  // SO_KEEPALIVE
    case 0x0020:  // SO_BROADCAST
    case 0x1001:  // SO_SNDBUF
    case 0x1002:  // SO_RCVBUF
      return GuestOption::kInt;
    case 0x0080:
      return GuestOption::kLinger;
    case 0xFF7F:
      return GuestOption::kDontLinger;
    case 0x1005:  // SO_SNDTIMEO
    case 0x1006:  // SO_RCVTIMEO
      return GuestOption::kTimeout;
    default:
      return GuestOption::kUnknown;
  }
}

// select's first argument on a POSIX host is the highest descriptor + 1; the guest's is Winsock's, which ignores it (0).
constexpr int HighestPlusOne(int so_far, int64_t descriptor) {
  return descriptor >= so_far && descriptor < 0x7FFFFFFF ? int(descriptor) + 1 : so_far;
}

}  // namespace rex::net

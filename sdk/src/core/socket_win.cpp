#include <rex/net/socket.h>
#include <rex/platform.h>

static_assert(REX_PLATFORM_WIN32, "This file is Windows-only");

#include "platform_win.h"

#include <WinSock2.h>

namespace rex::net {

int socket_close(SocketHandle handle) {
  return closesocket(static_cast<SOCKET>(handle));
}

int socket_ioctl(SocketHandle handle, uint32_t cmd, uint8_t* arg) {
  return ioctlsocket(static_cast<SOCKET>(handle), cmd, reinterpret_cast<u_long*>(arg));
}

// Port 1034 (burnout-nx).
uint32_t last_error_wsa() {
  return static_cast<uint32_t>(WSAGetLastError());
}

int socket_set_nonblocking(SocketHandle handle, bool on) {
  u_long mode = on ? 1 : 0;
  return ioctlsocket(static_cast<SOCKET>(handle), FIONBIO, &mode);
}

int socket_bytes_waiting(SocketHandle handle) {
  u_long waiting = 0;
  return ioctlsocket(static_cast<SOCKET>(handle), FIONREAD, &waiting) == 0 ? int(waiting) : -1;
}

bool socket_service_start() {
  static const bool ok = [] {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  return ok;
}

}  // namespace rex::net

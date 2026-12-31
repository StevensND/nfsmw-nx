#include <rex/net/socket.h>
#include <rex/platform.h>

static_assert(REX_PLATFORM_LINUX || REX_PLATFORM_MAC, "This file is POSIX-only");

#include <cerrno>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#if REX_PLATFORM_SWITCH
#include <switch.h>
#endif

namespace rex::net {

int socket_close(SocketHandle handle) {
  return close(static_cast<int>(handle));
}

int socket_ioctl(SocketHandle handle, uint32_t cmd, uint8_t* arg) {
  return ioctl(static_cast<int>(handle), cmd, arg);
}

// Port 1034 (burnout-nx).
uint32_t last_error_wsa() {
  switch (errno) {
    case 0: return 0;
    case EINTR: return 10004;
    case EBADF: return 10038;  // Winsock: not a socket
    case EACCES: return 10013;
    case EFAULT: return 10014;
    case EMFILE: return 10024;
    case EAGAIN: return 10035;
#if EWOULDBLOCK != EAGAIN
    case EWOULDBLOCK: return 10035;
#endif
    case EINPROGRESS: return 10036;
    case EALREADY: return 10037;
    case ENOTSOCK: return 10038;
    case EDESTADDRREQ: return 10039;
    case EMSGSIZE: return 10040;
    case ENOPROTOOPT: return 10042;
    case EOPNOTSUPP: return 10045;
    case EAFNOSUPPORT: return 10047;
    case EADDRINUSE: return 10048;
    case EADDRNOTAVAIL: return 10049;
    case ENETDOWN: return 10050;
    case ENETUNREACH: return 10051;
    case ENETRESET: return 10052;
    case ECONNABORTED: return 10053;
    case ECONNRESET:
    case EPIPE: return 10054;
    case ENOBUFS:
    case ENOMEM: return 10055;
    case EISCONN: return 10056;
    case ENOTCONN: return 10057;
    case ETIMEDOUT: return 10060;
    case ECONNREFUSED: return 10061;
    case EHOSTUNREACH: return 10065;
    default: return 10022;  // WSAEINVAL
  }
}

int socket_set_nonblocking(SocketHandle handle, bool on) {
  const int fd = static_cast<int>(handle);
  const int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return -1;
  return fcntl(fd, F_SETFL, on ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK)) < 0 ? -1 : 0;
}

int socket_bytes_waiting(SocketHandle handle) {
  int waiting = 0;
  return ioctl(static_cast<int>(handle), FIONREAD, &waiting) == 0 ? waiting : -1;
}

bool socket_service_start() {
#if REX_PLATFORM_SWITCH
  static const bool ok = [] {
    const Result rc = socketInitializeDefault();
    // The network log (log_network) may have started it.
    return R_SUCCEEDED(rc) || rc == MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized);
  }();
  return ok;
#else
  return true;
#endif
}

}  // namespace rex::net

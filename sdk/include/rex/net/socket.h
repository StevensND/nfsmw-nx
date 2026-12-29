/**
 * @file        net/socket.h
 * @brief       Platform-agnostic socket operations
 */
#pragma once

#include <cstdint>

namespace rex::net {

using SocketHandle = int64_t;
constexpr SocketHandle kInvalidSocket = -1;

int socket_close(SocketHandle handle);
int socket_ioctl(SocketHandle handle, uint32_t cmd, uint8_t* arg);

// Port 1034 (burnout-nx). The calling thread's last socket error as the Winsock code the guest reads.
uint32_t last_error_wsa();
int socket_set_nonblocking(SocketHandle handle, bool on);  // 0: done
int socket_bytes_waiting(SocketHandle handle);             // -1: failed
// Starts the host's socket service once (libnx's on the Switch, Winsock on Windows). False: there are no sockets.
bool socket_service_start();

}  // namespace rex::net

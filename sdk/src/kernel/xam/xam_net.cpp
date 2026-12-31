/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <atomic>
#include <cstring>

#include <rex/kernel/xam/wsa_wait_rule.h>  // port 605
#include <mutex>
#include <unordered_map>
#include <vector>

#if REX_PLATFORM_MAC
#include <sys/select.h>
#endif

#include <rex/cvar.h>
#include <rex/chrono/clock.h>
#include <rex/kernel/guest_random.h>  // port 522
#include <rex/kernel/xam/module.h>
#include <rex/kernel/xam/private.h>
#include <rex/kernel/xam/xsession_info.h>  // port 528
#include <rex/kernel/xboxkrnl/error.h>
#include <rex/kernel/xboxkrnl/threading.h>
#include <rex/net/guest_sockaddr.h>  // port 1034
#include <rex/net/socket.h>
#include <rex/logging.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/string.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xevent.h>
#include <rex/system/xsocket.h>
#include <rex/system/xthread.h>
#include <rex/system/xtypes.h>
#include "select_set.h"  // port 1222

#if REX_PLATFORM_WIN32
// NOTE: must be included last as it expects windows.h to already be included.
#define _WINSOCK_DEPRECATED_NO_WARNINGS  // inet_addr
#include <winsock2.h>                    // NOLINT(build/include_order)
#elif REX_PLATFORM_LINUX || REX_PLATFORM_MAC
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <sys/socket.h>
#endif

REXCVAR_DECLARE(bool, net_offline_sockets);  // system/xsocket.cpp (port 55)
REXCVAR_DECLARE(bool, net_host_sockaddr_exact);  // system/xsocket.cpp (port 1034)
// Port 605 (kanelynch-nx, c06723c, 2026-12-06): see NetDll_WSARecvFrom_entry and NetDll_WSAWaitForMultipleEvents_entry.
REXCVAR_DEFINE_BOOL(net_overlapped_exact, true, "Kernel",
                    "XNet as on the console: on an offline socket (net_offline_sockets) an overlapped WSARecvFrom is "
                    "pending until a datagram arrives and WSAGetOverlappedResult completes it, an overlapped WSASendTo "
                    "completes at once, getsockname answers, and WSAWaitForMultipleEvents waits for any event when "
                    "fWaitAll is false, takes its milliseconds as milliseconds and returns the event's index or "
                    "WSA_WAIT_TIMEOUT (Kane & Lynch's System Link host hung on each). false: as before (the receive "
                    "fails, the two exports are stubs, the wait as it was)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 2074 (tf2rotf-nx): select_set.h.
REXCVAR_DEFINE_BOOL(net_select_empty_invalid, true, "Kernel",
                    "NetDll_select with no socket in any set answers -1 with WSAEINVAL at once, as Winsock does. false: "
                    "the host's select is asked (on the Switch it sleeps for the time given, with none for ever)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DECLARE(bool, mw3_xgi_session_info);  // kernel/xam/apps/xgi_app.cpp (port 528)

namespace rex {
namespace kernel {
namespace xam {
REXCVAR_DECLARE(bool, guest_network);  // below, in this namespace (port 528 reads it above its definition)
using namespace rex::system;
using namespace rex::system::xam;

// https://github.com/G91/TitanOffLine/blob/1e692d9bb9dfac386d08045ccdadf4ae3227bb5e/xkelib/xam/xamNet.h
enum {
  XNCALLER_INVALID = 0x0,
  XNCALLER_TITLE = 0x1,
  XNCALLER_SYSAPP = 0x2,
  XNCALLER_XBDM = 0x3,
  XNCALLER_TEST = 0x4,
  NUM_XNCALLER_TYPES = 0x4,
};

// https://github.com/pmrowla/hl2sdk-csgo/blob/master/common/xbox/xboxstubs.h
typedef struct {
  // FYI: IN_ADDR should be in network-byte order.
  in_addr ina;                    // IP address (zero if not static/DHCP)
  in_addr inaOnline;              // Online IP address (zero if not online)
  rex::be<uint16_t> wPortOnline;  // Online port
  uint8_t abEnet[6];              // Ethernet MAC address
  uint8_t abOnline[20];           // Online identification
} XNADDR;

typedef struct {
  rex::be<int32_t> status;
  rex::be<uint32_t> cina;
  in_addr aina[8];
} XNDNS;

typedef struct {
  uint8_t flags;
  uint8_t reserved;
  rex::be<uint16_t> probes_xmit;
  rex::be<uint16_t> probes_recv;
  rex::be<uint16_t> data_len;
  rex::be<uint32_t> data_ptr;
  rex::be<uint16_t> rtt_min_in_msecs;
  rex::be<uint16_t> rtt_med_in_msecs;
  rex::be<uint32_t> up_bits_per_sec;
  rex::be<uint32_t> down_bits_per_sec;
} XNQOSINFO;

typedef struct {
  rex::be<uint32_t> count;
  rex::be<uint32_t> count_pending;
  XNQOSINFO info[1];
} XNQOS;

struct Xsockaddr_t {
  rex::be<uint16_t> sa_family;
  char sa_data[14];
};

struct X_WSADATA {
  rex::be<uint16_t> version;
  rex::be<uint16_t> version_high;
  char description[256 + 1];
  char system_status[128 + 1];
  rex::be<uint16_t> max_sockets;
  rex::be<uint16_t> max_udpdg;
  rex::be<uint32_t> vendor_info_ptr;
};

struct XWSABUF {
  rex::be<uint32_t> len;
  rex::be<uint32_t> buf_ptr;
};

struct XWSAOVERLAPPED {
  rex::be<uint32_t> internal;
  rex::be<uint32_t> internal_high;
  union {
    struct {
      rex::be<uint32_t> low;
      rex::be<uint32_t> high;
    } offset;  // must be named to avoid GCC error
    rex::be<uint32_t> pointer;
  };
  rex::be<uint32_t> event_handle;
};

void LoadSockaddr(const uint8_t* ptr, sockaddr* out_addr) {
  out_addr->sa_family = memory::load_and_swap<uint16_t>(ptr + 0);
  switch (out_addr->sa_family) {
    case AF_INET: {
      auto in_addr = reinterpret_cast<sockaddr_in*>(out_addr);
      in_addr->sin_port = memory::load_and_swap<uint16_t>(ptr + 2);
      // Maybe? Depends on type.
      in_addr->sin_addr.s_addr = *(uint32_t*)(ptr + 4);
      break;
    }
    default:
      assert_unhandled_case(out_addr->sa_family);
      break;
  }
}

void StoreSockaddr(const sockaddr& addr, uint8_t* ptr) {
  switch (addr.sa_family) {
    case AF_UNSPEC:
      std::memset(ptr, 0, sizeof(addr));
      break;
    case AF_INET: {
      auto& in_addr = reinterpret_cast<const sockaddr_in&>(addr);
      memory::store_and_swap<uint16_t>(ptr + 0, in_addr.sin_family);
      memory::store_and_swap<uint16_t>(ptr + 2, in_addr.sin_port);
      // Maybe? Depends on type.
      memory::store_and_swap<uint32_t>(ptr + 4, in_addr.sin_addr.s_addr);
      break;
    }
    default:
      assert_unhandled_case(addr.sa_family);
      break;
  }
}

// https://github.com/joolswills/mameox/blob/master/MAMEoX/Sources/xbox_Network.cpp#L136
struct XNetStartupParams {
  uint8_t cfgSizeOfStruct;
  uint8_t cfgFlags;
  uint8_t cfgSockMaxDgramSockets;
  uint8_t cfgSockMaxStreamSockets;
  uint8_t cfgSockDefaultRecvBufsizeInK;
  uint8_t cfgSockDefaultSendBufsizeInK;
  uint8_t cfgKeyRegMax;
  uint8_t cfgSecRegMax;
  uint8_t cfgQosDataLimitDiv4;
  uint8_t cfgQosProbeTimeoutInSeconds;
  uint8_t cfgQosProbeRetries;
  uint8_t cfgQosSrvMaxSimultaneousResponses;
  uint8_t cfgQosPairWaitTimeInSeconds;
};

XNetStartupParams xnet_startup_params = {};

u32 NetDll_XNetStartup_entry(u32 caller, ppc_ptr_t<XNetStartupParams> params) {
  if (params) {
    assert_true(params->cfgSizeOfStruct == sizeof(XNetStartupParams));
    std::memcpy(&xnet_startup_params, params, sizeof(XNetStartupParams));
  }

  auto xam = REX_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");

  /*
  if (!xam->xnet()) {
    auto xnet = new XNet(REX_KERNEL_STATE());
    xnet->Initialize();

    xam->set_xnet(xnet);
  }
  */

  return 0;
}

u32 NetDll_XNetCleanup_entry(u32 caller, mapped_void params) {
  auto xam = REX_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  // auto xnet = xam->xnet();
  // xam->set_xnet(nullptr);

  // TODO: Shut down and delete.
  // delete xnet;

  return 0;
}

u32 NetDll_XNetGetOpt_entry(u32 one, u32 option_id, mapped_void buffer_ptr,
                            mapped_u32 buffer_size) {
  assert_true(one == 1);
  switch (option_id) {
    case 1:
      if (*buffer_size < sizeof(XNetStartupParams)) {
        *buffer_size = sizeof(XNetStartupParams);
        return 0x2738;  // WSAEMSGSIZE
      }
      std::memcpy(buffer_ptr, &xnet_startup_params, sizeof(XNetStartupParams));
      return 0;
    default:
      REXKRNL_ERROR("NetDll_XNetGetOpt: option {} unimplemented", option_id);
      return 0x2726;  // WSAEINVAL
  }
}

u32 NetDll_XNetRandom_entry(u32 caller, mapped_void buffer_ptr, u32 length) {
  // Port 522 (lp3-nx, 2026-11-30; rex/kernel/guest_random.h): random bytes, as the console and Xenia give. The constant
  // fill (kept with lp3_guest_random off) gave every GUID the game made (UE3's appCreateGuid) the same value.
  if (!buffer_ptr || !length)
    return 0;
  if (rex::kernel::GuestRandomOn())
    rex::kernel::FillGuestRandom(static_cast<void *>(buffer_ptr), length);
  else
    std::memset(buffer_ptr, 0xBB, length);
  rex::memory::MarkExportWrite(buffer_ptr.host_address(), length);  // port 1737

  return 0;
}

u32 NetDll_WSAStartup_entry(u32 caller, u16 version, ppc_ptr_t<X_WSADATA> data_ptr) {
// TODO(benvanik): abstraction layer needed.
#if REX_PLATFORM_WIN32
  WSADATA wsaData;
  ZeroMemory(&wsaData, sizeof(WSADATA));
  int ret = WSAStartup(version, &wsaData);

  auto data_out = REX_KERNEL_MEMORY()->TranslateVirtual(data_ptr.guest_address());

  if (data_ptr) {
    data_ptr->version = wsaData.wVersion;
    data_ptr->version_high = wsaData.wHighVersion;
    std::memcpy(&data_ptr->description, wsaData.szDescription, 0x100);
    std::memcpy(&data_ptr->system_status, wsaData.szSystemStatus, 0x80);
    data_ptr->max_sockets = wsaData.iMaxSockets;
    data_ptr->max_udpdg = wsaData.iMaxUdpDg;

    // Some games (5841099F) want this value round-tripped - they'll compare if
    // it changes and bugcheck if it does.
    uint32_t vendor_ptr = memory::load_and_swap<uint32_t>(data_out + 0x190);
    memory::store_and_swap<uint32_t>(data_out + 0x190, vendor_ptr);
  }
#else
  int ret = 0;
  if (data_ptr) {
    // Guess these values!
    data_ptr->version = version;
    data_ptr->description[0] = '\0';
    data_ptr->system_status[0] = '\0';
    data_ptr->max_sockets = 100;
    data_ptr->max_udpdg = 1024;
  }
#endif

  // DEBUG
  /*
  auto xam = REX_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  if (!xam->xnet()) {
    auto xnet = new XNet(REX_KERNEL_STATE());
    xnet->Initialize();

    xam->set_xnet(xnet);
  }
  */

  return ret;
}

u32 NetDll_WSACleanup_entry(u32 caller) {
  // This does nothing. Xenia needs WSA running.
  return 0;
}

u32 NetDll_WSAGetLastError_entry() {
  return XThread::GetLastError();
}

// kanelynch-nx (2026-12-06): Fragile Alliance's System Link (Kane & Lynch's network layer, sub_829BDF50) receives
// with an overlapped WSARecvFrom and polls WSAGetOverlappedResult (fWait FALSE) each frame. The export had no lpFromlen
// (its "overlapped" was the from-length pointer), always failed with no error set, and WSAGetOverlappedResult was a
// stub: the host's lobby hung. Now, on an offline socket (net_offline_sockets): a datagram already queued completes
// the call at once; otherwise the call is pending (WSA_IO_PENDING) and each WSAGetOverlappedResult takes the next
// datagram that arrived, or reports WSA_IO_INCOMPLETE. Host sockets keep the old behaviour (-1).
namespace {
constexpr uint32_t kWsaIoIncomplete = 996, kWsaIoPending = 997, kWsaENotSock = 0x2736;
constexpr uint32_t kStatusPending = 0x103;

struct PendingRecv {
  uint32_t socket = 0;
  std::vector<std::pair<uint32_t, uint32_t>> buffers;  // guest address, length
  uint32_t from = 0, from_len = 0, flags = 0;
};
std::mutex g_pending_mutex;
std::unordered_map<uint32_t, PendingRecv> g_pending;  // by the guest OVERLAPPED's address

// Takes the socket's next queued datagram into the call's buffers; -1 when none is there.
int TakeDatagram(XSocket* socket, const PendingRecv& call) {
  uint32_t total = 0;
  for (const auto& b : call.buffers) total += b.second;
  std::vector<uint8_t> data(std::max<uint32_t>(total, 1));
  N_XSOCKADDR_IN from{};
  const int got = socket->RecvFromNoWait(data.data(), total, &from);
  if (got < 0) {
    return -1;
  }
  uint32_t offset = 0;
  for (const auto& b : call.buffers) {
    if (offset >= uint32_t(got)) break;
    const uint32_t n = std::min(b.second, uint32_t(got) - offset);
    uint8_t* const to = REX_KERNEL_MEMORY()->TranslateVirtual(b.first);
    std::memcpy(to, data.data() + offset, n);
    rex::memory::MarkExportWrite(to, n);  // port 1737
    offset += n;
  }
  if (call.from) {
    auto* out = REX_KERNEL_MEMORY()->TranslateVirtual<XSOCKADDR_IN*>(call.from);
    out->sin_family = from.sin_family;
    out->sin_port = from.sin_port;
    out->sin_addr = from.sin_addr;
    std::memset(out->x_sin_zero, 0, sizeof(out->x_sin_zero));
  }
  if (call.from_len) {
    memory::store_and_swap<uint32_t>(REX_KERNEL_MEMORY()->TranslateVirtual(call.from_len),
                                     uint32_t(sizeof(XSOCKADDR_IN)));
  }
  if (call.flags) {
    memory::store_and_swap<uint32_t>(REX_KERNEL_MEMORY()->TranslateVirtual(call.flags), 0u);
  }
  return got;
}

void CompleteOverlapped(XWSAOVERLAPPED* overlapped, uint32_t bytes) {
  overlapped->internal = 0;
  overlapped->internal_high = bytes;
  if (overlapped->event_handle) {
    xboxkrnl::xeNtSetEvent(overlapped->event_handle, nullptr);
  }
}

// Port 605 (hardened): a pending receive is taken out of the map while one thread takes its datagram, and put back when
// none was there (unless the game issued another receive on that OVERLAPPED meanwhile): the poll below and the game's
// own WSAGetOverlappedResult never both take a datagram for one receive.
bool ClaimPending(uint32_t overlapped_addr, PendingRecv &out) {
  std::lock_guard<std::mutex> lock(g_pending_mutex);
  auto it = g_pending.find(overlapped_addr);
  if (it == g_pending.end()) return false;
  out = std::move(it->second);
  g_pending.erase(it);
  return true;
}
void Unclaim(uint32_t overlapped_addr, PendingRecv &&call) {
  std::lock_guard<std::mutex> lock(g_pending_mutex);
  g_pending.emplace(overlapped_addr, std::move(call));  // (kept if a new receive replaced it)
}

// Completes every pending overlapped receive whose socket has a datagram queued (setting its event). A receive whose
// socket is gone is dropped (WSAGetOverlappedResult then reports it as not pending).
void PollPendingReceives() {
  std::vector<uint32_t> addrs;
  {
    std::lock_guard<std::mutex> lock(g_pending_mutex);
    if (g_pending.empty()) return;
    for (const auto &entry : g_pending) addrs.push_back(entry.first);
  }
  for (const uint32_t overlapped_addr : addrs) {
    PendingRecv call;
    if (!ClaimPending(overlapped_addr, call)) continue;
    auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(call.socket);
    if (!socket) continue;
    const int got = TakeDatagram(socket.get(), call);
    if (got < 0) {
      Unclaim(overlapped_addr, std::move(call));
      continue;
    }
    CompleteOverlapped(REX_KERNEL_MEMORY()->TranslateVirtual<XWSAOVERLAPPED*>(overlapped_addr), uint32_t(got));
  }
}
bool OverlappedExactOn() {
  static const bool on = REXCVAR_GET(net_overlapped_exact);
  return on;
}
}  // namespace

u32 NetDll_WSARecvFrom_entry(u32 caller, u32 socket_handle, ppc_ptr_t<XWSABUF> buffers_ptr,
                             u32 buffer_count, mapped_u32 num_bytes_recv, u32 flags_ptr,
                             u32 from_addr, u32 from_len_ptr, ppc_ptr_t<XWSAOVERLAPPED> overlapped_ptr,
                             mapped_void completion_routine_ptr) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    XThread::SetLastError(kWsaENotSock);
    return -1;
  }
  if (!socket->offline() || !OverlappedExactOn()) {  // port 605: false, as before on every socket
    // we're not going to be receiving packets any time soon
    // return error so we don't wait on that - Cancerous
    return -1;
  }
  PendingRecv call;
  call.socket = socket_handle;
  call.from = from_addr;
  call.from_len = from_len_ptr;
  call.flags = flags_ptr;
  for (uint32_t i = 0; i < buffer_count; i++) {
    call.buffers.emplace_back(uint32_t(buffers_ptr[i].buf_ptr), uint32_t(buffers_ptr[i].len));
  }
  const int got = TakeDatagram(socket.get(), call);
  if (got >= 0) {
    if (num_bytes_recv) *num_bytes_recv = uint32_t(got);
    if (overlapped_ptr) CompleteOverlapped(overlapped_ptr, uint32_t(got));
    return 0;
  }
  if (!overlapped_ptr) {
    XThread::SetLastError(socket->last_error() ? socket->last_error() : 10035);  // WSAEWOULDBLOCK
    return -1;
  }
  overlapped_ptr->internal = kStatusPending;
  overlapped_ptr->internal_high = 0;
  {
    std::lock_guard<std::mutex> lock(g_pending_mutex);
    g_pending[overlapped_ptr.guest_address()] = std::move(call);
  }
  XThread::SetLastError(kWsaIoPending);
  return -1;
}

u32 NetDll_WSAGetOverlappedResult_entry(u32 caller, u32 socket_handle, ppc_ptr_t<XWSAOVERLAPPED> overlapped_ptr,
                                        mapped_u32 bytes_ptr, u32 wait, mapped_u32 flags_ptr) {
  if (!OverlappedExactOn())
    return 0;  // port 605: false, the stub's answer
  if (!overlapped_ptr) {
    XThread::SetLastError(10014);  // WSAEFAULT
    return 0;
  }
  PendingRecv call;
  if (ClaimPending(overlapped_ptr.guest_address(), call)) {
    auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(call.socket);
    const int got = socket ? TakeDatagram(socket.get(), call) : -1;
    if (got < 0) {
      XThread::SetLastError(socket ? kWsaIoIncomplete : 995);  // WSA_OPERATION_ABORTED once it is closed
      if (socket)
        Unclaim(overlapped_ptr.guest_address(), std::move(call));
      return 0;
    }
    CompleteOverlapped(overlapped_ptr, uint32_t(got));
  } else if (overlapped_ptr->internal == kStatusPending) {
    XThread::SetLastError(kWsaIoIncomplete);
    return 0;
  }
  if (bytes_ptr) *bytes_ptr = uint32_t(overlapped_ptr->internal_high);
  if (flags_ptr) *flags_ptr = 0;
  return 1;
}

// If the socket is a VDP socket, buffer 0 is the game data length, and buffer 1
// is the unencrypted game data.
u32 NetDll_WSASendTo_entry(u32 caller, u32 socket_handle, ppc_ptr_t<XWSABUF> buffers,
                           u32 num_buffers, mapped_u32 num_bytes_sent, u32 flags,
                           ppc_ptr_t<XSOCKADDR_IN> to_ptr, u32 to_len,
                           ppc_ptr_t<XWSAOVERLAPPED> overlapped, mapped_void completion_routine) {
  assert(!completion_routine);

  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  // Our sockets implementation doesn't support multiple buffers, so we need
  // to combine the buffers the game has given us!
  std::vector<uint8_t> combined_buffer_mem;
  uint32_t combined_buffer_size = 0;
  uint32_t combined_buffer_offset = 0;
  for (uint32_t i = 0; i < num_buffers; i++) {
    combined_buffer_size += buffers[i].len;
    combined_buffer_mem.resize(combined_buffer_size);
    uint8_t* combined_buffer = combined_buffer_mem.data();

    std::memcpy(combined_buffer + combined_buffer_offset,
                REX_KERNEL_MEMORY()->TranslateVirtual(buffers[i].buf_ptr), buffers[i].len);
    combined_buffer_offset += buffers[i].len;
  }

  N_XSOCKADDR_IN native_to(to_ptr);
  socket->SendTo(combined_buffer_mem.data(), combined_buffer_size, flags, &native_to, to_len);

  // kanelynch-nx (2026-12-06): the send is done at once, so an overlapped one completes here (port 605's key).
  if (OverlappedExactOn()) {
    if (num_bytes_sent) *num_bytes_sent = combined_buffer_size;
    if (overlapped) CompleteOverlapped(overlapped, combined_buffer_size);
  }

  return 0;
}

// kanelynch-nx (2026-12-06): the address a socket is bound to (Fragile Alliance's System Link asks after bind).
u32 NetDll_getsockname_entry(u32 caller, u32 socket_handle, ppc_ptr_t<XSOCKADDR_IN> name_ptr, mapped_u32 namelen_ptr) {
  if (!OverlappedExactOn())
    return 0;  // port 605: false, the stub's answer
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    XThread::SetLastError(kWsaENotSock);
    return -1;
  }
  if (name_ptr) {
    name_ptr->sin_family = 2;  // AF_INET
    name_ptr->sin_port = socket->bound_port();
    name_ptr->sin_addr = 0;  // INADDR_ANY
    std::memset(name_ptr->x_sin_zero, 0, sizeof(name_ptr->x_sin_zero));
  }
  if (namelen_ptr) *namelen_ptr = uint32_t(sizeof(XSOCKADDR_IN));
  return 0;
}

// kanelynch-nx (2026-12-06): as Winsock has it. Before, fWaitAll went to NT's wait type as it was (NT: 0 = all,
// 1 = any, so "any of 8" waited for all 8: Fragile Alliance's host hung), the milliseconds were passed as an NT time
// (100 ns units, an absolute time when positive) and every outcome returned 0 (WSA_WAIT_EVENT_0). Now: the index of
// the event that ended the wait, WSA_WAIT_TIMEOUT (258) or WSA_WAIT_IO_COMPLETION (192); the wait goes in 10 ms
// slices, and before each the offline sockets' pending overlapped receives take what has arrived (which sets their
// events: a datagram another thread sent while this one waits).
u32 NetDll_WSAWaitForMultipleEvents_entry(u32 num_events, mapped_u32 events, u32 wait_all,
                                          u32 timeout, u32 alertable) {
  if (!OverlappedExactOn()) {  // port 605: false, the wait as before
    if (num_events > 64) {
      XThread::SetLastError(87);  // ERROR_INVALID_PARAMETER
      return ~0u;
    }
    uint64_t timeout_wait = (uint64_t)timeout;
    X_STATUS result = 0;
    do {
      result = xboxkrnl::xeNtWaitForMultipleObjectsEx(num_events, events, wait_all, 1, alertable,
                                                      timeout != -1 ? &timeout_wait : nullptr);
    } while (result == X_STATUS_ALERTED);
    if (XFAILED(result)) {
      uint32_t error = xboxkrnl::xeRtlNtStatusToDosError(result);
      XThread::SetLastError(error);
      return ~0u;
    }
    return 0;
  }
  if (num_events == 0 || num_events > 64) {
    XThread::SetLastError(87);  // ERROR_INVALID_PARAMETER
    return ~0u;
  }
  // Port 605: rex/kernel/xam/wsa_wait_rule.h (tools/tests/wsa_wait_rule_test.cpp).
  namespace ww = wsa_wait;
  static_assert(ww::kStatusTimeout == X_STATUS_TIMEOUT && ww::kStatusAlerted == X_STATUS_ALERTED &&
                ww::kStatusUserApc == X_STATUS_USER_APC);
  const bool forever = timeout == ww::kInfinite;
  uint32_t left_ms = timeout;
  for (;;) {
    PollPendingReceives();
    const uint32_t slice_ms = ww::SliceMs(forever, left_ms);
    uint64_t nt_timeout = static_cast<uint64_t>(-static_cast<int64_t>(slice_ms) * 10000);
    const X_STATUS result = xboxkrnl::xeNtWaitForMultipleObjectsEx(num_events, events, ww::NtWaitType(wait_all), 1,
                                                                   alertable, &nt_timeout);
    const ww::Step step = ww::OnStatus(uint32_t(result), forever, left_ms, slice_ms);
    if (!step.done)
      continue;
    if (step.failed)
      XThread::SetLastError(xboxkrnl::xeRtlNtStatusToDosError(result));
    return step.value;
  }
}

u32 NetDll_WSACreateEvent_entry() {
  auto ev = object_ref<XEvent>(new XEvent(REX_KERNEL_STATE()));
  ev->Initialize(true, false);
  return ev->handle();
}

u32 NetDll_WSACloseEvent_entry(u32 event_handle) {
  X_STATUS result = REX_KERNEL_OBJECTS()->ReleaseHandle(event_handle);
  if (XFAILED(result)) {
    uint32_t error = xboxkrnl::xeRtlNtStatusToDosError(result);
    XThread::SetLastError(error);
    return 0;
  }
  return 1;
}

u32 NetDll_WSAResetEvent_entry(u32 event_handle) {
  X_STATUS result = xboxkrnl::xeNtClearEvent(event_handle);
  if (XFAILED(result)) {
    uint32_t error = xboxkrnl::xeRtlNtStatusToDosError(result);
    XThread::SetLastError(error);
    return 0;
  }
  return 1;
}

u32 NetDll_WSASetEvent_entry(u32 event_handle) {
  X_STATUS result = xboxkrnl::xeNtSetEvent(event_handle, nullptr);
  if (XFAILED(result)) {
    uint32_t error = xboxkrnl::xeRtlNtStatusToDosError(result);
    XThread::SetLastError(error);
    return 0;
  }
  return 1;
}

struct XnAddrStatus {
  // Address acquisition is not yet complete
  static const uint32_t XNET_GET_XNADDR_PENDING = 0x00000000;
  // XNet is uninitialized or no debugger found
  static const uint32_t XNET_GET_XNADDR_NONE = 0x00000001;
  // Host has ethernet address (no IP address)
  static const uint32_t XNET_GET_XNADDR_ETHERNET = 0x00000002;
  // Host has statically assigned IP address
  static const uint32_t XNET_GET_XNADDR_STATIC = 0x00000004;
  // Host has DHCP assigned IP address
  static const uint32_t XNET_GET_XNADDR_DHCP = 0x00000008;
  // Host has PPPoE assigned IP address
  static const uint32_t XNET_GET_XNADDR_PPPOE = 0x00000010;
  // Host has one or more gateways configured
  static const uint32_t XNET_GET_XNADDR_GATEWAY = 0x00000020;
  // Host has one or more DNS servers configured
  static const uint32_t XNET_GET_XNADDR_DNS = 0x00000040;
  // Host is currently connected to online service
  static const uint32_t XNET_GET_XNADDR_ONLINE = 0x00000080;
  // Network configuration requires troubleshooting
  static const uint32_t XNET_GET_XNADDR_TROUBLESHOOT = 0x00008000;
};

u32 NetDll_XNetGetTitleXnAddr_entry(u32 caller, ppc_ptr_t<XNADDR> addr_ptr) {
  // Just return a loopback address atm.
  addr_ptr->ina.s_addr = htonl(INADDR_LOOPBACK);
  addr_ptr->inaOnline.s_addr = 0;
  addr_ptr->wPortOnline = 0;

  // TODO(gibbed): A proper mac address.
  // RakNet's 360 version appears to depend on abEnet to create "random" 64-bit
  // numbers. A zero value will cause RakPeer::Startup to fail. This causes
  // 58411436 to crash on startup.
  // The 360-specific code is scrubbed from the RakNet repo, but there's still
  // traces of what it's doing which match the game code.
  // https://github.com/facebookarchive/RakNet/blob/master/Source/RakPeer.cpp#L382
  // https://github.com/facebookarchive/RakNet/blob/master/Source/RakPeer.cpp#L4527
  // https://github.com/facebookarchive/RakNet/blob/master/Source/RakPeer.cpp#L4467
  // "Mac address is a poor solution because you can't have multiple connections
  // from the same system"
  std::memset(addr_ptr->abEnet, 0xCC, 6);

  std::memset(addr_ptr->abOnline, 0, 20);

  return XnAddrStatus::XNET_GET_XNADDR_STATIC;
}

u32 NetDll_XNetGetDebugXnAddr_entry(u32 caller, ppc_ptr_t<XNADDR> addr_ptr) {
  addr_ptr.Zero();

  // XNET_GET_XNADDR_NONE causes caller to gracefully return.
  return XnAddrStatus::XNET_GET_XNADDR_NONE;
}

u32 NetDll_XNetXnAddrToMachineId_entry(u32 caller, ppc_ptr_t<XNADDR> addr_ptr, mapped_u32 id_ptr) {
  // Tell the caller we're not signed in to live (non-zero ret)
  return 1;
}

void NetDll_XNetInAddrToString_entry(u32 caller, u32 in_addr, mapped_string string_out,
                                     u32 string_size) {
  rex::string::copy_truncating(string_out, "666.666.666.666", string_size);
}

// This converts a XNet address to an IN_ADDR. The IN_ADDR is used for
// subsequent socket calls (like a handle to a XNet address)
u32 NetDll_XNetXnAddrToInAddr_entry(u32 caller, ppc_ptr_t<XNADDR> xn_addr, mapped_void xid,
                                    mapped_void in_addr) {
  return 1;
}

// Does the reverse of the above.
// FIXME: Arguments may not be correct.
u32 NetDll_XNetInAddrToXnAddr_entry(u32 caller, mapped_void in_addr, ppc_ptr_t<XNADDR> xn_addr,
                                    mapped_void xid) {
  return 1;
}

// https://www.google.com/patents/WO2008112448A1?cl=en
// Reserves a port for use by system link
// Port 528 (mw3-nx): with the game's sockets on (guest_network, or port 55's net_offline_sockets), a cable is in:
// the port is reserved, the link is up and QoS listening succeeds. Both keys off (the default): as before.
static bool NetSocketsOn() { return REXCVAR_GET(guest_network) || REXCVAR_GET(net_offline_sockets); }

u32 NetDll_XNetSetSystemLinkPort_entry(u32 caller, u32 port) {
  return NetSocketsOn() ? 0 : 1;
}

// https://github.com/ILOVEPIE/Cxbx-Reloaded/blob/master/src/CxbxKrnl/EmuXOnline.h#L39
struct XEthernetStatus {
  static const uint32_t XNET_ETHERNET_LINK_ACTIVE = 0x01;
  static const uint32_t XNET_ETHERNET_LINK_100MBPS = 0x02;
  static const uint32_t XNET_ETHERNET_LINK_10MBPS = 0x04;
  static const uint32_t XNET_ETHERNET_LINK_FULL_DUPLEX = 0x08;
  static const uint32_t XNET_ETHERNET_LINK_HALF_DUPLEX = 0x10;
};

u32 NetDll_XNetGetEthernetLinkStatus_entry(u32 caller) {
  if (NetSocketsOn())  // port 528
    return XEthernetStatus::XNET_ETHERNET_LINK_ACTIVE | XEthernetStatus::XNET_ETHERNET_LINK_100MBPS |
           XEthernetStatus::XNET_ETHERNET_LINK_FULL_DUPLEX;
  return 0;
}

u32 NetDll_XNetDnsLookup_entry(u32 caller, mapped_string host, u32 event_handle, mapped_u32 pdns) {
  // TODO(gibbed): actually implement this
  if (pdns) {
    auto dns_guest = REX_KERNEL_MEMORY()->SystemHeapAlloc(sizeof(XNDNS));
    auto dns = REX_KERNEL_MEMORY()->TranslateVirtual<XNDNS*>(dns_guest);
    dns->status = 1;  // non-zero = error
    *pdns = dns_guest;
  }
  if (event_handle) {
    auto ev = REX_KERNEL_OBJECTS()->LookupObject<XEvent>(event_handle);
    assert_not_null(ev);
    ev->Set(0, false);
  }
  return 0;
}

u32 NetDll_XNetDnsRelease_entry(u32 caller, ppc_ptr_t<XNDNS> dns) {
  if (!dns) {
    return X_STATUS_INVALID_PARAMETER;
  }
  REX_KERNEL_MEMORY()->SystemHeapFree(dns.guest_address());
  return 0;
}

u32 NetDll_XNetQosServiceLookup_entry(u32 caller, u32 flags, u32 event_handle, mapped_u32 pqos) {
  // Set pqos as some games will try accessing it despite non-successful result
  if (pqos) {
    auto qos_guest = REX_KERNEL_MEMORY()->SystemHeapAlloc(sizeof(XNQOS));
    auto qos = REX_KERNEL_MEMORY()->TranslateVirtual<XNQOS*>(qos_guest);
    qos->count = qos->count_pending = 0;
    *pqos = qos_guest;
  }
  if (event_handle) {
    auto ev = REX_KERNEL_OBJECTS()->LookupObject<XEvent>(event_handle);
    assert_not_null(ev);
    ev->Set(0, false);
  }
  return 0;
}

u32 NetDll_XNetQosRelease_entry(u32 caller, ppc_ptr_t<XNQOS> qos) {
  if (!qos) {
    return X_STATUS_INVALID_PARAMETER;
  }
  REX_KERNEL_MEMORY()->SystemHeapFree(qos.guest_address());
  return 0;
}

u32 NetDll_XNetQosListen_entry(u32 caller, mapped_void id, mapped_void data, u32 data_size, u32 r7,
                               u32 flags) {
  return NetSocketsOn() ? 0 : X_ERROR_FUNCTION_FAILED;  // port 528
}

// Port 528 (mw3-nx; the SDK had stubs): XNetCreateKey makes a system-link XNKID and a key (random with port 522's
// generator on), XNetRegisterKey / XNetUnregisterKey succeed, XNetQosGetListenStats gives zero counts. With
// mw3_xgi_session_info off, CreateKey writes nothing (the stub's success, as before).
u32 NetDll_XNetCreateKey_entry(u32 caller, mapped_void xnkid_ptr, mapped_void xnkey_ptr) {
  static const bool on = REXCVAR_GET(mw3_xgi_session_info);
  if (!on)
    return 0;
  static std::atomic<uint64_t> s_next_key{1};
  const uint64_t id = s_next_key.fetch_add(1, std::memory_order_relaxed);
  if (xnkid_ptr)
    rex::kernel::xam::MakeSystemLinkXnkid(static_cast<uint8_t *>(static_cast<void *>(xnkid_ptr)), id);
  if (xnkey_ptr) {
    uint8_t key[16];
    if (rex::kernel::GuestRandomOn()) {
      rex::kernel::FillGuestRandom(key, sizeof(key));
    } else {
      for (int i = 0; i < 16; ++i)
        key[i] = uint8_t(0x5Au ^ ((id + uint64_t(i) * 19u) & 0xFFu));  // mw3-nx's fixed key
    }
    rex::kernel::xam::NonZeroKey(key);
    std::memcpy(static_cast<void *>(xnkey_ptr), key, sizeof(key));
  }
  return 0;
}

u32 NetDll_XNetRegisterKey_entry(u32 caller, mapped_void xnkid_ptr, mapped_void xnkey_ptr) { return 0; }

u32 NetDll_XNetUnregisterKey_entry(u32 caller, mapped_void xnkid_ptr) { return 0; }

// XNQOSLISTENSTATS: dwSizeOfStruct, then six counts (28 bytes). The counts zeroed, up to the size the title gave
// (28 when it gave none or one out of range).
u32 NetDll_XNetQosGetListenStats_entry(u32 caller, mapped_void xnkid_ptr, mapped_void stats_ptr) {
  if (stats_ptr) {
    auto *raw = static_cast<uint8_t *>(static_cast<void *>(stats_ptr));
    uint32_t size = rex::memory::load_and_swap<uint32_t>(raw);
    if (size < 4 || size > 64)
      size = 28;
    std::memset(raw + 4, 0, size - 4);
  }
  return 0;
}

u32 NetDll_inet_addr_entry(mapped_string addr_ptr) {
  if (!addr_ptr) {
    return -1;
  }

  uint32_t addr = inet_addr(addr_ptr);
  // https://docs.microsoft.com/en-us/windows/win32/api/winsock2/nf-winsock2-inet_addr#return-value
  // Based on console research it seems like x360 uses old version of inet_addr
  // In case of empty string it return 0 instead of -1
  if (addr == -1 && !addr_ptr.value().length()) {
    return 0;
  }

  return rex::byte_swap(addr);
}

// banjo-nx: the game's own sockets (Xbox Live / system link) open host sockets, and a listening one makes
// Windows Firewall ask for permission on every new build. With guest_network = false socket() fails with
// WSAENETDOWN, as on a console with no network cable, and nothing is ever opened on the host.
REXCVAR_DEFINE_BOOL(guest_network, false, "Kernel",
                    "Let the game open network sockets (Xbox Live / system link). false = no network, as with the "
                    "cable unplugged");

// Port 1034 (burnout-nx): after a call on a host socket failed, its Winsock error for the game. False: not known (an offline
// socket, or net_host_sockaddr_exact off): the caller sets what it set before.
static bool SetHostSocketError(const XSocket* socket) {
  if (socket->offline() || !socket->last_error()) return false;
  XThread::SetLastError(socket->last_error());
  return true;
}

u32 NetDll_socket_entry(u32 caller, u32 af, u32 type, u32 protocol) {
  // port 55: net_offline_sockets gives the game sockets without a host socket (XSocket::Initialize) instead.
  if (!REXCVAR_GET(guest_network) && !REXCVAR_GET(net_offline_sockets)) {
    XThread::SetLastError(0x2742);  // WSAENETDOWN
    return uint32_t(-1);
  }
  auto socket = object_ref<XSocket>(new XSocket(REX_KERNEL_STATE()));
  X_STATUS result =
      socket->Initialize(XSocket::AddressFamily((uint32_t)af), XSocket::Type((uint32_t)type),
                         XSocket::Protocol((uint32_t)protocol));

  if (XFAILED(result)) {
    socket->ReleaseHandle();

    uint32_t error = xboxkrnl::xeRtlNtStatusToDosError(result);
    XThread::SetLastError(error);
    return -1;
  }

  return socket->handle();
}

u32 NetDll_closesocket_entry(u32 caller, u32 socket_handle) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  // TODO: Absolutely delete this object. It is no longer valid after calling
  // closesocket.
  socket->Close();
  socket->ReleaseHandle();
  return 0;
}

i32 NetDll_shutdown_entry(u32 caller, u32 socket_handle, i32 how) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  auto ret = socket->Shutdown(how);
  if (ret == -1 && !SetHostSocketError(socket.get())) {
#if REX_PLATFORM_WIN32
    uint32_t error_code = WSAGetLastError();
    XThread::SetLastError(error_code);
#else
    XThread::SetLastError(0x0);
#endif
  }
  return ret;
}

u32 NetDll_setsockopt_entry(u32 caller, u32 socket_handle, u32 level, u32 optname,
                            mapped_void optval_ptr, u32 optlen) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  X_STATUS status = socket->SetOption(level, optname, optval_ptr, optlen);
  if (XFAILED(status)) SetHostSocketError(socket.get());
  return XSUCCEEDED(status) ? 0 : -1;
}

u32 NetDll_ioctlsocket_entry(u32 caller, u32 socket_handle, u32 cmd, mapped_void arg_ptr) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  X_STATUS status = socket->IOControl(cmd, arg_ptr);
  if (XFAILED(status)) {
    if (!SetHostSocketError(socket.get())) XThread::SetLastError(xboxkrnl::xeRtlNtStatusToDosError(status));
    return -1;
  }

  // TODO
  return 0;
}

u32 NetDll_bind_entry(u32 caller, u32 socket_handle, ppc_ptr_t<XSOCKADDR_IN> name, u32 namelen) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  N_XSOCKADDR_IN native_name(name);
  X_STATUS status = socket->Bind(&native_name, namelen);
  if (XFAILED(status)) {
    if (!SetHostSocketError(socket.get())) XThread::SetLastError(xboxkrnl::xeRtlNtStatusToDosError(status));
    return -1;
  }

  return 0;
}

u32 NetDll_connect_entry(u32 caller, u32 socket_handle, ppc_ptr_t<XSOCKADDR> name, u32 namelen) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  N_XSOCKADDR native_name(name);
  X_STATUS status = socket->Connect(&native_name, namelen);
  if (XFAILED(status)) {
    if (!SetHostSocketError(socket.get())) XThread::SetLastError(xboxkrnl::xeRtlNtStatusToDosError(status));
    return -1;
  }

  return 0;
}

u32 NetDll_listen_entry(u32 caller, u32 socket_handle, i32 backlog) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  X_STATUS status = socket->Listen(backlog);
  if (XFAILED(status)) {
    if (!SetHostSocketError(socket.get())) XThread::SetLastError(xboxkrnl::xeRtlNtStatusToDosError(status));
    return -1;
  }

  return 0;
}

u32 NetDll_accept_entry(u32 caller, u32 socket_handle, ppc_ptr_t<XSOCKADDR> addr_ptr,
                        mapped_u32 addrlen_ptr) {
  if (!addr_ptr) {
    // WSAEFAULT
    XThread::SetLastError(0x271E);
    return -1;
  }

  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  N_XSOCKADDR native_addr(addr_ptr);
  int native_len = *addrlen_ptr;
  auto new_socket = socket->Accept(&native_addr, &native_len);
  if (new_socket) {
    addr_ptr->address_family = native_addr.address_family;
    std::memcpy(addr_ptr->sa_data, native_addr.sa_data, *addrlen_ptr - 2);
    *addrlen_ptr = native_len;

    return new_socket->handle();
  } else {
    SetHostSocketError(socket.get());
    return -1;
  }
}

struct x_fd_set {
  rex::be<uint32_t> fd_count;
  rex::be<uint32_t> fd_array[64];
};

struct host_set {
  uint32_t count;
  object_ref<XSocket> sockets[64];

  // Port 1222 (select_set.h): false when one of the handles is no socket; WSAENOTSOCK is set then.
  bool Load(const x_fd_set* guest_set) {
    this->count = 0;
    const int taken = LoadSelectSet(
        guest_set->fd_count, [&](uint32_t i) { return uint32_t(guest_set->fd_array[i]); },
        [&](uint32_t i, uint32_t handle) {
          // Convert from Xenia -> native
          this->sockets[i] = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(handle);
          return bool(this->sockets[i]);
        });
    if (taken < 0) {
      XThread::SetLastError(0x2736);  // WSAENOTSOCK
      return false;
    }
    this->count = uint32_t(taken);
    return true;
  }

  void Store(x_fd_set* guest_set) {
    guest_set->fd_count = 0;
    for (uint32_t i = 0; i < this->count; ++i) {
      auto socket = this->sockets[i];
      guest_set->fd_array[guest_set->fd_count++] = socket->handle();
    }
  }

  void Store(fd_set* native_set) {
    FD_ZERO(native_set);
    for (uint32_t i = 0; i < this->count; ++i) {
      if (!Selectable(this->sockets[i].get())) continue;
      FD_SET(this->sockets[i]->native_handle(), native_set);
    }
  }

  // Port 1034: a POSIX fd_set is a bit for each descriptor: one without (an offline or closed socket) wrote outside it.
  static bool Selectable([[maybe_unused]] const XSocket* socket) {
#if REX_PLATFORM_WIN32
    return true;  // an array of handles: select says no itself, as before
#else
    return socket->native_handle() < uint64_t(FD_SETSIZE);
#endif
  }

  int Highest(int so_far) const {
    for (uint32_t i = 0; i < this->count; ++i) {
      if (Selectable(this->sockets[i].get())) {
        so_far = rex::net::HighestPlusOne(so_far, int64_t(this->sockets[i]->native_handle()));
      }
    }
    return so_far;
  }

  void UpdateFrom(fd_set* native_set) {
    uint32_t new_count = 0;
    for (uint32_t i = 0; i < this->count; ++i) {
      auto socket = this->sockets[i];
      if (Selectable(socket.get()) && FD_ISSET(socket->native_handle(), native_set)) {
        this->sockets[new_count++] = socket;
      }
    }
    this->count = new_count;
  }
};

i32 NetDll_select_entry(i32 caller, i32 nfds, ppc_ptr_t<x_fd_set> readfds,
                        ppc_ptr_t<x_fd_set> writefds, ppc_ptr_t<x_fd_set> exceptfds,
                        mapped_void timeout_ptr) {
  host_set host_readfds = {};
  fd_set native_readfds = {};
  if (readfds) {
    if (!host_readfds.Load(readfds)) return -1;  // port 1222
    host_readfds.Store(&native_readfds);
  }
  host_set host_writefds = {};
  fd_set native_writefds = {};
  if (writefds) {
    if (!host_writefds.Load(writefds)) return -1;
    host_writefds.Store(&native_writefds);
  }
  host_set host_exceptfds = {};
  fd_set native_exceptfds = {};
  if (exceptfds) {
    if (!host_exceptfds.Load(exceptfds)) return -1;
    host_exceptfds.Store(&native_exceptfds);
  }
  if (SelectOfNothing(host_readfds.count, host_writefds.count, host_exceptfds.count) && REXCVAR_GET(net_select_empty_invalid)) {
    XThread::SetLastError(kWsaEInval);  // port 2074; the guest's sets stay as they are
    return -1;
  }
  timeval* timeout_in = nullptr;
  timeval timeout;
  if (timeout_ptr) {
    timeout = {static_cast<int32_t>(timeout_ptr.as_array<int32_t>()[0]),
               static_cast<int32_t>(timeout_ptr.as_array<int32_t>()[1])};
    chrono::Clock::ScaleGuestDurationTimeval(reinterpret_cast<int32_t*>(&timeout.tv_sec),
                                             reinterpret_cast<int32_t*>(&timeout.tv_usec));
    timeout_in = &timeout;
  }
  // Port 1034 (burnout-nx).
  if (REXCVAR_GET(net_host_sockaddr_exact)) {
    nfds = host_exceptfds.Highest(host_writefds.Highest(host_readfds.Highest(0)));
  }
  int ret = select(nfds, readfds ? &native_readfds : nullptr, writefds ? &native_writefds : nullptr,
                   exceptfds ? &native_exceptfds : nullptr, timeout_in);
  if (ret < 0 && REXCVAR_GET(net_host_sockaddr_exact)) {
    XThread::SetLastError(rex::net::last_error_wsa());
  }
  if (readfds) {
    host_readfds.UpdateFrom(&native_readfds);
    host_readfds.Store(readfds);
  }
  if (writefds) {
    host_writefds.UpdateFrom(&native_writefds);
    host_writefds.Store(writefds);
  }
  if (exceptfds) {
    host_exceptfds.UpdateFrom(&native_exceptfds);
    host_exceptfds.Store(exceptfds);
  }

  // TODO(gibbed): modify ret to be what's actually copied to the guest fd_sets?
  return ret;
}

// Port 1737: the store cards of what a receive wrote. (Windows cuts a datagram that is too long, fills the buffer and answers -1.)
static void MarkReceived(const mapped_void& buffer, uint32_t length, int ret, [[maybe_unused]] bool offline) {
#if REX_PLATFORM_WIN32
  if (ret < 0 && !offline) ret = int(std::min<uint32_t>(length, INT32_MAX));
#endif
  if (ret > 0) rex::memory::MarkExportWrite(buffer.host_address(), std::min(uint32_t(ret), length));
}

u32 NetDll_recv_entry(u32 caller, u32 socket_handle, mapped_void buf_ptr, u32 buf_len, u32 flags) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  const int ret = socket->Recv(buf_ptr, buf_len, flags);
  MarkReceived(buf_ptr, buf_len, ret, socket->offline());
  if (ret < 0) SetHostSocketError(socket.get());
  return ret;
}

u32 NetDll_recvfrom_entry(u32 caller, u32 socket_handle, mapped_void buf_ptr, u32 buf_len,
                          u32 flags, ppc_ptr_t<XSOCKADDR_IN> from_ptr, mapped_u32 fromlen_ptr) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  N_XSOCKADDR_IN native_from;
  if (from_ptr) {
    native_from = *from_ptr;
  }
  uint32_t native_fromlen = fromlen_ptr ? fromlen_ptr.value() : 0;
  int ret =
      socket->RecvFrom(buf_ptr, buf_len, flags, &native_from, fromlen_ptr ? &native_fromlen : 0);
  MarkReceived(buf_ptr, buf_len, ret, socket->offline());

  if (from_ptr) {
    from_ptr->sin_family = native_from.sin_family;
    from_ptr->sin_port = native_from.sin_port;
    from_ptr->sin_addr = native_from.sin_addr;
    std::memset(from_ptr->x_sin_zero, 0, sizeof(from_ptr->x_sin_zero));
  }
  if (fromlen_ptr) {
    *fromlen_ptr = native_fromlen;
  }

  if (ret == -1) {
    if (socket->offline()) {
      // peggle2-nx: an offline socket names its own error (WSAEWOULDBLOCK, or WSAEINTR when it was closed).
      XThread::SetLastError(socket->last_error());
      return ret;
    }
    if (SetHostSocketError(socket.get())) return ret;  // port 1034
// TODO: Better way of getting the error code
#if REX_PLATFORM_WIN32
    uint32_t error_code = WSAGetLastError();
    XThread::SetLastError(error_code);
#else
    XThread::SetLastError(0x0);
#endif
  }

  return ret;
}

u32 NetDll_send_entry(u32 caller, u32 socket_handle, mapped_void buf_ptr, u32 buf_len, u32 flags) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  const int ret = socket->Send(buf_ptr, buf_len, flags);
  if (ret < 0) SetHostSocketError(socket.get());
  return ret;
}

u32 NetDll_sendto_entry(u32 caller, u32 socket_handle, mapped_void buf_ptr, u32 buf_len, u32 flags,
                        ppc_ptr_t<XSOCKADDR_IN> to_ptr, u32 to_len) {
  auto socket = REX_KERNEL_OBJECTS()->LookupObject<XSocket>(socket_handle);
  if (!socket) {
    // WSAENOTSOCK
    XThread::SetLastError(0x2736);
    return -1;
  }

  N_XSOCKADDR_IN native_to(to_ptr);
  const int ret = socket->SendTo(buf_ptr, buf_len, flags, &native_to, to_len);
  if (ret < 0) SetHostSocketError(socket.get());
  return ret;
}

u32 NetDll___WSAFDIsSet_entry(u32 socket_handle, ppc_ptr_t<x_fd_set> fd_set) {
  const uint8_t max_fd_count = std::min((uint32_t)fd_set->fd_count, uint32_t(64));
  for (uint8_t i = 0; i < max_fd_count; i++) {
    if (fd_set->fd_array[i] == socket_handle) {
      return 1;
    }
  }
  return 0;
}

void NetDll_WSASetLastError_entry(u32 error_code) {
  XThread::SetLastError(error_code);
}

}  // namespace xam
}  // namespace kernel
}  // namespace rex

REX_EXPORT(__imp__NetDll_XNetStartup, rex::kernel::xam::NetDll_XNetStartup_entry)
REX_EXPORT(__imp__NetDll_XNetCleanup, rex::kernel::xam::NetDll_XNetCleanup_entry)
REX_EXPORT(__imp__NetDll_XNetGetOpt, rex::kernel::xam::NetDll_XNetGetOpt_entry)
REX_EXPORT(__imp__NetDll_XNetRandom, rex::kernel::xam::NetDll_XNetRandom_entry)
REX_EXPORT(__imp__NetDll_WSAStartup, rex::kernel::xam::NetDll_WSAStartup_entry)
REX_EXPORT(__imp__NetDll_WSACleanup, rex::kernel::xam::NetDll_WSACleanup_entry)
REX_EXPORT(__imp__NetDll_WSAGetLastError, rex::kernel::xam::NetDll_WSAGetLastError_entry)
REX_EXPORT(__imp__NetDll_WSARecvFrom, rex::kernel::xam::NetDll_WSARecvFrom_entry)
REX_EXPORT(__imp__NetDll_WSASendTo, rex::kernel::xam::NetDll_WSASendTo_entry)
REX_EXPORT(__imp__NetDll_WSAWaitForMultipleEvents,
           rex::kernel::xam::NetDll_WSAWaitForMultipleEvents_entry)
REX_EXPORT(__imp__NetDll_WSACreateEvent, rex::kernel::xam::NetDll_WSACreateEvent_entry)
REX_EXPORT(__imp__NetDll_WSACloseEvent, rex::kernel::xam::NetDll_WSACloseEvent_entry)
REX_EXPORT(__imp__NetDll_WSAResetEvent, rex::kernel::xam::NetDll_WSAResetEvent_entry)
REX_EXPORT(__imp__NetDll_WSASetEvent, rex::kernel::xam::NetDll_WSASetEvent_entry)
REX_EXPORT(__imp__NetDll_XNetGetTitleXnAddr, rex::kernel::xam::NetDll_XNetGetTitleXnAddr_entry)
REX_EXPORT(__imp__NetDll_XNetGetDebugXnAddr, rex::kernel::xam::NetDll_XNetGetDebugXnAddr_entry)
REX_EXPORT(__imp__NetDll_XNetXnAddrToMachineId,
           rex::kernel::xam::NetDll_XNetXnAddrToMachineId_entry)
REX_EXPORT(__imp__NetDll_XNetInAddrToString, rex::kernel::xam::NetDll_XNetInAddrToString_entry)
REX_EXPORT(__imp__NetDll_XNetXnAddrToInAddr, rex::kernel::xam::NetDll_XNetXnAddrToInAddr_entry)
REX_EXPORT(__imp__NetDll_XNetInAddrToXnAddr, rex::kernel::xam::NetDll_XNetInAddrToXnAddr_entry)
REX_EXPORT(__imp__NetDll_XNetSetSystemLinkPort,
           rex::kernel::xam::NetDll_XNetSetSystemLinkPort_entry)
REX_EXPORT(__imp__NetDll_XNetGetEthernetLinkStatus,
           rex::kernel::xam::NetDll_XNetGetEthernetLinkStatus_entry)
REX_EXPORT(__imp__NetDll_XNetDnsLookup, rex::kernel::xam::NetDll_XNetDnsLookup_entry)
REX_EXPORT(__imp__NetDll_XNetDnsRelease, rex::kernel::xam::NetDll_XNetDnsRelease_entry)
REX_EXPORT(__imp__NetDll_XNetQosServiceLookup, rex::kernel::xam::NetDll_XNetQosServiceLookup_entry)
REX_EXPORT(__imp__NetDll_XNetQosRelease, rex::kernel::xam::NetDll_XNetQosRelease_entry)
REX_EXPORT(__imp__NetDll_XNetQosListen, rex::kernel::xam::NetDll_XNetQosListen_entry)
REX_EXPORT(__imp__NetDll_inet_addr, rex::kernel::xam::NetDll_inet_addr_entry)
REX_EXPORT(__imp__NetDll_socket, rex::kernel::xam::NetDll_socket_entry)
REX_EXPORT(__imp__NetDll_closesocket, rex::kernel::xam::NetDll_closesocket_entry)
REX_EXPORT(__imp__NetDll_shutdown, rex::kernel::xam::NetDll_shutdown_entry)
REX_EXPORT(__imp__NetDll_setsockopt, rex::kernel::xam::NetDll_setsockopt_entry)
REX_EXPORT(__imp__NetDll_ioctlsocket, rex::kernel::xam::NetDll_ioctlsocket_entry)
REX_EXPORT(__imp__NetDll_bind, rex::kernel::xam::NetDll_bind_entry)
REX_EXPORT(__imp__NetDll_connect, rex::kernel::xam::NetDll_connect_entry)
REX_EXPORT(__imp__NetDll_listen, rex::kernel::xam::NetDll_listen_entry)
REX_EXPORT(__imp__NetDll_accept, rex::kernel::xam::NetDll_accept_entry)
REX_EXPORT(__imp__NetDll_select, rex::kernel::xam::NetDll_select_entry)
REX_EXPORT(__imp__NetDll_recv, rex::kernel::xam::NetDll_recv_entry)
REX_EXPORT(__imp__NetDll_recvfrom, rex::kernel::xam::NetDll_recvfrom_entry)
REX_EXPORT(__imp__NetDll_send, rex::kernel::xam::NetDll_send_entry)
REX_EXPORT(__imp__NetDll_sendto, rex::kernel::xam::NetDll_sendto_entry)
REX_EXPORT(__imp__NetDll___WSAFDIsSet, rex::kernel::xam::NetDll___WSAFDIsSet_entry)
REX_EXPORT(__imp__NetDll_WSASetLastError, rex::kernel::xam::NetDll_WSASetLastError_entry)

REX_EXPORT_STUB(__imp__NetDll_UpnpActionCalculateWorkBufferSize);
REX_EXPORT_STUB(__imp__NetDll_UpnpActionCreate);
REX_EXPORT_STUB(__imp__NetDll_UpnpActionGetResults);
REX_EXPORT_STUB(__imp__NetDll_UpnpCleanup);
REX_EXPORT_STUB(__imp__NetDll_UpnpCloseHandle);
REX_EXPORT_STUB(__imp__NetDll_UpnpDescribeCreate);
REX_EXPORT_STUB(__imp__NetDll_UpnpDescribeGetResults);
REX_EXPORT_STUB(__imp__NetDll_UpnpDoWork);
REX_EXPORT_STUB(__imp__NetDll_UpnpEventCreate);
REX_EXPORT_STUB(__imp__NetDll_UpnpEventGetCurrentState);
REX_EXPORT_STUB(__imp__NetDll_UpnpEventUnsubscribe);
REX_EXPORT_STUB(__imp__NetDll_UpnpSearchCreate);
REX_EXPORT_STUB(__imp__NetDll_UpnpSearchGetDevices);
REX_EXPORT_STUB(__imp__NetDll_UpnpStartup);
REX_EXPORT_STUB(__imp__NetDll_WSACancelOverlappedIO);
REX_EXPORT_STUB(__imp__NetDll_WSAEventSelect);
REX_EXPORT(__imp__NetDll_WSAGetOverlappedResult, rex::kernel::xam::NetDll_WSAGetOverlappedResult_entry)
REX_EXPORT_STUB(__imp__NetDll_WSARecv);
REX_EXPORT_STUB(__imp__NetDll_WSASend);
REX_EXPORT_STUB(__imp__NetDll_WSAStartupEx);
REX_EXPORT_STUB(__imp__NetDll_XHttpCloseHandle);
REX_EXPORT_STUB(__imp__NetDll_XHttpConnect);
REX_EXPORT_STUB(__imp__NetDll_XHttpCrackUrl);
REX_EXPORT_STUB(__imp__NetDll_XHttpCrackUrlW);
REX_EXPORT_STUB(__imp__NetDll_XHttpCreateUrl);
REX_EXPORT_STUB(__imp__NetDll_XHttpCreateUrlW);
REX_EXPORT_STUB(__imp__NetDll_XHttpDoWork);
REX_EXPORT_STUB(__imp__NetDll_XHttpGetPerfCounters);
REX_EXPORT_STUB(__imp__NetDll_XHttpOpen);
REX_EXPORT_STUB(__imp__NetDll_XHttpOpenRequest);
REX_EXPORT_STUB(__imp__NetDll_XHttpOpenRequestUsingMemory);
REX_EXPORT_STUB(__imp__NetDll_XHttpQueryAuthSchemes);
REX_EXPORT_STUB(__imp__NetDll_XHttpQueryHeaders);
REX_EXPORT_STUB(__imp__NetDll_XHttpQueryOption);
REX_EXPORT_STUB(__imp__NetDll_XHttpReadData);
REX_EXPORT_STUB(__imp__NetDll_XHttpReceiveResponse);
REX_EXPORT_STUB(__imp__NetDll_XHttpResetPerfCounters);
REX_EXPORT_STUB(__imp__NetDll_XHttpSendRequest);
REX_EXPORT_STUB(__imp__NetDll_XHttpSetCredentials);
REX_EXPORT_STUB(__imp__NetDll_XHttpSetOption);
REX_EXPORT_STUB(__imp__NetDll_XHttpSetStatusCallback);
REX_EXPORT_STUB(__imp__NetDll_XHttpShutdown);
REX_EXPORT_STUB(__imp__NetDll_XHttpStartup);
REX_EXPORT_STUB(__imp__NetDll_XHttpWriteData);
REX_EXPORT_STUB(__imp__NetDll_XNetConnect);
REX_EXPORT(__imp__NetDll_XNetCreateKey, rex::kernel::xam::NetDll_XNetCreateKey_entry)  // port 528
REX_EXPORT_STUB(__imp__NetDll_XNetDnsReverseLookup);
REX_EXPORT_STUB(__imp__NetDll_XNetDnsReverseRelease);
REX_EXPORT_STUB(__imp__NetDll_XNetGetBroadcastVersionStatus);
REX_EXPORT_STUB(__imp__NetDll_XNetGetConnectStatus);
REX_EXPORT_STUB(__imp__NetDll_XNetGetSystemLinkPort);
REX_EXPORT_STUB(__imp__NetDll_XNetGetXnAddrPlatform);
REX_EXPORT_STUB(__imp__NetDll_XNetInAddrToServer);
REX_EXPORT(__imp__NetDll_XNetQosGetListenStats, rex::kernel::xam::NetDll_XNetQosGetListenStats_entry)  // port 528
REX_EXPORT_STUB(__imp__NetDll_XNetQosLookup);
REX_EXPORT(__imp__NetDll_XNetRegisterKey, rex::kernel::xam::NetDll_XNetRegisterKey_entry)  // port 528
REX_EXPORT_STUB(__imp__NetDll_XNetReplaceKey);
REX_EXPORT_STUB(__imp__NetDll_XNetServerToInAddr);
REX_EXPORT_STUB(__imp__NetDll_XNetSetOpt);
REX_EXPORT_STUB(__imp__NetDll_XNetStartupEx);
REX_EXPORT_STUB(__imp__NetDll_XNetTsAddrToInAddr);
REX_EXPORT_STUB(__imp__NetDll_XNetUnregisterInAddr);
REX_EXPORT(__imp__NetDll_XNetUnregisterKey, rex::kernel::xam::NetDll_XNetUnregisterKey_entry)  // port 528
REX_EXPORT_STUB(__imp__NetDll_XmlDownloadContinue);
REX_EXPORT_STUB(__imp__NetDll_XmlDownloadGetParseTime);
REX_EXPORT_STUB(__imp__NetDll_XmlDownloadGetReceivedDataSize);
REX_EXPORT_STUB(__imp__NetDll_XmlDownloadStart);
REX_EXPORT_STUB(__imp__NetDll_XmlDownloadStop);
REX_EXPORT_STUB(__imp__NetDll_XnpCapture);
REX_EXPORT_STUB(__imp__NetDll_XnpConfig);
REX_EXPORT_STUB(__imp__NetDll_XnpConfigUPnP);
REX_EXPORT_STUB(__imp__NetDll_XnpConfigUPnPPortAndExternalAddr);
REX_EXPORT_STUB(__imp__NetDll_XnpEthernetInterceptRecv);
REX_EXPORT_STUB(__imp__NetDll_XnpEthernetInterceptSetCallbacks);
REX_EXPORT_STUB(__imp__NetDll_XnpEthernetInterceptSetExtendedReceiveCallback);
REX_EXPORT_STUB(__imp__NetDll_XnpEthernetInterceptXmit);
REX_EXPORT_STUB(__imp__NetDll_XnpEthernetInterceptXmitAsIp);
REX_EXPORT_STUB(__imp__NetDll_XnpGetActiveSocketList);
REX_EXPORT_STUB(__imp__NetDll_XnpGetConfigStatus);
REX_EXPORT_STUB(__imp__NetDll_XnpGetKeyList);
REX_EXPORT_STUB(__imp__NetDll_XnpGetQosLookupList);
REX_EXPORT_STUB(__imp__NetDll_XnpGetSecAssocList);
REX_EXPORT_STUB(__imp__NetDll_XnpGetVlanXboxName);
REX_EXPORT_STUB(__imp__NetDll_XnpLoadConfigParams);
REX_EXPORT_STUB(__imp__NetDll_XnpLoadMachineAccount);
REX_EXPORT_STUB(__imp__NetDll_XnpLogonClearChallenge);
REX_EXPORT_STUB(__imp__NetDll_XnpLogonClearQEvent);
REX_EXPORT_STUB(__imp__NetDll_XnpLogonGetChallenge);
REX_EXPORT_STUB(__imp__NetDll_XnpLogonGetQFlags);
REX_EXPORT_STUB(__imp__NetDll_XnpLogonGetQVals);
REX_EXPORT_STUB(__imp__NetDll_XnpLogonGetStatus);
REX_EXPORT_STUB(__imp__NetDll_XnpLogonSetChallengeResponse);
REX_EXPORT_STUB(__imp__NetDll_XnpLogonSetPState);
REX_EXPORT_STUB(__imp__NetDll_XnpLogonSetQEvent);
REX_EXPORT_STUB(__imp__NetDll_XnpLogonSetQFlags);
REX_EXPORT_STUB(__imp__NetDll_XnpLogonSetQVals);
REX_EXPORT_STUB(__imp__NetDll_XnpNoteSystemTime);
REX_EXPORT_STUB(__imp__NetDll_XnpPersistTitleState);
REX_EXPORT_STUB(__imp__NetDll_XnpQosHistoryGetAggregateMeasurement);
REX_EXPORT_STUB(__imp__NetDll_XnpQosHistoryGetEntries);
REX_EXPORT_STUB(__imp__NetDll_XnpQosHistoryLoad);
REX_EXPORT_STUB(__imp__NetDll_XnpQosHistorySaveMeasurements);
REX_EXPORT_STUB(__imp__NetDll_XnpRegisterKeyForCallerType);
REX_EXPORT_STUB(__imp__NetDll_XnpReplaceKeyForCallerType);
REX_EXPORT_STUB(__imp__NetDll_XnpSaveConfigParams);
REX_EXPORT_STUB(__imp__NetDll_XnpSaveMachineAccount);
REX_EXPORT_STUB(__imp__NetDll_XnpSetVlanXboxName);
REX_EXPORT_STUB(__imp__NetDll_XnpToolIpProxyInject);
REX_EXPORT_STUB(__imp__NetDll_XnpToolSetCallbacks);
REX_EXPORT_STUB(__imp__NetDll_XnpUnregisterKeyForCallerType);
REX_EXPORT_STUB(__imp__NetDll_XnpUpdateConfigParams);
REX_EXPORT_STUB(__imp__NetDll_getpeername);
REX_EXPORT(__imp__NetDll_getsockname, rex::kernel::xam::NetDll_getsockname_entry)
REX_EXPORT_STUB(__imp__NetDll_getsockopt);

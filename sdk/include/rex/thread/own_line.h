/**
 * Port 1911 (host code round, 2026-12-28; ideas 9501 and 9502): what the kernel's calls ask about the very thread they run on, on one
 * line of that thread's memory, found without a call.
 *
 * Each was a thread_local of its own: the XThread, the memory helpers' Poster (rex/helper_rest.h), the mutex given up during waits (port
 * 472), the core layout applied (port 103), the slot of the stall watchdog's note (port 678). A blocking wait asked for four of them, each on
 * another line and each behind a call to libnx's __aarch64_read_tp (-mtp=soft); on the console a fifth of the samples of a wait for an
 * event stood at two of the loads. Here the first of them brings the others.
 *
 * Own(): libnx's answer is the word at 0x1F8 of the thread's region (its ThreadVars::tls_tp), as in blur_small_alloc.cpp's MyLists; the line's
 * place in the thread's block is the linker's. The compiler may keep the address over calls, as it does a thread_local's.
 * On the PC a thread_local as before, one in each module, as the variables were.
 */
#pragma once

#include <cstdint>
#include <mutex>

#include <rex/hot_data.h>

namespace rex::helper_rest {
struct Poster;
}
namespace rex::system {
class XThread;
}

namespace rex::thread {

struct alignas(64) OwnLine {
  system::XThread* xthread = nullptr;            // XThread::Current (null: a thread of the host's)
  helper_rest::Poster* poster = nullptr;         // helper_rest::t_poster
  std::mutex* given_up_in_waits = nullptr;       // port 472: SetMutexReleasedDuringGuestWaits
  uint32_t layout_applied = 0;                   // port 103: the generation of the core layout this thread has applied
  int32_t critsec_slot = -1;                     // port 678: its CritSecWaitSlot, -1: none yet
  void* posix_condition = nullptr;               // port 1917: threading_posix.cpp's PosixCondition<Thread> (null: not asked yet)
  bool alertable = false;                        // port 1917: in an alertable wait or sleep (threading_posix.cpp)
};
static_assert(sizeof(OwnLine) == 64);

#if defined(__SWITCH__) && defined(__aarch64__)
// (sdk/src/system/xthread.cpp has it. The name is for the assembly below.)
REX_IN_PROGRAM extern constinit thread_local OwnLine t_own_line __asm__("rex_thread_own_line");
[[gnu::always_inline]] inline OwnLine& Own() {
  const char* region;
  __asm__("mrs %0, tpidrro_el0" : "=r"(region));
  char* p = *reinterpret_cast<char* const*>(region + 0x1F8);
  __asm__(
      "add %0, %0, #:tprel_hi12:rex_thread_own_line, lsl #12\n\t"
      "add %0, %0, #:tprel_lo12_nc:rex_thread_own_line"
      : "+r"(p));
  return *reinterpret_cast<OwnLine*>(p);
}
#else
inline constinit thread_local OwnLine t_own_line;
inline OwnLine& Own() { return t_own_line; }
#endif

}  // namespace rex::thread

#pragma once

#include <string>

#include <atomic>
#include <cstddef>
#include <cstdint>

#include <rex/hot_data.h>  // port 1463

// blur-nx (2026-11-14): what the Switch stall watchdog (app/src/profiler/stall_watch_switch.cpp) prints about guest
// waits, for the boot black screen whose frames keep coming while the loader threads wait on events that never
// wake them (a lost wakeup or a missing set: the dumps tell which).
//
// Every blocking guest wait (XObject::Wait / WaitMultiple / SignalAndWait with a timeout other than 0) marks its
// thread's slot with the object's handle, type and the time it began; the slot is cleared when the wait returns.
// Every set, pulse and reset of an event and every release of a semaphore or mutant is noted against its handle
// (the last time and a count). So a dump can say, for each blocked thread, what it waits on, for how long, and whether
// that object was set after the wait began (the thread missed it, or another waiter took it) or not since (nobody set
// it). NtReadFile's calls are counted too: the watchdog's "quiet" trigger dumps when no file has been read for a while.
//
// Off (one relaxed load per call) until the watchdog turns it on (g_on, g_reads_on). Diagnostics only: what a dump reads may be a moment
// stale or, for a reused handle, another object's; nothing here changes what the game does.
namespace rex::system::waitreg {

REX_IN_PROGRAM extern std::atomic<bool> g_on;        // the waits and the signals
REX_IN_PROGRAM extern std::atomic<bool> g_reads_on;  // the file reads (the quiet trigger needs only these)
// mua2-nx (2026-12-08): turns both on from the app (its blank-frame dump, app/src/profiler/profiler.cpp). A function,
// since the PC executable does not link the SDK's data symbols from the app side.
void TurnOn(bool waits, bool reads);
// Port 592 (Theft4-NX U45, ffaa3ac): with g_on, each blocking XObject::Wait also notes the waited object's guest
// address and the waiting thread's KTHREAD (NoteObject), so a dump can show a critical section's owner by name. Set by
// the app (banjo_stall_watch_critsec_owner).
REX_IN_PROGRAM extern std::atomic<bool> g_objects_on;

enum WaitKind : uint32_t { kWaitOne = 1, kWaitAny = 2, kWaitAll = 3, kSignalAndWait = 4 };
enum SignalKind : uint32_t { kSet = 1, kPulse = 2, kReset = 3, kRelease = 4 };

void BeginSlow(uint32_t handle, uint32_t object_type, uint32_t count, uint32_t kind, int64_t timeout_ms);
void EndSlow();
void NoteSignalSlow(uint32_t handle, uint32_t kind);
void NoteFileReadSlow(uint64_t bytes);
void NoteObjectSlow(uint32_t object_guest, const void* object_host, uint32_t own_kthread);

// timeout_ms < 0: none (an untimed wait). Waits with a timeout of 0 (polls) are not marked.
inline void Begin(uint32_t handle, uint32_t object_type, uint32_t count, uint32_t kind, int64_t timeout_ms) {
  if (LoadPlain(g_on) && timeout_ms != 0) [[unlikely]]
    BeginSlow(handle, object_type, count, kind, timeout_ms);
}
inline void End() {
  if (LoadPlain(g_on)) [[unlikely]] EndSlow();
}
inline void NoteSignal(uint32_t handle, uint32_t kind) {
  if (LoadPlain(g_on) && handle != 0) [[unlikely]] NoteSignalSlow(handle, kind);
}
// An object's set or release, by its first handle (none: not noted). (Port 1463, host code round, 2026-12-27; idea 6628: a
// signal carries one load and one branch of it.)
template <typename Object>
[[gnu::noinline, gnu::cold]] void NoteSignalOfSlow(Object* object, uint32_t kind) {
  auto& handles = object->handles();
  if (!handles.empty()) NoteSignalSlow(uint32_t(handles[0]), kind);
}
template <typename Object>
inline void NoteSignalOf(Object* object, uint32_t kind) {
  if (LoadPlain(g_on)) [[unlikely]] NoteSignalOfSlow(object, kind);
}
// Port 592: right after Begin (the same thread, the same wait): the object's guest address and host pointer (0 / null:
// unknown) and the waiting thread's own KTHREAD (0: unknown).
inline bool ObjectNotesOn() {
  return LoadPlain(g_on) && LoadPlain(g_objects_on);
}
inline void NoteFileRead(uint64_t bytes) {
  if (LoadPlain(g_reads_on)) [[unlikely]] NoteFileReadSlow(bytes);
}

// A monotonic clock in nanoseconds (the times below are on it).
uint64_t NowNs();
// Port 1185 (mf2_nx): called by a thread at the end of a wait that was noted, while a trace is being taken (wait_trace.cpp);
// null otherwise.
struct WaitEnd {
  uint64_t since_ns = 0;
  uint32_t host_thread = 0, guest[3] = {}, handle = 0, kind = 0;
};
using WaitEndHook = void (*)(const WaitEnd&);
extern std::atomic<WaitEndHook> g_wait_end_hook;

// Port 167 (from fnxf_xiii, its notes of 2026-10-22 and 10-25): the waiting guest thread's LR (the return address of
// the wait's caller) and the four return addresses above it on its guest stack's back chain, bounded by its KTHREAD
// stack (xobject.cpp). The wait's caller is often a wrapper (WaitForSingleObject): the callers above it say who waits.
void WaitGuestCallers(uint32_t out[5]);

struct WaitView {
  uint32_t host_thread;  // the host thread's handle (Switch: libnx's; elsewhere the OS thread id, mua2-nx 2026-12-08)
  uint32_t handle;       // the (first) object's handle
  uint32_t object_type;  // XObject::Type
  uint32_t count;        // objects waited on
  uint32_t kind;         // WaitKind
  int64_t timeout_ms;    // < 0: none
  uint64_t since_ns;
  uint32_t guest[5];     // port 167: the guest LR and four callers above it (0: unknown)
  uint32_t object_guest; // port 592 (NoteObject): the object's guest address (0: unknown)
  const void* object_host;
};
// The waits blocked right now (at most max), in slot order.
size_t CopyWaits(WaitView* out, size_t max);

// Port 592 (Theft4-NX U45): the host thread (WaitView::host_thread's kind) whose guest thread has this KTHREAD, among the
// threads that have blocked since the watchdog started (a thread that never blocked is not known); 0: none.
uint32_t HostThreadOfKthread(uint32_t kthread);
// A guest RTL_CRITICAL_SECTION read around its event (the dispatcher header at its start; LockCount at +16,
// RecursionCount at +20, OwningThread at +24, big-endian), now: a moment stale is fine for a dump.
struct CritSecView {
  bool read = false;  // false: not read (no address, or its words would cross into the next page)
  bool fits = false;  // the words look like a critical section someone holds (lock count >= 0, recursion >= 1, owner)
  int32_t lock_count = 0, recursion = 0;
  uint32_t owner = 0;  // the owner's KTHREAD
};
CritSecView ReadCriticalSection(uint32_t object_guest, const void* object_host);

struct SignalView {
  bool seen = false;
  uint64_t last_set_ns = 0;    // a set, pulse or release
  uint64_t last_reset_ns = 0;
  uint32_t sets = 0;
  uint32_t resets = 0;
  uint32_t last_setter = 0;    // mua2-nx (2026-12-08): the host thread of the last set (Switch: libnx's handle;
                               // elsewhere the OS thread id, the log's [tNNN])
  uint32_t last_set_lr = 0;      // Port 678 (prototype-nx, 2026-11-28): the last set / release's guest LR (0: unknown)
  uint32_t last_set_thread = 0;  // and host thread
};
SignalView FindSignal(uint32_t handle);

uint64_t FileReads();
uint64_t FileReadBytes();

// Port 678 (prototype-nx, 2026-11-28, the intermittent freeze with the host "main" thread blocked in RtlEnterCriticalSection):
// every guest critical section a thread blocks on, with the section's owner at dump time (xboxkrnl_rtl.cpp). One
// line a blocked section, for the stall watchdog's dump; empty when none.
std::string DescribeCritSecWaits();

}  // namespace rex::system::waitreg

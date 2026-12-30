#pragma once
/**
 * @file        sys_counters.h
 * @brief       Passive counters of the host runtime's own overhead (wake-ups, lock stalls) shown in the
 *              Switch profiler report line "system". Relaxed atomic adds; compiled out off the Switch.
 *
 * The ids index the profiler's counter array (src/ui/switch_perf.cpp, kCounterCount); the report prints
 * the per-second delta of each. Keep the enum in sync with the report line there.
 *
 * sasrt-nx (2026-10-12): off the Switch the same sites, and the REX_SYS_CENSUS ones, count into
 * rex::syscount::g_census (a plain load and store each: a lost count does not matter), which the app
 * prints when it wants a census of the runtime's calls (how often the guest reads the clock, enters a
 * critical section, sets an event, looks a handle up). On the Switch REX_SYS_CENSUS is nothing: a count
 * per call is the kind of cost the census is there to find.
 */

#include <atomic>
#include <cstddef>
#include <cstdint>

#include <rex/hot_data.h>  // port 1493: REX_IN_PROGRAM, LoadPlain

namespace rex::syscount {

enum : unsigned {
  kAlertSlice = 40,       // alertable wait woke from its poll slice without anything to do
  kAlertWake = 41,        // alertable wait interrupted by a queued user callback / APC hint
  kMultiBlock = 42,       // WaitMultiple parked on its wake point (event-driven)
  kMultiWake = 43,        // ... woken by a signalled handle
  kMultiSafety = 44,      // ... woke by the safety re-poll (a handle changed without telling us)
  kMultiPoll = 45,        // legacy WaitMultiple 1 ms sleep polls (thread_wait_blocking = false)
  kTimestampTick = 46,    // KeTimeStampBundle timer callbacks
  kClockCall = 47,        // UpdateGuestClock calls
  kClockBlocked = 48,     // ... that found the clock mutex taken (clock_lock_free = false only)
  kObjLookup = 49,        // ObjectTable::LookupObject calls
  kObjBlocked = 50,       // ... that found the global critical region taken
  kVolumeMask = 51,       // XAudioGetVoiceCategoryVolumeChangeMask calls
  kVblankTick = 52,       // native vblank thread wake-ups (app)
  kAudioNative = 53,      // native audio DSP replacements run (app)
  kAudioMismatch = 54,    // ... validate mode mismatches (app)
  kCritSecWait = 55,      // RtlEnterCriticalSection fell into a full host wait
  kSignalIdle = 56,       // event / semaphore signals that found nobody blocked: no wake syscall (thread_signal_skip_idle)
  kCount = 57,
  // Census only (REX_SYS_CENSUS: never counted on the Switch).
  kCensusCritSecEnter = 57,   // RtlEnterCriticalSection calls
  kCensusCritSecRecursive = 58,  // ... that already owned the section
  kCensusEventSet = 59,       // XEvent::Set calls
  kCensusSemRelease = 60,     // XSemaphore releases
  kCensusWait = 61,           // XObject waits (single)
  kCensusNativeObject = 62,   // XObject::GetNativeObject calls (a guest dispatcher object looked up)
  kCensusTryEnter = 63,       // RtlTryEnterCriticalSection calls
  kCensusFlushWrite = 64,     // guest code switched the host flush mode (an `msr fpcr` on AArch64)
  kCensusFlushSame = 65,      // ... of those, unconditional writes that left the mode as it was
  kCensusNoteShaderLocked = 66,  // NoteShaderObject calls that took the shared mutex (app)
  kCensusCritSecPcrOwner = 67,   // critical section calls that took the owner id from the PCR (no thread lookup)
  kCensusCritSecOwnerMismatch = 68,  // ... where that id was not the looked-up thread's (PC self-check: must be 0)
  // The SDK's own overhead (sa2-nx, the third survey of 2026-10-12): how often the runtime makes an out-of-line
  // call for something that is one load or nothing.
  kCensusLogCall = 69,        // log statements executed (rex::GetLoggerRaw calls), at any level, written or not
  kCensusLookupHeap = 70,     // Memory::LookupHeap calls (one inside every Memory::TranslateVirtual)
  kCensusRetainRelease = 71,  // XObject::Retain and Release calls
  kCensusKernelState = 72,    // rex::system::kernel_state calls
  // banjo-nx (2026-10-14): the rounding mode of each guest FPSCR write (mtfsf). tools/fp_sign_ops.py (float negation
  // folds) is exact only while the game never selects round-up or round-down.
  kCensusRoundNearest = 76,   // guest FPSCR writes with RN = round to nearest
  kCensusRoundZero = 77,      // ... RN = toward zero
  kCensusRoundUpDown = 78,    // ... RN = toward +infinity or -infinity
  // blur-nx (2026-11-12, codegen-ideas-3 CG-13's census; PC game code only, REX_DIET_CENSUS_ON): the scalar FPU code
  // that one flush mode for all code would change. An FPU-mode region is the guest code between a switch of the flush
  // mode off and the next switch on; at that switch the host's sticky flags tell whether any operation in it met a
  // denormal operand or gave an underflow (x86 MXCSR DE / UE; a lower bound: x86 raises UE only on an inexact tiny
  // result). The any-mode helpers' cold paths (rex/ppc/diet_ops.h) are counted as before (g_rex_diet_census[3]).
  kCensusFpuRegions = 79,     // FPU-mode regions ended by a switch of the flush mode on
  kCensusFpuDenormal = 80,    // ... of those, with a denormal operand or an underflow inside
  // blur-nx (2026-11-13, #57 / #34 of Blur's docs/cpu-near-exact-50-1113.md): single-object waits with a zero timeout
  // (polls), and of those the ones that timed out (each then yields: MaybeYield).
  kCensusWaitPoll = 81,
  kCensusWaitPollTimeout = 82,
  kCensusWaitSignalled = 83,  // single-object waits of any timeout that succeeded
  // renut-ultimate (2026-11-30, port 405): what ports 403 and 404 act on, for the porting and rebasing prompts' census
  // run ("[census] threading" line). Ports 401 and 402's are kObjLookup and kCritSecWait above.
  kCensusMutantWait = 84,       // single-object waits on a mutant (thread_mutant_acquire_fast's calls)
  kCensusMutantRelease = 85,    // mutant releases
  kCensusEventPulse = 86,       // PulseEvent calls (KePulseEvent, NtPulseEvent)
  kCensusSignalWaitEvent = 87,  // SignalObjectAndWait calls that wait on an event (thread_event_pulse_exact's arm)
  kCensusCount = 88,
};

// renut-ultimate (2026-11-30, port 405): Switch profiler ids (RexSwitchPerfAdd, the "system" line's window counts;
// REX_SYS_SWITCH_COUNT, nothing off the Switch, where the census ids above count the same calls). Rare calls only.
inline constexpr unsigned kSwitchLateGrant = 60;        // an event's address-wait release taken by a thread that began
                                                         // waiting after it (thread_event_pulse_exact off: its case)
inline constexpr unsigned kSwitchEventPulse = 61;       // PulseEvent calls
inline constexpr unsigned kSwitchNotifyNobody = 63;     // port 1698: std::condition_variable notifies with nobody waiting (no call)
inline constexpr unsigned kSwitchSignalWaitEvent = 62;  // SignalObjectAndWait calls that wait on an event

#if !defined(__SWITCH__)
// Out of line: the table lives in the runtime library (a DLL on Windows, whose data is not exported).
void Census(unsigned id, uint64_t n);
uint64_t CensusRead(unsigned id);
// Census by code address: counts id, and (once CensusSitesEnable(true) was called) the address this was called from.
// CensusSites copies the `capacity` most counted addresses (cumulative) and returns how many it wrote.
void CensusSite(unsigned id);
void CensusSitesEnable(bool on);
size_t CensusSites(uint64_t* addresses, uint64_t* counts, size_t capacity);
// blur-nx (2026-11-12, CG-13's census): the code addresses where a scalar result met a denormal, in a table of their
// own (a flush-mode switch site and a denormal site are different questions). CensusDenormalSite counts one at
// `address` (the any-mode helpers' cold paths pass their return address); CensusFpuRegionEnd is called by the switch
// of the flush mode on with the host's status word, counts the region and, when its flags show a denormal operand or
// an underflow, the code address the switch was called from. CensusDenormalSites copies the most counted.
void CensusDenormalSite(uint64_t address);
void CensusFpuRegionEnd(uint32_t csr);
size_t CensusDenormalSites(uint64_t* addresses, uint64_t* counts, size_t capacity);
// Calls per kernel export (third survey, 2026-10-12): every REX_HOOK / REX_EXPORT counts itself here in PC builds,
// so a run shows which host functions the game calls most. ExportCounter returns the export's counter (created
// on first use; call it once per export and keep the pointer); ExportCensus copies the `capacity` most called.
std::atomic<uint64_t>* ExportCounter(const char* name);
size_t ExportCensus(const char** names, uint64_t* counts, size_t capacity);
#endif

}  // namespace rex::syscount

#if defined(__SWITCH__)
extern "C" void RexSwitchPerfAdd(unsigned id, uint64_t value);
// Game-code batch 4, idea 260 (2026-12-14): whether anybody reads the counters, looked at here and not behind a call
// (switch_perf.cpp; false in a build that writes no report).
namespace rex::syscount {
// (port 1493: read in place, hidden and as one plain load: rex/hot_data.h)
REX_IN_PROGRAM extern std::atomic<bool> g_switch_counting;
}
// Port 1696 (host code round, 2026-12-27): is there a reader for the frame's times that nothing but the 10 s reports prints? Not in a
// player's build (log_level "off"): what is measured for them every frame (looks at the clock, sums under a lock) is then not measured.
// Apart from g_switch_counting: renut_report_pacing_only prints them at log_level "warn", and a log switched on during play does too
// (ReportsMayCome, logging.cpp).
namespace rex::syscount {
REX_IN_PROGRAM extern std::atomic<bool> g_frame_reports;
[[gnu::always_inline]] inline bool ReportIsWritten() { return LoadPlain(g_frame_reports); }
inline void ReportsMayCome() { g_frame_reports.store(true, std::memory_order_relaxed); }
}
#define REX_SYS_COUNT(id, n)                                                     \
  do {                                                                           \
    if (::rex::LoadPlain(::rex::syscount::g_switch_counting))                    \
      RexSwitchPerfAdd((id), static_cast<uint64_t>(n));                          \
  } while (0)
#define REX_SYS_SWITCH_COUNT(id, n) REX_SYS_COUNT((id), (n))  // port 405
#define REX_SYS_CENSUS(id, n) ((void)0)
#define REX_SYS_CENSUS_SITE(id) ((void)0)
#else
namespace rex::syscount {
inline bool ReportIsWritten() { return true; }  // (port 1696)
inline void ReportsMayCome() {}
}
#define REX_SYS_SWITCH_COUNT(id, n) ((void)0)  // port 405
#define REX_SYS_CENSUS_SITE(id) ::rex::syscount::CensusSite((id))
#define REX_SYS_COUNT(id, n) ::rex::syscount::Census((id), static_cast<uint64_t>(n))
#define REX_SYS_CENSUS(id, n) ::rex::syscount::Census((id), static_cast<uint64_t>(n))
#endif

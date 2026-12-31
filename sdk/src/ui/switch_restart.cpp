// Port 1018 (sims3-nx, Zumoly, 2026-12-26): a title that starts itself again (XamLoaderLaunchTitle), or leaves to the
// dashboard, through the system instead of the homebrew loader (xam_relaunch_by_system, off).
//
// Port 205 goes back to the loader with envSetNextLoad. By the peer's report, forwarders made by sphaira 1.0 and Switch
// Launcher read the next NRO into a buffer as large as the heap, and the kernel refuses that buffer (0xD401) while any
// page of the heap is still lent out (the paused threads' stacks, the audio's transfer memory, the GPU's buffers). Nothing
// in this process can give all of those back, so the process ends and the system starts the program again.
//
// Changed from the peer's: with nobody to ask for, or a start the system refuses, nothing has changed and the caller goes
// on to the homebrew loader as before (the peer's ended the program); which program is asked for is a tested rule
// (rex/kernel/xam/relaunch_rule.h) and never a retail title's id from the saved file.
#ifdef __SWITCH__
#include <switch.h>

#include <malloc.h>  // port 1275: __malloc_lock
#include <sys/reent.h>
#include <unistd.h>

#include <cstdio>

#include <rex/kernel/xam/relaunch_rule.h>

extern "C" unsigned int RexSwitchPauseOtherThreads(void);  // switch_perf.cpp
extern "C" unsigned int RexCodeBlocksRestoreOrdered(void);  // switch_code_blocks.cpp

namespace {

using rex::kernel::xam::ForwarderIdFile;

u64 ProgramId() {
  u64 id = 0;
  return R_SUCCEEDED(svcGetInfo(&id, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0)) ? id : 0;
}

// The running program's own RomFS (not the NRO's) says which NRO it starts: sphaira's forwarders, and those of its kind.
bool ProgramStartsThisNro(const char* nro) {
  if (!nro || !nro[0]) return false;  // no loader (an emulator, which aborts on the call below)
  if (R_FAILED(romfsMountFromCurrentProcess("program"))) return false;
  char path[FS_MAX_PATH] = {};
  if (FILE* f = fopen("program:/nextNroPath", "rb")) {
    path[fread(path, 1, sizeof(path) - 1, f)] = 0;
    fclose(f);
  }
  romfsUnmount("program");
  return rex::kernel::xam::IsSameNro(path, nro);
}

u64 SavedForwarder(const char* nro) {
  const std::string file = ForwarderIdFile(nro);
  unsigned long long id = 0;
  if (file.empty()) return 0;
  if (FILE* f = fopen(file.c_str(), "r")) {
    if (fscanf(f, "%16llx", &id) != 1) id = 0;
    fclose(f);
  }
  return id;
}

bool IsApplication() {
  const AppletType type = appletGetAppletType();
  return type == AppletType_Application || type == AppletType_SystemApplication;
}

// Every other thread is paused by now: only system calls from here on (a lock one of them holds would never come free).
[[noreturn]] void Leave(bool started) {
  if (started) {
    for (int i = 0; i < 50; ++i) svcSleepThread(100000000LL);  // the system ends this process for the one it starts
  }
  serviceDispatch(appletGetServiceSession_SelfController(), 0);  // ISelfController::Exit
  for (int i = 0; i < 100; ++i) svcSleepThread(100000000LL);
  svcExitProcess();
  __builtin_unreachable();
}

}  // namespace

// 1 when the system runs this as an application (it can be asked for a start), 0 in an applet.
extern "C" int RexSwitchCanAskSystem(void) { return IsApplication() ? 1 : 0; }

// Once a start: the forwarder made for this NRO is written down, for a later relaunch from a launcher. Its id, or 0.
extern "C" unsigned long long RexSwitchRememberForwarder(const char* nro) {
  if (!IsApplication() || !ProgramStartsThisNro(nro)) return 0;
  const u64 id = ProgramId();
  const std::string file = ForwarderIdFile(nro);
  if (id && !file.empty() && SavedForwarder(nro) != id) {
    if (FILE* f = fopen(file.c_str(), "w")) {
      fprintf(f, "%016llx\n", static_cast<unsigned long long>(id));
      fclose(f);
    }
  }
  return id;
}

// The program a relaunch asks for; 0: none, the homebrew loader's way is left.
extern "C" unsigned long long RexSwitchRestartTarget(const char* nro, int* own) {
  *own = 0;
  if (!nro || !nro[0] || !IsApplication()) return 0;
  const auto target = rex::kernel::xam::PickRelaunchTarget(ProgramId(), ProgramStartsThisNro(nro), SavedForwarder(nro));
  *own = target.own ? 1 : 0;
  return target.id;
}

// Ends the program, asking for `target` first (0: only ends). Everything to keep is on the card before this. Returns only
// when the system refused the start (its result), with nothing changed.
extern "C" unsigned int RexSwitchLeaveThroughSystem(unsigned long long target) {
  appletLockExit();  // the process stays until the others are paused
  if (target) {
    const Result rc = appletRequestLaunchApplication(target, nullptr);
    if (R_FAILED(rc)) {
      appletUnlockExit();
      return rc;
    }
  }
  svcSleepThread(200000000LL);  // the log writer has a thread of its own: the last lines reach the card
  RexSwitchPauseOtherThreads();
  appletUnlockExit();
  Leave(target != 0);
}

/*
 * Port 1275 (MPayne3-nx, maafeu, 2026-12-26; xam_relaunch_ordered_exit): back to the homebrew loader (port 205, port 935). libnx's exit
 * still works after the other threads are paused: fsdevUnmountAll frees each mounted device's text (malloc's lock) and
 * closes its file system on a session of the pool (a lock, and a wait for a free one: a thread paused inside a read keeps
 * its own), and the code blocks' way back asks for the address space's lock. A thread stopped with one of them in
 * its hands holds the exit for ever, on a black screen. So:
 *   1. the address space's lock and malloc's are taken here, while the threads that have them still run (in this order:
 *      virtmemAddReservation allocates under the first). Malloc's is recursive: the exit's own free passes.
 *   2. the card is unmounted while they run: reads under way finish and give their session back. (An open in the
 *      moments before the pause finds no card.) The exit then finds nothing mounted: no free, no session.
 *   3. the threads are paused, the guest's first, and stay so. The locks are never given back: an unlock would hand
 *      one to a paused thread that waits for it.
 * What is left takes only the locks of the services' own start and end, which no thread holds in the middle of a game.
 */
extern "C" [[noreturn]] void RexSwitchLeaveToLoader(const unsigned int* guest, unsigned int count, int pause_host, int swap_back) {
  const Handle self = threadGetCurHandle();
  virtmemLock();
  __malloc_lock(_REENT);
  fsdevUnmountAll();
  for (unsigned int i = 0; i < count; ++i) {
    if (guest[i] && guest[i] != self) svcSetThreadActivity(guest[i], ThreadActivity_Paused);
  }
  if (pause_host) RexSwitchPauseOtherThreads();
  if (swap_back) RexCodeBlocksRestoreOrdered();
  _exit(0);
}

// Test automation (xam_relaunch_test): `call` on a thread of its own after some seconds. 0, or the kernel's result.
extern "C" unsigned int RexSwitchCallAfter(int seconds, void (*call)()) {
  static Thread thread;
  static struct {
    int seconds;
    void (*call)();
  } job;
  job = {seconds, call};
  const Result rc = threadCreate(
      &thread,
      [](void*) {
        svcSleepThread(s64(job.seconds) * 1000000000LL);
        job.call();
      },
      nullptr, nullptr, 0x40000, 0x2C, -2);
  return R_FAILED(rc) ? rc : threadStart(&thread);
}

#endif  // __SWITCH__

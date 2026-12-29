/**
 * @file        ui/windowed_app_main_switch.cpp
 * @brief       Entry point for windowed applications on Nintendo Switch
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include <cstdio>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/windowed_app.h>
#include <rex/ui/windowed_app_context_switch.h>

// Only the syscall header: switch.h drags typedefs that collide with rex.
extern "C" {
#include <switch/types.h>
#include <switch/kernel/svc.h>  // port 2014
#include <switch/runtime/env.h>

// banjo-nx (2026-10-27): the system core (core/threading_switch.cpp).
extern "C" int RexSwitchInitSystemCore(void);
extern "C" unsigned RexSwitchProcessCoreMask(void);
extern "C" int RexSwitchSystemCoreMode(void);
extern "C" unsigned RexSwitchAppCoreMask(void);
extern "C" int RexSwitchEnsureForwarderNpdm(void);
// libnx's thread slots (declared here for the reason above), for CheckThreadSlots.
s32 threadTlsAlloc(void (*destructor)(void*));
void threadTlsSet(s32 slot, void* value);
void threadTlsFree(s32 slot);
// libnx runtime internals used for the exit below.
extern u32 __nx_applet_exit_mode;

// Port 682 (prototype-nx, 2026-11-28, the console's first black screen: no log file at all): the start's stages as lines
// of boot.txt next to the NRO, each written and closed at once, so the last stage reached is on the card even when the
// process hangs before the log (or its writer) is up. The first mark rewrites the file. A few lines per start.
// Only with the key renut_boot_marks (off: the card is not written): the stages before the configuration is read are
// kept in memory (4 KB at most) and written when the key turns out on (RexBootMarksDecide).
static char g_boot_mark_path[512];
static char g_boot_pending[4096];
static size_t g_boot_pending_len = 0;
static int g_boot_marks_state = 0;  // 0 not decided (stages kept), 1 on, 2 off
static bool g_boot_mark_first = true;
static std::mutex g_boot_mark_mutex;  // the marks come from the main thread and from NtCreateFile's callers
static void BootMarkWriteLocked(const char* stage) {
  if (!g_boot_mark_path[0])
    return;
  if (FILE* f = std::fopen(g_boot_mark_path, g_boot_mark_first ? "w" : "a")) {
    std::fprintf(f, "%s\n", stage);
    std::fclose(f);
  }
  g_boot_mark_first = false;
}
extern "C" void RexBootMark(const char* stage) {
  if (!stage)
    return;
  std::lock_guard<std::mutex> lock(g_boot_mark_mutex);
  if (g_boot_marks_state == 2)
    return;
  if (g_boot_marks_state == 1) {
    BootMarkWriteLocked(stage);
    return;
  }
  const size_t n = std::strlen(stage);
  if (g_boot_pending_len + n + 1 < sizeof(g_boot_pending)) {
    std::memcpy(g_boot_pending + g_boot_pending_len, stage, n);
    g_boot_pending_len += n;
    g_boot_pending[g_boot_pending_len++] = '\n';
  }
}
extern "C++" {  // (the block this sits in is extern "C")
REXCVAR_DEFINE_BOOL(renut_boot_marks, false, "Threading",
                    "Port 682 (prototype-nx; Switch): the start's stages (and the first 40 file opens with their "
                    "status) as lines of boot.txt beside the NRO, written at once, so the last stage reached is on "
                    "the card when the process hangs before the log is up. Off: the card is not written")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// After the configuration is read: the stages kept so far are written (key on) or dropped (off).
// (Independent audit: called by ReXApp::SetupEnvironment after the toml is loaded; main reads the command line and the
// environment only, so a key set in the toml never reached it from there.)
static void RexBootMarksDecide() {
  const bool on = REXCVAR_GET(renut_boot_marks);
  std::lock_guard<std::mutex> lock(g_boot_mark_mutex);
  g_boot_marks_state = on ? 1 : 2;
  if (on) {
    for (size_t at = 0; at < g_boot_pending_len;) {
      const char* nl = static_cast<const char*>(std::memchr(g_boot_pending + at, '\n', g_boot_pending_len - at));
      const size_t end = nl ? size_t(nl - g_boot_pending) : g_boot_pending_len;
      g_boot_pending[end] = '\0';
      BootMarkWriteLocked(g_boot_pending + at);
      at = end + 1;
    }
  }
  g_boot_pending_len = 0;
}
}  // extern "C++"
extern "C" void RexBootMarksDecideNow(void) { RexBootMarksDecide(); }  // for ReXApp::SetupEnvironment (namespace rex)
static void RexBootMarkInit(int argc, char* argv[]) {
  if (argc < 1 || !argv || !argv[0])
    return;
  std::string path = argv[0];
  const size_t slash = path.find_last_of('/');
  if (slash == std::string::npos)
    return;
  path = path.substr(0, slash + 1) + "boot.txt";
  std::snprintf(g_boot_mark_path, sizeof(g_boot_mark_path), "%s", path.c_str());
}
NX_NORETURN void __libnx_exit(int rc);
}

namespace {

// Returning from main is not a clean exit for this runtime on Switch. libnx
// never runs .fini_array, so static destructors do not run, and any thread
// owned by a global object (the TimerQueue dispatcher, and in a title the
// guest, GPU and audio threads) outlives the NRO. hbloader then loads hbmenu
// into the same process while those threads still own stacks aliased out of
// the heap, and hbmenu data-aborts on the first heap page it touches (seen on
// console with uiprobe; the Atmosphere report showed the TimerQueue thread
// still waiting in TimerThreadMain). The process has to end instead, which
// takes every thread down with it.
//
// Ending it directly is not right either: svcExitProcess, with or without
// __appExit first, is reported by the system as "closed because an error
// occurred", with no crash report (seen on console). An application must ask
// the system to close it. libnx does that when __nx_applet_exit_mode is 1: its
// applet cleanup installs _appletExitProcess as the exit function, which sends
// ISelfController::Exit and sleeps until the system terminates the process
// (read from libnx's _appletCleanup in the linked binary). __libnx_exit runs
// that path after closing the services, without returning to hbloader.
[[noreturn]] void ExitProcess(int result) {
  REXLOG_INFO("Switch: exiting process ({})", result);
  rex::FlushLogging();
  std::fflush(nullptr);
  __nx_applet_exit_mode = 1;
  __libnx_exit(result);
}

}  // namespace

// Port 1048 (Transformers3DOTM-NX, 2026-12-26): the thread slots every pthread key lives in (thread_local with a destructor, the C++
// exceptions' state, the guest's own) are at 0x180 of the thread's TLS region in the libnx this port is built with. An older one (4.9)
// has them at 0x108, which the system writes since Horizon 21: garbage in them, crashes at a thread's end and inside exceptions, which cost
// that port four versions. A build with such a libnx says so in the log; nothing else depends on it.
static void CheckThreadSlots() {
  const s32 slot = threadTlsAlloc(nullptr);
  if (slot < 0)
    return;
  u8* region;
  __asm__("mrs %0, tpidrro_el0" : "=r"(region));
  int mark;
  threadTlsSet(slot, &mark);
  const bool as_expected = *reinterpret_cast<void* volatile*>(region + 0x180 + 8 * slot) == &mark;
  threadTlsSet(slot, nullptr);
  threadTlsFree(slot);
  if (!as_expected)
    REXLOG_ERROR("Switch: this build's libnx keeps its thread slots somewhere else than at 0x180 of the TLS region: on Horizon 21 and "
                 "later an old libnx's slots are overwritten by the system (crashes at thread exits). Build with devkitPro's current libnx");
}

int main(int argc, char* argv[]) {
  RexBootMarkInit(argc, argv);
  RexBootMark("main");
  auto remaining = rex::cvar::Init(argc, argv);
  rex::cvar::ApplyEnvironment();
  // (port 682: RexBootMarksDecide runs in ReXApp::SetupEnvironment, after the toml is read)
  RexBootMark("cvars");
  rex::InitLoggingEarly();
  RexBootMark("logging early");
  CheckThreadSlots();
  // banjo-nx (2026-10-27): the system core (NetherSX2_nx's 4-core mode; core/threading_switch.h), once the cvars are
  // read and before any thread of ours starts; the main thread leaves it.
  {
    const int system_core = RexSwitchInitSystemCore();
    RexSwitchEnsureForwarderNpdm();  // banjo-nx (2026-10-27): the forwarder's four-core NPDM (render thread logs it)
    REXLOG_INFO("Switch: process cores 0x{:X}; system core {} (banjo_system_core {}; game threads on 0x{:X})",
                RexSwitchProcessCoreMask(), system_core, RexSwitchSystemCoreMode(), RexSwitchAppCoreMask());
    // Port 2014 (scconv-nx, 2026-12-22): the program this one runs in place of, and the loader: whether core 3 is there depends on how the
    // game was started alone.
    u64 program = 0;
    if (R_FAILED(svcGetInfo(&program, 18 /* InfoType_ProgramId */, 0xFFFF8001u /* this process */, 0)))
      program = 0;
    const char* loader = envGetLoaderInfo();
    REXLOG_INFO("Switch: started in place of program {:016X}, loader \"{}\"", uint64_t(program),
                loader ? std::string(loader, strnlen(loader, size_t(envGetLoaderInfoSize()))) : std::string("none named"));
  }

  int result;
  {
    RexBootMark("system core");
    rex::ui::SwitchWindowedAppContext app_context;
    if (!app_context.Initialize()) {
      RexBootMark("app context failed");
      ExitProcess(EXIT_FAILURE);
    }
    RexBootMark("app context");

    std::unique_ptr<rex::ui::WindowedApp> app = rex::ui::GetWindowedAppCreator()(app_context);
    RexBootMark("app created");

    // Match remaining positional args to the app's expected options.
    const auto& option_names = app->GetPositionalOptions();
    std::map<std::string, std::string> parsed;
    size_t count = std::min(remaining.size(), option_names.size());
    for (size_t i = 0; i < count; ++i) {
      parsed[option_names[i]] = remaining[i];
    }
    app->SetParsedArguments(std::move(parsed));

    RexBootMark("OnInitialize");
    const bool initialized = app->OnInitialize();
    RexBootMark(initialized ? "initialized: message loop" : "initialization failed");
    if (!initialized) {
      REXLOG_ERROR("Switch: app initialization failed");
    }
    result = initialized ? app_context.RunMainMessageLoop() : EXIT_FAILURE;

    app->InvokeOnDestroy();
  }
  ExitProcess(result);
}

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

#include <cctype>
#include <vector>
#include <rex/cvar.h>
#include <rex/system/xcontent.h>  // port 735: XLanguage
#include <rex/filesystem.h>  // pgr3-nx: GetExecutableFolder (xam_relaunch_titles)
#include <rex/kernel/xboxkrnl/threading.h>  // port 143: XamSwapDisc's event
#include <rex/kernel/xam/module.h>
#include <rex/kernel/xam/private.h>
#include <rex/logging.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/string.h>
#include <rex/system/kernel_state.h>
#include <rex/system/flags.h>  // blur-nx (2026-11-18): EffectiveLanguage
#include <rex/system/user_module.h>
#include <rex/system/xenumerator.h>
#include <rex/system/xthread.h>
#include <rex/system/xtypes.h>

#if REX_PLATFORM_WIN32
#include <windows.h>
#endif

#include <fmt/format.h>
#if REX_PLATFORM_WIN32
#include <fmt/xchar.h>
#endif

#if defined(__SWITCH__)
#include <pthread.h>
#include <unistd.h>
#include <cstdio>
#include "../../core/threading_switch.h"
extern "C" unsigned int svcSetThreadActivity(unsigned int handle, unsigned int paused);
// libnx: the next homebrew to load once this one exits (the homebrew loader), and this NRO's own argv.
extern "C" unsigned int envSetNextLoad(const char* path, const char* argv);
// Port 935 (mua2-nx): the code blocks' swap undone before the loader takes the NRO back (switch_code_blocks.cpp), and every
// host thread paused (switch_perf.cpp).
extern "C" unsigned int RexCodeBlocksRestore(void);
extern "C" unsigned int RexSwitchPauseOtherThreads(void);
extern "C" char** __system_argv;
// Port 1018 (sims3-nx): a relaunch, or an end, through the system (switch_restart.cpp).
extern "C" int RexSwitchCanAskSystem(void);
extern "C" unsigned long long RexSwitchRememberForwarder(const char* nro);
extern "C" unsigned long long RexSwitchRestartTarget(const char* nro, int* own);
extern "C" unsigned int RexSwitchLeaveThroughSystem(unsigned long long target);
extern "C" unsigned int RexSwitchCallAfter(int seconds, void (*call)());
// Port 1275 (MPayne3-nx): the way back to the homebrew loader with nothing left that a paused thread could hold up (switch_restart.cpp).
extern "C" [[noreturn]] void RexSwitchLeaveToLoader(const unsigned int* guest, unsigned int count, int pause_host, int swap_back);
#endif

// renut-ultimate (2026-11-20, port 205): sims3-nx (github.com/Zumoly/sims3-nx, GPL-3.0, v0.1.1). A title that relaunches itself (XamLoaderLaunchTitle of its own
// executable, with launch data: The Sims 3 goes back to its main menu that way) ended on the Switch, where nothing
// starts a terminated title again. Now the launch data waits in relaunch.bin beside the NRO, the homebrew loader is
// asked to load the same NRO again, and the next start's XamLoaderGetLaunchData answers from the file.
REXCVAR_DEFINE_BOOL(xam_relaunch_self, true, "Kernel",
                    "Switch: a title's XamLoaderLaunchTitle of its own executable loads the NRO again with the launch "
                    "data (relaunch.bin beside the NRO; the homebrew loader's next load) instead of ending");

// Port 935 (mua2-nx d16a208d, 2026-12-14; Atmosphere's reports 01797208966, hbl + 0x4044, 2347-0024, and 01797272591, an Instruction
// Abort at the reloaded NRO's first byte): before the homebrew loader takes the NRO back, every host thread is paused too (the
// renderer, audio, the log writer, workers ran on while the loader swapped the NRO), and the code blocks' swap
// (switch_code_blocks.cpp) is undone (the loader unmaps the NRO from its own copy). false: neither, as before.
REXCVAR_DEFINE_BOOL(xam_relaunch_pause_host_threads, true, "Kernel",
                    "Switch: a title relaunch (xam_relaunch_self) pauses every host thread, not only the guest's, before the "
                    "homebrew loader takes the NRO back. false: the guest threads only, as before");
REXCVAR_DEFINE_BOOL(xam_relaunch_restore_code_blocks, true, "Kernel",
                    "Switch: a title relaunch undoes the code blocks' swap (banjo_code_blocks) before the homebrew loader "
                    "takes the NRO back, which it unmaps from its own copy. false: not, as before");

// Port 1275 (MPayne3-nx, maafeu, 2026-12-26; its restart with port 935's two steps ended in "The software was closed because an error
// occurred", cause not found): what the code does show is an exit that needs locks after the threads are paused.
REXCVAR_DEFINE_BOOL(xam_relaunch_ordered_exit, true, "Kernel",
                    "Switch: a title relaunch (xam_relaunch_self) logs first, takes the allocator's and the address space's locks, "
                    "unmounts the card and only then pauses the other threads, so no lock a paused one holds can stop the exit; "
                    "the code blocks' swap is undone whole or not at all. false: the threads paused first, as before");

// Port 1018 (sims3-nx, Zumoly, 2026-12-26): the relaunch asks the system for the program again instead of the homebrew
// loader (why: switch_restart.cpp), and XamLoaderLaunchTitle without a name (out to the dashboard) ends the program, where
// TerminateTitle leaves its window and host threads behind. Off: neither the peer nor this base has seen it on a console.
REXCVAR_DEFINE_BOOL(xam_relaunch_by_system, false, "Kernel",
                    "Switch: a title relaunch (xam_relaunch_self) ends the process and has the system start the program "
                    "again (its forwarder, or the launcher), for forwarders whose loader cannot take the NRO back (0xD401); "
                    "an exit to the dashboard ends the program. With nobody to ask for, or a refused start, the homebrew "
                    "loader's way as before. Off: not yet confirmed on a console (try it with xam_relaunch_test)");
REXCVAR_DEFINE_INT32(xam_relaunch_test, 0, "Kernel",
                     "Test (Switch, with xam_relaunch_by_system): this many seconds after the title first asks for its "
                     "launch data the program is started again through the system. 0: off")
    .range(0, 3600);

// pgr3-nx (2026-12-01): another executable on the title's own disc that this program carries (generated beside the
// main one; Project Gotham Racing 3's arcade cabinet starts GAME:\gw.xex, Geometry Wars: Retro Evolved, which goes
// back to GAME:\default.xex with launch data). A XamLoaderLaunchTitle of a name in this list, or of the main executable
// from one of them, leaves the launch data in relaunch.bin and the executable's name in relaunch_title.txt beside the
// program and starts the program again (the Switch: the homebrew loader's next load, as port 205; the PC: a new process
// with the same command line); the app reads relaunch_title.txt at its start and runs that executable. A title that
// lists nothing ends as before.
REXCVAR_DEFINE_STRING(xam_relaunch_titles, "", "Kernel",
                      "pgr3-nx: other executables of the title's disc this program carries, as file names separated by "
                      "';' (\"gw.xex\"): XamLoaderLaunchTitle of one starts the program again with it (relaunch.bin, "
                      "relaunch_title.txt beside the program). Empty: such a launch ends the title, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
std::string RelaunchFolder() {
#if defined(__SWITCH__)
  if (__system_argv && __system_argv[0]) {
    std::string path = __system_argv[0];
    const size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) return path.substr(0, slash + 1);
  }
  return "";
#else
  // pgr3-nx: beside the program on the PC too (the app reads relaunch_title.txt there; the working folder may differ).
  return (rex::filesystem::GetExecutableFolder() / "").string();
#endif
}
std::string RelaunchFile() { return RelaunchFolder() + "relaunch.bin"; }
std::string RelaunchTitleFile() { return RelaunchFolder() + "relaunch_title.txt"; }

#if defined(__SWITCH__)
const char* OwnNro() { return __system_argv && __system_argv[0] ? __system_argv[0] : ""; }  // empty without a loader

// Port 1018: what the next start needs is on the card by now. Does not return when the system took the request; returns, with
// nothing changed, when the key is off, in an applet, with nobody to ask for, or when the system refused.
void RestartThroughSystem() {
  if (!REXCVAR_GET(xam_relaunch_by_system) || !RexSwitchCanAskSystem()) return;
  int own = 0;
  const unsigned long long target = RexSwitchRestartTarget(OwnNro(), &own);
  if (!target) {
    REXKRNL_INFO("[loader] no program to ask the system for: the homebrew loader's way");
    return;
  }
  REXKRNL_INFO("[loader] asking the system for {} {:016X}", own ? "this program again," : "the forwarder", target);
  rex::FlushLogging();
  const unsigned int rc = RexSwitchLeaveThroughSystem(target);
  REXKRNL_WARN("[loader] the system refused to start {:016X} (0x{:X}): the homebrew loader's way", target, rc);
}
#endif

// pgr3-nx: the launch path's file name (lower case) when it names an executable of xam_relaunch_titles, or the main
// executable while another one runs; empty otherwise.
std::string RelaunchTitleName(const std::string& launch_path) {
  std::string name = rex::string::utf8_find_name_from_guest_path(launch_path);
  for (auto& c : name) c = char(std::tolower(unsigned(c)));
  const std::string list = REXCVAR_GET(xam_relaunch_titles);
  if (list.empty() || name.empty()) return "";
  std::string entries = ";" + list + ";";
  for (auto& c : entries) c = char(std::tolower(unsigned(c)));
  if (entries.find(";" + name + ";") != std::string::npos) return name;
  const auto* exe = REX_KERNEL_STATE()->GetExecutableModule().get();
  std::string running = exe ? rex::string::utf8_find_name_from_guest_path(exe->path()) : "";
  for (auto& c : running) c = char(std::tolower(unsigned(c)));
  if (name == "default.xex" && running != "default.xex") return name;
  return "";
}
}  // namespace

REXCVAR_DECLARE(uint32_t, user_language);  // xam_user.cpp
// renut-ultimate (2026-11-16, port 143; tw2de_nx's, off by default).
REXCVAR_DEFINE_BOOL(xam_swap_disc_signal, false, "Kernel",
                    "tw2de_nx (exact): XamSwapDisc (with no title handler, SetSwapDiscHandler) sets the completion "
                    "event the game passes and waits on: every disc's files are in the one game folder, so the swap is "
                    "done at once. FINAL FANTASY XIII waited for ever at the end of chapter 4 (insert disc 2). false: "
                    "success returned and the event left unset, as before");

namespace rex {
namespace kernel {
namespace xam {
using namespace rex::system;

u32 XamFeatureEnabled_entry(u32 unk) {
  return 0;
}

// Empty stub schema binary.
uint8_t schema_bin[] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x2C, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00,
    0x00, 0x2C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18,
};

u32 XamGetOnlineSchema_entry() {
  static uint32_t schema_guest = 0;

  if (!schema_guest) {
    schema_guest = REX_KERNEL_MEMORY()->SystemHeapAlloc(8 + sizeof(schema_bin));
    auto schema = REX_KERNEL_MEMORY()->TranslateVirtual(schema_guest);
    std::memcpy(schema + 8, schema_bin, sizeof(schema_bin));
    memory::store_and_swap<uint32_t>(schema + 0, schema_guest + 8);
    memory::store_and_swap<uint32_t>(schema + 4, sizeof(schema_bin));
  }

  // return pointer to the schema ptr/schema size struct
  return schema_guest;
}

#if REX_PLATFORM_WIN32
static SYSTEMTIME xeGetLocalSystemTime(uint64_t filetime) {
  FILETIME t;
  t.dwHighDateTime = filetime >> 32;
  t.dwLowDateTime = (uint32_t)filetime;

  SYSTEMTIME st;
  SYSTEMTIME local_st;
  FileTimeToSystemTime(&t, &st);
  SystemTimeToTzSpecificLocalTime(NULL, &st, &local_st);
  return local_st;
}
#endif

void XamFormatDateString_entry(u32 unk, u64 filetime, mapped_void output_buffer, u32 output_count) {
  std::memset(output_buffer, 0, output_count * sizeof(char16_t));

// TODO: implement this for other platforms
#if REX_PLATFORM_WIN32
  auto st = xeGetLocalSystemTime(filetime);
  // TODO: format this depending on users locale?
  auto str = fmt::format(u"{:02d}/{:02d}/{}", st.wMonth, st.wDay, st.wYear);
  rex::string::copy_and_swap_truncating(output_buffer.as<char16_t*>(), str, output_count);
#else
  assert_always();
#endif
}

void XamFormatTimeString_entry(u32 unk, u64 filetime, mapped_void output_buffer, u32 output_count) {
  std::memset(output_buffer, 0, output_count * sizeof(char16_t));

// TODO: implement this for other platforms
#if REX_PLATFORM_WIN32
  auto st = xeGetLocalSystemTime(filetime);
  // TODO: format this depending on users locale?
  auto str = fmt::format(u"{:02d}:{:02d}", st.wHour, st.wMinute);
  rex::string::copy_and_swap_truncating(output_buffer.as<char16_t*>(), str, output_count);
#else
  assert_always();
#endif
}

// Port 1477 (host code round, 2026-12-27): "file://media:/{container}.xzp#{resource}" (module 0) or "section://{module:X},{container}#
// {resource}", put together here. They were the only UTF-16 texts the Switch build gave to fmt, which brought its whole formatter for
// char16_t with them (80 KB: every type, floating point too).
[[gnu::noinline]] static constexpr void Add(std::u16string& to, std::u16string_view text) { to.append(text); }
static constexpr std::u16string ResourceLocator(uint64_t module, std::u16string_view container, std::u16string_view resource) {
  std::u16string path;
  if (!module) {
    for (std::u16string_view part : {std::u16string_view(u"file://media:/"), container, std::u16string_view(u".xzp#")}) Add(path, part);
  } else {
    Add(path, u"section://");
    const uint32_t handle = uint32_t(module);
    int shift = 28;
    while (shift > 0 && (handle >> shift) == 0) shift -= 4;
    char16_t digits[8] = {};
    size_t count = 0;
    for (; shift >= 0; shift -= 4) digits[count++] = u"0123456789ABCDEF"[(handle >> shift) & 15];
    Add(path, {digits, count});
    for (std::u16string_view part : {std::u16string_view(u","), container, std::u16string_view(u"#")}) Add(path, part);
  }
  Add(path, resource);
  return path;
}
static_assert(ResourceLocator(0, u"xam", u"a.xur") == u"file://media:/xam.xzp#a.xur" &&
              ResourceLocator(0x820000F0u, u"c", u"r") == u"section://820000F0,c#r" &&
              ResourceLocator(0x1A0u, u"", u"") == u"section://1A0,#" && ResourceLocator(1ull << 32, u"c", u"r") == u"section://0,c#r");

u32 keXamBuildResourceLocator(uint64_t module, std::u16string_view container,
                              std::u16string_view resource, mapped_void buffer_ptr,
                              uint32_t buffer_count) {
  const std::u16string path = ResourceLocator(module, container, resource);
  if (!module) {
    REXKRNL_DEBUG("XamBuildResourceLocator({0}) returning locator to local file {0}.xzp",
                  rex::string::to_utf8(container));
  }
  rex::string::copy_and_swap_truncating(buffer_ptr.as<char16_t*>(), path, buffer_count);
  return 0;
}

u32 XamBuildResourceLocator_entry(u64 module, mapped_wstring container, mapped_wstring resource,
                                  mapped_void buffer_ptr, u32 buffer_count) {
  return keXamBuildResourceLocator(module, container.value(), resource.value(), buffer_ptr,
                                   buffer_count);
}

u32 XamBuildGamercardResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                           u32 buffer_count) {
  // On an actual xbox these funcs would return a locator to xam.xex resources,
  // but for Xenia we can return a locator to the resources as local files. (big
  // thanks to MS for letting XamBuildResourceLocator return local file
  // locators!)

  // If you're running an app that'll need them, make sure to extract xam.xex
  // resources with xextool ("xextool -d . xam.xex") and add a .xzp extension.

  return keXamBuildResourceLocator(0, u"gamercrd", filename.value(), buffer_ptr, buffer_count);
}

u32 XamBuildSharedSystemResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                              u32 buffer_count) {
  // see notes inside XamBuildGamercardResourceLocator above
  return keXamBuildResourceLocator(0, u"shrdres", filename.value(), buffer_ptr, buffer_count);
}

u32 XamBuildLegacySystemResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                              u32 buffer_count) {
  return XamBuildSharedSystemResourceLocator_entry(filename, buffer_ptr, buffer_count);
}

u32 XamBuildXamResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                     u32 buffer_count) {
  return keXamBuildResourceLocator(0, u"xam", filename.value(), buffer_ptr, buffer_count);
}

u32 XamGetSystemVersion_entry() {
  // eh, just picking one. If we go too low we may break new games, but
  // this value seems to be used for conditionally loading symbols and if
  // we pretend to be old we have less to worry with implementing.
  // 0x200A3200
  // 0x20096B00
  return 0;
}

void XCustomRegisterDynamicActions_entry() {
  // ???
}

u32 XGetAVPack_entry() {
  // DWORD
  // Not sure what the values are for this, but 6 is VGA.
  // Other likely values are 3/4/8 for HDMI or something.
  // Games seem to use this as a PAL check - if the result is not 3/4/6/8
  // they explode with errors if not in PAL mode.
  REXKRNL_IMPORT_RESULT("XGetAVPack", "6");
  return 6;
}

// Port 735 (ds2-nx 0.0.6, 8b23268, its issue 2): a game that picks its text language from the region too (Dark Souls
// II: Japan 0x0101 always Japanese, Asia 0x01xx Korean and Chinese, Europe 0x02xx German, Italian, Polish, Russian)
// stayed English in those languages with the region 0xFFFF. With xam_region_from_language the region follows
// user_language: Japanese Japan, Korean and Chinese Asia, German, Italian, Polish and Russian Europe; English,
// French, Spanish and Portuguese keep 0xFFFF, as before. Off by default: a console's region is its hardware's, and a
// game may change more than its text by region (a PAL game's 50 Hz modes); a port whose game needs it turns it on.
REXCVAR_DEFINE_BOOL(xam_region_from_language, false, "Kernel",
                    "XGetGameRegion follows user_language (Japanese: Japan; Korean, Chinese: Asia; German, Italian, "
                    "Polish, Russian: Europe; the rest 0xFFFF), for a game that picks its language by region "
                    "(ds2-nx). false: 0xFFFF always, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

uint32_t xeXGetGameRegion() {
  static const bool by_language = REXCVAR_GET(xam_region_from_language);  // port 735
  if (!by_language) {
    return 0xFFFFu;
  }
  switch (static_cast<rex::system::XLanguage>(REXCVAR_GET(user_language))) {
    case rex::system::XLanguage::kJapanese:
      return 0x0101u;  // Japan
    case rex::system::XLanguage::kKorean:
    case rex::system::XLanguage::kTChinese:
    case rex::system::XLanguage::kSChinese:
      return 0x01FFu;  // Asia
    case rex::system::XLanguage::kGerman:
    case rex::system::XLanguage::kItalian:
    case rex::system::XLanguage::kPolish:
    case rex::system::XLanguage::kRussian:
      return 0x02FEu;  // Europe
    default:
      return 0xFFFFu;
  }
}

u32 XGetGameRegion_entry() {
  return xeXGetGameRegion();
}

u32 XGetLanguage_entry() {
  // katamari-nx (2026-11-02): the player's language (user_language, as the console's system setting), which this call
  // used to ignore: it always answered English, and this is the only language query Beautiful Katamari makes.
  return rex::system::EffectiveLanguage();  // blur-nx (2026-11-18): the language key, "System" by default
}

u32 XamGetCurrentTitleId_entry() {
  // NOTE(tomc): Switched this up to get title ID from executable module instead of runtime
  // (emulator)
  auto module = REX_KERNEL_STATE()->GetExecutableModule();
  if (module) {
    return module->title_id();
  }
  return 0;
}

u32 XamGetExecutionId_entry(mapped_u32 info_ptr) {
  auto module = REX_KERNEL_STATE()->GetExecutableModule();
  assert_not_null(module);

  uint32_t guest_hdr_ptr;
  X_STATUS result = module->GetOptHeader(XEX_HEADER_EXECUTION_INFO, &guest_hdr_ptr);

  if (XFAILED(result)) {
    return result;
  }

  *info_ptr = guest_hdr_ptr;
  return X_STATUS_SUCCESS;
}

u32 XamLoaderSetLaunchData_entry(mapped_void data, u32 size) {
  auto xam = REX_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  auto& loader_data = xam->loader_data();
  loader_data.launch_data_present = size ? true : false;
  loader_data.launch_data.resize(size);
  std::memcpy(loader_data.launch_data.data(), data, size);
  return 0;
}

// Port 205: the launch data left by the previous run's XamLoaderLaunchTitle (relaunch.bin), taken once.
static void TakeRelaunchData(XamModule* xam) {
  static bool taken = false;
  if (taken) return;
  taken = true;
#if defined(__SWITCH__)
  if (REXCVAR_GET(xam_relaunch_by_system)) {  // port 1018
    if (const unsigned long long id = RexSwitchRememberForwarder(OwnNro())) {
      REXKRNL_INFO("[loader] started from its own forwarder, {:016X}", id);
    }
    if (const int32_t after = REXCVAR_GET(xam_relaunch_test); after > 0) {
      const unsigned int rc = RexSwitchCallAfter(after, []() {
        REXKRNL_INFO("[loader] xam_relaunch_test: starting again now");
        RestartThroughSystem();
        REXKRNL_WARN("[loader] xam_relaunch_test: not started again");
      });
      REXKRNL_INFO("[loader] xam_relaunch_test: a new start in {} s (0x{:X})", after, rc);
    }
  }
#endif
  const std::string file = RelaunchFile();
  FILE* f = std::fopen(file.c_str(), "rb");
  if (!f) return;
  std::vector<uint8_t> bytes;
  uint8_t chunk[4096];
  for (size_t n; (n = std::fread(chunk, 1, sizeof(chunk), f)) > 0;) bytes.insert(bytes.end(), chunk, chunk + n);
  std::fclose(f);
  std::remove(file.c_str());
  auto& loader_data = xam->loader_data();
  loader_data.launch_data_present = !bytes.empty();
  loader_data.launch_data = std::move(bytes);
  REXKRNL_INFO("[loader] relaunched with {} bytes of launch data", loader_data.launch_data.size());
}

u32 XamLoaderGetLaunchDataSize_entry(mapped_u32 size_ptr) {
  if (!size_ptr) {
    return X_ERROR_INVALID_PARAMETER;
  }

  auto xam = REX_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  TakeRelaunchData(xam.get());  // port 205
  auto& loader_data = xam->loader_data();
  if (!loader_data.launch_data_present) {
    *size_ptr = 0;
    return X_ERROR_NOT_FOUND;
  }

  *size_ptr = uint32_t(xam->loader_data().launch_data.size());
  return X_ERROR_SUCCESS;
}

u32 XamLoaderGetLaunchData_entry(mapped_void buffer_ptr, u32 buffer_size) {
  auto xam = REX_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  TakeRelaunchData(xam.get());  // port 205
  auto& loader_data = xam->loader_data();
  if (!loader_data.launch_data_present) {
    return X_ERROR_NOT_FOUND;
  }

  uint32_t copy_size = std::min(uint32_t(loader_data.launch_data.size()), uint32_t(buffer_size));
  std::memcpy(buffer_ptr, loader_data.launch_data.data(), copy_size);
  return X_ERROR_SUCCESS;
}

void XamLoaderLaunchTitle_entry(mapped_string raw_name_ptr, u32 flags) {
  auto xam = REX_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");

  auto& loader_data = xam->loader_data();
  loader_data.launch_flags = flags;

  // Translate the launch path to a full path.
  if (raw_name_ptr) {
    // pgr3-nx (2026-12-01): a std::string, not the string_view value gives: the join below returns a temporary
    // std::string, and a string_view assigned from it pointed into freed memory when launch_path was copied from it
    // (a title launched by bare name; clang: -Wdangling-assignment-gsl).
    std::string path(raw_name_ptr.value());
    if (path.empty()) {
      loader_data.launch_path = "game:\\default.xex";
    } else {
      if (rex::string::utf8_find_name_from_guest_path(path) == path) {
        path = rex::string::utf8_join_guest_paths(
            rex::string::utf8_find_base_guest_path(
                REX_KERNEL_STATE()->GetExecutableModule()->path()),
            path);
      }
      loader_data.launch_path = path;
    }
  } else {
    assert_always("Game requested exit to dashboard via XamLoaderLaunchTitle");
  }
  REXKRNL_INFO("[loader] XamLoaderLaunchTitle '{}' flags {:08X}, {} bytes of launch data", loader_data.launch_path,
               uint32_t(flags), loader_data.launch_data_present ? loader_data.launch_data.size() : 0);

  // pgr3-nx (xam_relaunch_titles): another executable this program carries, or the main one again from it.
  const std::string relaunch_title = raw_name_ptr ? RelaunchTitleName(loader_data.launch_path) : "";
  if (!relaunch_title.empty()) {
    if (FILE* f = std::fopen(RelaunchTitleFile().c_str(), "wb")) {
      std::fwrite(relaunch_title.data(), 1, relaunch_title.size(), f);
      std::fclose(f);
    }
    REXKRNL_INFO("[loader] '{}' is carried by this program: starting it again with it (relaunch_title.txt)",
                 relaunch_title);
  }
#if defined(_WIN32)
  if (!relaunch_title.empty()) {
    if (FILE* f = std::fopen(RelaunchFile().c_str(), "wb")) {
      if (loader_data.launch_data_present && !loader_data.launch_data.empty()) {
        std::fwrite(loader_data.launch_data.data(), 1, loader_data.launch_data.size(), f);
      }
      std::fclose(f);
    }
    // The same program and command line, then this process ends at once (guest threads still run).
    wchar_t exe_path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = GetCommandLineW();
    if (CreateProcessW(exe_path, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
    }
    rex::FlushLogging();
    TerminateProcess(GetCurrentProcess(), 0);
  }
#endif

#if defined(__SWITCH__)
  // Port 205: the title's own executable again (not another XEX, not the dashboard): leave the launch data beside the
  // NRO, ask the homebrew loader to load the NRO again, and exit now (guest threads still run, so no static
  // destructors). Every other guest thread is paused first: the loader unmaps this NRO, and a thread still running its
  // code crashed (sims3-nx's Instruction Abort). pgr3-nx: also for an executable of xam_relaunch_titles.
  const auto* exe = REX_KERNEL_STATE()->GetExecutableModule().get();
  const bool own = raw_name_ptr && exe &&
                   rex::string::utf8_find_name_from_guest_path(loader_data.launch_path) ==
                       rex::string::utf8_find_name_from_guest_path(exe->path());
  if (((own && REXCVAR_GET(xam_relaunch_self)) || !relaunch_title.empty()) && __system_argv && __system_argv[0] &&
      __system_argv[0][0]) {
    if (FILE* f = std::fopen(RelaunchFile().c_str(), "wb")) {
      if (loader_data.launch_data_present && !loader_data.launch_data.empty()) {
        std::fwrite(loader_data.launch_data.data(), 1, loader_data.launch_data.size(), f);
      }
      std::fclose(f);
    }
    RestartThroughSystem();  // port 1018: returns when it is off or cannot be done
    envSetNextLoad(__system_argv[0], __system_argv[0]);
    const RexSwitchHandle self = RexSwitchHandleFor(pthread_self());
    auto threads = REX_KERNEL_OBJECTS()->GetObjectsByType<rex::system::XThread>();
    if (REXCVAR_GET(xam_relaunch_ordered_exit)) {  // port 1275
      std::vector<unsigned int> guest;
      for (auto& thread : threads) {
        if (!thread->thread()) continue;
        const RexSwitchHandle handle =
            RexSwitchHandleFor(reinterpret_cast<pthread_t>(thread->thread()->native_handle()));
        if (handle != REX_SWITCH_INVALID_HANDLE && handle != self) guest.push_back(handle);
      }
      REXKRNL_INFO("[loader] pausing {} threads of the game, loading the NRO again", guest.size());
      rex::FlushLogging();
      RexSwitchLeaveToLoader(guest.data(), unsigned(guest.size()), REXCVAR_GET(xam_relaunch_pause_host_threads),
                             REXCVAR_GET(xam_relaunch_restore_code_blocks));
    }
    uint32_t paused = 0;
    for (auto& thread : threads) {
      if (!thread->thread()) continue;
      const RexSwitchHandle handle =
          RexSwitchHandleFor(reinterpret_cast<pthread_t>(thread->thread()->native_handle()));
      if (handle == REX_SWITCH_INVALID_HANDLE || handle == self) continue;
      if (svcSetThreadActivity(handle, 1) == 0) ++paused;
    }
    REXKRNL_INFO("[loader] paused {} threads, loading the NRO again", paused);
    rex::FlushLogging();
    // Port 935 (mua2-nx): every host thread paused too, then the code blocks' swap undone (each behind its key). Nothing is logged
    // after the pause: the log writer is paused. A swap that cannot be undone (non-zero) leaves things as before this port.
    if (REXCVAR_GET(xam_relaunch_pause_host_threads)) RexSwitchPauseOtherThreads();
    if (REXCVAR_GET(xam_relaunch_restore_code_blocks)) RexCodeBlocksRestore();
    _exit(0);
  }
  if (!raw_name_ptr && REXCVAR_GET(xam_relaunch_by_system) && RexSwitchCanAskSystem()) {  // port 1018
    REXKRNL_INFO("[loader] out to the dashboard: ending the program");
    rex::FlushLogging();
    RexSwitchLeaveThroughSystem(0);
  }
#endif

  // This function does not return.
  REX_KERNEL_STATE()->TerminateTitle();
}

void XamLoaderTerminateTitle_entry() {
  // This function does not return.
  REX_KERNEL_STATE()->TerminateTitle();
}

u32 XamAlloc_entry(u32 unk, u32 size, mapped_u32 out_ptr) {
  assert_true(unk == 0);

  // Allocate from the heap. Not sure why XAM does this specially, perhaps
  // it keeps stuff in a separate heap?
  uint32_t ptr = REX_KERNEL_MEMORY()->SystemHeapAlloc(size);
  *out_ptr = ptr;

  return X_ERROR_SUCCESS;
}

u32 XamFree_entry(mapped_u32 ptr) {
  REX_KERNEL_MEMORY()->SystemHeapFree(ptr.guest_address());

  return X_ERROR_SUCCESS;
}

u32 XamQueryLiveHiveW_entry(mapped_wstring name, mapped_void out_buf, u32 out_size,
                            u32 type /* guess */) {
  return X_STATUS_INVALID_PARAMETER_1;
}

u32 XamLoaderGetDvdTrayState_entry(mapped_u32 out_state) {
  // 0 = tray open, 1 = tray closed with disc
  if (out_state)
    *out_state = 1;
  return X_STATUS_SUCCESS;
}

// XamSwapDisc(disc, the completion event, the dialog's texts). Port 143 (tw2de_nx, xam_swap_disc_signal): the event
// set, as the swap is done; without it a multi-disc game waits on it for ever.
u32 XamSwapDisc_entry(u32 disc_number, ppc_ptr_t<X_KEVENT> completion, u32 texts) {
  (void)texts;
  // Stub for multi-disc games. Single-disc games (like Blue Dragon's reblue test)
  // don't need this, but the game may look it up dynamically via XexGetProcedureAddress.
  static const bool signal = REXCVAR_GET(xam_swap_disc_signal);
  if (signal && completion) {
    REXKRNL_INFO("XamSwapDisc({}): every disc is the game folder, the swap is done (xam_swap_disc_signal)",
                 (uint32_t)disc_number);
    rex::kernel::xboxkrnl::xeKeSetEvent(completion, 1, 0);
    return X_ERROR_SUCCESS;
  }
  REXKRNL_DEBUG("XamSwapDisc({}) - stub, returning success", (uint32_t)disc_number);
  return X_STATUS_SUCCESS;
}

}  // namespace xam
}  // namespace kernel
}  // namespace rex

REX_EXPORT(__imp__XamFeatureEnabled, rex::kernel::xam::XamFeatureEnabled_entry)
REX_EXPORT(__imp__XamGetOnlineSchema, rex::kernel::xam::XamGetOnlineSchema_entry)
REX_EXPORT(__imp__XamFormatDateString, rex::kernel::xam::XamFormatDateString_entry)
REX_EXPORT(__imp__XamFormatTimeString, rex::kernel::xam::XamFormatTimeString_entry)
REX_EXPORT(__imp__XamBuildResourceLocator, rex::kernel::xam::XamBuildResourceLocator_entry)
REX_EXPORT(__imp__XamBuildGamercardResourceLocator,
           rex::kernel::xam::XamBuildGamercardResourceLocator_entry)
REX_EXPORT(__imp__XamBuildSharedSystemResourceLocator,
           rex::kernel::xam::XamBuildSharedSystemResourceLocator_entry)
REX_EXPORT(__imp__XamBuildLegacySystemResourceLocator,
           rex::kernel::xam::XamBuildLegacySystemResourceLocator_entry)
REX_EXPORT(__imp__XamBuildXamResourceLocator, rex::kernel::xam::XamBuildXamResourceLocator_entry)
REX_EXPORT(__imp__XamGetSystemVersion, rex::kernel::xam::XamGetSystemVersion_entry)
REX_EXPORT(__imp__XCustomRegisterDynamicActions,
           rex::kernel::xam::XCustomRegisterDynamicActions_entry)
REX_EXPORT(__imp__XGetAVPack, rex::kernel::xam::XGetAVPack_entry)
REX_EXPORT(__imp__XGetGameRegion, rex::kernel::xam::XGetGameRegion_entry)
REX_EXPORT(__imp__XGetLanguage, rex::kernel::xam::XGetLanguage_entry)
REX_EXPORT(__imp__XamGetCurrentTitleId, rex::kernel::xam::XamGetCurrentTitleId_entry)
REX_EXPORT(__imp__XamGetExecutionId, rex::kernel::xam::XamGetExecutionId_entry)
REX_EXPORT(__imp__XamLoaderSetLaunchData, rex::kernel::xam::XamLoaderSetLaunchData_entry)
REX_EXPORT(__imp__XamLoaderGetLaunchDataSize, rex::kernel::xam::XamLoaderGetLaunchDataSize_entry)
REX_EXPORT(__imp__XamLoaderGetLaunchData, rex::kernel::xam::XamLoaderGetLaunchData_entry)
REX_EXPORT(__imp__XamLoaderLaunchTitle, rex::kernel::xam::XamLoaderLaunchTitle_entry)
REX_EXPORT(__imp__XamLoaderTerminateTitle, rex::kernel::xam::XamLoaderTerminateTitle_entry)
REX_EXPORT(__imp__XamAlloc, rex::kernel::xam::XamAlloc_entry)
REX_EXPORT(__imp__XamFree, rex::kernel::xam::XamFree_entry)
REX_EXPORT(__imp__XamQueryLiveHiveW, rex::kernel::xam::XamQueryLiveHiveW_entry)
REX_EXPORT(__imp__XamLoaderGetDvdTrayState, rex::kernel::xam::XamLoaderGetDvdTrayState_entry)
// ds3-nx (2026-10-24, sdk-patches/0014; port 57): a multi-disc title can take the request over (switch its disc
// mounts, signal the completion event the guest passes in r4) with rex::kernel::xam::SetSwapDiscHandler (module.h);
// the stub above stays the default. The handler gets the guest call as it is.
namespace rex::kernel::xam {
static void (*g_swap_disc_handler)(PPCContext& ctx, uint8_t* base) = nullptr;
void SetSwapDiscHandler(void (*handler)(PPCContext& ctx, uint8_t* base)) { g_swap_disc_handler = handler; }
}  // namespace rex::kernel::xam
extern "C" REX_FUNC(__imp__XamSwapDisc) {
  REX_EXPORT_CENSUS("__imp__XamSwapDisc");
  if (rex::kernel::xam::g_swap_disc_handler) {
    rex::kernel::xam::g_swap_disc_handler(ctx, base);
    return;
  }
  rex::ppc::HostToGuestFunction<rex::kernel::xam::XamSwapDisc_entry>(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__XamSwapDisc("__imp__XamSwapDisc", &__imp__XamSwapDisc);

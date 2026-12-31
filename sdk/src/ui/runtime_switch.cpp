/**
 * @file        rex/os/switch/runtime_switch.cpp
 * @brief       libnx startup constants for the Switch executable
 *
 * This file is compiled directly into the final executable, not into a
 * library.
 *
 * Everything here replaces weak libnx symbols, and crt0 only references them
 * weakly. A weak reference does not pull an object out of a static library, so
 * if this ended up in rexcore.a the linker would silently ignore it and the
 * defaults would be used: no error, no warning, and the process starting in a
 * different state than expected. skate3recomp-nx solves it the same way, adding
 * it to the game target.
 *
 * The values are those of MarathonRecomp-NX, a finished Horizon port.
 */

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>

#include <cxxabi.h>
#include <malloc.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <new>

#include <rex/switch_forwarder_rule.h>  // port 2075

#include <switch.h>

extern "C" void RexSwitchCrashLog(const char* reason, const ThreadExceptionDump* ctx, u64 stack,
                                  u64 pc);

extern "C" {
extern char *fake_heap_start, *fake_heap_end;  // libnx: the malloc heap's bounds (plume's GPU region lowers the end)
extern void* __malloc_av_[];                   // newlib: [2] is malloc's top chunk (plume reads it the same way)
}

namespace {

// sasrt-nx 1.0.1 (2026-11-24): the heap's end as __libnx_initheap set it, before plume's GPU region took its top.
char* g_heap_initial_end = nullptr;

/*
 * sasrt-nx 1.0.1 (2026-11-24, the docked bad_alloc of 1.0.0: out/console_runs/c1124_docked_crash): with logging off the
 * crash log said nothing about the heap, so whether the heap was used up or malloc failed with room left (Blur's sbrk
 * race, fixed by the locked _sbrk_r in app/src/blur_small_alloc.cpp) could not be told. A bad_alloc now adds the
 * heap's figures to the crash reason:
 *   - room: what sbrk can still give (the heap's end minus the break);
 *   - malloc's arena, the bytes in use and the free pieces inside it (mallinfo, under malloc's lock), and its top chunk;
 *   - where the top chunk ends against the break (+0 when they agree; otherwise something moved the break under malloc);
 *   - the GPU region plume has taken from the heap's top, of the heap's whole size.
 * Large room or a top chunk that does not end at the break: not a shortage. Little room and few free pieces: a shortage.
 */
void AppendHeapFigures(char* reason, size_t cap) {
  const struct mallinfo mi = mallinfo();
  char* const brk = static_cast<char*>(sbrk(0));
  char* const end = fake_heap_end;
  char* const top = static_cast<char*>(__malloc_av_[2]);
  const double mb = 1.0 / (1024.0 * 1024.0);
  const double room = (brk && end > brk) ? double(end - brk) * mb : 0.0;
  const long long top_end_vs_break =
      (top && brk) ? (long long)((top + mi.keepcost) - brk) : 0;
  const double region = (g_heap_initial_end && g_heap_initial_end > end) ? double(g_heap_initial_end - end) * mb : 0.0;
  const double whole = (g_heap_initial_end && fake_heap_start) ? double(g_heap_initial_end - fake_heap_start) * mb : 0.0;
  const size_t used = std::strlen(reason);
  if (used + 1 >= cap) return;
  std::snprintf(reason + used, cap - used,
                "\nheap at the failure: room %.1f MB (the heap's end minus the break); malloc's arena %.1f MB, in use "
                "%.1f MB, free pieces %.1f MB, top chunk %.1f MB ending at the break %+lld bytes; GPU region %.1f MB "
                "of the heap's %.1f MB",
                room, double(mi.arena) * mb, double(mi.uordblks) * mb, double(mi.fordblks) * mb,
                double(mi.keepcost) * mb, top_end_vs_break, region, whole);
}

/*
 * An uncaught exception. devkitA64's libstdc++ handler writes nothing
 * (rex_stderr.log came out empty when SetupVfs let a filesystem_error
 * escape), so the type and what() are recorded here; for std::filesystem
 * errors what() includes the path. It ends with error 2345-0104.
 */
[[noreturn]] void RexSwitchTerminate() {
  char reason[768] = "std::terminate without an active exception";
  if (std::exception_ptr current = std::current_exception()) {
    const std::type_info* type = abi::__cxa_current_exception_type();
    int status = -1;
    char* demangled = type ? abi::__cxa_demangle(type->name(), nullptr, nullptr, &status) : nullptr;
    const char* type_name = demangled ? demangled : (type ? type->name() : "?");
    try {
      std::rethrow_exception(current);
    } catch (const std::bad_alloc& e) {
      std::snprintf(reason, sizeof(reason), "std::terminate: %s: %s", type_name, e.what());
      AppendHeapFigures(reason, sizeof(reason));  // sasrt-nx 1.0.1
    } catch (const std::exception& e) {
      std::snprintf(reason, sizeof(reason), "std::terminate: %s: %s", type_name, e.what());
    } catch (...) {
      std::snprintf(reason, sizeof(reason), "std::terminate: %s", type_name);
    }
    std::free(demangled);
  }
  RexSwitchCrashLog(reason, nullptr, reinterpret_cast<u64>(__builtin_frame_address(0)),
                    reinterpret_cast<u64>(__builtin_return_address(0)));
  diagAbortWithResult(MAKERESULT(Module_Libnx, 104));
}

__attribute__((constructor(101))) void RexSwitchInstallTerminate() {
  std::set_terminate(RexSwitchTerminate);
}

}  // namespace

extern "C" {

/*
 * Declared as an application instead of an applet. It goes with title takeover,
 * which was measured to be mandatory: in applet mode the process gets 400 MB, and
 * guest physical memory alone is 512.
 */
u32 __nx_applet_type = AppletType_Application;

/*
 * With 0, libnx gives the newlib heap all available memory, and in this
 * project that is a mistake: the guest memory model remaps chunks of this heap
 * into the guest window and the 360 mirrors, and each of those mappings needs
 * the kernel to reserve memory of its own for the page tables. If the heap takes
 * everything, that memory does not exist.
 *
 * Measured on the console: with an uncapped heap, the game died with "could not
 * commit 0x1000 bytes" (kernel 2001-0103, out of memory) at ~1.8 GB mapped,
 * and even a 4 KB request and thread creation failed.
 *
 * It was lowered from 1,536 to 1,024 MB in case the NVIDIA driver was short of
 * room. That was not it: the 3,185 of 3,189 MB in the profiler is
 * InfoType_UsedMemorySize, which does not move on Horizon (it is the same with
 * 1,536 as with 1,024, and already before anything is loaded), so it does not
 * measure what it seemed to. It stays at 1,024 because that is enough, not
 * because it fixed anything.
 *
 * 1,024 MB leave plenty of room for what lives in the heap (the guest backing,
 * measured at 506 MB, the host thread stacks at 16 MB each, and whatever Mesa
 * asks for) and leave the rest free for the mappings. What the GPU uses
 * (textures, buffers and compiled shaders) does not come from here.
 */
size_t __nx_heap_size = 1024ull * 1024 * 1024;  /* see below */

/*
 * banjo-nx (2026-10-17): libnx's heap setup (4.12, the same steps), but without a loader the heap is the larger of
 * __nx_heap_size and all the memory available (what libnx takes when __nx_heap_size is 0). A console always starts the
 * NRO through hbloader (title takeover or a forwarder), whose heap override is taken as before. An emulator (Ryujinx)
 * starts it without a loader, and 1 GB ran out (guest backing, thread stacks and the GPU driver's memory share it)
 * where hbloader would have given about 3 GB.
 */
void __libnx_initheap(void) {
  void* addr = nullptr;
  size_t size = 0;
  if (envHasHeapOverride()) {
    addr = envGetHeapOverrideAddr();
    size = envGetHeapOverrideSize();
  } else {
    u64 available = 0, used = 0;
    svcGetInfo(&available, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    u64 program = 0;
    svcGetInfo(&program, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);
    // Port 2075: an installed title leaves room for the recording and the kernel.
    size = rex::switchrt::HeapWithoutLoader(available, used, __nx_heap_size,
                                            rex::switchrt::IsInstalledTitle(envIsNso(), program));
    Result rc = svcSetHeapSize(&addr, size);
    if (R_FAILED(rc) && size != __nx_heap_size) {
      size = __nx_heap_size;
      rc = svcSetHeapSize(&addr, size);
    }
    if (R_FAILED(rc)) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_HeapAllocFailed));
  }
  fake_heap_start = static_cast<char*>(addr);
  fake_heap_end = static_cast<char*>(addr) + size;
  g_heap_initial_end = fake_heap_end;  // sasrt-nx 1.0.1: for the bad_alloc's heap figures
}

/*
 * The exception handler stack is no longer declared here.
 *
 * libnx has a single one for the whole process, and with twenty-odd threads
 * faulting at the same time they overwrote each other. There are now eight
 * stack and dump sets in exception_handler_switch.cpp, which hands them out.
 */

}  // extern "C"

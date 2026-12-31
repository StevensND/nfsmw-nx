/**
 * @file        rex/core/memory_switch.cpp
 * @brief       SDK memory API (rex::memory) on top of the Horizon guest memory core
 *
 * This is a thin adapter. All the real work (reservation, commit, mirrors,
 * protection by unmapping) is in guest_memory_switch.cpp, which was tested on
 * the console on its own. See that file for the reasons behind the design.
 *
 * Who uses this API
 *
 * Measured with grep over the SDK: only xmemory.cpp (the guest heaps) and one
 * QueryProtect from the MMIO handler. Every address that arrives falls inside
 * the guest window. Anything outside it is handled separately and with a
 * warning, instead of pretending that it works.
 *
 * Three differences from POSIX worth knowing
 *
 * 1. There are no arbitrary fixed addresses. Horizon chooses where the window
 *    goes; xmemory.cpp asks for the base with GetFileMappingBase instead of
 *    trying 1<<32, 1<<33... as it does on Linux.
 *
 * 2. Read-only does not exist. A page in kReadOnly is left unmapped, so its
 *    reads fault too and the exception handler emulates them. That is the price
 *    of not being able to change permissions on the window (ProcessMem lacks
 *    PermChangeAllowed; measured).
 *
 * 3. Freeing does not return memory to the system. Decommit and Release only
 *    remove access in that view. The backing stays until the mapping is closed.
 *    The same happens on Linux, where the heap lives in shared memory and
 *    madvise(DONTNEED) on a shared mapping does not release the pages. And it is
 *    required: the same backing is mirrored in other views, and releasing it
 *    from one would take it away from all of them.
 */

#include <rex/platform.h>

#if REX_PLATFORM_SWITCH

#include <algorithm>
#include <cstring>
#include <filesystem>

#include <malloc.h>

#include <rex/cvar.h>
#include <rex/logging.h>

// kameo-nx (2026-11-05): defined at the end of this file.
bool RexWindowBlocksOn();
bool RexWindowAvoidTlsOn();  // port 1300
// renut-ultimate port 892: defined at the end of this file.
bool RexPhysicalViewWrapOn();
// Ports 990 and 991: defined at the end of this file.
void RexApplyFaultKeys();
// kameo-nx (2026-11-05): what ui/switch_code_blocks.cpp did, before there was a log.
extern "C" const char* RexCodeBlocksStatus(void);
// Port 1260 (exception_handler_switch.cpp): faults on the host's own memory that were tried again.
extern "C" uint64_t RexTransientFaults(uint64_t* tries, uint32_t* longest, uint64_t* pc_in_image, uint64_t* far);
extern "C" uint64_t RexTransientRepairs(void);  // port 1292
#include <rex/memory/physical_view_wrap.h>
#include <rex/memory/utils.h>
#include <rex/system/xmemory.h>  // port 1487: FixedHostPageSize

#include "guest_memory_switch.h"

namespace rex::memory {

namespace {

constexpr size_t kPage = 0x1000;
static_assert(detail::FixedHostPageSize() == kPage);  // port 1487: the guest heaps count on it

/* ReXGlue creates a single mapping: the guest memory one. */
constexpr FileMappingHandle kSwitchMapping = 1;

constexpr size_t AlignUp(size_t v) { return (v + kPage - 1) & ~(kPage - 1); }

RexGmAccess ToGm(PageAccess a) {
  switch (a) {
    case PageAccess::kNoAccess:
      return REX_GM_NONE;
    case PageAccess::kReadOnly:
    case PageAccess::kExecuteReadOnly:
      return REX_GM_READ;
    case PageAccess::kReadWrite:
    case PageAccess::kExecuteReadWrite:
      return REX_GM_WRITE;
  }
  return REX_GM_NONE;
}

PageAccess FromGm(RexGmAccess a) {
  switch (a) {
    case REX_GM_NONE:
      return PageAccess::kNoAccess;
    case REX_GM_READ:
      return PageAccess::kReadOnly;
    case REX_GM_WRITE:
      return PageAccess::kReadWrite;
  }
  return PageAccess::kNoAccess;
}

bool InWindow(void* p, size_t len) {
  const uint8_t* base = RexGmBase();
  if (!base || !p) return false;
  const uintptr_t a = reinterpret_cast<uintptr_t>(p);
  const uintptr_t b = reinterpret_cast<uintptr_t>(base);
  return a >= b && a + len <= b + RexGmSize();
}

}  // namespace

size_t page_size() {
  return kPage;
}

size_t allocation_granularity() {
  return kPage;
}

bool IsWritableExecutableMemorySupported() {
  // ReXGlue is static recompilation: it does not generate code at run time, so it
  // does not need pages that are writable and executable at once. And a Horizon
  // homebrew cannot have them without the code memory dance. Same as macOS.
  return false;
}

/// Base where the guest window ended up. Only exists on Switch: on the other
/// platforms xmemory.cpp picks the address and the system honors it.
void* GetFileMappingBase(FileMappingHandle handle) {
  return handle == kSwitchMapping ? RexGmBase() : nullptr;
}

void* AllocFixed(void* base_address, size_t length, AllocationType allocation_type,
                 PageAccess access) {
  if (length == 0) {
    return nullptr;
  }

  if (!base_address) {
    // No fixed address: ordinary host memory. No use in the SDK asks for it today
    // (measured), but the API allows it and it is trivial to provide.
    const size_t len = AlignUp(length);
    void* p = memalign(kPage, len);
    if (p) {
      std::memset(p, 0, len);
    }
    return p;
  }

  if (!InWindow(base_address, length)) {
    REXLOG_ERROR("AllocFixed on Switch outside the guest window: 0x{:016X} (0x{:X} bytes). "
                 "Horizon does not allow fixing arbitrary addresses.",
                 reinterpret_cast<uintptr_t>(base_address), length);
    return nullptr;
  }

  if (allocation_type == AllocationType::kReserve) {
    // The whole window was already reserved when the mapping was created. Reserving
    // is a no-op; accessing before committing will fault, just like PROT_NONE on Linux.
    return base_address;
  }

  size_t offset = 0;
  if (!RexGmWindowToOffset(reinterpret_cast<uint64_t>(base_address), &offset)) {
    REXLOG_ERROR("AllocFixed: 0x{:016X} does not belong to any guest view",
                 reinterpret_cast<uintptr_t>(base_address));
    return nullptr;
  }

  if (!RexGmCommit(offset, length, ToGm(access))) {
    // This is the message that fires if Horizon's mapping ceiling is hit, so it
    // carries everything needed to tell which of the three ran out.
    // The real ceiling is the process limit on mappable memory
    // (LimitableResource_Memory): each chunk is mapped once for the shadow and
    // once more per 360 view. The limit figures come from the profiler
    // (switch_perf.cpp); switch.h cannot be included here without clashing with
    // the SDK types.
    REXLOG_ERROR("AllocFixed: could not commit 0x{:X} bytes at 0x{:016X}. Failure 0x{:08X}; "
                 "backing {} MB in {} chunks, mapped {} MB counting mirrors.",
                 length, reinterpret_cast<uintptr_t>(base_address), RexGmLastResult(),
                 RexGmCommittedBytes() >> 20, RexGmChunkCount(),
                 RexGmMappedBytes() >> 20);
    return nullptr;
  }

  if (length >= 0x2000000 && RexGmAnyLazy(offset, length)) {  // port 993: the key takes no commit below 32 MB
    REXLOG_INFO("[gm] {} MB committed at 0x{:016X}, their memory at the first touch (switch_lazy_commit_min_mb); {} MB "
                "wait for theirs", length >> 20, reinterpret_cast<uintptr_t>(base_address), RexGmLazyBytes() >> 20);
  }

  // port 56 (mk9-nx's fallbacks, guest_memory_switch.cpp): logged when they change. A plain sum compared: the four
  // counters only grow.
  {
    static uint64_t logged = 0;
    uint64_t retries = 0, pagewise = 0, unmaps = 0, unmap_failures = 0;
    uint32_t first_rc = 0;
    RexGmFallbacks(&retries, &pagewise, &unmaps, &unmap_failures, &first_rc);
    if (const uint64_t sum = retries + pagewise + unmaps + unmap_failures; sum != logged) {
      logged = sum;
      REXLOG_WARN("[gm] fallbacks: {} waits of 100 ms for the kernel's memory blocks, {} chunks mapped page by page "
                  "(first failed map 0x{:X}), {} unmaps page by page ({} pages failed)",
                  retries, pagewise, first_rc, unmaps, unmap_failures);
    }
    // Port 990: at the first and at every doubling (switch_gm_test_holes makes thousands).
    static uint64_t holes_logged = 0;
    uint64_t left = 0, healed = 0, refused = 0, stuck = 0;
    RexGmHoles(&left, &healed, &refused, &stuck);
    if (const uint64_t sum = left + healed + refused + stuck; sum > holes_logged * 2) {
      holes_logged = sum;
      REXLOG_WARN("[gm] pages missing from a view: {} left out, {} mapped at their first access, {} accesses made through "
                  "the shadow instead, {} pages faulted while there (port 990)",
                  left, healed, refused, stuck);
    }
    // Port 1301.
    static uint64_t kept_logged = 0;
    uint64_t kept_bytes = 0;
    if (const uint64_t kept = RexGmKeptBackings(&kept_bytes); kept > kept_logged * 2) {
      kept_logged = kept;
      REXLOG_WARN("[gm] {} blocks ({} KB) of released guest memory kept: the kernel did not take their code alias down (port 1301)",
                  kept, kept_bytes >> 10);
    }
    // Port 1260: at the first and at every doubling.
    static uint64_t transient_logged = 0;
    uint64_t tries = 0, pc = 0, far = 0;
    uint32_t longest = 0;
    if (const uint64_t n = RexTransientFaults(&tries, &longest, &pc, &far); n > transient_logged * 2) {
      transient_logged = n;
      REXLOG_WARN("[faults] {} accesses to the host's own memory faulted on a page the kernel lists as mapped and were "
                  "made again ({} tries, at most {} for one); the last at image+0x{:X}, address 0x{:X} (port 1260); {} pages given "
                  "their permission afresh (port 1292)",
                  n, tries, longest, pc, far, RexTransientRepairs());
    }
  }

  // The core always commits memory as accessible and keeps any existing protection;
  // the requested permission is applied on top. In the common case (read-write on
  // an unprotected range) this returns immediately.
  if (!RexGmProtect(static_cast<uint8_t*>(base_address), length, ToGm(access), nullptr)) {
    REXLOG_ERROR("AllocFixed: committed but the permission could not be applied at 0x{:016X} "
                 "(failure 0x{:08X})",
                 reinterpret_cast<uintptr_t>(base_address), RexGmLastResult());
    return nullptr;
  }
  return base_address;
}

bool DeallocFixed(void* base_address, size_t length, DeallocationType deallocation_type) {
  if (!base_address) {
    return false;
  }

  if (!InWindow(base_address, length ? length : 1)) {
    // Host memory requested with AllocFixed(nullptr, ...).
    if (deallocation_type == DeallocationType::kRelease) {
      free(base_address);
    }
    return true;
  }

  // Linux does munmap(base, 0) when length is 0, which fails. This mimics it,
  // because the Linux build is the reference known to work.
  if (length == 0) {
    return false;
  }

  // Both Decommit and Release only remove access in this view. See the file
  // header: releasing the backing would remove it from every mirror.
  switch (deallocation_type) {
    case DeallocationType::kDecommit:
    case DeallocationType::kRelease:
      // peggle2-nx: the backing stays, so clear it now: committed again later, the range must read as zeros, as on
      // the Xbox 360 and with VirtualFree/VirtualAlloc on the PC (guest code relies on fresh pages being zero).
      RexGmZero(static_cast<size_t>(static_cast<uint8_t*>(base_address) - RexGmBase()), length);
      return RexGmProtect(static_cast<uint8_t*>(base_address), length, REX_GM_NONE, nullptr);
    default:
      return false;
  }
}

bool ZeroLazyCommit(void* base_address, size_t length) {
  if (!length || !InWindow(base_address, length)) return false;
  size_t offset = 0;
  if (!RexGmWindowToOffset(reinterpret_cast<uint64_t>(base_address), &offset) || !RexGmAnyLazy(offset, length)) return false;
  return RexGmZero(offset, length);
}

bool Protect(void* base_address, size_t length, PageAccess access, PageAccess* out_old_access) {
  if (out_old_access) {
    *out_old_access = PageAccess::kNoAccess;
  }
  if (!InWindow(base_address, length)) {
    REXLOG_ERROR("Protect on Switch outside the guest window: 0x{:016X} (0x{:X} bytes)",
                 reinterpret_cast<uintptr_t>(base_address), length);
    return false;
  }

  RexGmAccess old = REX_GM_NONE;
  const bool ok = RexGmProtect(static_cast<uint8_t*>(base_address), length, ToGm(access), &old);
  if (out_old_access) {
    *out_old_access = FromGm(old);
  }
  if (!ok) {
    REXLOG_ERROR("Protect: failure 0x{:08X} at 0x{:016X} (0x{:X} bytes)", RexGmLastResult(),
                 reinterpret_cast<uintptr_t>(base_address), length);
  }
  return ok;
}

bool QueryProtect(void* base_address, size_t& length, PageAccess& access_out) {
  access_out = PageAccess::kNoAccess;
  if (!InWindow(base_address, 1)) {
    length = 0;
    return false;
  }

  // The input length is used as the walk limit. The only caller (MMIO) passes one
  // page and only looks at the permission.
  size_t len = length;
  RexGmAccess a = REX_GM_NONE;
  if (!RexGmQueryProtect(static_cast<uint8_t*>(base_address), &len, &a)) {
    length = 0;
    return false;
  }
  length = len;
  access_out = FromGm(a);
  return true;
}

[[gnu::cold]] FileMappingHandle CreateFileMappingHandle(const std::filesystem::path& path, size_t length,
                                          PageAccess access, bool commit) {
  (void)path;
  (void)access;
  (void)commit;
  // Horizon has no named shared memory and no sparse memory. The "file" is the
  // window of the guest memory core, and it is reserved here, empty. Real memory
  // arrives with AllocFixed(kCommit).
  if (!RexGmBase()) {
    RexGmSetWindowBlocks(RexWindowBlocksOn());
    RexGmSetAvoidTls(RexWindowAvoidTlsOn());  // port 1300
    RexApplyFaultKeys();  // ports 990 and 991
  }
  if (!RexGmBase() && !RexGmInit(AlignUp(length))) {
    REXLOG_ERROR("Could not reserve the guest window of 0x{:X} bytes. "
                 "Title takeover is required: in applet mode there is no room.",
                 length);
    return kFileMappingHandleInvalid;
  }
  REXLOG_INFO("[window blocks] guest window at 0x{:X}, {} a 2 MB boundary (banjo_window_blocks)",
              reinterpret_cast<uintptr_t>(RexGmBase()),
              (reinterpret_cast<uintptr_t>(RexGmBase()) & 0x1FFFFF) ? "not on" : "on");
  {
    uint64_t tls = 0, lo = 0, hi = 0;
    const int state = RexGmTlsSpan(&tls, &lo, &hi);
    const uint64_t begin = reinterpret_cast<uint64_t>(RexGmBase()), end = begin + RexGmSize();
    REXLOG_INFO("[window tls] window 0x{:X}-0x{:X}, main thread's local page 0x{:X}; kept out of 0x{:X}-0x{:X}: {} "
                "(switch_window_avoid_tls)", begin, end, tls, lo, hi,
                state == 1 ? "yes" : state == 2 ? "NO, no room outside it" : "not tried");
  }
  REXLOG_INFO("{}", RexCodeBlocksStatus());
  return kSwitchMapping;
}

[[gnu::cold]] void CloseFileMappingHandle(FileMappingHandle handle, const std::filesystem::path& path) {
  (void)path;
  if (handle == kSwitchMapping) {
    RexGmShutdown();
  }
}

[[gnu::cold]] void* MapFileView(FileMappingHandle handle, void* base_address, size_t length, PageAccess access,
                  size_t file_offset) {
  (void)access;
  if (handle != kSwitchMapping || !base_address || (file_offset % kPage) != 0) {
    return nullptr;
  }
  if (!InWindow(base_address, length)) {
    return nullptr;
  }
  // Port 892 (ncaa14-nx cce4e0bf; rex/memory/physical_view_wrap.h): the 0xE0000000 view's last page wraps to physical
  // page 0, as on the 360. memory_physical_view_wrap = false: mapped flat, the last page unbacked, as before. A failed
  // overhang is logged and left out (the view as before), never a failed boot.
  if (const PhysicalViewSplit split = RexPhysicalViewWrapOn() ? SplitPhysicalView(file_offset, length) : PhysicalViewSplit{};
      split.wraps) {
    auto* const b = static_cast<uint8_t*>(base_address);
    if (!RexGmAddView(b, file_offset, split.first)) {
      REXLOG_ERROR("MapFileView: could not register the view 0x{:016X} (0x{:X} bytes from 0x{:X}); failure 0x{:08X}",
                   reinterpret_cast<uintptr_t>(base_address), split.first, file_offset, RexGmLastResult());
      return nullptr;
    }
    if (RexGmAddView(b + split.first, kPhysicalFileBegin, split.second)) {
      REXLOG_INFO("MapFileView: the view at 0x{:016X} wraps: its last 0x{:X} bytes from physical 0 (as the 360)",
                  reinterpret_cast<uintptr_t>(base_address), split.second);
    } else {
      REXLOG_WARN("MapFileView: could not wrap the view at 0x{:016X}'s last 0x{:X} bytes onto physical 0 (failure "
                  "0x{:08X}); they stay unbacked",
                  reinterpret_cast<uintptr_t>(base_address), split.second, RexGmLastResult());
    }
    return base_address;
  }
  if (!RexGmAddView(static_cast<uint8_t*>(base_address), file_offset, length)) {
    REXLOG_ERROR("MapFileView: could not register the view 0x{:016X} (0x{:X} bytes from 0x{:X}); "
                 "failure 0x{:08X}",
                 reinterpret_cast<uintptr_t>(base_address), length, file_offset,
                 RexGmLastResult());
    return nullptr;
  }
  return base_address;
}

[[gnu::cold]] bool UnmapFileView(FileMappingHandle handle, void* base_address, size_t length) {
  (void)base_address;
  (void)length;
  // The core does not remove individual views: they are all removed together when
  // the mapping is closed. xmemory.cpp only tears down views when it is destroyed,
  // right before CloseFileMappingHandle, so the result is the same.
  return handle == kSwitchMapping;
}

}  // namespace rex::memory

// kameo-nx (2026-11-05): at the end of the file, so that the other functions keep their PGO profile.
REXCVAR_DEFINE_BOOL(banjo_window_blocks, true, "Banjo/Switch",
                    "The guest window on a 2 MB boundary, so that the kernel can use 2 MB blocks for the game's memory. "
                    "false: anywhere, on 4 KB pages, as in version 1.0.0");
REXCVAR_DEFINE_BOOL(banjo_code_blocks, true, "Banjo/Switch",
                    "The NRO's code and read-only data on 2 MB blocks (ui/switch_code_blocks.cpp, which reads this key "
                    "from the player's toml next to the NRO itself, because it runs before the cvars). false: on 4 KB "
                    "pages, as in version 1.0.0");
// ssasr-nx (2026-11-27, loads batch L24): read the same way.
REXCVAR_DEFINE_BOOL(ssasr_code_blocks_data, true, "Banjo/Switch",
                    "With banjo_code_blocks: the NRO's data and bss (the host's globals; 35 MB in ssasr-nx) on a copy in line "
                    "with 2 MB blocks too, swapped with the code (ui/switch_code_blocks.cpp; ssasr-nx: -0.35 ms a "
                    "frame). The loader's copy stays: the data's size again in heap (Beautiful Katamari: 34 MB). On by "
                    "default (the user, 2026-11-27); false in the player's toml (read from it before the cvars): "
                    "the data where the loader left it, on 4 KB pages");

bool RexWindowBlocksOn() { return REXCVAR_GET(banjo_window_blocks); }
// Port 1300 (PES18-NX, JohnJames29, 2026-12-27): window_tls_rule.h, guest_memory_switch.cpp RexGmInit.
REXCVAR_DEFINE_BOOL(switch_window_avoid_tls, true, "Memory",
                    "The guest window lies away from the region where the kernel puts the threads' local pages (64 GB each side of the "
                    "main thread's). Found over it, a new thread's page could land inside the window, and the game then wrote into it "
                    "(PES18-NX: some starts froze the console). false: anywhere, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool RexWindowAvoidTlsOn() { return REXCVAR_GET(switch_window_avoid_tls); }

// renut-ultimate port 892 (ncaa14-nx cce4e0bf): read at the guest window's mapping, like banjo_window_blocks.
REXCVAR_DEFINE_BOOL(memory_physical_view_wrap, true, "Memory",
                    "The 0xE0000000 view of physical memory starts 4 KB in, so its last page (guest 0xFFFFF000) lies past "
                    "physical memory's end: it wraps to physical page 0, as on the 360 (a read of -4 from a near-null "
                    "pointer, NCAA Football 14's, is not a fault). false: mapped flat, that page unbacked, as before");
bool RexPhysicalViewWrapOn() { return REXCVAR_GET(memory_physical_view_wrap); }

// Port 990 (Enslaved-NX and clos2-nx, 2026-12-26; guest_memory_switch.cpp).
REXCVAR_DEFINE_BOOL(switch_gm_heal_holes, true, "Memory",
                    "A page of guest memory that the kernel would not map into a view is mapped at its first access, and "
                    "an access that still cannot have it is made through the memory's other address. false: such a page "
                    "counted as mapped, as before: its accesses faulted for ever and could freeze the whole console")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(switch_gm_test_holes, 0, "Memory",
                     "A test of switch_gm_heal_holes: every Nth piece of guest memory brought into a view loses every 16th "
                     "page again, so that the repair has work (the log counts it). 0: off")
    .range(0, 1000000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1488 (host code round, 2026-12-27; guest_memory_switch.cpp).
REXCVAR_DEFINE_BOOL(switch_gm_protect_runs, true, "Memory",
                    "Pages of guest memory side by side that get the same permission (a watch set or taken away) get it in one "
                    "kernel call, and one by one only where the kernel refuses that. false: always one by one, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 993 (Transformers3DOTM-NX, 2026-12-26; guest_memory_switch.cpp).
REXCVAR_DEFINE_INT32(switch_lazy_commit_min_mb, 0, "Memory",
                     "A commit of virtual memory of at least this many MB gets its memory at the first touch, 4 MB at a "
                     "time, instead of all at once: for a game that commits far more than it uses (Unreal Engine 3 titles "
                     "commit one block of up to 880 MB). 0 (the default): never. Off because running out of memory then "
                     "ends the game at some later access instead of failing the allocation, and a first touch costs a "
                     "pause; such a game's toml sets 32")
    .range(0, 2048)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 991 (nfsmw-nx and tekken6-nx, 2026-12-26; exception_handler_switch.cpp).
REXCVAR_DEFINE_BOOL(switch_exceptions_with_debugger, true, "Kernel",
                    "The game's memory watches keep working while a debugger is attached (Switch Frame Tap, cheat tools). "
                    "false: libnx's rule, the first watched write with one attached closes the game")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
extern "C" uint32_t __nx_exception_ignoredebug;  // exception_handler_switch.cpp (libnx's own is weak)
// Port 1260 (MPayne3-nx, maafeu, 2026-12-26; exception_handler_switch.cpp, transient_fault_rule.h).
REXCVAR_DEFINE_BOOL(switch_transient_fault_retry, true, "Kernel",
                    "An access to the host's own memory that faults although the kernel lists its page as mapped for it (seen "
                    "right after a big graphics block was made: the kernel was still changing the entries around it) is made "
                    "again, for half a second at most. Any other fault ends the game at once, as before. false: this one too")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1292 (2026-12-27; transient_fault_rule.h). Off: the kernel's source says that an entry it does not know at all would stop the whole
// console here, where the game alone would have ended.
REXCVAR_DEFINE_BOOL(switch_transient_fault_repair, false, "Kernel",
                    "A page of the heap that still faults after 0.1 s of tries, although the kernel lists it as mapped, gets its "
                    "permission afresh, which makes the kernel write its entry again. For a crash seen twice in 243 starts and runs "
                    "(in malloc). Not proven on a console yet, so off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1261 (MPayne3-nx, maafeu, 2026-12-26; rex/ui/thread_blocks_rule.h, ui/switch_perf.cpp).
REXCVAR_DEFINE_BOOL(switch_thread_blocks_wait, true, "Kernel",
                    "A new thread the kernel cannot make because it is out of memory blocks (0xCE01) waits for them, 5 s at most, "
                    "as a commit of guest memory does. false: its creation fails at once, which ended the game")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
extern "C" __attribute__((weak)) uint32_t g_rex_thread_blocks_wait;  // weak: a program without switch_perf.cpp has none
extern "C" uint32_t g_rex_transient_fault_retry;
extern "C" uint32_t g_rex_transient_fault_repair;
extern "C" uint32_t RexTransientFaultInit(void);
[[gnu::cold]] void RexApplyFaultKeys() {
  const bool heal = REXCVAR_GET(switch_gm_heal_holes);
  RexGmSetHealHoles(heal, heal ? uint32_t(REXCVAR_GET(switch_gm_test_holes)) : 0u);
  RexGmSetProtectRuns(REXCVAR_GET(switch_gm_protect_runs));
  // Port 993: never below 32 MB (stacks, streamed files and the like would only pay for the faults).
  const int32_t lazy_mb = REXCVAR_GET(switch_lazy_commit_min_mb);
  RexGmSetLazyCommit(lazy_mb > 0 ? size_t(std::max(lazy_mb, 32)) << 20 : 0);
  __nx_exception_ignoredebug = REXCVAR_GET(switch_exceptions_with_debugger) ? 1u : 0u;
  if (&g_rex_thread_blocks_wait) g_rex_thread_blocks_wait = REXCVAR_GET(switch_thread_blocks_wait) ? 1u : 0u;
  g_rex_transient_fault_retry = REXCVAR_GET(switch_transient_fault_retry) ? 1u : 0u;
  g_rex_transient_fault_repair = REXCVAR_GET(switch_transient_fault_repair) ? 1u : 0u;
  if (g_rex_transient_fault_retry) {
    if (const uint32_t rc = RexTransientFaultInit()) {
      REXLOG_WARN("[faults] no page to drop the cores' translations with (0x{:X}): a lasting fault on mapped host memory "
                  "is only tried again (port 1260)", rc);
    }
  }
}

#endif  // REX_PLATFORM_SWITCH

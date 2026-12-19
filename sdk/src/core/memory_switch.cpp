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

#include <cstring>
#include <filesystem>

#include <malloc.h>

#include <rex/cvar.h>
#include <rex/logging.h>

// kameo-nx (2026-11-05): defined at the end of this file.
bool RexWindowBlocksOn();
// renut-ultimate port 892: defined at the end of this file.
bool RexPhysicalViewWrapOn();
// kameo-nx (2026-11-05): what ui/switch_code_blocks.cpp did, before there was a log.
extern "C" const char* RexCodeBlocksStatus(void);
#include <rex/memory/physical_view_wrap.h>
#include <rex/memory/utils.h>

#include "guest_memory_switch.h"

namespace rex::memory {

namespace {

constexpr size_t kPage = 0x1000;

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

FileMappingHandle CreateFileMappingHandle(const std::filesystem::path& path, size_t length,
                                          PageAccess access, bool commit) {
  (void)path;
  (void)access;
  (void)commit;
  // Horizon has no named shared memory and no sparse memory. The "file" is the
  // window of the guest memory core, and it is reserved here, empty. Real memory
  // arrives with AllocFixed(kCommit).
  if (!RexGmBase()) RexGmSetWindowBlocks(RexWindowBlocksOn());
  if (!RexGmBase() && !RexGmInit(AlignUp(length))) {
    REXLOG_ERROR("Could not reserve the guest window of 0x{:X} bytes. "
                 "Title takeover is required: in applet mode there is no room.",
                 length);
    return kFileMappingHandleInvalid;
  }
  REXLOG_INFO("[window blocks] guest window at 0x{:X}, {} a 2 MB boundary (banjo_window_blocks)",
              reinterpret_cast<uintptr_t>(RexGmBase()),
              (reinterpret_cast<uintptr_t>(RexGmBase()) & 0x1FFFFF) ? "not on" : "on");
  REXLOG_INFO("{}", RexCodeBlocksStatus());
  return kSwitchMapping;
}

void CloseFileMappingHandle(FileMappingHandle handle, const std::filesystem::path& path) {
  (void)path;
  if (handle == kSwitchMapping) {
    RexGmShutdown();
  }
}

void* MapFileView(FileMappingHandle handle, void* base_address, size_t length, PageAccess access,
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

bool UnmapFileView(FileMappingHandle handle, void* base_address, size_t length) {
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

// renut-ultimate port 892 (ncaa14-nx cce4e0bf): read at the guest window's mapping, like banjo_window_blocks.
REXCVAR_DEFINE_BOOL(memory_physical_view_wrap, true, "Memory",
                    "The 0xE0000000 view of physical memory starts 4 KB in, so its last page (guest 0xFFFFF000) lies past "
                    "physical memory's end: it wraps to physical page 0, as on the 360 (a read of -4 from a near-null "
                    "pointer, NCAA Football 14's, is not a fault). false: mapped flat, that page unbacked, as before");
bool RexPhysicalViewWrapOn() { return REXCVAR_GET(memory_physical_view_wrap); }

#endif  // REX_PLATFORM_SWITCH

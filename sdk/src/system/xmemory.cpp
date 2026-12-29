/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <utility>

#if REX_PLATFORM_MAC
#include <sys/mman.h>
#endif
#include <rex/platform.h>
#if REX_PLATFORM_SWITCH
// tabletennis-nx: libnx's (its Handle is a u32; INVALID_HANDLE 0): no loader handle means an emulator.
extern "C" uint32_t envGetOwnProcessHandle(void);
#endif
#if REX_PLATFORM_WIN32
#include "../core/platform_win.h"  // port 193: VirtualQuery for the guest crash report
#endif

#include <fmt/format.h>

#include <rex/assert.h>
#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/math.h>
#include <rex/stream.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/mmio_handler.h>
#include <rex/latched_switch.h>
#include <rex/system/page_bits.h>
#include <rex/system/alloc_range_rule.h>  // port 554 (tested)
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>
#include <rex/thread.h>

// TODO(benvanik): move xbox.h out
#include <rex/system/xtypes.h>
#include <rex/sys_counters.h>

REXCVAR_DEFINE_BOOL(protect_zero, true, "Memory", "Protect the zero page from reads and writes")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);

REXCVAR_DEFINE_BOOL(protect_on_release, false, "Memory",
                    "Protect released memory to prevent accesses");

REXCVAR_DEFINE_BOOL(scribble_heap, false, "Memory", "Scribble 0xCD into all allocated heap memory");
#if REX_PLATFORM_SWITCH
// Port 1573 (tabletennis-nx, 2026-12-12; its hand-off of 2026-12-27): Memory::Initialize.
REXCVAR_DEFINE_BOOL(switch_emulator_commit_physical, true, "Memory",
                    "Under an emulator (no loader handle: Ryujinx delivers no data aborts to a homebrew's handler) the 360's physical "
                    "memory is committed whole at the start; its first touch ended the game there. The console commits it as it is "
                    "touched, whatever this says. false: so under an emulator too")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#endif
// Port 724 (upstream ReXGlue v0.14.0, its 971e765, "release, decommit and protect a physical heap range under one
// lock"; its issue 715): a physical heap's Release, Decommit and Protect changed the parent heap (the physical
// pages) under the global lock, then TriggerCallbacks gave that lock up and the physical heap's own pages changed
// after it. In between, another thread's PhysicalHeap::Alloc (which holds both locks) could take the physical range
// just freed and fail to pin it in the physical heap, whose pages were still allocated: "unable to pin physical
// memory", an allocation the game sees fail, and the parent pages leaked. Now the access callbacks run first (on
// the range as it still is), then both heaps change under one hold of the global lock and the heap's own lock, in
// the order Alloc takes them. false: as before.
REXCVAR_DEFINE_BOOL(memory_physical_one_lock, true, "Memory",
                    "A physical heap's release, decommit and protect: the access callbacks first, then the parent "
                    "heap and the physical heap changed under one hold of the locks (no allocation in between). "
                    "false: the parent changed, the lock given up for the callbacks, then the heap, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 554 (watchdogs-nx, 2026-12-03; rex/system/alloc_range_rule.h): a ranged allocation's high address is the last byte
// the caller allows; it was rounded up to the alignment, so a top-down block could end past the limit.
REXCVAR_DEFINE_BOOL(memory_alloc_range_exact, true, "Memory",
                    "A ranged allocation (MmAllocatePhysicalMemoryEx's maximum address, a stack range) uses only pages "
                    "lying wholly at or below its last allowed byte, as the console. false: that byte rounded up to the "
                    "alignment first, as before (a block could end up to an alignment past the limit)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 994 (Transformers3DOTM-NX, mzy1996, 2026-12-26; rex/system/alloc_range_rule.h).
REXCVAR_DEFINE_BOOL(memory_alloc_second_try, true, "Memory",
                    "An allocation of virtual memory that finds no room below the part of the address space kept for stacks "
                    "(the last 240 MB of the 64 KB heap, 256 MB of the 4 KB heap) may use most of that part, as on the "
                    "console, whose stacks lie elsewhere. Nothing changes for an allocation that finds room. false: it "
                    "fails, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(memory_stacks_top_down, false, "Memory",
                    "Guest thread, fiber and kernel stacks are placed from the top of their range (0x7EFFFFFF down) instead "
                    "of from its bottom, so that a block of over 768 MB has room below them (with "
                    "memory_alloc_second_try). Off: every stack's address changes, and only a game with such a block needs "
                    "it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(memory_export_write_cards, true, "Memory",
                    "What the kernel's exports and the CRT's string hooks write into the game's memory themselves (XeCrypt's "
                    "RC4, AES, DES3, swaps and random bytes, received network data, decoded XMA sound, copied strings) counts as "
                    "written for the renderer, as the game's own stores do: a texture, vertex or index buffer it kept a copy of is "
                    "looked at again. false: not told, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 474 (2026-12-01; the idea from naruto-rise-of-a-ninja-nx's heap_free_bitmap, commit 25159ed: its allocator
// sub_82180568 went from 31.5 % to 1.6 % of the console's CPU): BaseHeap::AllocRange finds its pages in a bit per page
// (rex/system/page_bits.h) a 64-bit word at a time, not page by page through the page table. The same page as the scan.
REXCVAR_DEFINE_BOOL(heap_used_bitmap, true, "Memory",
                    "Find the pages of a range allocation in a bit per page (the same pages as the page-by-page "
                    "scan, a 64-bit word at a time). false = the page table scanned page by page, as before");
REXCVAR_DEFINE_BOOL(heap_used_bitmap_verify, false, "Memory",
                    "Diagnostic: every range allocation also scans the page table and logs a difference from the "
                    "bit search (the scan's pages are used then)");
// Port 616 (f3-nx v1.0.2, YottaImoto/F3NX 5c276b60): the bit search steps past a whole run of used pages at a time
// (page_bits.h FindFreeRun's skip_used_runs): the same pages, fewer steps through a packed heap.
REXCVAR_DEFINE_BOOL(heap_used_bitmap_skip_runs, true, "Memory",
                    "heap_used_bitmap: past a used page the search skips the whole run of used pages after it (the "
                    "same pages, fewer steps; f3-nx). false = one step a used page, as before");

// blur-nx (2026-11-17, CG-08): the indirect call sites' caches (tools/indirect_calls.py). The section's bounds come from
// the linker (weak: a build without generated code has no such section); the flag says a word was filled since.
extern "C" {
unsigned char g_rex_site_cache_dirty = 0;
#if defined(__SWITCH__)
extern uint64_t __start_rex_site_cache[] __attribute__((weak));
extern uint64_t __stop_rex_site_cache[] __attribute__((weak));
// Batch 9, idea 635 (tools/batch9/p635.py): what an empty site word holds when the words count from their own page (none: 0).
extern const uint64_t rex_site_empty_word __attribute__((weak, visibility("hidden")));
// Game-code idea 244 (tools/indirect_calls.py, REX_INDIRECT_SHARED): the targets no site's word holds, by address. In the sites'
// section, so that SetFunction clears it with them.
__attribute__((section("rex_site_cache"), used, visibility("hidden"), aligned(64))) uint64_t rex_targets[2048] = {};
// Batch 10, idea 5809 (tools/batch9/ca.py): the slots of class tables that calls ask by (idea 5358), in words of their own.
__attribute__((section("rex_site_cache"), used, visibility("hidden"), aligned(64))) uint64_t rex_slots[2048] = {};
#endif
}

namespace rex::memory {

uint32_t get_page_count(uint32_t value, uint32_t page_size, uint32_t page_size_shift) {
  return rex::round_up(value, page_size) >> page_size_shift;
}

/**
 * Memory map:
 * 0x00000000 - 0x3FFFFFFF (1024mb) - virtual 4k pages
 * 0x40000000 - 0x7FFFFFFF (1024mb) - virtual 64k pages
 * 0x80000000 - 0x8BFFFFFF ( 192mb) - xex 64k pages
 * 0x8C000000 - 0x8FFFFFFF (  64mb) - xex 64k pages (encrypted)
 * 0x90000000 - 0x9FFFFFFF ( 256mb) - xex 4k pages
 * 0xA0000000 - 0xBFFFFFFF ( 512mb) - physical 64k pages
 * 0xC0000000 - 0xDFFFFFFF          - physical 16mb pages
 * 0xE0000000 - 0xFFFFFFFF          - physical 4k pages
 *
 * We use the host OS to create an entire addressable range for this. That way
 * we don't have to emulate a TLB. It'd be really cool to pass through page
 * sizes or use madvice to let the OS know what to expect.
 *
 * We create our own heap of committed memory that lives at
 * memory_HEAP_LOW to memory_HEAP_HIGH - all normal user allocations
 * come from there. Since the Xbox has no paging, we know that the size of
 * this heap will never need to be larger than ~512MB (realistically, smaller
 * than that). We place it far away from the XEX data and keep the memory
 * around it uncommitted so that we have some warning if things go astray.
 *
 * For XEX/GPU/etc data we allow placement allocations (base_address != 0) and
 * commit the requested memory as needed. This bypasses the standard heap, but
 * XEXs should never be overwriting anything so that's fine. We can also query
 * for previous commits and assert that we really isn't committing twice.
 *
 * GPU memory is mapped onto the lower 512mb of the virtual 4k range (0).
 * So 0xA0000000 = 0x00000000. A more sophisticated allocator could handle
 * this.
 */

static memory::Memory* active_memory_ = nullptr;

void CrashDump() {
  static std::atomic<int> in_crash_dump(0);
  if (in_crash_dump.fetch_add(1)) {
    // rex::FatalError(
    //     "Hard crash: the memory system crashed while dumping a crash dump.");
    return;
  }
  active_memory_->DumpMap();
  --in_crash_dump;
}

Memory::Memory() {
  system_page_size_ = uint32_t(rex::memory::page_size());
  system_allocation_granularity_ = uint32_t(rex::memory::allocation_granularity());
  assert_zero(active_memory_);
  active_memory_ = this;
}

Memory::~Memory() {
  assert_true(active_memory_ == this);
  active_memory_ = nullptr;

  // Uninstall the MMIO handler, as we won't be able to service more requests.
  mmio_handler_.reset();

  for (auto invalidation_callback : physical_memory_invalidation_callbacks_) {
    delete invalidation_callback;
  }

  heaps_.v00000000.Dispose();
  heaps_.v40000000.Dispose();
  heaps_.v80000000.Dispose();
  heaps_.v90000000.Dispose();
  heaps_.vA0000000.Dispose();
  heaps_.vC0000000.Dispose();
  heaps_.vE0000000.Dispose();
  heaps_.physical.Dispose();

  // Unmap all views and close mapping.
  if (mapping_ != rex::memory::kFileMappingHandleInvalid) {
    UnmapViews();
    rex::memory::CloseFileMappingHandle(mapping_, file_name_);
    mapping_base_ = nullptr;
    mapping_ = rex::memory::kFileMappingHandleInvalid;
  }

  virtual_membase_ = nullptr;
  physical_membase_ = nullptr;
}


#if REX_PLATFORM_SWITCH
extern "C" bool (*g_rex_hot_read_hook)(uint64_t host_address);
namespace {
Memory* g_hot_read_memory = nullptr;

// See NoteWatchedRead in exception_handler_switch.cpp: a physical page the CPU keeps reading is
// treated as written, exactly that page, so its watch goes away and it is mapped again.
bool UnwatchHotReadPage(uint64_t host_address) {
  Memory* memory = g_hot_read_memory;
  if (!memory) {
    return false;
  }
  const uint64_t base = reinterpret_cast<uint64_t>(memory->virtual_membase());
  if (host_address < base || host_address >= base + 0x100000000ull) {
    return false;
  }
  const uint32_t guest = memory->HostToGuestVirtual(reinterpret_cast<const void*>(host_address));
  return memory->TriggerPhysicalMemoryCallbacks(
      rex::thread::global_critical_region::AcquireDirect(), guest & ~0xFFFu, 0x1000, true, true,
      true);
}
}  // namespace
#endif

REX_IN_PROGRAM u8* g_store_cards = nullptr;  // banjo-nx (2026-10-19): the store cards (xmemory.h)
// pgr4-nx (2026-12-08): the card groups (xmemory.h), all written (zero) at start. C linkage: the generated code's card
// marks (renut_pch.h) name it at global scope.
#if REX_PLATFORM_SWITCH  // port 655: the Switch's only (xmemory.h)
extern "C" {
alignas(64) u8 rex_card_groups[0x4000] = {};
extern __attribute__((visibility("hidden"))) unsigned char* rex_quiet_base;
}
#endif

#if !REX_PLATFORM_SWITCH
namespace {
std::atomic<uint64_t> g_host_card_bytes[3];
}
void NoteHostStoreCards(u32 guest_address, u32 length) noexcept {
  g_host_card_bytes[guest_address >= 0x7F000000u ? 0 : 1].fetch_add(length, std::memory_order_relaxed);
  g_host_card_bytes[2].fetch_add(1, std::memory_order_relaxed);
}
#endif

[[gnu::cold]] bool Memory::Initialize() {
  file_name_ = fmt::format("xenia_memory_{}", chrono::Clock::QueryHostTickCount());

  // Create main page file-backed mapping. This is all reserved but
  // uncommitted (so it shouldn't expand page file).
  // Round up to allocation granularity to accommodate platforms with large pages.
  const size_t mapping_size =
      rex::round_up(static_cast<size_t>(0x120000000ull) + system_allocation_granularity_,
                    static_cast<size_t>(system_allocation_granularity_));
  mapping_ = rex::memory::CreateFileMappingHandle(file_name_, mapping_size,
                                                  rex::memory::PageAccess::kReadWrite, false);
  if (mapping_ == rex::memory::kFileMappingHandleInvalid) {
    REXSYS_ERROR("Unable to reserve the 4gb guest address space.");
    assert_always();
    return false;
  }

#if REX_PLATFORM_MAC
  // On macOS, reserve a contiguous host range first, then carve guest views
  // into it with MAP_SHARED|MAP_FIXED so all views share the same backing fd.
  if (MapViewsMac()) {
    REXSYS_ERROR("Unable to find a continuous block in the 64bit address space.");
    assert_always();
    return false;
  }
  mapping_base_ = views_.all_views[0];
#elif REX_PLATFORM_SWITCH
  // Horizon does not allow fixed addresses: the kernel chooses the guest window,
  // which CreateFileMappingHandle reserved. We ask where it ended up and carve the
  // views inside it, like macOS but without mmap. Trying 1<<32, 1<<33... as Linux
  // does would always fail.
  mapping_base_ = static_cast<uint8_t*>(rex::memory::GetFileMappingBase(mapping_));
  if (!mapping_base_ || MapViews(mapping_base_)) {
    REXSYS_ERROR("Unable to map the guest views into the Switch guest window.");
    assert_always();
    return false;
  }
  g_hot_read_memory = this;
  g_rex_hot_read_hook = UnwatchHotReadPage;
#else
  // Attempt to create our views. This may fail at the first address
  // we pick, so try a few times.
  mapping_base_ = 0;
  for (size_t n = 32; n < 64; n++) {
    auto mapping_base = reinterpret_cast<uint8_t*>(1ull << n);
    if (!MapViews(mapping_base)) {
      mapping_base_ = mapping_base;
      break;
    }
  }
  if (!mapping_base_) {
    REXSYS_ERROR("Unable to find a continuous block in the 64bit address space.");
    assert_always();
    return false;
  }
#endif
  virtual_membase_ = mapping_base_;
#if REX_PLATFORM_SWITCH
  rex_quiet_base = mapping_base_;  // game-code idea 245 (core/quiet_calls_switch.cpp)
#endif
  physical_membase_ = mapping_base_ + 0x100000000ull;

  REXSYS_INFO("Guest memory arena mapped: virtual base 0x{:016X}, physical base 0x{:016X}",
              reinterpret_cast<uintptr_t>(virtual_membase_),
              reinterpret_cast<uintptr_t>(physical_membase_));

  // Prepare virtual heaps.
  heaps_.v00000000.Initialize(this, virtual_membase_, memory::HeapType::kGuestVirtual, 0x00000000,
                              0x40000000, 4096);
  heaps_.v40000000.Initialize(this, virtual_membase_, memory::HeapType::kGuestVirtual, 0x40000000,
                              0x40000000 - 0x01000000, 64 * 1024);
  heaps_.v80000000.Initialize(this, virtual_membase_, memory::HeapType::kGuestXex, 0x80000000,
                              0x10000000, 64 * 1024);
  heaps_.v90000000.Initialize(this, virtual_membase_, memory::HeapType::kGuestXex, 0x90000000,
                              0x10000000, 4096);

  // Prepare physical heaps.
  heaps_.physical.Initialize(this, physical_membase_, memory::HeapType::kGuestPhysical, 0x00000000,
                             0x20000000, 4096);
  heaps_.vA0000000.Initialize(this, virtual_membase_, memory::HeapType::kGuestPhysical, 0xA0000000,
                              0x20000000, 64 * 1024, &heaps_.physical);
  heaps_.vC0000000.Initialize(this, virtual_membase_, memory::HeapType::kGuestPhysical, 0xC0000000,
                              0x20000000, 16 * 1024 * 1024, &heaps_.physical);
  heaps_.vE0000000.Initialize(this, virtual_membase_, memory::HeapType::kGuestPhysical, 0xE0000000,
                              0x1FD00000, 4096, &heaps_.physical);

  // Protect the first and last 64kb of memory.
  // banjo-nx (2026-10-19): the first MB holds the store cards (xmemory.h: g_store_cards), which every guest store
  // outside the stack writes: readable and writable whatever protect_zero says (a guest access there would have faulted
  // before, so the game makes none).
  heaps_.v00000000.AllocFixed(0x00000000, 0x100000, 0x10000,
                              memory::kMemoryAllocationReserve | memory::kMemoryAllocationCommit,
                              memory::kMemoryProtectRead | memory::kMemoryProtectWrite);
  g_store_cards = virtual_membase_;
  heaps_.physical.AllocFixed(0x1FFF0000, 0x10000, 0x10000, memory::kMemoryAllocationReserve,
                             memory::kMemoryProtectNoAccess);

  // GPU writeback.
  // 0xC... is physical, 0x7F... is virtual. We may need to overlay these.
  heaps_.vC0000000.AllocFixed(0xC0000000, 0x01000000, 32,
                              memory::kMemoryAllocationReserve | memory::kMemoryAllocationCommit,
                              memory::kMemoryProtectRead | memory::kMemoryProtectWrite);

  // Pre-commit the physical memory range so the GPU can access it
  // without page faults. Reference: xenia-canary 5f5be0668.
#if REX_PLATFORM_SWITCH
  // Not on Switch. It is 512 MB, and on Horizon each chunk is also mapped into the
  // five views the 360 has over physical memory (0x7F..., 0xA0..., 0xC0...,
  // 0xE0... and raw physical), so the process ends up accounting for more than
  // 2 GB and the kernel refuses the next allocation. Measured: the game stayed
  // black after the EA logo with "could not commit 0x6A0000 bytes; backing
  // 578 MB, mapped 2139 MB counting mirrors" (2001-0103).
  //
  // Instead, physical memory is committed as it is touched: the first access to an
  // uncommitted page lands in the exception handler, which commits 1 MB and
  // retries the instruction (exception_handler_switch.cpp, step 0).
  //
  // tabletennis-nx (2026-12-12): not under an emulator. Ryujinx delivers no data aborts to the homebrew's
  // handler (guest_memory_switch.cpp, EagerViews: no loader handle), so there the first touch of uncommitted
  // physical memory ended the process. Table Tennis reads through a stray pointer (the heap's 0xCD fill: a slot
  // constructor reads its own field +824 before it is set) into physical memory nothing allocated: the console's
  // handler commits that chunk, Ryujinx ended the game 15 s in. Under an emulator all of it is committed at the
  // start, as on the PC (each chunk mapped into the views at once: EagerViews).
  if (REXCVAR_GET(switch_emulator_commit_physical) && envGetOwnProcessHandle() == 0 &&
      !rex::memory::AllocFixed(heaps_.physical.TranslateRelative(0), heaps_.physical.heap_size(),
                               rex::memory::AllocationType::kCommit, rex::memory::PageAccess::kReadWrite))
    REXSYS_WARN("switch_emulator_commit_physical: the physical memory could not be committed whole; its pages are committed as the "
                "game asks for them");
#else
  rex::memory::AllocFixed(heaps_.physical.TranslateRelative(0), heaps_.physical.heap_size(),
                          rex::memory::AllocationType::kCommit,
                          rex::memory::PageAccess::kReadWrite);
#endif

  // Install MMIO handler for physical address translation and MMIO ranges
  mmio_handler_ = runtime::MMIOHandler::Install(
      virtual_membase_, physical_membase_, physical_membase_ + 0x1FFFFFFF, HostToGuestVirtualThunk,
      this, AccessViolationCallbackThunk, this);
  if (!mmio_handler_) {
    REXSYS_ERROR("Unable to install MMIO handlers");
    assert_always();
    return false;
  }
  REXSYS_DEBUG("Installed MMIO handler for physical address translation");

  // ?
  uint32_t unk_phys_alloc;
  heaps_.vA0000000.Alloc(0x340000, 64 * 1024, memory::kMemoryAllocationReserve,
                         memory::kMemoryProtectNoAccess, true, &unk_phys_alloc);

  // Allocate region at start of XEX range. Title 544307D5 explicitly
  // accesses 0x8000001C and expects a specific constant value.
  // Reference: xenia-canary 78f97f8ff.
  uint32_t unknown_xex_range;
  // Port 554 (watchdogs-nx): checked, so the write below never lands in memory nothing allocated.
  if (!heaps_.v80000000.Alloc(0x40000, 4 * 1024, memory::kMemoryAllocationCommit,
                              memory::kMemoryProtectRead | memory::kMemoryProtectWrite, false,
                              &unknown_xex_range)) {
    REXSYS_ERROR("Memory::Initialize: unable to allocate the start of the XEX range (80000000)");
    return false;
  }

  uint32_t value_to_write = rex::byte_swap(uint32_t(0x2a6e3f38));
  std::memcpy(TranslateVirtual(0x80000000 + 0x1C), &value_to_write, sizeof(uint32_t));

  return true;
}

static const struct {
  uint64_t virtual_address_start;
  uint64_t virtual_address_end;
  uint64_t target_address;
} map_info[] = {
    // (1024mb) - virtual 4k pages
    {
        0x00000000,
        0x3FFFFFFF,
        0x0000000000000000ull,
    },
    // (1024mb) - virtual 64k pages (cont)
    {
        0x40000000,
        0x7EFFFFFF,
        0x0000000040000000ull,
    },
    //   (16mb) - GPU writeback + 15mb of XPS?
    {
        0x7F000000,
        0x7FFFFFFF,
        0x0000000100000000ull,
    },
    //  (256mb) - xex 64k pages
    {
        0x80000000,
        0x8FFFFFFF,
        0x0000000080000000ull,
    },
    //  (256mb) - xex 4k pages
    {
        0x90000000,
        0x9FFFFFFF,
        0x0000000080000000ull,
    },
    //  (512mb) - physical 64k pages
    {
        0xA0000000,
        0xBFFFFFFF,
        0x0000000100000000ull,
    },
    //          - physical 16mb pages
    {
        0xC0000000,
        0xDFFFFFFF,
        0x0000000100000000ull,
    },
    //          - physical 4k pages
    {
        0xE0000000,
        0xFFFFFFFF,
        0x0000000100001000ull,
    },
    //          - physical raw
    {
        0x100000000,
        0x11FFFFFFF,
        0x0000000100000000ull,
    },
};
#if REX_PLATFORM_MAC
int Memory::MapViewsMac() {
  assert_true(rex::countof(map_info) == rex::countof(views_.all_views));

  // macOS does not guarantee that a non-MAP_FIXED mmap will honor a requested
  // address. Reserve a contiguous range first, then MAP_FIXED each view within
  // it so the guest layout is stable across runs.
  const size_t total_size =
      static_cast<size_t>(map_info[rex::countof(map_info) - 1].virtual_address_end -
                          map_info[0].virtual_address_start + 1);

  void* reserved_base = mmap(nullptr, total_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (reserved_base == MAP_FAILED) {
    REXSYS_ERROR("MapViewsMac: reserve failed: {}", std::strerror(errno));
    return 1;
  }

  uint8_t* mapping_base = reinterpret_cast<uint8_t*>(reserved_base);
  uint64_t granularity_mask = ~uint64_t(system_allocation_granularity_ - 1);

  for (size_t n = 0; n < rex::countof(map_info); n++) {
    size_t view_size = static_cast<size_t>(map_info[n].virtual_address_end -
                                           map_info[n].virtual_address_start + 1);
    size_t file_offset = static_cast<size_t>(map_info[n].target_address & granularity_mask);
    void* target_address = mapping_base + map_info[n].virtual_address_start;
    void* result = mmap(target_address, view_size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED,
                        mapping_, file_offset);
    if (result == MAP_FAILED || result != target_address) {
      int err = errno;
      REXSYS_ERROR(
          "MapViewsMac: map failed view {} addr 0x{:016X} size 0x{:X} offset 0x{:X} err {} ({})", n,
          reinterpret_cast<uintptr_t>(target_address), view_size, file_offset, err,
          std::strerror(err));
      munmap(reserved_base, total_size);
      for (auto& view : views_.all_views) {
        view = nullptr;
      }
      return 1;
    }
    views_.all_views[n] = reinterpret_cast<uint8_t*>(result);
  }

  return 0;
}
#endif  // REX_PLATFORM_MAC

[[gnu::cold]] int Memory::MapViews(uint8_t* mapping_base) {
  assert_true(rex::countof(map_info) == rex::countof(views_.all_views));
  // 0xE0000000 4 KB offset is emulated via host_address_offset and on the CPU
  // side if system allocation granularity is bigger than 4 KB.
  uint64_t granularity_mask = ~uint64_t(system_allocation_granularity_ - 1);
  for (size_t n = 0; n < rex::countof(map_info); n++) {
    views_.all_views[n] = reinterpret_cast<uint8_t*>(rex::memory::MapFileView(
        mapping_, mapping_base + map_info[n].virtual_address_start,
        map_info[n].virtual_address_end - map_info[n].virtual_address_start + 1,
        rex::memory::PageAccess::kReadWrite, map_info[n].target_address & granularity_mask));
    if (!views_.all_views[n]) {
      // Failed, so bail and try again.
      UnmapViews();
      return 1;
    }
  }
  return 0;
}

void Memory::UnmapViews() {
  for (size_t n = 0; n < rex::countof(views_.all_views); n++) {
    if (views_.all_views[n]) {
      size_t length = map_info[n].virtual_address_end - map_info[n].virtual_address_start + 1;
      rex::memory::UnmapFileView(mapping_, views_.all_views[n], length);
    }
  }
}

void Memory::Reset() {
  heaps_.v00000000.Reset();
  heaps_.v40000000.Reset();
  heaps_.v80000000.Reset();
  heaps_.v90000000.Reset();
  heaps_.physical.Reset();
}

const BaseHeap* Memory::LookupHeap(uint32_t address) const {
  REX_SYS_CENSUS(rex::syscount::kCensusLookupHeap, 1);
  // Port 1487: a look into a table (heap_at_) instead of up to nine compares. No heap: the 16 MB below 0x80000000 and
  // what lies above the 4 KB view of physical memory.
  if (address - 0x7F000000u < 0x01000000u || address >= 0xFFD00000u) return nullptr;
  return heap_at_[address >> 28];
}

BaseHeap* Memory::LookupHeapByType(bool physical, uint32_t page_size) {
  if (physical) {
    if (page_size <= 4096) {
      return &heaps_.vE0000000;
    } else if (page_size <= 64 * 1024) {
      return &heaps_.vA0000000;
    } else {
      return &heaps_.vC0000000;
    }
  } else {
    if (page_size <= 4096) {
      return &heaps_.v00000000;
    } else {
      return &heaps_.v40000000;
    }
  }
}

VirtualHeap* Memory::GetPhysicalHeap() {
  return &heaps_.physical;
}

#if REX_PLATFORM_WIN32 || (REX_PLATFORM_MAC && defined(__aarch64__))  // port 1487: inline elsewhere (xmemory.h)
uint32_t Memory::HostToGuestVirtual(const void* host_address) const {
  size_t virtual_address =
      reinterpret_cast<size_t>(host_address) - reinterpret_cast<size_t>(virtual_membase_);
  uint32_t vE0000000_host_offset = heaps_.vE0000000.host_address_offset();
  size_t vE0000000_host_base = size_t(heaps_.vE0000000.heap_base()) + vE0000000_host_offset;
  if (virtual_address >= vE0000000_host_base &&
      virtual_address <= (vE0000000_host_base + (heaps_.vE0000000.heap_size() - 1))) {
    virtual_address -= vE0000000_host_offset;
  }
  return uint32_t(virtual_address);
}
#endif

uint32_t Memory::HostToGuestVirtualThunk(const void* context, const void* host_address) {
  return reinterpret_cast<const memory::Memory*>(context)->HostToGuestVirtual(host_address);
}

uint32_t Memory::GetPhysicalAddress(uint32_t address) const {
  // Port 1487: what LookupHeap and PhysicalHeap::GetPhysicalAddress came to: the three views of physical memory begin at
  // multiples of its 512 MB, the last one 4 KB in; every other address has no physical heap.
  REX_SYS_CENSUS(rex::syscount::kCensusLookupHeap, 1);
  if (address < 0xA0000000u || address >= 0xFFD00000u) return UINT32_MAX;
  return (address & 0x1FFFFFFFu) + (address >= 0xE0000000u ? 0x1000u : 0u);
}

bool StacksTopDown() { return REXCVAR_GET(memory_stacks_top_down); }  // port 994

// Port 992 (nfsmw-nx, StevensND, 2026-12-26): these three write guest memory from the host (a commit's zeroes, a thread's
// stack and TLS, a kernel object) and left the written pages' store cards as they were (xmemory.h): a page the renderer had
// marked as read stayed "not written since", so a copy it kept of the old bytes was taken for the new ones. Marked after
// the write and behind a store barrier (dmc_crt_cards_after_write says why the order counts; these are rare calls). A mark
// too many costs the renderer one comparison, never a wrong picture: no key.
static void MarkHostWrite(const void* host, size_t size) noexcept {
  std::atomic_thread_fence(std::memory_order_release);
  MarkStoreCardsHost(host, size);
}

// Port 1737 (xmemory.h). A page whose card is zero already, the usual case, costs one load.
static bool ExportWriteCardsOn() noexcept {
  static std::atomic<int8_t> slot{0};
  return ::rex::LatchedFlag(slot, [] { return bool(REXCVAR_GET(memory_export_write_cards)); });
}

void MarkExportWrite(const void* host, size_t length) noexcept {
  if (length && ExportWriteCardsOn()) MarkHostWrite(host, length);
}

void MarkExportWritePhysical(u32 physical_address, size_t length) noexcept {
  if (!length || !ExportWriteCardsOn()) return;
  // (The 0xA0000000 view's cards: the renderer reads a physical page's cards in every view.)
  const u32 physical = physical_address & 0x1FFFFFFFu;
  std::atomic_thread_fence(std::memory_order_release);
  MarkStoreCards(0xA0000000u + physical, u32(std::min<size_t>(length, 0x20000000u - physical)));
}

// nfsmw-nx (2026-12-05, rebase): these host writers mark their store cards, as NFSMW's SDK did (the 287's xmemory.cpp):
// a card left clean over bytes written here would let the renderer keep a stale copy (the 02/12 black rectangle's
// family). Marking more only costs a hash.
void Memory::Zero(uint32_t address, uint32_t size) {
  uint8_t* const p = TranslateVirtual(address);
  std::memset(p, 0, size);
  MarkHostWrite(p, size);
}

void Memory::Fill(uint32_t address, uint32_t size, uint8_t value) {
  uint8_t* const p = TranslateVirtual(address);
  std::memset(p, value, size);
  MarkHostWrite(p, size);
}

void Memory::Copy(uint32_t dest, uint32_t src, uint32_t size) {
  uint8_t* pdest = TranslateVirtual(dest);
  const uint8_t* psrc = TranslateVirtual(src);
  std::memcpy(pdest, psrc, size);
  MarkHostWrite(pdest, size);  // port 992
}

uint32_t Memory::SearchAligned(uint32_t start, uint32_t end, const uint32_t* values,
                               size_t value_count) {
  assert_true(start <= end);
  auto p = TranslateVirtual<const uint32_t*>(start);
  auto pe = TranslateVirtual<const uint32_t*>(end);
  while (p != pe) {
    if (*p == values[0]) {
      const uint32_t* pc = p + 1;
      size_t matched = 1;
      for (size_t n = 1; n < value_count; n++, pc++) {
        if (*pc != values[n]) {
          break;
        }
        matched++;
      }
      if (matched == value_count) {
        return HostToGuestVirtual(p);
      }
    }
    p++;
  }
  return 0;
}

bool Memory::AddVirtualMappedRange(uint32_t virtual_address, uint32_t mask, uint32_t size,
                                   void* context, runtime::MMIOReadCallback read_callback,
                                   runtime::MMIOWriteCallback write_callback) {
  // AllocFixed rejects requests that don't cover whole host pages, so that a
  // guest heap can never widen an mprotect over a neighbouring guest page that
  // shares the host page. An MMIO window has no such neighbours - it owns its
  // entire range - so rounding out to host page bounds is safe here, and it is
  // required because callers describe these windows with mask-style sizes such
  // as 0xFFFF, which is one byte short of 64 KB and therefore never a multiple
  // of the 16 KB host page on Apple Silicon.
  const size_t host_page_size = rex::memory::page_size();
  uint8_t* const range_start = TranslateVirtual(virtual_address);
  uint8_t* const aligned_start = reinterpret_cast<uint8_t*>(
      reinterpret_cast<uintptr_t>(range_start) & ~(uintptr_t(host_page_size) - 1));
  const size_t aligned_length =
      rex::round_up(size_t(range_start - aligned_start) + size, host_page_size);
  if (!rex::memory::AllocFixed(aligned_start, aligned_length, rex::memory::AllocationType::kCommit,
                               rex::memory::PageAccess::kNoAccess)) {
    REXSYS_ERROR("Unable to map range; commit/protect failed");
    return false;
  }
  // The MMIO registration keeps the caller's original size - only the host
  // reservation is rounded.
  return mmio_handler_->RegisterRange(virtual_address, mask, size, context, read_callback,
                                      write_callback);
}

runtime::MMIORange* Memory::LookupVirtualMappedRange(uint32_t virtual_address) {
  return mmio_handler_->LookupRange(virtual_address);
}

#if REX_PLATFORM_SWITCH || REX_PLATFORM_WIN32
#if REX_PLATFORM_SWITCH
extern "C" void* RexGmShadowFor(uint64_t window_address);
#else
// Port 193 (TFU-nx's of 2026-11-11, via S4ep1-nx): the same report on the PC (it was Switch-only). Guest memory is read
// only where the host page is committed and readable, so the report cannot fault itself.
static void* RexGmShadowFor(uint64_t window_address) {
  MEMORY_BASIC_INFORMATION mbi{};
  if (!VirtualQuery(reinterpret_cast<const void*>(window_address), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
      (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE |
      PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY))) {
    return nullptr;
  }
  // A read of 4 bytes may cross into the next page: check that one too.
  const uint64_t end = window_address + 3;
  if ((end & ~uint64_t(0xFFF)) != (window_address & ~uint64_t(0xFFF))) {
    return RexGmShadowFor(end) ? reinterpret_cast<void*>(window_address) : nullptr;
  }
  return reinterpret_cast<void*>(window_address);
}
#endif

namespace {
/*
 * Guest-side report for an unhandled guest access violation.
 *
 * The host crash dump only has host registers and host frames. To find where a bad guest pointer
 * came from, the guest registers of the faulting thread, its guest stack back chain (back chain
 * word at 0(r1), saved LR at back_chain - 8) and the memory the registers point to are needed.
 * Guest memory is read through the shadow alias (RexGmShadowFor), which is always mapped, so the
 * report itself can never fault on a watched or not yet faulted-in page.
 */
bool ReadGuest32(uint8_t* virtual_membase, uint32_t address, uint32_t* out) {
  const auto* p = static_cast<const uint8_t*>(
      RexGmShadowFor(reinterpret_cast<uint64_t>(virtual_membase + address)));
  if (!p) {
    return false;
  }
  uint32_t v;
  std::memcpy(&v, p, sizeof(v));
  *out = rex::byte_swap(v);
  return true;
}

[[gnu::cold]] void DumpGuestWords(uint8_t* virtual_membase, const char* label, uint32_t address, uint32_t words) {
  std::string line;
  for (uint32_t i = 0; i < words; ++i) {
    uint32_t v = 0;
    if (!ReadGuest32(virtual_membase, address + i * 4, &v)) {
      if (i == 0) {
        return;
      }
      break;
    }
    if (i % 8 == 0) {
      if (!line.empty()) {
        REXSYS_ERROR("{}", line);
      }
      line = fmt::format("  {} {:08X}:", label, address + i * 4);
    }
    line += fmt::format(" {:08X}", v);
  }
  if (!line.empty()) {
    REXSYS_ERROR("{}", line);
  }
}

[[gnu::cold]] void DumpGuestCrashContext(uint8_t* virtual_membase) {
  auto* ts = rex::runtime::ThreadState::Get();
  if (!ts || !ts->context()) {
    return;
  }
  const ::PPCContext& c = *ts->context();
  const uint32_t r[32] = {
      c.r0.u32,  c.r1.u32,  c.r2.u32,  c.r3.u32,  c.r4.u32,  c.r5.u32,  c.r6.u32,  c.r7.u32,
      c.r8.u32,  c.r9.u32,  c.r10.u32, c.r11.u32, c.r12.u32, c.r13.u32, c.r14.u32, c.r15.u32,
      c.r16.u32, c.r17.u32, c.r18.u32, c.r19.u32, c.r20.u32, c.r21.u32, c.r22.u32, c.r23.u32,
      c.r24.u32, c.r25.u32, c.r26.u32, c.r27.u32, c.r28.u32, c.r29.u32, c.r30.u32, c.r31.u32};
  REXSYS_ERROR("Guest context (last values stored in PPCContext; may lag host registers):");
  for (int i = 0; i < 32; i += 8) {
    REXSYS_ERROR("  r{:<2}-r{:<2} {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} {:08X}", i,
                 i + 7, r[i], r[i + 1], r[i + 2], r[i + 3], r[i + 4], r[i + 5], r[i + 6],
                 r[i + 7]);
  }
  REXSYS_ERROR("  lr {:08X} ctr {:08X}", static_cast<uint32_t>(c.lr), c.ctr.u32);

  REXSYS_ERROR("Guest stack back chain from r1 (frame, saved LR of the function that owns it):");
  uint32_t sp = r[1];
  for (int i = 0; i < 48 && sp; ++i) {
    uint32_t back = 0, saved_lr = 0;
    if (!ReadGuest32(virtual_membase, sp, &back) || !back || back <= sp) {
      break;
    }
    ReadGuest32(virtual_membase, back - 8, &saved_lr);
    REXSYS_ERROR("  #{:02} sp {:08X} -> caller sp {:08X}, return to {:08X}", i, sp, back,
                 saved_lr);
    sp = back;
  }

  DumpGuestWords(virtual_membase, "stack", r[1], 0x80);
  for (int i = 3; i < 32; ++i) {
    if (r[i] >= 0x10000 && i != 1) {
      DumpGuestWords(virtual_membase, fmt::format("r{:<2}  ", i).c_str(), r[i] & ~3u, 16);
    }
  }
}
}  // namespace
#endif

bool Memory::AccessViolationCallback(std::unique_lock<std::recursive_mutex> global_lock_locked_once,
                                     void* host_address, bool is_write) {
  // Access via physical_membase_ is special, when need to bypass everything
  // (for instance, for a data provider to actually write the data) so only
  // triggering callbacks on virtual memory regions.
  if (reinterpret_cast<size_t>(host_address) < reinterpret_cast<size_t>(virtual_membase_) ||
      reinterpret_cast<size_t>(host_address) >= reinterpret_cast<size_t>(physical_membase_)) {
    return false;
  }
  uint32_t virtual_address = HostToGuestVirtual(host_address);
  BaseHeap* heap = LookupHeap(virtual_address);
  // Access violation callbacks from the guest are triggered when the global
  // critical region mutex is locked once.
  //
  // Will be rounded to physical page boundaries internally, so just pass 1 as
  // the length - guranteed not to cross page boundaries also.
  if (heap && heap->heap_type() == memory::HeapType::kGuestPhysical &&
      static_cast<PhysicalHeap*>(heap)->TriggerCallbacks(std::move(global_lock_locked_once), virtual_address, 1, is_write,
                                                         false)) [[likely]] {
    return true;
  }
  return UnansweredAccess(heap, virtual_address, host_address, is_write);
}

// Port 1507: the rest of it, for a fault that no watch answers, apart and cold (the lock, where it was not taken over, is
// still the caller's): a watched page's first store came through 3.6 KB of recovery and crash lines, with their frame on the
// exception's stack.
[[gnu::cold, gnu::noinline]] bool Memory::UnansweredAccess(BaseHeap* heap, uint32_t virtual_address, void* host_address,
                                                           bool is_write) {
  if (!heap || heap->heap_type() != memory::HeapType::kGuestPhysical) {
    REXSYS_ERROR(
        "Unhandled guest access violation: {} of guest 0x{:08X} (host 0x{:016X}) on thread 0x{:X}",
        is_write ? "write" : "read", virtual_address, reinterpret_cast<uintptr_t>(host_address),
        rex::thread::current_thread_id());
#if REX_PLATFORM_SWITCH || REX_PLATFORM_WIN32  // port 193: the PC too
    DumpGuestCrashContext(virtual_membase_);
#endif
    return false;
  }

  // Recovery path for stale host protection state in physical memory:
  // if guest metadata says the page is writable but host protection is still
  // read-only / no-access, restore write access and resume execution.
  if (is_write) {
    constexpr uint32_t kWriteProtectMask =
        memory::kMemoryProtectWrite | memory::kMemoryProtectWriteCombine;
    uint32_t guest_protect = 0;
    bool allow_write = false;
    if (heap->QueryProtect(virtual_address, &guest_protect) &&
        (guest_protect & kWriteProtectMask)) {
      allow_write = true;
    } else {
      // If write-watch left current protect stale, trust committed allocation
      // metadata first for this alias.
      HeapAllocationInfo guest_info{};
      if (heap->QueryRegionInfo(virtual_address, &guest_info) &&
          (guest_info.state & memory::kMemoryAllocationCommit) &&
          (guest_info.allocation_protect & kWriteProtectMask)) {
        guest_protect = guest_info.protect;
        allow_write = true;
      } else {
        // Alias-aware fallback: consult canonical 0x00000000 physical heap
        // metadata when this alias has stale tracking.
        uint32_t physical_address = GetPhysicalAddress(virtual_address);
        if (physical_address != UINT32_MAX) {
          uint32_t physical_protect = 0;
          if (heaps_.physical.QueryProtect(physical_address, &physical_protect) &&
              (physical_protect & kWriteProtectMask)) {
            guest_protect = physical_protect;
            allow_write = true;
          } else {
            HeapAllocationInfo physical_info{};
            if (heaps_.physical.QueryRegionInfo(physical_address, &physical_info) &&
                (physical_info.state & memory::kMemoryAllocationCommit) &&
                (physical_info.allocation_protect & kWriteProtectMask)) {
              guest_protect = physical_info.protect;
              allow_write = true;
            }
          }
        }
      }
    }
    if (allow_write) {
      size_t host_page_size = rex::memory::page_size();
      uintptr_t page_base =
          reinterpret_cast<uintptr_t>(host_address) & ~(uintptr_t(host_page_size - 1));
      if (rex::memory::Protect(reinterpret_cast<void*>(page_base), host_page_size,
                               rex::memory::PageAccess::kReadWrite, nullptr)) {
        REXSYS_WARN(
            "Recovered stale physical page protection for guest {:08X} (host {:016X}, "
            "guest_protect {:08X})",
            virtual_address, static_cast<uint64_t>(page_base), guest_protect);
        return true;
      }
    }

    uint32_t current_guest_protect = 0;
    heap->QueryProtect(virtual_address, &current_guest_protect);
    uint32_t physical_address = GetPhysicalAddress(virtual_address);
    uint32_t physical_protect = 0;
    if (physical_address != UINT32_MAX) {
      heaps_.physical.QueryProtect(physical_address, &physical_protect);
    }
    REXSYS_ERROR(
        "Unhandled guest physical write fault: guest={:08X} host={:016X} phys={:08X} "
        "guest_protect={:08X} physical_protect={:08X}",
        virtual_address, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(host_address)),
        physical_address, current_guest_protect, physical_protect);
  } else {
    // sasrt-nx (2026-12-03): a read fault in a physical heap that no watch answered logged nothing but the host PC
    // (the console's frames-ahead-1 crash in sub_827866E0, run c1202_fa1): the address, what the heaps say of it, and
    // the guest context, as the virtual heaps' faults have.
    uint32_t current_guest_protect = 0;
    HeapAllocationInfo info{};
    const bool have_info = heap->QueryRegionInfo(virtual_address, &info);
    heap->QueryProtect(virtual_address, &current_guest_protect);
    REXSYS_ERROR(
        "Unhandled guest physical read fault: guest={:08X} host={:016X} phys={:08X} guest_protect={:08X} "
        "region {:08X}+{:X} state {:X} allocation_protect {:X} (info {}) on thread 0x{:X}",
        virtual_address, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(host_address)),
        GetPhysicalAddress(virtual_address), current_guest_protect, info.base_address, info.region_size, info.state,
        info.allocation_protect, have_info ? "yes" : "no", rex::thread::current_thread_id());
  }
#if REX_PLATFORM_SWITCH || REX_PLATFORM_WIN32
  DumpGuestCrashContext(virtual_membase_);
#endif

  return false;
}

bool Memory::AccessViolationCallbackThunk(
    std::unique_lock<std::recursive_mutex> global_lock_locked_once, void* context,
    void* host_address, bool is_write) {
  return reinterpret_cast<memory::Memory*>(context)->AccessViolationCallback(
      std::move(global_lock_locked_once), host_address, is_write);
}

bool Memory::TriggerPhysicalMemoryCallbacks(
    std::unique_lock<std::recursive_mutex> global_lock_locked_once, uint32_t virtual_address,
    uint32_t length, bool is_write, bool unwatch_exact_range, bool unprotect) {
  BaseHeap* heap = LookupHeap(virtual_address);
  if (!heap) {
    return false;
  }
  if (heap->heap_type() == memory::HeapType::kGuestPhysical) {
    auto physical_heap = static_cast<PhysicalHeap*>(heap);
    return physical_heap->TriggerCallbacks(std::move(global_lock_locked_once), virtual_address,
                                           length, is_write, unwatch_exact_range, unprotect);
  }
  return false;
}

void* Memory::RegisterPhysicalMemoryInvalidationCallback(
    PhysicalMemoryInvalidationCallback callback, void* callback_context) {
  auto entry = new std::pair<PhysicalMemoryInvalidationCallback, void*>(callback, callback_context);
  auto lock = global_critical_region_.Acquire();
  physical_memory_invalidation_callbacks_.push_back(entry);
  return entry;
}

void Memory::UnregisterPhysicalMemoryInvalidationCallback(void* callback_handle) {
  auto entry =
      reinterpret_cast<std::pair<PhysicalMemoryInvalidationCallback, void*>*>(callback_handle);
  {
    auto lock = global_critical_region_.Acquire();
    auto it = std::find(physical_memory_invalidation_callbacks_.begin(),
                        physical_memory_invalidation_callbacks_.end(), entry);
    assert_true(it != physical_memory_invalidation_callbacks_.end());
    if (it != physical_memory_invalidation_callbacks_.end()) {
      physical_memory_invalidation_callbacks_.erase(it);
    }
  }
  delete entry;
}

void Memory::EnablePhysicalMemoryAccessCallbacks(uint32_t physical_address, uint32_t length,
                                                 bool enable_invalidation_notifications,
                                                 bool enable_data_providers) {
  heaps_.vA0000000.EnableAccessCallbacks(physical_address, length,
                                         enable_invalidation_notifications, enable_data_providers);
  heaps_.vC0000000.EnableAccessCallbacks(physical_address, length,
                                         enable_invalidation_notifications, enable_data_providers);
  heaps_.vE0000000.EnableAccessCallbacks(physical_address, length,
                                         enable_invalidation_notifications, enable_data_providers);
}

uint32_t Memory::SystemHeapAlloc(uint32_t size, uint32_t alignment, uint32_t system_heap_flags) {
  // TODO(benvanik): lightweight pool.
  bool is_physical = !!(system_heap_flags & memory::kSystemHeapPhysical);
  auto heap = LookupHeapByType(is_physical, 4096);
  uint32_t address;
  if (!heap->AllocSystemHeap(
          size, alignment, memory::kMemoryAllocationReserve | memory::kMemoryAllocationCommit,
          memory::kMemoryProtectRead | memory::kMemoryProtectWrite, false, &address)) {
    return 0;
  }
  Zero(address, size);
  return address;
}

void Memory::SystemHeapFree(uint32_t address, uint32_t* out_region_size) {
  if (!address) {
    return;
  }
  // TODO(benvanik): lightweight pool.
  auto heap = LookupHeap(address);
  heap->Release(address, out_region_size);
}

void Memory::GetHeapsPageStatsSummary(const BaseHeap* const* provided_heaps, size_t heaps_count,
                                      uint32_t& unreserved_pages, uint32_t& reserved_pages,
                                      uint32_t& used_pages, uint32_t& reserved_bytes) {
  // Heap array is fixed after init; page counts are approximate statistics.
  for (size_t i = 0; i < heaps_count; i++) {
    const BaseHeap* heap = provided_heaps[i];
    uint32_t heap_unreserved = heap->unreserved_page_count();
    uint32_t heap_reserved = heap->reserved_page_count();

    unreserved_pages += heap_unreserved;
    reserved_pages += heap_reserved;
    used_pages += ((heap->total_page_count() - heap_unreserved) * heap->page_size()) / 4096;
    reserved_bytes += heap_reserved * heap->page_size();
  }
}

[[gnu::cold]] void Memory::DumpMap() {
  REXSYS_ERROR("==================================================================");
  REXSYS_ERROR("Memory Dump");
  REXSYS_ERROR("==================================================================");
  REXSYS_ERROR("               System Page Size: {0} ({0:08X})", system_page_size_);
  REXSYS_ERROR("  System Allocation Granularity: {0} ({0:08X})", system_allocation_granularity_);
  REXSYS_ERROR("                Virtual Membase: {}", fmt::ptr(virtual_membase_));
  REXSYS_ERROR("               Physical Membase: {}", fmt::ptr(physical_membase_));
  REXSYS_ERROR("");
  REXSYS_ERROR("------------------------------------------------------------------");
  REXSYS_ERROR("Virtual Heaps");
  REXSYS_ERROR("------------------------------------------------------------------");
  REXSYS_ERROR("");
  heaps_.v00000000.DumpMap();
  heaps_.v40000000.DumpMap();
  heaps_.v80000000.DumpMap();
  heaps_.v90000000.DumpMap();
  REXSYS_ERROR("");
  REXSYS_ERROR("------------------------------------------------------------------");
  REXSYS_ERROR("Physical Heaps");
  REXSYS_ERROR("------------------------------------------------------------------");
  REXSYS_ERROR("");
  heaps_.physical.DumpMap();
  heaps_.vA0000000.DumpMap();
  heaps_.vC0000000.DumpMap();
  heaps_.vE0000000.DumpMap();
  REXSYS_ERROR("");
}

[[gnu::cold]] bool Memory::Save(stream::ByteStream* stream) {
  REXSYS_DEBUG("Serializing memory...");
  heaps_.v00000000.Save(stream);
  heaps_.v40000000.Save(stream);
  heaps_.v80000000.Save(stream);
  heaps_.v90000000.Save(stream);
  heaps_.physical.Save(stream);

  return true;
}

[[gnu::cold]] bool Memory::Restore(stream::ByteStream* stream) {
  REXSYS_DEBUG("Restoring memory...");
  heaps_.v00000000.Restore(stream);
  heaps_.v40000000.Restore(stream);
  heaps_.v80000000.Restore(stream);
  heaps_.v90000000.Restore(stream);
  heaps_.physical.Restore(stream);

  return true;
}

//=============================================================================
// Recompiled Code Function Table
//=============================================================================

bool Memory::InitializeFunctionTable(uint32_t code_base, uint32_t code_size, uint32_t image_base,
                                     uint32_t image_size, uint32_t table_base) {
  constexpr uint32_t kThunkReserveSize = runtime::FunctionDispatcher::kThunkReserveSize;
  if (table_base == 0) {
    table_base = image_base + image_size;  // port 690: unless the generator moved it (PPCImageInfo::function_table_base)
  }
  // Game-code idea 56: the whole range the generated code checks (runtime::FunctionDispatcher::DispatchCheckSize).
  uint32_t table_size = runtime::FunctionDispatcher::DispatchCheckSize(code_size) * 2;

  REXSYS_DEBUG(
      "Initializing function table at {:08X}, size {:08X} for code {:08X}-{:08X} "
      "(+{:08X} thunk reserve)",
      table_base, table_size, code_base, code_base + code_size, kThunkReserveSize);

  if (!heaps_.v80000000.AllocFixed(
          table_base, table_size, 0x10000,
          memory::kMemoryAllocationReserve | memory::kMemoryAllocationCommit,
          memory::kMemoryProtectRead | memory::kMemoryProtectWrite)) {
    REXSYS_ERROR("Failed to allocate function table at {:08X}", table_base);
    return false;
  }

  Zero(table_base, table_size);

  std::lock_guard lock(function_tables_mutex_);
  function_tables_.push_back({
      .table_base = table_base,
      .code_base = code_base,
      .code_size = code_size,
      .thunk_reserve = kThunkReserveSize,
  });

  return true;
}

bool Memory::DestroyFunctionTable(uint32_t code_base) {
  uint32_t table_base = 0;
  uint32_t table_size = 0;
  uint32_t logged_code_base = 0;
  uint32_t logged_code_size = 0;
  {
    std::lock_guard lock(function_tables_mutex_);
    auto it = std::find_if(
        function_tables_.begin(), function_tables_.end(),
        [code_base](const FunctionTableEntry& entry) { return entry.code_base == code_base; });
    if (it == function_tables_.end()) {
      return false;
    }
    table_base = it->table_base;
    table_size = runtime::FunctionDispatcher::DispatchCheckSize(it->code_size) * 2;  // game-code idea 56
    logged_code_base = it->code_base;
    logged_code_size = it->code_size;
    function_tables_.erase(it);
  }

  REXSYS_DEBUG("Destroying function table at {:08X}, size {:08X} for code {:08X}-{:08X}",
               table_base, table_size, logged_code_base, logged_code_base + logged_code_size);

  heaps_.v80000000.Release(table_base);
  return true;
}

bool Memory::SetFunction(uint32_t guest_address, PPCFunc* host_function) {
  uint32_t table_address = 0;
  {
    std::lock_guard lock(function_tables_mutex_);
    for (const auto& entry : function_tables_) {
      uint32_t range_end = entry.code_base + entry.code_size + entry.thunk_reserve;
      if (guest_address >= entry.code_base && guest_address < range_end) {
        uint64_t offset = (uint64_t(guest_address) - entry.code_base) * 2;
        table_address = entry.table_base + uint32_t(offset);
        break;
      }
    }
  }
  if (!table_address) {
    return false;
  }
  auto* slot = TranslateVirtual<PPCFunc**>(table_address);
  *slot = host_function;
#if defined(__SWITCH__)
  // blur-nx (2026-11-17, CG-08): the indirect call sites' one-entry caches (tools/indirect_calls.py, section
  // rex_site_cache) may hold the old function: emptied, when any was filled since the last time.
  if (__atomic_load_n(&g_rex_site_cache_dirty, __ATOMIC_RELAXED)) {
    __atomic_store_n(&g_rex_site_cache_dirty, 0, __ATOMIC_RELAXED);
    const uint64_t empty = &rex_site_empty_word ? rex_site_empty_word : 0;
    for (uint64_t* p = __start_rex_site_cache; p < __stop_rex_site_cache; ++p) __atomic_store_n(p, empty, __ATOMIC_RELAXED);
  }
#endif
  return true;
}

bool Memory::HasAnyFunctionTable() const {
  std::lock_guard lock(function_tables_mutex_);
  return !function_tables_.empty();
}

uint32_t Memory::FunctionTableBaseIn(uint32_t address, uint32_t size) const {
  std::lock_guard lock(function_tables_mutex_);
  uint32_t lowest = 0;
  for (const auto& entry : function_tables_) {
    if (entry.table_base >= address && uint64_t(entry.table_base) < uint64_t(address) + size &&
        (!lowest || entry.table_base < lowest)) {
      lowest = entry.table_base;
    }
  }
  return lowest;
}

PPCFunc* Memory::TableFunction(uint32_t guest_address) const {
  uint32_t table_address = 0;
  {
    std::lock_guard lock(function_tables_mutex_);
    for (const auto& entry : function_tables_) {
      uint32_t range_end = entry.code_base + entry.code_size + entry.thunk_reserve;
      if (guest_address >= entry.code_base && guest_address < range_end) {
        table_address = entry.table_base + uint32_t((uint64_t(guest_address) - entry.code_base) * 2);
        break;
      }
    }
  }
  return table_address ? *TranslateVirtual<PPCFunc**>(table_address) : nullptr;
}

rex::memory::PageAccess ToPageAccess(uint32_t protect) {
  bool is_writable =
      (protect & memory::kMemoryProtectWrite) || (protect & memory::kMemoryProtectWriteCombine);

  if ((protect & memory::kMemoryProtectRead) && !is_writable) {
    return rex::memory::PageAccess::kReadOnly;
  } else if ((protect & memory::kMemoryProtectRead) && is_writable) {
    return rex::memory::PageAccess::kReadWrite;
  } else {
    return rex::memory::PageAccess::kNoAccess;
  }
}

// Switch: outside physical memory, what the guest requests as read-only is
// given on the host as read-write. On Horizon there are no read-only pages in
// the guest window: they are unmapped, and every read goes through the
// exception handler (2 us per access). The XEX constants live in such pages,
// and the game code reads them constantly. On a first boot one of
// those emulated reads was also what exposed the resume bug (see
// resume_ctx.h). The game does not write to those pages (it would fault on the
// 360 and on the PC), so dropping the protection does not change its behavior.
// Physical memory stays as it is: there, read-only is the GPU's write watching,
// and it has to fault.
static rex::memory::PageAccess ToHostPageAccess(uint32_t protect, memory::HeapType heap_type) {
  const rex::memory::PageAccess access = ToPageAccess(protect);
#if REX_PLATFORM_SWITCH
  if (access == rex::memory::PageAccess::kReadOnly &&
      heap_type != memory::HeapType::kGuestPhysical) {
    return rex::memory::PageAccess::kReadWrite;
  }
#else
  (void)heap_type;
#endif
  return access;
}

uint32_t FromPageAccess(rex::memory::PageAccess protect) {
  switch (protect) {
    case memory::PageAccess::kNoAccess:
      return memory::kMemoryProtectNoAccess;
    case memory::PageAccess::kReadOnly:
      return memory::kMemoryProtectRead;
    case memory::PageAccess::kReadWrite:
      return memory::kMemoryProtectRead | memory::kMemoryProtectWrite;
    case memory::PageAccess::kExecuteReadOnly:
      // Guest memory cannot be executable - this should never happen :)
      assert_always();
      return memory::kMemoryProtectRead;
    case memory::PageAccess::kExecuteReadWrite:
      // Guest memory cannot be executable - this should never happen :)
      assert_always();
      return memory::kMemoryProtectRead | memory::kMemoryProtectWrite;
  }

  return memory::kMemoryProtectNoAccess;
}

BaseHeap::BaseHeap() : membase_(nullptr), heap_base_(0), heap_size_(0), page_size_(0) {
  for (auto& generation : chunk_access_gen_)
    generation.store(1, std::memory_order_relaxed);  // port 863
}

BaseHeap::~BaseHeap() = default;

REX_IN_PROGRAM std::atomic<uint64_t> g_page_access_generation{1};  // sasrt-nx (2026-11-20, sasrt_rt2_readable_memo): xmemory.h
namespace {
// sasrt-nx (2026-11-22, the base port of sasrt_rt2_readable_memo): g_page_access_generation raised when an operation
// that can take read access starts and again when it returns, its page changes made: a readable answer a query found
// while the operation ran (before its changes, under the heap mutex) carries a value from before the second raise, so
// it goes with it (raised only at the start, such an answer could carry the new value and outlive the change).
//
// Port 863 (watchdogs-nx 2026-12-05; rex/system/access_gen_rule.h): with a heap, the operation raises that heap's
// generation and those of the chunks [first, last] too, at the same two moments. `global` false: the heap's alone (the
// caller already holds a global one around the whole operation).
struct PageAccessChange {
  bool on;
  bool global = true;
  BaseHeap* heap = nullptr;
  uint32_t first = 0, last = 0;
  explicit PageAccessChange(bool raise = true) : on(raise) {
    if (on)
      Raise();
  }
  PageAccessChange(bool raise, BaseHeap* heap_, uint32_t first_, uint32_t last_, bool global_ = true)
      : on(raise), global(global_), heap(heap_), first(first_), last(last_) {
    if (on)
      Raise();
  }
  // Port 2092 (2026-12-29): the heap's and the chunks' first, the process's last. An answer kept by a chunk's generation is asked for again under the
  // process's (draw.cpp, tt_readable_blocks reads that one first): with the process's raised first, one from the operation's middle could be found by the
  // chunk's old number and be kept under the process's new one, and nothing would take it back.
  void Raise() {
    if (heap)
      heap->RaiseAccessGenerations(first, last);
    if (global)
      g_page_access_generation.fetch_add(1, std::memory_order_acq_rel);
  }
  ~PageAccessChange() {
    if (on)
      Raise();
  }
  PageAccessChange(const PageAccessChange &) = delete;
  PageAccessChange &operator=(const PageAccessChange &) = delete;
};

// Port 863: the chunks bytes [address, address + size) of `heap` touch (an address below the heap's base: all of them),
// widened by one page for an operation whose last page is only known as a page count.
inline void AccessChunksOf(const BaseHeap& heap, uint32_t address, uint64_t size, uint32_t* first, uint32_t* last) {
  if (address < heap.heap_base()) {
    *first = 0;
    *last = kAccessGenChunks - 1;
    return;
  }
  AccessGenChunks(uint64_t(address) - heap.heap_base(), size, heap.page_size(), first, last);
}
}  // namespace

#if !REX_PLATFORM_SWITCH  // port 1487: xmemory.h
std::unique_lock<std::recursive_mutex> BaseHeap::AcquireHostPageReconcileLock() const {
  if (page_size_ >= memory_->system_page_size()) {
    return {};
  }
  return rex::thread::global_critical_region::AcquireDirect();
}

bool BaseHeap::SyncHostPageAccess(uint32_t start_page_number, uint32_t end_page_number) {
  const uint32_t host_page_size = memory_->system_page_size();
  if (page_size_ >= host_page_size) {
    return true;
  }

  // The global critical region guards the watch flags read below and must
  // already be held by the caller (AcquireHostPageReconcileLock), acquired
  // ahead of heap_mutex_ so this never inverts against PhysicalHeap.

  // Multiple guest pages may share one host page. Keep the guest page table as
  // the source of truth, then grant the host page the union of the access needed
  // by its committed guest pages. This can't enforce stricter access for one
  // guest page while a neighbor needs broader access, but it keeps neighboring
  // committed pages usable and allows guest protection metadata to stay exact.
  const auto get_host_page_access = [&](uint32_t host_page_number) {
    const uint64_t host_page_start = uint64_t(host_page_number) * host_page_size;
    const uint64_t host_page_end = host_page_start + host_page_size;
    const uint64_t heap_host_start = host_address_offset_;
    const uint64_t heap_host_end = heap_host_start + heap_size_;
    const uint64_t overlap_start = std::max(host_page_start, heap_host_start);
    const uint64_t overlap_end = std::min(host_page_end, heap_host_end);
    if (overlap_start >= overlap_end) {
      return rex::memory::PageAccess::kNoAccess;
    }

    const uint32_t guest_page_start = uint32_t(overlap_start - heap_host_start) >> page_size_shift_;
    const uint32_t guest_page_end = uint32_t(overlap_end - heap_host_start - 1) >> page_size_shift_;

    bool has_read = false;
    bool has_write = false;
    bool has_committed = false;
    for (uint32_t page_number = guest_page_start; page_number <= guest_page_end; ++page_number) {
      const auto& page_entry = page_table_[page_number];
      if (!(page_entry.state & memory::kMemoryAllocationCommit)) {
        continue;
      }
      has_committed = true;
      const rex::memory::PageAccess page_access =
          ToHostPageAccess(page_entry.current_protect, heap_type_);
      if (page_access == rex::memory::PageAccess::kReadWrite) {
        has_read = true;
        has_write = true;
        break;
      }
      if (page_access == rex::memory::PageAccess::kReadOnly) {
        has_read = true;
      }
    }

    rex::memory::PageAccess access;
    // Physical aliases are intentionally left accessible after release unless
    // protect_on_release is enabled because GPU users may still reference them.
    if (!has_committed && heap_type_ == memory::HeapType::kGuestPhysical &&
        !REXCVAR_GET(protect_on_release)) {
      access = rex::memory::PageAccess::kReadWrite;
    } else if (!has_read) {
      access = rex::memory::PageAccess::kNoAccess;
    } else {
      access = has_write ? rex::memory::PageAccess::kReadWrite : rex::memory::PageAccess::kReadOnly;
    }

    // The guest page table is not the whole truth: a physical heap page may
    // also be write-watched for GPU invalidation. EnableAccessCallbacks records
    // that in notify_on_invalidation and skips any page whose bit is already
    // set, so handing write access back here would stop the watch firing
    // permanently. One host page covers several guest pages, so an unrelated
    // operation on a neighbour reaches this code constantly - clamp instead.
    // Leaving the page read-only can only cause a spurious invalidation, which
    // is safe; restoring write access loses invalidations, which is not.
    if (access == rex::memory::PageAccess::kReadWrite && IsHostPageWriteWatched(host_page_number)) {
      access = rex::memory::PageAccess::kReadOnly;
    }
    return access;
  };

  const uint64_t guest_byte_start = uint64_t(start_page_number) << page_size_shift_;
  const uint64_t guest_byte_end = ((uint64_t(end_page_number) + 1) << page_size_shift_) - 1;
  const uint32_t host_page_first =
      uint32_t((guest_byte_start + host_address_offset()) / host_page_size);
  const uint32_t host_page_last =
      uint32_t((guest_byte_end + host_address_offset()) / host_page_size);

  // Coalesce neighbouring host pages that resolve to the same access into one
  // Protect call. A bulk commit spans thousands of host pages and almost always
  // wants a single uniform access for all of them, so protecting page by page
  // would cost thousands of syscalls where one suffices.
  uint8_t* const heap_host_base = membase_ + heap_base_;
  uint32_t run_first_page = host_page_first;
  rex::memory::PageAccess run_access = get_host_page_access(host_page_first);
  const auto flush_run = [&](uint32_t run_last_page) {
    const size_t run_length = (size_t(run_last_page - run_first_page) + 1) * host_page_size;
    uint8_t* const run_pointer = heap_host_base + size_t(run_first_page) * host_page_size;
    if (!rex::memory::Protect(run_pointer, run_length, run_access, nullptr)) {
      REXSYS_ERROR("BaseHeap::SyncHostPageAccess failed for heap {:08X} host pages {}-{}",
                   heap_base_, run_first_page, run_last_page);
      return false;
    }
    return true;
  };

  for (uint32_t host_page = host_page_first + 1; host_page <= host_page_last; ++host_page) {
    const rex::memory::PageAccess access = get_host_page_access(host_page);
    if (access == run_access) {
      continue;
    }
    if (!flush_run(host_page - 1)) {
      return false;
    }
    run_first_page = host_page;
    run_access = access;
  }
  return flush_run(host_page_last);
}
#endif

void BaseHeap::Initialize(memory::Memory* memory, uint8_t* membase, HeapType heap_type,
                          uint32_t heap_base, uint32_t heap_size, uint32_t page_size,
                          uint32_t host_address_offset) {
  memory_ = memory;
  membase_ = membase;
  heap_type_ = heap_type;
  heap_base_ = heap_base;
  heap_size_ = heap_size;
  page_size_ = page_size;
  assert_true(rex::is_pow2(page_size_));
  page_size_shift_ = rex::log2_floor(page_size_);
  host_address_offset_ = host_address_offset;
  page_table_.resize(heap_size / page_size);
  unreserved_page_count_ = uint32_t(page_table_.size());
  RebuildUsedBits();  // port 474
}

// Port 474: the bits from the page table; the bits past its last page are set (never free).
void BaseHeap::RebuildUsedBits() {
  const uint32_t pages = uint32_t(page_table_.size());
  std::vector<uint64_t>& bits = used_bits_.bits;
  bits.assign((size_t(pages) + 63) / 64, 0);
  for (uint32_t i = 0; i < pages; ++i) {
    if (page_table_[i].state) {
      bits[i >> 6] |= 1ull << (i & 63);
    }
  }
  if (pages & 63) {
    bits.back() |= ~0ull << (pages & 63);
  }
  used_bits_.CountOpen();
}

void BaseHeap::Dispose() {
  // Walk table and release all regions.
  for (uint32_t page_number = 0; page_number < page_table_.size(); ++page_number) {
    auto& page_entry = page_table_[page_number];
    if (page_entry.state) {
      rex::memory::DeallocFixed(TranslateRelative(page_number << page_size_shift_), 0,
                                rex::memory::DeallocationType::kRelease);
      page_number += page_entry.region_page_count;
    }
  }
}

[[gnu::cold]] void BaseHeap::DumpMap() {
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);
  REXSYS_ERROR("------------------------------------------------------------------");
  REXSYS_ERROR("Heap: {:08X}-{:08X}", heap_base_, heap_base_ + (heap_size_ - 1));
  REXSYS_ERROR("------------------------------------------------------------------");
  REXSYS_ERROR("            Heap Base: {:08X}", heap_base_);
  REXSYS_ERROR("            Heap Size: {0} ({0:08X})", heap_size_);
  REXSYS_ERROR("            Page Size: {0} ({0:08X})", page_size_);
  REXSYS_ERROR("           Page Count: {}", page_table_.size());
  REXSYS_ERROR("  Host Address Offset: {0} ({0:08X})", host_address_offset_);
  bool is_empty_span = false;
  uint32_t empty_span_start = 0;
  for (uint32_t i = 0; i < uint32_t(page_table_.size()); ++i) {
    auto& page = page_table_[i];
    if (!page.state) {
      if (!is_empty_span) {
        is_empty_span = true;
        empty_span_start = i;
      }
      continue;
    }
    if (is_empty_span) {
      REXSYS_ERROR("  {:08X}-{:08X} {:6d}p {:10d}b unreserved",
                   heap_base_ + (empty_span_start << page_size_shift_),
                   heap_base_ + (i << page_size_shift_), i - empty_span_start,
                   (i - empty_span_start) << page_size_shift_);
      is_empty_span = false;
    }
    const char* state_name = "   ";
    if (page.state & memory::kMemoryAllocationCommit) {
      state_name = "COM";
    } else if (page.state & memory::kMemoryAllocationReserve) {
      state_name = "RES";
    }
    char access_r = (page.current_protect & memory::kMemoryProtectRead) ? 'R' : ' ';
    char access_w = (page.current_protect & memory::kMemoryProtectWrite) ? 'W' : ' ';
    uint32_t region_pages = page.region_page_count;
    REXSYS_ERROR("  {:08X}-{:08X} {:6d}p {:10d}b {} {}{}", heap_base_ + (i << page_size_shift_),
                 heap_base_ + ((i + region_pages) << page_size_shift_), region_pages,
                 region_pages << page_size_shift_, state_name, access_r, access_w);
    i += region_pages - 1;
  }
  if (is_empty_span) {
    REXSYS_ERROR("  {:08X}-{:08X} - {} unreserved pages)",
                 heap_base_ + (empty_span_start << page_size_shift_), heap_base_ + (heap_size_ - 1),
                 page_table_.size() - empty_span_start);
  }
}

uint32_t BaseHeap::GetTotalPageCount() {
  return uint32_t(page_table_.size());
}

uint32_t BaseHeap::GetUnreservedPageCount() {
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);
  uint32_t count = 0;
  bool is_empty_span = false;
  uint32_t empty_span_start = 0;
  uint32_t size = uint32_t(page_table_.size());
  for (uint32_t i = 0; i < size; ++i) {
    auto& page = page_table_[i];
    if (!page.state) {
      if (!is_empty_span) {
        is_empty_span = true;
        empty_span_start = i;
      }
      continue;
    }
    if (is_empty_span) {
      is_empty_span = false;
      count += i - empty_span_start;
    }
    i += page.region_page_count - 1;
  }
  if (is_empty_span) {
    count += size - empty_span_start;
  }
  return count;
}

[[gnu::cold]] bool BaseHeap::Save(stream::ByteStream* stream) {
  REXSYS_DEBUG("Heap {:08X}-{:08X}", heap_base_, heap_base_ + (heap_size_ - 1));

  for (size_t i = 0; i < page_table_.size(); i++) {
    auto& page = page_table_[i];
    stream->Write(page.qword);
    if (!page.state) {
      // Unallocated.
      continue;
    }

    // TODO(DrChat): write compressed with snappy.
    if (page.state & memory::kMemoryAllocationCommit) {
      void* addr = TranslateRelative(i << page_size_shift_);

      memory::PageAccess old_access;
      memory::Protect(addr, page_size_, memory::PageAccess::kReadWrite, &old_access);

      stream->Write(addr, page_size_);

      memory::Protect(addr, page_size_, old_access, nullptr);
    }
  }

  return true;
}

[[gnu::cold]] bool BaseHeap::Restore(stream::ByteStream* stream) {
  const PageAccessChange page_access_change(true, this, 0, kAccessGenChunks - 1);  // sasrt-nx (2026-11-20, sasrt_rt2_readable_memo)
  REXSYS_DEBUG("Heap {:08X}-{:08X}", heap_base_, heap_base_ + (heap_size_ - 1));

  const uint32_t host_page_size = memory_->system_page_size();
  const bool reconcile_host_pages = page_size_ < host_page_size;
  uint32_t writable_host_page = UINT32_MAX;

  // Restore doesn't take heap_mutex_, but SyncHostPageAccess below still needs
  // the global critical region held by its caller.
  auto global_lock = AcquireHostPageReconcileLock();

  for (size_t i = 0; i < page_table_.size(); i++) {
    auto& page = page_table_[i];
    page.qword = stream->Read<uint64_t>();
    if (!page.state) {
      // Unallocated.
      continue;
    }

    memory::PageAccess page_access = memory::PageAccess::kNoAccess;
    if ((page.current_protect & memory::kMemoryProtectRead) &&
        (page.current_protect & memory::kMemoryProtectWrite)) {
      page_access = memory::PageAccess::kReadWrite;
    } else if (page.current_protect & memory::kMemoryProtectRead) {
      page_access = memory::PageAccess::kReadOnly;
    }

    if (!(page.state & memory::kMemoryAllocationCommit)) {
      continue;
    }

    void* addr = TranslateRelative(i << page_size_shift_);
    if (!reconcile_host_pages) {
      // Commit the memory if it isn't already. We do not need to reserve any
      // memory, as the mapping has already taken care of that.
      rex::memory::AllocFixed(addr, page_size_, memory::AllocationType::kCommit,
                              memory::PageAccess::kReadWrite);
      // Read into memory with R/W protection, then restore the saved
      // protection.
      // TODO(DrChat): read compressed with snappy.
      rex::memory::Protect(addr, page_size_, memory::PageAccess::kReadWrite, nullptr);
      stream->Read(addr, page_size_);
      rex::memory::Protect(addr, page_size_, page_access, nullptr);
      continue;
    }

    // Guest pages are smaller than host pages, so a per-guest-page commit is
    // rejected and a per-guest-page protect is misaligned - either way the
    // target would never become writable and the read below would fault or be
    // silently lost. Make the containing host page writable once instead;
    // guest pages are visited in ascending order, so one commit covers the
    // whole run that shares a host page. Real protections are reconciled from
    // the restored page table after the loop.
    const uint32_t host_page =
        uint32_t(((uint64_t(i) << page_size_shift_) + host_address_offset()) / host_page_size);
    if (host_page != writable_host_page) {
      uint8_t* host_page_pointer = membase_ + heap_base_ + size_t(host_page) * host_page_size;
      if (!rex::memory::AllocFixed(host_page_pointer, host_page_size,
                                   memory::AllocationType::kCommit,
                                   memory::PageAccess::kReadWrite)) {
        REXSYS_ERROR("BaseHeap::Restore failed to make host page {} writable", host_page);
        return false;
      }
      writable_host_page = host_page;
    }
    stream->Read(addr, page_size_);
  }

  RebuildUsedBits();  // port 474: the restored table

  if (reconcile_host_pages && !page_table_.empty()) {
    if (!SyncHostPageAccess(0, uint32_t(page_table_.size()) - 1)) {
      return false;
    }
  }

  return true;
}

void BaseHeap::Reset() {
  const PageAccessChange page_access_change(true, this, 0, kAccessGenChunks - 1);  // sasrt-nx (2026-11-20, sasrt_rt2_readable_memo)
  // TODO(DrChat): protect pages.
  std::memset(page_table_.data(), 0, sizeof(PageEntry) * page_table_.size());
  RebuildUsedBits();  // port 474
  // TODO(Triang3l): Remove access callbacks from pages if this is a physical
  // memory heap.
}

bool BaseHeap::Alloc(uint32_t size, uint32_t alignment, uint32_t allocation_type, uint32_t protect,
                     bool top_down, uint32_t* out_address) {
  *out_address = 0;
  size = rex::round_up(size, page_size_);
  alignment = rex::round_up(alignment, page_size_);

  // Reserve address space at the top for thread stacks.
  // 0x3XXXXXXX is for system threads, 0x7XXXXXXX is for title threads.
  const bool guest_virtual = heap_type_ == memory::HeapType::kGuestVirtual;
  const uint32_t heap_virtual_guest_offset = memory::AllocTopMargin(guest_virtual, page_size_);

  uint32_t low_address = heap_base_;
  uint32_t high_address = heap_base_ + (heap_size_ - 1) - heap_virtual_guest_offset;
  if (AllocRange(low_address, high_address, size, alignment, allocation_type, protect, top_down,
                 out_address)) {
    return true;
  }
  // Port 994 (rex/system/alloc_range_rule.h): a second try with most of the margin, only where the first found no room.
  if (!guest_virtual || !size || !REXCVAR_GET(memory_alloc_second_try)) return false;
  const uint32_t second_high =
      heap_base_ + (heap_size_ - 1) - memory::AllocTopMarginSecondTry(guest_virtual, page_size_);
  if (!AllocRange(low_address, second_high, size, alignment, allocation_type, protect, false, out_address)) return false;
  REXSYS_WARN("[alloc] {:#x} bytes given at {:08X}: no room below the part kept for stacks (memory_alloc_second_try)", size,
              *out_address);
  return true;
}

bool BaseHeap::AllocSystemHeap(uint32_t size, uint32_t alignment, uint32_t allocation_type,
                               uint32_t protect, bool top_down, uint32_t* out_address) {
  *out_address = 0;
  size = rex::round_up(size, page_size_);
  alignment = rex::round_up(alignment, page_size_);

  uint32_t low_address = heap_base_;
  if (heap_type_ == memory::HeapType::kGuestVirtual) {
    low_address = heap_base_ + heap_size_ - 0x10000000;
  }
  uint32_t high_address = heap_base_ + (heap_size_ - 1);
  return AllocRange(low_address, high_address, size, alignment, allocation_type, protect, top_down,
                    out_address);
}

// Port 1507 (host code round, 2026-12-27): what AllocFixed and AllocRange both do, once.
bool BaseHeap::HostAlloc(uint32_t start_page_number, uint32_t page_count, uint32_t allocation_type, uint32_t protect) {
  // Reserve is not needed, as we are mapped already.
  if (allocation_type == memory::kMemoryAllocationReserve || page_size_ < memory_->system_page_size()) {
    return true;
  }
  return rex::memory::AllocFixed(TranslateRelative(start_page_number << page_size_shift_), page_count << page_size_shift_,
                                 (allocation_type & memory::kMemoryAllocationCommit)
                                     ? rex::memory::AllocationType::kCommit
                                     : rex::memory::AllocationType::kReserve,
                                 ToHostPageAccess(protect, heap_type_)) != nullptr;
}

bool BaseHeap::FinishAlloc(uint32_t start_page_number, uint32_t page_count, uint32_t allocation_type, uint32_t protect) {
  if (!SyncHostPageAccess(start_page_number, start_page_number + page_count - 1)) {
    return false;
  }
  // nfsmw-nx (2026-12-05, rebase; the 287's xmemory.cpp): a region reused or committed again marks its store
  // cards, so no copy made of its old bytes is kept.
  MarkHostWrite(TranslateRelative(start_page_number << page_size_shift_), size_t(page_count) << page_size_shift_);
  if (allocation_type != memory::kMemoryAllocationReserve && REXCVAR_GET(scribble_heap) &&
      (protect & memory::kMemoryProtectWrite)) {
    std::memset(TranslateRelative(start_page_number << page_size_shift_), 0xCD,
                page_count << page_size_shift_);
    MarkHostWrite(TranslateRelative(start_page_number << page_size_shift_),
                  size_t(page_count) << page_size_shift_);  // port 992
  }
  return true;
}

bool BaseHeap::AllocFixed(uint32_t base_address, uint32_t size, uint32_t alignment,
                          uint32_t allocation_type, uint32_t protect) {
  // sasrt-nx (2026-11-20, sasrt_rt2_readable_memo): a commit over pages already committed sets their protection (it
  // can take read access away): the readable answers go when the new one has no read.
  uint32_t access_first = 0, access_last = kAccessGenChunks - 1;
  AccessChunksOf(*this, base_address, size, &access_first, &access_last);  // port 863
  const PageAccessChange page_access_change(!(protect & memory::kMemoryProtectRead), this, access_first, access_last);
  alignment = rex::round_up(alignment, page_size_);
  if (base_address % alignment != 0) {
    if (base_address % page_size_ != 0) {
      REXSYS_ERROR(
          "BaseHeap::AllocFixed invalid base alignment: base={:08X} page_size={:08X} "
          "requested_alignment={:08X} heap={:08X}-{:08X}",
          base_address, page_size_, alignment, heap_base_, heap_base_ + (heap_size_ - 1));
      return false;
    }
    // Fixed allocations can only be guaranteed page-aligned. If callers provide
    // a stricter alignment for an already-fixed address, fall back to page size.
    REXSYS_WARN(
        "BaseHeap::AllocFixed clamping alignment from {:08X} to page size {:08X} for "
        "base={:08X}",
        alignment, page_size_, base_address);
    alignment = page_size_;
  }
  size = rex::align(size, alignment);
  uint32_t page_count = get_page_count(size, page_size_, page_size_shift_);
  uint32_t start_page_number = (base_address - heap_base_) >> page_size_shift_;
  uint32_t end_page_number = start_page_number + page_count - 1;
  if (!memory::FixedPagesFit(start_page_number, page_count, uint32_t(page_table_.size()))) {
    // Port 1295 (2026-12-27; rex/system/alloc_range_rule.h): a range one page too long was given until now, over the
    // host memory behind the page table and the first page behind the heap (a game's NtAllocateVirtualMemory at a base of
    // its own that ends at 0x40001000 or 0x7F010000; an allocation through the 0xE0000000 view with
    // memory_alloc_range_exact = false). Said once by name, so that a game that lived with it is found.
    static std::atomic<bool> said{false};
    if (start_page_number < page_table_.size() && end_page_number == page_table_.size() &&
        !said.exchange(true, std::memory_order_relaxed)) {
      REXSYS_WARN(
          "[alloc] a fixed allocation of {:#x} bytes at {:08X} ends one page past its heap ({:08X}-{:08X}): refused "
          "(given until port 1295, over memory that is not the heap's)",
          size, base_address, heap_base_, heap_base_ + (heap_size_ - 1));
    }
    REXSYS_ERROR("BaseHeap::AllocFixed passed out of range address range");
    return false;
  }

  // Global critical region before heap_mutex_ - see
  // AcquireHostPageReconcileLock for why the order matters.
  auto global_lock = AcquireHostPageReconcileLock();
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);

  // - If we are reserving the entire range requested must not be already
  //   reserved.
  // - If we are committing it's ok for pages within the range to already be
  //   committed.
  // (Port 1692: an allocation that does both, a physical one always, has nothing to look for in them.)
  const bool looks = allocation_type == memory::kMemoryAllocationReserve || allocation_type == memory::kMemoryAllocationCommit;
  for (uint32_t page_number = start_page_number; looks && page_number <= end_page_number; ++page_number) {
    uint32_t state = page_table_[page_number].state;
    if ((allocation_type == memory::kMemoryAllocationReserve) && state) {
      // Already reserved. Port 568 (fnv-nx, CypherNoodle/FNV-NX at e9e53ce): one line per call wrote 1,073 errors in 8 ms
      // at Fallout: New Vegas's start on the console, every one a harmless repeat the caller already reports (its
      // NtAllocateVirtualMemory warning). The failure is unchanged; the line now needs log_noisy.
      REXSYS_NOISY_DEBUG(
          "BaseHeap::AllocFixed attempting to reserve an already reserved "
          "range");
      return false;
    }
    if ((allocation_type == memory::kMemoryAllocationCommit) &&
        !(state & memory::kMemoryAllocationReserve)) {
      // Attempting a commit-only op on an unreserved page.
      // This may be OK.
      REXSYS_WARN("BaseHeap::AllocFixed attempting commit on unreserved page");
      allocation_type |= memory::kMemoryAllocationReserve;
      break;
    }
  }

  // Allocate from host.
  if (!HostAlloc(start_page_number, page_count, allocation_type, protect)) {
    REXSYS_ERROR("BaseHeap::AllocFixed failed to alloc range from host");
    return false;
  }

  // Set page state.
  {
    // Region is based on reservation. (Port 1487: rex/system/page_entry.h, here and in the operations below.)
    const uint32_t state = memory::kMemoryAllocationReserve | allocation_type;
    if (allocation_type & memory::kMemoryAllocationReserve) {
      unreserved_page_count_ -= page_entry::Assign(page_table_.data(), start_page_number, end_page_number, 0,
                                                   page_entry::Word(start_page_number, page_count, protect, protect, state));
    } else {  // (the region stays the one it was reserved in)
      page_entry::Change(page_table_.data(), start_page_number, end_page_number, page_entry::Word(~0u, ~0u, 0, 0, 0),
                         page_entry::Word(0, 0, protect, protect, state));
    }
  }
  rex::memory::page_bits::Mark(used_bits_, start_page_number, end_page_number - start_page_number + 1,
                               true);  // port 474

  return FinishAlloc(start_page_number, page_count, allocation_type, protect);
}

#if REX_PLATFORM_SWITCH
extern "C" char _start;  // the executable's first instruction (exception_handler_switch.cpp uses the same)
#endif

namespace {
// fable2-nx (2026-11-24): a save load crashed 3 s after "BaseHeap::Alloc page count too big for requested range" and
// "failed to find contiguous range" on the game thread, with nothing saying what was asked. The first failures are
// logged with the request, the heap's state and the host call chain (image offsets, for addr2line on the ELF), so the
// caller can be named. At most 24 such lines in a run.
std::atomic<uint32_t> g_alloc_failure_lines{0};

[[gnu::cold]] std::string HostCallChain() {
  std::string out;
#if REX_PLATFORM_SWITCH
  const uint64_t base = reinterpret_cast<uint64_t>(&_start);
  auto frame = reinterpret_cast<uint64_t>(__builtin_frame_address(0));
  for (int i = 0; i < 16 && frame && (frame & 7) == 0; ++i) {
    const uint64_t next = reinterpret_cast<const uint64_t*>(frame)[0];
    const uint64_t ret = reinterpret_cast<const uint64_t*>(frame)[1];
    if (ret < base || ret - base > 0x10000000ull) {
      break;
    }
    out += fmt::format(" +{:x}", ret - base);
    if (next <= frame || next - frame > 0x100000ull) {
      break;
    }
    frame = next;
  }
#endif
  return out;
}
}  // namespace

// Port 1507: AllocRange's failure line and its page scan, apart and cold: a request that found no room, and the way for a
// heap without bits (port 474's kScan cases, heap_used_bitmap off or its verify).
[[gnu::cold, gnu::noinline]] void BaseHeap::LogAllocFailure(const AllocFailure& f) {
  uint32_t free_pages = 0, largest = 0, run = 0;
  {
    std::lock_guard<std::recursive_mutex> lock(heap_mutex_);
    for (const auto& page : page_table_) {
      if (page.state == 0) {
        ++free_pages;
        largest = std::max(largest, ++run);
      } else {
        run = 0;
      }
    }
  }
  uint32_t guest_lr = 0;
  if (auto* ts = rex::runtime::ThreadState::Get(); ts && ts->context()) {
    guest_lr = uint32_t(ts->context()->lr);
  }
  REXSYS_ERROR(
      "[alloc] {}: heap {:08X} (size {:08X}, page {:#x}) asked {:#x} bytes ({} pages) aligned {:#x}, type {:#x}, "
      "{}, range {:08X}-{:08X} (pages {}-{}); free {} pages ({} MB), largest free run {} pages ({} MB); guest lr "
      "{:08X}; host chain{}",
      f.why, heap_base_, heap_size_, page_size_, f.size, f.pages, f.alignment, f.allocation_type,
      f.top_down ? "top down" : "bottom up", f.low_address, f.high_address, f.low_page, f.high_page, free_pages,
      (uint64_t(free_pages) * page_size_) >> 20, largest, (uint64_t(largest) * page_size_) >> 20, guest_lr,
      HostCallChain());
}

// The first page of a free run, UINT_MAX for none.
[[gnu::cold, gnu::noinline]] uint32_t BaseHeap::ScanFreeRun(uint32_t low_page_number, uint32_t high_page_number, uint32_t page_count,
                                                            uint32_t page_scan_stride, bool top_down) const {
  uint32_t start_page_number = UINT_MAX;
  uint32_t end_page_number = UINT_MAX;
  uint32_t max_base_page_number = high_page_number + 1 - page_count;
  if (top_down) {
    max_base_page_number -= max_base_page_number % page_scan_stride;
    for (int64_t base_page_number = max_base_page_number; base_page_number >= low_page_number;
         base_page_number -= page_scan_stride) {
      if (page_table_[base_page_number].state != 0) {
        // Base page not free, skip to next usable page.
        // mk9-nx (2026-10-26; port 56): past the whole region it belongs to, to the highest base whose range ends below
        // the region (every base above it has a range that holds the region's first page, so the stride-by-stride scan
        // ends at the same address): a match load's physical allocations stepped through tens of thousands of used
        // pages each (the worst load frame 880 -> 350 ms on mk9-nx's console).
        const PageEntry& used = page_table_[base_page_number];
        if (used.region_page_count && used.base_address <= base_page_number &&
            base_page_number < int64_t(used.base_address) + used.region_page_count) {
          int64_t next = int64_t(used.base_address) - int64_t(page_count);
          if (next < int64_t(low_page_number)) {
            break;
          }
          next -= next % page_scan_stride;
          base_page_number = next + page_scan_stride;  // cancel out loop logic
        }
        continue;
      }
      // Check requested range to ensure free.
      start_page_number = uint32_t(base_page_number);
      end_page_number = uint32_t(base_page_number) + page_count - 1;
      assert_true(end_page_number < page_table_.size());
      bool any_taken = false;
      for (uint32_t page_number = uint32_t(base_page_number);
           !any_taken && page_number <= end_page_number; ++page_number) {
        bool is_free = page_table_[page_number].state == 0;
        if (!is_free) {
          // At least one page in the range is used, skip to next.
          // We know we'll be starting at least before this page.
          any_taken = true;
          if (page_count > page_number) {
            // Not enough space left to fit entire page range. Breaks outer
            // loop.
            base_page_number = -1;
          } else {
            base_page_number = page_number - page_count;
            base_page_number -= base_page_number % page_scan_stride;
            base_page_number += page_scan_stride;  // cancel out loop logic
          }
          break;
        }
      }
      if (!any_taken) {
        // Found our place.
        break;
      }
      // Retry.
      start_page_number = end_page_number = UINT_MAX;
    }
  } else {
    for (uint32_t base_page_number = low_page_number; base_page_number <= max_base_page_number;
         base_page_number += page_scan_stride) {
      if (page_table_[base_page_number].state != 0) {
        // Base page not free, skip to next usable page.
        // mk9-nx (2026-10-26; port 56): past the whole region it belongs to (every base inside it is used: the same
        // result as stepping a stride at a time).
        const PageEntry& used = page_table_[base_page_number];
        if (used.region_page_count && uint32_t(used.base_address) <= base_page_number &&
            base_page_number < uint32_t(used.base_address) + uint32_t(used.region_page_count)) {
          const uint64_t next = rex::round_up(uint64_t(used.base_address) + used.region_page_count,
                                              uint64_t(page_scan_stride));
          if (next > max_base_page_number) {
            break;
          }
          base_page_number = uint32_t(next) - page_scan_stride;  // cancel out loop logic
        }
        continue;
      }
      // Check requested range to ensure free.
      start_page_number = base_page_number;
      end_page_number = base_page_number + page_count - 1;
      bool any_taken = false;
      for (uint32_t page_number = base_page_number; !any_taken && page_number <= end_page_number;
           ++page_number) {
        bool is_free = page_table_[page_number].state == 0;
        if (!is_free) {
          // At least one page in the range is used, skip to next.
          // We know we'll be starting at least after this page.
          any_taken = true;
          base_page_number = rex::round_up(page_number + 1, page_scan_stride);
          base_page_number -= page_scan_stride;  // cancel out loop logic
          break;
        }
      }
      if (!any_taken) {
        // Found our place.
        break;
      }
      // Retry.
      start_page_number = end_page_number = UINT_MAX;
    }
  }
  return start_page_number;
}

bool BaseHeap::AllocRange(uint32_t low_address, uint32_t high_address, uint32_t size,
                          uint32_t alignment, uint32_t allocation_type, uint32_t protect,
                          bool top_down, uint32_t* out_address) {
  *out_address = 0;
  // fable2-nx (2026-11-24): see HostCallChain.
  auto log_failure = [&](const char* why, uint32_t pages, uint32_t low_page, uint32_t high_page) {
    if (g_alloc_failure_lines.fetch_add(1, std::memory_order_relaxed) < 24) {
      LogAllocFailure({why, pages, low_page, high_page, low_address, high_address, size, alignment, allocation_type, top_down});
    }
  };

  alignment = rex::round_up(alignment, page_size_);
  uint32_t page_count = get_page_count(size, page_size_, page_size_shift_);
  // Port 554 (memory_alloc_range_exact): the pages from one place (rex/system/alloc_range_rule.h); off, the old form.
  static std::atomic<int8_t> range_exact_latch{0};
  const bool range_exact =
      ::rex::LatchedFlag(range_exact_latch, [] { return bool(REXCVAR_GET(memory_alloc_range_exact)); });
  const memory::AllocRangePages range =
      memory::AllocRangePagesOf(heap_base_, heap_size_, page_size_shift_, uint32_t(page_table_.size()), low_address,
                                high_address, alignment, range_exact);
  low_address = range.low_address;
  high_address = range.high_address;
  if (!range.ok) {
    REXSYS_ERROR("BaseHeap::Alloc invalid requested {}", range.why ? range.why : "range");
    return false;
  }
  uint32_t low_page_number = range.low_page;
  uint32_t high_page_number = range.high_page;

  uint32_t available_page_count = high_page_number - low_page_number + 1;
  if (!page_count || page_count > available_page_count) {
    REXSYS_ERROR("BaseHeap::Alloc page count too big for requested range");
    log_failure("page count too big", page_count, low_page_number, high_page_number);
    return false;
  }

  // Global critical region before heap_mutex_ - see
  // AcquireHostPageReconcileLock for why the order matters.
  auto global_lock = AcquireHostPageReconcileLock();
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);

  // Find a free page range.
  // The base page must match the requested alignment, so we first scan for
  // a free aligned page and only then check for continuous free pages.
  // TODO(benvanik): optimized searching (free list buckets, bitmap, etc).
  uint32_t start_page_number = UINT_MAX;
  uint32_t end_page_number = UINT_MAX;
  uint32_t page_scan_stride = alignment >> page_size_shift_;
  // Port 474 (heap_used_bitmap): the bit search, the same pages as the scan below, which stays for a low page off the
  // stride (page_bits::kScan), a stride of 0, bits that do not cover the table, the key off, and the verify key.
  static std::atomic<int8_t> bits_latch{0}, bits_verify_latch{0}, skip_runs_latch{0};
  const bool by_bits = page_scan_stride != 0 && uint64_t(used_bits_.bits.size()) * 64 >= page_table_.size() &&
                       ::rex::LatchedFlag(bits_latch, [] { return bool(REXCVAR_GET(heap_used_bitmap)); });
  const uint32_t bits_start =
      by_bits ? rex::memory::page_bits::FindFreeRun(
                    used_bits_, low_page_number, high_page_number, page_count, page_scan_stride, top_down,
                    ::rex::LatchedFlag(skip_runs_latch, [] { return bool(REXCVAR_GET(heap_used_bitmap_skip_runs)); }))
              : rex::memory::page_bits::kScan;
  const bool bits_verify = bits_start != rex::memory::page_bits::kScan &&
                           ::rex::LatchedFlag(bits_verify_latch, [] { return bool(REXCVAR_GET(heap_used_bitmap_verify)); });
  if (bits_start != rex::memory::page_bits::kScan && !bits_verify) {
    if (bits_start != rex::memory::page_bits::kNone) {
      start_page_number = bits_start;
      end_page_number = bits_start + page_count - 1;
    }
  } else {
  start_page_number = ScanFreeRun(low_page_number, high_page_number, page_count, page_scan_stride, top_down);
  end_page_number = start_page_number == UINT_MAX ? UINT_MAX : start_page_number + page_count - 1;
  if (bits_verify) {  // port 474: heap_used_bitmap_verify
    const uint32_t scan_start = start_page_number == UINT_MAX ? rex::memory::page_bits::kNone : start_page_number;
    static std::atomic<uint32_t> differences{0};
    if (scan_start != bits_start && differences.fetch_add(1, std::memory_order_relaxed) < 16) {
      REXSYS_ERROR("[alloc] heap_used_bitmap_verify: heap {:08X} pages {}-{}, {} pages, stride {}, {}: the scan found "
                   "{:#x}, the bits {:#x} (the scan's is used)",
                   heap_base_, low_page_number, high_page_number, page_count, page_scan_stride,
                   top_down ? "top down" : "bottom up", scan_start, bits_start);
    }
  }
  }  // port 474: the scan
  if (start_page_number == UINT_MAX || end_page_number == UINT_MAX) {
    // Out of memory.
    REXSYS_ERROR("BaseHeap::Alloc failed to find contiguous range");
    log_failure("no contiguous range", page_count, low_page_number, high_page_number);
    assert_always("Heap exhausted!");
    return false;
  }

  // Allocate from host.
  if (!HostAlloc(start_page_number, page_count, allocation_type, protect)) {
    REXSYS_ERROR("BaseHeap::Alloc failed to alloc range from host");
    return false;
  }

  // Set page state.
  unreserved_page_count_ -=
      page_entry::Assign(page_table_.data(), start_page_number, end_page_number, 0,
                         page_entry::Word(start_page_number, page_count, protect, protect,
                                          memory::kMemoryAllocationReserve | allocation_type));
  rex::memory::page_bits::Mark(used_bits_, start_page_number, page_count, true);  // port 474

  if (!FinishAlloc(start_page_number, page_count, allocation_type, protect)) {
    return false;
  }

  *out_address = heap_base_ + (start_page_number << page_size_shift_);
  return true;
}

bool BaseHeap::Decommit(uint32_t address, uint32_t size) {
  uint32_t access_first = 0, access_last = kAccessGenChunks - 1;
  AccessChunksOf(*this, address, size, &access_first, &access_last);  // port 863
  const PageAccessChange page_access_change(true, this, access_first, access_last);  // sasrt-nx (2026-11-20, sasrt_rt2_readable_memo)
  uint32_t page_count = get_page_count(size, page_size_, page_size_shift_);
  uint32_t start_page_number = (address - heap_base_) >> page_size_shift_;
  uint32_t end_page_number = start_page_number + page_count - 1;
  start_page_number = std::min(uint32_t(page_table_.size()) - 1, start_page_number);
  end_page_number = std::min(uint32_t(page_table_.size()) - 1, end_page_number);
  // nfsmw-nx (2026-12-05, rebase; the 287's xmemory.cpp): the decommitted pages' store cards.
  if (size && end_page_number >= start_page_number) {
    RexStoreCardsMarkHost(TranslateRelative(start_page_number << page_size_shift_),
                          (size_t(end_page_number) - start_page_number + 1) << page_size_shift_);
  }

  // Global critical region before heap_mutex_ - see
  // AcquireHostPageReconcileLock for why the order matters.
  auto global_lock = AcquireHostPageReconcileLock();
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);

  // Release from host.
  // TODO(benvanik): find a way to actually decommit memory;
  //     mapped memory cannot be decommitted.
  /*BOOL result =
      VirtualFree(TranslateRelative(start_page_number << page_size_shift_),
                  page_count << page_size_shift_, MEM_DECOMMIT);
  if (!result) {
    PLOGW("BaseHeap::Decommit failed due to host VirtualFree failure");
    return false;
  }*/

  // Perform table change.
  page_entry::Change(page_table_.data(), start_page_number, end_page_number,
                     ~page_entry::Word(0, 0, 0, 0, memory::kMemoryAllocationCommit), 0);

  if (!SyncHostPageAccess(start_page_number, end_page_number)) {
    return false;
  }

  return true;
}

bool BaseHeap::Release(uint32_t base_address, uint32_t* out_region_size) {
  const PageAccessChange page_access_change;  // sasrt-nx (2026-11-20, sasrt_rt2_readable_memo)
  // Global critical region before heap_mutex_ - see
  // AcquireHostPageReconcileLock for why the order matters.
  auto global_lock = AcquireHostPageReconcileLock();
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);

  // Given address must be a region base address.
  uint32_t base_page_number = (base_address - heap_base_) >> page_size_shift_;
  if (base_page_number >= page_table_.size()) {  // port 1295 (MmDeleteKernelStack names the heap itself, the game the address)
    REXSYS_ERROR("BaseHeap::Release failed due to out-of-bounds base address {:08X}", base_address);
    return false;
  }
  auto base_page_entry = page_table_[base_page_number];
  // (A heap's first page freed twice passed as a region of no pages: the table was cleared from it on for 2^32 entries.)
  if (!page_entry::StartsRegion(base_page_entry, base_page_number)) {
    REXSYS_ERROR("BaseHeap::Release failed because address is not a region start");
    return false;
  }

  if (heap_base_ == 0x00000000 && base_page_number == 0) {
    REXSYS_ERROR("BaseHeap::Release: Attempt to free 0!");
    return false;
  }

  // Port 863: the region's chunks only (its size is known here, under the heap's lock: the heap's and the chunks'
  // generations rise now and before the lock goes, the global one around the whole call above).
  uint32_t access_first = 0, access_last = kAccessGenChunks - 1;
  AccessGenChunks(uint64_t(base_page_number) << page_size_shift_,
                  uint64_t(base_page_entry.region_page_count) << page_size_shift_, 0, &access_first, &access_last);
  const PageAccessChange chunk_access_change(true, this, access_first, access_last, false);
  // nfsmw-nx (2026-12-05, rebase; the 287's xmemory.cpp): the released region's store cards.
  RexStoreCardsMarkHost(TranslateRelative(base_page_number << page_size_shift_),
                        size_t(base_page_entry.region_page_count) << page_size_shift_);
  if (out_region_size) {
    *out_region_size = (base_page_entry.region_page_count << page_size_shift_);
  }

  // Release from host not needed as mapping reserves the range for us.
  // TODO(benvanik): protect with NOACCESS?
  /*BOOL result = VirtualFree(
      TranslateRelative(base_page_number << page_size_shift_), 0, MEM_RELEASE);
  if (!result) {
    PLOGE("BaseHeap::Release failed due to host VirtualFree failure");
    return false;
  }*/
  // Instead, we just protect it, if we can.
  if (page_size_ == rex::memory::page_size() ||
      ((base_page_entry.region_page_count << page_size_shift_) % rex::memory::page_size() == 0 &&
       ((base_page_number << page_size_shift_) % rex::memory::page_size() == 0))) {
    // TODO(benvanik): figure out why games are using memory after releasing
    // it. It's possible this is some virtual/physical stuff where the GPU
    // still can access it.
    if (REXCVAR_GET(protect_on_release)) {
      if (!rex::memory::Protect(TranslateRelative(base_page_number << page_size_shift_),
                                base_page_entry.region_page_count << page_size_shift_,
                                rex::memory::PageAccess::kNoAccess, nullptr)) {
        REXSYS_WARN("BaseHeap::Release failed due to host VirtualProtect failure");
      }
    }
  }

  // Perform table change.
  uint32_t end_page_number = base_page_number + base_page_entry.region_page_count - 1;
  if (base_page_number <= end_page_number) {
    std::fill_n(&page_table_[base_page_number].qword, end_page_number - base_page_number + 1, uint64_t(0));
    unreserved_page_count_ += end_page_number - base_page_number + 1;
  }
  rex::memory::page_bits::Mark(used_bits_, base_page_number, end_page_number - base_page_number + 1,
                               false);  // port 474

  if (!SyncHostPageAccess(base_page_number, end_page_number)) {
    return false;
  }

  return true;
}

bool BaseHeap::Protect(uint32_t address, uint32_t size, uint32_t protect, uint32_t* old_protect) {
  uint32_t access_first = 0, access_last = kAccessGenChunks - 1;
  AccessChunksOf(*this, address, size, &access_first, &access_last);  // port 863
  const PageAccessChange page_access_change(true, this, access_first, access_last);  // sasrt-nx (2026-11-20, sasrt_rt2_readable_memo)
  if (!size) {
    REXSYS_ERROR("BaseHeap::Protect failed due to zero size");
    return false;
  }

  // From the VirtualProtect MSDN page:
  //
  // "The region of affected pages includes all pages containing one or more
  //  bytes in the range from the lpAddress parameter to (lpAddress+dwSize).
  //  This means that a 2-byte range straddling a page boundary causes the
  //  protection attributes of both pages to be changed."
  //
  // "The access protection value can be set only on committed pages. If the
  //  state of any page in the specified region is not committed, the function
  //  fails and returns without modifying the access protection of any pages in
  //  the specified region."

  uint32_t start_page_number = (address - heap_base_) >> page_size_shift_;
  if (start_page_number >= page_table_.size()) {
    REXSYS_ERROR("BaseHeap::Protect failed due to out-of-bounds base address {:08X}", address);
    return false;
  }
  uint32_t end_page_number =
      uint32_t((uint64_t(address) + size - 1 - heap_base_) >> page_size_shift_);
  if (end_page_number >= page_table_.size()) {
    REXSYS_ERROR(
        "BaseHeap::Protect failed due to out-of-bounds range ({:08X} bytes "
        "from {:08x})",
        size, address);
    return false;
  }

  // Global critical region before heap_mutex_ - see
  // AcquireHostPageReconcileLock for why the order matters.
  auto global_lock = AcquireHostPageReconcileLock();
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);

  // Ensure all pages are in the same reserved region and all are committed.
  switch (page_entry::FindOther(page_table_.data(), start_page_number, end_page_number, memory::kMemoryAllocationCommit)) {
    [[likely]] case page_entry::Differs::kNot:
      break;
    case page_entry::Differs::kRegion:
      REXSYS_ERROR("BaseHeap::Protect failed due to request spanning regions");
      return false;
    case page_entry::Differs::kState:
      REXSYS_ERROR("BaseHeap::Protect failed due to uncommitted page");
      return false;
  }

  // Change host protection directly when guest pages are at least as large as
  // host pages. Smaller guest pages are reconciled after the page table update.
  if (page_size_ >= memory_->system_page_size()) {
    const uint32_t page_count = end_page_number - start_page_number + 1;
    memory::PageAccess old_protect_access;
    if (!rex::memory::Protect(TranslateRelative(start_page_number << page_size_shift_),
                              page_count << page_size_shift_, ToHostPageAccess(protect, heap_type_),
                              old_protect ? &old_protect_access : nullptr)) {
      REXSYS_ERROR("BaseHeap::Protect failed due to host VirtualProtect failure");
      return false;
    }

    if (old_protect) {
#if REX_PLATFORM_SWITCH
      // The host permission is no longer the guest's (ToHostPageAccess).
      *old_protect = page_table_[start_page_number].current_protect;
#else
      *old_protect = FromPageAccess(old_protect_access);
#endif
    }
  } else {
    if (old_protect) {
      *old_protect = page_table_[start_page_number].current_protect;
    }
  }

  // Perform table change.
  page_entry::Change(page_table_.data(), start_page_number, end_page_number, ~page_entry::Word(0, 0, 0, ~0u, 0),
                     page_entry::Word(0, 0, 0, protect, 0));

  if (!SyncHostPageAccess(start_page_number, end_page_number)) {
    return false;
  }

  return true;
}

bool BaseHeap::QueryRegionInfo(uint32_t base_address, HeapAllocationInfo* out_info) {
  uint32_t start_page_number = (base_address - heap_base_) >> page_size_shift_;
  if (start_page_number >= page_table_.size()) {  // port 414: >= (one page past the end read past the table)
    REXSYS_ERROR("BaseHeap::QueryRegionInfo base page out of range");
    return false;
  }

  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);

  auto start_page_entry = page_table_[start_page_number];
  out_info->base_address = base_address;
  out_info->allocation_base = 0;
  out_info->allocation_protect = 0;
  out_info->region_size = 0;
  out_info->state = 0;
  out_info->protect = 0;
  if (start_page_entry.state) {
    // Committed/reserved region.
    out_info->allocation_base = heap_base_ + (start_page_entry.base_address << page_size_shift_);
    out_info->allocation_protect = start_page_entry.allocation_protect;
    out_info->allocation_size = start_page_entry.region_page_count << page_size_shift_;
    out_info->state = start_page_entry.state;
    out_info->protect = start_page_entry.current_protect;

    // Scan forward and report the size of the region matching the initial
    // base address's attributes.
    // (Different region or different properties within the region: done.)
    out_info->region_size =
        (page_entry::AlikeUntil(page_table_.data(), start_page_number,
                                start_page_entry.base_address + start_page_entry.region_page_count, start_page_entry.qword,
                                page_entry::Word(~0u, 0, 0, ~0u, ~0u)) -
         start_page_number) * page_size_;
  } else {
    // Free region.
    // (To the first non-free page.)
    out_info->region_size = (page_entry::AlikeUntil(page_table_.data(), start_page_number, uint32_t(page_table_.size()), 0,
                                                    page_entry::Word(0, 0, 0, 0, ~0u)) -
                             start_page_number) * page_size_;
  }
  return true;
}

bool BaseHeap::QuerySize(uint32_t address, uint32_t* out_size) {
  uint32_t page_number = (address - heap_base_) >> page_size_shift_;
  if (page_number >= page_table_.size()) {  // port 414
    REXSYS_ERROR("BaseHeap::QuerySize base page out of range");
    *out_size = 0;
    return false;
  }
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);
  auto page_entry = page_table_[page_number];
  *out_size = (page_entry.region_page_count << page_size_shift_);
  return true;
}

bool BaseHeap::QueryBaseAndSize(uint32_t* in_out_address, uint32_t* out_size) {
  uint32_t page_number = (*in_out_address - heap_base_) >> page_size_shift_;
  if (page_number >= page_table_.size()) {  // port 414
    REXSYS_ERROR("BaseHeap::QuerySize base page out of range");
    *out_size = 0;
    return false;
  }
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);
  auto page_entry = page_table_[page_number];
  *in_out_address = (page_entry.base_address << page_size_shift_);
  *out_size = (page_entry.region_page_count << page_size_shift_);
  return true;
}

bool BaseHeap::QueryProtect(uint32_t address, uint32_t* out_protect) {
  uint32_t page_number = (address - heap_base_) >> page_size_shift_;
  if (page_number >= page_table_.size()) {  // port 414 (sleeping-dogs-nx's bound)
    REXSYS_ERROR("BaseHeap::QueryProtect base page out of range");
    *out_protect = 0;
    return false;
  }
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);
  auto page_entry = page_table_[page_number];
  *out_protect = page_entry.current_protect;
  return true;
}

rex::memory::PageAccess BaseHeap::QueryRangeAccess(uint32_t low_address, uint32_t high_address) {
  if (low_address > high_address || low_address < heap_base_ ||
      (high_address - heap_base_) >= heap_size_) {
    return rex::memory::PageAccess::kNoAccess;
  }
  uint32_t low_page_number = (low_address - heap_base_) >> page_size_shift_;
  uint32_t high_page_number = (high_address - heap_base_) >> page_size_shift_;
  static_assert(memory::kMemoryProtectWriteCombine == memory::kMemoryProtectWrite << 2);
  page_entry::Access access;
  {
    std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);
    access = page_entry::AccessOf(page_table_.data(), low_page_number, high_page_number, memory::kMemoryProtectRead,
                                  memory::kMemoryProtectWrite);
  }
  const auto [all_readable, all_writable] = access;
  if (all_readable && all_writable) {
    return rex::memory::PageAccess::kReadWrite;
  } else if (all_readable) {
    return rex::memory::PageAccess::kReadOnly;
  } else {
    return rex::memory::PageAccess::kNoAccess;
  }
}

VirtualHeap::VirtualHeap() = default;

VirtualHeap::~VirtualHeap() = default;

void VirtualHeap::Initialize(memory::Memory* memory, uint8_t* membase, HeapType heap_type,
                             uint32_t heap_base, uint32_t heap_size, uint32_t page_size) {
  BaseHeap::Initialize(memory, membase, heap_type, heap_base, heap_size, page_size);
}

PhysicalHeap::PhysicalHeap() : parent_heap_(nullptr) {}

PhysicalHeap::~PhysicalHeap() = default;

void PhysicalHeap::Initialize(memory::Memory* memory, uint8_t* membase, HeapType heap_type,
                              uint32_t heap_base, uint32_t heap_size, uint32_t page_size,
                              VirtualHeap* parent_heap) {
  uint32_t host_address_offset;
  if (heap_base >= 0xE0000000 && rex::memory::allocation_granularity() > 0x1000) {
    host_address_offset = 0x1000;
  } else {
    host_address_offset = 0;
  }
  // The header's constant is what the recompiled code and (off Windows) Memory::TranslateVirtual add instead of
  // asking the heap: it must be this heap's offset.
  if (host_address_offset != detail::PhysicalHostOffset(heap_base)) {
    REXSYS_ERROR("Physical heap {:08X}: host address offset {:X}, but PhysicalHostOffset says {:X}", heap_base,
                 host_address_offset, detail::PhysicalHostOffset(heap_base));
    std::abort();
  }

  BaseHeap::Initialize(memory, membase, heap_type, heap_base, heap_size, page_size,
                       host_address_offset);
  parent_heap_ = parent_heap;
  system_page_size_ = uint32_t(rex::memory::page_size());

  system_page_count_ =
      (size_t(heap_size_) + host_address_offset + (system_page_size_ - 1)) / system_page_size_;
  system_page_flags_.resize((system_page_count_ + 63) / 64);
}

bool PhysicalHeap::Alloc(uint32_t size, uint32_t alignment, uint32_t allocation_type,
                         uint32_t protect, bool top_down, uint32_t* out_address) {
  *out_address = 0;

  // Default top-down. Since parent heap is bottom-up this prevents
  // collisions.
  top_down = true;

  // Adjust alignment size our page size differs from the parent.
  size = rex::round_up(size, page_size_);
  alignment = rex::round_up(alignment, page_size_);

  // Global critical region before heap_mutex_ - see
  // AcquireHostPageReconcileLock for why the order matters.
  auto global_lock = AcquireHostPageReconcileLock();
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);

  // Allocate from parent heap (gets our physical address in 0-512mb).
  uint32_t parent_heap_start = GetPhysicalAddress(heap_base_);
  uint32_t parent_heap_end = GetPhysicalAddress(heap_base_ + (heap_size_ - 1));
  uint32_t parent_address;
  if (!parent_heap_->AllocRange(parent_heap_start, parent_heap_end, size, alignment,
                                allocation_type, protect, top_down, &parent_address)) {
    REXSYS_ERROR("PhysicalHeap::Alloc unable to alloc physical memory in parent heap: {} KB, heap {:08X}, alignment {:X}",
                 size >> 10, heap_base_, alignment);  // port 1764 (svr2007-nx)
    return false;
  }

  // Given the address we've reserved in the parent heap, pin that here.
  // Shouldn't be possible for it to be allocated already.
  uint32_t address = heap_base_ + parent_address - parent_heap_start;
  if (!BaseHeap::AllocFixed(address, size, alignment, allocation_type, protect)) {
    REXSYS_ERROR("PhysicalHeap::Alloc unable to pin physical memory in physical heap");
    // TODO(benvanik): don't leak parent memory.
    return false;
  }
  *out_address = address;
  return true;
}

bool PhysicalHeap::AllocFixed(uint32_t base_address, uint32_t size, uint32_t alignment,
                              uint32_t allocation_type, uint32_t protect) {
  // Adjust alignment size our page size differs from the parent.
  size = rex::round_up(size, page_size_);
  alignment = rex::round_up(alignment, page_size_);

  // Global critical region before heap_mutex_ - see
  // AcquireHostPageReconcileLock for why the order matters.
  auto global_lock = AcquireHostPageReconcileLock();
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);

  // Allocate from parent heap (gets our physical address in 0-512mb).
  // NOTE: this can potentially overwrite heap contents if there are already
  // committed pages in the requested physical range.
  // TODO(benvanik): flag for ensure-not-committed?
  uint32_t parent_base_address = GetPhysicalAddress(base_address);
  if (!parent_heap_->AllocFixed(parent_base_address, size, alignment, allocation_type, protect)) {
    REXSYS_ERROR("PhysicalHeap::AllocFixed unable to alloc physical memory in parent heap: {} KB, heap {:08X}, alignment {:X}",
                 size >> 10, heap_base_, alignment);  // port 1764 (svr2007-nx)
    return false;
  }

  // Given the address we've reserved in the parent heap, pin that here.
  // Shouldn't be possible for it to be allocated already.
  uint32_t address = heap_base_ + parent_base_address - GetPhysicalAddress(heap_base_);
  if (!BaseHeap::AllocFixed(address, size, page_size_, allocation_type, protect)) {
    REXSYS_ERROR("PhysicalHeap::Alloc unable to pin physical memory in physical heap");
    // TODO(benvanik): don't leak parent memory.
    return false;
  }

  return true;
}

bool PhysicalHeap::AllocRange(uint32_t low_address, uint32_t high_address, uint32_t size,
                              uint32_t alignment, uint32_t allocation_type, uint32_t protect,
                              bool top_down, uint32_t* out_address) {
  *out_address = 0;

  // Adjust alignment size our page size differs from the parent.
  size = rex::round_up(size, page_size_);
  alignment = rex::round_up(alignment, page_size_);

  // Global critical region before heap_mutex_ - see
  // AcquireHostPageReconcileLock for why the order matters.
  auto global_lock = AcquireHostPageReconcileLock();
  std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);

  // Allocate from parent heap (gets our physical address in 0-512mb).
  low_address = std::max(heap_base_, low_address);
  high_address = std::min(heap_base_ + (heap_size_ - 1), high_address);
  uint32_t parent_low_address = GetPhysicalAddress(low_address);
  uint32_t parent_high_address = GetPhysicalAddress(high_address);
  uint32_t parent_address;
  if (!parent_heap_->AllocRange(parent_low_address, parent_high_address, size, alignment,
                                allocation_type, protect, top_down, &parent_address)) {
    REXSYS_ERROR("PhysicalHeap::AllocRange unable to alloc physical memory in parent heap: {} KB, heap {:08X}, alignment {:X}",
                 size >> 10, heap_base_, alignment);  // port 1764 (svr2007-nx)
    return false;
  }

  // Given the address we've reserved in the parent heap, pin that here.
  // Shouldn't be possible for it to be allocated already.
  uint32_t address = heap_base_ + parent_address - GetPhysicalAddress(heap_base_);
  if (!BaseHeap::AllocFixed(address, size, page_size_, allocation_type, protect)) {
    REXSYS_ERROR("PhysicalHeap::Alloc unable to pin physical memory in physical heap");
    // TODO(benvanik): don't leak parent memory.
    return false;
  }
  *out_address = address;
  return true;
}

bool PhysicalHeap::AllocSystemHeap(uint32_t size, uint32_t alignment, uint32_t allocation_type,
                                   uint32_t protect, bool top_down, uint32_t* out_address) {
  return Alloc(size, alignment, allocation_type, protect, top_down, out_address);
}

bool PhysicalHeap::Decommit(uint32_t address, uint32_t size) {
  // port 724
  static std::atomic<int8_t> one_lock_slot{0};  // port 1178
  const bool one_lock = ::rex::LatchedFlag(one_lock_slot, [] { return bool(REXCVAR_GET(memory_physical_one_lock)); });
  if (one_lock) {
    // The callbacks first, on the range as it still is (they give the global lock up).
    TriggerCallbacks(global_critical_region_.Acquire(), address, size, true, true);
    auto global_lock = AcquireHostPageReconcileLock();
    std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);
    if (!parent_heap_->Decommit(GetPhysicalAddress(address), size)) {
      REXSYS_ERROR("PhysicalHeap::Decommit failed due to parent heap failure");
      return false;
    }
    return BaseHeap::Decommit(address, size);
  }
  auto global_lock = global_critical_region_.Acquire();

  uint32_t parent_address = GetPhysicalAddress(address);
  if (!parent_heap_->Decommit(parent_address, size)) {
    REXSYS_ERROR("PhysicalHeap::Decommit failed due to parent heap failure");
    return false;
  }

  // Not caring about the contents anymore.
  TriggerCallbacks(std::move(global_lock), address, size, true, true);

  return BaseHeap::Decommit(address, size);
}

bool PhysicalHeap::Release(uint32_t base_address, uint32_t* out_region_size) {
  // port 724
  static std::atomic<int8_t> one_lock_slot{0};  // port 1178
  const bool one_lock = ::rex::LatchedFlag(one_lock_slot, [] { return bool(REXCVAR_GET(memory_physical_one_lock)); });
  if (one_lock) {
    // The callbacks first, on the region as it still is (see below for why a release invalidates at all).
    {
      auto callback_lock = global_critical_region_.Acquire();
      uint32_t region_size;
      if (QuerySize(base_address, &region_size)) {
        TriggerCallbacks(std::move(callback_lock), base_address, region_size, true, true);
      }
    }
    auto global_lock = AcquireHostPageReconcileLock();
    std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);
    if (!parent_heap_->Release(GetPhysicalAddress(base_address), out_region_size)) {
      REXSYS_ERROR("PhysicalHeap::Release failed due to parent heap failure");
      return false;
    }
    return BaseHeap::Release(base_address, out_region_size);
  }
  auto global_lock = global_critical_region_.Acquire();

  uint32_t parent_base_address = GetPhysicalAddress(base_address);
  if (!parent_heap_->Release(parent_base_address, out_region_size)) {
    REXSYS_ERROR("PhysicalHeap::Release failed due to parent heap failure");
    return false;
  }

  // Must invalidate here because the range being released may be reused in
  // another mapping of physical memory - but callback flags are set in each
  // heap separately (https://github.com/xenia-project/xenia/issues/1559 -
  // dynamic vertices in 4D5307F2 start screen and menu allocated in 0xA0000000
  // at addresses that overlap intro video textures in 0xE0000000, with the
  // state of the allocator as of February 24th, 2020). If memory is invalidated
  // in Alloc instead, Alloc won't be aware of callbacks enabled in other heaps,
  // thus callback handlers will keep considering this range valid forever.
  uint32_t region_size;
  if (QuerySize(base_address, &region_size)) {
    TriggerCallbacks(std::move(global_lock), base_address, region_size, true, true);
  }

  return BaseHeap::Release(base_address, out_region_size);
}

bool PhysicalHeap::Protect(uint32_t address, uint32_t size, uint32_t protect,
                           uint32_t* old_protect) {
  // port 724
  static std::atomic<int8_t> one_lock_slot{0};  // port 1178
  const bool one_lock = ::rex::LatchedFlag(one_lock_slot, [] { return bool(REXCVAR_GET(memory_physical_one_lock)); });
  if (one_lock) {
    if (protect & memory::kMemoryProtectWrite) {
      TriggerCallbacks(global_critical_region_.Acquire(), address, size, true, true, false);
    }
    auto global_lock = AcquireHostPageReconcileLock();
    std::lock_guard<std::recursive_mutex> heap_lock(heap_mutex_);
    if (!parent_heap_->Protect(GetPhysicalAddress(address), size, protect, old_protect)) {
      REXSYS_ERROR("PhysicalHeap::Protect failed due to parent heap failure");
      return false;
    }
    return BaseHeap::Protect(address, size, protect);
  }
  auto global_lock = global_critical_region_.Acquire();

  // Only invalidate if making writable again, for simplicity - not when simply
  // marking some range as immutable, for instance.
  if (protect & memory::kMemoryProtectWrite) {
    TriggerCallbacks(std::move(global_lock), address, size, true, true, false);
  }

  if (!parent_heap_->Protect(GetPhysicalAddress(address), size, protect, old_protect)) {
    REXSYS_ERROR("PhysicalHeap::Protect failed due to parent heap failure");
    return false;
  }

  return BaseHeap::Protect(address, size, protect);
}

void PhysicalHeap::EnableAccessCallbacks(uint32_t physical_address, uint32_t length,
                                         bool enable_invalidation_notifications,
                                         bool enable_data_providers) {
  // TODO(Triang3l): Implement data providers.
  assert_false(enable_data_providers);
  if (!enable_invalidation_notifications && !enable_data_providers) {
    return;
  }
  uint32_t physical_address_offset = GetPhysicalAddress(heap_base_);
  if (physical_address < physical_address_offset) {
    if (physical_address_offset - physical_address >= length) {
      return;
    }
    length -= physical_address_offset - physical_address;
    physical_address = physical_address_offset;
  }
  uint32_t heap_relative_address = physical_address - physical_address_offset;
  if (heap_relative_address >= heap_size_) {
    return;
  }
  length = std::min(length, heap_size_ - heap_relative_address);
  if (length == 0) {
    return;
  }

  uint32_t system_page_first = (heap_relative_address + host_address_offset()) / system_page_size();
  uint32_t system_page_last =
      (heap_relative_address + length - 1 + host_address_offset()) / system_page_size();
  system_page_last = std::min(system_page_last, system_page_count_ - 1);
  assert_true(system_page_first <= system_page_last);

  // Update callback flags for system pages and make their protection stricter
  // if needed.
  rex::memory::PageAccess protect_access = enable_data_providers
                                               ? rex::memory::PageAccess::kNoAccess
                                               : rex::memory::PageAccess::kReadOnly;
  uint8_t* protect_base = membase_ + heap_base_;
  uint32_t protect_system_page_first = UINT32_MAX;
  auto global_lock = global_critical_region_.Acquire();
  for (uint32_t i = system_page_first; i <= system_page_last; ++i) {
    // Check if need to enable callbacks for the page and raise its protection.
    //
    // If enabling invalidation notifications:
    // - Page writable and not watched for changes yet - protect and enable
    //   invalidation notifications.
    // - Page seen as writable by the guest, but only needs data providers -
    //   just set the bits to enable invalidation notifications (already has
    //   even stricter protection than needed).
    // - Page not writable as requested by the game - don't do anything (need
    //   real access violations here).
    // If enabling data providers:
    // - Page accessible (either read/write or read-only) and didn't need data
    //   providers initially - protect and enable data providers.
    // - Otherwise - do nothing.
    //
    // It's safe not to await data provider completion here before protecting as
    // this never makes protection lighter, so it can't interfere with page
    // faults that await data providers.
    //
    // Enabling data providers doesn't need to be deferred - providers will be
    // polled for the last time without releasing the lock.
    SystemPageFlagsBlock& page_flags_block = system_page_flags_[i >> 6];
    uint64_t page_flags_bit = uint64_t(1) << (i & 63);
    uint32_t guest_page_number =
        rex::sat_sub(i * system_page_size(), host_address_offset()) >> page_size_shift_;
    if (guest_page_number >= page_table_.size()) {
      REXSYS_ERROR("Access callback page OOB: system_page={} guest_page={} offset=0x{:X}", i,
                   guest_page_number, host_address_offset());
      assert_always();
      continue;
    }
    rex::memory::PageAccess current_page_access =
        ToPageAccess(page_table_[guest_page_number].current_protect);
    bool protect_system_page = false;
    // Don't do anything with inaccessible pages - don't protect, don't enable
    // callbacks - because real access violations are needed there. And don't
    // enable invalidation notifications for read-only pages for the same
    // reason.
    if (current_page_access != rex::memory::PageAccess::kNoAccess) {
      // TODO(Triang3l): Enable data providers.
      if (enable_invalidation_notifications) {
        if (current_page_access != rex::memory::PageAccess::kReadOnly &&
            (page_flags_block.notify_on_invalidation & page_flags_bit) == 0) {
          // TODO(Triang3l): Check if data providers are already enabled.
          // If data providers are already enabled for the page, it has even
          // stricter protection.
          protect_system_page = true;
          page_flags_block.notify_on_invalidation |= page_flags_bit;
        }
      }
    }
    if (protect_system_page) {
      if (protect_system_page_first == UINT32_MAX) {
        protect_system_page_first = i;
      }
    } else {
      if (protect_system_page_first != UINT32_MAX) {
        rex::memory::Protect(protect_base + protect_system_page_first * system_page_size(),
                             (i - protect_system_page_first) * system_page_size(), protect_access);
        protect_system_page_first = UINT32_MAX;
      }
    }
  }
  if (protect_system_page_first != UINT32_MAX) {
    rex::memory::Protect(protect_base + protect_system_page_first * system_page_size(),
                         (system_page_last + 1 - protect_system_page_first) * system_page_size(),
                         protect_access);
  }
}

bool PhysicalHeap::TriggerCallbacks(std::unique_lock<std::recursive_mutex> global_lock_locked_once,
                                    uint32_t virtual_address, uint32_t length, bool is_write,
                                    bool unwatch_exact_range, bool unprotect) {
  // TODO(Triang3l): Support read watches.
  assert_true(is_write);
  if (!is_write) {
    return false;
  }

  if (virtual_address < heap_base_) {
    if (heap_base_ - virtual_address >= length) {
      return false;
    }
    length -= heap_base_ - virtual_address;
    virtual_address = heap_base_;
  }
  uint32_t heap_relative_address = virtual_address - heap_base_;
  if (heap_relative_address >= heap_size_) {
    return false;
  }
  length = std::min(length, heap_size_ - heap_relative_address);
  // banjo-nx (2026-10-19): a host write of physical memory (a file read into it, a decommit or release) marks its
  // store cards as a guest store would.
  MarkStoreCards(virtual_address, length);
  if (length == 0) {
    return false;
  }

  uint32_t system_page_first = (heap_relative_address + host_address_offset()) / system_page_size();
  uint32_t system_page_last =
      (heap_relative_address + length - 1 + host_address_offset()) / system_page_size();
  system_page_last = std::min(system_page_last, system_page_count_ - 1);
  assert_true(system_page_first <= system_page_last);
  uint32_t block_index_first = system_page_first >> 6;
  uint32_t block_index_last = system_page_last >> 6;

  // Check if watching any page, whether need to call the callback at all.
  bool any_watched = false;
  for (uint32_t i = block_index_first; i <= block_index_last; ++i) {
    uint64_t block = system_page_flags_[i].notify_on_invalidation;
    if (i == block_index_first) {
      block &= ~((uint64_t(1) << (system_page_first & 63)) - 1);
    }
    if (i == block_index_last && (system_page_last & 63) != 63) {
      block &= (uint64_t(1) << ((system_page_last & 63) + 1)) - 1;
    }
    if (block) {
      any_watched = true;
      break;
    }
  }
  if (!any_watched) {
    return false;
  }

  // Trigger callbacks.
  if (!unprotect) {
    // If not doing anything with protection, no point in unwatching excess
    // pages.
    unwatch_exact_range = true;
  }
  uint32_t physical_address_offset = GetPhysicalAddress(heap_base_);
  uint32_t physical_address_start =
      rex::sat_sub(system_page_first * system_page_size(), host_address_offset()) +
      physical_address_offset;
  uint32_t physical_length =
      std::min(rex::sat_sub(system_page_last * system_page_size() + system_page_size(),
                            host_address_offset()) +
                   physical_address_offset - physical_address_start,
               heap_size_ - (physical_address_start - physical_address_offset));
  uint32_t unwatch_first = 0;
  uint32_t unwatch_last = UINT32_MAX;
  for (auto invalidation_callback : memory_->physical_memory_invalidation_callbacks_) {
    std::pair<uint32_t, uint32_t> callback_unwatch_range =
        invalidation_callback->first(invalidation_callback->second, physical_address_start,
                                     physical_length, unwatch_exact_range);
    if (!unwatch_exact_range) {
      unwatch_first = std::max(unwatch_first, callback_unwatch_range.first);
      unwatch_last = std::min(
          unwatch_last, rex::sat_add(callback_unwatch_range.first,
                                     std::max(callback_unwatch_range.second, uint32_t(1)) - 1));
    }
  }
  if (!unwatch_exact_range) {
    // Always unwatch at least the requested pages.
    unwatch_first = std::min(unwatch_first, physical_address_start);
    unwatch_last = std::max(unwatch_last, physical_address_start + physical_length - 1);
    // Don't unprotect too much if not caring much about the region (limit to
    // 4 MB - somewhat random, but max 1024 iterations of the page loop).
    const uint32_t kMaxUnwatchExcess = 4 * 1024 * 1024;
    unwatch_first = std::max(unwatch_first, physical_address_start & ~(kMaxUnwatchExcess - 1));
    unwatch_last = std::min(
        unwatch_last, (physical_address_start + physical_length - 1) | (kMaxUnwatchExcess - 1));
    // Convert to heap-relative addresses.
    unwatch_first = rex::sat_sub(unwatch_first, physical_address_offset);
    unwatch_last = rex::sat_sub(unwatch_last, physical_address_offset);
    // Clamp to the heap upper bound.
    unwatch_first = std::min(unwatch_first, heap_size_ - 1);
    unwatch_last = std::min(unwatch_last, heap_size_ - 1);
    // Convert to system pages and update the range.
    unwatch_first += host_address_offset();
    unwatch_last += host_address_offset();
    assert_true(unwatch_first <= unwatch_last);
    system_page_first = unwatch_first / system_page_size();
    system_page_last = unwatch_last / system_page_size();
    block_index_first = system_page_first >> 6;
    block_index_last = system_page_last >> 6;
  }

  // Unprotect ranges that need unprotection.
  if (unprotect) {
    uint8_t* protect_base = membase_ + heap_base_;
    uint32_t unprotect_system_page_first = UINT32_MAX;
    for (uint32_t i = system_page_first; i <= system_page_last; ++i) {
      // Check if need to allow writing to this page.
      bool unprotect_page =
          (system_page_flags_[i >> 6].notify_on_invalidation & (uint64_t(1) << (i & 63))) != 0;
      if (unprotect_page) {
        uint32_t guest_page_number =
            rex::sat_sub(i * system_page_size(), host_address_offset()) >> page_size_shift_;
        if (ToPageAccess(page_table_[guest_page_number].current_protect) !=
            rex::memory::PageAccess::kReadWrite) {
          unprotect_page = false;
        }
      }
      if (unprotect_page) {
        if (unprotect_system_page_first == UINT32_MAX) {
          unprotect_system_page_first = i;
        }
      } else {
        if (unprotect_system_page_first != UINT32_MAX) {
          rex::memory::Protect(protect_base + unprotect_system_page_first * system_page_size(),
                               (i - unprotect_system_page_first) * system_page_size(),
                               rex::memory::PageAccess::kReadWrite);
          unprotect_system_page_first = UINT32_MAX;
        }
      }
    }
    if (unprotect_system_page_first != UINT32_MAX) {
      rex::memory::Protect(protect_base + unprotect_system_page_first * system_page_size(),
                           (system_page_last + 1 - unprotect_system_page_first) * system_page_size(),
                           rex::memory::PageAccess::kReadWrite);
    }
  }

  // Mark pages as not write-watched.
  for (uint32_t i = block_index_first; i <= block_index_last; ++i) {
    uint64_t mask = 0;
    if (i == block_index_first) {
      mask |= (uint64_t(1) << (system_page_first & 63)) - 1;
    }
    if (i == block_index_last && (system_page_last & 63) != 63) {
      mask |= ~((uint64_t(1) << ((system_page_last & 63) + 1)) - 1);
    }
    system_page_flags_[i].notify_on_invalidation &= mask;
  }

  return true;
}

#if !REX_PLATFORM_SWITCH  // port 1487: xmemory.h
std::unique_lock<std::recursive_mutex> PhysicalHeap::AcquireHostPageReconcileLock() const {
  auto lock = BaseHeap::AcquireHostPageReconcileLock();
  if (!lock.owns_lock() && parent_heap_ && parent_heap_->page_size() < memory_->system_page_size()) {
    lock = rex::thread::global_critical_region::AcquireDirect();
  }
  return lock;
}

bool PhysicalHeap::IsHostPageWriteWatched(uint32_t host_page_number) const {
  // Indices match EnableAccessCallbacks: both count host pages from
  // membase_ + heap_base_, including host_address_offset.
  if (host_page_number >= system_page_count_) {
    return false;
  }
  return (system_page_flags_[host_page_number >> 6].notify_on_invalidation &
          (uint64_t(1) << (host_page_number & 63))) != 0;
}
#endif

uint32_t PhysicalHeap::GetPhysicalAddress(uint32_t address) const {
  assert_true(address >= heap_base_);
  address -= heap_base_;
  assert_true(address < heap_size_);
  if (heap_base_ >= 0xE0000000) {
    address += 0x1000;
  }
  return address;
}

}  // namespace rex::memory

#if !REX_PLATFORM_SWITCH
// banjo-nx (2026-10-19): the PC diagnostics of the store cards, read and reset (which: 0 physical bytes, 1 other
// bytes, 2 calls).
extern "C" uint64_t RexStoreCardsHostBytes(int which) {
  return rex::memory::g_host_card_bytes[which].exchange(0, std::memory_order_relaxed);
}
#endif

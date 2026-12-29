#pragma once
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

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <rex/hot_data.h>  // port 1493: REX_IN_PROGRAM
#include <rex/memory/utils.h>
#include <rex/platform.h>  // port 655: REX_PLATFORM_SWITCH (the card groups)
#include <rex/ppc/func.h>  // PPCFunc type
#include <rex/system/access_gen_rule.h>  // port 863
#include <rex/system/mmio_handler.h>
#include <rex/system/page_bits.h>  // port 1692: UsedPages
#include <rex/system/page_entry.h>
#include <rex/thread/mutex.h>

namespace rex::stream {
class ByteStream;
}  // namespace rex::stream

namespace rex::memory::detail {

/// Compensates for host allocation granularity coarser than 4KB on the 0xE0
/// physical heap. When the granularity exceeds 0x1000, the backing file maps the
/// 0xE0 heap at a 0x1000-byte offset that the mapping API rounds away (Windows
/// MapViewOfFileEx rounds down to 64KB; macOS arm64 uses 16KB pages), so guest
/// accesses must add it back. This must agree with Memory::MapViews, which only
/// sets host_address_offset when allocation_granularity > 0x1000:
///   - Windows:        64KB granularity  -> offset
///   - macOS arm64:    16KB granularity  -> offset
///   - macOS x86_64:    4KB granularity  -> no offset
///   - Linux (any):     4KB granularity  -> no offset (mmap handles it natively)
constexpr u32 PhysicalHostOffset([[maybe_unused]] u32 guest_addr) noexcept {
#if REX_PLATFORM_WIN32 || (REX_PLATFORM_MAC && defined(__aarch64__))
  return (guest_addr >= 0xE0000000u) ? 0x1000u : 0u;
#else
  return 0u;
#endif
}

/// Port 1487 (host code round, 2026-12-27): the host's page size where it is known when this is compiled: 4 KB on the
/// Switch (core/memory_switch.cpp: page_size() and allocation_granularity() return that constant), the smallest guest
/// page (memory_switch.cpp asserts that they agree). 0 elsewhere: asked at the start.
constexpr u32 FixedHostPageSize() noexcept {
#if REX_PLATFORM_SWITCH
  return 0x1000u;
#else
  return 0u;
#endif
}

}  // namespace rex::memory::detail

namespace rex::memory {

/// Lightweight guest-to-host pointer translation using the memory base.
/// For hooks and kernel code operating with the base pointer directly.
/// Same raw arithmetic as recompiled code; no Memory* or heap lookup needed.
template <typename T = u8*>
inline T GuestPtr(u8* base, u32 guest_address) noexcept {
  return reinterpret_cast<T>(base + guest_address + detail::PhysicalHostOffset(guest_address));
}

class Memory;

// banjo-nx (2026-10-19, CPU proposal 1): the store cards (tools/store_cards.py). A byte per 4 KB guest page at the guest
// address of its page number (the first MB of the guest window, which Memory::Initialize keeps for them): every guest
// store outside the stack zeroes its page's card, and so do the host writers of guest memory (MarkStoreCards: the CRT
// memory hooks, PhysicalHeap::TriggerCallbacks for file reads, decommits and releases). Renut sets the cards of the pages
// it checks to 1 and proves its cached vertex and index copies by them (banjo_renut_store_cards). The guest window's
// base: nullptr before Memory::Initialize. Data of the runtime: code outside it (the app; on Windows the runtime is a
// DLL) passes the guest window's base (Memory::virtual_membase) to MarkStoreCardsAt instead.
REX_IN_PROGRAM extern u8* g_store_cards;  // (port 1493: hidden, no load through the GOT)

// pgr4-nx (2026-12-08, the user's 24.4 ms goal; the card groups): a byte for each 64 cards (one 64-byte card line),
// indexed by the card's offset >> 6 (the cards end at 0xFFFFF: 0x4000 groups). A writer that zeroes a card zeroes its
// group after it, behind a store barrier (the card's zero is visible before the group's); Renut reads a group instead of
// its line's cards (render/draw.cpp, renut_card_groups): non-zero, no card of the line was written since Renut set the
// group back to 1, which it does before it reads and sets the line's cards (a full barrier in between). Zero (written)
// at start: Renut sets a group only after reading its cards.
// Port 655 (the base): the Switch's only. On Windows the runtime is a DLL, whose data the app's code (the generated
// tree's card marks, the hot copies, Renut) cannot name; there every writer marks its card as before and
// renut_card_groups stays off (app/src/cpu/banjo_hot_guest.cpp: g_banjo_card_groups).
#if REX_PLATFORM_SWITCH
extern "C" REX_IN_PROGRAM u8 rex_card_groups[0x4000];

// The groups of cards first..last (card offsets), after the cards' zeros: the barrier, then each group's zero.
inline void MarkCardGroupsAfterCards(u32 first, u32 last) noexcept {
#if defined(__aarch64__)
  __asm__ volatile("dmb ishst" ::: "memory");
#else
  std::atomic_thread_fence(std::memory_order_release);
#endif
  for (u32 g = first >> 6; g <= (last >> 6); ++g) rex_card_groups[g] = 0;
}
#endif  // REX_PLATFORM_SWITCH

inline void MarkStoreCardsAt(u8* cards, u32 guest_address, u32 length) noexcept {
  if (!cards || !length) return;
  const uint64_t end = uint64_t(guest_address) + length - 1;
  const u32 last = end > 0xFFFFFFFFull ? 0xFFFFFu : u32(end >> 12);
  // pgr4-nx (the card groups): a card written only when it is not zero yet (the result is the same zero), and the
  // groups only when one was (a page Renut set back to 1 since): most calls write pages whose cards are zero already.
  bool any = false;
  for (u32 page = guest_address >> 12; page <= last; ++page) {
    if (cards[page]) {
      cards[page] = 0;
      any = true;
    }
  }
#if REX_PLATFORM_SWITCH
  if (any) MarkCardGroupsAfterCards(guest_address >> 12, last);
#else
  (void)any;
#endif
}

#if !REX_PLATFORM_SWITCH
// PC diagnostics (banjo_renut_store_cards_verify): bytes the host writers marked, [0] in the physical views
// (0x7F000000 up), [1] elsewhere; [2] calls. Read and reset by RexStoreCardsHostBytes.
void NoteHostStoreCards(u32 guest_address, u32 length) noexcept;
#endif

inline void MarkStoreCards(u32 guest_address, u32 length) noexcept {
#if !REX_PLATFORM_SWITCH
  NoteHostStoreCards(guest_address, length);
#endif
  MarkStoreCardsAt(g_store_cards, guest_address, length);
}

// The same for a host pointer into the guest window (a hook's argument); anything outside it is left alone.
inline void MarkStoreCardsHost(const void* host, size_t length) noexcept {
  u8* cards = g_store_cards;
  if (!cards || !length) return;
  const uint64_t offset = uint64_t(reinterpret_cast<const u8*>(host) - cards);
  if (offset >= 0x100000000ull) return;
  u32 guest = u32(offset);
  if (detail::PhysicalHostOffset(guest) && guest >= 0xE0001000u) guest -= 0x1000u;
  MarkStoreCards(guest, length > 0xFFFFFFFFull ? 0xFFFFFFFFu : u32(length));  // (counted on the PC)
}

}  // namespace rex::memory

// nfsmw-nx (2026-12-02, rebase): the C interface of NFSMW's own store cards (its SDK's "phase 1",
// rexglue-sdk-sw8/resources/storecards_fase1.md), which the 287's renderer and app (app/nfsmw_render,
// app/src/nfsmw) call, on the base's cards. The format is the same (a byte per 4 KB guest page at its page number, 0 =
// written, 1 = checked; the generated code marks the address it stores to as it is); only the table's place differs
// (NFSMW's: a view of its own; the base's: the first MB of the guest window, g_store_cards).
extern "C" {
inline uint8_t* RexStoreCardsData() { return rex::memory::g_store_cards; }
inline bool RexStoreCardsEnabled() { return rex::memory::g_store_cards != nullptr; }
inline bool RexStoreCardsVerifyEnabled() { return false; }
inline void RexStoreCardsMarkGuest(uint32_t address, size_t size) {
  rex::memory::MarkStoreCards(address, size > 0xFFFFFFFFull ? 0xFFFFFFFFu : uint32_t(size));
}
// The physical offset (0 to 512 MB) of a host pointer, as NFSMW's SDK computed it: the raw physical view (the base maps
// it 4 GB after the guest window, Memory::physical_membase), the guest views 0xA0/0xC0/0xE0 (0xE0's pages are one page
// further on: 0x1000 added back, less the host offset) and 0x7F; UINT32_MAX for anything else.
inline uint32_t RexStoreCardsPhysicalOf(const void* address) {
  uint8_t* cards = rex::memory::g_store_cards;  // the guest window's base
  if (!cards) return UINT32_MAX;
  const uint64_t offset = uint64_t(reinterpret_cast<const uint8_t*>(address) - cards);
  if (offset >= 0x100000000ull) {
    const uint64_t raw = offset - 0x100000000ull;
    return raw < 0x20000000u ? uint32_t(raw) : UINT32_MAX;
  }
  const uint32_t va = uint32_t(offset);
  if (va >= 0xA0000000u) {
    const uint64_t physical =
        (va & 0x1FFFFFFFu) + (va >= 0xE0000000u ? 0x1000u - rex::memory::detail::PhysicalHostOffset(va) : 0u);
    return physical < 0x20000000u ? uint32_t(physical) : UINT32_MAX;
  }
  if (va >= 0x7F000000u && va < 0x80000000u) return va - 0x7F000000u;
  return UINT32_MAX;
}
// A physical write: the 0xA0 view's card, as NFSMW's SDK (its renderer reads the cards of all four views).
inline void RexStoreCardsMarkPhysical(uint32_t address, size_t size) {
  if (address >= 0x20000000u) return;
  const size_t room = 0x20000000u - address;
  rex::memory::MarkStoreCards(0xA0000000u + address, uint32_t(size < room ? size : room));
}
// nfsmw-nx (2026-12-02, the console's black rectangle): a host write, as NFSMW's SDK: the guest window first (the card
// the generated code would mark), else the raw physical view and the other physical views. The first form of this
// left the raw physical view's writes unmarked, and NFSMW's renderer drew stale data.
inline void RexStoreCardsMarkHost(const void* address, size_t size) {
  uint8_t* cards = rex::memory::g_store_cards;
  if (!cards || !size) return;
  const uint64_t va = uint64_t(reinterpret_cast<const uint8_t*>(address) - cards);
  if (va < 0x100000000ull) {
    const uint64_t room = 0x100000000ull - va;
    rex::memory::MarkStoreCards(uint32_t(va), uint32_t(size < room ? size : room));
    return;
  }
  const uint32_t physical = RexStoreCardsPhysicalOf(address);
  if (physical == UINT32_MAX) return;
  RexStoreCardsMarkPhysical(physical, size);
}
#if REX_PLATFORM_SWITCH
inline uint64_t RexStoreCardsHostBytes(int) { return 0; }
#else
uint64_t RexStoreCardsHostBytes(int which);  // xmemory.cpp: the base's PC diagnostics
#endif
inline void RexStoreCardsReportMiss(const void*, size_t) {}
}

namespace rex::memory {

// Port 1737 (memory_export_write_cards, on): a kernel export or CRT hook wrote `length` bytes of guest memory from the host: their
// store cards, AFTER the bytes and behind a store barrier (a card before its bytes can be taken back by the renderer between
// the two). By the pointer the export was given (in the guest window; any other pointer is left alone), or by a physical address:
// Memory::TranslatePhysical's pointers lie outside the window, and MarkStoreCardsHost says nothing about them.
// Every export that fills a buffer calls one of them, or stands in tools/tests/export_cards.txt with the reason (export_cards_test.py asks).
void MarkExportWrite(const void* host, size_t length) noexcept;
void MarkExportWritePhysical(u32 physical_address, size_t length) noexcept;

// Port 994 (memory_stacks_top_down, off): AllocRange's top_down for a guest stack (XThread, the CRT's CreateThread hook,
// MmCreateKernelStack).
bool StacksTopDown();

enum SystemHeapFlag : uint32_t {
  kSystemHeapVirtual = 1 << 0,
  kSystemHeapPhysical = 1 << 1,

  kSystemHeapDefault = kSystemHeapVirtual,
};

enum class HeapType : uint8_t {
  kGuestVirtual,
  kGuestXex,
  kGuestPhysical,
  kHostPhysical,
};

enum MemoryAllocationFlag : uint32_t {
  kMemoryAllocationReserve = 1 << 0,
  kMemoryAllocationCommit = 1 << 1,
};

enum MemoryProtectFlag : uint32_t {
  kMemoryProtectRead = 1 << 0,
  kMemoryProtectWrite = 1 << 1,
  kMemoryProtectNoCache = 1 << 2,
  kMemoryProtectWriteCombine = 1 << 3,

  kMemoryProtectNoAccess = 0,
};

// Equivalent to the Win32 MEMORY_BASIC_INFORMATION struct.
struct HeapAllocationInfo {
  // A pointer to the base address of the region of pages.
  uint32_t base_address;
  // A pointer to the base address of a range of pages allocated by the
  // VirtualAlloc function. The page pointed to by the BaseAddress member is
  // contained within this allocation range.
  uint32_t allocation_base;
  // The memory protection option when the region was initially allocated.
  uint32_t allocation_protect;
  // The size specified when the region was initially allocated, in bytes.
  uint32_t allocation_size;
  // The size of the region beginning at the base address in which all pages
  // have identical attributes, in bytes.
  uint32_t region_size;
  // The state of the pages in the region (commit/free/reserve).
  uint32_t state;
  // The access protection of the pages in the region.
  uint32_t protect;
};

// sasrt-nx (2026-11-20, sasrt_rt2_readable_memo): raised at the start and the end (base port 260) of every heap
// operation that can take read access from a page (Decommit, Release, Protect, Reset, Restore, AllocFixed without
// read access): an answer that a range was readable holds while it is unchanged (the renderer's vertex fills keep
// such answers instead of walking the page table).
REX_IN_PROGRAM extern std::atomic<uint64_t> g_page_access_generation;

// Heap abstraction for page-based allocation.
class BaseHeap {
 public:
  virtual ~BaseHeap();

  // Offset of the heap in relative to membase, without host_address_offset
  // adjustment.
  uint32_t heap_base() const { return heap_base_; }

  // Length of the heap range.
  uint32_t heap_size() const { return heap_size_; }

  // Size of each page within the heap range in bytes.
  uint32_t page_size() const { return page_size_; }

  // Type of specified heap
  HeapType heap_type() const { return heap_type_; }

  // Port 863 (rex/system/access_gen_rule.h): this heap's page-access generation, raised by every operation on the heap
  // that can take read access from a page, and one for each 16 MiB of it (the chunks the operation's pages lie in). The
  // generation an answer "the bytes [lo, hi] of this heap are readable" is kept under: the chunk's when both ends are in
  // one chunk of the heap (*chunk = its number), else the heap's (*chunk = kAccessGenNone). Raised at the start and the
  // end of the operation, as g_page_access_generation is.
  uint64_t page_access_generation() const { return page_access_generation_.load(std::memory_order_acquire); }
  uint64_t access_generation_for(uint32_t lo, uint32_t hi, uint32_t* chunk) const {
    *chunk = kAccessGenNone;
    if (lo >= heap_base_ && hi >= lo && uint64_t(hi) - heap_base_ < heap_size_) {
      *chunk = AccessGenChunkOf(uint64_t(lo) - heap_base_, uint64_t(hi) - heap_base_);
    }
    return *chunk == kAccessGenNone ? page_access_generation()
                                    : chunk_access_gen_[*chunk].load(std::memory_order_acquire);
  }
  void RaiseAccessGenerations(uint32_t first_chunk, uint32_t last_chunk) {
    page_access_generation_.fetch_add(1, std::memory_order_acq_rel);
    for (uint32_t c = first_chunk; c <= last_chunk && c < kAccessGenChunks; ++c)
      chunk_access_gen_[c].fetch_add(1, std::memory_order_acq_rel);
  }

  // Offset added to the virtual addresses to convert them to host addresses
  // (not including membase).
#if REX_PLATFORM_SWITCH
  static constexpr uint32_t host_address_offset() { return 0; }  // port 1487: PhysicalHostOffset (PhysicalHeap::Initialize checks it)
#else
  uint32_t host_address_offset() const { return host_address_offset_; }
#endif

  template <typename T = uint8_t*>
  inline T TranslateRelative(size_t relative_address) const {
    return reinterpret_cast<T>(membase_ + heap_base_ + host_address_offset() + relative_address);
  }

  // Disposes and decommits all memory and clears the page table.
  virtual void Dispose();

  // Dumps information about all allocations within the heap to the log.
  void DumpMap();

  uint32_t GetTotalPageCount();
  uint32_t GetUnreservedPageCount();

  uint32_t total_page_count() const { return uint32_t(page_table_.size()); }
  uint32_t unreserved_page_count() const { return unreserved_page_count_; }
  uint32_t reserved_page_count() const { return total_page_count() - unreserved_page_count(); }

  // Allocates pages with the given properties and allocation strategy.
  // This can reserve and commit the pages as well as set protection modes.
  // This will fail if not enough contiguous pages can be found.
  virtual bool Alloc(uint32_t size, uint32_t alignment, uint32_t allocation_type, uint32_t protect,
                     bool top_down, uint32_t* out_address);

  // Allocates pages at the given address.
  // This can reserve and commit the pages as well as set protection modes.
  // This will fail if the pages are already allocated.
  virtual bool AllocFixed(uint32_t base_address, uint32_t size, uint32_t alignment,
                          uint32_t allocation_type, uint32_t protect);

  // Allocates pages at an address within the given address range.
  // This can reserve and commit the pages as well as set protection modes.
  // This will fail if not enough contiguous pages can be found.
  virtual bool AllocRange(uint32_t low_address, uint32_t high_address, uint32_t size,
                          uint32_t alignment, uint32_t allocation_type, uint32_t protect,
                          bool top_down, uint32_t* out_address);

  // Allocates from the system portion of the heap (top of virtual heaps).
  // Physical heaps delegate to regular Alloc since there is no split.
  virtual bool AllocSystemHeap(uint32_t size, uint32_t alignment, uint32_t allocation_type,
                               uint32_t protect, bool top_down, uint32_t* out_address);

  // Decommits pages in the given range.
  // Partial overlapping pages will also be decommitted.
  virtual bool Decommit(uint32_t address, uint32_t size);

  // Decommits and releases pages in the given range.
  // Partial overlapping pages will also be released.
  virtual bool Release(uint32_t address, uint32_t* out_region_size = nullptr);

  // Modifies the protection mode of pages within the given range.
  virtual bool Protect(uint32_t address, uint32_t size, uint32_t protect,
                       uint32_t* old_protect = nullptr);

  // Queries information about the given region of pages.
  bool QueryRegionInfo(uint32_t base_address, HeapAllocationInfo* out_info);

  // Queries the size of the region containing the given address.
  bool QuerySize(uint32_t address, uint32_t* out_size);

  // Queries the base and size of a region containing the given address.
  bool QueryBaseAndSize(uint32_t* in_out_address, uint32_t* out_size);

  // Queries the current protection mode of the region containing the given
  // address.
  bool QueryProtect(uint32_t address, uint32_t* out_protect);

  // Queries the currently strictest readability and writability for the entire
  // range.
  rex::memory::PageAccess QueryRangeAccess(uint32_t low_address, uint32_t high_address);

  bool Save(stream::ByteStream* stream);
  bool Restore(stream::ByteStream* stream);

  void Reset();

 protected:
  BaseHeap();

#if REX_PLATFORM_SWITCH
  // Port 1487: a host page is never larger than a guest page here (detail::FixedHostPageSize), so there is nothing to
  // reconcile and no lock to take for it: what the three below answer in that case.
  static constexpr bool SyncHostPageAccess(uint32_t, uint32_t) { return true; }
  static std::unique_lock<std::recursive_mutex> AcquireHostPageReconcileLock() { return {}; }
#else
  // Callers must hold the global critical region - see
  // AcquireHostPageReconcileLock.
  bool SyncHostPageAccess(uint32_t start_page_number, uint32_t end_page_number);

  // Acquires the global critical region for operations that will run the host
  // page reconcile pass, which reads watch state guarded by it.
  //
  // It must be taken before heap_mutex_, not partway through: mutex.h requires
  // the global region to be acquired first and held longest, and
  // PhysicalHeap::Decommit/Release/Protect already call down into BaseHeap
  // with it held. Acquiring it inside SyncHostPageAccess instead would give
  // those paths heap_mutex_ -> global while PhysicalHeap has global ->
  // heap_mutex_, which deadlocks.
  //
  // Returns an empty (unlocked) guard when guest pages are at least host page
  // sized, since no reconcile happens then and the lock would be pure cost.
  virtual std::unique_lock<std::recursive_mutex> AcquireHostPageReconcileLock() const;

  // Whether a host page is currently write-watched for guest invalidation.
  // SyncHostPageAccess must not restore write access to such a page: the watch
  // is recorded in a flag that EnableAccessCallbacks checks before re-applying
  // protection, so silently unprotecting here would disable the watch forever.
  // Only PhysicalHeap tracks this; every other heap has no watch state.
  virtual bool IsHostPageWriteWatched(uint32_t host_page_number) const { return false; }
#endif

  void Initialize(memory::Memory* memory, uint8_t* membase, HeapType heap_type, uint32_t heap_base,
                  uint32_t heap_size, uint32_t page_size, uint32_t host_address_offset = 0);

  memory::Memory* memory_;
  uint8_t* membase_;
  HeapType heap_type_;
  uint32_t heap_base_;
  uint32_t heap_size_;
  uint32_t page_size_;
  uint32_t page_size_shift_ = 0;
  uint32_t host_address_offset_;
  uint32_t unreserved_page_count_ = 0;
  rex::thread::global_critical_region global_critical_region_;
  std::recursive_mutex heap_mutex_;
  std::vector<PageEntry> page_table_;
  // Port 474 (heap_used_bitmap): a bit per page of page_table_, set while its state is not 0 (rex/system/page_bits.h),
  // kept wherever a state goes to or from 0 (AllocFixed, AllocRange, Release, Restore, Reset); AllocRange searches it.
  rex::memory::page_bits::UsedPages used_bits_;  // (port 1692: with a row above them)
  void RebuildUsedBits();

  // Port 1507: the steps AllocFixed and AllocRange share, and AllocRange's rare ways (xmemory.cpp).
  bool HostAlloc(uint32_t start_page_number, uint32_t page_count, uint32_t allocation_type, uint32_t protect);
  bool FinishAlloc(uint32_t start_page_number, uint32_t page_count, uint32_t allocation_type, uint32_t protect);
  uint32_t ScanFreeRun(uint32_t low_page_number, uint32_t high_page_number, uint32_t page_count, uint32_t page_scan_stride,
                       bool top_down) const;
  struct AllocFailure {
    const char* why;
    uint32_t pages, low_page, high_page, low_address, high_address, size, alignment, allocation_type;
    bool top_down;
  };
  void LogAllocFailure(const AllocFailure& f);
  std::atomic<uint64_t> page_access_generation_{1};  // port 863
  std::atomic<uint64_t> chunk_access_gen_[kAccessGenChunks];
};

// Normal heap allowing allocations from guest virtual address ranges.
class VirtualHeap : public BaseHeap {
 public:
  VirtualHeap();
  ~VirtualHeap() override;

  // Initializes the heap properties and allocates the page table.
  void Initialize(memory::Memory* memory, uint8_t* membase, HeapType heap_type, uint32_t heap_base,
                  uint32_t heap_size, uint32_t page_size);
};

// A heap for ranges of memory that are mapped to physical ranges.
// Physical ranges are used by the audio and graphics subsystems representing
// hardware wired directly to memory in the console.
//
// The physical heap and the behavior of sharing pages with virtual pages is
// implemented by having a 'parent' heap that is used to perform allocation in
// the guest virtual address space 1:1 with the physical address space.
class PhysicalHeap : public BaseHeap {
 public:
  PhysicalHeap();
  ~PhysicalHeap() override;

  // Initializes the heap properties and allocates the page table.
  void Initialize(memory::Memory* memory, uint8_t* membase, HeapType heap_type, uint32_t heap_base,
                  uint32_t heap_size, uint32_t page_size, VirtualHeap* parent_heap);

  bool Alloc(uint32_t size, uint32_t alignment, uint32_t allocation_type, uint32_t protect,
             bool top_down, uint32_t* out_address) override;
  bool AllocFixed(uint32_t base_address, uint32_t size, uint32_t alignment,
                  uint32_t allocation_type, uint32_t protect) override;
  bool AllocRange(uint32_t low_address, uint32_t high_address, uint32_t size, uint32_t alignment,
                  uint32_t allocation_type, uint32_t protect, bool top_down,
                  uint32_t* out_address) override;
  bool AllocSystemHeap(uint32_t size, uint32_t alignment, uint32_t allocation_type,
                       uint32_t protect, bool top_down, uint32_t* out_address) override;
  bool Decommit(uint32_t address, uint32_t size) override;
  bool Release(uint32_t base_address, uint32_t* out_region_size = nullptr) override;
  bool Protect(uint32_t address, uint32_t size, uint32_t protect,
               uint32_t* old_protect = nullptr) override;

  void EnableAccessCallbacks(uint32_t physical_address, uint32_t length,
                             bool enable_invalidation_notifications, bool enable_data_providers);
  // Returns true if any page in the range was watched.
  bool TriggerCallbacks(std::unique_lock<std::recursive_mutex> global_lock_locked_once,
                        uint32_t virtual_address, uint32_t length, bool is_write,
                        bool unwatch_exact_range, bool unprotect = true);

  uint32_t GetPhysicalAddress(uint32_t address) const;

 protected:
#if !REX_PLATFORM_SWITCH  // port 1487: BaseHeap has the Switch's
  bool IsHostPageWriteWatched(uint32_t host_page_number) const override;

  // Allocation on these heaps delegates to parent_heap_, whose own reconcile
  // pass takes the global critical region. Acquire whenever this heap or its
  // parent will need it, so the ordering holds even for a heap whose own guest
  // pages are large enough to skip reconciling but whose parent's are not.
  std::unique_lock<std::recursive_mutex> AcquireHostPageReconcileLock() const override;
#endif

  uint32_t system_page_size() const {  // port 1487: a constant where it is one, so that no page number takes a division
    return detail::FixedHostPageSize() ? detail::FixedHostPageSize() : system_page_size_;
  }

  VirtualHeap* parent_heap_;

  uint32_t system_page_size_;
  uint32_t system_page_count_;

  struct SystemPageFlagsBlock {
    // Whether writing to each page should result trigger invalidation
    // callbacks.
    uint64_t notify_on_invalidation;
  };
  // Protected by global_critical_region. Flags for each 64 system pages,
  // interleaved as blocks, so bit scan can be used to quickly extract ranges.
  std::vector<SystemPageFlagsBlock> system_page_flags_;
};

// Models the entire guest memory system on the console.
// This exposes interfaces to both virtual and physical memory and a TLB and
// page table for allocation, mapping, and protection.
//
// The memory is backed by a memory mapped file and is placed at a stable
// fixed address in the host address space (like 0x100000000). This allows
// efficient guest<->host address translations as well as easy sharing of the
// memory across various subsystems.
//
// The guest memory address space is split into several ranges that have varying
// properties such as page sizes, caching strategies, protections, and
// overlap with other ranges. Each range is represented by a BaseHeap of either
// VirtualHeap or PhysicalHeap depending on type. Heaps model the page tables
// and can handle reservation and committing of requested pages.
class Memory {
 public:
  Memory();
  ~Memory();

  // Initializes the memory system.
  // This may fail if the host address space could not be reserved or the
  // mapping to the file system fails.
  bool Initialize();

  // Resets all memory to zero and resets all allocations.
  void Reset();

  // Full file name and path of the memory-mapped file backing all memory.
  const std::filesystem::path& file_name() const { return file_name_; }

  // Base address of virtual memory in the host address space.
  // This is often something like 0x100000000.
  inline uint8_t* virtual_membase() const { return virtual_membase_; }

  // Translates a guest virtual address to a host address that can be accessed
  // as a normal pointer.
  // Note that the contents at the specified host address are big-endian.
  template <typename T = uint8_t*>
  inline T TranslateVirtual(uint32_t guest_address) const {
#if REX_PLATFORM_WIN32 || (REX_PLATFORM_MAC && defined(__aarch64__))
    uint8_t* host_address = virtual_membase_ + guest_address;
    const auto heap = LookupHeap(guest_address);
    if (heap) {
      host_address += heap->host_address_offset();
    }
    return reinterpret_cast<T>(host_address);
#else
    // sa2-nx (2026-10-12): no heap has a host offset on this platform (detail::PhysicalHostOffset, the constant the
    // recompiled code adds for the same translation, is 0; PhysicalHeap::Initialize checks that every heap agrees
    // with it). So this is the plain sum, without the out-of-line heap lookup every kernel call that takes a
    // pointer paid for (318 call sites in the runtime).
    return reinterpret_cast<T>(virtual_membase_ + guest_address);
#endif
  }

  // Base address of physical memory in the host address space.
  // This is often something like 0x200000000.
  inline uint8_t* physical_membase() const { return physical_membase_; }

  // Translates a guest physical address to a host address that can be accessed
  // as a normal pointer.
  // Note that the contents at the specified host address are big-endian.
  template <typename T = uint8_t*>
  inline T TranslatePhysical(uint32_t guest_address) const {
    return reinterpret_cast<T>(physical_membase_ + (guest_address & 0x1FFFFFFF));
  }

  // Translates a host address to a guest virtual address.
  // Note that the contents at the returned host address are big-endian.
#if REX_PLATFORM_WIN32 || (REX_PLATFORM_MAC && defined(__aarch64__))
  uint32_t HostToGuestVirtual(const void* host_address) const;
#else
  // Port 1487: as TranslateVirtual above, the plain difference: no heap has a host offset here.
  uint32_t HostToGuestVirtual(const void* host_address) const {
    return uint32_t(reinterpret_cast<size_t>(host_address) - reinterpret_cast<size_t>(virtual_membase_));
  }
#endif

  // Returns the guest physical address for the guest virtual address, or
  // UINT32_MAX if it can't be obtained.
  uint32_t GetPhysicalAddress(uint32_t address) const;

  // Zeros out a range of memory at the given guest address.
  void Zero(uint32_t address, uint32_t size);

  // Fills a range of guest memory with the given byte value.
  void Fill(uint32_t address, uint32_t size, uint8_t value);

  // Copies a non-overlapping range of guest memory (like a memcpy).
  void Copy(uint32_t dest, uint32_t src, uint32_t size);

  // Searches the given range of guest memory for a run of dword values in
  // big-endian order.
  uint32_t SearchAligned(uint32_t start, uint32_t end, const uint32_t* values, size_t value_count);

  // Defines a memory-mapped IO (MMIO) virtual address range that when accessed
  // will trigger the specified read and write callbacks for dword read/writes.
  bool AddVirtualMappedRange(uint32_t virtual_address, uint32_t mask, uint32_t size, void* context,
                             runtime::MMIOReadCallback read_callback,
                             runtime::MMIOWriteCallback write_callback);

  // Gets the defined MMIO range for the given virtual address, if any.
  runtime::MMIORange* LookupVirtualMappedRange(uint32_t virtual_address);

  // Physical memory access callbacks, two types of them.
  //
  // This is simple per-system-page protection without reference counting or
  // stored ranges. Whenever a watched page is accessed, all callbacks for it
  // are triggered. Also the only way to remove callbacks is to trigger them
  // somehow. Since there are no references from pages to individual callbacks,
  // there's no way to disable only a specific callback for a page. Also
  // callbacks may be triggered spuriously, and handlers should properly ignore
  // pages they don't care about.
  //
  // Once callbacks are triggered for a page, the page is not watched anymore
  // until requested again later. It is, however, unwatched only in one guest
  // view of physical memory (because different views may have different
  // protection for the same memory) - but it's rare when the same memory is
  // used with different guest page sizes, and it's okay to fire a callback more
  // than once.
  //
  // Only accessing the guest virtual memory views of physical memory triggers
  // callbacks - data providers, for instance, must write to the host physical
  // heap directly, otherwise their threads may infinitely await themselves.
  //
  // - Invalidation notifications:
  //
  // Protecting from writing. One-shot callbacks for invalidation of various
  // kinds of physical memory caches (such as the GPU copy of the memory).
  //
  // May be triggered for a single page (in case of a write access violation or
  // when need to synchronize data given by data providers) or for multiple
  // pages (like when memory is released, or explicitly to trigger callbacks
  // when host-side code can't rely on regular access violations, like when
  // accessing a file).
  //
  // Since granularity of callbacks is one single page, an invalidation
  // notification handler must invalidate the all the data stored in the touched
  // pages.
  //
  // Because large ranges (like whole framebuffers) may be written to and
  // exceptions are expensive, it's better to unprotect multiple pages as a
  // result of a write access violation, so the shortest common range returned
  // by all the invalidation callbacks (clamped to a sane range and also not to
  // touch pages with provider callbacks) is unprotected.
  //
  // - Data providers:
  //
  // TODO(Triang3l): Implement data providers - more complicated because they
  // will need to be able to release the global lock.

  // Returns start and length of the smallest physical memory region surrounding
  // the watched region that can be safely unwatched, if it doesn't matter,
  // return (0, UINT32_MAX).
  typedef std::pair<uint32_t, uint32_t> (*PhysicalMemoryInvalidationCallback)(
      void* context_ptr, uint32_t physical_address_start, uint32_t length, bool exact_range);
  // Returns a handle for unregistering or for skipping one notification handler
  // while triggering data providers.
  void* RegisterPhysicalMemoryInvalidationCallback(PhysicalMemoryInvalidationCallback callback,
                                                   void* callback_context);
  // Unregisters a physical memory invalidation callback previously added with
  // RegisterPhysicalMemoryInvalidationCallback.
  void UnregisterPhysicalMemoryInvalidationCallback(void* callback_handle);

  // Enables physical memory access callbacks for the specified memory range,
  // snapped to system page boundaries.
  void EnablePhysicalMemoryAccessCallbacks(uint32_t physical_address, uint32_t length,
                                           bool enable_invalidation_notifications,
                                           bool enable_data_providers);

  // Forces triggering of watch callbacks for a virtual address range if pages
  // are watched there and unwatching them. Returns whether any page was
  // watched. Must be called with global critical region locking depth of 1.
  // TODO(Triang3l): Implement data providers - this is why locking depth of 1
  // will be required in the future.
  bool TriggerPhysicalMemoryCallbacks(
      std::unique_lock<std::recursive_mutex> global_lock_locked_once, uint32_t virtual_address,
      uint32_t length, bool is_write, bool unwatch_exact_range, bool unprotect = true);

  // Allocates virtual memory from the 'system' heap.
  // System memory is kept separate from game memory but is still accessible
  // using normal guest virtual addresses. Kernel structures and other internal
  // 'system' allocations should come from this heap when possible.
  uint32_t SystemHeapAlloc(uint32_t size, uint32_t alignment = 0x20,
                           uint32_t system_heap_flags = kSystemHeapDefault);

  // Frees memory allocated with SystemHeapAlloc.
  void SystemHeapFree(uint32_t address, uint32_t* out_region_size = nullptr);

  // Gets the heap for the address space containing the given address.
  const BaseHeap* LookupHeap(uint32_t address) const;

  inline BaseHeap* LookupHeap(uint32_t address) {
    return const_cast<BaseHeap*>(const_cast<const memory::Memory*>(this)->LookupHeap(address));
  }

  // Gets the heap with the given properties.
  BaseHeap* LookupHeapByType(bool physical, uint32_t page_size);

  // Aggregates page statistics across the given heaps.
  void GetHeapsPageStatsSummary(const BaseHeap* const* provided_heaps, size_t heaps_count,
                                uint32_t& unreserved_pages, uint32_t& reserved_pages,
                                uint32_t& used_pages, uint32_t& reserved_bytes);

  // Gets the physical base heap.
  VirtualHeap* GetPhysicalHeap();

  // Dumps a map of all allocated memory to the log.
  void DumpMap();

  bool Save(stream::ByteStream* stream);
  bool Restore(stream::ByteStream* stream);

  //==========================================================================
  // Recompiled Code Function Table API
  //==========================================================================
  // Per-module function dispatch table at IMAGE_BASE + IMAGE_SIZE, indexed by
  // (guest_addr - code_base) * 2. Internally locked: callers may invoke from
  // any thread.
  // Port 690 (Street12-NX): table_base 0 = image_base + image_size (the generator may move it: PPCImageInfo).
  bool InitializeFunctionTable(uint32_t code_base, uint32_t code_size, uint32_t image_base,
                               uint32_t image_size, uint32_t table_base = 0);
  bool DestroyFunctionTable(uint32_t code_base);
  // Returns false if guest_address is outside every registered module range.
  bool SetFunction(uint32_t guest_address, PPCFunc* host_function);
  bool HasAnyFunctionTable() const;
  // banjo-nx (2026-10-29): the lowest table base inside [address, address + size), 0 if none. A title update's
  // image can be smaller than the base game's, whose image then covers the start of the table that follows the
  // update's image (XexModule::ApplyPatch must not decommit it).
  uint32_t FunctionTableBaseIn(uint32_t address, uint32_t size) const;
  // banjo-nx (2026-10-29): the entry a table holds for guest_address (nullptr outside every table).
  PPCFunc* TableFunction(uint32_t guest_address) const;

 private:
#if REX_PLATFORM_MAC
  int MapViewsMac();
#endif
  int MapViews(uint8_t* mapping_base);
  void UnmapViews();

  static uint32_t HostToGuestVirtualThunk(const void* context, const void* host_address);

  bool AccessViolationCallback(std::unique_lock<std::recursive_mutex> global_lock_locked_once,
                               void* host_address, bool is_write);
  bool UnansweredAccess(BaseHeap* heap, uint32_t virtual_address, void* host_address, bool is_write);  // port 1507
  static bool AccessViolationCallbackThunk(
      std::unique_lock<std::recursive_mutex> global_lock_locked_once, void* context,
      void* host_address, bool is_write);

  uint32_t system_page_size() const {  // port 1487
    return detail::FixedHostPageSize() ? detail::FixedHostPageSize() : system_page_size_;
  }

  std::filesystem::path file_name_;
  uint32_t system_page_size_ = 0;
  uint32_t system_allocation_granularity_ = 0;
  uint8_t* virtual_membase_ = nullptr;
  uint8_t* physical_membase_ = nullptr;

  struct FunctionTableEntry {
    uint32_t table_base;
    uint32_t code_base;
    uint32_t code_size;
    uint32_t thunk_reserve;
  };
  std::vector<FunctionTableEntry> function_tables_;
  mutable std::mutex function_tables_mutex_;

  rex::memory::FileMappingHandle mapping_ = rex::memory::kFileMappingHandleInvalid;
  uint8_t* mapping_base_ = nullptr;
  union {
    struct {
      uint8_t* v00000000;
      uint8_t* v40000000;
      uint8_t* v7F000000;
      uint8_t* v80000000;
      uint8_t* v90000000;
      uint8_t* vA0000000;
      uint8_t* vC0000000;
      uint8_t* vE0000000;
      uint8_t* physical;
    };
    uint8_t* all_views[9];
  } views_ = {{0, 0, 0, 0, 0, 0, 0, 0, 0}};

  std::unique_ptr<runtime::MMIOHandler> mmio_handler_;

  struct {
    VirtualHeap v00000000;
    VirtualHeap v40000000;
    VirtualHeap v80000000;
    VirtualHeap v90000000;

    VirtualHeap physical;
    PhysicalHeap vA0000000;
    PhysicalHeap vC0000000;
    PhysicalHeap vE0000000;
  } heaps_;
  // Port 1487: LookupHeap's answers by the address's first digit.
  BaseHeap* const heap_at_[16] = {&heaps_.v00000000, &heaps_.v00000000, &heaps_.v00000000, &heaps_.v00000000,
                                  &heaps_.v40000000, &heaps_.v40000000, &heaps_.v40000000, &heaps_.v40000000,
                                  &heaps_.v80000000, &heaps_.v90000000, &heaps_.vA0000000, &heaps_.vA0000000,
                                  &heaps_.vC0000000, &heaps_.vC0000000, &heaps_.vE0000000, &heaps_.vE0000000};

  friend class BaseHeap;

  friend class PhysicalHeap;
  rex::thread::global_critical_region global_critical_region_;
  std::vector<std::pair<PhysicalMemoryInvalidationCallback, void*>*>
      physical_memory_invalidation_callbacks_;
};

}  // namespace rex::memory

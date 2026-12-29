/**
 * @file    sdk/src/core/transient_fault_rule.h
 * @brief   Port 1260 (MPayne3-nx, maafeu, 2026-12-26): which faults on the host's own memory are tried again, and how often.
 *
 * The peer's console runs (two in about 160, and two more later): right after deko3d had made a render target block of
 * 7.5 MB, another thread's ordinary heap access took a translation fault on a page that svcQueryMemory lists as mapped
 * and writable. A valid page table entry cannot give that fault: the kernel was changing the entries of the memory next to
 * it, or the core still held an old translation. The game ended with 2345-0102 although nothing was wrong.
 *
 * The rule: the access is made again only when the fault is one a stale translation gives (translation, access flag or
 * permission, with a valid address) AND the kernel says, asked after the fault, that the page is mapped with the
 * permission this access needs. Everything else is fatal at once, as before: an unmapped address, a write to a read-only
 * page, a null pointer. The tries are bounded (about half a second), and the crash report then says how many were made.
 *
 * Counted per thread: the peer's one count for all was put back to 1 by a second thread's fault, and it went on over
 * separate faults of the same instruction and address, so many short ones added up to a fatal one.
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace rex::switch_fault {

inline constexpr uint32_t kTransientAtOnce = 4;       // tries without a wait between them
inline constexpr uint32_t kTransientTries = 5000;     // of one access, 0.1 ms apart: then the fault is fatal
inline constexpr uint64_t kTransientSleepNs = 100000;
inline constexpr uint64_t kTransientGapNs = 250000000;  // a fault this long after the last one is a new one

// esr of a data abort: a fault a stale or half-changed translation can give, with the address known (ISS.FnV clear).
constexpr bool TransientFaultStatus(uint32_t esr) {
  const uint32_t dfsc = esr & 0x3F;
  return !((esr >> 10) & 1) && dfsc >= 0x04 && dfsc <= 0x0F;  // translation, access flag, permission; levels 0 to 3
}

// The page as the kernel lists it after the fault: is there anything this access may not do?
constexpr bool TransientPageAllows(bool mapped, bool readable, bool writable, bool is_write) {
  return mapped && readable && (!is_write || writable);
}

// The tries at which the translations of this process are dropped on every core (exception_handler_switch.cpp's
// g_tlb_page): past the 42 to 45 that the faults which end by themselves needed, then twice more.
constexpr bool TransientFlushAt(uint32_t tries) { return tries == 48 || tries == 512 || tries == 2048; }

// Port 1292 (2026-12-27): twice in 243 console runs of the base's test game a fault stayed for all the tries (_malloc_r's first
// store to a page of the heap): the entry itself said "not mapped" while the kernel's list said heap, read and write. The try at
// which the page is then given its permission afresh (switch_transient_fault_repair): read-only, then read and write, which
// makes the kernel write the entry again. Late, because a fault that ends by itself has ended long before; at once for a page
// of a 2 MB block where that has already been necessary (one table of entries, so its neighbours are likely lost as well).
constexpr bool TransientRepairAt(uint32_t tries, bool same_block) { return tries == 1024 || tries == 3072 || (same_block && tries == 8); }

// Only a page of the heap, listed with read and write, with no attribute (locked, lent to a service, shared with a device,
// uncached) and nobody holding it: for any other the kernel would refuse, or the change would mean something else.
constexpr bool TransientRepairAllowed(uint32_t type, uint32_t heap_type, uint32_t attr, uint32_t perm, uint32_t ipc, uint32_t device) {
  return (type & 0xFFu) == heap_type && attr == 0 && perm == 3 && ipc == 0 && device == 0;
}

struct TransientFault {
  std::atomic<uint64_t> owner{0};  // the thread (its TLS block's address); 0: free. Only the owner touches the rest
  uint64_t pc = 0, address = 0;
  uint64_t first_ns = 0, last_ns = 0;
  uint32_t tries = 0, flushes = 0, flush_result = 0;
  uint32_t repairs = 0, repair_result = 0;  // port 1292
};

// One entry a thread, kept for good: a later thread with the same TLS block takes it over (its access differs, or the gap
// has passed). No entry left: null, and the fault is fatal as before.
class TransientFaults {
 public:
  static constexpr uint32_t kCount = 64;

  TransientFault* Find(uint64_t owner, bool make) {
    const uint32_t at = uint32_t((owner >> 9) * 0x9E3779B1u) >> 26;  // a TLS block is 0x200 bytes; 6 bits
    for (uint32_t i = 0; i < kCount; ++i) {
      TransientFault& e = entries_[(at + i) % kCount];
      uint64_t have = e.owner.load(std::memory_order_acquire);
      if (have == owner) return &e;
      if (have != 0) continue;
      if (!make) return nullptr;
      if (e.owner.compare_exchange_strong(have, owner, std::memory_order_acq_rel)) return &e;
      if (have == owner) return &e;
    }
    return nullptr;
  }

  // The try this fault is (1: the first of this access), or 0 when it has had them all.
  static uint32_t Note(TransientFault& e, uint64_t pc, uint64_t address, uint64_t now_ns) {
    if (e.tries == 0 || e.pc != pc || e.address != address || now_ns - e.last_ns > kTransientGapNs) {
      e.pc = pc;
      e.address = address;
      e.first_ns = now_ns;
      e.tries = 0;
      e.flushes = 0;
      e.flush_result = 0;
      e.repairs = 0;
      e.repair_result = 0;
    }
    e.last_ns = now_ns;
    if (e.tries >= kTransientTries) return 0;
    return ++e.tries;
  }

 private:
  TransientFault entries_[kCount];
};

static_assert(TransientFaultStatus(0x92000047) && TransientFaultStatus(0x92000007));  // the peer's report; a read's
static_assert(!TransientFaultStatus(0x92000047 | (1u << 10)));                        // no address
static_assert(!TransientFaultStatus(0x92000021) && !TransientFaultStatus(0x92000010));  // alignment, external abort

}  // namespace rex::switch_fault

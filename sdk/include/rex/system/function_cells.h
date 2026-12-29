#pragma once
/**
 * @file        rex/system/function_cells.h
 * @brief       The functions asked for last, found with one load.
 *
 * Port 1484 (host code round, 2026-12-27): FunctionDispatcher::GetFunction took its recursive mutex, divided by the
 * bucket count and walked a chain at every guest callback (the audio client's, interrupts, APCs, every indirect call
 * whose table slot is empty). The same few addresses are asked for again and again: a cell keeps the last answer for
 * each address >> 2, modulo kCells, in ONE 64-bit word (the address above, the function's distance from an anchor
 * function below), so a reader needs no lock and never sees half an entry. The map stays the truth: whoever changes it
 * holds the dispatcher's mutex and empties the address's cell, and only a look-up under the same mutex fills one. A
 * reader beside such a change gets the answer from before it, as one that took the mutex first did.
 * tools/tests/function_cells_test.cpp.
 */

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace rex::runtime {

class FunctionCells {
 public:
  static constexpr uint32_t kCells = 64;

  FunctionCells() {
    for (uint32_t i = 0; i < kCells; ++i) Empty(i);
  }

  // The function last put in for the address, or 0. (volatile: a plain load of the aligned word, one instruction.)
  [[gnu::always_inline]] uintptr_t Get(uint32_t address, uintptr_t anchor) const {
    const uint64_t word = *reinterpret_cast<const volatile uint64_t*>(&cells_[At(address)]);
    if (uint32_t(word >> 32) != address) [[unlikely]] return 0;
    return anchor + intptr_t(int32_t(uint32_t(word)));
  }

  // Under the owner's mutex. A function more than 2 GB from the anchor (a DLL on Windows) is not kept.
  void Put(uint32_t address, uintptr_t function, uintptr_t anchor) {
    const intptr_t distance = intptr_t(function - anchor);
    if (distance != int32_t(distance)) return;
    cells_[At(address)].store(uint64_t(address) << 32 | uint32_t(int32_t(distance)), std::memory_order_relaxed);
  }
  // The same. (The cell may hold another address: that one is looked up again.)
  void Drop(uint32_t address) { Empty(At(address)); }

 private:
  static constexpr uint32_t At(uint32_t address) { return address >> 2 & (kCells - 1); }
  // An empty cell holds an address of another cell, so nothing asked for here is ever equal to it.
  void Empty(uint32_t i) { cells_[i].store(i ? 0 : uint64_t(4) << 32, std::memory_order_relaxed); }

  std::atomic<uint64_t> cells_[kCells];
};
static_assert(sizeof(std::atomic<uint64_t>) == 8 && std::atomic<uint64_t>::is_always_lock_free);

}  // namespace rex::runtime

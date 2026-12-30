/**
 * @file    gpu/guest/record_table_rule.h
 * @brief   Port 1439 (host code round, 2026-12-27): where an address stands in the record heap's table (guest_records.cpp):
 *          a pure rule, tested by tools/tests/record_table_rule_test.cpp.
 */
#pragma once

#include <bit>
#include <cstdint>

namespace renut::gpu::records {

inline constexpr uint32_t kTableGranuleShift = 4;   // one entry per 16 bytes of heap
inline constexpr uint32_t kTablePageShift = 16;     // pages of 64 KiB of heap: 4,096 entries
inline constexpr uint32_t kTableHeapSize = 64u << 20;
// A base no table address has: the table does not answer yet (or never, the switch off).
inline constexpr uint32_t kNoTableBase = 1;

// The number of guest_va's granule from the heap's base, or at least kTableGranules: past the heap, or not on a granule. One
// rotation and one compare: the bits below a granule become the highest ones.
inline constexpr uint32_t kTableGranules = kTableHeapSize >> kTableGranuleShift;
constexpr uint32_t TableGranule(uint32_t guest_va, uint32_t base) {
  return std::rotr(guest_va - base, int(kTableGranuleShift));
}
constexpr uint32_t TablePage(uint32_t granule) { return granule >> (kTablePageShift - kTableGranuleShift); }
constexpr uint32_t TableEntry(uint32_t granule) { return granule & ((1u << (kTablePageShift - kTableGranuleShift)) - 1); }

// Port 1641 (speed round, 2026-12-27): the records on whole cache lines. o1heap hands out a fragment, a power of two of at least 32
// bytes, from its 17th byte on (the first 16 are its own): with the heap at the start of its block every record began 16 bytes into
// a line, or 48 beside a fragment of 32. With no request below kLeastRequest every fragment is 64 bytes and up, so all of them lie
// alike, and the heap moved on by what the first one lacks puts all of them on lines.
inline constexpr uint32_t kLineBytes = 64;
inline constexpr uint32_t kLeastRequest = 17;
constexpr uint32_t LeadToLine(uintptr_t first) { return uint32_t(-first & (kLineBytes - 1)); }

}  // namespace renut::gpu::records

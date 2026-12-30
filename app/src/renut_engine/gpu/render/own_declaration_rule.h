/**
 * @file    gpu/render/own_declaration_rule.h
 * @brief   Port 1183 (mf2_nx, MasaGratoR, 2026-12-06; the base's form 2026-12-26): a draw's vertex declaration as it was
 *          when the game made the draw, for declarations the game keeps in its own memory (ports 624, 1088). Checked by
 *          tools/tests/own_declaration_rule_test.cpp.
 *
 * The render thread read such a declaration when it got to the draw. A game that lays another declaration out in the same
 * memory by then (Mafia II's full-screen passes do) got the later one: whole frames of one flat colour when the GPU was
 * busy. Now the game thread takes the elements at the draw and the draw carries their record's number (DrawCall::
 * own_declaration, 1.., 0: none taken). The device's declaration word is the same for both layouts, so what the render thread
 * keeps from draw to draw by that word must be told: the changed-fields hint gets the declaration's bit, and the kept
 * packets, found by the device's words, are left out while a draw or the one before it has a number.
 */
#pragma once

#include <atomic>
#include <cstdint>

namespace renut::gpu {

// The records by number. Added under the caller's lock, never taken away; found on any thread.
template <typename T, uint32_t kCount>
class NumberedRecords {
 public:
  uint32_t Add(const T *record) {  // its number, or 0 when full
    const uint32_t n = count_.load(std::memory_order_relaxed);
    if (n >= kCount || !record)
      return 0;
    records_[n].store(record, std::memory_order_release);
    count_.store(n + 1, std::memory_order_release);
    return n + 1;
  }
  const T *Find(uint32_t number) const {
    return number && number <= kCount ? records_[number - 1].load(std::memory_order_acquire) : nullptr;
  }

 private:
  std::atomic<const T *> records_[kCount] = {};
  std::atomic<uint32_t> count_{0};
};

// Before a draw reads what is kept from the draw before it. `last` is the number of the draw before.
inline void NoteOwnDeclaration(uint32_t number, uint32_t &last, uint32_t declaration_field, uint32_t &changed_fields,
                               uint64_t &packet_key) {
  if (number != last)
    changed_fields |= declaration_field;
  packet_key = 0;
  last = number;
}

}  // namespace renut::gpu

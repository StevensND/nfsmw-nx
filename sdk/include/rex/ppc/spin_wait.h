/**
 * @file        rex/ppc/spin_wait.h
 * @brief       Port 1188 (mf2_nx, MasaGratoR, 2026-12-05; taken 2026-12-26): a guest loop that only reads one word until it
 *              changes sleeps on that word. The generated code calls these at the loops of app/spin_waits.txt alone
 *              (tools/spin_waits.py).
 */
#pragma once

#include <cstdint>
#include <cstring>

/* The loop read 'seen' (bytes: 1, 2 or 4, big endian, zero extended) at 'at' and is about to read it again: returns when the
 * aligned word around it is another, or after guest_spin_wait_us, or at once when it already is (sdk/src/system/spin_wait.cpp). */
extern "C" void RexWaitWhileSame(const void* at, uint32_t seen, uint32_t bytes);
/* After a store to such a word in the loop's own function: the threads that sleep on it look again. */
extern "C" void RexWakeWaiters(const void* at);

namespace rex::ppc {

/* The aligned host word around a guest field: its address and whether the field is inside it. */
struct SpinField {
  uintptr_t word;
  uint32_t shift;  // of the field in the word's big-endian value
  bool whole;      // the field does not cross into the next word
};

constexpr SpinField SpinFieldAt(uintptr_t at, uint32_t bytes) {
  const uint32_t lead = uint32_t(at & 3u);
  const bool whole = (bytes == 1 || bytes == 2 || bytes == 4) && lead + bytes <= 4;
  return {at & ~uintptr_t(3), whole ? (4 - lead - bytes) * 8 : 0, whole};
}

/* The field in the word as the host read it (little endian host). */
constexpr uint32_t SpinFieldOf(uint32_t host_word, const SpinField& f, uint32_t bytes) {
  const uint32_t big = __builtin_bswap32(host_word) >> f.shift;
  return bytes >= 4 ? big : big & ((1u << (bytes * 8)) - 1u);
}

}  // namespace rex::ppc

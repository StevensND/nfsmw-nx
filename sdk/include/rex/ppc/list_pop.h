// Port 2040 (brazuca-nx, xsaja, 2026-12-28; its console run 50): the pop of a guest lock-free list as one reservation
// (tools/list_pop.py finds them and writes REX_POP_NEXT into their compare-and-swap).
//
//     lwarx r8,0,r3 ; cmpwi r8,0 ; beq ; lwzx r6,r4,r8 ; stwcx. r6,0,r3 ; bne-
//
// On the 360 the stwcx. fails after ANY write to the head since the lwarx. The generated compare-and-swap asks only whether the head holds the
// same value. A node taken off the list, written to and put back by other threads in between leaves the same value, and the "next" read from the
// node while it was somebody's data becomes the head: every later pop hands out garbage (2014 FIFA World Cup Brazil after 26 minutes: head
// 0x00740800, a crash at the next pop).
//
// Here the next is read again between the exclusive load and the exclusive store. The monitor sees every write to the head, so a next that is
// stored was read while its node was on the list. The node's address takes the exclusive load's value in (0 when it goes on), so the next is
// read behind the head, as the PowerPC's address dependency has it. The head changed, or the store refused: false, and the guest's loop turns.
//
// x86 has no such pair: there the next is read again right in front of the compare-and-swap, which leaves a few nanoseconds of the window.
// -DREX_LIST_POP_OFF: the compare with the next as the loop read it, as before.
#pragma once

#include <cstdint>

namespace rex::ppc {

// What a compare-and-swap of a list's head stores: the word at 'node' (the node's link), read again; and the guest register that held it.
struct PopNext {
  const uint32_t* node;
  uint64_t* next;
};

// 'expected' as the head lies in memory (big-endian).
[[gnu::always_inline]] inline bool ListPop(uint32_t* head, uint32_t expected, PopNext d) {
  uint32_t value;
#if defined(__aarch64__)
  uint32_t seen, failed;
#if defined(REX_GUEST_CAS_SEQ_CST) || defined(REX_GUEST_CAS_RUNTIME_SWITCH)  // (a game that wants its compare-and-swaps in order)
#define REX_LIST_POP_STORE_ "stlxr"
#else
#define REX_LIST_POP_STORE_ "stxr"
#endif
  __asm__ __volatile__(
      "ldaxr %w0, %3\n\t"
      "eor %w0, %w0, %w4\n\t"
      "mov %w2, #1\n\t"
      "mov %w1, wzr\n\t"
      "cbnz %w0, 1f\n\t"
      "ldr %w1, [%5, %w0, uxtw]\n\t" REX_LIST_POP_STORE_ " %w2, %w1, %3\n"
      "1:"
      : "=&r"(seen), "=&r"(value), "=&r"(failed), "+Q"(*head)
      : "r"(expected), "r"(d.node)
      : "memory");
#undef REX_LIST_POP_STORE_
  const bool stored = failed == 0;
#else
  value = *static_cast<const volatile uint32_t*>(d.node);
  const bool stored = __atomic_compare_exchange_n(head, &expected, value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
#endif
  *d.next = __builtin_bswap32(value);  // (not to be used after a false: the loop reads both again)
  return stored;
}

}  // namespace rex::ppc

#if !defined(REX_LIST_POP_OFF) && !defined(REX_GUEST_CAS_LEGACY)
// The compare-and-swap the generated header makes of REX_GUEST_CAS, for such a value: every form with a card (REX_GUEST_CAS_C and the runs)
// hands it on as it is, so the card is marked where it was.
[[gnu::always_inline]] static inline bool RexGuestCas(uint32_t* head, int32_t expected, rex::ppc::PopNext next) noexcept {
#if defined(REX_NX_CENSUS_ON)
  RexNxCasCensus(static_cast<const void*>(head));
#endif
  return rex::ppc::ListPop(head, static_cast<uint32_t>(expected), next);
}
#define REX_POP_NEXT(NODE, X) (rex::ppc::PopNext{reinterpret_cast<const uint32_t*>(NODE), &(X).u64})
#else
#define REX_POP_NEXT(NODE, X) __builtin_bswap32((X).s32)
#endif

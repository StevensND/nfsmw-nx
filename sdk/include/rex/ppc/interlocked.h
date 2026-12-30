// renut-ultimate (2026-12-13, game-code idea 207): the 360 compiler's interlocked loops (lwarx; addi; stwcx.; bne-) as one pair
// of exclusives. tools/interlocked.py writes REX_INTERLOCKED_ADD / _SET in their place, the old statements behind #else.
//
// The generator's form reads the word (a plain load, which brings the line in to be read), swaps, adds, and gives both values
// to a compare-and-swap: a second, exclusive load, a compare, a store that needs the line again, now to be written. A word two
// cores count in (an object's reference count, a lock's owner) moved between them twice a turn. Here the line is asked for once,
// to be written (prfm pst, as the Linux kernel's atomics do on this core), and the sum is made between the exclusive load and
// the exclusive store: five instructions fewer a turn, no compare that can fail.
//
// The same result as a turn of the old loop that got through: the word, the register with the sum, `reserved` with the word as
// it was. The order is the compare-and-swap's (REX_GUEST_CAS_ORDER, tools/guest_cas.py): relaxed, or acquire in a game that has
// isync. The PC keeps the old form (its lock prefix does all this), and so do builds with the copies' guard forms
// (CMake: REX_INTERLOCKED_OFF), whose bodies have to log each access.
// Port 1286 (2026-12-27): the word's card is marked behind the store, not in front of it (tools/card_order.py says why).
#pragma once

#include <cstdint>

#if defined(__aarch64__) && !defined(REX_GUEST_CAS_LEGACY) && !defined(REX_GUEST_CAS_SEQ_CST) && !defined(REX_NX_CENSUS_ON) && \
    !defined(REX_INTERLOCKED_OFF)
#define REX_INTERLOCKED 1

// Port 1036 (BAO-NX, 2026-12-26): what the acquire forms order, and the compare-and-swap's run-time switch.
//  - Every guest load and store is plain C++, and these forms name only the word itself, so the compiler could move an access
//    that stands behind the loop to a place before it. The processor kept its side (ldaxr), the compiler did not: the game's
//    `lwarx; stwcx.; bne-; isync` needs both. The acquire and the strict forms now say "memory", as the compare-and-swap's
//    acquire does. The relaxed forms (a game without isync) are as they were, to the instruction.
//  - blur_guest_cas_relaxed = false in a build with RENUT_GUEST_CAS_FIXED=OFF (REX_GUEST_CAS_RUNTIME_SWITCH) turned the
//    compare-and-swaps sequentially consistent and left every interlocked add and set relaxed (Batman: 695 and 77). They
//    follow it now: ldaxr / stlxr and, with banjo_cpu_guest_cas_no_barrier off, the old form's trailing `dmb ish`. Without
//    that define nothing is read, nothing changes. (BAO-NX tested it as the cause of its random crashes: it was not.)
#if defined(REX_GUEST_CAS_RUNTIME_SWITCH)
extern "C" unsigned char g_rex_guest_cas_seq_cst;
extern "C" unsigned char g_rex_atomic_legacy_barrier;
#if defined(__SWITCH__) && !defined(REX_GLOBALS_VIA_GOT)  // (as in tools/guest_cas.py's block: no GOT load)
extern "C" __attribute__((visibility("hidden"))) unsigned char g_rex_guest_cas_seq_cst;
extern "C" __attribute__((visibility("hidden"))) unsigned char g_rex_atomic_legacy_barrier;
#endif
#define REX_IL_STRICT_ (__builtin_expect(g_rex_guest_cas_seq_cst != 0, 0))
#define REX_IL_STRICT_END_()                                                                                             \
  do {                                                                                                                  \
    if (__builtin_expect(g_rex_atomic_legacy_barrier != 0, 0)) __asm__ __volatile__("dmb ish" ::: "memory");              \
  } while (0)
#else
#define REX_IL_STRICT_ false
#define REX_IL_STRICT_END_() ((void)0)
#endif

namespace rex::ppc {

// The word before, as it lies in memory (big-endian); the sum is stored. Sub: a constant below zero as a subtraction, so that
// it fits into the instruction.
// (LOAD, STORE: the exclusives; the last argument: the clobbers, `: "memory"` where the form orders other accesses.)
#define REX_IL_ASM_(LOAD, STORE, OP, ...)                                                                               \
  __asm__ __volatile__("prfm pstl1keep, %3\n1:\t" LOAD " %w0, %3\n\trev %w1, %w0\n\t" OP " %w1, %w1, %w4\n\trev %w1, %w1\n\t" \
                       STORE " %w2, %w1, %3\n\tcbnz %w2, 1b"                                                             \
                       : "=&r"(old), "=&r"(sum), "=&r"(failed), "+Q"(*p)                                                \
                       : "rI"(k) __VA_ARGS__)
template <bool kAcquire, bool kSub>
[[gnu::always_inline]] inline uint32_t InterlockedAdd(uint32_t* p, uint32_t k) {
  uint32_t old, sum, failed;
  if (REX_IL_STRICT_) {  // port 1036
    if constexpr (kSub) REX_IL_ASM_("ldaxr", "stlxr", "sub", : "memory");
    else REX_IL_ASM_("ldaxr", "stlxr", "add", : "memory");
    REX_IL_STRICT_END_();
    return old;
  }
  if constexpr (kAcquire && kSub) REX_IL_ASM_("ldaxr", "stxr", "sub", : "memory");
  else if constexpr (kAcquire) REX_IL_ASM_("ldaxr", "stxr", "add", : "memory");
  else if constexpr (kSub) REX_IL_ASM_("ldxr", "stxr", "sub", );
  else REX_IL_ASM_("ldxr", "stxr", "add", );
  return old;
}
#undef REX_IL_ASM_
// Game-code idea 253 (2026-12-14): both values out of the loop that makes them, the word before (its 32 bits, the rest zero) and
// the sum (all 64 bits, as addi gives it): the swap and the sum were made again behind the loop, at every reference count.
struct InterlockedPair {
  uint64_t before, sum;
};
#define REX_IL_ASM_(LOAD, STORE, OP, ...)                                                                               \
  __asm__ __volatile__("prfm pstl1keep, %4\n1:\t" LOAD " %w0, %4\n\trev %w0, %w0\n\t" OP " %x1, %x0, %x5\n\trev %w2, %w1\n\t" \
                       STORE " %w3, %w2, %4\n\tcbnz %w3, 1b"                                                             \
                       : "=&r"(out.before), "=&r"(out.sum), "=&r"(stored), "=&r"(failed), "+Q"(*p)                       \
                       : "rI"(k) __VA_ARGS__)
template <bool kAcquire, bool kSub>
[[gnu::always_inline]] inline InterlockedPair InterlockedAddBoth(uint32_t* p, uint64_t k) {
  InterlockedPair out;
  uint32_t stored, failed;
  if (REX_IL_STRICT_) {  // port 1036
    if constexpr (kSub) REX_IL_ASM_("ldaxr", "stlxr", "sub", : "memory");
    else REX_IL_ASM_("ldaxr", "stlxr", "add", : "memory");
    REX_IL_STRICT_END_();
    return out;
  }
  if constexpr (kAcquire && kSub) REX_IL_ASM_("ldaxr", "stxr", "sub", : "memory");
  else if constexpr (kAcquire) REX_IL_ASM_("ldaxr", "stxr", "add", : "memory");
  else if constexpr (kSub) REX_IL_ASM_("ldxr", "stxr", "sub", );
  else REX_IL_ASM_("ldxr", "stxr", "add", );
  return out;
}
#undef REX_IL_ASM_
// The word before; `to` (as it shall lie in memory) is stored.
template <bool kAcquire>
[[gnu::always_inline]] inline uint32_t InterlockedSet(uint32_t* p, uint32_t to) {
  uint32_t old, failed;
  if (REX_IL_STRICT_) {  // port 1036
    __asm__ __volatile__("prfm pstl1keep, %2\n1:\tldaxr %w0, %2\n\tstlxr %w1, %w3, %2\n\tcbnz %w1, 1b" : "=&r"(old), "=&r"(failed), "+Q"(*p) : "r"(to) : "memory");
    REX_IL_STRICT_END_();
    return old;
  }
  if constexpr (kAcquire)
    __asm__ __volatile__("prfm pstl1keep, %2\n1:\tldaxr %w0, %2\n\tstxr %w1, %w3, %2\n\tcbnz %w1, 1b" : "=&r"(old), "=&r"(failed), "+Q"(*p) : "r"(to) : "memory");
  else
    __asm__ __volatile__("prfm pstl1keep, %2\n1:\tldxr %w0, %2\n\tstxr %w1, %w3, %2\n\tcbnz %w1, 1b" : "=&r"(old), "=&r"(failed), "+Q"(*p) : "r"(to));
  return old;
}

}  // namespace rex::ppc

#define REX_INTERLOCKED_ACQUIRE_ (REX_GUEST_CAS_ORDER != __ATOMIC_RELAXED)
// T: the register that gets the word as it was, S: the one that gets the sum (T itself, mostly), K: a constant, or another
// register's 64 bits; CARD: the store's mark.
#if !defined(REX_INTERLOCKED_SUM_AGAIN)  // (CMake RENUT_INTERLOCKED_PAIR=OFF: the sum made again)
#define REX_INTERLOCKED_ADD(T, S, RES, EA, K, CARD)                                                                     \
  do {                                                                                                                  \
    const uint32_t rex_il_ea_ = (EA);                                                                                   \
    const int64_t rex_il_k_ = (int64_t)(K);                                                                             \
    uint32_t* const rex_il_p_ = reinterpret_cast<uint32_t*>(REX_RAW_ADDR(rex_il_ea_));                                  \
    const rex::ppc::InterlockedPair rex_il_o_ =                                                                         \
        __builtin_constant_p(rex_il_k_) && rex_il_k_ < 0                                                                \
            ? rex::ppc::InterlockedAddBoth<REX_INTERLOCKED_ACQUIRE_, true>(rex_il_p_, (uint64_t)-rex_il_k_)             \
            : rex::ppc::InterlockedAddBoth<REX_INTERLOCKED_ACQUIRE_, false>(rex_il_p_, (uint64_t)rex_il_k_);            \
    (RES).u32 = __builtin_bswap32((uint32_t)rex_il_o_.before);                                                          \
    (T).u64 = rex_il_o_.before;                                                                                         \
    (S).u64 = rex_il_o_.sum;                                                                                            \
    (void)(RES);                                                                                                        \
    CARD(rex_il_ea_);                                                                                                   \
  } while (0)
#else
#define REX_INTERLOCKED_ADD(T, S, RES, EA, K, CARD)                                                                     \
  do {                                                                                                                  \
    const uint32_t rex_il_ea_ = (EA);                                                                                   \
    const int64_t rex_il_k_ = (int64_t)(K);                                                                             \
    uint32_t* const rex_il_p_ = reinterpret_cast<uint32_t*>(REX_RAW_ADDR(rex_il_ea_));                                  \
    if (__builtin_constant_p(rex_il_k_) && rex_il_k_ < 0)                                                               \
      (RES).u32 = rex::ppc::InterlockedAdd<REX_INTERLOCKED_ACQUIRE_, true>(rex_il_p_, (uint32_t)-rex_il_k_);                  \
    else                                                                                                                \
      (RES).u32 = rex::ppc::InterlockedAdd<REX_INTERLOCKED_ACQUIRE_, false>(rex_il_p_, (uint32_t)rex_il_k_);                   \
    (T).u64 = __builtin_bswap32((RES).u32);                                                                             \
    (S).s64 = (T).s64 + rex_il_k_;                                                                                      \
    CARD(rex_il_ea_);                                                                                                   \
  } while (0)
#endif
// T: the register that gets the word as it was, V: what is stored (the register's low 32 bits).
#define REX_INTERLOCKED_SET(T, RES, EA, V, CARD)                                                                        \
  do {                                                                                                                  \
    const uint32_t rex_il_ea_ = (EA);                                                                                   \
    uint32_t* const rex_il_p_ = reinterpret_cast<uint32_t*>(REX_RAW_ADDR(rex_il_ea_));                                  \
    (RES).u32 = rex::ppc::InterlockedSet<REX_INTERLOCKED_ACQUIRE_>(rex_il_p_, __builtin_bswap32((uint32_t)(V)));        \
    (T).u64 = __builtin_bswap32((RES).u32);                                                                             \
    CARD(rex_il_ea_);                                                                                                   \
  } while (0)
// In front of any other lwarx loop: its line, to be written.
#define REX_INTERLOCKED_SOON(EA) __asm__ __volatile__("prfm pstl1keep, %0" : : "Q"(*reinterpret_cast<const uint32_t*>(REX_RAW_ADDR(EA))))
#endif
#if !defined(REX_INTERLOCKED_SOON)
#define REX_INTERLOCKED_SOON(EA) ((void)0)
#endif

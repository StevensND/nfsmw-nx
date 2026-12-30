/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2014 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <cstdint>

#include <rex/hot_data.h>  // port 1461

#if !defined(_WIN32)
// rexglue ports (sasrt-nx, 2026-10-12): 1 puts a `dmb ish` back after every exclusive pair on AArch64 (the legacy
// __sync builtins' trailing barrier; sdk/src/core/atomic_posix.cpp defines it, the app's key sets it).
extern "C" REX_IN_PROGRAM unsigned char g_rex_atomic_legacy_barrier;
#endif

namespace rex::thread {

// Port 1676 (host code round 2, 2026-12-27; ideas 7770 to 7773): whether a compare-and-swap or a count ends with the legacy barrier
// (g_rex_atomic_legacy_barrier, set before the game starts). A caller that keeps a word of settings asks once, when it makes that
// word, and then uses the _plain forms below: the same exclusive pair, without a look at the byte's own line each time.
[[nodiscard]] inline bool LegacyBarrierOn() {
#if defined(__aarch64__) && !defined(_WIN32)
  return g_rex_atomic_legacy_barrier != 0;
#else
  return false;
#endif
}

#if defined(_WIN32)
int32_t atomic_inc(volatile int32_t* value);
int32_t atomic_dec(volatile int32_t* value);

int32_t atomic_exchange(int32_t new_value, volatile int32_t* value);
int64_t atomic_exchange(int64_t new_value, volatile int64_t* value);

int32_t atomic_exchange_add(int32_t amount, volatile int32_t* value);
int64_t atomic_exchange_add(int64_t amount, volatile int64_t* value);

bool atomic_cas(int32_t old_value, int32_t new_value, volatile int32_t* value);
bool atomic_cas(int64_t old_value, int64_t new_value, volatile int64_t* value);
void atomic_store_release(int32_t new_value, volatile int32_t* value);
#else
// POSIX builds (the Switch): inline, so a critical-section enter or leave, a spin lock or an interlocked list
// operation is the exclusive pair itself and not a call into another translation unit (the SDK library is not part
// of the app's LTO link). The __atomic builtins with sequentially consistent ordering: acquire/release exclusives
// and no trailing barrier, where the legacy __sync builtins end with `dmb ish` (GCC PR 65697).
namespace detail {
[[gnu::always_inline]] inline void LegacyBarrier() {
#if defined(__aarch64__)
  if (g_rex_atomic_legacy_barrier) [[unlikely]] {
    __asm__ __volatile__("dmb ish" ::: "memory");
  }
#endif
}
}  // namespace detail

inline int32_t atomic_inc(volatile int32_t* value) {
  const int32_t r = __atomic_add_fetch(value, 1, __ATOMIC_SEQ_CST);
  detail::LegacyBarrier();
  return r;
}
inline int32_t atomic_dec(volatile int32_t* value) {
  const int32_t r = __atomic_sub_fetch(value, 1, __ATOMIC_SEQ_CST);
  detail::LegacyBarrier();
  return r;
}

inline int32_t atomic_exchange(int32_t new_value, volatile int32_t* value) {
  return __atomic_exchange_n(value, new_value, __ATOMIC_SEQ_CST);
}
inline int64_t atomic_exchange(int64_t new_value, volatile int64_t* value) {
  return __atomic_exchange_n(value, new_value, __ATOMIC_SEQ_CST);
}

inline int32_t atomic_exchange_add(int32_t amount, volatile int32_t* value) {
  const int32_t r = __atomic_fetch_add(value, amount, __ATOMIC_SEQ_CST);
  detail::LegacyBarrier();
  return r;
}
inline int64_t atomic_exchange_add(int64_t amount, volatile int64_t* value) {
  const int64_t r = __atomic_fetch_add(value, amount, __ATOMIC_SEQ_CST);
  detail::LegacyBarrier();
  return r;
}

inline bool atomic_cas(int32_t old_value, int32_t new_value, volatile int32_t* value) {
  const bool r =
      __atomic_compare_exchange_n(value, &old_value, new_value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
  detail::LegacyBarrier();
  return r;
}
inline bool atomic_cas(int64_t old_value, int64_t new_value, volatile int64_t* value) {
  const bool r =
      __atomic_compare_exchange_n(value, &old_value, new_value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
  detail::LegacyBarrier();
  return r;
}

inline void atomic_store_release(int32_t new_value, volatile int32_t* value) {
  __atomic_store_n(value, new_value, __ATOMIC_RELEASE);
}
#endif

// Port 1676: atomic_inc, atomic_dec and atomic_cas (what is there now is told by the branch) with LegacyBarrierOn() answered no.
#if defined(_WIN32)
inline int32_t atomic_inc_plain(volatile int32_t* value) { return atomic_inc(value); }
inline int32_t atomic_dec_plain(volatile int32_t* value) { return atomic_dec(value); }
inline bool atomic_cas_plain(int32_t old_value, int32_t new_value, volatile int32_t* value) {
  return atomic_cas(old_value, new_value, value);
}
#else
[[gnu::always_inline]] inline int32_t atomic_inc_plain(volatile int32_t* value) {
  return __atomic_add_fetch(value, 1, __ATOMIC_SEQ_CST);
}
[[gnu::always_inline]] inline int32_t atomic_dec_plain(volatile int32_t* value) {
  return __atomic_sub_fetch(value, 1, __ATOMIC_SEQ_CST);
}
[[gnu::always_inline]] inline bool atomic_cas_plain(int32_t old_value, int32_t new_value, volatile int32_t* value) {
  return __atomic_compare_exchange_n(value, &old_value, new_value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
#endif

inline uint32_t atomic_inc(volatile uint32_t* value) {
  return static_cast<uint32_t>(atomic_inc(reinterpret_cast<volatile int32_t*>(value)));
}
inline uint32_t atomic_dec(volatile uint32_t* value) {
  return static_cast<uint32_t>(atomic_dec(reinterpret_cast<volatile int32_t*>(value)));
}

inline uint32_t atomic_exchange(uint32_t new_value, volatile uint32_t* value) {
  return static_cast<uint32_t>(
      atomic_exchange(static_cast<int32_t>(new_value), reinterpret_cast<volatile int32_t*>(value)));
}
inline uint64_t atomic_exchange(uint64_t new_value, volatile uint64_t* value) {
  return static_cast<uint64_t>(
      atomic_exchange(static_cast<int64_t>(new_value), reinterpret_cast<volatile int64_t*>(value)));
}

inline uint32_t atomic_exchange_add(uint32_t amount, volatile uint32_t* value) {
  return static_cast<uint32_t>(atomic_exchange_add(static_cast<int32_t>(amount),
                                                   reinterpret_cast<volatile int32_t*>(value)));
}
inline uint64_t atomic_exchange_add(uint64_t amount, volatile uint64_t* value) {
  return static_cast<uint64_t>(atomic_exchange_add(static_cast<int64_t>(amount),
                                                   reinterpret_cast<volatile int64_t*>(value)));
}

inline bool atomic_cas(uint32_t old_value, uint32_t new_value, volatile uint32_t* value) {
  return atomic_cas(static_cast<int32_t>(old_value), static_cast<int32_t>(new_value),
                    reinterpret_cast<volatile int32_t*>(value));
}
inline bool atomic_cas(uint64_t old_value, uint64_t new_value, volatile uint64_t* value) {
  return atomic_cas(static_cast<int64_t>(old_value), static_cast<int64_t>(new_value),
                    reinterpret_cast<volatile int64_t*>(value));
}

inline void atomic_store_release(uint32_t new_value, volatile uint32_t* value) {
  atomic_store_release(static_cast<int32_t>(new_value), reinterpret_cast<volatile int32_t*>(value));
}

}  // namespace rex::thread

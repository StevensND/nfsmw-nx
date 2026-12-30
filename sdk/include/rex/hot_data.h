/**
 * Port 1461 (host code round, 2026-12-27): two small things for data that code reads every frame.
 *
 * REX_IN_PROGRAM, on a variable: it is part of this very program. The Switch's code is made position-independent as a
 * library's is, so every variable another unit might own is reached through the global offset table: one more load, from a
 * line of its own, at each use. Hidden visibility says that there is no library: the address is made by the instructions
 * themselves. The definition and every declaration carry it. Nothing on the PC, where the runtime is a library.
 *
 * LoadPlain: a relaxed atomic load as one instruction. GCC gives an atomic load a register for its address and nothing
 * else, so that `add x3, x2, #0x10; ldr w3, [x3]` stands where a volatile load is `ldr w3, [x2, #0x10]`. An aligned volatile
 * load of 1, 2, 4 or 8 bytes is what a relaxed load has to be: the compiler makes exactly one access of it (it may not split,
 * merge or invent one), and AArch64 makes that access single-copy atomic. Not for a load that orders others (acquire), and
 * not for a compare-exchange. The atomic load itself everywhere else.
 *
 * OneAddress (port 1462): the address of a structure of which several fields are read near each other, made once: GCC makes a
 * constant address anew (two instructions) for every field of a known object.
 */
#pragma once

#include <atomic>
#include <cstddef>

#if defined(__SWITCH__)
#define REX_IN_PROGRAM [[gnu::visibility("hidden")]]
#else
#define REX_IN_PROGRAM
#endif

namespace rex {

template <typename T>
[[gnu::always_inline]] inline T LoadPlain(const std::atomic<T>& from) noexcept {
#if defined(__SWITCH__) && defined(__aarch64__)
  static_assert(sizeof(std::atomic<T>) == sizeof(T) && alignof(std::atomic<T>) >= sizeof(T) && sizeof(T) <= 8 &&
                std::atomic<T>::is_always_lock_free);
  return *reinterpret_cast<const volatile T*>(&from);
#else
  return from.load(std::memory_order_relaxed);
#endif
}

template <typename T>
[[gnu::always_inline]] inline T* OneAddress(T* at) noexcept {
#if defined(__SWITCH__)
  __asm__("" : "+r"(at));
#endif
  return at;
}

}  // namespace rex

// Port 1412 (host code round, 2026-12-27; a header of its own since port 1413): a relaxed load of an aligned word as the
// one instruction it is: GCC works the address of an atomic's load out first (an `add` of its own at every one), a plain
// volatile load has it folded in. Loads only, and only relaxed ones.
#pragma once

#include <atomic>
#include <cstdint>

namespace renut::gpu {

template <typename T>
[[gnu::always_inline]] inline T LoadWord(const std::atomic<T> &a) {
#if defined(__aarch64__) && defined(__GNUC__)
  static_assert(sizeof(std::atomic<T>) == sizeof(T) && std::atomic<T>::is_always_lock_free);
  return *reinterpret_cast<const volatile T *>(&a);
#else
  return a.load(std::memory_order_relaxed);
#endif
}
// The same of a plain word that other places reach through an atomic_ref.
[[gnu::always_inline]] inline uint32_t LoadWord(const uint32_t &a) { return *static_cast<const volatile uint32_t *>(&a); }

}  // namespace renut::gpu

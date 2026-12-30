/**
 * @file        rex/table_at_need.h
 * @brief       A big table that most runs never use, made when it is first asked for instead of standing in .bss
 *
 * @remarks     Port 1921 (host code round, 2026-12-28). On the Switch every byte of .bss is taken from the game's heap before the game
 *              starts, and twice: the program runs from a copy of itself (sdk/src/ui/switch_code_blocks.cpp) whose data and .bss are
 *              copied too, and the loader's first ones stay as they were. `TableAtNeed<T, n> g_table` is a pointer; Get() makes the
 *              n elements, each with T's own first values, and keeps them until the process ends.
 *              Get() may return null (no memory; it is not tried again): the caller does what it does when the table is full.
 *              Any thread; not from a thread that others are paused by (it may allocate): call Get() before, Made() there.
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <new>
#include <type_traits>

namespace rex {

template <typename T, std::size_t kCount>
class TableAtNeed {
 public:
  static constexpr std::size_t kElements = kCount;
  static constexpr std::size_t kBytes = sizeof(T) * kCount;

  // The table as it is: null when nothing asked for it yet. (Relaxed: everything read through the pointer depends on it, which orders
  // the reads behind the maker's writes on every machine this runs on, as the kernel's rcu_dereference; an acquire load would hold
  // back all later loads of a lookup.)
  T* Made() const noexcept { return table_.load(std::memory_order_relaxed); }

  T* Get() noexcept {
    T* const table = Made();
    return table ? table : Make();
  }

 private:
  static_assert(std::is_trivially_destructible_v<T>);

#if defined(__GNUC__)
  [[gnu::cold, gnu::noinline]]
#endif
  T* Make() noexcept {
    if (none_.load(std::memory_order_relaxed)) return nullptr;
    constexpr std::align_val_t kAlign{alignof(T) > 64 ? alignof(T) : 64};
    void* const memory = ::operator new(kBytes, kAlign, std::nothrow);
    if (!memory) {
      none_.store(true, std::memory_order_relaxed);
      return Made();
    }
    T* const made = static_cast<T*>(memory);
    std::uninitialized_value_construct_n(made, kCount);
    T* first = nullptr;
    if (table_.compare_exchange_strong(first, made, std::memory_order_release, std::memory_order_acquire)) return made;
    ::operator delete(memory, kAlign);  // another thread made it meanwhile
    return first;
  }

  std::atomic<T*> table_{nullptr};
  std::atomic<bool> none_{false};
};

}  // namespace rex

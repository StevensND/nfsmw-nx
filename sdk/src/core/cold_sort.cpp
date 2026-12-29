/**
 * @file        cold_sort.cpp
 * @brief       rex/cold_sort.h's one function: libstdc++'s std::sort over elements of any size. Port 1499
 */
#include <rex/cold_sort.h>

#if defined(__GLIBCXX__)

#include <cstdint>
#include <cstring>

namespace rex::cold_sort {
namespace {

// The names are those of bits/stl_algo.h and bits/stl_heap.h, in their order.
struct Sorter {
  size_t size;
  Less less;
  const void* context;

  bool Before(const uint8_t* a, const uint8_t* b) const { return less(context, a, b); }
  void Move(uint8_t* to, const uint8_t* from) const { std::memcpy(to, from, size); }

  // (By words, not over a buffer of kMostBytes: IntrosortLoop calls itself, and the profiler's threads have 64 KB of stack.)
  void IterSwap(uint8_t* a, uint8_t* b) const {
    size_t i = 0;
    _Pragma("GCC unroll 1") _Pragma("GCC novector")
    for (; i + 8 <= size; i += 8) {
      uint64_t x, y;
      std::memcpy(&x, a + i, 8);
      std::memcpy(&y, b + i, 8);
      std::memcpy(a + i, &y, 8);
      std::memcpy(b + i, &x, 8);
    }
    _Pragma("GCC unroll 1") _Pragma("GCC novector")
    for (; i < size; ++i) {
      const uint8_t x = a[i];
      a[i] = b[i];
      b[i] = x;
    }
  }

  // __adjust_heap with the __push_heap at its end
  void AdjustHeap(uint8_t* first, ptrdiff_t hole, ptrdiff_t length, const uint8_t* value) const {
    const auto at = [&](ptrdiff_t i) { return first + size_t(i) * size; };
    const ptrdiff_t top = hole;
    ptrdiff_t child = hole;
    while (child < (length - 1) / 2) {
      child = 2 * (child + 1);
      if (Before(at(child), at(child - 1))) --child;
      Move(at(hole), at(child));
      hole = child;
    }
    if ((length & 1) == 0 && child == (length - 2) / 2) {
      child = 2 * (child + 1);
      Move(at(hole), at(child - 1));
      hole = child - 1;
    }
    ptrdiff_t parent = (hole - 1) / 2;
    while (hole > top && Before(at(parent), value)) {
      Move(at(hole), at(parent));
      hole = parent;
      parent = (hole - 1) / 2;
    }
    Move(at(hole), value);
  }

  // __partial_sort(first, last, last): __make_heap and __sort_heap
  [[gnu::noinline]] void HeapSort(uint8_t* first, uint8_t* last) const {  // (its buffer stays out of IntrosortLoop's frame)
    alignas(16) uint8_t value[kMostBytes];
    ptrdiff_t length = ptrdiff_t(size_t(last - first) / size);
    if (length >= 2) {
      for (ptrdiff_t parent = (length - 2) / 2;; --parent) {
        Move(value, first + size_t(parent) * size);
        AdjustHeap(first, parent, length, value);
        if (parent == 0) break;
      }
    }
    while (length > 1) {
      --length;
      last -= size;
      Move(value, last);
      Move(last, first);
      AdjustHeap(first, 0, length, value);
    }
  }

  void MoveMedianToFirst(uint8_t* result, uint8_t* a, uint8_t* b, uint8_t* c) const {
    if (Before(a, b)) {
      if (Before(b, c))
        IterSwap(result, b);
      else if (Before(a, c))
        IterSwap(result, c);
      else
        IterSwap(result, a);
    } else if (Before(a, c)) {
      IterSwap(result, a);
    } else if (Before(b, c)) {
      IterSwap(result, c);
    } else {
      IterSwap(result, b);
    }
  }

  uint8_t* UnguardedPartition(uint8_t* first, uint8_t* last, const uint8_t* pivot) const {
    for (;;) {
      while (Before(first, pivot)) first += size;
      last -= size;
      while (Before(pivot, last)) last -= size;
      if (!(first < last)) return first;
      IterSwap(first, last);
      first += size;
    }
  }

  void IntrosortLoop(uint8_t* first, uint8_t* last, ptrdiff_t depth_limit) const {
    while (size_t(last - first) / size > 16) {
      if (depth_limit == 0) {
        HeapSort(first, last);
        return;
      }
      --depth_limit;
      uint8_t* const middle = first + size_t(last - first) / size / 2 * size;
      MoveMedianToFirst(first, first + size, middle, last - size);
      uint8_t* const cut = UnguardedPartition(first + size, last, first);
      IntrosortLoop(cut, last, depth_limit);
      last = cut;
    }
  }

  // __final_insertion_sort: guarded for the first 16, unguarded for the rest
  void FinalInsertionSort(uint8_t* first, uint8_t* last) const {
    alignas(16) uint8_t value[kMostBytes];
    uint8_t* const guarded = size_t(last - first) / size > 16 ? first + 16 * size : last;
    for (uint8_t* i = first + size; i != last; i += size) {
      if (i < guarded && Before(i, first)) {
        Move(value, i);
        std::memmove(first + size, first, size_t(i - first));
        Move(first, value);
        continue;
      }
      Move(value, i);
      uint8_t* hole = i;
      while (Before(value, hole - size)) {
        Move(hole, hole - size);
        hole -= size;
      }
      Move(hole, value);
    }
  }
};

}  // namespace

[[gnu::cold]] void Sort(void* first, size_t count, size_t size, Less less, const void* context) {
  if (count < 2) return;
  const Sorter sorter{size, less, context};
  uint8_t* const begin = static_cast<uint8_t*>(first);
  uint8_t* const end = begin + count * size;
  sorter.IntrosortLoop(begin, end, ptrdiff_t(63 - __builtin_clzll(count)) * 2);
  sorter.FinalInsertionSort(begin, end);
}

}  // namespace rex::cold_sort

#endif

/**
 * @file        rex/cold_sort.h
 * @brief       std::sort for places that are not hot, as one function for all of them
 *
 * @remarks     Port 1499 (host code round, 2026-12-27). std::sort is a new 1 to 4 KB of code for every type and comparison it is
 *              used with; most of ours sort a report's lines, a census or a list made at the start. ColdSort(first, last, less)
 *              puts the elements in the very order std::sort leaves them in, equal ones too: with libstdc++ (the Switch, Linux)
 *              it is that library's algorithm step by step (introsort: median of three, partition, heap sort past the depth
 *              limit, insertion sort at the end) over elements of N bytes and a comparison called through a pointer. With
 *              another library it is std::sort itself. tools/tests/cold_sort_test.py compares the two, comparison by
 *              comparison.
 *              ColdSortWhole does the same for elements that are not plain bytes (texts, paths): pointers to them are sorted, by
 *              the same comparisons, and the elements then moved to their places. ColdStableSort is std::stable_sort for
 *              both kinds: the pointers sorted by the comparison and, where it says equal, by the place, which is the one
 *              order a stable sort can give (2 to 10 KB of merge sort a type otherwise).
 *              Not for what a frame runs often: a comparison is a call here.
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <iterator>
#include <memory>
#include <type_traits>
#include <utility>

#if defined(__GLIBCXX__)

namespace rex::cold_sort {

inline constexpr size_t kMostBytes = 256;  // an element's

// Whether *a belongs before *b.
using Less = bool (*)(const void* context, const void* a, const void* b);

// cold_sort.cpp. count elements of size bytes from first.
void Sort(void* first, size_t count, size_t size, Less less, const void* context);

}  // namespace rex::cold_sort

namespace rex {

template <typename Iterator, typename Compare = std::less<>>
inline void ColdSort(Iterator first, Iterator last, Compare compare = {}) {
  using T = typename std::iterator_traits<Iterator>::value_type;
  static_assert(std::contiguous_iterator<Iterator>, "elements side by side (a vector, an array)");
  // (A std::pair of plain types is one, though its assignment is not a trivial one.)
  static_assert(std::is_trivially_copy_constructible_v<T> && std::is_trivially_destructible_v<T> && sizeof(T) <= cold_sort::kMostBytes,
                "elements are moved as bytes");
  if (first == last) return;
  cold_sort::Sort(
      std::to_address(first), size_t(last - first), sizeof(T),
      [](const void* context, const void* a, const void* b) -> bool {
        return (*const_cast<Compare*>(static_cast<const Compare*>(context)))(*const_cast<T*>(static_cast<const T*>(a)),
                                                                            *const_cast<T*>(static_cast<const T*>(b)));
      },
      std::addressof(compare));
}

namespace cold_sort {

// at[i] = what order[i] points to, for all of them. Each element is moved once, one a circle twice.
template <typename T>
[[gnu::cold, gnu::noinline]] void PutInOrder(T* at, T** order, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    if (order[i] == at + i) continue;
    T held = std::move(at[i]);
    size_t to = i;
    for (T* from = order[to]; from != at + i; from = order[to]) {
      at[to] = std::move(*from);
      order[to] = at + to;
      to = size_t(from - at);
    }
    at[to] = std::move(held);
    order[to] = at + to;
  }
}

template <bool kStable, typename Iterator, typename Compare>
void SortPointers(Iterator first, Iterator last, Compare& compare) {
  using T = typename std::iterator_traits<Iterator>::value_type;
  static_assert(std::contiguous_iterator<Iterator>, "elements side by side (a vector, an array)");
  const size_t count = size_t(last - first);
  if (count < 2) return;
  T* const at = std::to_address(first);
  const std::unique_ptr<T*[]> order(new T*[count]);
  for (size_t i = 0; i < count; ++i) order[i] = at + i;
  ColdSort(order.get(), order.get() + count, [&compare](T* a, T* b) -> bool {
    if (compare(*a, *b)) return true;
    return kStable && a < b && !compare(*b, *a);
  });
  PutInOrder(at, order.get(), count);
}

}  // namespace cold_sort

template <typename Iterator, typename Compare = std::less<>>
inline void ColdSortWhole(Iterator first, Iterator last, Compare compare = {}) {
  cold_sort::SortPointers<false>(first, last, compare);
}

template <typename Iterator, typename Compare = std::less<>>
inline void ColdStableSort(Iterator first, Iterator last, Compare compare = {}) {
  cold_sort::SortPointers<true>(first, last, compare);
}

}  // namespace rex

#else

namespace rex {

template <typename Iterator, typename Compare = std::less<>>
inline void ColdSort(Iterator first, Iterator last, Compare compare = {}) {
  std::sort(first, last, compare);
}

template <typename Iterator, typename Compare = std::less<>>
inline void ColdSortWhole(Iterator first, Iterator last, Compare compare = {}) {
  std::sort(first, last, compare);
}

template <typename Iterator, typename Compare = std::less<>>
inline void ColdStableSort(Iterator first, Iterator last, Compare compare = {}) {
  std::stable_sort(first, last, compare);
}

}  // namespace rex

#endif

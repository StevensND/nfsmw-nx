// Port 1447 (host code round, 2026-12-27): a short list put in order by seldom code (a report's lines, a shader's bindings).
#pragma once

#include <cstddef>
#include <utility>
#include <vector>

namespace renut::gpu {

// 'first' (a, b): a goes before b. Equal elements keep their order. By insertion: for some tens of elements, where std::sort's
// three loops, its heap and its two insertion sorts are 1.3 to 5.4 KB for each kind of element.
template <typename T, typename First>
[[gnu::cold, gnu::noinline]] void SortShortList(std::vector<T> &list, First first) {
  for (std::size_t i = 1; i < list.size(); ++i)
    for (std::size_t j = i; j > 0 && first(list[j], list[j - 1]); --j)
      std::swap(list[j], list[j - 1]);
}

} // namespace renut::gpu

/**
 * @file    sdk/src/core/page_runs.h
 * @brief   Port 1488 (host code round, 2026-12-27): a value for some of the pages of a range of memory, kept as runs of pages with the same value.
 *
 * guest_memory_switch.cpp kept the protection of each page of the guest's window that is not plain read and write in a std::map, 48 bytes from
 * the heap a page and one look-up a page: 256 of each for 1 MB given back by the game. A run is 16 bytes whatever its length.
 *
 * Runs are sorted, never empty and never overlap; two that touch have different values. A value is below 4096 and lies in the end's low bits (both
 * ends are multiples of 4 KB). Pure; tested in tools/tests/page_runs_test.cpp against a std::map by page. The caller holds the lock.
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace rex::memory {

class PageRuns {
 public:
  static constexpr size_t kValueBits = 0xFFF;
  struct Run {
    size_t begin, end_and_value;
    size_t end() const { return end_and_value & ~kValueBits; }
    unsigned value() const { return unsigned(end_and_value & kValueBits); }
  };

  constexpr PageRuns() = default;
  bool empty() const { return runs_.empty(); }
  size_t size() const { return runs_.size(); }
  void clear() { runs_.clear(); }
  const Run* begin() const { return runs_.data(); }
  const Run* end() const { return runs_.data() + runs_.size(); }

  /// The first run that ends behind `at`: the one that holds it, or the next one; end() if there is none.
  const Run* From(size_t at) const {
    const size_t behind = (at & ~kValueBits) + kValueBits + 1;  // (an end at or before `at` is below it, with any value)
    const Run* r = runs_.data();
    for (size_t n = runs_.size(); n;) {
      const size_t half = n / 2;
      if (r[half].end_and_value < behind) {
        r += half + 1;
        n -= half + 1;
      } else {
        n = half;
      }
    }
    return r;
  }
  bool Has(size_t at) const { return Any(at, at + 1); }
  bool Any(size_t begin, size_t end) const {
    const Run* const r = From(begin);
    return r != this->end() && r->begin < end;
  }

  void Set(size_t begin, size_t end, unsigned value) { Put(begin, end, int(value)); }
  void Clear(size_t begin, size_t end) { Put(begin, end, -1); }

 private:
  /// `value` for [begin, end); below 0: none.
  [[gnu::noinline]] void Put(size_t begin, size_t end, int value) {
    if (begin >= end) return;
    const size_t first = size_t(From(begin ? begin - 1 : 0) - runs_.data());  // (one that ends at `begin` is looked at, to be joined)
    size_t last = first, joined_begin = begin, joined_end = end;
    Run put[3];
    size_t n = 0;
    Run behind{0, 0};
    for (; last < runs_.size() && runs_[last].begin <= end; ++last) {
      const Run r = runs_[last];
      if (int(r.value()) == value) {
        joined_begin = std::min(joined_begin, r.begin);
        joined_end = std::max(joined_end, r.end());
        continue;
      }
      if (r.begin < begin) put[n++] = {r.begin, std::min(r.end(), begin) | r.value()};
      if (r.end() > end) behind = {std::max(r.begin, end), r.end_and_value};
    }
    if (value >= 0) put[n++] = {joined_begin, joined_end | size_t(value)};
    if (behind.end_and_value) put[n++] = behind;
    const size_t old = last - first;
    if (n > old) {
      runs_.insert(runs_.begin() + ptrdiff_t(last), n - old, Run{});
    } else if (n < old) {
      runs_.erase(runs_.begin() + ptrdiff_t(first + n), runs_.begin() + ptrdiff_t(last));
    }
    std::copy_n(put, n, runs_.begin() + ptrdiff_t(first));
  }

  std::vector<Run> runs_;
};

}  // namespace rex::memory

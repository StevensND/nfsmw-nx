/**
 * @file    sdk/src/core/lazy_ranges.h
 * @brief   Port 993 (Transformers3DOTM-NX, mzy1996, 2026-12-26): the parts of the guest's memory that are committed for the
 *          guest and not backed yet (switch_lazy_commit_min_mb, guest_memory_switch.cpp). Port 1488: the ranges are PageRuns.
 *
 * Half-open ranges [begin, end), never empty, never touching or overlapping: Add joins, Remove cuts. Pure; tested in
 * tools/tests/lazy_ranges_test.cpp. The caller holds the guest memory's lock.
 */
#pragma once

#include <cstddef>

#include "page_runs.h"

namespace rex::memory {

class LazyRanges {
 public:
  constexpr LazyRanges() = default;
  bool empty() const { return runs_.empty(); }
  void clear() { runs_.clear(); }
  void Add(size_t begin, size_t end) { runs_.Set(begin, end, 0); }
  void Remove(size_t begin, size_t end) { runs_.Clear(begin, end); }

  /// The range that holds `at`.
  bool At(size_t at, size_t* begin, size_t* end) const {
    const PageRuns::Run* const r = runs_.From(at);
    if (r == runs_.end() || r->begin > at) return false;
    *begin = r->begin;
    *end = r->end();
    return true;
  }

  /// Is any of [begin, end) in a range?
  bool Any(size_t begin, size_t end) const { return begin < end && runs_.Any(begin, end); }

  /// Is all of [begin, end) in one range?
  bool All(size_t begin, size_t end) const {
    size_t a = 0, b = 0;
    return begin < end && At(begin, &a, &b) && b >= end;
  }

  size_t bytes() const {
    size_t n = 0;
    for (const PageRuns::Run& r : runs_) n += r.end() - r.begin;
    return n;
  }
  size_t count() const { return runs_.size(); }

 private:
  PageRuns runs_;
};

}  // namespace rex::memory

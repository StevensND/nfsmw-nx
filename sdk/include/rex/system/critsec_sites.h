/**
 * @file        rex/system/critsec_sites.h
 * @brief       Port 1185 (mf2_nx, MasaGratoR, 2026-12-17: mf2_diag_critsec; reworked 2026-12-26): one critical section's
 *              holds by thread and call site: how often taken, how long held (and how much of that its owner ran), how
 *              long waited for. A section held briefly and waited for long is a lock convoy (kernel_critsec_barging).
 *
 * Entered after the section was taken, Left before it is let go: the section itself keeps the table to one thread at a
 * time, so there is no lock here (the peer took a mutex of its own at every enter and leave of the section it measured).
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>
#include <rex/cold_sort.h>  // port 1499

namespace rex::system {

struct SectionSite {
  uint32_t thread = 0, lr = 0;
  uint64_t taken = 0, waits = 0, wait_ns = 0, wait_max_ns = 0, held_ns = 0, held_max_ns = 0, held_cpu_ns = 0;
};

class SectionSites {
 public:
  static constexpr uint64_t kPeriodNs = 10'000'000'000ull;

  void Entered(uint32_t thread, uint32_t lr, uint64_t wait_ns, uint64_t now_ns, uint64_t cpu_ns) {
    open_ = At(thread, lr);
    since_ns_ = now_ns;
    cpu_ns_ = cpu_ns;
    if (open_ == kNone) return;
    SectionSite& s = sites_[open_];
    ++s.taken;
    if (wait_ns) {
      ++s.waits;
      s.wait_ns += wait_ns;
      s.wait_max_ns = std::max(s.wait_max_ns, wait_ns);
    }
  }
  // True when a period is over: 'report' is its sites, the ones that cost most first; to be logged once the section is let go.
  bool Left(uint64_t now_ns, uint64_t cpu_ns, std::vector<SectionSite>& report) {
    if (open_ != kNone) {
      SectionSite& s = sites_[open_];
      const uint64_t held = now_ns > since_ns_ ? now_ns - since_ns_ : 0;
      s.held_ns += held;
      s.held_max_ns = std::max(s.held_max_ns, held);
      s.held_cpu_ns += cpu_ns > cpu_ns_ ? cpu_ns - cpu_ns_ : 0;
      open_ = kNone;
    }
    if (!next_ns_) next_ns_ = now_ns + kPeriodNs;
    if (now_ns < next_ns_) return false;
    next_ns_ = now_ns + kPeriodNs;
    report.swap(sites_);
    sites_.clear();
    rex::ColdSort(report.begin(), report.end(), [](const SectionSite& a, const SectionSite& b) {
      return a.held_ns + a.wait_ns > b.held_ns + b.wait_ns;
    });
    return true;
  }

 private:
  static constexpr size_t kNone = ~size_t(0), kMaxSites = 256;
  size_t At(uint32_t thread, uint32_t lr) {
    for (size_t i = 0; i < sites_.size(); ++i)
      if (sites_[i].thread == thread && sites_[i].lr == lr) return i;
    if (sites_.size() >= kMaxSites) return kNone;
    sites_.push_back({thread, lr});
    return sites_.size() - 1;
  }
  std::vector<SectionSite> sites_;
  size_t open_ = kNone;
  uint64_t since_ns_ = 0, cpu_ns_ = 0, next_ns_ = 0;
};

}  // namespace rex::system

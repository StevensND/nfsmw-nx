/**
 * @file    gpu/render/noted_headers.h
 * @brief   The surface headers noted at their binds (blur-nx 2026-11-10, port 174; render/surfaces.cpp), by address, and
 *          port 1264 (MPayne3-nx, maafeu, 2026-12-26): a reader's own copies of them. Checked by
 *          tools/tests/noted_headers_test.cpp.
 *
 * With banjo_renut_all_surface_headers every draw took the table's lock and looked up each bound surface, up to five. The
 * table now has a generation, raised only when a bind notes a header that is new or differs. A thread keeps what it read
 * under a generation, that an address is not in the table included, and asks its own copies while that generation holds:
 * the answers are the table's.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <type_traits>
#include <unordered_map>

namespace renut::gpu {

template <typename Header>
class NotedHeaders {
  static_assert(std::is_trivially_copyable_v<Header> && std::has_unique_object_representations_v<Header>);

public:
  static constexpr uint32_t kKept = 8;  // a draw binds five at most
  struct Kept {                         // one reader thread's
    uint32_t generation = 0;            // 0: nothing (the table's starts at 1)
    uint32_t count = 0;
    uint32_t va[kKept] = {};
    bool noted[kKept] = {};
    Header header[kKept] = {};
  };

  void Note(uint32_t va, const Header &header) {
    std::lock_guard lock(mutex_);
    const auto [it, inserted] = headers_.try_emplace(va, header);
    if (!inserted) {
      if (std::memcmp(&it->second, &header, sizeof(Header)) == 0)
        return;
      it->second = header;
    }
    uint32_t next = generation_.load(std::memory_order_relaxed) + 1;
    generation_.store(next ? next : 1, std::memory_order_release);  // (0 is a Kept's "nothing")
  }

  bool Find(uint32_t va, Header &out) const {
    std::lock_guard lock(mutex_);
    const auto it = headers_.find(va);
    if (it == headers_.end())
      return false;
    out = it->second;
    return true;
  }

  // As Find, from 'kept' while no bind has changed the table. A generation is read before the table is: an entry can only be
  // newer than the generation it is kept under, and that one is then asked again.
  bool FindKept(uint32_t va, Header &out, Kept &kept) const {
    const uint32_t generation = generation_.load(std::memory_order_acquire);
    if (kept.generation != generation) {
      kept.generation = generation;
      kept.count = 0;
    }
    for (uint32_t i = 0; i < kept.count; ++i) {
      if (kept.va[i] == va) {
        if (kept.noted[i])
          out = kept.header[i];
        return kept.noted[i];
      }
    }
    Header header;
    const bool noted = Find(va, header);
    if (kept.count < kKept) {
      const uint32_t i = kept.count++;
      kept.va[i] = va;
      kept.noted[i] = noted;
      if (noted)
        kept.header[i] = header;
    }
    if (noted)
      out = header;
    return noted;
  }

private:
  mutable std::mutex mutex_;
  std::unordered_map<uint32_t, Header> headers_;
  std::atomic<uint32_t> generation_{1};
};

}  // namespace renut::gpu

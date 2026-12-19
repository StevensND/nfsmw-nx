/**
 * @file    gpu/render/fetch_by_base.h
 * @brief   Port 544 (wwe2k14-nx v1.0.1, its ee55418a; hardened): the rules of renut_fetch_by_base, apart from draw.cpp so
 *          tools/tests/fetch_by_base_test.cpp can check them.
 *
 * Some games draw with a texture fetch constant whose type bits are 0 and nothing in the device's texture slot (WWE 2K14:
 * the crowd's light map in the crowd atlas, the blur and shadow passes). The constant still holds the base address and
 * format, and the console's GPU samples them. Renut binds by header, so the draw sampled nothing. The header last bound
 * at, or resolved to, that base page is looked up from the page and the slot is treated as type 2 with that header.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace renut::gpu {

// A fetch constant the lookup is for: no header in the slot, type bits not 2 (texture), and a base page. 'dword0' and
// 'dword1' are the constant's words as the renderer holds them (type in dword 0's low 2 bits, base address in dword 1's
// top 20).
inline bool FetchByBaseCandidate(uint32_t header_va, uint32_t dword0, uint32_t dword1) {
  return header_va == 0 && (dword0 & 3u) != 2u && (dword1 >> 12) != 0;
}

// The constant as a texture: its type bits 2, the rest as it is.
inline uint32_t FetchAsTextureWord0(uint32_t dword0) { return (dword0 & ~3u) | 2u; }

// Whether the header found for a page still describes that page: the header (words as FromHeader gives them) is a
// texture (type 2) at the same base page as the fetch constant. A header the game has since reused or freed is another
// texture's, or none, and is not answered (the bind would fall back to the device's constant for such a header, which
// is the constant's own, type 0, and samples nothing: the same as no lookup).
inline bool FetchByBaseHeaderHolds(uint32_t fetch_dword1, uint32_t header_dword0, uint32_t header_dword1) {
  return (header_dword0 & 3u) == 2u && (header_dword1 >> 12) == (fetch_dword1 >> 12) && (header_dword1 >> 12) != 0;
}

// Base page -> the header last bound at (or resolved to) it. Written at every bound texture slot and resolve, so a 256
// entry mirror of the last writes tells an unchanged value without the map's lookup; the map is cleared when it would
// pass 'kMax' entries (a lookup then finds nothing until the pages are bound again: no stale answer, only none).
class HeaderByBaseMap {
 public:
  static constexpr size_t kMax = 4096;

  // Records 'va' as the header at 'page'. Page 0 and header 0 are ignored (no address, no header).
  void Note(uint32_t page, uint32_t va) {
    if (!page || !va)
      return;
    Mirror &m = mirror_[page & 255u];
    if (m.va == va && m.page == page)
      return;
    if (map_.size() >= kMax && map_.find(page) == map_.end()) {
      map_.clear();
      for (Mirror &e : mirror_)
        e = Mirror{};
      ++clears_;
    }
    map_[page] = va;
    m.page = page;
    m.va = va;
  }
  // The header last noted at 'page', 0 when none.
  uint32_t Find(uint32_t page) const {
    const auto it = map_.find(page);
    return it == map_.end() ? 0u : it->second;
  }
  size_t size() const { return map_.size(); }
  uint32_t clears() const { return clears_; }

 private:
  struct Mirror {
    uint32_t page = 0, va = 0;
  };
  std::unordered_map<uint32_t, uint32_t> map_;
  Mirror mirror_[256];
  uint32_t clears_ = 0;
};

// The census line's pacing: at most 'max_lines' lines, one at least 'gap_ms' after the last, and only when something was
// counted since it ('counted_now' the draws counted so far, 'counted_logged' at the last line).
inline bool ByBaseCensusDue(uint64_t now_ms, uint64_t last_ms, uint32_t lines, uint32_t max_lines, uint64_t counted_now,
                            uint64_t counted_logged) {
  return lines < max_lines && counted_now != counted_logged && (lines == 0 || now_ms - last_ms >= 10000u);
}

}  // namespace renut::gpu

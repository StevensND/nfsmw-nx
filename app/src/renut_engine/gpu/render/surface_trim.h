/**
 * @file    gpu/render/surface_trim.h
 * @brief   Port 1063 (clos2-nx, jetstrike94, its c858ab4c9 and 751b5d556; 2026-12-26): render targets at the size the game uses
 *          (renut_surface_trim_width, renut_surface_trim_height; render/surfaces.cpp). Checked by
 *          tools/tests/surface_trim_test.cpp.
 *
 * A D3D surface has its size in the EDRAM: the width rounded up to whole tiles (80 pixels at 1x), the height to 16 rows. A list
 * "from:to,from:to" names the D3D sizes a game rounds up and what it uses of them. An entry the rounding cannot have made (as wide
 * as a tile or more apart, nothing to take off, no number) is not taken, a size listed twice keeps its first entry, and a list is
 * never longer than kMostSurfaceTrims.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace renut::gpu {

constexpr uint32_t kSurfaceTrimTileWidth = 80, kSurfaceTrimTileRows = 16;
constexpr size_t kMostSurfaceTrims = 16;

struct SurfaceTrim {
  uint32_t from = 0, to = 0;
  bool refused = false;  // a resolve read what the trim took away: the D3D size again, for the rest of the run
};

constexpr bool SurfaceTrimTaken(uint32_t from, uint32_t to, uint32_t tile) {
  return to != 0 && to < from && from - to < tile && from <= 8192;
}

// 'rejected' (may be null): the entries not taken, for the log.
[[gnu::cold]] inline std::vector<SurfaceTrim> ParseSurfaceTrims(const std::string &text, uint32_t tile, std::vector<std::string> *rejected) {
  std::vector<SurfaceTrim> out;
  const auto number = [](const std::string &s, size_t &at, uint32_t &value) {
    while (at < s.size() && s[at] == ' ')
      ++at;
    const size_t start = at;
    for (value = 0; at < s.size() && s[at] >= '0' && s[at] <= '9' && at - start < 5; ++at)
      value = value * 10 + uint32_t(s[at] - '0');
    const bool any = at > start;
    while (at < s.size() && s[at] == ' ')
      ++at;
    return any;
  };
  for (size_t at = 0; at < text.size();) {
    size_t end = text.find(',', at);
    if (end == std::string::npos)
      end = text.size();
    const std::string entry = text.substr(at, end - at);
    at = end + 1;
    size_t p = 0;
    uint32_t from = 0, to = 0;
    bool ok = number(entry, p, from) && p < entry.size() && entry[p] == ':';
    if (ok)
      ok = number(entry, ++p, to) && p == entry.size();
    ok = ok && SurfaceTrimTaken(from, to, tile) && out.size() < kMostSurfaceTrims;
    for (const SurfaceTrim &t : out)
      ok = ok && t.from != from;
    if (ok)
      out.push_back({from, to, false});
    else if (rejected && entry.find_first_not_of(' ') != std::string::npos)
      rejected->push_back(entry);
  }
  return out;
}

inline uint32_t TrimmedSurfaceSize(const std::vector<SurfaceTrim> &trims, uint32_t size) {
  for (const SurfaceTrim &t : trims)
    if (t.from == size)
      return t.refused ? size : t.to;
  return size;
}

}  // namespace renut::gpu

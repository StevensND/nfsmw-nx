// Port 1317 (PES18-NX's pes18_diag_ps_state, JohnJames29, 2026-12-27): "HASH:bits,HASH:bits" (renut_diag_ps_state): what a pass's cost
// is made of. Tested by tools/tests/ps_state_probe_test.cpp.
#pragma once

#include <cstdint>
#include <string_view>

namespace renut::gpu {

enum PsStateProbe : int { kProbeDepthWrites = 1, kProbeColourWrites = 2, kProbeStencil = 4, kProbeDepthTest = 8 };

// The bits the list gives this pixel shader (0 to 15; the last entry of the shader's counts); -1: it is not in it.
constexpr int PsStateProbeBits(std::string_view list, uint64_t hash) {
  int found = -1;
  while (!list.empty()) {
    const size_t comma = list.find(',');
    std::string_view item = list.substr(0, comma);
    list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
    while (!item.empty() && item.front() == ' ') item.remove_prefix(1);
    while (!item.empty() && item.back() == ' ') item.remove_suffix(1);
    const size_t colon = item.find(':');
    if (colon == std::string_view::npos || colon == 0 || colon > 16 || colon + 1 == item.size() || item.size() > colon + 3)
      continue;
    uint64_t h = 0;
    bool ok = true;
    for (const char c : item.substr(0, colon)) {
      const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
      ok = ok && d >= 0;
      h = h << 4 | uint64_t(d & 15);
    }
    int bits = 0;
    for (const char c : item.substr(colon + 1)) {
      ok = ok && c >= '0' && c <= '9';
      bits = bits * 10 + (c - '0');
    }
    if (ok && bits <= 15 && h == hash)
      found = bits;
  }
  return found;
}

}  // namespace renut::gpu

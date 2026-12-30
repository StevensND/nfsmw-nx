// Port 1536 (2026-12-27, renut_diag_focus_share): a depth of field's last pass mixes the sharp picture with a blurred one, and where the mix is
// all sharp the blur was made for nothing (Beautiful Katamari: 3.4 to 4 ms of GPU a frame at 1280x720 for the whole picture). How much of
// the picture that is, from the three pictures themselves, whole and by tiles: what a blur drawn only where it is seen could leave out.
// Pure (tools/tests/focus_share_test.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace renut::gpu {

struct FocusSpec {
  uint64_t hash = 0;  // 0: none
  uint32_t sharp = 0, soft = 0;
};
// "HASH:SHARP:SOFT"; anything else is none.
inline FocusSpec ParseFocusSpec(const std::string &text) {
  FocusSpec s;
  char *at = nullptr;
  const uint64_t hash = std::strtoull(text.c_str(), &at, 16);
  if (at == text.c_str() || *at != ':')
    return s;
  const char *from = at + 1;
  const unsigned long sharp = std::strtoul(from, &at, 10);
  if (at == from || *at != ':')
    return s;
  from = at + 1;
  const unsigned long soft = std::strtoul(from, &at, 10);
  if (at == from || *at || sharp > 31 || soft > 31 || sharp == soft)
    return s;
  s.hash = hash;
  s.sharp = uint32_t(sharp);
  s.soft = uint32_t(soft);
  return s;
}

struct FocusShare {  // in percent
  double sharp = 0;  // pixels whose result is the sharp texture's
  double alike = 0;  // of those, the ones where the soft texture holds the same: the result does not tell
  double tiles[3] = {};  // 8x8, 16x16, 32x32 tiles with a pixel of another result
  double grown[3] = {};   // the same with every such pixel grown by 2 to each side (what the pass before it reads)
};
// Three pictures of the same size, 32 bits a pixel, colour in the low 24.
inline FocusShare MeasureFocus(const uint32_t *sharp, const uint32_t *soft, const uint32_t *result, uint32_t width, uint32_t height) {
  FocusShare f;
  if (!width || !height)
    return f;
  constexpr uint32_t kColour = 0x00FFFFFFu;
  size_t same = 0, alike = 0;
  std::vector<uint8_t> hit[3], grown[3];
  uint32_t across[3], down[3];
  for (int t = 0; t < 3; ++t) {
    const uint32_t size = 8u << t;
    across[t] = (width + size - 1) / size;
    down[t] = (height + size - 1) / size;
    hit[t].resize(size_t(across[t]) * down[t]);
    grown[t].resize(hit[t].size());
  }
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const size_t i = size_t(y) * width + x;
      if (!((result[i] ^ sharp[i]) & kColour)) {
        ++same;
        alike += !((soft[i] ^ sharp[i]) & kColour);
        continue;
      }
      const uint32_t x0 = x < 2 ? 0 : x - 2, y0 = y < 2 ? 0 : y - 2, x1 = x + 2 < width ? x + 2 : width - 1, y1 = y + 2 < height ? y + 2 : height - 1;
      for (int t = 0; t < 3; ++t) {
        hit[t][size_t(y >> (3 + t)) * across[t] + (x >> (3 + t))] = 1;
        for (const uint32_t gy : {y0, y1})  // (5 pixels reach two tiles a side at the most)
          for (const uint32_t gx : {x0, x1})
            grown[t][size_t(gy >> (3 + t)) * across[t] + (gx >> (3 + t))] = 1;
      }
    }
  }
  const double pixels = double(width) * height;
  f.sharp = 100.0 * double(same) / pixels;
  f.alike = 100.0 * double(alike) / pixels;
  for (int t = 0; t < 3; ++t) {
    size_t a = 0, b = 0;
    for (size_t i = 0; i < hit[t].size(); ++i) {
      a += hit[t][i];
      b += grown[t][i];
    }
    f.tiles[t] = 100.0 * double(a) / double(hit[t].size());
    f.grown[t] = 100.0 * double(b) / double(hit[t].size());
  }
  return f;
}

}  // namespace renut::gpu

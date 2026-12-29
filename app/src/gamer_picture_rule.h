// Port 1033 (tekken6-nx, 2026-12-26): the middle square of a picture (a gamer tile is square: a wide or a tall photo was
// squashed into it). Pure: tools/tests/gamer_picture_rule_test.cpp.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace renut {

inline void CropToSquare(int &width, int &height, std::vector<uint8_t> &rgba) {
  const int side = std::min(width, height);
  if (width == height || side <= 0 || rgba.size() < size_t(width) * size_t(height) * 4)
    return;
  const size_t x0 = size_t(width - side) / 2, y0 = size_t(height - side) / 2, row = size_t(side) * 4;
  std::vector<uint8_t> square(size_t(side) * row);
  for (size_t y = 0; y < size_t(side); ++y)
    std::memcpy(square.data() + y * row, rgba.data() + ((y0 + y) * size_t(width) + x0) * 4, row);
  rgba.swap(square);
  width = height = side;
}

// Port 1477 (host code round, 2026-12-27): a PNG by its signature.
inline bool IsPng(const uint8_t *bytes, size_t size) {
  static constexpr uint8_t kSignature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
  return size >= 8 && std::memcmp(bytes, kSignature, 8) == 0;
}

// Its header names a picture of at most max_side x max_side (asked before it is decoded). stb_image's order: Apple's CgBI chunks may stand
// before IHDR, no other; a file that is not so is no picture for stb_image either.
inline bool PngAtMost(const uint8_t *bytes, size_t size, uint32_t max_side) {
  const auto u32 = [&](size_t at) {
    return uint32_t(bytes[at]) << 24 | uint32_t(bytes[at + 1]) << 16 | uint32_t(bytes[at + 2]) << 8 | bytes[at + 3];
  };
  for (size_t at = 8; at + 16 <= size;) {
    const uint32_t length = u32(at), type = u32(at + 4);
    if (type == 0x49484452)  // IHDR
      return u32(at + 8) <= max_side && u32(at + 12) <= max_side;
    if (type != 0x43674249 || length > size)  // CgBI
      return false;
    at += size_t(length) + 12;
  }
  return false;
}

}  // namespace renut

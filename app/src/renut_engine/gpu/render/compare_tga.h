// Port 2062: a picture that was read back, as a file without loss (24-bit TGA, the first row on top): the diagnostics that show a frame before and after a pass
// (banjo_renut_diag_smaa_compare_s; smaa.cpp wrote it so before, cmaa2.cpp does too).
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <vector>

namespace renut::gpu {

// 'data': rows of 'row_texels' texels of 4 bytes, red first when 'rgba', else blue first; the alpha is left out.
inline bool WriteTga(const std::filesystem::path &path, const uint8_t *data, uint32_t row_texels, uint32_t width, uint32_t height, bool rgba) {
  std::vector<uint8_t> pixels(size_t(width) * height * 3);
  for (uint32_t y = 0; y < height; ++y) {
    const uint8_t *row = data + size_t(y) * row_texels * 4;
    uint8_t *out = pixels.data() + size_t(y) * width * 3;
    for (uint32_t x = 0; x < width; ++x) {
      out[x * 3 + 0] = row[x * 4 + (rgba ? 2 : 0)];  // TGA: blue, green, red
      out[x * 3 + 1] = row[x * 4 + 1];
      out[x * 3 + 2] = row[x * 4 + (rgba ? 0 : 2)];
    }
  }
  std::FILE *f = std::fopen(path.string().c_str(), "wb");
  if (!f)
    return false;
  const uint8_t header[18] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, uint8_t(width), uint8_t(width >> 8), uint8_t(height), uint8_t(height >> 8), 24, 0x20};
  const bool whole = std::fwrite(header, 1, sizeof(header), f) == sizeof(header) && std::fwrite(pixels.data(), 1, pixels.size(), f) == pixels.size();
  return std::fclose(f) == 0 && whole;
}

}  // namespace renut::gpu

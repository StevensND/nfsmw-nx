/**
 * @file        ui/image_decode.cpp
 * @brief       PNG and JPEG decode via stb_image, the program's one copy of it. See image_decode.h.
 *
 * @copyright   Copyright (c) 2026 Rien Gupta <rgupta9@scu.edu>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#include <rex/ui/image_decode.h>

#include <cstring>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG  // port 1504: app/src/gamer_picture.cpp had a second copy of stb_image for it, 50 KB
#define STBI_NO_FAILURE_STRINGS
#include <stb_image.h>

namespace rex::ui {

std::vector<uint8_t> DecodeImageRGBA(const uint8_t* data, size_t size, int& out_width,
                                     int& out_height) {
  out_width = 0;
  out_height = 0;
  static constexpr uint8_t kPng[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  if (!data || size < sizeof(kPng) || std::memcmp(data, kPng, sizeof(kPng)) != 0) {  // (a PNG alone, as ever: port 1504)
    return {};
  }
  int channels = 0;
  stbi_uc* pixels = stbi_load_from_memory(data, static_cast<int>(size), &out_width, &out_height,
                                          &channels, 4 /* force RGBA */);
  if (!pixels) {
    out_width = 0;
    out_height = 0;
    return {};
  }
  const size_t byte_count = static_cast<size_t>(out_width) * out_height * 4;
  std::vector<uint8_t> result(pixels, pixels + byte_count);
  stbi_image_free(pixels);
  return result;
}

bool DecodePictureRGBA(const uint8_t* data, size_t size, int max_side, int& out_width, int& out_height,
                       std::vector<uint8_t>& out_rgba) {
  int w = 0, h = 0, n = 0;
  if (!stbi_info_from_memory(data, static_cast<int>(size), &w, &h, &n) || w <= 0 || h <= 0 || w > max_side || h > max_side) {
    return false;
  }
  stbi_uc* pixels = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &n, 4);
  if (!pixels) {
    return false;
  }
  out_width = w;
  out_height = h;
  out_rgba.assign(pixels, pixels + static_cast<size_t>(w) * h * 4);
  stbi_image_free(pixels);
  return true;
}

}  // namespace rex::ui

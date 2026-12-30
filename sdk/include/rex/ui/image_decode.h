/**
 * @file        rex/ui/image_decode.h
 * @brief       Minimal host-side PNG decode helper (wraps stb_image).
 *
 * @copyright   Copyright (c) 2026 Rien Gupta <rgupta9@scu.edu>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#pragma once
#include <cstdint>
#include <vector>

namespace rex::ui {

// Decodes a PNG byte buffer to tightly-packed
// R8G8B8A8 pixels. Returns an empty vector on failure; on success fills
// out_width/out_height and returns width*height*4 bytes.
std::vector<uint8_t> DecodeImageRGBA(const uint8_t* data, size_t size, int& out_width,
                                     int& out_height);

// Port 1504 (host code round, 2026-12-27): the same for a PNG or a JPEG, neither side longer than max_side (asked of the header, before
// anything is decoded). False: not such a picture; the outputs are then as they were.
bool DecodePictureRGBA(const uint8_t* data, size_t size, int max_side, int& out_width, int& out_height,
                       std::vector<uint8_t>& out_rgba);

}  // namespace rex::ui

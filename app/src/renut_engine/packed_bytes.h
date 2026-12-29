#pragma once

// Port 1920 (2026-12-28): constants of the program that are read once a start, or never in most runs (the host shaders' texts and codes,
// SMAA's area texture, the menu's fonts), stand in it as zstd frames (tools/pack_bytes.py). They took 1.1 MB of every game's NRO: read
// from the card at the start, and held twice in memory (the program runs from a copy: sdk/src/ui/switch_code_blocks.cpp).

#include <cstddef>
#include <cstdint>
#include <vector>

namespace renut {

// The bytes of a frame that unpacks to exactly `size`; `dictionary` is what it was packed with, if anything. Empty: it did not, and `why`
// (when given) says so. Any thread.
[[gnu::cold]] std::vector<uint8_t> UnpackBytes(const uint8_t *frame, size_t frame_size, size_t size,
                                               const std::vector<uint8_t> *dictionary, const char **why);

} // namespace renut

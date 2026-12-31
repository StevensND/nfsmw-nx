#pragma once

// Port 1920 (2026-12-28): a deko3d host shader (plume::Deko3DShaderBlob: its GLSL, for the variants uam makes on the console, and the
// default variant's DKSH) as tools/deko3d_host_shader.py stores it: a zstd frame behind this header. A build made without zstd holds
// the blob itself; both are read.

#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "renut_engine/packed_bytes.h"

namespace renut::gpu {

struct PackedHostShader {
  static constexpr uint32_t kMagic = 0x5A4B4442;  // "BDKZ"
  uint32_t magic = 0;
  uint32_t size = 0;        // the blob's
  uint32_t frame_size = 0;  // of the frame behind this header
  uint32_t dictionary = 0;  // 1: packed with HostShaderDictionary()
};
static_assert(sizeof(PackedHostShader) == 16);

// What the host shaders have in common (shaders/host/host_shader_dictionary.h), unpacked once and kept (32 KB).
const std::vector<uint8_t> &HostShaderDictionary();

inline bool HostShaderPacked(std::span<const uint8_t> stored) {
  uint32_t magic = 0;
  if (stored.size() >= sizeof(PackedHostShader))
    std::memcpy(&magic, stored.data(), sizeof(magic));
  return magic == PackedHostShader::kMagic;
}

// The blob of a packed shader; empty: it does not unpack (`why` says so).
inline std::vector<uint8_t> UnpackHostShader(std::span<const uint8_t> stored, const char **why) {
  PackedHostShader header;
  if (!HostShaderPacked(stored)) {
    *why = "not a packed shader";
    return {};
  }
  std::memcpy(&header, stored.data(), sizeof(header));
  if (header.frame_size > stored.size() - sizeof(header)) {
    *why = "its end is missing";
    return {};
  }
  return UnpackBytes(stored.data() + sizeof(header), header.frame_size, header.size,
                     header.dictionary ? &HostShaderDictionary() : nullptr, why);
}

} // namespace renut::gpu

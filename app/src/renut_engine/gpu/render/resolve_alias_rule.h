/**
 * @file    renut_engine/gpu/render/resolve_alias_rule.h
 * @brief   Port 1320 (PES18-NX, JohnJames29, 2026-12-27; reworked: nothing waits for the GPU): a colour resolve whose memory the
 *          game samples as a texture of another format.
 *
 * A game may make a texture on the GPU: draw its compressed blocks as the colours of a small 8_8_8_8 target, resolve them, and
 * sample the memory as DXT (PES 2018's player cards, kits and crests). Renut keeps a resolve on the host, so the second texture is
 * made from guest memory the resolve never wrote ("[flash] ... made from guest memory over resolve destination" in the log). Such a
 * destination is copied back to guest memory: draw.cpp, renut_reinterpreted_resolves.
 *
 * Tested by tools/tests/resolve_alias_rule_test.cpp.
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>

namespace renut::gpu {

// Copied back at most (1 MB is 512x512): what the checks of the memory's owner hash (readback_owner_rule.h kMostPages is 4 MB).
constexpr uint64_t kAliasMostBytes = 1u << 20;
constexpr bool AliasSizeTaken(uint32_t width, uint32_t height) {
  return width && height && uint64_t(width) * height * 4 <= kAliasMostBytes;
}

// The part of a destination its resolves have written, in guest texels.
struct ResolvedArea {
  uint32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
  bool gaps = false;  // the box holds texels no resolve wrote: it is not to be written to guest memory whole

  bool Empty() const { return x2 <= x1 || y2 <= y1; }
  bool Holds(uint32_t ax1, uint32_t ay1, uint32_t ax2, uint32_t ay2) const {
    return ax1 >= x1 && ay1 >= y1 && ax2 <= x2 && ay2 <= y2;
  }
  void Add(uint32_t ax1, uint32_t ay1, uint32_t ax2, uint32_t ay2) {
    if (ax2 <= ax1 || ay2 <= ay1)
      return;
    const ResolvedArea added{ax1, ay1, ax2, ay2};
    if (Empty() || added.Holds(x1, y1, x2, y2)) {
      *this = added;
      return;
    }
    if (Holds(ax1, ay1, ax2, ay2))
      return;
    const bool columns = ax1 == x1 && ax2 == x2 && ay1 <= y2 && ay2 >= y1;  // above or below, touching
    const bool rows = ay1 == y1 && ay2 == y2 && ax1 <= x2 && ax2 >= x1;     // left or right, touching
    gaps |= !columns && !rows;
    x1 = std::min(x1, ax1), y1 = std::min(y1, ay1);
    x2 = std::max(x2, ax2), y2 = std::max(y2, ay2);
  }
};

// A destination read as another format, by its page: whether its next resolve is copied back. Every one of up to 256 KB is
// (256x256). A larger one is until it turns out to be made every frame (8 frames running, or more than 24 times in 60 frames):
// then it is left on the host, as before the port, until it has rested for 120 frames.
class AliasFollow {
 public:
  bool Takes(uint64_t frame, uint64_t bytes) {
    if (bytes <= 256 * 1024)
      return true;
    if (used_ && frame - last_ > 120)
      *this = {};
    if (!used_ || frame - first_ >= 60)
      first_ = frame, count_ = 0;
    if (!used_ || frame != last_)
      running_ = used_ && frame == last_ + 1 ? running_ + 1 : 1;
    used_ = true;
    last_ = frame;
    ++count_;
    every_frame_ |= running_ >= 8 || count_ > 24;
    return !every_frame_;
  }

 private:
  uint64_t last_ = 0, first_ = 0;
  uint32_t running_ = 0, count_ = 0;
  bool used_ = false, every_frame_ = false;
};

// The host texel (one axis) a guest texel of a scaled destination takes: the one at its centre, as port 626's readback.
constexpr uint32_t AliasHostTexel(uint32_t guest, uint32_t guest_size, uint32_t host_size) {
  return std::min(host_size - 1, uint32_t((uint64_t(2 * guest + 1) * host_size) / (2 * uint64_t(guest_size))));
}

// A host texel as the bytes R G B A in the texture's byte order: what the resolve writes there on the 360. 'wide': 16 bits a
// channel, rounded to 8. 'swap': the host image holds red and blue exchanged. 'endian': the fetch constant's.
inline uint32_t AliasGuestWord(const uint8_t *texel, bool wide, bool swap, uint32_t endian) {
  uint8_t c[4];
  if (wide) {
    for (int i = 0; i < 4; ++i) {
      uint16_t v;
      std::memcpy(&v, texel + 2 * i, 2);
      c[i] = uint8_t((uint32_t(v) * 255u + 32767u) / 65535u);
    }
  } else {
    std::memcpy(c, texel, 4);
  }
  if (swap)
    std::swap(c[0], c[2]);
  uint32_t v;
  std::memcpy(&v, c, 4);
  switch (endian & 3) {
  case 1: return ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);  // 8in16
  case 2: return __builtin_bswap32(v);                                // 8in32
  case 3: return (v << 16) | (v >> 16);                               // 16in32
  default: return v;
  }
}

// Port 1322 (PES18-NX, JohnJames29, 2026-12-27): whether a resolve destination of 'bytes' guest bytes holds nothing guest memory (or
// the newer resolve destination at its address, 'newer_bytes', 0 when there is none) does not: textures.cpp,
// renut_release_replaced_resolves.
constexpr bool ResolveReplaced(uint64_t bytes, uint64_t newer_bytes, bool copied_back) {
  return copied_back || (bytes && newer_bytes >= bytes);
}

}  // namespace renut::gpu

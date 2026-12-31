/**
 * @file    renut_engine/gpu/render/readback_owner_rule.h
 * @brief   Port 1251 (nfsmw-nx and MPayne3-nx, 2026-12-26; reworked): who owns the guest memory a late resolve readback writes,
 *          and which pages it writes.
 *
 * A small resolve is copied back to guest memory when its slot's fence is waited, a frame or two after the game asked for it
 * (draw.cpp, sasrt_renut_resolve_readback and what followed it). On the 360 the GPU wrote it during the frame. In between the
 * game may have freed the texture and given its memory to something else, and the late write went over the new owner's data
 * (Max Payne 3 restarted itself in about half its runs after a checkpoint load with nier_resolve_level_readback on, none with it
 * off). A readback is written only when both of these say the memory is still the texture's:
 * - its header: the same address, format and size as when the game called Resolve, and not released since. nfsmw-nx's check. A
 *   header on the game's stack is gone when the function that built it returns and says nothing either way: not asked.
 * - the memory itself: each 4 KB page the readback writes is hashed when the game calls Resolve ('claimed') and again before the
 *   write. Another content means the CPU wrote there since: the page is the CPU's and every readback claimed until then is
 *   dropped; the next resolve makes its own. Our own writes are no such change: the page's expected content follows them (two
 *   frames of the same texture are usually outstanding).
 * Not seen: memory freed with its header left as it was, whose new owner has not written it yet.
 *
 * tools/tests/readback_owner_rule_test.cpp checks all of it.
 */
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace renut::gpu {

constexpr uint32_t kReadbackPageShift = 12;

// The pages (physical address >> 12) that a width x height block of 4-byte texels at (x, y) touches in a level that starts at
// 'guest_pa' and has 'guest_bytes' of storage (nothing is written past it). 'tile_at(x, y)' is the byte offset of a texel of a
// tiled level: a 32x32 tile of 4-byte texels is 4 KB in one piece. A page may be given more than once.
template <class TileAt, class F>
void ForReadbackPages(uint32_t guest_pa, uint64_t guest_bytes, bool tiled, uint32_t x, uint32_t y, uint32_t width,
                      uint32_t height, uint32_t pitch, TileAt &&tile_at, F &&f) {
  if (!width || !height || !guest_bytes)
    return;
  uint32_t last = UINT32_MAX;
  const auto span = [&](uint64_t at, uint64_t bytes) {
    if (at >= guest_bytes)
      return;
    const uint64_t end = std::min(at + bytes, guest_bytes);
    for (uint64_t p = (guest_pa + at) >> kReadbackPageShift; p <= (guest_pa + end - 1) >> kReadbackPageShift; ++p) {
      if (uint32_t(p) != last)
        f(last = uint32_t(p));
    }
  };
  if (tiled) {
    for (uint32_t ty = y >> 5; ty <= (y + height - 1) >> 5; ++ty)
      for (uint32_t tx = x >> 5; tx <= (x + width - 1) >> 5; ++tx)
        span(tile_at(tx << 5, ty << 5), 4096);
  } else {
    for (uint32_t row = 0; row < height; ++row)
      span((uint64_t(y + row) * pitch + x) * 4u, uint64_t(width) * 4u);
  }
}

// Whether two of a texture header's fetch constants (native-endian) name the same memory the same way: type, pitch and tiling;
// format, byte order, stacking and base address; size; dimension, packed tail and mip address. The sampler's bits (signs,
// clamps, filters, swizzle, the levels used) may differ.
constexpr bool SameReadbackHeader(const uint32_t was[6], const uint32_t now[6]) {
  constexpr uint32_t kMask[6] = {0xFFC00003u, 0xFFFFF4FFu, 0xFFFFFFFFu, 0u, 0u, 0xFFFFFE00u};
  for (int i = 0; i < 6; ++i)
    if ((was[i] ^ now[i]) & kMask[i])
      return false;
  return true;
}

enum class ReadbackHeader : uint8_t { Same, Unreadable, Released, Changed };
// The destination's header at the write. 'on_stack': the game built it on its stack. 'readable': its memory can still be read.
// 'was_referenced' / 'referenced': its reference count was not 0 at the resolve / is not now (a header filled in by hand may
// never have had one).
constexpr ReadbackHeader ReadbackHeaderNow(bool on_stack, bool readable, bool was_referenced, bool referenced,
                                           const uint32_t was[6], const uint32_t now[6]) {
  if (on_stack)
    return ReadbackHeader::Same;
  if (!readable)
    return ReadbackHeader::Unreadable;
  if (was_referenced && !referenced)
    return ReadbackHeader::Released;
  return SameReadbackHeader(was, now) ? ReadbackHeader::Same : ReadbackHeader::Changed;
}

// The pages' side. Not thread-safe: its user holds one lock over each group of calls and over the write itself (draw.cpp).
class ReadbackOwners {
 public:
  static constexpr size_t kMostPages = 1024;  // (4 MB; a game's readbacks use a few dozen)

  // A resolve that may be read back, as the game calls it: its number (never 0), then Claim for each page it would write.
  uint64_t Begin() { return ++last_; }
  void Claim(uint32_t page, uint64_t claim, uint64_t content) {
    if (pages_.size() >= kMostPages && !pages_.contains(page)) {
      pages_.clear();
      floor_ = claim - 1;  // what is outstanding can no longer be told from a stale one
    }
    const auto [it, made] = pages_.try_emplace(page, Page{content, floor_, claim});
    Page &p = it->second;
    if (!made && p.content != content) {
      p.stale = std::max(p.stale, claim - 1);  // the CPU wrote it since the earlier ones: they are dropped, this one is not
      p.content = content;
    }
    p.claimed = std::max(p.claimed, claim);
  }
  // Its readback queued (the render thread): a page the call did not claim (it knows less of the resolve) is claimed now.
  void Cover(uint32_t page, uint64_t claim, uint64_t content) {
    const auto it = pages_.find(page);
    if (it == pages_.end() || it->second.claimed < claim)
      Claim(page, claim, content);
  }
  // Before the write: whether 'page' is still the readback's, its content being 'content' now.
  bool Stands(uint32_t page, uint64_t claim, uint64_t content) {
    const auto it = pages_.find(page);
    if (it == pages_.end())
      return false;
    Page &p = it->second;
    if (p.content != content) {
      p.stale = last_;  // everything claimed until now was asked for before the CPU's write was seen
      p.content = content;
    }
    return claim > p.stale;
  }
  // After the write: what the page holds now.
  void Wrote(uint32_t page, uint64_t content) {
    if (const auto it = pages_.find(page); it != pages_.end())
      it->second.content = content;
  }
  size_t Pages() const { return pages_.size(); }

 private:
  struct Page {
    uint64_t content;  // what it must still hold: as claimed, or as our own last write left it
    uint64_t stale;    // the last claim the CPU's write overtook
    uint64_t claimed;  // the last claim
  };
  std::unordered_map<uint32_t, Page> pages_;
  uint64_t last_ = 0, floor_ = 0;
};

}  // namespace renut::gpu

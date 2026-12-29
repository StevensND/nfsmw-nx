// Port 618 (f3-nx v1.0.0 / v1.0.1, YottaImoto/F3NX 5c276b60; f3_resolve_lock_readback): the two rules of the save
// thumbnails' readback, apart so tools/tests/resolved_va_table_test.cpp checks them without the renderer.
//  - ResolvedVaTable: the header addresses of the textures a resolve has written, for the game thread's lock check without
//    the renderer's lock. Open addressing over kSlots words (0 empty, 1 a forgotten note), 16 probes from a hash of the
//    address; full along its probe, the home slot's note is replaced (the newest resolve counts, and no slot becomes
//    empty, so the chains stay whole). Lock-free. Hardened against F3NX's form: a note looks along the whole probe for the
//    address before it takes a free or forgotten slot, and a forget clears every note of the address on the probe (F3NX's
//    noted an address again into a forgotten slot ahead of its old note, and its forget cleared only the first: the old
//    note then answered "maybe" for a texture no resolve had written since, and its next lock read the GPU's copy back
//    over the guest's memory again; tools/tests/resolved_va_table_test.cpp has the case), and the home slot comes from
//    the hash's top bits (Home, below).
//  - GuestPixelWord: the readback's word (the bytes FF RR GG BB in memory: the guest pixel as an 8in32 texture holds it)
//    as the texture stores it, by its endian field (0 none, 1 8in16, 2 8in32, 3 16in32).
#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace renut::gpu::thumbnail {

template <uint32_t kSlots>
class ResolvedVaTable {
  static_assert(kSlots >= 16 && (kSlots & (kSlots - 1)) == 0, "a power of two, at least one probe's length");
  static constexpr uint32_t kBits = std::countr_zero(kSlots);

 public:
  static constexpr uint32_t kProbes = 16;

  void Note(uint32_t va) {
    if (va <= 1)
      return;
    for (int attempt = 0; attempt < 4; ++attempt) {
      // The whole probe first (up to an empty slot): noted already, or the first free or forgotten slot.
      uint32_t free_at = kSlots, free_seen = 0;
      for (uint32_t i = 0, at = Home(va); i < kProbes; ++i, at = (at + 1) & (kSlots - 1)) {
        const uint32_t v = slots_[at].load(std::memory_order_relaxed);
        if (v == va)
          return;
        if ((v == 0 || v == 1) && free_at == kSlots) {
          free_at = at;
          free_seen = v;
        }
        if (v == 0)
          break;
      }
      if (free_at == kSlots)
        break;  // full along its probe
      if (slots_[free_at].compare_exchange_strong(free_seen, va, std::memory_order_relaxed))
        return;
      // Another thread took that slot: look again.
    }
    slots_[Home(va)].store(va, std::memory_order_relaxed);
  }

  bool Maybe(uint32_t va) const {
    if (va <= 1)
      return false;
    for (uint32_t i = 0, at = Home(va); i < kProbes; ++i, at = (at + 1) & (kSlots - 1)) {
      const uint32_t v = slots_[at].load(std::memory_order_relaxed);
      if (v == va)
        return true;
      if (v == 0)
        return false;
    }
    return false;
  }

  void Forget(uint32_t va) {
    if (va <= 1)
      return;
    for (uint32_t i = 0, at = Home(va); i < kProbes; ++i, at = (at + 1) & (kSlots - 1)) {
      uint32_t v = slots_[at].load(std::memory_order_relaxed);
      if (v == va)
        slots_[at].compare_exchange_strong(v, 1u, std::memory_order_relaxed);  // every note of it on the probe
      else if (v == 0)
        return;
    }
  }

  // The product's top bits (Fibonacci hashing). F3NX's took its low bits ((va >> 4) * 2654435761 & (kSlots - 1)), which for
  // 4 KB-aligned addresses are a function of 4 bits of the address: 16 home slots, the probes overflowing at 256 notes.
  static uint32_t Home(uint32_t va) { return (va * 2654435761u) >> (32 - kBits); }

 private:
  std::atomic<uint32_t> slots_[kSlots] = {};
};

// The readback's word (bytes FF RR GG BB in memory) as the texture stores it, by its endian field.
inline uint32_t GuestPixelWord(uint32_t word, uint32_t endian) {
  if (endian == 2)
    return word;  // 8in32: the GPU's value is those bytes reversed, stored back reversed
  uint32_t v = __builtin_bswap32(word);  // the GPU's value: bytes BB GG RR FF
  if (endian == 1)
    v = ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);  // 8in16
  else if (endian == 3)
    v = (v << 16) | (v >> 16);  // 16in32
  return v;
}

// The texels [x1, x2) x [y1, y2) of a read-back ('words', rows of 'width') into a level of 32-bit texels, 'level_bytes' bytes at
// 'dest'; 'at' says at which byte a texel lies. How many lay outside the level and were left out.
template <typename At>
inline uint32_t StoreTexels(uint8_t* dest, uint64_t level_bytes, const uint32_t* words, uint32_t width, uint32_t x1, uint32_t y1, uint32_t x2,
                            uint32_t y2, uint32_t endian, At at) {
  uint32_t outside = 0;
  for (uint32_t y = y1; y < y2; ++y)
    for (uint32_t x = x1; x < x2; ++x) {
      const uint32_t v = GuestPixelWord(words[size_t(y) * width + x], endian);
      const uint64_t byte = at(x, y);
      if (byte + 4 > level_bytes)
        ++outside;
      else
        std::memcpy(dest + byte, &v, 4);
    }
  return outside;
}

}  // namespace renut::gpu::thumbnail

// Port 1653 (host code round 2, 2026-12-27): the constants on their way through the command stage's stream (banjo_renut_record.h PushGroups,
// PushSharedLines; played by banjo_renut_record.cpp), here so that a test drives both ends (tools/tests/stage_pushes_test.py).
//
// A draw's float constants were one command a run of groups, its shared constants one command for the lines and one more a run of them,
// each with 32 bytes of head. They are one command a buffer now: a word says which groups (or lines) follow, and they follow one
// behind the other. The thread that plays them makes the same updates as before: one a run of neighbours, in pieces of 1 KB.
//
// The guest's constants are swapped on that thread. It wrote them back into the stream, whose lines are the other thread's: each had to be
// taken over by this core before the store and by the other one before its next write there. Port 1656: plume turns them round on their way
// into the command words (Deko3DPushUniformSwapped, port 1666), so nothing here holds them in between.
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace banjo::renut_gpu::stage_pushes {

constexpr uint32_t kGroupBytes = 64;   // four registers (render/draw.cpp kConstantGroupBytes), and a line of the shared constants
constexpr uint32_t kGroupsUbo = 4352;  // a float constant buffer's size: 64 groups and what stands behind them (kFloatConstantsUboBytes)
constexpr uint32_t kPiece = 1024;      // plume's largest update (Deko3DPushUniform)

struct GroupsHead {
  uint64_t address;  // the buffer's, bit 0: a word whose exponent is all ones becomes zero
  uint64_t groups;   // group g is bit 63 - g; their guest bytes follow, the lowest group first
};
struct LinesHead {
  uint64_t address;
  uint32_t size;   // the whole block's: its last line may be a part of one
  uint32_t lines;  // line i is bit i (bits past the block's end: no bytes)
};
static_assert(sizeof(GroupsHead) == 16 && sizeof(LinesHead) == 16);

constexpr uint32_t LinesIn(uint32_t size) {  // the bits of a block's lines
  const uint32_t n = (size + kGroupBytes - 1) / kGroupBytes;
  return n >= 32 ? ~0u : (1u << n) - 1u;
}
// The bytes of the block's lines in 'lines'.
[[gnu::always_inline]] inline uint32_t LinesBytes(uint32_t size, uint32_t lines) {
  const uint32_t last = (size - 1) / kGroupBytes, short_by = (kGroupBytes - size % kGroupBytes) % kGroupBytes;
  return uint32_t(std::popcount(lines & LinesIn(size))) * kGroupBytes - ((lines >> last) & 1u) * short_by;
}

[[gnu::always_inline]] inline void Copy64(uint8_t *to, const uint8_t *from) {
#if defined(__aarch64__)
  const uint8x16_t a = vld1q_u8(from), b = vld1q_u8(from + 16), c = vld1q_u8(from + 32), d = vld1q_u8(from + 48);
  vst1q_u8(to, a);
  vst1q_u8(to + 16, b);
  vst1q_u8(to + 32, c);
  vst1q_u8(to + 48, d);
#else
  std::memcpy(to, from, 64);
#endif
}

// The guest's big-endian words at 'from' to 'to' in this machine's order; with 'kZero' a word whose exponent is all ones (an infinity, a NaN)
// as zero (render/draw.cpp CopyAndSwapGroup's rule). 'n' a multiple of 16; 'to' may be 'from'.
// (The test without a constant from memory: that line was nobody else's and had left the cache by the next draw.)
template <bool kZero>
[[gnu::always_inline]] inline void SwapWords(uint8_t *to, const uint8_t *from, uint32_t n) {
#if defined(__aarch64__)
  const uint32x4_t above = vdupq_n_u32(0xFF000000u);  // the sign shifted out: an exponent of all ones is this and more
  const auto word = [&](const uint8_t *p) {
    const uint32x4_t w = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p)));
    return vreinterpretq_u8_u32(kZero ? vbicq_u32(w, vcgeq_u32(vaddq_u32(w, w), above)) : w);
  };
  for (; n >= 64; n -= 64, from += 64, to += 64) {
    const uint8x16_t a = word(from), b = word(from + 16), c = word(from + 32), d = word(from + 48);
    vst1q_u8(to, a);
    vst1q_u8(to + 16, b);
    vst1q_u8(to + 32, c);
    vst1q_u8(to + 48, d);
  }
  for (; n >= 16; n -= 16, from += 16, to += 16)
    vst1q_u8(to, word(from));
#else
  for (uint32_t i = 0; i + 4 <= n; i += 4) {
    uint32_t w;
    std::memcpy(&w, from + i, 4);
    w = __builtin_bswap32(w);
    if (kZero && w + w >= 0xFF000000u)
      w = 0;
    std::memcpy(to + i, &w, 4);
  }
#endif
}

// 'size' guest bytes at 'from', handed to push(offset, bytes, size) in pieces of 1 KB.
template <typename Push>
[[gnu::always_inline]] inline void InPieces(uint32_t offset, const uint8_t *from, uint32_t size, Push &&push) {
  for (; size > kPiece; offset += kPiece, from += kPiece, size -= kPiece) [[unlikely]]
    push(offset, from, kPiece);
  push(offset, from, size);
}

// A groups' command: push(address, offset, bytes, size, zero) for each run of neighbours, the bytes as the guest has them; 'zero': a word whose
// exponent is all ones becomes zero.
template <typename Push>
[[gnu::always_inline]] inline void PlayGroups(const GroupsHead &head, const uint8_t *from, Push &&push) {
  const uint64_t address = head.address & ~uint64_t(1);
  const bool zero = head.address & 1u;
  for (uint64_t rest = head.groups; rest;) {
    const uint32_t first = uint32_t(std::countl_zero(rest)), count = uint32_t(std::countl_one(rest << first));
    const uint32_t size = count * kGroupBytes;
    InPieces(first * kGroupBytes, from, size, [&](uint32_t offset, const uint8_t *bytes, uint32_t n) { push(address, offset, bytes, n, zero); });
    from += size;
    rest &= rest + (uint64_t(1) << (64 - first - count));  // (the run's bits carried out)
  }
}

// The lines' command: push(offset, bytes, size) for each run of neighbours, the bytes as they are; and into 'own', this thread's copy of the
// block (null: none).
template <typename Push>
[[gnu::always_inline]] inline void PlayLines(const LinesHead &head, const uint8_t *from, uint8_t *own, Push &&push) {
  const uint32_t size = head.size;
  for (uint32_t rest = head.lines & LinesIn(size); rest;) {
    const uint32_t first = uint32_t(std::countr_zero(rest)), at = first * kGroupBytes;
    const uint32_t count = uint32_t(std::countr_one(rest >> first));
    const uint32_t end = at + count * kGroupBytes < size ? at + count * kGroupBytes : size;
    push(at, from, end - at);
    if (own) [[likely]] {
      uint32_t to = at;
      for (; to + kGroupBytes <= end; to += kGroupBytes, from += kGroupBytes)
        Copy64(own + to, from);
      for (; to < end; to += 16, from += 16)  // (a block's size is a multiple of 16)
        std::memcpy(own + to, from, 16);
    } else {
      from += end - at;
    }
    rest &= rest + (1u << first);
  }
}

}  // namespace banjo::renut_gpu::stage_pushes

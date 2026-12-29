// Port 1411 (host code round, 2026-12-27): how a marked delta's bytes are written (backend/queued.cpp MarkedDelta), apart
// from the device's layout, so that tools/tests/delta_write_test.cpp checks them against the loops they replaced:
//  - the header's chunk bits are the touch bits moved up by the first chunk's number (a shift, not a table's byte, two
//    shifts, a load, an OR and a store a chunk);
//  - a stage's float constant groups are compared with the shadow's and copied in one pass (the bytes just loaded for the
//    compare are the ones stored), not in a pass that compares and a second one that loads them again.
//  - a chunk is loaded once for its two copies (the delta's and the shadow's; the compiler cannot know that the shadow is
//    not the device, and loaded it again).
// The bytes written, their order and the masks are the same.
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>

#include "renut_engine/gpu/line_compare.h"

#if defined(__aarch64__)
#define RENUT_DELTA_WRITE_NEON 1  // (the PC's test defines it itself, with simde's names for the intrinsics)
#endif

namespace renut::gpu::delta_write {

constexpr uint32_t kUnit = 64;  // a chunk, and a constant group

// DeltaHeader::chunks for the touch bits 'bits', where touch bit b is chunk 'first' + b (0 < first < 64).
struct ChunkBits {
  uint64_t word[2];
};
constexpr ChunkBits ChunkBitsOf(uint64_t bits, uint32_t first) {
  return {{bits << first, bits >> (64 - first)}};
}

// The bits set in three masks together.
inline uint32_t PopCount3(uint64_t a, uint64_t b, uint64_t c) {
#if defined(RENUT_DELTA_WRITE_NEON)  // (one trip to the vector registers and back, not three)
  const uint8x16_t ab = vreinterpretq_u8_u64(vcombine_u64(vcreate_u64(a), vcreate_u64(b)));
  const uint8x16_t cc = vreinterpretq_u8_u64(vcombine_u64(vcreate_u64(c), vcreate_u64(0)));
  return vaddvq_u8(vaddq_u8(vcntq_u8(ab), vcntq_u8(cc)));  // (at most 192: a byte holds it)
#else
  return uint32_t(std::popcount(a) + std::popcount(b) + std::popcount(c));
#endif
}

// 64 bytes to two places, loaded once.
[[gnu::always_inline]] inline void CopyUnitTwice(const uint8_t *from, uint8_t *to_a, uint8_t *to_b) {
#if defined(RENUT_DELTA_WRITE_NEON)
  const uint8x16x4_t x = vld1q_u8_x4(from);
  vst1q_u8_x4(to_a, x);
  vst1q_u8_x4(to_b, x);
#else
  std::memcpy(to_a, from, kUnit);
  std::memcpy(to_b, from, kUnit);
#endif
}

// The chunks of 'bits' (touch bits, all of them whole chunks; offset(b): bit b's place in the device), lowest first, into
// the delta at 'to' and into the shadow. Behind the last one written.
template <typename Offset>
[[gnu::always_inline]] inline uint8_t *WriteChunks(uint64_t bits, const uint8_t *now, uint8_t *was, uint8_t *to,
                                                   Offset &&offset) {
  for (; bits; bits &= bits - 1) {
    const size_t at = offset(uint32_t(std::countr_zero(bits)));
    CopyUnitTwice(now + at, was + at, to);
    to += kUnit;
#if defined(__GNUC__) || defined(__clang__)
    asm("" : "+r"(to));  // (else the end is worked out again behind the loop, from a count of the bits)
#endif
  }
  return to;
}

// Port 1633 (host code round 2, 2026-12-27): the same into the delta alone; in the shadow's place the low half of the copy's address,
// one for each bit ('sent'), from which it can be fetched while the delta's bytes are kept (backend/queued.cpp SettleShadow): the
// core stores 8 bytes a cycle, and a chunk's second copy was 64 more, read again at one draw in 256.
template <typename Offset>
[[gnu::always_inline]] inline uint8_t *WriteChunksNoted(uint64_t bits, const uint8_t *now, uint32_t *sent, uint8_t *to, Offset &&offset) {
  for (; bits; bits &= bits - 1) {
    const uint32_t b = uint32_t(std::countr_zero(bits));
    sent[b] = uint32_t(reinterpret_cast<uintptr_t>(to));
#if defined(RENUT_DELTA_WRITE_NEON)
    vst1q_u8_x4(to, vld1q_u8_x4(now + offset(b)));
#else
    std::memcpy(to, now + offset(b), kUnit);
#endif
    to += kUnit;
#if defined(__GNUC__) || defined(__clang__)
    asm("" : "+r"(to));  // (as above)
#endif
  }
  return to;
}

// Port 1815 (2026-12-27, renut_direct_held_marks): the chunks and the groups as they are, one behind the other at 'to', nothing compared and nothing
// kept of them: whoever takes them out again looks at what they change (PutChangedGroups). Behind the last one written.
template <typename Offset>
[[gnu::always_inline]] inline uint8_t *CopyChunks(uint64_t bits, const uint8_t *now, uint8_t *to, Offset &&offset) {
  for (; bits; bits &= bits - 1) {
    const uint32_t at = offset(uint32_t(std::countr_zero(bits)));
#if defined(RENUT_DELTA_WRITE_NEON)
    vst1q_u8_x4(to, vld1q_u8_x4(now + at));
#else
    std::memcpy(to, now + at, kUnit);
#endif
    to += kUnit;
#if defined(__GNUC__) || defined(__clang__)
    asm("" : "+r"(to));  // (as above)
#endif
  }
  return to;
}
[[gnu::always_inline]] inline uint8_t *CopyGroups(uint64_t dirty, const uint8_t *now, uint8_t *to) {
  while (dirty) {
    const uint32_t group = uint32_t(std::countl_zero(dirty));
    dirty &= ~((uint64_t(1) << 63) >> group);
#if defined(RENUT_DELTA_WRITE_NEON)
    vst1q_u8_x4(to, vld1q_u8_x4(now + size_t(group) * kUnit));
#else
    std::memcpy(to, now + size_t(group) * kUnit, kUnit);
#endif
    to += kUnit;
  }
  return to;
}

// The groups of 'dirty' (bit 63 - group, group 0 first) that differ from the shadow's: into the delta at 'to' and into
// the shadow. 'now' and 'was': group 0 in the device and in the shadow.
struct Groups {
  uint8_t *to;     // behind the last one written
  uint64_t taken;  // those written
};
// The shadow's lines of 'dirty' asked for (a hint).
[[gnu::always_inline]] inline void AskGroups(uint64_t dirty, const uint8_t *was) {
  for (uint64_t m = dirty; m; m &= m - 1)
    __builtin_prefetch(was + size_t(63 - std::countr_zero(m)) * kUnit);
}
// 'asked': the caller has done that already (port 1841).
template <bool kNeon>
inline Groups WriteChangedGroups(uint64_t dirty, const uint8_t *now, uint8_t *was, uint8_t *to, bool asked = false) {
  // ssasr-nx (2026-11-27, loads batch M8): every line asked for first (port 1633: the shadow's; the device's are the ones the setters have
  // just written)
  if (!asked && (dirty & (dirty - 1)))
    AskGroups(dirty, was);
  uint64_t taken = 0;
  while (dirty) {
    const uint32_t group = uint32_t(std::countl_zero(dirty));
    const uint64_t bit = (uint64_t(1) << 63) >> group;
    dirty &= ~bit;
    const uint8_t *const a = now + size_t(group) * kUnit;
    uint8_t *const b = was + size_t(group) * kUnit;
#if defined(RENUT_DELTA_WRITE_NEON)
    if constexpr (kNeon) {
      const uint8x16x4_t x = vld1q_u8_x4(a);
      const uint8x16x4_t y = vld1q_u8_x4(b);
      const uint8x16_t d = vorrq_u8(vorrq_u8(veorq_u8(x.val[0], y.val[0]), veorq_u8(x.val[1], y.val[1])),
                                    vorrq_u8(veorq_u8(x.val[2], y.val[2]), veorq_u8(x.val[3], y.val[3])));
      if (vmaxvq_u32(vreinterpretq_u32_u8(d)) == 0)
        continue;
      vst1q_u8_x4(to, x);
      vst1q_u8_x4(b, x);
      to += kUnit;
      taken |= bit;
      continue;
    }
#endif
    if (!banjo::renut_gpu::Line64DiffersPlain(a, b))
      continue;
    std::memcpy(to, a, kUnit);
    std::memcpy(b, a, kUnit);
    to += kUnit;
    taken |= bit;
  }
  return {to, taken};
}

// Port 1800 (the direct mode: the thread that draws has the renderer's copy of the device in its own cache): the groups of 'dirty' put into
// that copy at 'to' (group 0), each loaded and stored once. The mask of those that were different there.
// Port 1815: 'now(group)' is where a group's new bytes are, asked in the groups' order.
template <typename Now>
[[gnu::always_inline]] inline uint64_t PutChangedGroupsFrom(uint64_t dirty, Now &&now, uint8_t *to) {
  uint64_t taken = 0;
  while (dirty) {
    const uint32_t group = uint32_t(std::countl_zero(dirty));
    const uint64_t bit = (uint64_t(1) << 63) >> group;
    dirty &= ~bit;
    const uint8_t *const a = now(group);
    uint8_t *const b = to + size_t(group) * kUnit;
#if defined(RENUT_DELTA_WRITE_NEON)
    const uint8x16x4_t x = vld1q_u8_x4(a);
    const uint8x16x4_t y = vld1q_u8_x4(b);
    const uint8x16_t d = vorrq_u8(vorrq_u8(veorq_u8(x.val[0], y.val[0]), veorq_u8(x.val[1], y.val[1])),
                                  vorrq_u8(veorq_u8(x.val[2], y.val[2]), veorq_u8(x.val[3], y.val[3])));
    vst1q_u8_x4(b, x);  // (the same bytes where nothing changed)
    taken |= vmaxvq_u32(vreinterpretq_u32_u8(d)) ? bit : 0;
#else
    if (!banjo::renut_gpu::Line64DiffersPlain(a, b))
      continue;
    std::memcpy(b, a, kUnit);
    taken |= bit;
#endif
  }
  return taken;
}
inline uint64_t PutChangedGroups(uint64_t dirty, const uint8_t *now, uint8_t *to) {
  return PutChangedGroupsFrom(dirty, [now](uint32_t group) { return now + size_t(group) * kUnit; }, to);
}

}  // namespace renut::gpu::delta_write

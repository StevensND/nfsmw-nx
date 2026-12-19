// Beautiful Katamari: SDK library natives ported from Project Gotham Racing 4 (pgr4_sdk_audio_c2_natives.h) by tools/port_natives.py.
// Written by that tool: do not edit. Only the natives whose function is the same instruction sequence in both
// games are here, with every guest address replaced by Katamari's; helpers come along when all their addresses map.
#pragma once

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <rex/ppc/diet_ops.h>

#include <rex/ppc/context.h>
#include <simde/x86/sse2.h>
#include <simde/x86/sse4.1.h>
#include "cpu/banjo_hot_common.h"

#ifndef PGR4_C2_HIT
#define PGR4_C2_HIT(n) ((void)0)  // the test's branch coverage hook
#endif

namespace banjo::hand {

namespace pgr4_sdk_audio_c2 {

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;

[[gnu::always_inline]] inline u32 Ld32(const u8* p) { u32 v; std::memcpy(&v, p, 4); return __builtin_bswap32(v); }
[[gnu::always_inline]] inline void St32(u8* p, u32 v) { v = __builtin_bswap32(v); std::memcpy(p, &v, 4); }
[[gnu::always_inline]] inline float LdF(const u8* p) { return std::bit_cast<float>(Ld32(p)); }
// A float as lfs then stfs leave it: a signalling NaN comes out quiet.
[[gnu::always_inline]] inline u32 QuietBits(u32 w) {
  return ((w & 0x7F800000u) == 0x7F800000u && (w & 0x007FFFFFu)) ? (w | 0x00400000u) : w;
}
[[gnu::always_inline]] inline u32 GetW(u8* base, u32 a) { return Ld32(::banjo::hot::Raw(base, a)); }
[[gnu::always_inline]] inline u32 GetB(u8* base, u32 a) { return *::banjo::hot::Raw(base, a); }
[[gnu::always_inline]] inline double GetFd(u8* base, u32 a) { return double(LdF(::banjo::hot::Raw(base, a))); }  // lfs

// [a, a + n) is one stretch of host memory (no wrap round 4 GB, not across the physical-view boundary). n >= 1.
[[gnu::always_inline]] inline bool Straight(u32 a, u64 n) {
  if (u64(a) + n > 0x100000000ull) return false;
  return ::banjo::hot::PhysOff(a) == ::banjo::hot::PhysOff(u32(a + n - 1u));
}
// [a, a + an) and [b, b + bn) share a byte (both Straight).
[[gnu::always_inline]] inline bool Overlap(u32 a, u64 an, u32 b, u64 bn) { return u64(a) < u64(b) + bn && u64(b) < u64(a) + an; }
// The store cards of `count` consecutive stores of `size` bytes from `a` (each store marks the page of its first byte).
[[gnu::always_inline]] inline void CardStores(u8* base, u32 a, u32 count, u32 size) {
  if (count) ::banjo::hot::Card(base, a, (count - 1) * size + 1);
}
// A decline after the flush mode was switched: put the host's mode back (the original then runs from the state it was called in).
[[gnu::always_inline]] inline bool DeclineFlush(PPCContext& ctx, u32 csr0) {
  if (ctx.fpscr.csr != csr0) [[unlikely]] {
    ctx.fpscr.csr = csr0;
    ctx.fpscr.setcsr(csr0);
  }
  return false;
}

inline constexpr u32 kMaxChans = 8;
inline constexpr u32 kMaxOut = 256;  // output samples a call may make (a row is 1024 bytes: 256 floats)

// ---------------------------------------------------------------------------------------------------------------------
// What the kernels are (decoded from the instructions; one kernel per format and channel layout, the same code shape):
// a sample-rate converter with linear interpolation. The source block (r3): +0 data, +4 frames, +8 frame position, +13 channels
// (byte), +20 output, +24 its samples, +28 its position, +36 gain, +40 target gain, +44 step (float), +48 fraction (float),
// +52 + 4 c the history sample of channel c (a float). A 32.32 fixed position P = fctidz(fraction * 2^32), step S =
// fctidz(step * 2^32). room = samples - outpos (signed word), d = (target - g) * vrefp(float(room)) (vector ops, flush mode on).
// For each output sample (while room > 0), one value per channel c, with g the gain of this sample:
//   a, b = the two neighbouring input samples (while P < 0: a = the history sample, b = the first frame; later a = frame idx,
//          b = frame idx + 1, idx = P >> 32), f = float(rotr32(low32(P), 1)) / 2^31 (the vector right shift by one bit of the
//          splatted word: word 1 of the result), and the value  b (f g) + a (f (-g)) + a g  (vmsum3fp128 = _mm_dp_ps 0xEF of
//          [b, a, a, a] and [f g, f (-g), g, g]), written to row c (1024 bytes apart) of the output; then P += S, g += d.
//   The phase while P < 0 ends when P >= 0 or room = 0; the next ends at the frame before the last (idx >= frames - position - 1)
//   or at room = 0. If room is left: idx = last frame: the history words become that frame (lfs/stfs; the integer formats
//   convert as the SDK does) and idx moves on; idx beyond the frame count: P is moved back by the frames missing.
//   Then gain, fraction (float of P - (idx << 32), times 2^-32), position = min((end of input - data) / (channels * sample
//   bytes), frames) (divwu) and output position = min((end of output - output) / 4, samples) are stored.
// Samples (lvlx words: bytes beyond the 16-byte block are zero): float: the word as it is; int16 big-endian: the first
//   halfword, sign-extended (vupkhsh), vcfsx 15; uint8: the byte + 0x80 as a signed byte (vupkhsb, vupkhsh), vcfsx 7; int16
//   little-endian: vperm with the mask at 0x8224.... (01 00 1f 1f ...) puts the halfword's two bytes swapped into the high
//   halfword of a word (low halfword zero, from a zero vector), vcfsx 31. The history conversion at the end: float: the word
//   (quiet), int16 (both byte orders): fmuls(float(x), k) with k the float at 0x8222.... (2^-15), uint8: fmuls(fsubs(float(x),
//   b), k) with b the float at 0x8218.... (128) and k the float at 0x821B.... (1/128). The 1.0 the fraction scale divides is
//   the double at 0x8200.....
// Declined (all before anything is written): the state block not 4-aligned or the output not 4-aligned (the lvlx / stvewx forms
//   round the address down), r1 not 16-aligned (the original passes the room and the position through lvlx loads of its red
//   zone), channels = 0 (the original's divwu traps), more than 8 channels, room < 0 (the original then keeps producing), more
//   than 256 output samples (the rows would overlap), a negative step (the original then reads before the data), a fixed
//   position or step too large for the 64-bit sums to be taken as plain, ranges that are not one stretch of memory, the output
//   or the input or the state block over the original's red zone, the output over the input or the state block, the input over
//   the state block, a denormal gain or target gain, the little-endian mask not what it is in the image, and any NaN in the
//   results or in the final gain (which of two NaN operands a host operation returns follows its operand order, which the
//   compiler may swap in commutative operations: the original's NaN payload is not reproducible in general, so the original runs).
// Reads that a successful call makes are inside [data position, + max(frames left, 1) frames): the range that is checked.
// ---------------------------------------------------------------------------------------------------------------------

// One sample of one channel as the vector code takes it from address `hp` (guest address `ea`, for the lvlx block edge).
struct FmtFloat {
  static constexpr u32 kShift = 2;
  [[gnu::always_inline]] static bool Ok(u8*) { return true; }
  [[gnu::always_inline]] static float Elt(const u8* hp, u32 ea) {
    const u32 m = ea & 15u;
    if (m <= 12u) return std::bit_cast<float>(Ld32(hp));
    u32 w = 0;
    for (u32 i = 0; i < 4; ++i) w = (w << 8) | (m + i < 16u ? u32(hp[i]) : 0u);
    return std::bit_cast<float>(w);
  }
  struct K {};
  static K Consts(u8*) { return {}; }
  // The history word that the frame at `hp` makes (lfs / stfs).
  [[gnu::always_inline]] static u32 Hist(const u8* hp, const K&) { return QuietBits(Ld32(hp)); }
};
}  // namespace pgr4_sdk_audio_c2
// A switched-off native declines always (the recompiled original runs).
#define PGR4_SDK_AUDIO_C2_NATIVE_OFF(ADDR)                                                                    \
  namespace n_##ADDR {                                                                                        \
  template <class S>                                                                                          \
  [[gnu::always_inline]] inline bool Native(PPCContext&, uint8_t*, S&) { return false; }                      \
  }
}  // namespace banjo::hand
// Beautiful Katamari: SDK library natives ported from Project Gotham Racing 4 (pgr4_sdk_audio_natives.h) by tools/port_natives.py.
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
#include "cpu/banjo_hot_common.h"

namespace banjo::hand {

namespace pgr4_sdk_audio {

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;

[[gnu::always_inline]] inline u32 Ld32(const u8* p) { u32 v; std::memcpy(&v, p, 4); return __builtin_bswap32(v); }
[[gnu::always_inline]] inline void St32(u8* p, u32 v) { v = __builtin_bswap32(v); std::memcpy(p, &v, 4); }
[[gnu::always_inline]] inline float LdF(const u8* p) { return std::bit_cast<float>(Ld32(p)); }
// A float as lfs then stfs leave it: a signalling NaN comes out quiet (the double conversions in between set the quiet bit;
// written out so that no compiler may fold the round trip away).
[[gnu::always_inline]] inline u32 QuietBits(u32 w) {
  return ((w & 0x7F800000u) == 0x7F800000u && (w & 0x007FFFFFu)) ? (w | 0x00400000u) : w;
}
[[gnu::always_inline]] inline float LdFQ(const u8* p) { return std::bit_cast<float>(QuietBits(Ld32(p))); }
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

// The store cards of `count` consecutive stores of `size` bytes from `a`: each store marks the page of its first byte
// (a store running into the next page marks only its first), as the generated REX_CARD does.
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

// Compiler fences for the flush-mode switches (ctx.fpscr.enableFlushMode... / disableFlushMode...). The switch is an `msr fpcr` /
// ldmxcsr that the compiler does not order against float arithmetic: it may move an operation across it (seen on GCC 16 -O2: a
// scalar multiply moved below the switch to flush-on), and then a denormal operand gives another result (a flushed zero, the sign
// of a zero) than the original, which runs each operation under the mode its guest instruction order gives. A fence is an empty
// asm volatile that takes the value as an in-out operand: the value must be complete at that point, and every operation that uses
// the fenced value comes after it, in the order of the volatile asms (and so of the switches). Rules used in this file:
//   * a float value that the original computes BEFORE a switch and uses after it is fenced just before the switch;
//   * a float word loaded AFTER a switch (and converted: lfs is a float to double conversion, which a flush mode changes) is
//     fenced as the raw integer word, before the conversion (GetFdF), and a pointer the loop loads samples through is fenced
//     after the switch (FenceP), so that no operation on it runs before the switch;
//   * a vector built from a fenced scalar is fenced again after the switch (the vector operations use it).
// With REX_FPCR_ONE_MODE (the Switch build: one flush mode for the whole run, the switches compile to nothing) the fences are nothing.
#if defined(REX_FPCR_ONE_MODE)
#define PGR4_SDK_AUDIO_FENCE(x) ((void)0)
#define PGR4_SDK_AUDIO_FENCE_INT(x) ((void)0)
#elif defined(__aarch64__)
#define PGR4_SDK_AUDIO_FENCE(x) __asm__ volatile("" : "+w"(x))
#define PGR4_SDK_AUDIO_FENCE_INT(x) __asm__ volatile("" : "+r"(x))
#else
#define PGR4_SDK_AUDIO_FENCE(x) __asm__ volatile("" : "+x"(x))
#define PGR4_SDK_AUDIO_FENCE_INT(x) __asm__ volatile("" : "+r"(x))
#endif
[[gnu::always_inline]] inline u32 FenceW(u32 w) { PGR4_SDK_AUDIO_FENCE_INT(w); return w; }
[[gnu::always_inline]] inline const u8* FenceP(const u8* p) { PGR4_SDK_AUDIO_FENCE_INT(p); return p; }
[[gnu::always_inline]] inline double FenceD(double x) { PGR4_SDK_AUDIO_FENCE(x); return x; }
// lfs after a switch: the word is fenced, then converted to a double (the conversion runs under the mode of the switch before it).
[[gnu::always_inline]] inline double GetFdF(u8* base, u32 a) { return double(std::bit_cast<float>(FenceW(GetW(base, a)))); }
// fcfid of a signed integer then frsp (the original's std / lfd / fcfid / frsp): the exact fcfid result is fenced after the switch.
[[gnu::always_inline]] inline double IntToSingle(int64_t v) { return double(float(FenceD(double(v)))); }

// The state word the dispatchers and kernels read (the voice's source block, r3): +0 the data, +4 its frames, +8 the
// frame position, +13 the channels (byte), +20 the output, +24 its samples (per channel), +28 the output position,
// +36 / +40 the gain now / its target (floats), +44 the step, +48 the fraction.
inline constexpr u32 kStateBytes = 56;
// The natives take at most 256 frames (the engine's block) and 8 channels a call: the outputs are made in a local array first.
inline constexpr u32 kMaxFrames = 256;
inline constexpr u32 kMaxChans = 8;


// ---------------------------------------------------------------------------------------------------------------------
// The unity-rate sources (XAudio's source voice at the output rate: no sample-rate conversion): for each of three sample
// formats (32-bit float, 16-bit signed, 8-bit unsigned PCM) five kernels, any channel count (the first), 1, 2, 4 and 6
// channels:
//   float  8242...., 8242...., 8242...., 8242...., 8242....
//   s16    8242...., 8242...., 8242...., 8242...., 8242....
//   u8     8242...., 8242...., 8242...., 8242...., 8242....
// They have no direct caller (the tables at 0x820F.... and 0x820F....: the dispatchers 8242.... / 8242.... / 8242.... / ...
// call the 1- and 2-channel float ones, and the kernels of the other formats, when their vector path does not apply).
// Each multiplies the interleaved input frames by a gain that ramps toward the target and writes the channels
// deinterleaved, 1024 bytes apart (256 floats a channel), advancing the voice's position words:
//   n = min(frames - position, samples - outpos) (signed words); the ramp step d = (target - g) / float(samples - outpos)
//   (fsubs, fdivs; the divisor is the room, not n); for each of n frames, for each channel c:
//     float: out = fmuls(in, g);  s16: out = fmuls(fmuls(float(in), k), g);  u8: out = fmuls(fmuls(fsubs(float(in), b), k), g)
//   then g = fadds(d, g). Afterwards position = min((in end - data) / (bytes of a frame), frames) (divwu, unsigned min),
//   gain = g, outpos = min((out end - output) / 4, samples) (unsigned min).
//   The constants are read from the image as the original reads them: k = the float at 0x8222.... (s16: 2^-15), and for u8
//   b = the float at 0x8218.... (128) and k = the float at 0x821B.... (1/128).
// Declined: n <= 0 (the original counts down from n and never stops), channels = 0 (the original's divwu traps), n above
// 65,536, more than 256 frames with more than one output channel (the channels' ranges would overlap), ranges that are
// not one stretch of memory, the output over the input or over the state block.
// The kernels leave r3 as it came; scratch registers and the stack below r1 are not reproduced. Flush mode: off (the
// scalar float unit, as the original's first lfs sets it).
struct FmtFloat {
  static constexpr u32 kShift = 2;
  struct K {};
  static K Consts(u8*) { return {}; }
  [[gnu::always_inline]] static double In(const u8* p, const K&) { return double(LdFQ(p)); }
  [[gnu::always_inline]] static float History(const u8* p, const K&) { return LdFQ(p); }
  [[gnu::always_inline]] static void Finish(u8* p, float h, const K&) { St32(p, QuietBits(std::bit_cast<u32>(h))); }
  [[gnu::always_inline]] static u32 Out(const u8* p, const K& k, double g) { return std::bit_cast<u32>(float(REX_FMULS(In(p, k), g))); }
};

template <class F, u32 C, class S>
[[gnu::always_inline]] inline bool Unity(PPCContext& ctx, u8* base, S& s) {
  const u32 st = ctx.r3.u32;
  if (!Straight(st, kStateBytes)) [[unlikely]] return false;
  const u32 pos = GetW(base, st + 8);
  const u32 ch = GetB(base, st + 13);
  const u32 outpos = GetW(base, st + 28);
  const u32 cap = GetW(base, st + 24);
  const u32 frames = GetW(base, st + 4);
  const u32 outbuf = GetW(base, st + 20);
  const u32 inbuf = GetW(base, st + 0);
  const int32_t avail = int32_t(frames - pos), room = int32_t(cap - outpos);
  const int32_t n = avail < room ? avail : room;
  constexpr u32 kC = C;
  const u32 chans = kC ? kC : ch;  // the frame stride in samples; the output channels
  if (n <= 0 || n > int32_t(kMaxFrames) || ch == 0 || chans > kMaxChans) [[unlikely]] return false;
  constexpr u32 sh = F::kShift;
  const u32 inptr = u32(u32(int32_t(ch) * int32_t(pos)) << sh) + inbuf;
  const u32 outptr = (outpos << 2) + outbuf;
  const u64 in_bytes = (u64(n) * chans) << sh;
  const u64 out_bytes = u64(chans - 1) * 1024 + u64(n) * 4;
  if (!Straight(inptr, in_bytes) || !Straight(outptr, out_bytes)) [[unlikely]] return false;
  if (Overlap(outptr, out_bytes, inptr, in_bytes) || Overlap(outptr, out_bytes, st, kStateBytes)) [[unlikely]] return false;
  const u8* ip = ::banjo::hot::Raw(base, inptr);
  const u32 csr0 = ctx.fpscr.csr;
  ctx.fpscr.disableFlushMode();
  // Fences (see PGR4_SDK_AUDIO_FENCE): every float operand is taken after the switch; the constants, the gain and the target as
  // fenced words, the sample pointer fenced so that the sample conversions of the loop cannot run before the switch.
  ip = FenceP(ip);
  const typename F::K k = F::Consts(base);
  double g = GetFdF(base, st + 36);
  const double target = GetFdF(base, st + 40);
  const double d = REX_FDIVS(REX_FSUBS(target, g), IntToSingle(int64_t(room)));
  // The outputs first (a NaN anywhere declines: which NaN a two-NaN operation returns follows the host's operand order).
  u32 w[kMaxChans * kMaxFrames];
  u32 nan = 0;
  constexpr u32 step = 1u << sh;
  for (int32_t i = 0; i < n; ++i) {
    for (u32 c = 0; c < chans; ++c) {
      const u32 v = F::Out(ip + step * c, k, g);
      nan |= u32((v << 1) > 0xFF000000u);
      w[c * kMaxFrames + u32(i)] = v;
    }
    ip += step * chans;
    g = REX_FADDS(d, g);
  }
  const u32 gw = std::bit_cast<u32>(float(g));
  if (nan | u32((gw << 1) > 0xFF000000u)) [[unlikely]] return DeclineFlush(ctx, csr0);
  for (u32 c = 0; c < chans; ++c)
    if (!s.Note(outptr + c * 1024u, u32(n) * 4u)) [[unlikely]] return true;
  if (!s.Note(st + 8, 4) || !s.Note(st + 28, 4) || !s.Note(st + 36, 4)) [[unlikely]] return true;
  u8* op = ::banjo::hot::Raw(base, outptr);
  for (u32 c = 0; c < chans; ++c) {
    for (u32 i = 0; i < u32(n); ++i) St32(op + c * 1024u + 4u * i, w[c * kMaxFrames + i]);
    CardStores(base, outptr + c * 1024u, u32(n), 4);
  }
  const u32 in_end = inptr + u32(in_bytes);
  const u32 out_end = outptr + u32(n) * 4u;
  const u32 q = (in_end - inbuf) / (ch << sh);
  const u32 newpos = q < frames ? q : frames;
  const u32 o = (out_end - outbuf) >> 2;
  const u32 newout = o < cap ? o : cap;
  St32(::banjo::hot::Raw(base, st + 8), newpos);
  ::banjo::hot::Card(base, st + 8, 4);
  St32(::banjo::hot::Raw(base, st + 36), gw);
  ::banjo::hot::Card(base, st + 36, 4);
  St32(::banjo::hot::Raw(base, st + 28), newout);
  ::banjo::hot::Card(base, st + 28, 4);
  return true;
}
}  // namespace pgr4_sdk_audio

// Kill switches: PGR4_SDK_AUDIO_OFF (all) or PGR4_SDK_AUDIO_OFF_<ADDRESS> (one) make the native decline always.
#define PGR4_SDK_AUDIO_NATIVE_UNITY(ADDR, FMT, C)                                                          \
  namespace n_##ADDR {                                                                                     \
  template <class S>                                                                                       \
  [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {             \
    if constexpr (PGR4_K_##ADDR) return ::banjo::hand::pgr4_sdk_audio::Unity<::banjo::hand::pgr4_sdk_audio::FMT, C>(ctx, base, s); \
    else return false;                                                                                     \
  }                                                                                                        \
  }

#if defined(PGR4_SDK_AUDIO_OFF)
#define PGR4_SDK_AUDIO_ALL_ON false
#else
#define PGR4_SDK_AUDIO_ALL_ON true
#endif

#if defined(PGR4_SDK_AUDIO_OFF_8254B660)
#define PGR4_K_8254B660 false
#else
#define PGR4_K_8254B660 PGR4_SDK_AUDIO_ALL_ON
#endif
#if defined(PGR4_SDK_AUDIO_OFF_8254B778)
#define PGR4_K_8254B778 false
#else
#define PGR4_K_8254B778 PGR4_SDK_AUDIO_ALL_ON
#endif
#if defined(PGR4_SDK_AUDIO_OFF_8254B888)
#define PGR4_K_8254B888 false
#else
#define PGR4_K_8254B888 PGR4_SDK_AUDIO_ALL_ON
#endif
#if defined(PGR4_SDK_AUDIO_OFF_8254BAE0)
#define PGR4_K_8254BAE0 false
#else
#define PGR4_K_8254BAE0 PGR4_SDK_AUDIO_ALL_ON
#endif
// Ported by tools/port_natives.py from PGR4 native 82929420 (same instructions, addresses remapped).
PGR4_SDK_AUDIO_NATIVE_UNITY(8254B660, FmtFloat, 0)
// Ported by tools/port_natives.py from PGR4 native 82929538 (same instructions, addresses remapped).
PGR4_SDK_AUDIO_NATIVE_UNITY(8254B778, FmtFloat, 1)
// Ported by tools/port_natives.py from PGR4 native 82929648 (same instructions, addresses remapped).
PGR4_SDK_AUDIO_NATIVE_UNITY(8254B888, FmtFloat, 2)
// Ported by tools/port_natives.py from PGR4 native 829298A0 (same instructions, addresses remapped).
PGR4_SDK_AUDIO_NATIVE_UNITY(8254BAE0, FmtFloat, 6)
}  // namespace banjo::hand
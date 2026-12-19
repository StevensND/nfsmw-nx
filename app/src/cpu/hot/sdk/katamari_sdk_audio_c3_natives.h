// Beautiful Katamari: SDK library natives ported from Project Gotham Racing 4 (pgr4_sdk_audio_c3_natives.h) by tools/port_natives.py.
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

#if defined(PGR4_SDK_AUDIO_C3_OFF)
#define PGR4_C3_ALL_OFF 1
#else
#define PGR4_C3_ALL_OFF 0
#endif

namespace banjo::hand {

namespace pgr4_sdk_audio_c3 {

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;

[[gnu::always_inline]] inline u32 Ld32(const u8* p) { u32 v; std::memcpy(&v, p, 4); return __builtin_bswap32(v); }
[[gnu::always_inline]] inline void St32(u8* p, u32 v) { v = __builtin_bswap32(v); std::memcpy(p, &v, 4); }
[[gnu::always_inline]] inline u32 Ld16(const u8* p) { uint16_t v; std::memcpy(&v, p, 2); return __builtin_bswap16(v); }
[[gnu::always_inline]] inline void St16(u8* p, u32 v) { uint16_t w = __builtin_bswap16(uint16_t(v)); std::memcpy(p, &w, 2); }
[[gnu::always_inline]] inline float LdF(const u8* p) { return std::bit_cast<float>(Ld32(p)); }
// lfs then stfs: a signalling NaN comes out quiet (written out so that no compiler may fold the round trip away).
[[gnu::always_inline]] inline u32 QuietBits(u32 w) {
  return ((w & 0x7F800000u) == 0x7F800000u && (w & 0x007FFFFFu)) ? (w | 0x00400000u) : w;
}
[[gnu::always_inline]] inline u32 GetW(u8* base, u32 a) { return Ld32(::banjo::hot::Raw(base, a)); }
[[gnu::always_inline]] inline u32 GetB(u8* base, u32 a) { return *::banjo::hot::Raw(base, a); }
[[gnu::always_inline]] inline double GetFd(u8* base, u32 a) { return double(LdF(::banjo::hot::Raw(base, a))); }

// [a, a + n) is one stretch of host memory (no wrap round 4 GB, not across the physical-view boundary). n >= 1.
[[gnu::always_inline]] inline bool Straight(u32 a, u64 n) {
  if (u64(a) + n > 0x100000000ull) return false;
  return ::banjo::hot::PhysOff(a) == ::banjo::hot::PhysOff(u32(a + n - 1u));
}
[[gnu::always_inline]] inline bool Overlap(u32 a, u64 an, u32 b, u64 bn) { return u64(a) < u64(b) + bn && u64(b) < u64(a) + an; }
// The store cards of `count` consecutive stores of `size` bytes from `a`: each store marks the page of its first byte.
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
// A compiler fence on a floating-point value: the value is computed before it and used after it. The flush-mode switch
// (ldmxcsr / msr fpcr) is not an ordering point for the compiler's arithmetic, which may hoist or sink it across the switch
// (seen in PGR3's slice: GCC 16 -O2 moved a scalar multiply below the switch; 2 differences in 400,000 calls). Every value
// computed next to a switch goes through one of these.
#if defined(__aarch64__)
#define PGR4_C3_FENCE(x) __asm__ volatile("" : "+w"(x))
#else
#define PGR4_C3_FENCE(x) __asm__ volatile("" : "+x"(x))
#endif
[[gnu::always_inline]] inline bool IsNanBits(u32 v) { return (v << 1) > 0xFF000000u; }

// The voice's source block (r3): +0 the data, +4 its frames, +8 the frame position, +13 the channels (byte), +20 the output,
// +24 its samples per channel, +28 the output position, +36 / +40 the gain now / its target (floats), +52 the history word of
// the 2x kernels (a float, the halfword, the byte).
inline constexpr u32 kStateBytes = 56;

// ---------------------------------------------------------------------------------------------------------------------
// What each dispatcher does (decoded from its instructions; the first agent's notes.md has the first, 8292....):
//   n = min(frames - position, room) signed (room = samples - outpos; the 2x ones room / 2 truncating); in = data + ((ch *
//   position) << sample shift), out = output + 4 outpos. When ((n mod block) | in | out) mod 16 is not 0 the scalar kernel is
//   called. Else the vector path:
//   gain: g = float at +36, d = fdivs(target - g, float(room)) (the FULL room, also for the 2x ones; the 2x ones read the target
//         with the any-mode lfs, 8292.... and 8293....), the gain written back to +36 is fmadds(float(2 n), d, g) (twice the
//         frames: the SDK's, not the gain after n frames, also mono);
//         the vector gain lanes are vmaddfp(splat d, {4k..4k+3}, splat g) (REX_VMADDFP: one fused operation on the Switch, a
//         multiply and an add on the PC) stepped by VECTOR adds of d times a constant (4, 8, 16 or 32; vm), NOT the scalar
//         kernels' running gain (see GainMode).
//   data: float / int16 * 2^-15 (vupkhsh + vcfsx 15) / uint8 ((byte + 0x80) as int8) * 2^-7; out = sample * lane gain; the
//         channels deinterleaved, rows 1024 bytes apart; the 2x ones (mono) write two floats a frame, (x + previous) (float),
//         avg(x, previous) (int16 vavgsh, uint8 vavgsb: (a + b + 1) >> 1) first, x second, each times its lane gain (one gain
//         lane per OUTPUT float), keep the last input sample in the history word (+52).
//   then position = min((in end - data) / (ch * sample bytes), frames), outpos = min((out end - output) / 4, samples).
// Declined: the scalar path, channels = 0 (the original's divwu traps), r1 not 16-byte aligned (the original's stack frame
// is read back through aligned vector loads), more than 256 frames (1x, several channels; 1024 mono, 512 the 2x ones), ranges
// that are not one stretch of memory, the output over the input or the state block, the input over the state block, and any NaN
// in the results or in the gain written back (which of two NaN operands a host operation returns follows its operand order).
// Flush mode: on afterwards, as the original leaves it. Not reproduced: the original's frame below r1 (dead after the return),
// its volatile registers, the dcbt prefetch loop (n negative runs it up to 2^25 times: no effect).
enum class Fmt { F32, S16, U8 };
// K4: blocks of 8 frames, gain groups {0-3}, {4-7} = group 0 + 4d; K8x2: 16 frames, groups {0-3} {4-7} then each + 8d;
// K16x2: 32 frames, four base groups then each + 16d; F2x: the float 2x one (lane gains times {0.5, 1, 0.5, 1}); G: a gain
// vector per four output floats, each stepped by the block's d multiple.
enum class GainMode { K4, K8x2, K16x2, F2x, G };

struct Gains {
  simde__m128 g[8];
};

// The multiples of d: 0..31 as the image's tables at 0x8224...... hold them (vectors of four floats, in element order).
[[gnu::always_inline]] inline simde__m128 KVec(u32 k) {
  return simde_mm_setr_ps(float(4 * k), float(4 * k + 1), float(4 * k + 2), float(4 * k + 3));
}

// F: sample format; C: channels; X2: the 2x-rate source; BS: frames a block; M, NG: gain mode and groups; MulAddr / MulBits: the
// float the step is multiplied by (image address, bits); TgtAny: the target is read with the any-mode lfs before the flush
// mode is switched (8292...., 8293....) instead of the plain one after it.
template <Fmt F, u32 C, bool X2, u32 BS, GainMode M, u32 NG, u32 MulAddr, u32 MulBits, bool TgtAny, bool MulKnown, bool SaveR3, class S>
[[gnu::always_inline]] inline bool VecDispatch(PPCContext& ctx, u8* base, S& s) {
  constexpr u32 sh = F == Fmt::F32 ? 2u : (F == Fmt::S16 ? 1u : 0u);  // log2 of the sample bytes
  constexpr u32 outPerIter = X2 ? 2 * BS : BS;                         // floats a channel an iteration
  constexpr u32 maxN = X2 ? 512u : (C > 1 ? 256u : 1024u);
  const u32 st = ctx.r3.u32;
  if ((ctx.r1.u32 & 15u) != 0) [[unlikely]] return false;
  if (!Straight(st, kStateBytes)) [[unlikely]] return false;
  const u32 pos = GetW(base, st + 8);
  const u32 ch = GetB(base, st + 13);
  const u32 outpos = GetW(base, st + 28);
  const u32 cap = GetW(base, st + 24);
  const u32 frames = GetW(base, st + 4);
  const u32 outbuf = GetW(base, st + 20);
  const u32 inbuf = GetW(base, st + 0);
  const int32_t avail = int32_t(frames - pos);
  const int32_t room = int32_t(cap - outpos);
  int32_t lim = room;
  if constexpr (X2) lim = (room + int32_t(u32(room) >> 31)) >> 1;  // srawi 1 + addze: truncating
  const int32_t n = avail < lim ? avail : lim;
  const u32 inptr = u32(u32(int32_t(ch) * int32_t(pos)) << sh) + inbuf;
  const u32 outptr = (outpos << 2) + outbuf;
  if ((u32(n) & (BS - 1u)) != 0 || ((inptr | outptr) & 15u) != 0) [[unlikely]] return false;  // the scalar kernel
  if (ch == 0 || (n > 0 && u32(n) > maxN)) [[unlikely]] return false;
  const u32 iters = n > 0 ? u32(n) / BS : 0u;
  const u64 in_bytes = u64(iters) * BS * C << sh;
  const u64 row_bytes = u64(iters) * outPerIter * 4u;
  const u64 out_bytes = row_bytes ? u64(C - 1) * 1024u + row_bytes : 0;
  if (in_bytes && !Straight(inptr, in_bytes)) [[unlikely]] return false;
  if (out_bytes && !Straight(outptr, out_bytes)) [[unlikely]] return false;
  if (out_bytes && (Overlap(outptr, out_bytes, st, kStateBytes) || (in_bytes && Overlap(outptr, out_bytes, inptr, in_bytes)))) [[unlikely]] return false;
  if (in_bytes && Overlap(inptr, in_bytes, st, kStateBytes)) [[unlikely]] return false;
  // 8292.... saves r3 in the caller's frame (the word at r1 + 20: the original's `stw r3,276(r1)` of its own frame) and reloads it
  // after the loop: a real store, made before anything else; it must not land in a region the function uses.
  const u32 r3slot = ctx.r1.u32 + 20u;
  if constexpr (SaveR3) {
    if (Overlap(r3slot, 4, st, kStateBytes) || (in_bytes && Overlap(r3slot, 4, inptr, in_bytes)) || (out_bytes && Overlap(r3slot, 4, outptr, out_bytes))) [[unlikely]] return false;
  }
  const u32 csr0 = ctx.fpscr.csr;
  // ---- the scalar part, flush mode off (the order of the original's instructions)
  const u32 gbits = GetW(base, st + 36);
  const double g = rex::ppc::SingleToDoublePure(gbits);
  double f13;
  if constexpr (TgtAny) f13 = rex::ppc::SingleToDoubleAnyMode(GetW(base, st + 40));  // lfs before the mode switch
  ctx.fpscr.disableFlushMode();
  if constexpr (!TgtAny) f13 = GetFd(base, st + 40);
  const double f6 = REX_FSUBS(f13, g);
  const double d = REX_FDIVS(f6, double(float(double(int64_t(room)))));
  const double f7 = double(float(double(int64_t(int32_t(u32(n) << 1)))));
  const double f5 = REX_FMADDS_KNOWN(f7, d, g);
  const u32 mulw = REX_RO_U32(MulAddr, MulBits);
  double dm;
  if constexpr (MulKnown) dm = REX_FMULS_KNOWN(d, double(std::bit_cast<float>(mulw)));
  else dm = REX_FMULS(d, double(std::bit_cast<float>(mulw)));
  float gf5 = float(f5);
  PGR4_C3_FENCE(gf5);
  if (IsNanBits(std::bit_cast<u32>(gf5))) [[unlikely]] return DeclineFlush(ctx, csr0);
  u32 hist_word = 0;  // the 2x history: the word at +52
  if constexpr (X2) hist_word = GetW(base, st + 52);
  float gfq = std::bit_cast<float>(QuietBits(gbits)), df = float(d), dmf = float(dm);
  PGR4_C3_FENCE(gfq);
  PGR4_C3_FENCE(df);
  PGR4_C3_FENCE(dmf);
  // ---- the vector part: flush mode on
  ctx.fpscr.enableFlushModeUnconditional();
  simde__m128 vg = simde_mm_set1_ps(gfq), vd = simde_mm_set1_ps(df), vm = simde_mm_set1_ps(dmf);
  PGR4_C3_FENCE(vg);
  PGR4_C3_FENCE(vd);
  PGR4_C3_FENCE(vm);
  Gains G;       // the gain groups of the iteration
  Gains base_g;  // the running vectors
  simde__m128 s2b = vm, F2s = vm;
  if constexpr (M == GainMode::K4) {
    base_g.g[0] = REX_VMADDFP(vd, KVec(0), vg);
    s2b = simde_mm_add_ps(vm, vm);
  } else if constexpr (M == GainMode::K8x2) {
    base_g.g[0] = REX_VMADDFP(vd, KVec(0), vg);
    base_g.g[1] = REX_VMADDFP(vd, KVec(1), vg);
    s2b = simde_mm_add_ps(vm, vm);
  } else if constexpr (M == GainMode::K16x2) {
    for (u32 k = 0; k < 4; ++k) base_g.g[k] = REX_VMADDFP(vd, KVec(k), vg);
    s2b = simde_mm_add_ps(vm, vm);
  } else if constexpr (M == GainMode::F2x) {
    const simde__m128 F2c = simde_mm_setr_ps(0.5f, 1.0f, 0.5f, 1.0f);  // the image's 0x8225.... (0.5) and 0x8225.... (1.0)
    const simde__m128 gc = simde_mm_mul_ps(vg, F2c), dc = simde_mm_mul_ps(vd, F2c);
    F2s = simde_mm_mul_ps(vm, F2c);
    base_g.g[1] = REX_VMADDFP(dc, KVec(1), gc);
    base_g.g[0] = REX_VMADDFP(dc, KVec(0), gc);
  } else {
    for (u32 k = 0; k < NG; ++k) base_g.g[k] = REX_VMADDFP(vd, KVec(k), vg);
  }
  // The outputs (a local array: nothing is written before the NaN test).
  float w[C * outPerIter * (maxN / BS > 0 ? (maxN / BS) : 1) + 16];
  const u8* ip = in_bytes ? ::banjo::hot::Raw(base, inptr) : nullptr;
  u32 nan = 0;
  // 2x: the previous sample (float / int) of the first frame
  float prevf = 0.0f;
  int32_t previ = 0;
  if constexpr (X2) {
    if constexpr (F == Fmt::F32) prevf = std::bit_cast<float>(QuietBits(hist_word));
    else if constexpr (F == Fmt::S16) previ = int16_t(hist_word >> 16);
    else previ = int8_t(u8(hist_word >> 24) ^ 0x80u);
  }
  for (u32 it = 0; it < iters; ++it) {
    // the gains of this iteration
    if constexpr (M == GainMode::K4) {
      G.g[0] = base_g.g[0];
      G.g[1] = simde_mm_add_ps(base_g.g[0], vm);
      base_g.g[0] = simde_mm_add_ps(base_g.g[0], s2b);
    } else if constexpr (M == GainMode::K8x2) {
      G.g[0] = base_g.g[0];
      G.g[1] = base_g.g[1];
      G.g[2] = simde_mm_add_ps(base_g.g[0], vm);
      G.g[3] = simde_mm_add_ps(base_g.g[1], vm);
      base_g.g[0] = simde_mm_add_ps(base_g.g[0], s2b);
      base_g.g[1] = simde_mm_add_ps(base_g.g[1], s2b);
    } else if constexpr (M == GainMode::K16x2) {
      for (u32 k = 0; k < 4; ++k) {
        G.g[k] = base_g.g[k];
        G.g[4 + k] = simde_mm_add_ps(base_g.g[k], vm);
        base_g.g[k] = simde_mm_add_ps(base_g.g[k], s2b);
      }
    } else if constexpr (M == GainMode::F2x) {
      G.g[0] = base_g.g[0];
      G.g[1] = base_g.g[1];
      base_g.g[0] = simde_mm_add_ps(base_g.g[0], F2s);
      base_g.g[1] = simde_mm_add_ps(base_g.g[1], F2s);
    } else {
      for (u32 k = 0; k < NG; ++k) {
        G.g[k] = base_g.g[k];
        base_g.g[k] = simde_mm_add_ps(base_g.g[k], vm);
      }
    }
    float* wo = w + it * outPerIter;  // channel c's row is at w + c * (iters * outPerIter)
    const u32 rowstride = iters * outPerIter;
    if constexpr (!X2) {
      for (u32 c = 0; c < C; ++c) {
        alignas(16) float x[BS];
        for (u32 e = 0; e < BS; ++e) {
          const u8* p = ip + (u64(e) * C + c) * (1u << sh);
          if constexpr (F == Fmt::F32) x[e] = LdF(p);
          else if constexpr (F == Fmt::S16) x[e] = float(int32_t(int16_t(Ld16(p)))) * 0x1p-15f;
          else x[e] = float(int32_t(int8_t(*p ^ 0x80u))) * 0x1p-7f;
        }
        for (u32 k = 0; k < BS / 4; ++k) {
          alignas(16) float y[4];
          simde_mm_store_ps(y, simde_mm_mul_ps(simde_mm_load_ps(x + 4 * k), G.g[k]));
          std::memcpy(wo + c * rowstride + 4 * k, y, 16);
        }
      }
      ip += (u64(BS) * C) << sh;
    } else {
      alignas(16) float x[BS], a[BS];
      for (u32 e = 0; e < BS; ++e) {
        const u8* p = ip + (u64(e) << sh);
        if constexpr (F == Fmt::F32) {
          x[e] = LdF(p);
          a[e] = 0;
        } else if constexpr (F == Fmt::S16) {
          const int32_t cur = int16_t(Ld16(p));
          const int32_t av = (cur + previ + 1) >> 1;
          previ = cur;
          x[e] = float(cur) * 0x1p-15f;
          a[e] = float(av) * 0x1p-15f;
        } else {
          const int32_t cur = int8_t(*p ^ 0x80u);
          const int32_t av = (cur + previ + 1) >> 1;
          previ = cur;
          x[e] = float(cur) * 0x1p-7f;
          a[e] = float(av) * 0x1p-7f;
        }
      }
      if constexpr (F == Fmt::F32) {
        // vaddfp(x shifted by one with the previous sample in front, x)
        alignas(16) float sx[BS];
        for (u32 e = 0; e < BS; ++e) sx[e] = e == 0 ? prevf : x[e - 1];
        for (u32 e = 0; e < BS; e += 4) simde_mm_store_ps(a + e, simde_mm_add_ps(simde_mm_load_ps(sx + e), simde_mm_load_ps(x + e)));
        prevf = x[BS - 1];
      }
      for (u32 k = 0; k < outPerIter / 4; ++k) {
        alignas(16) float t[4];
        const u32 e0 = 2 * k;
        t[0] = a[e0];
        t[1] = x[e0];
        t[2] = a[e0 + 1];
        t[3] = x[e0 + 1];
        alignas(16) float y[4];
        simde_mm_store_ps(y, simde_mm_mul_ps(simde_mm_load_ps(t), G.g[k]));
        std::memcpy(wo + 4 * k, y, 16);
      }
      ip += u64(BS) << sh;
    }
  }
  {
    const u32 total = C * iters * outPerIter;
    for (u32 i = 0; i < total; ++i) nan |= u32(IsNanBits(std::bit_cast<u32>(w[i])));
  }
  if (nan) [[unlikely]] return DeclineFlush(ctx, csr0);
  // ---- the stores
  const u32 rowstride = iters * outPerIter;
  if constexpr (SaveR3) {
    if (!s.Note(r3slot, 4)) [[unlikely]] return true;
    St32(::banjo::hot::Raw(base, r3slot), st);
  }
  for (u32 c = 0; row_bytes && c < C; ++c)
    if (!s.Note(outptr + c * 1024u, u32(row_bytes))) [[unlikely]] return true;
  if (!s.Note(st + 8, 4) || !s.Note(st + 28, 4) || !s.Note(st + 36, 4)) [[unlikely]] return true;
  u32 hist_new = 0;
  if constexpr (X2) {
    // lfs / lhz / lbz of the last input sample (the word, halfword, byte before the input pointer after the loop)
    const u32 in_end0 = inptr + u32(in_bytes);
    if constexpr (F == Fmt::F32) hist_new = QuietBits(GetW(base, in_end0 - 4u));
    else if constexpr (F == Fmt::S16) hist_new = Ld16(::banjo::hot::Raw(base, in_end0 - 2u));
    else hist_new = GetB(base, in_end0 - 1u);
    if (!s.Note(st + 52, F == Fmt::F32 ? 4u : (F == Fmt::S16 ? 2u : 1u))) [[unlikely]] return true;
  }
  u8* op = ::banjo::hot::Raw(base, outptr);
  for (u32 c = 0; row_bytes && c < C; ++c) {
    for (u32 i = 0; i < rowstride; ++i) St32(op + c * 1024u + 4u * i, std::bit_cast<u32>(w[c * rowstride + i]));
    CardStores(base, outptr + c * 1024u, rowstride / 4u, 16);
  }
  St32(::banjo::hot::Raw(base, st + 36), std::bit_cast<u32>(gf5));
  ::banjo::hot::Card(base, st + 36, 4);
  if constexpr (X2) {
    if constexpr (F == Fmt::F32) {
      St32(::banjo::hot::Raw(base, st + 52), hist_new);
      ::banjo::hot::Card(base, st + 52, 4);
    } else if constexpr (F == Fmt::S16) {
      St16(::banjo::hot::Raw(base, st + 52), hist_new);
      ::banjo::hot::Card(base, st + 52, 2);
    } else {
      *::banjo::hot::Raw(base, st + 52) = u8(hist_new);
      ::banjo::hot::Card(base, st + 52, 1);
    }
  }
  const u32 in_end = inptr + u32(in_bytes);
  const u32 out_end = outptr + u32(row_bytes);
  const u32 q = (in_end - inbuf) / (ch << sh);
  const u32 newpos = q < frames ? q : frames;
  const u32 o = (out_end - outbuf) >> 2;
  const u32 newout = o < cap ? o : cap;
  St32(::banjo::hot::Raw(base, st + 8), newpos);
  ::banjo::hot::Card(base, st + 8, 4);
  St32(::banjo::hot::Raw(base, st + 28), newout);
  ::banjo::hot::Card(base, st + 28, 4);
  return true;
}
}  // namespace pgr4_sdk_audio_c3

#define PGR4_SDK_AUDIO_C3_VEC(ADDR, F, C, X2, BS, M, NG, MA, MB, TA, MK, SV)                                               \
  namespace n_##ADDR {                                                                                                    \
  template <class S>                                                                                                      \
  [[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {                            \
    if constexpr (!PGR4_C3_ON_##ADDR) return false;                                                                       \
    else return ::banjo::hand::pgr4_sdk_audio_c3::VecDispatch<::banjo::hand::pgr4_sdk_audio_c3::Fmt::F, C, X2, BS,         \
        ::banjo::hand::pgr4_sdk_audio_c3::GainMode::M, NG, MA, MB, TA, MK, SV>(ctx, base, s);                                 \
  }                                                                                                                       \
  }
}  // namespace banjo::hand
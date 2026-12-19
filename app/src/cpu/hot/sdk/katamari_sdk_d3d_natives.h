// Beautiful Katamari: SDK library natives ported from Project Gotham Racing 4 (pgr4_sdk_d3d_natives.h) by tools/port_natives.py.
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
#if defined(PGR4_SDK_D3D_OFF) || defined(PGR4_SDK_D3D_OFF_824C9000)
#define PGR4_D3D_ON_824C9000 0
#else
#define PGR4_D3D_ON_824C9000 1
#endif
#if defined(PGR4_SDK_D3D_OFF) || defined(PGR4_SDK_D3D_OFF_824C97F0)
#define PGR4_D3D_ON_824C97F0 0
#else
#define PGR4_D3D_ON_824C97F0 1
#endif
#if defined(PGR4_SDK_D3D_OFF) || defined(PGR4_SDK_D3D_OFF_824C9B80)
#define PGR4_D3D_ON_824C9B80 0
#else
#define PGR4_D3D_ON_824C9B80 1
#endif
#if defined(PGR4_SDK_D3D_OFF) || defined(PGR4_SDK_D3D_OFF_824CA0A0)
#define PGR4_D3D_ON_824CA0A0 0
#else
#define PGR4_D3D_ON_824CA0A0 1
#endif
#if defined(__aarch64__)
#define PGR4_D3D_FENCE(x) __asm__ volatile("" : "+w"(x))
#else
#define PGR4_D3D_FENCE(x) __asm__ volatile("" : "+x"(x))
#endif

namespace banjo::hand {

namespace pgr4_sdk_d3d {

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;

[[gnu::always_inline]] inline u32 Ld32(u8* base, u32 a) {
  u32 v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 4);
  return __builtin_bswap32(v);
}
[[gnu::always_inline]] inline u32 Ld16(u8* base, u32 a) {
  uint16_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 2);
  return __builtin_bswap16(v);
}
// The stores (the caller has called s.Note): St* without the store card (stack), Sc* with it.
[[gnu::always_inline]] inline void St32(u8* base, u32 a, u32 v) {
  v = __builtin_bswap32(v);
  std::memcpy(::banjo::hot::Raw(base, a), &v, 4);
}
// The store card of one store: the page of its FIRST byte only (the original's REX_CARD(ea): a store running into the next page marks only the first).
[[gnu::always_inline]] inline void Card1(u8* base, u32 a) { ::banjo::hot::Card(base, a, 1); }
[[gnu::always_inline]] inline void Sc32(u8* base, u32 a, u32 v) {
  St32(base, a, v);
  Card1(base, a);
}
[[gnu::always_inline]] inline void St16(u8* base, u32 a, u32 v) {
  const uint16_t w = __builtin_bswap16(uint16_t(v));
  std::memcpy(::banjo::hot::Raw(base, a), &w, 2);
}

// [a, a + n) is one stretch of host memory (no wrap round 4 GB, not across the physical-view boundary). n >= 1.
[[gnu::always_inline]] inline bool Straight(u32 a, u64 n) {
  if (u64(a) + n > 0x100000000ull) return false;
  return ::banjo::hot::PhysOff(a) == ::banjo::hot::PhysOff(u32(a + n - 1u));
}
// [a, a + an) and [b, b + bn) share a byte (both Straight).
[[gnu::always_inline]] inline bool Overlap(u32 a, u64 an, u32 b, u64 bn) { return u64(a) < u64(b) + bn && u64(b) < u64(a) + an; }
}  // namespace pgr4_sdk_d3d

namespace pgr4_sdk_d3d {
// The chunk copiers' common part: a plain copy of n bytes (n a multiple of 128) to a 16-byte aligned (ZL: 128-byte aligned, the
// variants that dcbzl the destination ahead of their stores, every zeroed line being overwritten before the end) destination from
// src (SRC16: the aligned-down quadwords, as lvx reads them; otherwise the bytes at src), no overlap.
template <bool ZL, bool SRC16, class S>
[[gnu::always_inline]] inline bool ChunkCopy(PPCContext& ctx, u8* base, S& s) {
  using namespace pgr4_sdk_d3d;
  const u32 dst = ctx.r3.u32, src = ctx.r4.u32, n = ctx.r5.u32;
  if (n == 0 || (n & 127u) || n > (1u << 24) || (dst & (ZL ? 127u : 15u))) [[unlikely]] return false;
  const u32 s0 = SRC16 ? (src & ~15u) : src;
  if (!Straight(dst, n) || !Straight(s0, u64(n) + 16u) || Overlap(dst, n, s0, u64(n) + 16u)) [[unlikely]] return false;
  if (!s.Note(dst, n)) [[unlikely]] return true;
  std::memcpy(::banjo::hot::Raw(base, dst), ::banjo::hot::Raw(base, s0), n);
  ::banjo::hot::Card(base, dst, n);
  return true;
}
}  // namespace pgr4_sdk_d3d

// sub_824C9000 / 824C9324 / 824C97F0 / 824C9B80 - the 128-byte chunk copiers behind 826A.... / 826A.... (dst r3, src r4, n r5, n a multiple of
// 128; they are called with a 128-byte aligned destination): 2310 reads aligned quadwords (lvx, so from src & ~15), 2634 any source (lvx + vperm: the bytes
// at src), 2B00 and 2E90 the same two with a dcbzl of the destination lines ahead of the stores (every line is written afterwards, as dst is
// 128-aligned). All store with stvlx (a full quadword for an aligned destination) and issue dcbt / dcbf (no effect on the bytes).
// Declined: n = 0 or not a multiple of 128 (the original copies one block and runs on round the 32-bit count), a destination not 16-aligned (128 for the zeroing ones), overlap.
// Ported by tools/port_natives.py from PGR4 native 826B2310 (same instructions, addresses remapped).
namespace n_824C9000 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (!PGR4_D3D_ON_824C9000) [[unlikely]] return false;
  return pgr4_sdk_d3d::ChunkCopy<false, true>(ctx, base, s);
}
}  // namespace n_824C9000
// Ported by tools/port_natives.py from PGR4 native 826B2B00 (same instructions, addresses remapped).
namespace n_824C97F0 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (!PGR4_D3D_ON_824C97F0) [[unlikely]] return false;
  return pgr4_sdk_d3d::ChunkCopy<true, true>(ctx, base, s);
}
}  // namespace n_824C97F0
// Ported by tools/port_natives.py from PGR4 native 826B2E90 (same instructions, addresses remapped).
namespace n_824C9B80 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (!PGR4_D3D_ON_824C9B80) [[unlikely]] return false;
  return pgr4_sdk_d3d::ChunkCopy<true, false>(ctx, base, s);
}
}  // namespace n_824C9B80

namespace pgr4_sdk_d3d {
// The thread's last-error store: the word at 336(r13) zero -> *(*(r13 + 256) + 352) = r3 (the original stores with its card).
template <class S>
[[gnu::always_inline]] inline bool SetLastError(PPCContext& ctx, u8* base, S& s) {
  const u32 r13 = ctx.r13.u32;
  if (!Straight(r13 + 256u, 4) || !Straight(r13 + 336u, 4) || r13 > 0xFFFFFE00u) [[unlikely]] return false;
  if (Ld32(base, r13 + 336u) != 0) return true;
  const u32 t = Ld32(base, r13 + 256u) + 352u;
  if (!Straight(t, 4)) [[unlikely]] return false;
  if (!s.Note(t, 4)) [[unlikely]] return true;
  Sc32(base, t, ctx.r3.u32);
  return true;
}
}  // namespace pgr4_sdk_d3d

// sub_824CA0A0 - the thread's last-error store (a thread record pointer at 256(r13); the store is skipped when 336(r13) is not zero); 66 callers
// through the thunk 826B.... below. Registers: r3 as it came.
// Ported by tools/port_natives.py from PGR4 native 826B33B0 (same instructions, addresses remapped).
namespace n_824CA0A0 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (!PGR4_D3D_ON_824CA0A0) [[unlikely]] return false;
  return pgr4_sdk_d3d::SetLastError(ctx, base, s);
}
}  // namespace n_824CA0A0
}  // namespace banjo::hand
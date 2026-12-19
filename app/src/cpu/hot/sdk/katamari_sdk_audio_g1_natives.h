// Beautiful Katamari: SDK library natives ported from Project Gotham Racing 4 (pgr4_sdk_audio_g1_natives.h) by tools/port_natives.py.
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

#ifndef PGR4_SDK_AUDIO_G1_OFF
#define PGR4_SDK_AUDIO_G1_OFF 0
#endif

#ifdef PGR4_CALL_VIRTUAL
#define G1_CALL_VIRTUAL(fn) PGR4_CALL_VIRTUAL(fn)
#else
#define G1_CALL_VIRTUAL(fn) REX_CALL_INDIRECT_FUNC(fn)
#endif

namespace banjo::hand {

namespace pgr4_sdk_audio_g1 {

using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s32 = int32_t;
using i64 = int64_t;

[[gnu::always_inline]] inline u32 LdW(u8* base, u32 a) { u32 v; std::memcpy(&v, ::banjo::hot::Raw(base, a), 4); return __builtin_bswap32(v); }
[[gnu::always_inline]] inline u32 LdH(u8* base, u32 a) { uint16_t v; std::memcpy(&v, ::banjo::hot::Raw(base, a), 2); return __builtin_bswap16(v); }
[[gnu::always_inline]] inline u32 LdB(u8* base, u32 a) { return *::banjo::hot::Raw(base, a); }
// A guest store: recorded first (false = the guard's run is over: the native returns true at once), then made, then the
// page's store card marked (the generated code's REX_STORE_*_C). The S forms are the stack's: no card (REX_STORE_D_U32).
template <class S> [[gnu::always_inline]] inline bool StW(S& s, u8* base, u32 a, u32 v) {
  if (!s.Note(a, 4)) [[unlikely]] return false;
  v = __builtin_bswap32(v); std::memcpy(::banjo::hot::Raw(base, a), &v, 4); ::banjo::hot::Card(base, a, 1); return true;
}
template <class S> [[gnu::always_inline]] inline bool StH(S& s, u8* base, u32 a, u32 v) {
  if (!s.Note(a, 2)) [[unlikely]] return false;
  const uint16_t h = __builtin_bswap16(uint16_t(v)); std::memcpy(::banjo::hot::Raw(base, a), &h, 2); ::banjo::hot::Card(base, a, 1); return true;
}
template <class S> [[gnu::always_inline]] inline bool StB(S& s, u8* base, u32 a, u32 v) {
  if (!s.Note(a, 1)) [[unlikely]] return false;
  *::banjo::hot::Raw(base, a) = u8(v); ::banjo::hot::Card(base, a, 1); return true;
}
template <class S> [[gnu::always_inline]] inline bool StD(S& s, u8* base, u32 a, u64 v) {
  if (!s.Note(a, 8)) [[unlikely]] return false;
  v = __builtin_bswap64(v); std::memcpy(::banjo::hot::Raw(base, a), &v, 8); ::banjo::hot::Card(base, a, 1); return true;
}
template <class S> [[gnu::always_inline]] inline bool StWs(S& s, u8* base, u32 a, u32 v) {
  if (!s.Note(a, 4)) [[unlikely]] return false;
  v = __builtin_bswap32(v); std::memcpy(::banjo::hot::Raw(base, a), &v, 4); return true;
}
template <class S> [[gnu::always_inline]] inline bool StBs(S& s, u8* base, u32 a, u32 v) {
  if (!s.Note(a, 1)) [[unlikely]] return false;
  *::banjo::hot::Raw(base, a) = u8(v); return true;
}
[[gnu::always_inline]] inline u64 LdD(u8* base, u32 a) { u64 v; std::memcpy(&v, ::banjo::hot::Raw(base, a), 8); return __builtin_bswap64(v); }
// stfs of a loaded single's bits (lfs then stfs: a signalling NaN is quieted), and the float load as the generated code makes it
[[gnu::always_inline]] inline u32 QuietBits(u32 w) { return rex::ppc::QuietSingleBits(w); }

#define G1_ST(call) do { if (!(call)) [[unlikely]] return true; } while (0)

// the 96-byte entry of the voice / context array: obj + 8 holds the array, the index is the low 32 bits of r4 (idx * 96 as
// the original's three shifts and adds make it)
[[gnu::always_inline]] inline u32 EntAddr(u8* base, u32 obj, u32 idx) { return idx * 96u + LdW(base, obj + 8u); }

#define G1_ENTER(N) \
  const u32 sp0 = ctx.r1.u32, sp1 = sp0 - (N); \
  { bool ok_ = true; REX_CHAIN_STORE(ok_ = StWs(s, base, sp1, sp0)); if (!ok_) [[unlikely]] return true; } \
  ctx.r1.u32 = sp1
#define G1_LEAVE() ctx.r1.u32 = sp0
#define G1_CALL(x) do { x; if (s.Stopped()) [[unlikely]] return true; } while (0)
#define G1_VCALL(t) do { if (s.Open()) [[unlikely]] return true; G1_CALL_VIRTUAL(t); } while (0)

constexpr u64 kEFail = 0xFFFFFFFF80004005ull;      // lis r3,-32768; ori r3,r3,16389
constexpr u64 kENotImpl = 0xFFFFFFFF80004001ull;   // ... 16385
constexpr u64 kEInvalidArg = 0xFFFFFFFF80070057ull;  // lis r3,-32761; ori r3,r3,87 (sign-extended)

// A constant-size memcpy / memset call as the generated code makes it: REX_MEMCPY_CONST copies inline when it can (and writes the stack slot r1-8
// the original's memcpy saves r3 in), else makes the call. A guarded (Logged) run ends before it (the inline copy is not recorded).
#define G1_MEMCPY_CONST(n, call) do { if (s.Open()) [[unlikely]] return true; REX_MEMCPY_CONST(n, call); if (s.Stopped()) [[unlikely]] return true; } while (0)

// sub_82535348: GetField8: *out = this+8; returns S_OK (0).
// Ported by tools/port_natives.py from PGR4 native 8290E350 (same instructions, addresses remapped).
namespace n_82535348 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82535348)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 v = LdW(base, ctx.r3.u32 + 8u);
  G1_ST(StW(s, base, ctx.r4.u32, v));
  ctx.r3.u64 = 0;
  return true;
}
}

// sub_82535330 / 82539188: a descriptor fill: out->b0 = kind (6), out->h2 = value (3750 / 0); returns 0.
// Ported by tools/port_natives.py from PGR4 native 8290E2C0 (same instructions, addresses remapped).
namespace n_82535330 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82535330)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 d = ctx.r4.u32;
  ctx.r3.u64 = 0;
  G1_ST(StB(s, base, d, 6));
  G1_ST(StH(s, base, d + 2u, 3750));
  return true;
}
}
// Ported by tools/port_natives.py from PGR4 native 82912180 (same instructions, addresses remapped).
namespace n_82539188 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82539188)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 d = ctx.r4.u32;
  ctx.r3.u64 = 0;
  G1_ST(StB(s, base, d, 6));
  G1_ST(StH(s, base, d + 2u, 0));
  return true;
}
}
// sub_82538E08: the same with kind 2, value 0.
// Ported by tools/port_natives.py from PGR4 native 82911DB0 (same instructions, addresses remapped).
namespace n_82538E08 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82538E08)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 d = ctx.r4.u32;
  ctx.r3.u64 = 0;
  G1_ST(StB(s, base, d, 2));
  G1_ST(StH(s, base, d + 2u, 0));
  return true;
}
}

// sub_82536F78: *out = 0x4BAB0 (a state size, 309,936); returns 0.
// Ported by tools/port_natives.py from PGR4 native 8290FF90 (same instructions, addresses remapped).
namespace n_82536F78 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82536F78)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  ctx.r3.u64 = 0;
  G1_ST(StW(s, base, ctx.r4.u32, 0x4BAB0u));
  return true;
}
}
// sub_82538E88: *out = 28; returns 0.
// Ported by tools/port_natives.py from PGR4 native 82911E38 (same instructions, addresses remapped).
namespace n_82538E88 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82538E88)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  ctx.r3.u64 = 0;
  G1_ST(StW(s, base, ctx.r4.u32, 28));
  return true;
}
}
// sub_828104A8: returns E_NOTIMPL (0x80004001).
// Ported by tools/port_natives.py from PGR4 native 82911DC8 (same instructions, addresses remapped).
namespace n_828104A8 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_828104A8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8*, S&) {
  if (kOff) return false;
  ctx.r3.u64 = kENotImpl;
  return true;
}
}

// sub_825391A0: *out = word at this+12; returns 0.   sub_825391B0 / 8253A270: *out = byte at this+26 / this+156; returns 0.
// Ported by tools/port_natives.py from PGR4 native 82912198 (same instructions, addresses remapped).
namespace n_825391A0 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_825391A0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 v = LdW(base, ctx.r3.u32 + 12u);
  ctx.r3.u64 = 0;
  G1_ST(StW(s, base, ctx.r4.u32, v));
  return true;
}
}
// Ported by tools/port_natives.py from PGR4 native 829121A8 (same instructions, addresses remapped).
namespace n_825391B0 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_825391B0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 v = LdB(base, ctx.r3.u32 + 26u);
  ctx.r3.u64 = 0;
  G1_ST(StB(s, base, ctx.r4.u32, v));
  return true;
}
}
// Ported by tools/port_natives.py from PGR4 native 82913258 (same instructions, addresses remapped).
namespace n_8253A270 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253A270)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 v = LdB(base, ctx.r3.u32 + 156u);
  ctx.r3.u64 = 0;
  G1_ST(StB(s, base, ctx.r4.u32, v));
  return true;
}
}
// sub_825391C0: byte at this+26 = value; returns 0.
// Ported by tools/port_natives.py from PGR4 native 829121B8 (same instructions, addresses remapped).
namespace n_825391C0 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_825391C0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32, v = ctx.r4.u32;
  ctx.r3.u64 = 0;
  G1_ST(StB(s, base, o + 26u, v));
  return true;
}
}
// sub_82540888: *out = this (r3 unchanged).
// Ported by tools/port_natives.py from PGR4 native 829121E0 (same instructions, addresses remapped).
namespace n_82540888 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82540888)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  G1_ST(StW(s, base, ctx.r4.u32, ctx.r3.u32));
  return true;
}
}

// sub_8253A3D8 / 8253A488: *out = float at this+96 / this+100 (lfs then stfs: a signalling NaN comes out quiet); returns 0.
// Ported by tools/port_natives.py from PGR4 native 829133C0 (same instructions, addresses remapped).
namespace n_8253A3D8 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253A3D8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 w = LdW(base, ctx.r3.u32 + 96u);
  ctx.r3.u64 = 0;
  G1_ST(StW(s, base, ctx.r4.u32, QuietBits(w)));
  return true;
}
}
// Ported by tools/port_natives.py from PGR4 native 82913470 (same instructions, addresses remapped).
namespace n_8253A488 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253A488)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 w = LdW(base, ctx.r3.u32 + 100u);
  ctx.r3.u64 = 0;
  G1_ST(StW(s, base, ctx.r4.u32, QuietBits(w)));
  return true;
}
}
// sub_8253A3E8 / 8253A498: float at this+96 / this+100 = f1 (stfs: REX_STORE_D_F32ANY_C); returns 0.
// Ported by tools/port_natives.py from PGR4 native 829133D0 (same instructions, addresses remapped).
namespace n_8253A3E8 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253A3E8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 a = ctx.r3.u32 + 96u;
  ctx.r3.u64 = 0;
  if (!s.Note(a, 4)) [[unlikely]] return true;
  REX_STORE_D_F32ANY(a, 0, ctx.f1.f64);
  ::banjo::hot::Card(base, a, 1);
  return true;
}
}
// Ported by tools/port_natives.py from PGR4 native 82913480 (same instructions, addresses remapped).
namespace n_8253A498 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253A498)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 a = ctx.r3.u32 + 100u;
  ctx.r3.u64 = 0;
  if (!s.Note(a, 4)) [[unlikely]] return true;
  REX_STORE_D_F32ANY(a, 0, ctx.f1.f64);
  ::banjo::hot::Card(base, a, 1);
  return true;
}
}
// sub_8253AFB8: this->word100 = value.
// Ported by tools/port_natives.py from PGR4 native 82915FD0 (same instructions, addresses remapped).
namespace n_8253AFB8 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253AFB8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  G1_ST(StW(s, base, ctx.r3.u32 + 100u, ctx.r4.u32));
  return true;
}
}

// sub_82530D40: *out = this ? this + 8 : 0 (an interface pointer from an object pointer); r3 unchanged.
// Ported by tools/port_natives.py from PGR4 native 82915570 (same instructions, addresses remapped).
namespace n_82530D40 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82530D40)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  G1_ST(StW(s, base, ctx.r4.u32, o != 0 ? o + 8u : 0u));
  return true;
}
}

// sub_82532C28 / 82532C50: the three words at this+20, +24 and this+28 to out[0..2]; returns 0. 82532C50 takes an interface
// pointer (this - 8, null stays null). 82532C28's stores are the stack-out kind (no store card).
// Ported by tools/port_natives.py from PGR4 native 82915400 (same instructions, addresses remapped).
namespace n_82532C28 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82532C28)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32, d = ctx.r4.u32;
  ctx.r3.u64 = 0;
  const u32 w0 = LdW(base, o + 20u);
  G1_ST(StWs(s, base, d, w0));
  const u32 w1 = LdW(base, o + 24u);
  G1_ST(StWs(s, base, d + 4u, w1));
  const u32 w2 = LdW(base, o + 28u);
  G1_ST(StWs(s, base, d + 8u, w2));
  return true;
}
}
// Ported by tools/port_natives.py from PGR4 native 82915428 (same instructions, addresses remapped).
namespace n_82532C50 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82532C50)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 i = ctx.r3.u32, d = ctx.r4.u32;
  const u32 o = i != 0 ? i - 8u : 0u;
  ctx.r3.u64 = 0;
  const u32 w0 = LdW(base, o + 20u);
  G1_ST(StW(s, base, d, w0));
  const u32 w1 = LdW(base, o + 24u);
  G1_ST(StW(s, base, d + 4u, w1));
  const u32 w2 = LdW(base, o + 28u);
  G1_ST(StW(s, base, d + 8u, w2));
  return true;
}
}

// sub_82539E68: *out = 12 * max(byte this+8, byte at *(this+12)) + 28 (the second byte only if the pointer at +12 is not null); returns 0.
// Ported by tools/port_natives.py from PGR4 native 82912E58 (same instructions, addresses remapped).
namespace n_82539E68 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82539E68)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  u32 m = LdB(base, o + 8u);
  const u32 p = LdW(base, o + 12u);
  if (p != 0) {
    const u32 c = LdB(base, p);
    if (!(m > c)) m = c;
  }
  ctx.r3.u64 = 0;
  G1_ST(StW(s, base, ctx.r4.u32, 12u * m + 28u));
  return true;
}
}

// sub_8252E728: the byte distance of a list node from its anchor: node = this (r4 == 0) or *(this+8) + r4; the link is
// word 0 (r5 != 0) or word 4; r3 = link - *(this+8), or 0 when the link is this itself. (64-bit subtract as the original.)
// Ported by tools/port_natives.py from PGR4 native 82913490 (same instructions, addresses remapped).
namespace n_8252E728 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8252E728)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S&) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  u64 n;
  if (ctx.r4.u32 != 0) n = u64(LdW(base, o + 8u)) + ctx.r4.u64; else n = ctx.r3.u64;
  const u32 link = LdW(base, u32(n) + (ctx.r5.s32 != 0 ? 0u : 4u));
  if (o == link) { ctx.r3.u64 = 0; return true; }
  ctx.r3.u64 = u64(link) - u64(LdW(base, o + 8u));
  return true;
}
}
// ---------------------------------------------------------------------------------------------------------------------
// Leaves over the 96-byte entry array (obj + 8 holds the array, index in r4), size computations, tables, delay-line fills.
// ---------------------------------------------------------------------------------------------------------------------

// [a, a + n) is one stretch of host memory (no wrap round 4 GB, not across the physical-view boundary). n >= 1.
[[gnu::always_inline]] inline bool Straight(u32 a, u64 n) {
  if (u64(a) + n > 0x100000000ull) return false;
  return ::banjo::hot::PhysOff(a) == ::banjo::hot::PhysOff(u32(a + n - 1u));
}
// The store cards of `count` consecutive stores of `size` bytes from `a`: each store marks the page of its first byte.
[[gnu::always_inline]] inline void CardStores(u8* base, u32 a, u32 count, u32 size) {
  if (!count) return;
#if !defined(BLUR_CARD_RUN_ALL_PAGES)
  const u32 first = a >> 12, last = (a + (count - 1) * size) >> 12;
  for (u32 p = first; p <= last; ++p) ::banjo::hot::CardPage(base, p);   // each page a store starts in, as the stores' own marks
#else
  ::banjo::hot::Card(base, a, (count - 1) * size + 1);
#endif
}

// The delay-line preload (sub_8253ACE0 / 8253AD48 / ...): r3 = a ring buffer object whose float at +4 is the fill value;
// 8 * N floats from +8 are set to it (N iterations of 8 lfs / stfs from +4, each store carded), then word 0 = 0 (the ring
// position). N = 2048, 64, 16, 256, 32, 128, 512. Declines a ring that is not one stretch of memory.
template <u32 N, class S>
[[gnu::always_inline]] inline bool DelayFill(PPCContext& __restrict ctx, u8* base, S& s) {
  const u32 o = ctx.r3.u32;
  if (!Straight(o + 8u, 32ull * N)) [[unlikely]] return false;
  const u32 q = QuietBits(LdW(base, o + 4u));  // the stores never reach +4: the same word every time
  if (!s.Note(o + 8u, 32u * N)) [[unlikely]] return true;
  u8* const p = ::banjo::hot::Raw(base, o + 8u);
  const u32 b = __builtin_bswap32(q);
  for (u32 i = 0; i < 8u * N; ++i) std::memcpy(p + 4u * i, &b, 4);
  CardStores(base, o + 8u, 8u * N, 4u);
  G1_ST(StW(s, base, o, 0));
  return true;
}
// Ported by tools/port_natives.py from PGR4 native 82915CF8 (same instructions, addresses remapped).
namespace n_8253ACE0 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253ACE0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { if (kOff) return false; return DelayFill<2048>(ctx, base, s); }
}
// Ported by tools/port_natives.py from PGR4 native 82915D60 (same instructions, addresses remapped).
namespace n_8253AD48 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253AD48)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { if (kOff) return false; return DelayFill<64>(ctx, base, s); }
}
// Ported by tools/port_natives.py from PGR4 native 82915DC8 (same instructions, addresses remapped).
namespace n_8253ADB0 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253ADB0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { if (kOff) return false; return DelayFill<16>(ctx, base, s); }
}
// Ported by tools/port_natives.py from PGR4 native 82915E30 (same instructions, addresses remapped).
namespace n_8253AE18 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253AE18)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { if (kOff) return false; return DelayFill<256>(ctx, base, s); }
}
// Ported by tools/port_natives.py from PGR4 native 82915E98 (same instructions, addresses remapped).
namespace n_8253AE80 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253AE80)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { if (kOff) return false; return DelayFill<32>(ctx, base, s); }
}
// Ported by tools/port_natives.py from PGR4 native 82915F00 (same instructions, addresses remapped).
namespace n_8253AEE8 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253AEE8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { if (kOff) return false; return DelayFill<128>(ctx, base, s); }
}
// Ported by tools/port_natives.py from PGR4 native 82915F68 (same instructions, addresses remapped).
namespace n_8253AF50 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8253AF50)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { if (kOff) return false; return DelayFill<512>(ctx, base, s); }
}

// sub_8252FE10: r3 = (word at this+4 >> 18) & 1.
// Ported by tools/port_natives.py from PGR4 native 829146D8 (same instructions, addresses remapped).
namespace n_8252FE10 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8252FE10)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S&) {
  if (kOff) return false;
  ctx.r3.u64 = (LdW(base, ctx.r3.u32 + 4u) >> 18) & 1u;
  return true;
}
}

// sub_8252FF58: r3 = ((descriptor word & 0x300000) != 0x300000).  sub_8252FFA8: r3 = (((descriptor word >> 20) & 3) == 0).
// Ported by tools/port_natives.py from PGR4 native 82914840 (same instructions, addresses remapped).
namespace n_8252FF58 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8252FF58)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S&) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  const u32 flags = LdW(base, o + 4u);
  const u32 e = EntAddr(base, o, ctx.r4.u32);
  const u32 d = (flags & 0x20000u) != 0 ? LdW(base, e) : LdW(base, LdW(base, e + 64u));
  ctx.r3.u64 = ((d & 0x300000u) != 0x300000u) ? 1u : 0u;
  return true;
}
}
// Ported by tools/port_natives.py from PGR4 native 82914890 (same instructions, addresses remapped).
namespace n_8252FFA8 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_8252FFA8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S&) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  const u32 flags = LdW(base, o + 4u);
  const u32 e = EntAddr(base, o, ctx.r4.u32);
  const u32 d = (flags & 0x20000u) != 0 ? LdW(base, e) : LdW(base, LdW(base, e + 64u));
  ctx.r3.u64 = (((d >> 20) & 3u) == 0) ? 1u : 0u;
  return true;
}
}

// sub_82530430 / 8291....: r3 = (word at +8 / +12 of the descriptor >> 26) & 31 (descriptor: bit 17 clear = through entry +64).
// Ported by tools/port_natives.py from PGR4 native 82914D30 (same instructions, addresses remapped).
namespace n_82530430 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82530430)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S&) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  const u32 flags = LdW(base, o + 4u);
  u32 e = EntAddr(base, o, ctx.r4.u32);
  if ((flags & 0x20000u) == 0) e = LdW(base, e + 64u);
  ctx.r3.u64 = (LdW(base, e + 8u) >> 26) & 31u;
  return true;
}
}
// sub_825304E0: r3 = (descriptor word >> 12) & 255.
// Ported by tools/port_natives.py from PGR4 native 82914E18 (same instructions, addresses remapped).
namespace n_825304E0 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_825304E0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S&) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  const u32 flags = LdW(base, o + 4u);
  const u32 e = EntAddr(base, o, ctx.r4.u32);
  const u32 d = (flags & 0x20000u) != 0 ? LdW(base, e) : LdW(base, LdW(base, e + 64u));
  ctx.r3.u64 = (d >> 12) & 0xFFu;
  return true;
}
}
// sub_82530520: r3 = word at entry + 76.
// Ported by tools/port_natives.py from PGR4 native 82914E58 (same instructions, addresses remapped).
namespace n_82530520 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82530520)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S&) {
  if (kOff) return false;
  ctx.r3.u64 = LdW(base, EntAddr(base, ctx.r3.u32, ctx.r4.u32) + 76u);
  return true;
}
}

// sub_825305B0: SetFields(this, idx, r5, r6): entry word8 = (word8 & 0xFC000000) | (r5 & 0x3FFFFFF); entry word4 bits 24..26 =
// r6's low three bits (<< 24). (r3 = 0 is a dead definition.)
// Ported by tools/port_natives.py from PGR4 native 82914F00 (same instructions, addresses remapped).
namespace n_825305B0 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_825305B0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 e = EntAddr(base, ctx.r3.u32, ctx.r4.u32);
  REX_DEAD_DEF(r3, ctx.r3.s64 = 0);
  const u32 w8 = LdW(base, e + 8u), w4 = LdW(base, e + 4u);
  const u32 n5 = (w8 & 0xFC000000u) | (ctx.r5.u32 & 0x03FFFFFFu);
  const u32 n4 = ((ctx.r6.u32 << 24) & 0x07000000u) | (w4 & 0xF8FFFFFFu);
  G1_ST(StW(s, base, e + 8u, n5));
  G1_ST(StW(s, base, e + 4u, n4));
  return true;
}
}

// sub_825305E8: r3 = 0 for r3 == 32767, else 32 + ((r3 >> 11) & 0x7FFF).
// Ported by tools/port_natives.py from PGR4 native 82914F38 (same instructions, addresses remapped).
namespace n_825305E8 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_825305E8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8*, S&) {
  if (kOff) return false;
  const u32 v = ctx.r3.u32;
  if (v == 32767u) { ctx.r3.u64 = 0; return true; }
  ctx.r3.u64 = u64((v >> 11) & 0x7FFFu) + 32u;
  return true;
}
}

// sub_82532ED8: the size of a frame record: *out = 36 when this+0 byte != 0, else 36 + 4 * (32 + channels(byte at +5) *
// (256 / (48000 / rate))) (the second divisor as a halfword product); returns 0. A zero rate or quotient traps in the original:
// declined. The store is the stack-out kind (no store card).
// Ported by tools/port_natives.py from PGR4 native 829156C8 (same instructions, addresses remapped).
namespace n_82532ED8 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82532ED8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  u32 r11 = 0;
  if (LdB(base, o) == 0) {
    const u32 rate = LdW(base, o + 8u);
    const u32 ch = LdB(base, o + 5u);
    if (rate == 0) [[unlikely]] return false;
    const u32 q1 = 48000u / rate;
    if (q1 == 0) [[unlikely]] return false;
    const u32 q2 = (256u / q1) & 0xFFFFu;
    r11 = (q2 * ch + 32u) << 2;
  }
  r11 += 36u;
  ctx.r3.u64 = 0;
  G1_ST(StWs(s, base, ctx.r4.u32, r11));
  return true;
}
}

// sub_82530228: GetWritePosition(this, idx, out): *out = ((w36 & 31) << 8) + w68 + h82 (the card-marked store comes first), then
// r3 = the bytes left in the ring ((n << 8) + (256 - h82 when h82 != 0)) >> (1 + word4 bit 29), n by the positions in word0.
// Ported by tools/port_natives.py from PGR4 native 82914B28 (same instructions, addresses remapped).
namespace n_82530228 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82530228)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 e = EntAddr(base, ctx.r3.u32, ctx.r4.u32);
  const u32 w36 = LdW(base, e + 36u), w68 = LdW(base, e + 68u), h = LdH(base, e + 82u);
  G1_ST(StW(s, base, ctx.r5.u32, ((w36 & 31u) << 8) + w68 + h));
  const u32 w0 = LdW(base, e), w4 = LdW(base, e + 4u);
  u32 k = LdW(base, e + 36u) & 31u;
  const u32 a = (w0 >> 27) & 31u, b = (w0 >> 22) & 31u;
  u32 flag = (w4 >> 31) & 1u;
  u32 pre = 0;
  if (h != 0) { pre = 256u - h; k += 1; flag = 1; }
  u32 n = 0;
  if (a > k) n = a - k;
  else if (a < k) n = b - k;
  else if ((flag & 0xFFu) == 0) n = b - k;
  ctx.r3.u64 = ((n << 8) + pre) >> (((w4 >> 29) & 1u) + 1u);
  return true;
}
}

// sub_825302D0: Advance(this, idx, bytes): the read position (word0 bits 27..31) moves by (bytes >> (7 - word4 bit 29)) frames, wrapping
// at the size in word0 bits 22..26; sets word4 bit 31; r3 = 1, or 0 (and the position takes word8's low 26 bits) when the move is
// at least the size.
// Ported by tools/port_natives.py from PGR4 native 82914BD0 (same instructions, addresses remapped).
namespace n_825302D0 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_825302D0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 e = EntAddr(base, ctx.r3.u32, ctx.r4.u32);
  const u32 w4 = LdW(base, e + 4u), w0 = LdW(base, e);
  const u32 x = ctx.r5.u32 >> (7u - ((w4 >> 29) & 1u));
  const u32 b = (w0 >> 22) & 31u;
  u32 v;
  u64 r3;
  if (x >= b) {
    v = LdW(base, e + 8u) & 0x03FFFFFFu;
    r3 = 0;
  } else {
    v = ((w0 >> 27) & 31u) - x + b;
    if (!(v < b)) v -= b;
    r3 = 1;
  }
  ctx.r3.u64 = r3;
  G1_ST(StW(s, base, e + 4u, w4 | 0x80000000u));
  G1_ST(StW(s, base, e, (w0 & 0x07FFFFFFu) | ((v << 27) & 0xF8000000u)));
  return true;
}
}

// sub_82530078: Write(this, idx, bytes, out): out = the write position of the context (((w36 & 31) << 8) + w68 + h82), then
// the byte count (bytes << (1 + word4 bit 29)) is taken into the ring: first up to the end of the 256-byte block (the halfword
// h82 counts what is already in it), then whole blocks while the ring (word0 bits 27..31 read position, bits 22..26 size,
// w36 & 31 the write cursor) has room, the rest into the block halfword; the consumed bytes (>> shift) are added to the word
// at entry + 76 and returned.
// Ported by tools/port_natives.py from PGR4 native 82914978 (same instructions, addresses remapped).
namespace n_82530078 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82530078)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  const u32 off = ctx.r4.u32 * 96u;
  const u32 e = LdW(base, o + 8u) + off;
  const u32 w36 = LdW(base, e + 36u), w68 = LdW(base, e + 68u), h = LdH(base, e + 82u);
  G1_ST(StW(s, base, ctx.r6.u32, ((w36 & 31u) << 8) + w68 + h));
  u32 r10 = ctx.r5.u32 << (((LdW(base, e + 4u) >> 29) & 1u) + 1u);
  u32 r31 = 0;
  if (h != 0) {
    const u32 r8 = 256u - h;
    if (r10 < r8) {
      r31 = r10;
      G1_ST(StH(s, base, LdW(base, o + 8u) + off + 82u, r10 + h));
      r10 = 0;
    } else {
      r31 = r8;
      r10 -= r8;
      G1_ST(StH(s, base, LdW(base, o + 8u) + off + 82u, 0));
      const u32 w0 = LdW(base, e);
      u32 w36b = LdW(base, e + 36u);
      const u32 sz = (w0 >> 22) & 31u;
      u32 r9 = (w36b & 31u) + 1u;
      if (!(r9 < sz)) r9 = 0;
      const u32 w4 = LdW(base, e + 4u);
      w36b = (w36b & ~31u) | (r9 & 31u);
      G1_ST(StW(s, base, e + 36u, w36b));
      G1_ST(StW(s, base, e + 4u, w4 | 0x80000000u));
      if (r9 == 0) r10 = 0;
    }
  }
  const u32 w36c = LdW(base, e + 36u);
  u32 r8 = (r10 >> 8) & 0xFFFFFFu;
  const u32 w0 = LdW(base, e);
  const u32 r30 = r10 & 0xFFu;
  const u32 cur = w36c & 31u;
  const u32 rd = (w0 >> 27) & 31u;
  u32 r9 = 0;
  if (rd > cur) r9 = rd - cur;
  else if (rd < cur || (LdW(base, e + 4u) & 0x80000000u) == 0) r9 = ((w0 >> 22) & 31u) - cur;
  if (r8 != 0) {
    if (!(r8 < r9)) r8 = r9;
    r10 = cur + r8;
    r31 += r8 << 8;
    r9 -= r8;
    if (!(r10 < ((w0 >> 22) & 31u))) r10 = 0;
    const u32 w4 = LdW(base, e + 4u);
    G1_ST(StW(s, base, e + 36u, (w36c & ~31u) | (r10 & 31u)));
    G1_ST(StW(s, base, e + 4u, w4 | 0x80000000u));
  }
  if (r30 != 0 && r9 != 0) {
    r31 += r30;
    G1_ST(StH(s, base, LdW(base, o + 8u) + off + 82u, r30));
  }
  const u32 w4d = LdW(base, e + 4u);
  const u32 e2 = off + LdW(base, o + 8u);
  const u32 r3 = r31 >> (((w4d >> 29) & 1u) + 1u);
  ctx.r3.u64 = r3;
  const u32 t = LdW(base, e2 + 76u);
  G1_ST(StW(s, base, e2 + 76u, t + r3));
  return true;
}
}
template <class S> [[gnu::always_inline]] inline bool MmSt32(S& s, u8* base, u32 a, u32 v) {
  if (REX_IS_MMIO_ADDR(a)) { if (s.Open()) [[unlikely]] return false; }
  else if (!s.Note(a, 4)) [[unlikely]] return false;
  REX_MM_STORE_U32_C(a, v);
  return true;
}
#define G1_MM(call) do { if (!(call)) [[unlikely]] return true; } while (0)

// sub_825308C8 / 8291.... (its last third): for each context (count at this+0, entries of 96 bytes at *(this+8), a halfword at +80 =
// the hardware slot): the register REG + 4 * (slot >> 5) gets bit (slot & 31) (stwbrx of 1 << bit: MMIO store with its card),
// then eieio. The count is read again after each store. false = the guarded run ended at an MMIO access.
template <u32 REG, class S>
[[gnu::always_inline]] inline bool KickAll(u8* base, S& s, u32 o, u32 count) {
  u32 off = 0;
  for (u32 i = 0; i < count; ) {
    const u32 h = LdH(base, LdW(base, o + 8u) + off + 80u);
    const u32 a = ((h >> 5) + REG) << 2;
    const u32 v = 1u << (h & 31u);
    if (!MmSt32(s, base, a, __builtin_bswap32(v))) return false;
    REX_GUEST_EIEIO();
    count = LdW(base, o);
    ++i;
    off += 96u;
  }
  return true;
}
// Ported by tools/port_natives.py from PGR4 native 82915028 (same instructions, addresses remapped).
namespace n_825308C8 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_825308C8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  const u32 w4 = LdW(base, o + 4u);
  u32 r11 = w4;
  if ((w4 & 0x30000u) == 0) {
    const u32 count = LdW(base, o);
    if (count > 4096u) [[unlikely]] return false;
    if (!KickAll<0x1FFA8690u>(base, s, o, count)) return true;
    r11 = LdW(base, o + 4u);
  }
  ctx.r3.u64 = 0;
  G1_ST(StW(s, base, o + 4u, r11 | 0x10000u));
  return true;
}
}
// ---------------------------------------------------------------------------------------------------------------------
// Natives that make calls: adjustor thunks and tail glue, constructors / destructors, small glue. C = the tree's Calls struct
// (C::sub_X, C::__imp__sub_X, C::__imp__<kernel import>), spelled as the original's statements spell them.
// ---------------------------------------------------------------------------------------------------------------------

// An adjustor thunk: r3 += DELTA, then a tail call.
#define G1_TAIL_ADD(DELTA, CALLEE) \
  template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { \
    if (kOff) return false; \
    ctx.r3.s64 = ctx.r3.s64 + (DELTA); \
    C::CALLEE(ctx, base, s); \
    return true; \
  }
// sub_823D0130: if (this) this->vtable[0](this, 1) (the scalar-deleting destructor with the delete flag); r3 unchanged.
// Ported by tools/port_natives.py from PGR4 native 8290E330 (same instructions, addresses remapped).
namespace n_823D0130 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_823D0130)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  if (ctx.r3.u32 == 0) return true;
  const u32 vt = LdW(base, ctx.r3.u32);
  ctx.r4.s64 = 1;
  const u32 fn = LdW(base, vt);
  G1_VCALL(fn);
  return true;
}
}
// sub_82532BE8: from an interface pointer to the object (this - 8, null stays null): the object's vtable slot 1.
// Ported by tools/port_natives.py from PGR4 native 829153E0 (same instructions, addresses remapped).
namespace n_82532BE8 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_82532BE8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  if (ctx.r3.u32 == 0) [[unlikely]] return false;  // the original would read the vtable at address 0
  ctx.r3.s64 = ctx.r3.s64 - 8;
  const u32 vt = LdW(base, ctx.r3.u32);
  const u32 fn = LdW(base, vt + 4u);
  G1_VCALL(fn);
  return true;
}
}
// sub_825391D0: this->vtable[14](this, r4, 0) as a tail call (r5 = 0).
// Ported by tools/port_natives.py from PGR4 native 829121C8 (same instructions, addresses remapped).
namespace n_825391D0 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_825391D0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 vt = LdW(base, ctx.r3.u32);
  ctx.r5.s64 = 0;
  const u32 fn = LdW(base, vt + 56u);
  G1_VCALL(fn);
  return true;
}
}
// sub_825390F0: the same dispatch as a tail call: (1,3) slot 10 (r4 = *in), (0,2) slot 8 (r4 = byte *in), (2,3) slot 12 (r4 = *in).
// Ported by tools/port_natives.py from PGR4 native 829120A0 (same instructions, addresses remapped).
namespace n_825390F0 {

#if PGR4_SDK_AUDIO_G1_OFF || defined(PGR4_SDK_AUDIO_G1_OFF_825390F0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 a = ctx.r4.u32 & 0xFFu, b = ctx.r5.u32 & 0xFFu;
  if (a == 1 && b == 3) {
    const u32 vt = LdW(base, ctx.r3.u32);
    ctx.r4.u64 = LdW(base, ctx.r6.u32);
    const u32 fn = LdW(base, vt + 40u);
    G1_VCALL(fn);
    return true;
  }
  if (a == 0 && b == 2) {
    const u32 vt = LdW(base, ctx.r3.u32);
    ctx.r4.u64 = LdW(base, ctx.r6.u32) & 0xFFu;
    const u32 fn = LdW(base, vt + 32u);
    G1_VCALL(fn);
    return true;
  }
  if (a == 2 && b == 3) {
    const u32 vt = LdW(base, ctx.r3.u32);
    ctx.r4.u64 = LdW(base, ctx.r6.u32);
    const u32 fn = LdW(base, vt + 48u);
    G1_VCALL(fn);
    return true;
  }
  ctx.r3.u64 = kEInvalidArg;
  return true;
}
}
#define G1_CALL_B(x) do { x; if (s.Stopped()) [[unlikely]] return false; } while (0)
// stfs of a computed single to a heap object: recorded, stored big-endian, the card marked (the generated code's REX_STORE_D_F32BE_C);
// G1_STFA is the form for a value rounded in any rounding mode (REX_STORE_D_F32ANY_C)
#define G1_STF(a, v) do { const u32 a_ = u32(a); if (!s.Note(a_, 4)) [[unlikely]] return true; REX_STORE_D_F32BE(a_, 0, v); ::banjo::hot::Card(base, a_, 1); } while (0)
#define G1_STFA(a, v) do { const u32 a_ = u32(a); if (!s.Note(a_, 4)) [[unlikely]] return true; REX_STORE_D_F32ANY(a_, 0, v); ::banjo::hot::Card(base, a_, 1); } while (0)
// the same store to the stack frame (no card)
#define G1_STFS(a, v) do { const u32 a_ = u32(a); if (!s.Note(a_, 4)) [[unlikely]] return true; REX_STORE_D_F32BE(a_, 0, v); } while (0)
// The release at depth zero: the IRQL byte and the owner cleared, KeReleaseSpinLockFromRaisedIrql, KfLowerIrql(irql).
template <class C, class S>
[[gnu::always_inline]] inline bool SpinReleaseAt(PPCContext& __restrict ctx, u8* base, S& s, u64 lock, u64 irql) {
  const u32 at = u32(lock);
  ctx.r3.u64 = lock;
  if (!StB(s, base, at + 12u, 0)) return false;
  if (!StW(s, base, at + 8u, 0)) return false;
  G1_CALL_B(C::__imp__KeReleaseSpinLockFromRaisedIrql(ctx, base, s));
  ctx.r3.u64 = irql;
  G1_CALL_B(C::__imp__KfLowerIrql(ctx, base, s));
  return true;
}
// Leave with the depth and the owner the original has in hand at that point (`depth` becomes what its register holds afterwards): nothing
// at depth zero or when another thread owns the lock; else depth - 1 stored and, at zero, the release with the IRQL byte read now.
// `reread`: the original reads the depth word again after a release.
template <class C, class S>
[[gnu::always_inline]] inline bool SpinLeaveWithAt(PPCContext& __restrict ctx, u8* base, S& s, u64 lock, u32& depth, u32 owner, bool reread) {
  const u32 at = u32(lock);
  if (depth == 0 || ctx.r13.u32 != owner) return true;
  depth -= 1u;
  if (!StW(s, base, at + 4u, depth)) return false;
  if (depth != 0) return true;
  const u64 irql = LdB(base, at + 12u);
  if (!SpinReleaseAt<C>(ctx, base, s, lock, irql)) return false;
  if (reread) depth = LdW(base, at + 4u);
  return true;
}
// The usual leave: the depth and the owner are read now.
template <class C, class S>
[[gnu::always_inline]] inline bool SpinLeaveNowAt(PPCContext& __restrict ctx, u8* base, S& s, u64 lock) {
  u32 depth = LdW(base, u32(lock) + 4u);
  return SpinLeaveWithAt<C>(ctx, base, s, lock, depth, LdW(base, u32(lock) + 8u), false);
}
}  // namespace pgr4_sdk_audio_g1
// Ported by tools/port_natives.py from PGR4 native 8290E350 (same instructions, addresses remapped).
namespace n_82535348 = pgr4_sdk_audio_g1::n_82535348;
// Ported by tools/port_natives.py from PGR4 native 8290E2C0 (same instructions, addresses remapped).
namespace n_82535330 = pgr4_sdk_audio_g1::n_82535330;
// Ported by tools/port_natives.py from PGR4 native 82912180 (same instructions, addresses remapped).
namespace n_82539188 = pgr4_sdk_audio_g1::n_82539188;
// Ported by tools/port_natives.py from PGR4 native 82911DB0 (same instructions, addresses remapped).
namespace n_82538E08 = pgr4_sdk_audio_g1::n_82538E08;
// Ported by tools/port_natives.py from PGR4 native 8290FF90 (same instructions, addresses remapped).
namespace n_82536F78 = pgr4_sdk_audio_g1::n_82536F78;
// Ported by tools/port_natives.py from PGR4 native 82911E38 (same instructions, addresses remapped).
namespace n_82538E88 = pgr4_sdk_audio_g1::n_82538E88;
// Ported by tools/port_natives.py from PGR4 native 82911DC8 (same instructions, addresses remapped).
namespace n_828104A8 = pgr4_sdk_audio_g1::n_828104A8;
// Ported by tools/port_natives.py from PGR4 native 82912198 (same instructions, addresses remapped).
namespace n_825391A0 = pgr4_sdk_audio_g1::n_825391A0;
// Ported by tools/port_natives.py from PGR4 native 829121A8 (same instructions, addresses remapped).
namespace n_825391B0 = pgr4_sdk_audio_g1::n_825391B0;
// Ported by tools/port_natives.py from PGR4 native 82913258 (same instructions, addresses remapped).
namespace n_8253A270 = pgr4_sdk_audio_g1::n_8253A270;
// Ported by tools/port_natives.py from PGR4 native 829121B8 (same instructions, addresses remapped).
namespace n_825391C0 = pgr4_sdk_audio_g1::n_825391C0;
// Ported by tools/port_natives.py from PGR4 native 829121E0 (same instructions, addresses remapped).
namespace n_82540888 = pgr4_sdk_audio_g1::n_82540888;
// Ported by tools/port_natives.py from PGR4 native 829133C0 (same instructions, addresses remapped).
namespace n_8253A3D8 = pgr4_sdk_audio_g1::n_8253A3D8;
// Ported by tools/port_natives.py from PGR4 native 82913470 (same instructions, addresses remapped).
namespace n_8253A488 = pgr4_sdk_audio_g1::n_8253A488;
// Ported by tools/port_natives.py from PGR4 native 829133D0 (same instructions, addresses remapped).
namespace n_8253A3E8 = pgr4_sdk_audio_g1::n_8253A3E8;
// Ported by tools/port_natives.py from PGR4 native 82913480 (same instructions, addresses remapped).
namespace n_8253A498 = pgr4_sdk_audio_g1::n_8253A498;
// Ported by tools/port_natives.py from PGR4 native 82915FD0 (same instructions, addresses remapped).
namespace n_8253AFB8 = pgr4_sdk_audio_g1::n_8253AFB8;
// Ported by tools/port_natives.py from PGR4 native 82915570 (same instructions, addresses remapped).
namespace n_82530D40 = pgr4_sdk_audio_g1::n_82530D40;
// Ported by tools/port_natives.py from PGR4 native 82915400 (same instructions, addresses remapped).
namespace n_82532C28 = pgr4_sdk_audio_g1::n_82532C28;
// Ported by tools/port_natives.py from PGR4 native 82915428 (same instructions, addresses remapped).
namespace n_82532C50 = pgr4_sdk_audio_g1::n_82532C50;
// Ported by tools/port_natives.py from PGR4 native 82912E58 (same instructions, addresses remapped).
namespace n_82539E68 = pgr4_sdk_audio_g1::n_82539E68;
// Ported by tools/port_natives.py from PGR4 native 82913490 (same instructions, addresses remapped).
namespace n_8252E728 = pgr4_sdk_audio_g1::n_8252E728;
// Ported by tools/port_natives.py from PGR4 native 82915CF8 (same instructions, addresses remapped).
namespace n_8253ACE0 = pgr4_sdk_audio_g1::n_8253ACE0;
// Ported by tools/port_natives.py from PGR4 native 82915D60 (same instructions, addresses remapped).
namespace n_8253AD48 = pgr4_sdk_audio_g1::n_8253AD48;
// Ported by tools/port_natives.py from PGR4 native 82915DC8 (same instructions, addresses remapped).
namespace n_8253ADB0 = pgr4_sdk_audio_g1::n_8253ADB0;
// Ported by tools/port_natives.py from PGR4 native 82915E30 (same instructions, addresses remapped).
namespace n_8253AE18 = pgr4_sdk_audio_g1::n_8253AE18;
// Ported by tools/port_natives.py from PGR4 native 82915E98 (same instructions, addresses remapped).
namespace n_8253AE80 = pgr4_sdk_audio_g1::n_8253AE80;
// Ported by tools/port_natives.py from PGR4 native 82915F00 (same instructions, addresses remapped).
namespace n_8253AEE8 = pgr4_sdk_audio_g1::n_8253AEE8;
// Ported by tools/port_natives.py from PGR4 native 82915F68 (same instructions, addresses remapped).
namespace n_8253AF50 = pgr4_sdk_audio_g1::n_8253AF50;
// Ported by tools/port_natives.py from PGR4 native 829146D8 (same instructions, addresses remapped).
namespace n_8252FE10 = pgr4_sdk_audio_g1::n_8252FE10;
// Ported by tools/port_natives.py from PGR4 native 82914840 (same instructions, addresses remapped).
namespace n_8252FF58 = pgr4_sdk_audio_g1::n_8252FF58;
// Ported by tools/port_natives.py from PGR4 native 82914890 (same instructions, addresses remapped).
namespace n_8252FFA8 = pgr4_sdk_audio_g1::n_8252FFA8;
// Ported by tools/port_natives.py from PGR4 native 82914D30 (same instructions, addresses remapped).
namespace n_82530430 = pgr4_sdk_audio_g1::n_82530430;
// Ported by tools/port_natives.py from PGR4 native 82914E18 (same instructions, addresses remapped).
namespace n_825304E0 = pgr4_sdk_audio_g1::n_825304E0;
// Ported by tools/port_natives.py from PGR4 native 82914E58 (same instructions, addresses remapped).
namespace n_82530520 = pgr4_sdk_audio_g1::n_82530520;
// Ported by tools/port_natives.py from PGR4 native 82914F00 (same instructions, addresses remapped).
namespace n_825305B0 = pgr4_sdk_audio_g1::n_825305B0;
// Ported by tools/port_natives.py from PGR4 native 82914F38 (same instructions, addresses remapped).
namespace n_825305E8 = pgr4_sdk_audio_g1::n_825305E8;
// Ported by tools/port_natives.py from PGR4 native 829156C8 (same instructions, addresses remapped).
namespace n_82532ED8 = pgr4_sdk_audio_g1::n_82532ED8;
// Ported by tools/port_natives.py from PGR4 native 82914B28 (same instructions, addresses remapped).
namespace n_82530228 = pgr4_sdk_audio_g1::n_82530228;
// Ported by tools/port_natives.py from PGR4 native 82914BD0 (same instructions, addresses remapped).
namespace n_825302D0 = pgr4_sdk_audio_g1::n_825302D0;
// Ported by tools/port_natives.py from PGR4 native 82914978 (same instructions, addresses remapped).
namespace n_82530078 = pgr4_sdk_audio_g1::n_82530078;
// Ported by tools/port_natives.py from PGR4 native 82915028 (same instructions, addresses remapped).
namespace n_825308C8 = pgr4_sdk_audio_g1::n_825308C8;
// Ported by tools/port_natives.py from PGR4 native 8290E330 (same instructions, addresses remapped).
namespace n_823D0130 = pgr4_sdk_audio_g1::n_823D0130;
// Ported by tools/port_natives.py from PGR4 native 829153E0 (same instructions, addresses remapped).
namespace n_82532BE8 = pgr4_sdk_audio_g1::n_82532BE8;
// Ported by tools/port_natives.py from PGR4 native 829121C8 (same instructions, addresses remapped).
namespace n_825391D0 = pgr4_sdk_audio_g1::n_825391D0;
// Ported by tools/port_natives.py from PGR4 native 829120A0 (same instructions, addresses remapped).
namespace n_825390F0 = pgr4_sdk_audio_g1::n_825390F0;
}  // namespace banjo::hand
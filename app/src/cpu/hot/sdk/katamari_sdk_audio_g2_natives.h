// Beautiful Katamari: SDK library natives ported from Project Gotham Racing 4 (pgr4_sdk_audio_g2_natives.h) by tools/port_natives.py.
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

#ifndef PGR4_SDK_AUDIO_G2_OFF
#define PGR4_SDK_AUDIO_G2_OFF 0
#endif

#ifdef PGR4_CALL_VIRTUAL
#define G2_CALL_VIRTUAL(fn) PGR4_CALL_VIRTUAL(fn)
#else
#define G2_CALL_VIRTUAL(fn) REX_CALL_INDIRECT_FUNC(fn)
#endif

namespace banjo::hand {

namespace pgr4_sdk_audio_g2 {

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

#define G2_ST(call) do { if (!(call)) [[unlikely]] return true; } while (0)

// the 96-byte entry of the voice / context array: obj + 8 holds the array, the index is the low 32 bits of r4 (idx * 96 as
// the original's three shifts and adds make it)
[[gnu::always_inline]] inline u32 EntAddr(u8* base, u32 obj, u32 idx) { return idx * 96u + LdW(base, obj + 8u); }

#define G2_ENTER(N) \
  const u32 sp0 = ctx.r1.u32, sp1 = sp0 - (N); \
  { bool ok_ = true; REX_CHAIN_STORE(ok_ = StWs(s, base, sp1, sp0)); if (!ok_) [[unlikely]] return true; } \
  ctx.r1.u32 = sp1
#define G2_LEAVE() ctx.r1.u32 = sp0
#define G2_CALL(x) do { x; if (s.Stopped()) [[unlikely]] return true; } while (0)
#define G2_VCALL(t) do { if (s.Open()) [[unlikely]] return true; G2_CALL_VIRTUAL(t); } while (0)

constexpr u64 kEFail = 0xFFFFFFFF80004005ull;      // lis r3,-32768; ori r3,r3,16389
constexpr u64 kENotImpl = 0xFFFFFFFF80004001ull;   // ... 16385
constexpr u64 kEInvalidArg = 0xFFFFFFFF80070057ull;  // lis r3,-32761; ori r3,r3,87 (sign-extended)

#define G2_MEMSET_CONST(n, call) do { if (s.Open()) [[unlikely]] return true; REX_MEMSET_CONST(n, call); if (s.Stopped()) [[unlikely]] return true; } while (0)
// A constant-size memcpy / memset call as the generated code makes it: REX_MEMCPY_CONST copies inline when it can (and writes the stack slot r1-8
// the original's memcpy saves r3 in), else makes the call. A guarded (Logged) run ends before it (the inline copy is not recorded).
#define G2_MEMCPY_CONST(n, call) do { if (s.Open()) [[unlikely]] return true; REX_MEMCPY_CONST(n, call); if (s.Stopped()) [[unlikely]] return true; } while (0)
// ---------------------------------------------------------------------------------------------------------------------
// Adjustor thunks: r3 += DELTA (the adjustment from a secondary interface to the object, or the other way), then a tail call (or a
// REX_INL call of a leaf followed by the return). The callee is called as the original spells it; its result is the thunk's.
// ---------------------------------------------------------------------------------------------------------------------
#define G2_TAIL_ADD(DELTA, CALLEE) \
  template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { \
    if (kOff) return false; \
    ctx.r3.s64 = ctx.r3.s64 + (DELTA); \
    C::CALLEE(ctx, base, s); \
    return true; \
  }
#define G2_TAIL(CALLEE) \
  template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { \
    if (kOff) return false; \
    C::CALLEE(ctx, base, s); \
    return true; \
  }
// ---------------------------------------------------------------------------------------------------------------------
// Helpers shared by the natives below: the float store forms of the generated code (guard note first, the card mark where the
// original's store has one), and XAudio's recursive spin lock at 0x82CA.... (+4 depth, +8 owner thread (r13), +12 the saved IRQL
// byte), taken with KeRaiseIrqlToDpcLevel + KeAcquireSpinLockAtRaisedIrql and released with KeReleaseSpinLockFromRaisedIrql +
// KfLowerIrql in the original's order (lock order is behaviour: nothing here reorders, merges or drops a kernel call).
// ---------------------------------------------------------------------------------------------------------------------
#define G2_STORE_D_F32ANYC(r, d, v) do { const u32 a_ = u32(r) + u32(d); if (!s.Note(a_, 4)) [[unlikely]] return true; REX_STORE_D_F32ANY(a_, 0, v); ::banjo::hot::Card(base, a_, 1); } while (0)
#define G2_STORE_D_F32ANYN(r, d, v) do { const u32 a_ = u32(r) + u32(d); if (!s.Note(a_, 4)) [[unlikely]] return true; REX_STORE_D_F32ANY(a_, 0, v); } while (0)
#define G2_STORE_D_F32BEC(r, d, v) do { const u32 a_ = u32(r) + u32(d); if (!s.Note(a_, 4)) [[unlikely]] return true; REX_STORE_D_F32BE(a_, 0, v); ::banjo::hot::Card(base, a_, 1); } while (0)
#define G2_STORE_F32ANYC(x, v) do { const u32 a_ = u32(x); if (!s.Note(a_, 4)) [[unlikely]] return true; REX_STORE_F32ANY(a_, v); ::banjo::hot::Card(base, a_, 1); } while (0)
#define G2_CALL_B(x) do { x; if (s.Stopped()) [[unlikely]] return false; } while (0)

// Enter: raise, acquire (unless already owned by this thread), owner / IRQL byte stored, depth + 1 stored. `depth` receives the depth
// the original keeps in its register; `raised` the raise's result. false: the guarded run ended.
template <class C, class S>
[[gnu::always_inline]] inline bool LockEnterAt(PPCContext& __restrict ctx, u8* base, S& s, u64 lk64, u32& depth, u64& raised) {
  const u32 lk = u32(lk64);
  G2_CALL_B(C::__imp__KeRaiseIrqlToDpcLevel(ctx, base, s));
  raised = ctx.r3.u64;
  const u32 me = ctx.r13.u32;
  u32 d = LdW(base, lk + 4u);
  if (d == 0 || me != LdW(base, lk + 8u)) {
    ctx.r3.u64 = lk64;
    G2_CALL_B(C::__imp__KeAcquireSpinLockAtRaisedIrql(ctx, base, s));
    if (!StW(s, base, lk + 8u, me)) return false;
    if (!StB(s, base, lk + 12u, u32(raised))) return false;
    d = LdW(base, lk + 4u);
  }
  d += 1u;
  if (!StW(s, base, lk + 4u, d)) return false;
  depth = d;
  return true;
}
// Leave: when the depth is not zero and this thread owns the lock: depth - 1 stored; at zero the owner and the IRQL byte are cleared, the
// spin lock released and the IRQL lowered to the saved byte.
template <class C, class S>
[[gnu::always_inline]] inline bool LockLeaveAt(PPCContext& __restrict ctx, u8* base, S& s, u64 lk64) {
  const u32 lk = u32(lk64);
  const u32 depth = LdW(base, lk + 4u);
  if (depth == 0) return true;
  if (ctx.r13.u32 != LdW(base, lk + 8u)) return true;
  const u32 d = depth - 1u;
  if (!StW(s, base, lk + 4u, d)) return false;
  if (d != 0) return true;
  const u64 saved = LdB(base, lk + 12u);
  ctx.r3.u64 = lk64;
  if (!StB(s, base, lk + 12u, d)) return false;
  if (!StW(s, base, lk + 8u, d)) return false;
  G2_CALL_B(C::__imp__KeReleaseSpinLockFromRaisedIrql(ctx, base, s));
  ctx.r3.u64 = saved;
  G2_CALL_B(C::__imp__KfLowerIrql(ctx, base, s));
  return true;
}


// The same on the lock object embedded in a voice (this + 296): `lk` is the object's address as the original computes it (a 64-bit sum: the callee argument is that).
#define G2_ENTER_LOCK_AT(lk, depth, raised) \
  u32 depth = 0; u64 raised = 0; \
  if (!LockEnterAt<C>(ctx, base, s, (lk), depth, raised) || s.Stopped()) [[unlikely]] return true
#define G2_LEAVE_LOCK_AT(lk) if (!LockLeaveAt<C>(ctx, base, s, (lk)) || s.Stopped()) [[unlikely]] return true
// sub_825407D0: GetWord168: *out = the word at this+168; returns 0.
// Ported by tools/port_natives.py from PGR4 native 82919150 (same instructions, addresses remapped).
namespace n_825407D0 {

#if PGR4_SDK_AUDIO_G2_OFF || defined(PGR4_SDK_AUDIO_G2_OFF_825407D0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 v = LdW(base, ctx.r3.u32 + 168u);
  ctx.r3.u64 = 0;
  G2_ST(StW(s, base, ctx.r4.u32, v));
  return true;
}
}
// sub_8253EB60: state size = 120 * (byte at +68) + 88 * (byte at +12) + 312 stored through r4; returns 0.
// Ported by tools/port_natives.py from PGR4 native 82919C50 (same instructions, addresses remapped).
namespace n_8253EB60 {

#if PGR4_SDK_AUDIO_G2_OFF || defined(PGR4_SDK_AUDIO_G2_OFF_8253EB60)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 self = ctx.r3.u32;
  const u32 v = LdB(base, self + 68u) * 120u + LdB(base, self + 12u) * 88u + 312u;
  ctx.r3.u64 = 0;
  G2_ST(StW(s, base, ctx.r4.u32, v));
  return true;
}
}
// sub_82540F68: state size = 120 * (byte at +68) + 276 stored through r4; returns 0.
// Ported by tools/port_natives.py from PGR4 native 8291C068 (same instructions, addresses remapped).
namespace n_82540F68 {

#if PGR4_SDK_AUDIO_G2_OFF || defined(PGR4_SDK_AUDIO_G2_OFF_82540F68)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 v = LdB(base, ctx.r3.u32 + 68u) * 120u + 276u;
  ctx.r3.u64 = 0;
  G2_ST(StW(s, base, ctx.r4.u32, v));
  return true;
}
}
// sub_82540780: GetByte172: *(u8*)out = the byte at this+172; returns 0.
// Ported by tools/port_natives.py from PGR4 native 8291B868 (same instructions, addresses remapped).
namespace n_82540780 {

#if PGR4_SDK_AUDIO_G2_OFF || defined(PGR4_SDK_AUDIO_G2_OFF_82540780)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 v = LdB(base, ctx.r3.u32 + 172u);
  ctx.r3.u64 = 0;
  G2_ST(StB(s, base, ctx.r4.u32, v));
  return true;
}
}
// sub_82540790 / 825407A0: GetFloat112 / GetFloat116: the single at this+112 / +116 copied to *out (lfs then stfs: a signalling NaN is quieted); returns 0.
// Ported by tools/port_natives.py from PGR4 native 8291B878 (same instructions, addresses remapped).
namespace n_82540790 {

#if PGR4_SDK_AUDIO_G2_OFF || defined(PGR4_SDK_AUDIO_G2_OFF_82540790)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 w = LdW(base, ctx.r3.u32 + 112u);
  ctx.r3.u64 = 0;
  G2_ST(StW(s, base, ctx.r4.u32, QuietBits(w)));
  return true;
}
}
// Ported by tools/port_natives.py from PGR4 native 8291B8D0 (same instructions, addresses remapped).
namespace n_825407A0 {

#if PGR4_SDK_AUDIO_G2_OFF || defined(PGR4_SDK_AUDIO_G2_OFF_825407A0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 w = LdW(base, ctx.r3.u32 + 116u);
  ctx.r3.u64 = 0;
  G2_ST(StW(s, base, ctx.r4.u32, QuietBits(w)));
  return true;
}
}
// sub_825407B0: *out = (halfword at this+108) * (word at this+120) (a 32-bit product); returns 0.
// Ported by tools/port_natives.py from PGR4 native 8291B8E0 (same instructions, addresses remapped).
namespace n_825407B0 {

#if PGR4_SDK_AUDIO_G2_OFF || defined(PGR4_SDK_AUDIO_G2_OFF_825407B0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 self = ctx.r3.u32;
  const u32 v = LdH(base, self + 108u) * LdW(base, self + 120u);
  ctx.r3.u64 = 0;
  G2_ST(StW(s, base, ctx.r4.u32, v));
  return true;
}
}
// sub_82538800: *out = this - 4 (the interface pointer to its object); r3 is not touched.
// Ported by tools/port_natives.py from PGR4 native 8291B950 (same instructions, addresses remapped).
namespace n_82538800 {

#if PGR4_SDK_AUDIO_G2_OFF || defined(PGR4_SDK_AUDIO_G2_OFF_82538800)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  G2_ST(StW(s, base, ctx.r4.u32, u32(ctx.r3.u64 - 4u)));
  return true;
}
}
// sub_8253DC80: SeekBlock(r3 = table base, r4 = its size, r5 = block index): walks the 2 KB-block chain from the block at base + (index << 11) ((low byte + 1) blocks each) while it stays inside the table and keeps
// the last two blocks' offsets; takes the later one unless the header's top 6 bits are zero (then the earlier); sums 32 + the 15-bit field of its header with the packed deltas (count - 1 steps of the same 3-bit
// shifted-word scheme) and adds the block's (index << 14) offset: returns that sum in r3.
// Ported by tools/port_natives.py from PGR4 native 82918CA0 (same instructions, addresses remapped).
namespace n_8253DC80 {

#if PGR4_SDK_AUDIO_G2_OFF || defined(PGR4_SDK_AUDIO_G2_OFF_8253DC80)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u64 r3 = ctx.r3.u64;
  u64 r6 = r3 + ctx.r4.u64;
  u64 r10 = u64(u32(ctx.r5.u32 << 11)) + r3;
  u64 r8 = u32(ctx.r5.u32 << 14);
  u64 r5 = r10, r4 = r8;
  u64 r7 = LdW(base, u32(r10));
  u64 r11 = (r7 & 0xFFu) + 1u;
  u64 r9 = u32(u32(r11) << 11);
  r11 = r9 + r10;
  if (u32(r11) < u32(r6)) {
    do {
      r9 = u32(u32(r9) << 3);
      r7 = LdW(base, u32(r11));
      r4 = r8;
      r8 = r9 + r8;
      r9 = (r7 & 0xFFu) + 1u;
      r5 = r10;
      r10 = r11;
      r9 = u32(u32(r9) << 11);
      r11 = r11 + r9;
    } while (u32(r11) < u32(r6));
  }
  if ((u32(r7) & 0xFC000000u) == 0u) { r10 = r5; r8 = r4; }
  r11 = LdW(base, u32(r10));
  r9 = u32(r11) >> 26;
  r11 = (u32(r11) >> 11) & 0x7FFFu;
  r11 = r11 + 32u;
  if (u32(r9) > 1u) {
    r9 = r9 - 1u;
    do {
      const u32 w = LdW(base, (u32(r11) >> 3) + u32(r10));
      const u32 sh = u32(r11) & 7u;
      r9 = r9 - 1u;
      r11 = u64(w << sh >> 17) + r11;
    } while (u32(r9) != 0u);
  }
  ctx.r3.u64 = r11 + r8;
  return true;
}
}
// ---------------------------------------------------------------------------------------------------------------------
// Interface forwarding: accessors that ask the inner object (the interface at this+16) through its vtable for an object pointer
// written to the frame, then read or write one of its fields. Indirect calls (bctrl) are made with G2_VCALL at the original's point,
// the target read at that moment.
// ---------------------------------------------------------------------------------------------------------------------

// The common head: r3 = this + 16, r4 = r1 + 80 (the out slot), vtable[22] of the inner object called. false: nothing more to do.
#define G2_QUERY_INNER() \
  ctx.r3.s64 = ctx.r3.s64 + 16; \
  ctx.r4.s64 = i64(sp1) + 80; \
  { const u32 vt_ = LdW(base, ctx.r3.u32); const u32 fn_ = LdW(base, vt_ + 88u); G2_VCALL(fn_); }
// ---------------------------------------------------------------------------------------------------------------------
// Entry points of the voice object that act on its inner interface (this + 16) under the global lock, and the factories.
// ---------------------------------------------------------------------------------------------------------------------
// Leave with the depth in a register that is read fresh for the owner (the original's pattern after a body that may call out).
#define G2_VCALL_INNER(inner, a4, a5) do { \
    const u32 vt_ = LdW(base, (inner)); \
    ctx.r5.s64 = (a5); ctx.r4.s64 = (a4); ctx.r3.u64 = (inner); \
    const u32 fn_ = LdW(base, vt_ + 84u); \
    G2_VCALL(fn_); } while (0)
// sub_8252E220: Barrier(this, r4 = an 8-byte flag array): nothing when the word this+304 is 0; else the byte r4[thread index (byte at r13+268)] = 1; the six words this+308 .. this+328 give the pattern
// P (byte i of the doubleword = (word at this+308+4*... non-zero): bytes 0..5 = words 308, 312, 316, 320, 324, 328 non-zero) and the doubleword at r4 is read: zero returns; equal to P: the doubleword is cleared
// and the function returns; else the original spins (rex_spin_hint, re-reading the doubleword) until another thread changes it. The native decides on the first pass: where the original would spin it declines (before
// anything is written), as it does when the byte store would change one of the six words.
// Ported by tools/port_natives.py from PGR4 native 8291CA48 (same instructions, addresses remapped).
namespace n_8252E220 {

#if PGR4_SDK_AUDIO_G2_OFF || defined(PGR4_SDK_AUDIO_G2_OFF_8252E220)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 self = ctx.r3.u32;
  if (s32(LdW(base, self + 304u)) == 0) return true;
  const u32 dst = ctx.r4.u32;
  const u32 slot = LdB(base, ctx.r13.u32 + 268u) + dst;
  if (slot + 1u > self + 308u && slot < self + 332u) [[unlikely]] return false;
  u64 pat = 0;
  for (u32 i = 0; i < 6u; ++i) if (LdW(base, self + 308u + 4u * i) != 0u) pat |= u64(1) << (56u - 8u * i);
  u64 w = LdD(base, dst);
  if (slot >= dst && slot - dst < 8u) { const unsigned sh = 56u - 8u * (slot - dst); w = (w & ~(u64(0xFF) << sh)) | (u64(1) << sh); }
  if (w != 0 && w != pat) [[unlikely]] return false;
  G2_ST(StB(s, base, slot, 1));
  if (w != 0) G2_ST(StD(s, base, dst, 0));
  return true;
}
}
}  // namespace pgr4_sdk_audio_g2
// Ported by tools/port_natives.py from PGR4 native 82919150 (same instructions, addresses remapped).
namespace n_825407D0 = pgr4_sdk_audio_g2::n_825407D0;
// Ported by tools/port_natives.py from PGR4 native 82919C50 (same instructions, addresses remapped).
namespace n_8253EB60 = pgr4_sdk_audio_g2::n_8253EB60;
// Ported by tools/port_natives.py from PGR4 native 8291C068 (same instructions, addresses remapped).
namespace n_82540F68 = pgr4_sdk_audio_g2::n_82540F68;
// Ported by tools/port_natives.py from PGR4 native 8291B868 (same instructions, addresses remapped).
namespace n_82540780 = pgr4_sdk_audio_g2::n_82540780;
// Ported by tools/port_natives.py from PGR4 native 8291B878 (same instructions, addresses remapped).
namespace n_82540790 = pgr4_sdk_audio_g2::n_82540790;
// Ported by tools/port_natives.py from PGR4 native 8291B8D0 (same instructions, addresses remapped).
namespace n_825407A0 = pgr4_sdk_audio_g2::n_825407A0;
// Ported by tools/port_natives.py from PGR4 native 8291B8E0 (same instructions, addresses remapped).
namespace n_825407B0 = pgr4_sdk_audio_g2::n_825407B0;
// Ported by tools/port_natives.py from PGR4 native 8291B950 (same instructions, addresses remapped).
namespace n_82538800 = pgr4_sdk_audio_g2::n_82538800;
// Ported by tools/port_natives.py from PGR4 native 82918CA0 (same instructions, addresses remapped).
namespace n_8253DC80 = pgr4_sdk_audio_g2::n_8253DC80;
// Ported by tools/port_natives.py from PGR4 native 8291CA48 (same instructions, addresses remapped).
namespace n_8252E220 = pgr4_sdk_audio_g2::n_8252E220;
}  // namespace banjo::hand
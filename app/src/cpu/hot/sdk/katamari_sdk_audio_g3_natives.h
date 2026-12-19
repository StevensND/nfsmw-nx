// Beautiful Katamari: SDK library natives ported from Project Gotham Racing 4 (pgr4_sdk_audio_g3_natives.h) by tools/port_natives.py.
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

#ifndef PGR4_SDK_AUDIO_G3_OFF
#define PGR4_SDK_AUDIO_G3_OFF 0
#endif

#ifdef PGR4_CALL_VIRTUAL
#define G3_CALL_VIRTUAL(fn) PGR4_CALL_VIRTUAL(fn)
#else
#define G3_CALL_VIRTUAL(fn) REX_CALL_INDIRECT_FUNC(fn)
#endif

namespace banjo::hand {

namespace pgr4_sdk_audio_g3 {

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

#define G3_ST(call) do { if (!(call)) [[unlikely]] return true; } while (0)

// the 96-byte entry of the voice / context array: obj + 8 holds the array, the index is the low 32 bits of r4 (idx * 96 as
// the original's three shifts and adds make it)
[[gnu::always_inline]] inline u32 EntAddr(u8* base, u32 obj, u32 idx) { return idx * 96u + LdW(base, obj + 8u); }

#define G3_ENTER(N) \
  const u32 sp0 = ctx.r1.u32, sp1 = sp0 - (N); \
  { bool ok_ = true; REX_CHAIN_STORE(ok_ = StWs(s, base, sp1, sp0)); if (!ok_) [[unlikely]] return true; } \
  ctx.r1.u32 = sp1
#define G3_LEAVE() ctx.r1.u32 = sp0
#define G3_CALL(x) do { x; if (s.Stopped()) [[unlikely]] return true; } while (0)
#define G3_VCALL(t) do { if (s.Open()) [[unlikely]] return true; G3_CALL_VIRTUAL(t); } while (0)

constexpr u64 kEFail = 0xFFFFFFFF80004005ull;      // lis r3,-32768; ori r3,r3,16389
constexpr u64 kENotImpl = 0xFFFFFFFF80004001ull;   // ... 16385
constexpr u64 kEInvalidArg = 0xFFFFFFFF80070057ull;  // lis r3,-32761; ori r3,r3,87 (sign-extended)

// A constant-size memcpy / memset call as the generated code makes it: REX_MEMCPY_CONST copies inline when it can (and writes the stack slot r1-8
// the original's memcpy saves r3 in), else makes the call. A guarded (Logged) run ends before it (the inline copy is not recorded).
#define G3_MEMCPY_CONST(n, call) do { if (s.Open()) [[unlikely]] return true; REX_MEMCPY_CONST(n, call); if (s.Stopped()) [[unlikely]] return true; } while (0)
#define G3_CALL_B(x) do { x; if (s.Stopped()) [[unlikely]] return false; } while (0)


// The spin lock enter / leave as the original inlines them: leaves the depth in `depth`. The lock's byte at +12 is read again at the release.
// ---------------------------------------------------------------------------------------------------------------------
// Leaves of the engine / voice objects (no guest calls): accessors, setters, small table walks, the counter array.
// ---------------------------------------------------------------------------------------------------------------------

// sub_825044A8: AddRef(this): the count at +4 is incremented; the stored word wraps, the returned register does not.
// Ported by tools/port_natives.py from PGR4 native 8291E2B0 (same instructions, addresses remapped).
namespace n_825044A8 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_825044A8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  const u64 n = u64(LdW(base, o + 4u)) + 1u;
  ctx.r3.u64 = n;
  G3_ST(StW(s, base, o + 4u, u32(n)));
  return true;
}
}

// sub_82530D58 / 82530DE0: dispatch through a two-part table of 8-byte entries {fn0, fn1}: r4 = pointer to a key byte, key < 128 selects
// entry [this+12] + 8 * key (the count is the word at this+8), key >= 128 selects [this+20] + 8 * (key - 128) (the count at this+16).
// An entry whose two words are not both non-zero is no entry: E_NOTIMPL. Else a tail call: 82530D58 calls fn0 with (key pointer, r5),
// 82530DE0 calls fn1 with (key pointer, r5 -> r4, r6 -> r5).
template <bool SECOND>
[[gnu::always_inline]] inline u32 TableEntry(u8* base, u32 self, u32 keyp) {
  const u32 key = LdB(base, keyp);
  u32 idx, tab;
  if (key > 127) {
    idx = key - 128u;
    if (!(idx < LdW(base, self + 16u))) return 0;
    tab = LdW(base, self + 20u);
  } else {
    idx = key;
    if (!(idx < LdW(base, self + 8u))) return 0;
    tab = LdW(base, self + 12u);
  }
  const u32 e = (idx << 3) + tab;
  if (LdW(base, e + 4u) == 0) return 0;
  if (LdW(base, e + 0u) == 0) return 0;
  return e;
}
// Ported by tools/port_natives.py from PGR4 native 8291E2C8 (same instructions, addresses remapped).
namespace n_82530D58 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82530D58)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 e = TableEntry<false>(base, ctx.r3.u32, ctx.r4.u32);
  ctx.r3.u64 = ctx.r4.u64;
  if (e == 0) { ctx.r3.u64 = kENotImpl; return true; }
  const u32 fn = LdW(base, e);
  ctx.r4.u64 = ctx.r5.u64;
  G3_VCALL(fn);
  return true;
}
}
// Ported by tools/port_natives.py from PGR4 native 8291E350 (same instructions, addresses remapped).
namespace n_82530DE0 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82530DE0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 e = TableEntry<true>(base, ctx.r3.u32, ctx.r4.u32);
  ctx.r3.u64 = ctx.r4.u64;
  ctx.r4.u64 = ctx.r5.u64;
  if (e == 0) { ctx.r3.u64 = kENotImpl; return true; }
  const u32 fn = LdW(base, e + 4u);
  ctx.r5.u64 = ctx.r6.u64;
  G3_VCALL(fn);
  return true;
}
}

// sub_82532C08 / 82530CA8 / 82530CC8: from an interface pointer to its object (this - 8; null stays null) and a tail call of the
// object's vtable slot 2 / 5 / 6. A null this makes the original read the vtable at address 0: declined.
#define G3_ITF_TAIL(OFF) \
  template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { \
    if (kOff) return false; \
    if (ctx.r3.u32 == 0) [[unlikely]] return false; \
    ctx.r3.s64 = ctx.r3.s64 - 8; \
    const u32 vt = LdW(base, ctx.r3.u32); \
    const u32 fn = LdW(base, vt + (OFF)); \
    G3_VCALL(fn); \
    return true; \
  }
// Ported by tools/port_natives.py from PGR4 native 8291E250 (same instructions, addresses remapped).
namespace n_82532C08 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82532C08)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
G3_ITF_TAIL(8)
}
// Ported by tools/port_natives.py from PGR4 native 8291E270 (same instructions, addresses remapped).
namespace n_82530CA8 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82530CA8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
G3_ITF_TAIL(20)
}
// Ported by tools/port_natives.py from PGR4 native 8291E290 (same instructions, addresses remapped).
namespace n_82530CC8 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82530CC8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
G3_ITF_TAIL(24)
}

// sub_82531070: for the byte list {count at r4[0]; bytes at *(r4+4)}: each byte minus 128 indexes the 8-byte entry array at this+20 (count at
// this+16); an entry whose two words are both non-zero has both words cleared. The count and the list pointer are read again every pass.
// Ported by tools/port_natives.py from PGR4 native 8291E5E0 (same instructions, addresses remapped).
namespace n_82531070 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82531070)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32, l = ctx.r4.u32;
  u32 i = 0;
  if (LdB(base, l) != 0) {
    do {
      const u32 idx = LdB(base, LdW(base, l + 4u) + i) - 128u;
      if (idx < LdW(base, o + 16u)) {
        const u32 e = (idx << 3) + LdW(base, o + 20u);
        if (LdW(base, e + 4u) != 0 && LdW(base, e) != 0) {
          G3_ST(StW(s, base, e, 0));
          G3_ST(StW(s, base, e + 4u, 0));
        }
      }
      i += 1u;
    } while (i < LdB(base, l));
  }
  ctx.r3.u64 = 0;
  return true;
}
}

// sub_825310E8: size of a format description: p = *this; 8 * max over its n records (n = byte at p[0], 12-byte records at p[4]) of
// (the record's first byte + 1); 0 for a null this / p or no records.
// Ported by tools/port_natives.py from PGR4 native 8291E658 (same instructions, addresses remapped).
namespace n_825310E8 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_825310E8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S&) {
  if (kOff) return false;
  const u32 self = ctx.r3.u32;
  ctx.r3.u64 = 0;
  if (self == 0) return true;
  const u32 p = LdW(base, self);
  if (p == 0) return true;
  u32 n = LdB(base, p), mx = 0;
  if (n != 0) {
    u32 rec = LdW(base, p + 4u);
    do {
      const u32 v = LdB(base, rec) + 1u;
      if (v > mx) mx = v;
      n -= 1u; rec += 12u;
    } while (n != 0);
  }
  ctx.r3.u64 = u32(mx << 3);
  return true;
}
}

// sub_82531388: fills a 8-byte format record at r4 from the description r3: out[0] = 0, out[1] = (description byte 0 == 4: the sum of the
// bytes at 12 + 8 * i, i < count (byte at +4); else the byte at +4), out word 4 = 48000.
// Ported by tools/port_natives.py from PGR4 native 8291E8F8 (same instructions, addresses remapped).
namespace n_82531388 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82531388)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 d = ctx.r3.u32, out = ctx.r4.u32;
  u32 v;
  if (LdB(base, d) == 4u) {
    const u32 cnt = LdB(base, d + 4u);
    u64 sum = 0;
    if (cnt != 0) {
      u32 i = 0;
      do {
        sum += LdB(base, d + (i << 3) + 12u);
        i = (i + 1u) & 0xFFu;
      } while (i < cnt);
    }
    v = u32(sum);
  } else {
    v = LdB(base, d + 4u);
  }
  G3_ST(StB(s, base, out + 1u, v));
  G3_ST(StB(s, base, out, 0));
  G3_ST(StW(s, base, out + 4u, 48000));
  return true;
}
}

// sub_82531A08 / 82531A18: GetWord48 / GetByte12: *out = this[48] (word) / this[12] (byte); returns 0.
// Ported by tools/port_natives.py from PGR4 native 8291EF08 (same instructions, addresses remapped).
namespace n_82531A08 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82531A08)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 v = LdW(base, ctx.r3.u32 + 48u);
  ctx.r3.u64 = 0;
  G3_ST(StW(s, base, ctx.r4.u32, v));
  return true;
}
}
// Ported by tools/port_natives.py from PGR4 native 8291EF18 (same instructions, addresses remapped).
namespace n_82531A18 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82531A18)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 v = LdB(base, ctx.r3.u32 + 12u);
  ctx.r3.u64 = 0;
  G3_ST(StB(s, base, ctx.r4.u32, v));
  return true;
}
}
// sub_82531A28: *out = the two words at this+52, this+56 (the second read after the first store); returns 0.
// Ported by tools/port_natives.py from PGR4 native 8291EF28 (same instructions, addresses remapped).
namespace n_82531A28 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82531A28)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 p = ctx.r3.u32 + 52u, out = ctx.r4.u32;
  ctx.r3.u64 = 0;
  G3_ST(StW(s, base, out, LdW(base, p)));
  G3_ST(StW(s, base, out + 4u, LdW(base, p + 4u)));
  return true;
}
}
// sub_82837140: returns E_FAIL.
// Ported by tools/port_natives.py from PGR4 native 8291EF48 (same instructions, addresses remapped).
namespace n_82837140 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82837140)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8*, S&) {
  if (kOff) return false;
  ctx.r3.u64 = kEFail;
  return true;
}
}

// sub_82532548: describes a source in the 32-byte format record at r4 (eight zero words first, then fields of the description r3: byte 1,
// 48000 at +4, words 12 / 20 / 24, bytes 8 / 9 (1 / 6 when zero), word 16). The record may overlap the description: same order as the original.
// Ported by tools/port_natives.py from PGR4 native 8291F8C0 (same instructions, addresses remapped).
namespace n_82532548 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82532548)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 d = ctx.r3.u32, o = ctx.r4.u32;
  for (u32 i = 0; i < 8; ++i) G3_ST(StWs(s, base, o + 4u * i, 0));
  G3_ST(StBs(s, base, o, 0));
  G3_ST(StBs(s, base, o + 1u, LdB(base, d + 1u)));
  G3_ST(StWs(s, base, o + 4u, 48000));
  G3_ST(StWs(s, base, o + 8u, LdW(base, d + 12u)));
  G3_ST(StWs(s, base, o + 16u, LdW(base, d + 20u)));
  G3_ST(StWs(s, base, o + 20u, LdW(base, d + 24u)));
  { u32 v = LdB(base, d + 8u); if (v == 0) v = 1; G3_ST(StBs(s, base, o + 24u, v)); }
  { u32 v = LdB(base, d + 9u); if (v == 0) v = 6; G3_ST(StBs(s, base, o + 25u, v)); }
  G3_ST(StWs(s, base, o + 28u, LdW(base, d + 16u)));
  return true;
}
}
// sub_82532750: GetByte61: *out = this[61]; returns 0.
// Ported by tools/port_natives.py from PGR4 native 8291FAC8 (same instructions, addresses remapped).
namespace n_82532750 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82532750)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 v = LdB(base, ctx.r3.u32 + 61u);
  ctx.r3.u64 = 0;
  G3_ST(StB(s, base, ctx.r4.u32, v));
  return true;
}
}

// sub_82541A28: initialises two empty circular lists: this = {this, this, 0}, and the list head at this+12 = {this+12, this+12, 0 at +20}
// (word 8 and word 20 cleared).
// Ported by tools/port_natives.py from PGR4 native 82920158 (same instructions, addresses remapped).
namespace n_82541A28 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82541A28)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  G3_ST(StW(s, base, o, o));
  G3_ST(StW(s, base, o + 4u, o));
  G3_ST(StW(s, base, o + 8u, 0));
  G3_ST(StW(s, base, o + 20u, 0));
  G3_ST(StW(s, base, o + 12u, o + 12u));
  G3_ST(StW(s, base, o + 16u, o + 12u));
  return true;
}
}

// sub_825336A8: advances the cursor at this+16 by r4 rounded up to a multiple of 4.
// Ported by tools/port_natives.py from PGR4 native 82930CA0 (same instructions, addresses remapped).
namespace n_825336A8 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_825336A8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32;
  const u32 add = (ctx.r4.u32 + 3u) & ~3u;
  G3_ST(StW(s, base, o + 16u, add + LdW(base, o + 16u)));
  return true;
}
}
// sub_82533820: this[16] - this[20] (a size: the cursor minus the base).
// Ported by tools/port_natives.py from PGR4 native 82930E18 (same instructions, addresses remapped).
namespace n_82533820 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82533820)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S&) {
  if (kOff) return false;
  ctx.r3.s64 = i64(LdW(base, ctx.r3.u32 + 16u)) - i64(LdW(base, ctx.r3.u32 + 20u));
  return true;
}
}
// sub_825345D8: this+52 (two words) = *r4 (two words).
// Ported by tools/port_natives.py from PGR4 native 82931BD0 (same instructions, addresses remapped).
namespace n_825345D8 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_825345D8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32 + 52u, in = ctx.r4.u32;
  G3_ST(StW(s, base, o, LdW(base, in)));
  G3_ST(StW(s, base, o + 4u, LdW(base, in + 4u)));
  return true;
}
}
// sub_825348C8 / 82534900: GetByte5 / SetByte5 of the 8-byte slot [byte r4] of the table at this+36 (count byte at this+60):
// an index at or above the count is E_INVALIDARG; else the byte at slot + 5 is stored through r5 / set from r5; returns 0.
// Ported by tools/port_natives.py from PGR4 native 82931EC0 (same instructions, addresses remapped).
namespace n_825348C8 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_825348C8)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32, i = ctx.r4.u32 & 0xFFu;
  if (!(i < LdB(base, o + 60u))) { ctx.r3.u64 = kEInvalidArg; return true; }
  const u32 v = LdB(base, (i << 3) + LdW(base, o + 36u) + 5u);
  ctx.r3.u64 = 0;
  G3_ST(StB(s, base, ctx.r5.u32, v));
  return true;
}
}
// Ported by tools/port_natives.py from PGR4 native 82931EF8 (same instructions, addresses remapped).
namespace n_82534900 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82534900)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 o = ctx.r3.u32, i = ctx.r4.u32 & 0xFFu;
  if (!(i < LdB(base, o + 60u))) { ctx.r3.u64 = kEInvalidArg; return true; }
  const u32 e = (i << 3) + LdW(base, o + 36u);
  ctx.r3.u64 = 0;
  G3_ST(StB(s, base, e + 5u, ctx.r5.u32));
  return true;
}
}
// sub_82534838 / 82534880: forwards to the object in slot [byte r4] of the table at this+36 (8-byte slots, the object pointer first; count byte
// at this+60): an index at or above the count is E_INVALIDARG; else a tail call of that object's vtable slot 3 / 4 with
// (object, r5 as r4... : r3 = object, r4 = the original r5, r5 = the original r6, r6 = the original r7).
#define G3_SLOT_FWD(OFF) \
  template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { \
    if (kOff) return false; \
    const u32 o = ctx.r3.u32, i = ctx.r4.u32 & 0xFFu; \
    if (!(i < LdB(base, o + 60u))) { ctx.r3.u64 = kEInvalidArg; return true; } \
    const u64 a5 = ctx.r5.u64; \
    ctx.r5.u64 = ctx.r6.u64; \
    ctx.r6.u64 = ctx.r7.u64; \
    ctx.r4.u64 = a5; \
    const u32 obj = LdW(base, (i << 3) + LdW(base, o + 36u)); \
    ctx.r3.u64 = obj; \
    const u32 fn = LdW(base, LdW(base, obj) + (OFF)); \
    G3_VCALL(fn); \
    return true; \
  }
// Ported by tools/port_natives.py from PGR4 native 82931E30 (same instructions, addresses remapped).
namespace n_82534838 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82534838)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
G3_SLOT_FWD(12)
}
// Ported by tools/port_natives.py from PGR4 native 82931E78 (same instructions, addresses remapped).
namespace n_82534880 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82534880)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
G3_SLOT_FWD(16)
}

// A method that calls one callee with this (the callee's own r4 / r5 are the caller's) and returns this: 8291.... (sub_8291....),
// 8291.... (sub_8291....), 8293.... (sub_8293...., spelled __imp__), 8293.... (sub_8293...., then vtable word 0x8224....).
#define G3_CALL_THIS(FRAME, CALLEE) \
  template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) { \
    if (kOff) return false; \
    const u64 self = ctx.r3.u64; \
    G3_ENTER(FRAME); \
    G3_CALL(C::CALLEE(ctx, base, s)); \
    ctx.r3.u64 = self; \
    G3_LEAVE(); \
    return true; \
  }
// sub_825312D0: *out(r4) = 24 + sub_825310E8(this) (the format size); returns 0.
// Ported by tools/port_natives.py from PGR4 native 8291E840 (same instructions, addresses remapped).
namespace n_825312D0 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_825312D0)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u32 out = ctx.r4.u32;
  G3_ENTER(96);
  G3_CALL(C::__imp__sub_825310E8(ctx, base, s));
  const u64 r11 = ctx.r3.u64 + 24u;
  ctx.r3.u64 = 0;
  G3_ST(StWs(s, base, out, u32(r11)));
  G3_LEAVE();
  return true;
}
}

// sub_82541968: the entries array: r4 & 0xFF entries of 120 bytes allocated by r5 (vtable slot 5) into this+24; each entry's node at entry + this[20]
// is appended to the circular list headed at this+12; each entry's first two words point at itself.
// Ported by tools/port_natives.py from PGR4 native 82920098 (same instructions, addresses remapped).
namespace n_82541968 {

#if PGR4_SDK_AUDIO_G3_OFF || defined(PGR4_SDK_AUDIO_G3_OFF_82541968)
inline constexpr bool kOff = true;
#else
inline constexpr bool kOff = false;
#endif
template <class C, class S> inline bool Native(PPCContext& __restrict ctx, u8* base, S& s) {
  if (kOff) return false;
  const u64 self = ctx.r3.u64, alloc = ctx.r5.u64;
  const u32 cnt = ctx.r4.u32 & 0xFFu;
  G3_ENTER(112);
  const u32 o = u32(self);
  if (cnt != 0) {
    ctx.r4.u64 = u64(cnt) * 120u;
    ctx.r3.u64 = alloc;
    { const u32 fn = LdW(base, LdW(base, u32(alloc)) + 20u); G3_VCALL(fn); }
    G3_ST(StW(s, base, o + 24u, ctx.r3.u32));
    const u32 head = o + 12u;
    u32 off = 0, n = cnt;
    do {
      n -= 1u;
      u32 e = off + LdW(base, o + 24u);
      G3_ST(StW(s, base, e, e));
      e = off + LdW(base, o + 24u);
      G3_ST(StW(s, base, e + 4u, LdW(base, e)));
      const u32 node = (LdW(base, head + 8u) + off) + LdW(base, o + 24u);
      off += 120u;
      G3_ST(StW(s, base, node, head));
      G3_ST(StW(s, base, node + 4u, LdW(base, head + 4u)));
      G3_ST(StW(s, base, head + 4u, node));
      G3_ST(StW(s, base, LdW(base, node + 4u), node));
    } while (n != 0);
  }
  G3_LEAVE();
  return true;
}
}
#define G3_LST(call) do { if (!(call)) [[unlikely]] return true; } while (0)
// stfs of a computed single to a heap object: recorded, stored big-endian, the card marked (the generated code's REX_STORE_D_F32BE_C)
#define G3_STF(a, v) do { const u32 a_ = u32(a); if (!s.Note(a_, 4)) [[unlikely]] return true; REX_STORE_D_F32BE(a_, 0, v); ::banjo::hot::Card(base, a_, 1); } while (0)
}  // namespace pgr4_sdk_audio_g3

// Ported by tools/port_natives.py from PGR4 native 8291E2B0 (same instructions, addresses remapped).
namespace n_825044A8 = pgr4_sdk_audio_g3::n_825044A8;
// Ported by tools/port_natives.py from PGR4 native 8291E2C8 (same instructions, addresses remapped).
namespace n_82530D58 = pgr4_sdk_audio_g3::n_82530D58;
// Ported by tools/port_natives.py from PGR4 native 8291E350 (same instructions, addresses remapped).
namespace n_82530DE0 = pgr4_sdk_audio_g3::n_82530DE0;
// Ported by tools/port_natives.py from PGR4 native 8291E250 (same instructions, addresses remapped).
namespace n_82532C08 = pgr4_sdk_audio_g3::n_82532C08;
// Ported by tools/port_natives.py from PGR4 native 8291E270 (same instructions, addresses remapped).
namespace n_82530CA8 = pgr4_sdk_audio_g3::n_82530CA8;
// Ported by tools/port_natives.py from PGR4 native 8291E290 (same instructions, addresses remapped).
namespace n_82530CC8 = pgr4_sdk_audio_g3::n_82530CC8;
// Ported by tools/port_natives.py from PGR4 native 8291E5E0 (same instructions, addresses remapped).
namespace n_82531070 = pgr4_sdk_audio_g3::n_82531070;
// Ported by tools/port_natives.py from PGR4 native 8291E658 (same instructions, addresses remapped).
namespace n_825310E8 = pgr4_sdk_audio_g3::n_825310E8;
// Ported by tools/port_natives.py from PGR4 native 8291E8F8 (same instructions, addresses remapped).
namespace n_82531388 = pgr4_sdk_audio_g3::n_82531388;
// Ported by tools/port_natives.py from PGR4 native 8291EF08 (same instructions, addresses remapped).
namespace n_82531A08 = pgr4_sdk_audio_g3::n_82531A08;
// Ported by tools/port_natives.py from PGR4 native 8291EF18 (same instructions, addresses remapped).
namespace n_82531A18 = pgr4_sdk_audio_g3::n_82531A18;
// Ported by tools/port_natives.py from PGR4 native 8291EF28 (same instructions, addresses remapped).
namespace n_82531A28 = pgr4_sdk_audio_g3::n_82531A28;
// Ported by tools/port_natives.py from PGR4 native 8291EF48 (same instructions, addresses remapped).
namespace n_82837140 = pgr4_sdk_audio_g3::n_82837140;
// Ported by tools/port_natives.py from PGR4 native 8291F8C0 (same instructions, addresses remapped).
namespace n_82532548 = pgr4_sdk_audio_g3::n_82532548;
// Ported by tools/port_natives.py from PGR4 native 8291FAC8 (same instructions, addresses remapped).
namespace n_82532750 = pgr4_sdk_audio_g3::n_82532750;
// Ported by tools/port_natives.py from PGR4 native 82920158 (same instructions, addresses remapped).
namespace n_82541A28 = pgr4_sdk_audio_g3::n_82541A28;
// Ported by tools/port_natives.py from PGR4 native 82930CA0 (same instructions, addresses remapped).
namespace n_825336A8 = pgr4_sdk_audio_g3::n_825336A8;
// Ported by tools/port_natives.py from PGR4 native 82930E18 (same instructions, addresses remapped).
namespace n_82533820 = pgr4_sdk_audio_g3::n_82533820;
// Ported by tools/port_natives.py from PGR4 native 82931BD0 (same instructions, addresses remapped).
namespace n_825345D8 = pgr4_sdk_audio_g3::n_825345D8;
// Ported by tools/port_natives.py from PGR4 native 82931EC0 (same instructions, addresses remapped).
namespace n_825348C8 = pgr4_sdk_audio_g3::n_825348C8;
// Ported by tools/port_natives.py from PGR4 native 82931EF8 (same instructions, addresses remapped).
namespace n_82534900 = pgr4_sdk_audio_g3::n_82534900;
// Ported by tools/port_natives.py from PGR4 native 82931E30 (same instructions, addresses remapped).
namespace n_82534838 = pgr4_sdk_audio_g3::n_82534838;
// Ported by tools/port_natives.py from PGR4 native 82931E78 (same instructions, addresses remapped).
namespace n_82534880 = pgr4_sdk_audio_g3::n_82534880;
// Ported by tools/port_natives.py from PGR4 native 8291E840 (same instructions, addresses remapped).
namespace n_825312D0 = pgr4_sdk_audio_g3::n_825312D0;
// Ported by tools/port_natives.py from PGR4 native 82920098 (same instructions, addresses remapped).
namespace n_82541968 = pgr4_sdk_audio_g3::n_82541968;
}  // namespace banjo::hand
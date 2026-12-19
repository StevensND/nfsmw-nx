// Beautiful Katamari: SDK library natives ported from Project Gotham Racing 4 (pgr4_sdk_crt_natives.h) by tools/port_natives.py.
// Written by that tool: do not edit. Only the natives whose function is the same instruction sequence in both
// games are here, with every guest address replaced by Katamari's; helpers come along when all their addresses map.
#pragma once

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>

#include <rex/ppc/context.h>
#include <rex/ppc/diet_ops.h>

#include "cpu/banjo_hot_common.h"

#ifndef PGR4_CRT_ON
#define PGR4_CRT_ON(k) true
#endif

namespace banjo::hand {
namespace pgr4crt {

enum CrtKey : uint32_t {
  kStrchr, kStrrchr, kStrncmp, kStrncpy, kWcsncpy, kStrncat, kWcslen, kStrnicmp, kStricmp, kCaseMap,
  kMemchr, kWcscmp, kWcsstr, kStrspn, kStrcspn, kWcscpy, kStrlen, kMbtowc, kStrstr, kStrnlen, kStrpbrk, kStrcmp, kMemcmp,
  kWcschr, kWcscspn, kWcsnlen, kFloorCeil, kCtlMap, kWctype, kWcaseMap, kLwr, kWdigit,
  kCtype, kFloatBits, kU64ToDouble, kRint, kFrexpLdexp, kStatus, kFrexp, kFpClass, kXtoa, kFpCtl, kMisc, kSecure
};

[[gnu::always_inline]] inline uint32_t R8(uint8_t* base, uint32_t a) { return *::banjo::hot::Raw(base, a); }
[[gnu::always_inline]] inline uint32_t R16(uint8_t* base, uint32_t a) {
  uint16_t v;
  std::memcpy(&v, ::banjo::hot::Raw(base, a), 2);
  return __builtin_bswap16(v);
}
[[gnu::always_inline]] inline void W64(uint8_t* base, uint32_t a, uint64_t v) {
  v = __builtin_bswap64(v);
  std::memcpy(::banjo::hot::Raw(base, a), &v, 8);
}
// n >= 1 bytes from a on one side of the physical-address split of the PC build (and no wrap round 4 GB).
[[gnu::always_inline]] inline bool Straight(uint32_t a, uint32_t n) {
  if (uint64_t(a) + n > 0x100000000ull) return false;
  return ::banjo::hot::PhysOff(a) == ::banjo::hot::PhysOff(a + n - 1u);
}
// Do [a, a + an) and [b, b + bn) share a byte? (64-bit, no wrap; an, bn >= 1)
[[gnu::always_inline]] inline bool Overlap(uint32_t a, uint64_t an, uint32_t b, uint64_t bn) {
  return uint64_t(a) < uint64_t(b) + bn && uint64_t(b) < uint64_t(a) + an;
}
[[gnu::always_inline]] inline double D(uint64_t bits) { return std::bit_cast<double>(bits); }
[[gnu::always_inline]] inline uint64_t B(double d) { return std::bit_cast<uint64_t>(d); }
}  // namespace pgr4crt

// ---------------------------------------------------------------------------------------------------------------------
// Strings (byte).

// sub_827E7C40 - strchr: r3 = string, r4 = character (compared as a 32-bit int with the zero-extended byte).
// r4 == 0 gives the terminator's address; a byte equal to r4 returns its address; the terminator (r4 != 0) returns 0.
// r3 = the address in its low half (the original's lbz-update writes the u32 only: the upper half stays), or 0 (li).
// r6 = the last byte loaded. Reads only.
// Ported by tools/port_natives.py from PGR4 native 828DAF50 (same instructions, addresses remapped).
namespace n_827E7C40 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kStrchr)) [[unlikely]] return false;
  uint32_t p = ctx.r3.u32;
  const int32_t c = ctx.r4.s32;
  if (c == 0) {
    uint32_t b;
    while ((b = pgr4crt::R8(base, p)) != 0) ++p;
    ctx.r3.u32 = p;
    ctx.r6.u64 = 0;
    return true;
  }
  for (;;) {
    const uint32_t b = pgr4crt::R8(base, p);
    if (b == 0) {
      ctx.r3.s64 = 0;
      ctx.r6.u64 = 0;
      return true;
    }
    if (int32_t(b) == c) {
      ctx.r3.u32 = p;
      ctx.r6.u64 = b;
      return true;
    }
    ++p;
  }
}
}  // namespace n_827E7C40

// sub_827ECB40 - strrchr: the LAST occurrence (the original keeps overwriting r3 while the byte matches and goes on to
// the terminator). r4 == 0: the terminator's address. Not found: r3 = 0. Reads only.
// Ported by tools/port_natives.py from PGR4 native 828DB010 (same instructions, addresses remapped).
namespace n_827ECB40 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kStrrchr)) [[unlikely]] return false;
  uint32_t p = ctx.r3.u32;
  const int32_t c = ctx.r4.s32;
  if (c == 0) {
    while (pgr4crt::R8(base, p) != 0) ++p;
    ctx.r3.u32 = p;
    return true;
  }
  bool found = false;
  uint32_t last = 0;
  for (;; ++p) {
    const uint32_t b = pgr4crt::R8(base, p);
    if (int32_t(b) == c) {
      found = true;
      last = p;
    } else if (b == 0) {
      break;
    }
  }
  if (found)
    ctx.r3.u32 = last;  // mr r3,r9 copies the whole register; r9's upper half is r3's own
  else
    ctx.r3.s64 = 0;
  return true;
}
}  // namespace n_827ECB40

// sub_827E7C80 - strncmp: r3, r4 = strings, r5 = n (as a signed 32-bit int: n <= 0 gives 0). r3 = a[i] - b[i]
// (zero-extended bytes, 64-bit difference) of the last pair looked at: the first with a difference, a[i] == 0, or the
// n-th. Reads only.
// Ported by tools/port_natives.py from PGR4 native 828DAF00 (same instructions, addresses remapped).
namespace n_827E7C80 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kStrncmp)) [[unlikely]] return false;
  if (ctx.r5.s32 <= 0) {
    ctx.r3.s64 = 0;
    return true;
  }
  const uint32_t n = ctx.r5.u32, a = ctx.r3.u32, b = ctx.r4.u32;
  for (uint32_t i = 0;; ++i) {
    const int64_t ca = pgr4crt::R8(base, a + i), cb = pgr4crt::R8(base, b + i), d = ca - cb;
    if (i + 1u == n || ca == 0 || d != 0) {
      ctx.r3.s64 = d;
      return true;
    }
  }
}
}  // namespace n_827E7C80

// sub_827E81A0 - strncpy: r3 = dst, r4 = src, r5 = n. n bytes at dst: the source up to and including its terminator (at
// most n), then zero padding. r3 is not written (the original keeps it). Declined: anything in r5's upper half, source
// bytes that overlap the destination (the original reads while it writes) unless dst == src, ranges that wrap 4 GB or
// straddle the PC's physical split.
// Ported by tools/port_natives.py from PGR4 native 828D8D40 (same instructions, addresses remapped).
namespace n_827E81A0 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kStrncpy)) [[unlikely]] return false;
  if (ctx.r5.u64 >> 32) [[unlikely]] return false;
  const uint32_t n = ctx.r5.u32, dst = ctx.r3.u32, src = ctx.r4.u32;
  if (n == 0) return true;
  uint32_t k = 0;  // source bytes read (the terminator included)
  while (k < n) {
    const uint32_t c = pgr4crt::R8(base, src + k);
    ++k;
    if (c == 0) break;
  }
  if (!pgr4crt::Straight(dst, n) || !pgr4crt::Straight(src, k)) [[unlikely]] return false;
  if (dst != src && pgr4crt::Overlap(src, k, dst, n)) [[unlikely]] return false;
  if (!s.Note(dst, n)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, n);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  if (dst != src) std::memcpy(d, ::banjo::hot::Raw(base, src), k);
  if (k < n) std::memset(d + k, 0, n - k);
  return true;
}
}  // namespace n_827E81A0

// sub_827E8200 - wcsncpy: the same with 16-bit characters (n characters = 2 n bytes, copied as they lie).
// Ported by tools/port_natives.py from PGR4 native 828E47F0 (same instructions, addresses remapped).
namespace n_827E8200 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kWcsncpy)) [[unlikely]] return false;
  if (ctx.r5.u64 >> 32) [[unlikely]] return false;
  const uint32_t n = ctx.r5.u32, dst = ctx.r3.u32, src = ctx.r4.u32;
  if (n == 0) return true;
  if (n > 0x7FFFFFFFu) [[unlikely]] return false;
  uint32_t k = 0;  // characters read (the terminator included)
  while (k < n) {
    const uint32_t c = pgr4crt::R16(base, src + 2u * k);
    ++k;
    if (c == 0) break;
  }
  const uint32_t nb = n * 2u, kb = k * 2u;
  if (!pgr4crt::Straight(dst, nb) || !pgr4crt::Straight(src, kb)) [[unlikely]] return false;
  if (dst != src && pgr4crt::Overlap(src, kb, dst, nb)) [[unlikely]] return false;
  if (!s.Note(dst, nb)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, nb);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  if (dst != src) std::memcpy(d, ::banjo::hot::Raw(base, src), kb);
  if (k < n) std::memset(d + kb, 0, nb - kb);
  return true;
}
}  // namespace n_827E8200

// sub_827E8568 - strncat: r3 = dst string, r4 = src, r5 = n. Appends t = min(n, strlen(src)) bytes at the destination's
// terminator and then a terminator (t + 1 bytes written in all). r3 is not written. Declined: the bytes written
// overlapping the bytes read from the source, ranges that wrap 4 GB or straddle the PC's physical split.
// Ported by tools/port_natives.py from PGR4 native 828E0C88 (same instructions, addresses remapped).
namespace n_827E8568 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kStrncat)) [[unlikely]] return false;
  const uint32_t n = ctx.r5.u32, dst = ctx.r3.u32, src = ctx.r4.u32;
  uint32_t e = dst;
  while (pgr4crt::R8(base, e) != 0) ++e;
  uint32_t t = 0;
  while (t < n && pgr4crt::R8(base, src + t) != 0) ++t;
  const uint32_t w = t + 1u;  // bytes written; also an upper bound of the bytes read from the source (t + 1)
  if (t == 0xFFFFFFFFu) [[unlikely]] return false;
  if (!pgr4crt::Straight(e, w) || !pgr4crt::Straight(src, w)) [[unlikely]] return false;
  if (pgr4crt::Overlap(src, w, e, w)) [[unlikely]] return false;
  if (!s.Note(e, w)) [[unlikely]] return true;
  ::banjo::hot::Card(base, e, w);
  uint8_t* d = ::banjo::hot::Raw(base, e);
  if (t) std::memcpy(d, ::banjo::hot::Raw(base, src), t);
  d[t] = 0;
  return true;
}
}  // namespace n_827E8568

// sub_827EA7A8 - _strnicmp: r3, r4 = strings, r5 = n (its 32-bit part; 0 gives 0). Both bytes are lower-cased
// ('A'..'Z' + 32), n counts down; the loop ends at n == 0, a[i] == 0 (after lowering) or a difference; r3 = the lowered
// a - the lowered b as the 64-bit difference.
// Ported by tools/port_natives.py from PGR4 native 828E17E8 (same instructions, addresses remapped).
namespace n_827EA7A8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kStrnicmp)) [[unlikely]] return false;
  uint32_t n = ctx.r5.u32, a = ctx.r3.u32, b = ctx.r4.u32;
  if (n == 0) {
    ctx.r3.s64 = 0;
    return true;
  }
  for (;;) {
    uint64_t c1 = pgr4crt::R8(base, a++), c2 = pgr4crt::R8(base, b++);
    if (uint32_t(c1 - 65u) <= 25u) c1 += 32;
    if (uint32_t(c2 - 65u) <= 25u) c2 += 32;
    if (--n == 0 || c1 == 0 || c1 != c2) {
      ctx.r3.u64 = c1 - c2;
      return true;
    }
  }
}
}  // namespace n_827EA7A8

// sub_827ED660 - _stricmp: r3 = a - b of the zero-extended bytes at the first position; b == 0 returns that (NOT
// lower-cased); equal bytes go on; otherwise both are lowered ('A'..'Z' | 32) and their difference returned when it is
// not 0.
// Ported by tools/port_natives.py from PGR4 native 828DB550 (same instructions, addresses remapped).
namespace n_827ED660 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kStricmp)) [[unlikely]] return false;
  const uint32_t a = ctx.r3.u32, b = ctx.r4.u32;
  for (uint32_t i = 0;; ++i) {
    uint64_t cb = pgr4crt::R8(base, b + i), ca = pgr4crt::R8(base, a + i);
    uint64_t d = ca - cb;
    if (cb == 0) {
      ctx.r3.u64 = d;
      return true;
    }
    if (d == 0) continue;
    if (cb >= 65 && cb <= 90) cb |= 32;
    if (ca >= 65 && ca <= 90) ca |= 32;
    d = ca - cb;
    if (d != 0) {
      ctx.r3.u64 = d;
      return true;
    }
  }
}
}  // namespace n_827ED660

// sub_827EA348 - tolower: 'A'..'Z' (the unsigned 32-bit test of r3 - 65) gets r3 + 32 (64-bit addi); anything else
// returns r3 as it came. sub_827EC2E8 - toupper: 'a'..'z' gets r3 - 32.
// Ported by tools/port_natives.py from PGR4 native 828DCCC8 (same instructions, addresses remapped).
namespace n_827EA348 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, [[maybe_unused]] uint8_t* base, [[maybe_unused]] S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kCaseMap)) [[unlikely]] return false;
  if (uint32_t(ctx.r3.u64 - 65u) <= 25u) ctx.r3.s64 = ctx.r3.s64 + 32;
  return true;
}
}  // namespace n_827EA348
// Ported by tools/port_natives.py from PGR4 native 828E0CD8 (same instructions, addresses remapped).
namespace n_827EC2E8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, [[maybe_unused]] uint8_t* base, [[maybe_unused]] S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kCaseMap)) [[unlikely]] return false;
  if (uint32_t(ctx.r3.u64 - 97u) <= 25u) ctx.r3.s64 = ctx.r3.s64 - 32;
  return true;
}
}  // namespace n_827EC2E8

// sub_827EEDA8 - strcspn(r3 = string, r4 = set) and sub_828E.... - strspn: the original builds a 256-bit set in the 32
// bytes below r1 (zeroed, then one bit per character of r4, the terminator's bit added in strcspn only) and walks r3;
// r3 = the index of the first character in the set (strcspn; the terminator is in the set) or not in it (strspn). The
// 32 guest bytes at r1 - 32 (the final set) are stored and noted. Declined: the set string or the walked string
// overlapping the stack bytes (the original reads while it writes them). r6-r10, r11 (scratch) are not reproduced.
namespace pgr4crt {
template <bool Cspn>
[[gnu::always_inline]] inline bool SpanSet(PPCContext& __restrict ctx, uint8_t* base, auto& s) {
  const uint32_t sp = ctx.r1.u32 - 32u, str = ctx.r3.u32, set = ctx.r4.u32;
  if (!Straight(sp, 32)) [[unlikely]] return false;
  uint8_t bits[32] = {};
  uint32_t nset = 0;
  for (;; ++nset) {
    const uint32_t c = R8(base, set + nset);
    if (c == 0) break;
    bits[c >> 3] |= uint8_t(1u << (c & 7));
  }
  if (Cspn) bits[0] |= 1;
  uint32_t i = 0;
  for (;; ++i) {
    const uint32_t c = R8(base, str + i);
    const bool in = (bits[c >> 3] & (1u << (c & 7))) != 0;
    if (Cspn ? in : !in) break;
  }
  // the walked bytes (i + 1) and the set string (nset + 1) must not be the stack words (the original reads them after
  // and while writing)
  if (Overlap(str, uint64_t(i) + 1u, sp, 32) || Overlap(set, uint64_t(nset) + 1u, sp, 32)) [[unlikely]] return false;
  if (!s.Note(sp, 32)) [[unlikely]] return true;
  if (nset != 0) ::banjo::hot::Card(base, sp, 32);  // the zero fill and the terminator bit are stack stores (no card); the set's characters' bit stores are carded
  std::memcpy(::banjo::hot::Raw(base, sp), bits, 32);
  ctx.r3.u64 = i;
  return true;
}
}  // namespace pgr4crt
// Ported by tools/port_natives.py from PGR4 native 828DBA58 (same instructions, addresses remapped).
namespace n_827EEDA8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kStrcspn)) [[unlikely]] return false;
  return pgr4crt::SpanSet<true>(ctx, base, s);
}
}  // namespace n_827EEDA8

// ---------------------------------------------------------------------------------------------------------------------
// Strings (wide) and the ctype table.

// sub_827E9C40 - wcslen: r3 = the number of 16-bit characters before the first 0 (the original's byte difference
// 2 (len + 1), shifted right by one as a signed 32-bit value, minus 1). r10 = the last character read (0).
// Ported by tools/port_natives.py from PGR4 native 828DBF18 (same instructions, addresses remapped).
namespace n_827E9C40 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kWcslen)) [[unlikely]] return false;
  const uint32_t a = ctx.r3.u32;
  uint32_t len = 0;
  while (pgr4crt::R16(base, a + 2u * len) != 0) {
    ++len;
    if (len > 0x3FFFFFF0u) [[unlikely]] return false;
  }
  const uint64_t diff = 2ull * (uint64_t(len) + 1u);
  ctx.r3.s64 = int64_t(int32_t(uint32_t(diff)) >> 1) - 1;
  ctx.r10.u64 = 0;
  return true;
}
}  // namespace n_827E9C40

// sub_827FA7A0 - the "C" locale's mbtowc(r3 = wchar_t* out (may be 0), r4 = char* (0 gives 0), r5 = byte count (0 gives
// 0)): a 0 byte stores a 0 character (if r3 != 0) and returns 0; any other byte stores it zero-extended as a 16-bit
// character (if r3 != 0) and returns 1. One halfword stored, noted and carded.
// Ported by tools/port_natives.py from PGR4 native 828F4E30 (same instructions, addresses remapped).
namespace n_827FA7A0 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kMbtowc)) [[unlikely]] return false;
  if (ctx.r4.u32 == 0 || ctx.r5.u32 == 0) {
    ctx.r3.s64 = 0;
    return true;
  }
  const uint32_t b = pgr4crt::R8(base, ctx.r4.u32);
  const uint32_t dst = ctx.r3.u32;
  if (dst != 0) {
    if (!pgr4crt::Straight(dst, 2)) [[unlikely]] return false;
    if (!s.Note(dst, 2)) [[unlikely]] return true;
    ::banjo::hot::Card(base, dst, 2);
    uint8_t* d = ::banjo::hot::Raw(base, dst);
    d[0] = 0;
    d[1] = uint8_t(b);
  }
  ctx.r3.s64 = b != 0 ? 1 : 0;
  return true;
}
}  // namespace n_827FA7A0
// Ported by tools/port_natives.py from PGR4 native 828E59B0 (same instructions, addresses remapped).
namespace n_827F4698 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kFrexpLdexp)) [[unlikely]] return false;
  const uint32_t a = ctx.r1.u32 + 16u;
  if (!pgr4crt::Straight(a, 8)) [[unlikely]] return false;
  const uint64_t x = pgr4crt::B(ctx.f1.f64);
  if (!s.Note(a, 8)) [[unlikely]] return true;
  pgr4crt::W64(base, a, x);
  ctx.r3.s64 = int16_t(int64_t((x >> 52) & 0x7FFu) - 1022);
  return true;
}
}  // namespace n_827F4698
// Ported by tools/port_natives.py from PGR4 native 828E5A00 (same instructions, addresses remapped).
namespace n_827F46E8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kFpClass)) [[unlikely]] return false;
  const uint32_t a = ctx.r1.u32 + 16u;
  if (!pgr4crt::Straight(a, 8)) [[unlikely]] return false;
  const uint64_t x = pgr4crt::B(ctx.f1.f64);
  const uint32_t hi = uint32_t(x >> 32), lo = uint32_t(x);
  int64_t r;
  if (hi == 0x7FF00000u && lo == 0)
    r = 1;
  else if (hi == 0xFFF00000u && lo == 0)
    r = 2;
  else {
    const uint32_t k = (hi >> 16) & 0x7FF8u;
    if (k == 0x7FF8u)
      r = 3;
    else if (k == 0x7FF0u)
      r = ((hi & 0x7FFFFu) != 0 || lo != 0) ? 4 : 0;
    else
      r = 0;
  }
  if (!s.Note(a, 8)) [[unlikely]] return true;
  pgr4crt::W64(base, a, x);
  ctx.r9.u64 = lo;
  ctx.r10.u64 = hi;
  ctx.r3.s64 = r;
  return true;
}
}  // namespace n_827F46E8

// sub_827F4F00 - an exception-flag word to a status code: bit 0x20 -> 5, else 0x08 -> 1, else 0x04 -> 2, else 0x01 -> 3,
// else (r3 << 1) & 4 (that is: bit 0x02 -> 4, else 0).
// Ported by tools/port_natives.py from PGR4 native 828E6218 (same instructions, addresses remapped).
namespace n_827F4F00 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, [[maybe_unused]] uint8_t* base, [[maybe_unused]] S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kStatus)) [[unlikely]] return false;
  const uint32_t v = ctx.r3.u32;
  uint64_t r;
  if (v & 0x20u)
    r = 5;
  else if (v & 0x08u)
    r = 1;
  else if (v & 0x04u)
    r = 2;
  else if (v & 0x01u)
    r = 3;
  else
    r = (v << 1) & 4u;
  ctx.r3.u64 = r;
  return true;
}
}  // namespace n_827F4F00

// ---------------------------------------------------------------------------------------------------------------------
// Number routines.

// sub_827EF240 - the C runtime's integer-to-text core (_itoa / _ultoa): r3 = value (32-bit part), r4 = buffer, r5 = radix,
// r6 = negative flag (r6 as a signed 32-bit int != 0: '-' is stored first and the value negated). The digits (a
// remainder above 9 is 'a' + remainder - 10) are made least significant first, a terminator stored, then the digits
// reversed in place. Final bytes: ['-'] digits(most significant first) 0. Result r3 = 0 (the last quotient). Declined:
// radix below 2 (radix 0 traps, 1 never ends), ranges that wrap or straddle the PC's physical split.
// Ported by tools/port_natives.py from PGR4 native 828E3BC8 (same instructions, addresses remapped).
namespace n_827EF240 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kXtoa)) [[unlikely]] return false;
  const uint32_t radix = ctx.r5.u32;
  if (radix < 2u) [[unlikely]] return false;
  const bool neg = ctx.r6.s32 != 0;
  uint32_t v = neg ? uint32_t(0u - ctx.r3.u64) : ctx.r3.u32;
  uint8_t digits[40];
  uint32_t nd = 0;
  do {
    const uint32_t d = v % radix;
    v /= radix;
    digits[nd++] = uint8_t(d > 9u ? d + 87u : d + 48u);
  } while (v != 0);
  const uint32_t dst = ctx.r4.u32, total = (neg ? 1u : 0u) + nd + 1u;
  if (!pgr4crt::Straight(dst, total)) [[unlikely]] return false;
  if (!s.Note(dst, total)) [[unlikely]] return true;
  ::banjo::hot::Card(base, dst, total);
  uint8_t* d = ::banjo::hot::Raw(base, dst);
  if (neg) *d++ = '-';
  for (uint32_t i = 0; i < nd; ++i) d[i] = digits[nd - 1u - i];
  d[nd] = 0;
  ctx.r3.u64 = 0;
  return true;
}
}  // namespace n_827EF240


// ---------------------------------------------------------------------------------------------------------------------
// Routines this game's compile has as separate functions that the PGR3 / Katamari work did not cover: strstr, strnlen, strcmp, memcmp,
// strpbrk, wcschr, wcscspn, wcsnlen, floor and ceil, and a few table readers.

// sub_827ECAB8 - strstr: r3 = haystack, r4 = needle. Empty needle: r3 returned as it came; an empty haystack 0; otherwise
// the first position where the whole needle matches (bytes compared as sign-extended bytes: equality is byte equality),
// else 0. A match is r3 + offset in 64 bits (the original steps r3 with addi). Reads only; r8-r11 (scratch) not reproduced.
// Ported by tools/port_natives.py from PGR4 native 828DAF90 (same instructions, addresses remapped).
namespace n_827ECAB8 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, uint8_t* base, [[maybe_unused]] S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kStrstr)) [[unlikely]] return false;
  const uint32_t nd = ctx.r4.u32, hs = ctx.r3.u32;
  if (pgr4crt::R8(base, nd) == 0) return true;
  for (uint32_t off = 0;; ++off) {
    if (pgr4crt::R8(base, hs + off) == 0) {
      ctx.r3.s64 = 0;
      return true;
    }
    for (uint32_t i = 0;; ++i) {
      const uint32_t n = pgr4crt::R8(base, nd + i);
      if (n == 0) {
        ctx.r3.u64 += off;
        return true;
      }
      if (pgr4crt::R8(base, hs + off + i) != n) break;
    }
  }
}
}  // namespace n_827ECAB8

// sub_827EB198 - a flag word to a control word (a pure function of r3): the low two bits give 0 / 0x300 / 0x200 / 0x100 for
// 0 / 1 / 2 / 3; bit 0x08 adds 1, 0x20 adds 2, 0x40 adds 4, 0x10 adds 8, 0x80 adds 16; the result has 0x80000 or'ed in
// (r3 is the 64-bit or). r10, r11 (scratch) are not reproduced.
// Ported by tools/port_natives.py from PGR4 native 828E1A00 (same instructions, addresses remapped).
namespace n_827EB198 {
template <class S>
[[gnu::always_inline]] inline bool Native(PPCContext& __restrict ctx, [[maybe_unused]] uint8_t* base, [[maybe_unused]] S& s) {
  if (!PGR4_CRT_ON(pgr4crt::kCtlMap)) [[unlikely]] return false;
  const uint32_t v = ctx.r3.u32;
  uint32_t r = 0;
  switch (v & 3u) {
    case 1: r = 768; break;
    case 2: r = 512; break;
    case 3: r = 256; break;
    default: break;
  }
  if (v & 0x08u) r |= 1;
  if (v & 0x20u) r |= 2;
  if (v & 0x40u) r |= 4;
  if (v & 0x10u) r |= 8;
  if (v & 0x80u) r |= 16;
  ctx.r3.u64 = r | 0x80000u;
  return true;
}
}  // namespace n_827EB198
}  // namespace banjo::hand
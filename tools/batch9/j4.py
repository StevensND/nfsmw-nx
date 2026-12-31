"""Port 1291 (tools/codegen_batch9.py): i2913."""
import re, os, glob
PCH = '/app/generated/renut_pch.h'
def rd(p):
    with open(p, encoding='utf-8', newline='') as f: return f.read()
def wr(p, s):
    with open(p, 'w', encoding='utf-8', newline='') as f: f.write(s)
def hot(root): return sorted(glob.glob(root + '/app/generated/hot/*.h'))
def pch_add(root, text, mark):
    p = root + PCH; s = rd(p)
    if mark in s: return
    if '\r\n' in s: text = text.replace('\n', '\r\n')
    wr(p, s + ('' if s.endswith('\n') else '\n') + text)
def i2913_partial_store_by_two_overlapping(root):
    """NOT IN THE ORDER: idea 1750 stores out of the register and replaces both macros, so this text would be dead. (Its first form made a pointer in front of b, and GCC dropped the store into b; the form below keeps it.)
    stvlx stores the vector's first 16 - o guest bytes (o = ea & 15) at ea, stvrx its last o bytes in front of ea. The helper stored them as pieces of 8, 4, 2 and 1, one test for each bit of the
    length and one for a whole vector. Now as the usual short copy: with 8 bytes or more the first eight and the last eight, which overlap; else four and four; else one byte and (from two on) the last two.
    Three tests (four for stvrx, which may store nothing) for five (six). The far end needs no arithmetic: a stvlx always ends at its block's end (k + 8, + 12, + 14), a stvrx always starts at its block's
    start. Exact: each byte of the same range gets the same value, a byte stored twice gets it twice; no byte outside is touched; same 16-byte block, so the same page, card and watch. All 32 cases checked."""
    n = 0
    for p in hot(root): n += len(re.findall(r'\bREX_STV[LR]X_C\(', rd(p)))
    pch_add(root, """// batch 9 idea 2913: stvlx / stvrx as two overlapping stores
#if defined(REX_VMX_HELPERS_NEON) && defined(REX_STVLX) && !defined(REX_VEC_UNALIGNED_LOOPS)
template <class T> [[gnu::always_inline]] static inline T RexPieceLoad(const uint8_t* p) noexcept { T t; __builtin_memcpy(&t, p, sizeof t); return t; }
template <class T> [[gnu::always_inline]] static inline void RexPieceStore(uint8_t* p, T t) noexcept { __builtin_memcpy(p, &t, sizeof t); }
[[gnu::always_inline]] static inline void RexStvlxTwo(uint8_t* p, uint32_t ea, const uint8_t* u8) noexcept {
  const uint32_t o = ea & 15u; const uint8x16_t r = vrev64q_u8(vld1q_u8(u8)), q = vextq_u8(r, r, 8); uint8_t b[16]; vst1q_u8(b, q);
  uint8_t* const k = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(p) & ~uintptr_t(15));
  if (o <= 8) { vst1_u8(p, vget_low_u8(q)); RexPieceStore(k + 8, RexPieceLoad<uint64_t>(b + (8 - o))); }
  else if (o <= 12) { RexPieceStore(p, vgetq_lane_u32(vreinterpretq_u32_u8(q), 0)); RexPieceStore(k + 12, RexPieceLoad<uint32_t>(b + (12 - o))); }
  else { vst1q_lane_u8(p, q, 0); if (o != 15) RexPieceStore(k + 14, RexPieceLoad<uint16_t>(b + (14 - o))); }
}
[[gnu::always_inline]] static inline void RexStvrxTwo(uint8_t* p, uint32_t ea, const uint8_t* u8) noexcept {
  const uint32_t o = ea & 15u; const uint8x16_t r = vrev64q_u8(vld1q_u8(u8)), q = vextq_u8(r, r, 8); uint8_t b[16]; vst1q_u8(b, q);
  uint8_t* const k = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(p) & ~uintptr_t(15));
  if (o >= 8) { RexPieceStore(k, RexPieceLoad<uint64_t>(b + (16 - o))); RexPieceStore(p - 8, RexPieceLoad<uint64_t>(b + 8)); }
  else if (o >= 4) { RexPieceStore(k, RexPieceLoad<uint32_t>(b + (16 - o))); RexPieceStore(p - 4, RexPieceLoad<uint32_t>(b + 12)); }
  else if (o) { p[-1] = b[15]; if (o > 1) RexPieceStore(k, RexPieceLoad<uint16_t>(b + (16 - o))); }
}
#undef REX_STVLX
#undef REX_STVRX
// (b + (16 - o), never a pointer in front of b: GCC takes that for one past the array and drops the store into it)
#define REX_STVLX(ea, v) RexStvlxTwo(REX_RAW_ADDR(ea), (ea), (v).u8)
#define REX_STVRX(ea, v) RexStvrxTwo(REX_RAW_ADDR(ea), (ea), (v).u8)
#endif
// end of batch 9 idea 2913
""", 'batch 9 idea 2913')
    print('i2913_partial_store_by_two_overlapping: %d places' % n)

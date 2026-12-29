// Port 1428 (host code round, 2026-12-27): the fetch constants' part of a pipeline's spec words (SasrtSpecWords [12]-[33]:
// the conversions, the exponents and the scale codes of fetch constants 0-15; render/draw.cpp SasrtSpecWordsOf has what each
// means), made four fetch constants at a time. It was five loops over the shader's textures, a bit and a word at a time.
// GCC's and Clang's vector types, so the test runs the renderer's own code on the PC (tools/tests/spec_fetch_words_test.cpp
// has the loops this replaces and compares every word).
#pragma once
#include <cstdint>
#include <cstring>

namespace renut::gpu::spec_fetch {

typedef uint32_t V4u32 __attribute__((vector_size(16)));
typedef uint16_t V8u16 __attribute__((vector_size(16)));
typedef uint8_t V16u8 __attribute__((vector_size(16)));

[[gnu::always_inline]] inline V4u32 Load(const uint32_t *p) {
  V4u32 v;
  std::memcpy(&v, p, 16);
  return v;
}
[[gnu::always_inline]] inline V4u32 Splat(uint32_t x) { return V4u32{x, x, x, x}; }
// The low halves of eight words, then the low bytes of eight halves (the second eight bytes: the same again).
[[gnu::always_inline]] inline V8u16 Halves(V4u32 a, V4u32 b) {
  return __builtin_shufflevector(V8u16(a), V8u16(b), 0, 2, 4, 6, 8, 10, 12, 14);
}
[[gnu::always_inline]] inline V16u8 Bytes(V8u16 a, V8u16 b) {
  return __builtin_shufflevector(V16u8(a), V16u8(b), 0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30);
}

// Port 1930 (mf2_nx, MasaGratoR, 2026-12-28): whether a user clip plane is set, which is all that the spec answers read of it (the vertex
// shader's clip distance is written or left out). By the bits: a tiny number stays one, whatever the thread's rounding mode makes of it.
[[gnu::always_inline]] inline uint32_t PlaneSet(const float plane[4]) {
  uint32_t w[4];
  std::memcpy(w, plane, sizeof(w));
  return ((w[0] | w[1] | w[2] | w[3]) & 0x7FFFFFFFu) != 0;
}

struct Inputs {
  const uint32_t *tex2d, *tex3d, *cube;  // SharedConstants::texture_indices[0..2]
  const uint32_t *samplers;              // SharedConstants::sampler_indices
  uint32_t mask;                         // the pixel shader's texture fetch mask
  uint32_t footprint;                    // port 1173: kPointFootprintBit, or 0 in its A/B's off half
  bool conversion, exponent;             // sasrt_gpu_fetch_conversion_spec, sasrt_gpu_fetch_exp_3d_spec
  bool high;                             // ssasr_gpu_fetch_conversion_hi: those two for fetch constants 8-15
  bool scale;                            // ssasr_gpu_fetch_scale_spec
};

struct Rows {
  const uint32_t *tex2d, *tex3d, *cube, *samplers;
};
// Port 1609 (host code speed round, 2026-12-27): the kept words of four fetch constants, on one line. They were four rows of 32: a shader
// with one texture read four lines of them, each a miss.
struct alignas(64) KeptQuad {
  uint32_t tex2d[4] = {}, tex3d[4] = {}, cube[4] = {}, samplers[4] = {};
};
[[gnu::always_inline]] inline uint32_t AnyBit(V4u32 v) {
  uint64_t half[2];
  std::memcpy(half, &v, 16);
  half[0] |= half[1];
  return uint32_t(half[0]) | uint32_t(half[0] >> 32);
}
// Port 1420: not 0 when a word the spec answers read differs from the kept one, for the fetch constants of 'mask' (all 32): a
// 3D word in any bit, a 2D or cube word in 'texture_bits', a sampler word in 'sampler_bits'.
// 'moved' (port 1609): not 0 when a 2D word of 'whole' (fetch constants of 'mask') differs in any bit at all.
[[gnu::always_inline]] inline uint32_t Differ(const Rows &now, const KeptQuad *kept, uint32_t mask, uint32_t texture_bits,
                                              uint32_t sampler_bits, uint32_t whole, uint32_t &moved) {
  V4u32 d{}, m{};
  for (uint32_t r = 0; mask; r += 4, ++kept, mask >>= 4, whole >>= 4) {
    if (!(mask & 15u))
      continue;
    const V4u32 used = V4u32((Splat(mask) & V4u32{1, 2, 4, 8}) != 0), all = V4u32((Splat(whole) & V4u32{1, 2, 4, 8}) != 0);
    const V4u32 t2 = Load(now.tex2d + r) ^ Load(kept->tex2d), t3 = Load(now.tex3d + r) ^ Load(kept->tex3d),
                tc = Load(now.cube + r) ^ Load(kept->cube), s = Load(now.samplers + r) ^ Load(kept->samplers);
    d |= (((t2 | tc) & texture_bits) | t3 | (s & sampler_bits)) & used;
    m |= t2 & all;
  }
  moved = AnyBit(m);
  return AnyBit(d);
}

// ORs the words' bits into 'w' (SasrtSpecWords::w; [12]-[33] zero before).
[[gnu::always_inline]] inline void Words(uint32_t *w, const Inputs &in) {
  for (uint32_t quad = 0, left = in.mask & 0xFFFFu; left; ++quad, left >>= 4) {
    if (!(left & 15u))
      continue;
    const uint32_t r = 4 * quad, hi = quad >> 1;
    const V4u32 used = V4u32((Splat(left) & V4u32{1, 2, 4, 8}) != 0);
    const V4u32 t2 = Load(in.tex2d + r), t3 = Load(in.tex3d + r), tc = Load(in.cube + r);
    if (!hi || in.high) {
      if (in.conversion) {  // [12]-[15] and [20]-[23]: sixteen bits a fetch constant
        const V4u32 s = Load(in.samplers + r);
        const V4u32 field = Splat(0x8000u) | ((s >> 16) & 15u) | ((s >> 9) & 0x70u) | ((t2 >> 13) & 0x1F80u) |
                            (V4u32((s & 0x1FE0u) != 0) & 0x2000u) | ((t2 & in.footprint) >> 15);
        const V8u16 packed = Halves(field & used, field & used);
        std::memcpy(w + 12 + 8 * hi + 2 * (quad & 1), &packed, 8);
      }
      if (in.exponent) {  // [16]-[19] and [24]-[27]: a byte each, the 3D words' and the cube words'
        const V8u16 e = Halves((((t3 >> 20) & 63u) | 0x80u) & used, (((tc >> 20) & 63u) | 0x80u) & used);
        const V4u32 packed = V4u32(Bytes(e, e));
        w[16 + 8 * hi + (quad & 1)] = packed[0];
        w[18 + 8 * hi + (quad & 1)] = packed[1];
      }
    }
    if (in.scale) {  // [28]-[33]: four bits each, 8 | the code for the codes 0 and 3-6, else 0
      const V8u16 a = Halves(t2 >> 26, t3 >> 26), b = Halves(tc >> 26, used);
      const V16u8 code = Bytes(a, b) & 7u;  // the 2D words', the 3D words', the cube words'; then 'used' (7 where used)
      const V16u8 on = __builtin_shufflevector(code, code, 12, 13, 14, 15, 12, 13, 14, 15, 12, 13, 14, 15, 12, 13, 14, 15) != 0;
      const V16u8 exact = V16u8(code == 0) | V16u8(V16u8(code - uint8_t(3)) <= uint8_t(3));
      const V16u8 nibble = (code | uint8_t(8)) & exact & on;
      const V8u16 pair = V8u16(nibble) | (V8u16(nibble) >> 4);
      const V4u32 packed = V4u32(Bytes(pair, pair));
      const uint32_t rows01 = packed[0], row2 = packed[1] & 0xFFFFu, shift = 16 * (quad & 1);
      w[28 + hi] |= (rows01 & 0xFFFFu) << shift;
      w[30 + hi] |= (rows01 >> 16) << shift;
      w[32 + hi] |= row2 << shift;
    }
  }
}

}  // namespace renut::gpu::spec_fetch

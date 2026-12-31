// Port 1538 (2026-12-27, renut_unseen_passes): which part of a picture a later draw never looks at. A depth of field mixes the sharp
// picture with a blurred one, out = sharp + (soft - sharp) * k(depth), and where k is 0 the blur was made for nothing: 3.4 to 4 ms of
// GPU a frame in Beautiful Katamari, whose two blurs take 16 texels a pixel over the whole 1280x720.
//
// Read from the shaders' microcode, for any game: PixelProgram, a pixel shader that is a straight line of the operations this file
// runs; UnseenDepths, the depths for which its colour is the same whatever one of its textures holds (an interval, proven: every value
// is an interval with its rounding, and marked when it depends on that texture; 0 times it does not); TapsOf, how far from its own
// texel a pass reads. Pure: tools/tests/unseen_rule_test.cpp.
#pragma once

#include <bit>

#include "draw_cover_rule.h"

namespace renut::gpu {

struct PixelProgram {
  std::vector<PositionProgram::Instruction> code;  // (usage: not used)
  std::vector<PositionProgram::Literal> literals;
  uint32_t coordinate = 0;  // the register TEXCOORD0 comes in
  uint32_t textures = 0;    // the fetch constants it samples
  // What it may be in a depth of field: a blur takes one texture many times, a mix each of two or more once. (Everything else about
  // it is asked when it draws.)
  enum class Kind : uint8_t { kNeither, kBlur, kMix } kind = Kind::kNeither;
  static constexpr size_t kMax = 96;
  static constexpr int kBlurFetches = 4;  // fewer cost little more than the mask
};

// The program of a pixel shader container, or null: control flow other than a straight line, a predicate, a kill, relative
// addressing, outputs other than colour 0, no TEXCOORD0, a texture fetch with anything but a plain 2D sample, or too long.
// (Operations not run make their result unknown when it is evaluated, not here.)
inline std::shared_ptr<const PixelProgram> ScanPixelProgram(const uint8_t *container) {
  using namespace cover;
  const int coordinate = InterpolatorRegister(container, 5, 0);
  if (coordinate < 0 || (Be32(container) & 1))
    return nullptr;
  const uint32_t virtual_size = Be32(container + 4), physical_size = Be32(container + 8), shader = Be32(container + 0x18);
  const uint32_t code_at = Be32(container + shader), code_size = Be32(container + shader + 4);
  if (Be32(container + shader + 28) != 1u || physical_size > 0x100000 || code_at > physical_size || code_size > physical_size - code_at)
    return nullptr;
  const uint8_t *const code = container + virtual_size + code_at;
  const uint32_t code_words = code_size / 4;
  auto out = std::make_shared<PixelProgram>();
  out->coordinate = uint32_t(coordinate);
  bool ended = false;
  uint32_t cf_end = code_words;
  for (uint32_t w = 0; w + 3 <= cf_end && !ended; w += 3) {
    const uint32_t d0 = Be32(code + 4 * w), d1 = Be32(code + 4 * (w + 1)), d2 = Be32(code + 4 * (w + 2));
    const uint32_t lo[2] = {d0, (d1 >> 16) | (d2 << 16)}, hi[2] = {d1 & 0xFFFF, d2 >> 16};
    for (int k = 0; k < 2 && !ended; ++k) {
      const uint32_t opcode = (hi[k] >> 12) & 15;
      if (opcode == 0 || opcode == 12)
        continue;
      if (opcode != 1 && opcode != 2)
        return nullptr;
      ended = opcode == 2;
      const uint32_t address = lo[k] & 0xFFF, count = (lo[k] >> 12) & 7;
      uint32_t sequence = (lo[k] >> 16) & 0xFFF;
      if (count && (address == 0 || uint64_t(address + count) * 3 > code_words))
        return nullptr;
      if (count)
        cf_end = std::min(cf_end, address * 3);
      for (uint32_t i = 0; i < count; ++i, sequence >>= 2) {
        PositionProgram::Instruction in{};
        for (int d = 0; d < 3; ++d)
          in.w[d] = Be32(code + 4 * ((address + i) * 3 + uint32_t(d)));
        if (sequence & 1) {
          // As ScanCopyShader: tfetch2D, normalised, no offset, gradient, level or bias, no predicate; any coordinate and destination.
          if ((in.w[0] & 31) != 1 || ((in.w[0] >> 11) & 1) || ((in.w[0] >> 18) & 1) || ((in.w[0] >> 25) & 1) ||
              (((in.w[1] >> 21) & 7) != 7u && ((in.w[1] >> 21) & 7) != 0u) || ((in.w[1] >> 29) & 1) || (in.w[1] >> 31) || (in.w[2] & 1) ||
              ((in.w[2] >> 2) & 0x7F) || ((in.w[2] >> 14) & 3) != 1u || ((in.w[2] >> 16) & 0x7FFF))
            return nullptr;
          in.fetch = true;
          out->textures |= 1u << ((in.w[0] >> 20) & 31);
        } else {
          const Alu alu(in.w);
          const uint32_t vop = alu.vector_op(), sop = alu.scalar_op();
          // The kills (kill_eq ... kill_ne, and the scalar ones), the predicate setters and the address register's.
          if (alu.predicated() || alu.relative() || (vop >= 20 && vop <= 27) || vop == 29 || (sop >= 27 && sop <= 41 && sop != 40) ||
              sop == 23 || sop == 24)
            return nullptr;
          if (!alu.exports() && ((alu.vector_dest_relative() && alu.vector_mask()) || (alu.scalar_dest_relative() && alu.scalar_mask())))
            return nullptr;
          if (alu.exports() && alu.vector_dest() != 0)
            return nullptr;
        }
        out->code.push_back(in);
        if (out->code.size() > PixelProgram::kMax)
          return nullptr;
      }
    }
  }
  if (!ended || out->code.empty())
    return nullptr;
  if (!ReadLiterals(container, 256, out->literals))
    return nullptr;
  int fetches = 0;
  for (const PositionProgram::Instruction &in : out->code)
    fetches += in.fetch;
  const int textures = std::popcount(out->textures);
  if (textures == 1 && fetches >= PixelProgram::kBlurFetches)
    out->kind = PixelProgram::Kind::kBlur;
  else if (textures >= 2 && fetches == textures)
    out->kind = PixelProgram::Kind::kMix;
  return out;
}

// What a shader's record keeps: null for one that is neither.
inline std::shared_ptr<const PixelProgram> ScanUnseenShader(const uint8_t *container) {
  std::shared_ptr<const PixelProgram> p = ScanPixelProgram(container);
  return p && p->kind != PixelProgram::Kind::kNeither ? p : nullptr;
}

// What is known of a value: it lies in [lo, hi], or that far from an input of the shader ('base': its register * 4 + component); 'soft'
// when it may depend on the texture asked about.
struct Part {
  float lo = -INFINITY, hi = INFINITY;
  bool soft = false;
  int16_t base = -1;
  bool zero() const { return lo == 0.0f && hi == 0.0f && base < 0; }
  bool finite() const { return std::isfinite(lo) && std::isfinite(hi) && base < 0; }
};

namespace unseen {

inline Part Nothing(bool soft) { return {-INFINITY, INFINITY, soft, -1}; }
inline Part Const(float v) { return std::isfinite(v) ? Part{v, v, false, -1} : Nothing(false); }
// The GPU rounds each operation once or fuses two; the shader's compiler may take a sum's terms in another order: 8 ulps of the largest
// value that went in, where one is enough for the operation alone.
inline Part Wide(float lo, float hi, float magnitude, bool soft) {
  if (!std::isfinite(lo) || !std::isfinite(hi) || !(lo <= hi))
    return Nothing(soft);
  const float e = 8.0f * cover::Ulp(std::max({std::fabs(lo), std::fabs(hi), magnitude}));
  return {lo - e, hi + e, soft, -1};
}
inline Part Add(const Part &a, const Part &b) {
  const bool soft = a.soft || b.soft;
  if (a.base >= 0 && b.base >= 0)
    return Nothing(soft);
  if (a.zero())
    return b;
  if (b.zero())
    return a;
  Part r = Wide(a.lo + b.lo, a.hi + b.hi, std::max({std::fabs(a.lo), std::fabs(a.hi), std::fabs(b.lo), std::fabs(b.hi)}), soft);
  r.base = std::isfinite(r.lo) ? std::max(a.base, b.base) : int16_t(-1);
  return r;
}
inline Part Minus(Part a) {
  if (a.base >= 0)
    return Nothing(a.soft);
  return {-a.hi, -a.lo, a.soft, -1};
}
inline Part Mul(const Part &a, const Part &b) {
  // 0 times what is finite is 0, whatever it is: here the texture stops mattering.
  if ((a.zero() && b.finite()) || (b.zero() && a.finite()))
    return {0.0f, 0.0f, false, -1};
  const bool soft = a.soft || b.soft;
  if (!a.finite() || !b.finite())
    return Nothing(soft);
  const float p[4] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
  return Wide(std::min({p[0], p[1], p[2], p[3]}), std::max({p[0], p[1], p[2], p[3]}), 0.0f, soft);
}
inline Part Pick(const Part &a, const Part &b, bool max) {
  const bool soft = a.soft || b.soft;
  if (a.base >= 0 && a.base == b.base && a.lo == b.lo && a.hi == b.hi && a.lo == a.hi)
    return a;  // max(r, r): the compiler's move
  if (a.base >= 0 || b.base >= 0)
    return Nothing(soft);
  return max ? Part{std::max(a.lo, b.lo), std::max(a.hi, b.hi), soft, -1} : Part{std::min(a.lo, b.lo), std::min(a.hi, b.hi), soft, -1};
}
inline Part Saturate(const Part &a) {
  if (a.base >= 0)
    return {0.0f, 1.0f, a.soft, -1};
  if (a.hi <= 0.0f)
    return {0.0f, 0.0f, false, -1};
  if (a.lo >= 1.0f)
    return {1.0f, 1.0f, false, -1};
  return {std::min(std::max(a.lo, 0.0f), 1.0f), std::max(std::min(a.hi, 1.0f), 0.0f), a.soft, -1};
}
inline Part Absolute(const Part &a) {
  if (a.base >= 0)
    return Nothing(a.soft);
  const float top = std::max(std::fabs(a.lo), std::fabs(a.hi));
  return {a.lo > 0.0f ? a.lo : a.hi < 0.0f ? -a.hi : 0.0f, top, a.soft, -1};
}

}  // namespace unseen

// Runs a straight line of instructions over the registers 'r'. 'constant(reg, float out[4])' as EvalPosition's; 'fetch(instruction)' does a
// fetch, false: refuse; 'exported(register)' where an export goes. 'bends', when given, gets the argument of every saturate and the
// difference of every maximum's and minimum's two, in the program's order. (Its own function since port 1547, whose programs are other ones.)
template <typename Constant, typename Fetch, typename Exported>
bool RunParts(const std::vector<PositionProgram::Instruction> &code, const std::vector<PositionProgram::Literal> &literals, Part (&r)[64][4],
              Constant &&constant, Fetch &&fetch, Exported &&exported, std::vector<Part> *bends = nullptr) {
  using namespace cover;
  Part ps;
  const auto read_constant = [&](uint32_t reg, Part v[4]) {
    float f[4];
    bool known = false;
    for (const PositionProgram::Literal &l : literals)
      if (l.reg == reg) {
        std::memcpy(f, l.value, sizeof(f));
        known = true;
      }
    if (!known)
      known = constant(reg, f);
    for (int i = 0; i < 4; ++i)
      v[i] = known ? unseen::Const(f[i]) : unseen::Nothing(false);
  };
  const auto saturate = [&](const Part &v) {
    if (bends)
      bends->push_back(v);
    return unseen::Saturate(v);
  };
  const auto pick = [&](const Part &a, const Part &b, bool max, bool used) {
    if (bends && used)
      bends->push_back(unseen::Add(a, unseen::Minus(b)));
    return unseen::Pick(a, b, max);
  };
  for (const PositionProgram::Instruction &in : code) {
    if (in.fetch) {
      if (!fetch(in))
        return false;
      continue;
    }
    const Alu alu(in.w);
    Part src[3][4];
    const auto load = [&](int s, bool force_constant) {
      Part v[4];
      const uint32_t reg = alu.reg(s);
      const bool temp = alu.temp(s) && !force_constant;
      const bool absolute = temp ? (reg & 0x80) != 0 : alu.abs_constants();
      if (temp)
        std::copy(r[reg & 63], r[reg & 63] + 4, v);
      else
        read_constant(reg, v);
      for (uint32_t i = 0; i < 4; ++i) {
        Part x = v[((alu.swizzle(s) >> (2 * i)) + i) & 3];
        if (absolute)
          x = unseen::Absolute(x);
        src[s][i] = alu.negate(s) ? unseen::Minus(x) : x;
      }
    };
    Part vec[4], scalar = ps;
    const uint32_t vop = alu.vector_op(), sop = alu.scalar_op();
    if (alu.vector_writes()) {
      const int operands = VectorOperands(vop);
      for (int s = 0; s < operands; ++s)
        load(s, false);
      const int n = vop == kDp4 ? 4 : vop == kDp3 ? 3 : 2;
      switch (operands ? vop : 31u) {
      case kAdd: for (int i = 0; i < 4; ++i) vec[i] = unseen::Add(src[0][i], src[1][i]); break;
      case kMul: for (int i = 0; i < 4; ++i) vec[i] = unseen::Mul(src[0][i], src[1][i]); break;
      case kMax: case kMin: for (int i = 0; i < 4; ++i) vec[i] = pick(src[0][i], src[1][i], vop == kMax, (alu.vector_writes() >> i) & 1); break;
      case kMad: for (int i = 0; i < 4; ++i) vec[i] = unseen::Add(unseen::Mul(src[0][i], src[1][i]), src[2][i]); break;
      case kDp4: case kDp3: case kDp2Add:
        for (int i = 0; i < n; ++i)
          vec[0] = i ? unseen::Add(vec[0], unseen::Mul(src[0][i], src[1][i])) : unseen::Mul(src[0][i], src[1][i]);
        if (vop == kDp2Add)
          vec[0] = unseen::Add(vec[0], src[2][0]);
        vec[1] = vec[2] = vec[3] = vec[0];
        break;
      default: for (Part &v : vec) v = unseen::Nothing(true); break;  // an operation this file does not run
      }
      if (alu.vector_saturate())
        for (int i = 0; i < 4; ++i)
          vec[i] = (alu.vector_writes() >> i) & 1 ? saturate(vec[i]) : vec[i];
    }
    if (sop != kRetainPrev) {
      scalar = unseen::Nothing(true);
      if (ScalarKnown(sop)) {
        Part a, b;
        if (ScalarUsesConstant(sop)) {
          load(2, true);
          a = src[2][3];
          b = r[(sop & 1) | (alu.temp(2) ? 2u : 0u) | (alu.swizzle(2) & 0x3C)][alu.swizzle(2) & 3];
          if (alu.abs_constants())
            b = unseen::Absolute(b);
          if (alu.negate(2))
            b = unseen::Minus(b);
        } else {
          load(2, false);
          a = src[2][3];
          b = src[2][0];
        }
        switch (sop) {
        case kAdds: case kAddsc0: case kAddsc1: scalar = unseen::Add(a, b); break;
        case kAddsPrev: scalar = unseen::Add(a, ps); break;
        case kMuls: case kMulsc0: case kMulsc1: scalar = unseen::Mul(a, b); break;
        case kMulsPrev: scalar = unseen::Mul(a, ps); break;
        case kMaxs: case kMins: scalar = pick(a, b, sop == kMaxs, true); break;
        case kSubs: case kSubsc0: case kSubsc1: scalar = unseen::Add(a, unseen::Minus(b)); break;
        case kSubsPrev: scalar = unseen::Add(a, unseen::Minus(ps)); break;
        default: break;
        }
      }
      if (alu.scalar_saturate())
        scalar = saturate(scalar);
      ps = scalar;
    }
    Part *const vd = alu.exports() ? exported(alu.vector_dest()) : r[alu.vector_dest()];
    Part *const sd = alu.exports() ? vd : r[alu.scalar_dest()];
    for (uint32_t i = 0; i < 4; ++i) {
      if ((alu.vector_writes() >> i) & 1)
        vd[i] = vec[i];
      if ((alu.scalar_writes() >> i) & 1)
        sd[i] = scalar;
      if ((alu.ones() >> i) & 1)
        vd[i] = unseen::Const(1.0f);
      if ((alu.zeros() >> i) & 1)
        vd[i] = unseen::Const(0.0f);
    }
  }
  return true;
}

// What a fetch's destination takes of the four components it read.
inline void FetchInto(const PositionProgram::Instruction &in, const Part value[4], Part (&r)[64][4]) {
  Part *const dst = r[(in.w[0] >> 12) & 63];
  for (int i = 0; i < 4; ++i) {
    const uint32_t s = (in.w[1] >> (3 * i)) & 7;
    if (s < 4)
      dst[i] = value[s];
    else if (s != 7)
      dst[i] = s == 6 ? unseen::Nothing(true) : unseen::Const(s == 5 ? 1.0f : 0.0f);
  }
}

// Runs a pixel program (RunParts). 'sample(slot, const Part at[2], Part texel[4])' the texture's four components, false: refuse. 'out' its
// colour.
template <typename Constant, typename Sample>
bool EvalPixel(const PixelProgram &p, Constant &&constant, Sample &&sample, Part out[4], std::vector<Part> *bends = nullptr) {
  Part r[64][4];
  for (int i = 0; i < 64; ++i)
    for (int c = 0; c < 4; ++c)
      r[i][c] = {0.0f, 0.0f, false, int16_t(i * 4 + c)};  // an input, or a register nobody wrote: not known, the same in both cases
  for (int i = 0; i < 4; ++i)
    out[i] = unseen::Nothing(true);
  const auto fetch = [&](const PositionProgram::Instruction &in) {
    const Part *const src = r[(in.w[0] >> 5) & 63];
    const Part at[2] = {src[(in.w[0] >> 26) & 3], src[(in.w[0] >> 28) & 3]};
    Part texel[4];
    if (!sample((in.w[0] >> 20) & 31, at, texel))
      return false;
    FetchInto(in, texel, r);
    return true;
  };
  return RunParts(p.code, p.literals, r, constant, fetch, [&](uint32_t) { return out; }, bends);
}

// Whether the colour is the same whatever 'soft_slot' holds (components from 0 to 1, as every other texture's), for every value from
// 'lo' to 'hi' of the first component of 'depth_slot'. Both must be read once at the shader's own coordinate, so at one place.
template <typename Constant>
bool UnseenBetween(const PixelProgram &p, Constant &&constant, uint32_t soft_slot, uint32_t depth_slot, float lo, float hi,
                   std::vector<Part> *bends = nullptr) {
  bool plain = true;
  Part out[4];
  const bool run = EvalPixel(
      p, constant,
      [&](uint32_t slot, const Part at[2], Part texel[4]) {
        if (slot == soft_slot || slot == depth_slot)
          for (int i = 0; i < 2; ++i)
            plain &= at[i].base == int16_t(p.coordinate * 4 + uint32_t(i)) && at[i].lo == 0.0f && at[i].hi == 0.0f;
        for (int i = 0; i < 4; ++i)
          texel[i] = slot != depth_slot ? Part{0.0f, 1.0f, slot == soft_slot, -1} : i == 0 ? Part{lo, hi, false, -1} : unseen::Nothing(false);
        return plain;
      },
      out, bends);
  return run && plain && !out[0].soft && !out[1].soft && !out[2].soft && !out[3].soft;
}

// The widest interval of depths from 0 to 1 for which it is so ('lo' above 'hi': none). Its ends are looked for where a saturate's argument
// or a maximum's difference crosses 0 (taken for straight lines of the depth); whatever they are, the answer itself is proven. A filter that mixes
// depths of the interval may round out of it by a little: 'slack' is proven beside it.
template <typename Constant>
void UnseenDepths(const PixelProgram &p, Constant &&constant, uint32_t soft_slot, uint32_t depth_slot, float &lo, float &hi) {
  constexpr float kSlack = 4.7683716e-7f;  // 2^-21
  lo = 1.0f;
  hi = 0.0f;
  std::vector<Part> at0, at1;
  if (soft_slot == depth_slot || !((p.textures >> soft_slot) & (p.textures >> depth_slot) & 1u))
    return;
  UnseenBetween(p, constant, soft_slot, depth_slot, 0.0f, 0.0f, &at0);
  UnseenBetween(p, constant, soft_slot, depth_slot, 1.0f, 1.0f, &at1);
  std::vector<float> ends = {0.0f, 1.0f};
  for (size_t i = 0; i < std::min(at0.size(), at1.size()); ++i)
    if (at0[i].finite() && at1[i].finite()) {
      const float a = 0.5f * (at0[i].lo + at0[i].hi), b = 0.5f * (at1[i].lo + at1[i].hi), x = a / (a - b);
      if (x > 0.0f && x < 1.0f)
        ends.push_back(x);
    }
  std::sort(ends.begin(), ends.end());
  for (size_t i = 0; i + 1 < ends.size(); ++i)
    for (size_t j = i + 1; j < ends.size(); ++j) {
      if (!(ends[j] > ends[i]))
        continue;
      bool proven = false;
      for (float in = kSlack; in < 0.01f && !proven; in *= 4.0f) {  // its ends drawn in until the whole of it is proven
        const float a = ends[i] == 0.0f ? 0.0f : ends[i] + in, b = ends[j] == 1.0f ? 1.0f : ends[j] - in;
        if (!(a < b))
          break;
        proven = UnseenBetween(p, constant, soft_slot, depth_slot, a - kSlack, b + kSlack);
        if (proven && b - a > hi - lo) {
          lo = a;
          hi = b;
        }
      }
      if (!proven)
        break;  // (a wider one from here holds this one)
    }
}

// How far from the shader's own coordinate each texture is read, in the coordinate's unit; false: a place not known.
struct Taps {
  uint32_t slots = 0;
  float x[32] = {}, y[32] = {};
};
template <typename Constant>
bool TapsOf(const PixelProgram &p, Constant &&constant, Taps &taps) {
  taps = {};
  Part out[4];
  return EvalPixel(
      p, constant,
      [&](uint32_t slot, const Part at[2], Part texel[4]) {
        for (int i = 0; i < 2; ++i)
          if (at[i].base != int16_t(p.coordinate * 4 + uint32_t(i)) || !std::isfinite(at[i].lo) || !std::isfinite(at[i].hi))
            return false;
        taps.slots |= 1u << slot;
        taps.x[slot] = std::max({taps.x[slot], std::fabs(at[0].lo), std::fabs(at[0].hi)});
        taps.y[slot] = std::max({taps.y[slot], std::fabs(at[1].lo), std::fabs(at[1].hi)});
        for (int i = 0; i < 4; ++i)
          texel[i] = unseen::Nothing(true);
        return true;
      },
      out);
}
// The texels a linear filter 'offset' of the coordinate (whose texel centre is the pixel's own) can take, to one side, 'size' the texture's.
inline int TapReach(float offset, float size) { return int(std::floor(std::fabs(offset) * size + 1.0f / 64.0f)) + 1; }

}  // namespace renut::gpu

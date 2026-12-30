// Port 1175 (mf2_nx, MasaGratoR, 2026-12-26: its ColourDrawOverwritesLocked): whether a draw provably writes every pixel of its
// target. The parts that need nothing of the renderer (render/draw.cpp DrawCoversTargetLocked asks them;
// tools/tests/draw_cover_rule_test.cpp).
//
// mf2_nx knows what a vertex shader does with a position from a list of hashes ("passed through", or "times the matrix in
// c[n]..c[n+3]"), so it proves nothing for a game nobody made a list for. Here the shader's own microcode is read when the
// shader is made (ScanPositionProgram: the instructions its position needs, straight-line code only), and run on the
// CPU for the three to six vertices of a draw (EvalPosition). Every value carries a bound of how far the GPU's rounding
// can be from it, so the answer is a proof, not a guess: what the bound does not allow is refused.
#pragma once

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace renut::gpu {

// The instructions of a vertex shader its position depends on, in order.
struct PositionProgram {
  struct Instruction {
    uint32_t w[3];        // the microcode's words, in host order
    bool fetch;           // a vertex fetch of the declared element (usage, usage_index); else an ALU instruction
    uint8_t usage, usage_index;
  };
  struct Literal {
    uint32_t reg;
    float value[4];
  };
  std::vector<Instruction> code;
  std::vector<Literal> literals;
  uint32_t exported = 62;  // the export it computes: 62 the position, 0-15 an interpolator (port 1181)
  static constexpr size_t kMax = 48;  // a longer one is no full-screen pass's
};

namespace cover {

inline uint32_t Be32(const uint8_t *p) {
  return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]);
}

// The ALU instruction's fields (XenosRecomp's shader_code.h).
struct Alu {
  uint32_t a, b, c;
  explicit Alu(const uint32_t w[3]) : a(w[0]), b(w[1]), c(w[2]) {}
  uint32_t vector_dest() const { return a & 63; }
  bool vector_dest_relative() const { return (a >> 6) & 1; }
  bool abs_constants() const { return (a >> 7) & 1; }
  uint32_t scalar_dest() const { return (a >> 8) & 63; }
  bool scalar_dest_relative() const { return (a >> 14) & 1; }
  bool exports() const { return (a >> 15) & 1; }
  uint32_t vector_mask() const { return (a >> 16) & 15; }
  uint32_t scalar_mask() const { return (a >> 20) & 15; }
  bool vector_saturate() const { return (a >> 24) & 1; }
  bool scalar_saturate() const { return (a >> 25) & 1; }
  uint32_t scalar_op() const { return a >> 26; }
  uint32_t swizzle(int src) const { return (b >> (16 - 8 * src)) & 255; }  // src 0..2
  bool negate(int src) const { return (b >> (26 - src)) & 1; }
  bool predicated() const { return (b >> 28) & 1; }
  bool relative() const { return (b >> 30) & 3; }
  uint32_t reg(int src) const { return (c >> (16 - 8 * src)) & 255; }
  uint32_t vector_op() const { return (c >> 24) & 31; }
  bool temp(int src) const { return (c >> (31 - src)) & 1; }

  // What each half writes; an export takes both from the vector destination.
  uint32_t vector_writes() const { return exports() ? vector_mask() & ~scalar_mask() : vector_mask(); }
  uint32_t scalar_writes() const { return exports() ? scalar_mask() & ~vector_mask() : scalar_mask(); }
  uint32_t ones() const { return exports() ? vector_mask() & scalar_mask() : 0; }
  uint32_t zeros() const { return exports() && scalar_dest_relative() ? 15u & ~(vector_mask() | scalar_mask()) : 0; }
};

enum VectorOp : uint32_t { kAdd = 0, kMul, kMax, kMin, kMad = 11, kDp4 = 15, kDp3 = 16, kDp2Add = 17 };
enum ScalarOp : uint32_t {
  kAdds = 0, kAddsPrev, kMuls, kMulsPrev, kMaxs = 5, kMins = 6, kSubs = 25, kSubsPrev = 26, kMulsc0 = 42, kMulsc1,
  kAddsc0, kAddsc1, kSubsc0, kSubsc1, kRetainPrev = 50
};
constexpr uint32_t kPositionExport = 62, kPointSizeExport = 63;

inline int VectorOperands(uint32_t op) {  // 0: an operation this file does not run
  switch (op) {
  case kAdd: case kMul: case kMax: case kMin: case kDp4: case kDp3: return 2;
  case kMad: case kDp2Add: return 3;
  default: return 0;
  }
}
inline bool ScalarReadsPrevious(uint32_t op) {
  return op == kAddsPrev || op == kMulsPrev || op == 4 || op == kSubsPrev || op == kRetainPrev;
}
inline bool ScalarKnown(uint32_t op) {
  return op == kAdds || op == kAddsPrev || op == kMuls || op == kMulsPrev || op == kMaxs || op == kMins || op == kSubs ||
         op == kSubsPrev || (op >= kMulsc0 && op <= kSubsc1) || op == kRetainPrev;
}
inline bool ScalarUsesConstant(uint32_t op) { return op >= kMulsc0 && op <= kSubsc1; }

}  // namespace cover

// A container's float constants of its own (XenosRecomp's rule: a definition over the microcode is none), numbered from 'first' (a
// pixel shader's: 256); false: not to be read.
inline bool ReadLiterals(const uint8_t *container, uint32_t first, std::vector<PositionProgram::Literal> &out) {
  using namespace cover;
  const uint32_t virtual_size = Be32(container + 4), physical_size = Be32(container + 8), definitions = Be32(container + 0x14),
                 shader = Be32(container + 0x18);
  if (!definitions)
    return true;
  const uint32_t code_at = Be32(container + shader), code_size = Be32(container + shader + 4);
  if (uint64_t(definitions) + 20 > virtual_size)
    return false;
  for (uint32_t at = definitions + 20;; at += 8) {
    if (uint64_t(at) + 4 > virtual_size)
      return false;
    if (Be32(container + at) == 0)
      return true;
    if (uint64_t(at) + 8 > virtual_size)
      return false;
    const uint32_t reg = Be32(container + at) >> 16, rows = ((Be32(container + at) & 0xFFFF) + 3) / 4;
    const uint64_t begin = Be32(container + at + 4), end = begin + uint64_t(rows) * 16;
    if (end > physical_size || (end > code_at && begin < uint64_t(code_at) + code_size))
      continue;
    for (uint32_t r = 0; r < rows; ++r) {
      PositionProgram::Literal l;
      l.reg = reg + r - first;
      for (int c = 0; c < 4; ++c) {
        const uint32_t bits = Be32(container + virtual_size + begin + r * 16 + uint32_t(c) * 4);
        std::memcpy(&l.value[c], &bits, 4);
      }
      out.push_back(l);
    }
  }
}

// The instructions of a vertex shader container, in order, when its control flow is a straight line; false: it is not, or the container is not
// one of a known version. A fetch: its usage, 255 when it is not a declared element of the draw's own vertex. 'sizes': it exports a point
// size. (The first half of ScanPositionProgram; apart since port 1547, which keeps other instructions of them.)
inline bool ReadVertexCode(const uint8_t *container, std::vector<PositionProgram::Instruction> &all, bool &sizes) {
  using namespace cover;
  if (!container)
    return false;
  const uint32_t flags = Be32(container);
  const uint32_t virtual_size = Be32(container + 4), physical_size = Be32(container + 8);
  const uint32_t constants = Be32(container + 0x10), shader = Be32(container + 0x18);
  if (((flags & 0xFFFFFF00u) != 0x102A1100u && (flags & 0xFFFFFF00u) != 0x102A1000u) || !(flags & 1) ||
      virtual_size > 0x10000 || physical_size > 0x100000 || uint64_t(shader) + 36 > virtual_size)
    return false;
  // Direct3D's own shaders (no constant table, or an empty one) are linked by register, not by usage.
  if (!constants || uint64_t(constants) + 24 > virtual_size || Be32(container + constants + 4 + 12) == 0)
    return false;
  const uint32_t code_at = Be32(container + shader), code_size = Be32(container + shader + 4);
  if (code_at > physical_size || code_size > physical_size - code_at)
    return false;
  const uint8_t *const code = container + virtual_size + code_at;
  const uint32_t code_words = code_size / 4;

  // The declared elements: which usage each vertex fetch instruction reads.
  const uint32_t skip = Be32(container + shader + 24), element_count = Be32(container + shader + 28);
  if (skip > 64 || element_count > 32 || uint64_t(shader) + 36 + (uint64_t(skip) + element_count) * 4 > virtual_size)
    return false;
  const auto element_of = [&](uint32_t address, uint8_t &usage, uint8_t &index) {
    for (uint32_t i = 0; i < element_count; ++i) {
      const uint32_t e = Be32(container + shader + 36 + (skip + i) * 4);
      if ((e & 0xFFF) == address) {
        usage = uint8_t((e >> 12) & 15);
        index = uint8_t((e >> 16) & 15);
        return true;
      }
    }
    return false;
  };

  uint32_t cf_end = code_words;
  bool ended = false;
  bool index_kept = true;  // r0.x is still the vertex index
  bool full_fetch_ok = false;
  for (uint32_t w = 0; w + 3 <= cf_end && !ended; w += 3) {
    const uint32_t d0 = Be32(code + 4 * w), d1 = Be32(code + 4 * (w + 1)), d2 = Be32(code + 4 * (w + 2));
    const uint32_t lo[2] = {d0, (d1 >> 16) | (d2 << 16)};
    const uint32_t hi[2] = {d1 & 0xFFFF, d2 >> 16};
    for (int k = 0; k < 2 && !ended; ++k) {
      const uint32_t opcode = (hi[k] >> 12) & 15;
      if (opcode == 0 || opcode == 12 || opcode == 15)  // nop, alloc, the vertex fetches' end
        continue;
      if (opcode != 1 && opcode != 2)  // only the plain exec and its end form
        return false;
      ended = opcode == 2;
      const uint32_t address = lo[k] & 0xFFF, count = (lo[k] >> 12) & 7;
      uint32_t sequence = (lo[k] >> 16) & 0xFFF;
      if (count && (address == 0 || uint64_t(address + count) * 3 > code_words))
        return false;
      if (count)
        cf_end = std::min(cf_end, address * 3);
      for (uint32_t i = 0; i < count; ++i, sequence >>= 2) {
        PositionProgram::Instruction in{};
        for (int d = 0; d < 3; ++d)
          in.w[d] = Be32(code + 4 * ((address + i) * 3 + uint32_t(d)));
        if (sequence & 1) {
          if ((in.w[0] & 31) != 0)
            return false;  // a texture fetch in a vertex shader: no plain pass
          const bool mini = (in.w[1] >> 30) & 1, predicated = (in.w[1] >> 31) & 1;
          const uint32_t src = (in.w[0] >> 5) & 63;
          if (predicated || ((in.w[0] >> 11) & 1) || ((in.w[0] >> 18) & 1))
            return false;
          if (!mini)
            full_fetch_ok = src == 0 && ((in.w[0] >> 30) & 3) == 0 && index_kept;
          in.fetch = true;
          if (!full_fetch_ok || !element_of(address + i, in.usage, in.usage_index)) {
            in.usage = 255;  // (refused below when the position needs it)
          }
          const uint32_t dst = (in.w[0] >> 12) & 63;
          if (dst == 0 && (in.w[1] & 7) != 7)
            index_kept = false;
        } else {
          const Alu alu(in.w);
          if (!alu.exports()) {
            if ((alu.vector_dest_relative() && alu.vector_mask()) || (alu.scalar_dest_relative() && alu.scalar_mask()))
              return false;  // any register
            if ((alu.vector_dest() == 0 && (alu.vector_mask() & 1)) || (alu.scalar_dest() == 0 && (alu.scalar_mask() & 1)))
              index_kept = false;
          } else if (alu.vector_dest() == kPointSizeExport) {
            sizes = true;
          }
        }
        all.push_back(in);
      }
    }
  }
  return !all.empty() && all.size() <= 512;
}

// The position's program of a vertex shader container (the guest's: big-endian, the virtual part then the physical one, their
// sizes in the header, as ScanFetchFilters takes it), or null: not a vertex shader of a known version, control flow
// other than a straight line, a predicate, relative addressing, a vertex fetched by a computed index, a vertex kill, or an
// operation this file does not run, in what the position needs.
// Port 1181: 'exported' another export of it (an interpolator's register), by the same rules.
inline std::shared_ptr<const PositionProgram> ScanPositionProgram(const uint8_t *container,
                                                                  uint32_t exported = cover::kPositionExport) {
  using namespace cover;
  std::vector<PositionProgram::Instruction> all;
  bool sizes = false;
  if (!ReadVertexCode(container, all, sizes) || sizes)  // (a point size may kill the vertex)
    return nullptr;
  auto out = std::make_shared<PositionProgram>();
  out->exported = exported;

  // Backwards: what the position needs, by whole registers.
  uint64_t needed = 0;
  bool previous = false;  // the scalar unit's last result
  std::vector<PositionProgram::Instruction> kept;
  bool any = false;
  const auto need_sources = [&](const Alu &alu, bool vector, bool scalar) {
    if (alu.relative())
      return false;
    if (vector) {
      const int n = VectorOperands(alu.vector_op());
      if (!n)
        return false;
      for (int s = 0; s < n; ++s)
        if (alu.temp(s))
          needed |= 1ull << (alu.reg(s) & 63);
    }
    if (scalar) {
      const uint32_t op = alu.scalar_op();
      if (!ScalarKnown(op))
        return false;
      if (ScalarUsesConstant(op))
        needed |= 1ull << ((op & 1) | (alu.temp(2) ? 2u : 0u) | (alu.swizzle(2) & 0x3C));
      else if (op != kRetainPrev && alu.temp(2))
        needed |= 1ull << (alu.reg(2) & 63);
      previous = ScalarReadsPrevious(op);
    }
    return true;
  };
  for (size_t i = all.size(); i-- > 0;) {
    const PositionProgram::Instruction &in = all[i];
    if (in.fetch) {
      if (!((needed >> ((in.w[0] >> 12) & 63)) & 1))
        continue;
      if (in.usage == 255)
        return nullptr;
      kept.push_back(in);
      continue;
    }
    const Alu alu(in.w);
    const bool position = alu.exports() && alu.vector_dest() == exported;
    const bool vector = position ? alu.vector_writes() != 0
                                 : !alu.exports() && alu.vector_mask() && ((needed >> alu.vector_dest()) & 1);
    const bool scalar_dest = position ? alu.scalar_writes() != 0
                                      : !alu.exports() && alu.scalar_mask() && ((needed >> alu.scalar_dest()) & 1);
    const bool scalar = scalar_dest || (previous && alu.scalar_op() != kRetainPrev);
    if (!position && !vector && !scalar)
      continue;
    if (alu.predicated())
      return nullptr;
    any |= position;
    if (!need_sources(alu, vector, scalar))
      return nullptr;
    kept.push_back(in);
    if (kept.size() > PositionProgram::kMax)
      return nullptr;
  }
  if (!any || previous)
    return nullptr;
  out->code.assign(kept.rbegin(), kept.rend());

  if (!ReadLiterals(container, 0, out->literals))
    return nullptr;
  return out;
}

// A value and how far the GPU's own result may be from it (its operations round once each, or fuse a multiply and an add).
struct CoverValue {
  float v = 0.0f;
  float err = INFINITY;  // infinite: not known at all
};

namespace cover {

inline float Ulp(float v) { return std::max(std::fabs(v) * 1.1920929e-7f, FLT_MIN); }
inline CoverValue Exact(float v) { return {std::fabs(v) < FLT_MIN ? 0.0f : v, std::isfinite(v) ? 0.0f : INFINITY}; }
inline CoverValue Add(CoverValue a, CoverValue b) {
  const float r = a.v + b.v;
  const float t = r - a.v;  // two-sum: what the addition lost
  const float lost = (a.v - (r - t)) + (b.v - t);
  const float e = a.err + b.err + (lost == 0.0f && a.err == 0.0f && b.err == 0.0f ? 0.0f : Ulp(r));
  return {r, std::isfinite(r) && std::isfinite(e) ? e : INFINITY};
}
inline CoverValue Mul(CoverValue a, CoverValue b) {
  if ((a.err == 0.0f && a.v == 0.0f) || (b.err == 0.0f && b.v == 0.0f)) {
    // 0 times what is finite is 0; of an unknown value it is not known.
    if (std::isfinite(a.err) && std::isfinite(b.err))
      return {0.0f, 0.0f};
    return {};
  }
  const float r = a.v * b.v;
  const bool exact = a.err == 0.0f && b.err == 0.0f && std::fma(a.v, b.v, -r) == 0.0f && std::fabs(r) >= FLT_MIN;
  const float e = std::fabs(a.v) * b.err + std::fabs(b.v) * a.err + a.err * b.err + (exact ? 0.0f : Ulp(r));
  return {std::fabs(r) < FLT_MIN ? 0.0f : r, std::isfinite(r) && std::isfinite(e) ? e : INFINITY};
}
inline CoverValue Pick(CoverValue a, CoverValue b, bool max) {  // max or min: off by no more than either operand
  const float r = max ? (a.v >= b.v ? a.v : b.v) : (a.v < b.v ? a.v : b.v);
  return {r, std::max(a.err, b.err)};
}
inline CoverValue Saturate(CoverValue a) {
  a.v = std::min(std::max(a.v, 0.0f), 1.0f);
  return a;
}

}  // namespace cover

// The position of one vertex. 'fetch(usage, usage_index, float out[4])' gives a declared element as the shader gets it
// (the declaration's swizzle applied) and 'constant(reg, float out[4])' a float constant; false from either: not known.
// 'inputs' hashes what was fetched: two vertices with the same one have the same position on the GPU, whatever it rounds.
template <typename Fetch, typename Constant>
bool EvalPosition(const PositionProgram &p, Fetch &&fetch, Constant &&constant, CoverValue out[4], uint64_t &inputs) {
  using namespace cover;
  CoverValue r[64][4];
  CoverValue ps;
  for (int i = 0; i < 4; ++i)
    out[i] = {};
  inputs = 0xCBF29CE484222325ull;
  const auto read_constant = [&](uint32_t reg, CoverValue v[4]) {
    float f[4];
    bool known = false;
    for (const PositionProgram::Literal &l : p.literals)
      if (l.reg == reg) {
        std::memcpy(f, l.value, sizeof(f));
        known = true;
      }
    if (!known)
      known = constant(reg, f);
    for (int i = 0; i < 4; ++i)
      v[i] = known ? Exact(f[i]) : CoverValue{};
  };
  for (const PositionProgram::Instruction &in : p.code) {
    if (in.fetch) {
      float f[4];
      if (!fetch(in.usage, in.usage_index, f))
        return false;
      for (float x : f) {
        uint32_t bits;
        std::memcpy(&bits, &x, 4);
        inputs = (inputs ^ bits) * 0x100000001B3ull;
      }
      CoverValue *dst = r[(in.w[0] >> 12) & 63];
      for (int i = 0; i < 4; ++i) {
        const uint32_t s = (in.w[1] >> (3 * i)) & 7;
        if (s < 4)
          dst[i] = Exact(f[s]);
        else if (s == 4 || s == 5)
          dst[i] = Exact(s == 5 ? 1.0f : 0.0f);
        else if (s == 6)
          dst[i] = {};
      }
      continue;
    }
    const Alu alu(in.w);
    CoverValue src[3][4];
    const auto load = [&](int s, bool force_constant) {
      CoverValue v[4];
      const uint32_t reg = alu.reg(s);
      const bool temp = alu.temp(s) && !force_constant;
      const bool absolute = temp ? (reg & 0x80) != 0 : alu.abs_constants();
      if (temp)
        std::copy(r[reg & 63], r[reg & 63] + 4, v);
      else
        read_constant(reg, v);
      for (uint32_t i = 0; i < 4; ++i) {
        CoverValue x = v[((alu.swizzle(s) >> (2 * i)) + i) & 3];
        if (absolute)
          x.v = std::fabs(x.v);
        if (alu.negate(s))
          x.v = -x.v;
        src[s][i] = x;
      }
    };
    CoverValue vec[4], scalar = ps;
    const uint32_t vop = alu.vector_op(), sop = alu.scalar_op();
    const int operands = alu.vector_writes() ? VectorOperands(vop) : 0;
    for (int s = 0; s < operands; ++s)
      load(s, false);
    if (operands) {
      switch (vop) {
      case kAdd: for (int i = 0; i < 4; ++i) vec[i] = Add(src[0][i], src[1][i]); break;
      case kMul: for (int i = 0; i < 4; ++i) vec[i] = Mul(src[0][i], src[1][i]); break;
      case kMax: for (int i = 0; i < 4; ++i) vec[i] = Pick(src[0][i], src[1][i], true); break;
      case kMin: for (int i = 0; i < 4; ++i) vec[i] = Pick(src[0][i], src[1][i], false); break;
      case kMad: for (int i = 0; i < 4; ++i) vec[i] = Add(Mul(src[0][i], src[1][i]), src[2][i]); break;
      default: {
        const int n = vop == kDp4 ? 4 : vop == kDp3 ? 3 : 2;
        CoverValue sum = Mul(src[0][0], src[1][0]);
        // The GPU adds the products in an order of its own: each partial sum's rounding is at most an ulp of the sum
        // of the magnitudes.
        float magnitude = std::fabs(sum.v);
        int terms = sum.v != 0.0f ? 1 : 0;
        for (int i = 1; i <= n; ++i) {
          if (i == n && vop != kDp2Add)
            break;
          const CoverValue m = i == n ? src[2][0] : Mul(src[0][i], src[1][i]);
          magnitude += std::fabs(m.v);
          terms += m.v != 0.0f ? 1 : 0;
          sum = Add(sum, m);
        }
        if (sum.err != 0.0f || terms > 2)
          sum.err += 4.0f * Ulp(magnitude);
        for (int i = 0; i < 4; ++i)
          vec[i] = sum;
        break;
      }
      }
      if (alu.vector_saturate())
        for (CoverValue &v : vec)
          v = Saturate(v);
    }
    // (An instruction kept for its vector half alone may have a scalar operation this file does not run: its result is
    // not known, and nothing kept reads it.)
    if (sop != kRetainPrev) {
      scalar = {};
      if (ScalarKnown(sop)) {
        CoverValue a, b;
        if (ScalarUsesConstant(sop)) {
          load(2, true);
          a = src[2][3];
          const uint32_t reg = (sop & 1) | (alu.temp(2) ? 2u : 0u) | (alu.swizzle(2) & 0x3C);
          b = r[reg][alu.swizzle(2) & 3];
          if (alu.abs_constants())
            b.v = std::fabs(b.v);
          if (alu.negate(2))
            b.v = -b.v;
        } else {
          load(2, false);
          a = src[2][3];
          b = src[2][0];
        }
        const auto minus = [](CoverValue x) { return CoverValue{-x.v, x.err}; };
        switch (sop) {
        case kAdds: case kAddsc0: case kAddsc1: scalar = Add(a, b); break;
        case kAddsPrev: scalar = Add(a, ps); break;
        case kMuls: case kMulsc0: case kMulsc1: scalar = Mul(a, b); break;
        case kMulsPrev: scalar = Mul(a, ps); break;
        case kMaxs: scalar = Pick(a, b, true); break;
        case kMins: scalar = Pick(a, b, false); break;
        case kSubs: case kSubsc0: case kSubsc1: scalar = Add(a, minus(b)); break;
        case kSubsPrev: scalar = Add(a, minus(ps)); break;
        default: break;
        }
        if (alu.scalar_saturate())
          scalar = Saturate(scalar);
      }
      ps = scalar;
    }
    CoverValue *vd = alu.exports() ? (alu.vector_dest() == p.exported ? out : nullptr) : r[alu.vector_dest()];
    CoverValue *sd = alu.exports() ? vd : r[alu.scalar_dest()];
    for (uint32_t i = 0; i < 4; ++i) {
      if (vd && ((alu.vector_writes() >> i) & 1))
        vd[i] = vec[i];
      if (sd && ((alu.scalar_writes() >> i) & 1))
        sd[i] = scalar;
      if (vd && ((alu.ones() >> i) & 1))
        vd[i] = Exact(1.0f);
      if (vd && ((alu.zeros() >> i) & 1))
        vd[i] = Exact(0.0f);
    }
  }
  return true;
}

// One vertex of the draw: its position as EvalPosition gives it, and its inputs' hash.
struct CoverVertex {
  CoverValue p[4];
  uint64_t inputs = 0;
};

// 3 corners; 4 round it (a quad too); 4 as a strip; 2 triangles; one triangle larger than the target (port 1306)
// Port 1537: kCoverQuads + n: n quads (each as a Fan), which cover the target together.
enum class CoverShape { Rectangle, Fan, Strip, Pair, Triangle };
constexpr int kCoverQuads = 8, kCoverQuadsMost = 8, kCoverMost = 4 * kCoverQuadsMost;  // the most corners of any shape
constexpr CoverShape CoverQuads(int n) { return CoverShape(kCoverQuads + n); }
constexpr int CoverCorners(CoverShape shape) {
  return int(shape) > kCoverQuads ? 4 * (int(shape) - kCoverQuads)
         : shape == CoverShape::Rectangle || shape == CoverShape::Triangle ? 3
         : shape == CoverShape::Pair                                       ? 6
                                                                           : 4;
}

// Port 1740 (host code speed round, 2026-12-27): the corners of the last covering passes, with what their program read. A frame's
// full-screen passes are the frame's before: the same program over the same few vertices and constants, run again with its error bounds at
// every draw (~3 us a corner on the console). A run is a function of the program (held here, so its address names it), the elements it
// fetched and the constants it read; the code is a straight line, so every corner reads the same ones. Whoever uses it holds the state's lock.
class KeptCorners {
  struct Read;

 public:
  static constexpr uint32_t kCorners = 8, kFetches = 4, kConstants = 24, kEntries = 16;
  uint64_t kept = 0, made = 0, differ = 0;
  // Every corner's position as EvalPosition gives it. 'fetch(corner, usage, usage_index, float out[4])', 'constant(reg, float out[4])'.
  // 'keep' false: run, as without this. 'check': a kept answer is worked out as well, and compared ('differ').
  template <typename Fetch, typename Constant>
  bool Run(const std::shared_ptr<const PositionProgram> &program, uint32_t corners, Fetch &&fetch, Constant &&constant, CoverVertex *v,
           bool keep, bool check) {
    keep = keep && corners <= kCorners;
    Entry *hit = nullptr;
    Read now;  // (its arrays are written before they are read)
    if (keep) {
      bool read = false;
      for (uint32_t i = 0; i < kEntries; ++i) {
        if (program_[i] != program.get() || entries_[i].corners != corners)
          continue;
        Entry &e = entries_[i];
        if (!read) {  // (one program: the same elements in each of its entries)
          for (uint32_t c = 0; c < corners; ++c)
            for (uint32_t n = 0; n < e.read.fetches; ++n)
              if (!fetch(c, uint32_t(e.read.element[n] >> 8), uint32_t(e.read.element[n] & 255), now.fetched[c][n]))
                return false;
          read = true;
        }
        if (Same(e, now, constant)) {
          hit = &e;
          break;
        }
      }
    }
    if (hit) {
      ++kept;
      hit->used = ++clock_;
      std::copy(hit->v, hit->v + corners, v);
      if (!check) [[likely]]
        return true;
    }
    return Make(program, corners, fetch, constant, v, keep, hit != nullptr, now);
  }

 private:
  template <typename Fetch, typename Constant>
  [[gnu::noinline]] bool Make(  // (the evaluator is 2 KB, twice here: out of the kept way)
      const std::shared_ptr<const PositionProgram> &program, uint32_t corners, Fetch &fetch, Constant &constant, CoverVertex *v, bool keep,
            bool hit, Read &now) {
    ++made;
    now.fetches = now.constants = 0;
    for (uint32_t c = 0; c < corners; ++c) {
      uint32_t n = 0;
      const auto fetch_corner = [&](uint32_t usage, uint32_t usage_index, float f[4]) {
        if (!fetch(c, usage, usage_index, f))
          return false;
        if (keep && n < kFetches) {
          now.element[n] = uint16_t(usage << 8 | usage_index);
          std::memcpy(now.fetched[c][n], f, 16);
        }
        ++n;
        return true;
      };
      const auto read_constant = [&](uint32_t reg, float f[4]) {
        const bool known = constant(reg, f);
        if (keep && c == 0) {
          uint32_t k = 0;
          while (k < now.constants && now.reg[k] != reg)
            ++k;
          if (!known || k >= kConstants) {
            keep = false;
          } else if (k == now.constants) {
            now.reg[k] = reg;
            std::memcpy(now.value[k], f, 16);
            ++now.constants;
          }
        }
        return known;
      };
      CoverVertex here;
      if (!EvalPosition(*program, fetch_corner, read_constant, here.p, here.inputs))
        return false;
      if (hit && std::memcmp(&here, &v[c], sizeof(here)) != 0)
        ++differ;
      v[c] = here;
      now.fetches = n;
    }
    if (!keep || hit || now.fetches > kFetches)
      return true;
    Entry *oldest = &entries_[0];
    for (Entry &e : entries_)
      if (e.used < oldest->used)
        oldest = &e;
    program_[oldest - entries_] = program.get();
    oldest->program = program;
    oldest->corners = corners;
    oldest->used = ++clock_;
    oldest->read = now;
    std::copy(v, v + corners, oldest->v);
    return true;
  }

  struct Read {
    uint32_t fetches = 0, constants = 0;
    uint16_t element[kFetches];
    uint32_t reg[kConstants];
    float value[kConstants][4];
    float fetched[kCorners][kFetches][4];
  };
  struct Entry {
    std::shared_ptr<const PositionProgram> program;
    uint64_t used = 0;
    uint32_t corners = 0;
    Read read;
    CoverVertex v[kCorners];
  };
  template <typename Constant>
  static bool Same(const Entry &e, const Read &now, Constant &&constant) {
    for (uint32_t c = 0; c < e.corners; ++c)
      if (std::memcmp(e.read.fetched[c], now.fetched[c], size_t(e.read.fetches) * 16) != 0)
        return false;
    for (uint32_t k = 0; k < e.read.constants; ++k) {
      float f[4];
      if (!constant(e.read.reg[k], f) || std::memcmp(f, e.read.value[k], 16) != 0)
        return false;
    }
    return true;
  }
  alignas(64) const PositionProgram *program_[kEntries] = {};  // each entry's, together: an entry is 20 lines
  Entry entries_[kEntries];
  uint64_t clock_ = 0;
};
static_assert(sizeof(CoverVertex) == 4 * sizeof(CoverValue) + sizeof(uint64_t), "KeptCorners compares its bytes");

struct CoverView {
  float x = 0, y = 0, width = 0, height = 0;  // the host viewport
  // Positions in guest pixels (the viewport transform off): times 'scale' plus 'offset', in a viewport of 'guest' pixels.
  bool screen_space = false;
  float guest[2] = {}, scale[2] = {1, 1}, offset[2] = {};
  int32_t scissor[4] = {};     // left, top, right, bottom, host pixels
  int32_t target[2] = {};      // host pixels
  bool cull_front = false, cull_back = false, front_clockwise = false;  // (never for a rectangle)
};

// Where a position lands, in host pixels, without the GPU's roundings; 'sx' and 'sy' how much one of its units is there.
inline void CoverHostPixel(const CoverValue p[4], const CoverView &view, float &px, float &py, float &sx, float &sy) {
  if (view.screen_space) {
    sx = view.width / view.guest[0];
    sy = view.height / view.guest[1];
    px = view.x + (p[0].v * view.scale[0] + view.offset[0]) * sx;
    py = view.y + (p[1].v * view.scale[1] + view.offset[1]) * sy;
    sx *= view.scale[0];
    sy *= view.scale[1];
  } else {
    sx = 0.5f * view.width;
    sy = -0.5f * view.height;
    px = view.x + (p[0].v + 1.0f) * sx;
    py = view.y + (p[1].v - 1.0f) * sy;
  }
}

// Port 1306 (PES18-NX, JohnJames29, 2026-12-27: PES 2018 draws its passes as one triangle larger than the view): whether the
// triangle (host pixels; corner i lands within ox[i], oy[i], at most kCornerOff, and the GPU's 1/256 steps of where it is
// here) holds every pixel centre of a target of w by h.
//   * All three edges at least kInside from the centres of the target's four corner pixels, on the inner side. A disc of that
//     radius round every centre is then inside the triangle (it is convex), so moving the corners by less leaves the centre in.
//   * Its right angle at the top left, with both short edges on the target's: those may lie on the first row's and column's
//     centres, which the GPU counts in (its top-left rule), as for a rectangle. The long edge as above.
// PES18-NX knows its game's vertex shaders by hash and leaves the first row and column out; both are proven here.
constexpr float kCornerOff = 1.0f / 128.0f;
inline bool CoverTriangle(const float *px, const float *py, const float *ox, const float *oy, float w, float h) {
  constexpr double kInside = 1.0 / 64.0;
  constexpr float kIn = 0.5f + 1.0f / 512.0f;
  static_assert(kInside > 1.5 * (kCornerOff + 1.0 / 512.0));  // and half a step, in x and in y
  const double turn = (double(px[1]) - px[0]) * (double(py[2]) - py[0]) - (double(px[2]) - px[0]) * (double(py[1]) - py[0]);
  if (turn == 0.0)
    return false;
  const auto inside = [&](int a, int b, double x, double y) {
    const double ex = double(px[b]) - px[a], ey = double(py[b]) - py[a];
    const double side = ex * (y - py[a]) - ey * (x - px[a]);
    return (turn > 0.0 ? side : -side) >= kInside * std::sqrt(ex * ex + ey * ey);
  };
  for (int a = 0; a < 3; ++a) {
    const int b = (a + 1) % 3, c = (a + 2) % 3;
    const int down = px[b] == px[a] ? b : c, across = down == b ? c : b;
    if (px[down] == px[a] && py[across] == py[a] && px[across] > px[a] && py[down] > py[a]) {
      return px[a] + std::max(ox[a], ox[down]) < kIn && py[a] + std::max(oy[a], oy[across]) < kIn && inside(b, c, double(w) - 0.5, double(h) - 0.5) &&
             px[across] >= w - 0.5 + kInside && py[down] >= h - 0.5 + kInside;
    }
  }
  for (int e = 0; e < 3; ++e)
    for (int k = 0; k < 4; ++k)
      if (!inside(e, (e + 1) % 3, k & 1 ? double(w) - 0.5 : 0.5, k & 2 ? double(h) - 0.5 : 0.5))
        return false;
  return true;
}

// Port 1537, of RB_DEPTHCONTROL: no stencil test, or one whose function is "always" (the back's too when it has its own); and one that
// leaves every value as it is (its three operations "keep", whatever the write mask).
constexpr bool StencilAlwaysPasses(uint32_t depth_control) {
  return !(depth_control & 1u) ||
         (((depth_control >> 8) & 7u) == 7u && (!(depth_control & 0x80u) || ((depth_control >> 20) & 7u) == 7u));
}
constexpr bool StencilKept(uint32_t depth_control) {
  return !(depth_control & 1u) ||
         (!((depth_control >> 11) & 0x1FFu) && (!(depth_control & 0x80u) || !((depth_control >> 23) & 0x1FFu)));
}

// Port 1537: the pixels a rectangle writes whatever the GPU rounds: columns x0 to x1 - 1, rows y0 to y1 - 1 (host pixels).
struct CoverCells {
  int32_t x0, y0, x1, y1;
};
// Whether 'n' of them leave no pixel of a target of w by h out: at every row where one begins, those that hold the row side by side.
inline bool CoverTogether(const CoverCells *r, int n, int32_t w, int32_t h) {
  int32_t row = 0;
  while (row < h) {
    int32_t next = h, column = 0;
    for (bool more = true; more && column < w;) {
      more = false;
      for (int i = 0; i < n; ++i)
        if (r[i].y0 <= row && r[i].y1 > row && r[i].x0 <= column && r[i].x1 > column) {
          column = r[i].x1;
          next = std::min(next, r[i].y1);
          more = true;
        }
    }
    if (column < w)
      return false;
    row = next;
  }
  return true;
}

// 0: the draw's triangles write every pixel of the target; else what refused it: 1 the viewport or the scissor, 2 a position
// not known, w not 1 or z outside, 3 not one rectangle of its corners, 4 an edge inside the target, 5 a side is culled.
inline int CoverRefusal(CoverShape shape, const CoverVertex *v, const CoverView &view) {
  const int count = CoverCorners(shape);
  const float w = float(view.target[0]), h = float(view.target[1]);
  const float reach = shape == CoverShape::Triangle ? 4.0f : 16.0f;  // (how far out a corner may be, in targets)
  if (!(w > 0.0f) || !(h > 0.0f) || !(view.width > 0.0f) || !(view.height > 0.0f) || view.scissor[0] > 0 ||
      view.scissor[1] > 0 || view.scissor[2] < view.target[0] || view.scissor[3] < view.target[1] ||
      (view.screen_space && (!(view.guest[0] > 0.0f) || !(view.guest[1] > 0.0f))))
    return 1;
  // The viewport's edges cut what is drawn (the guard band aside): it covers every pixel centre itself.
  constexpr float kIn = 0.5f + 1.0f / 512.0f, kOut = 0.5f - 1.0f / 128.0f;  // the GPU's positions are in 1/256 pixels
  if (!(view.x < kIn) || !(view.y < kIn) || !(view.x + view.width >= w - kOut) || !(view.y + view.height >= h - kOut))
    return 1;
  // The shader's epilogue (it changes nothing with the viewport transform on) and the viewport's transform on the GPU, and
  // the sums here: 5 roundings, or 12 in screen space, at the size of the target.
  const float rounding = (view.screen_space ? 16.0f : 8.0f) * 5.9604645e-8f;
  float px[kCoverMost], py[kCoverMost], ox[kCoverMost], oy[kCoverMost], off = 0.0f;
  for (int i = 0; i < count; ++i) {
    const CoverValue *p = v[i].p;
    if (!(p[3].v == 1.0f && p[3].err == 0.0f) || !std::isfinite(p[0].err) || !std::isfinite(p[1].err))
      return 2;
    if (!(p[2].v >= 0.0f && p[2].v <= 1.0f) || !(p[2].err == 0.0f || (p[2].v > p[2].err && p[2].v + p[2].err < 1.0f)))
      return 2;
    float sx, sy;
    CoverHostPixel(p, view, px[i], py[i], sx, sy);
    if (!(std::fabs(px[i]) < reach * w + 64.0f) || !(std::fabs(py[i]) < reach * h + 64.0f))
      return 4;
    ox[i] = p[0].err * std::fabs(sx);
    oy[i] = p[1].err * std::fabs(sy);
    off = std::max({off, ox[i], oy[i]});
    // (a triangle's corners are far out, each rounded at its own size: port 1306)
    ox[i] += rounding * std::max({w, view.width, std::fabs(px[i])});
    oy[i] += rounding * std::max({h, view.height, std::fabs(py[i])});
    if (shape == CoverShape::Triangle && (!(ox[i] < kCornerOff) || !(oy[i] < kCornerOff)))
      return 2;
  }
  off += rounding * std::max({w, h, view.width, view.height});
  if (shape != CoverShape::Triangle && !(off < 1.0f / 256.0f))
    return 2;
  const auto culled = [&](int a, int b, int c) {
    // y down: positive is clockwise on the screen
    const float area = (px[b] - px[a]) * (py[c] - py[a]) - (px[c] - px[a]) * (py[b] - py[a]);
    const bool front = (area > 0.0f) == view.front_clockwise;
    return area == 0.0f || (front ? view.cull_front : view.cull_back);
  };
  if (int(shape) > kCoverQuads) {
    // Each of them a rectangle of its four corners, taken round it, whose sides may lie anywhere: the pixels it is sure to write by the
    // bounds below (its left side at most kIn from a pixel's own, its right one kOut), then all of them together.
    CoverCells cells[kCoverQuadsMost];
    for (int q = 0; q < count / 4; ++q) {
      const float *const x = px + 4 * q, *const y = py + 4 * q;
      const bool across = y[0] == y[1];  // the first side runs across (else down)
      if (across ? !(x[1] == x[2] && y[2] == y[3] && x[3] == x[0]) : !(x[0] == x[1] && y[1] == y[2] && x[2] == x[3] && y[3] == y[0]))
        return 3;
      const float left = std::min(x[0], x[2]), right = std::max(x[0], x[2]), top = std::min(y[0], y[2]), bottom = std::max(y[0], y[2]);
      if (!(right > left) || !(bottom > top))
        return 3;
      if ((view.cull_front || view.cull_back) && (culled(4 * q, 4 * q + 1, 4 * q + 2) || culled(4 * q, 4 * q + 2, 4 * q + 3)))
        return 5;
      // The first pixel whose centre a side is sure to be left of, and the one after the last it is sure to be right of.
      cells[q] = {std::max(int32_t(std::floor(left + off - kIn)) + 1, 0), std::max(int32_t(std::floor(top + off - kIn)) + 1, 0),
                  std::min(int32_t(std::floor(right - off + kOut)), view.target[0]),
                  std::min(int32_t(std::floor(bottom - off + kOut)), view.target[1])};
    }
    return CoverTogether(cells, count / 4, view.target[0], view.target[1]) ? 0 : 4;
  }
  float x0 = px[0], x1 = px[0], y0 = py[0], y1 = py[0];
  for (int i = 1; i < count; ++i) {
    x0 = std::min(x0, px[i]);
    x1 = std::max(x1, px[i]);
    y0 = std::min(y0, py[i]);
    y1 = std::max(y1, py[i]);
  }
  if (!(x1 > x0) || !(y1 > y0))
    return 3;
  uint32_t id[6], seen = 0, first = 0;
  for (int i = 0; i < count && shape != CoverShape::Triangle; ++i) {
    if ((px[i] != x0 && px[i] != x1) || (py[i] != y0 && py[i] != y1))
      return 3;
    id[i] = (px[i] == x1 ? 1u : 0u) | (py[i] == y1 ? 2u : 0u);
    if (shape != CoverShape::Pair && ((seen >> id[i]) & 1u))
      return 3;
    seen |= 1u << id[i];
    if (i == 2)
      first = seen;
  }
  static constexpr uint8_t kTriangles[5][6] = {
      {0, 1, 2, 0, 1, 2}, {0, 1, 2, 0, 2, 3}, {0, 1, 2, 2, 1, 3}, {0, 1, 2, 3, 4, 5}, {0, 1, 2, 0, 1, 2}};
  const uint8_t *const t = kTriangles[int(shape)];
  if (shape == CoverShape::Fan || shape == CoverShape::Strip) {
    // The two corners the triangles do not share face each other.
    if ((id[shape == CoverShape::Fan ? 1 : 0] ^ id[3]) != 3u)
      return 3;
  } else if (shape == CoverShape::Pair) {
    const uint32_t second = 1u << id[3] | 1u << id[4] | 1u << id[5], shared = first & second;
    if ((first | second) != 15u || (shared != 0x9u && shared != 0x6u))  // two opposite corners
      return 3;
    // The diagonal is one line on the GPU too: each of its ends is one vertex, or two made from the same data.
    for (int i = 0; i < 3; ++i)
      for (int k = 3; k < 6; ++k)
        if (id[i] == id[k] && v[i].inputs != v[k].inputs)
          return 3;
  }
  if (shape == CoverShape::Triangle ? !CoverTriangle(px, py, ox, oy, w, h)
                                    : !(x0 + off < kIn) || !(y0 + off < kIn) || !(x1 - off >= w - kOut) || !(y1 - off >= h - kOut))
    return 4;
  if (shape != CoverShape::Rectangle && (view.cull_front || view.cull_back)) {
    for (int k = 0; k < 2; ++k)
      if (culled(t[k * 3], t[k * 3 + 1], t[k * 3 + 2]))
        return 5;
  }
  return 0;
}

// Port 1544 (2026-12-27): whether the alpha test may drop a pixel. Many games leave the test on for passes that write an alpha of 1
// (Beautiful Katamari's depth of field: "greater"); such a test drops nothing, and the draw covers what its corners cover.
// What is known of the alpha a draw writes: from 'lo' to 'hi'; 'lo' above 'hi', nothing.
struct AlphaWritten {
  float lo = 1.0f, hi = 0.0f;
};
// 'color_control' is RB_COLORCONTROL: bits 0-2 the function (1 less, 2 equal, 4 greater than the reference), 3 its enable, 4 alpha to
// coverage, whose samples nobody asks about here. A denormal or a NaN is no number to go by, as in Deko3DAlphaPasses.
inline bool AlphaMayDrop(uint32_t color_control, float reference, AlphaWritten a) {
  if (color_control & 16u)
    return true;
  const uint32_t passes = color_control & 7u;
  if (!(color_control & 8u) || passes == 7u)
    return false;
  const auto plain = [](float v) { return std::isnormal(v) || v == 0.0f; };
  if (!plain(reference) || !plain(a.lo) || !plain(a.hi) || !(a.lo <= a.hi))
    return true;
  const uint32_t can = (a.lo < reference ? 1u : 0u) | (a.lo <= reference && reference <= a.hi ? 2u : 0u) | (a.hi > reference ? 4u : 0u);
  return (can & ~passes) != 0;
}

// Port 1181 (mf2_nx, MasaGratoR, 2026-12-26: its RestoreExchangeLocked): a draw that copies a texture into the target texel by
// texel. mf2_nx knows its game's copy shader by hash and trusts the texture coordinates; here both are read.

// The register an interpolator has in a shader (a vertex shader's export, a pixel shader's input), or -1. Usage 5: TEXCOORD.
inline int InterpolatorRegister(const uint8_t *container, uint32_t usage, uint32_t usage_index) {
  using namespace cover;
  if (!container)
    return -1;
  const uint32_t flags = Be32(container), virtual_size = Be32(container + 4), shader = Be32(container + 0x18);
  if (((flags & 0xFFFFFF00u) != 0x102A1100u && (flags & 0xFFFFFF00u) != 0x102A1000u) || virtual_size > 0x10000 ||
      uint64_t(shader) + 36 > virtual_size)
    return -1;
  const uint32_t count = (Be32(container + shader + 20) >> 5) & 0x1F;
  uint64_t at = uint64_t(shader) + 32;
  if (flags & 1)
    at = uint64_t(shader) + 36 + (uint64_t(Be32(container + shader + 24)) + Be32(container + shader + 28)) * 4;
  if (count > 16 || at + uint64_t(count) * 4 > virtual_size)
    return -1;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t e = Be32(container + at + i * 4);
    if ((e & 15) == usage_index && ((e >> 4) & 15) == usage)
      return int((e >> 8) & 15);
  }
  return -1;
}

// The texture fetch constant a pixel shader copies: it samples that 2D texture at TEXCOORD0 and writes the texel as it is to
// its one colour output, and nothing else. -1: any other shader.
inline int ScanCopyShader(const uint8_t *container) {
  using namespace cover;
  const int coordinate = InterpolatorRegister(container, 5, 0);
  if (coordinate < 0 || (Be32(container) & 1))
    return -1;
  const uint32_t virtual_size = Be32(container + 4), physical_size = Be32(container + 8), shader = Be32(container + 0x18);
  const uint32_t code_at = Be32(container + shader), code_size = Be32(container + shader + 4);
  if (Be32(container + shader + 28) != 1u ||  // its outputs: colour 0 alone
      physical_size > 0x100000 || code_at > physical_size || code_size > physical_size - code_at)
    return -1;
  const uint8_t *const code = container + virtual_size + code_at;
  const uint32_t code_words = code_size / 4;
  int texture = -1;
  uint32_t texel = 0;
  bool written = false, ended = false;
  uint32_t cf_end = code_words;
  for (uint32_t w = 0; w + 3 <= cf_end && !ended; w += 3) {
    const uint32_t d0 = Be32(code + 4 * w), d1 = Be32(code + 4 * (w + 1)), d2 = Be32(code + 4 * (w + 2));
    const uint32_t lo[2] = {d0, (d1 >> 16) | (d2 << 16)}, hi[2] = {d1 & 0xFFFF, d2 >> 16};
    for (int k = 0; k < 2 && !ended; ++k) {
      const uint32_t opcode = (hi[k] >> 12) & 15;
      if (opcode == 0 || opcode == 12)
        continue;
      if (opcode != 1 && opcode != 2)
        return -1;
      ended = opcode == 2;
      const uint32_t address = lo[k] & 0xFFF, count = (lo[k] >> 12) & 7;
      uint32_t sequence = (lo[k] >> 16) & 0xFFF;
      if (count && (address == 0 || uint64_t(address + count) * 3 > code_words))
        return -1;
      if (count)
        cf_end = std::min(cf_end, address * 3);
      for (uint32_t i = 0; i < count; ++i, sequence >>= 2) {
        uint32_t in[3];
        for (int d = 0; d < 3; ++d)
          in[d] = Be32(code + 4 * ((address + i) * 3 + uint32_t(d)));
        if (sequence & 1) {
          // tfetch2D of (x, y) of the coordinate, normalised, all four components in place; no offset, gradient, register
          // level or bias, no predicate (its filters are the same at one texel a pixel). Port 1533: the filter kernel's field is 0 in
          // every fetch the XDK's compiler writes, not only 7 ("the fetch constant's"): with 7 alone asked for no game's copy was seen.
          if (texture >= 0 || (in[0] & 31) != 1 || ((in[0] >> 5) & 63) != uint32_t(coordinate) || ((in[0] >> 11) & 1) ||
              ((in[0] >> 18) & 1) || ((in[0] >> 25) & 1) || ((in[0] >> 26) & 15) != 4u || (in[1] & 0xFFF) != 0x688u ||
              (((in[1] >> 21) & 7) != 7u && ((in[1] >> 21) & 7) != 0u) || ((in[1] >> 29) & 1) || (in[1] >> 31) || (in[2] & 1) || ((in[2] >> 2) & 0x7F) ||
              ((in[2] >> 14) & 3) != 1u || ((in[2] >> 16) & 0x7FFF))
            return -1;
          texture = int((in[0] >> 20) & 31);
          texel = (in[0] >> 12) & 63;
          continue;
        }
        const Alu alu(in);
        // mov oC0, texel (a max or a min of it with itself), and a scalar half that does nothing.
        const bool nothing = !alu.exports() && alu.vector_mask() == 0 && alu.scalar_mask() == 0;
        if (alu.predicated() || alu.relative() || alu.scalar_op() != kRetainPrev)
          return -1;
        if (nothing && (alu.vector_op() == kMax || alu.vector_op() == kAdd))
          continue;
        if (written || texture < 0 || !alu.exports() || alu.vector_dest() != 0 || alu.vector_mask() != 15 || alu.scalar_mask() ||
            alu.vector_saturate() || (alu.vector_op() != kMax && alu.vector_op() != kMin))
          return -1;
        for (int s = 0; s < 2; ++s)
          if (!alu.temp(s) || alu.reg(s) != texel || alu.swizzle(s) || alu.negate(s))
            return -1;
        written = true;
      }
    }
  }
  return written ? texture : -1;
}

// What a shader's record keeps of the two.
inline void ScanRestoreShader(const uint8_t *container, bool pixel, std::shared_ptr<const PositionProgram> &texcoord0,
                              int8_t &copies_fetch) {
  if (pixel)
    copies_fetch = int8_t(ScanCopyShader(container));
  else if (const int r = InterpolatorRegister(container, 5, 0); r >= 0)
    texcoord0 = ScanPositionProgram(container, uint32_t(r));
}

// The draw (CoverRefusal answered 0 for it) samples a texture of the target's size at 'uv' of its vertices: whether every
// pixel gets the texel under it. 1/2048 of a texel is allowed at a corner, 3/2048 at a rectangle's fourth: under half of the
// 1/256 a filter's weights are made of, so they round to the texel alone (port 1535; 1181 allowed twice that).
inline bool CopiesTexelForTexel(CoverShape shape, const CoverVertex *v, const CoverValue (*uv)[4], const CoverView &view) {
  const int count = CoverCorners(shape);
  for (int i = 0; i < count; ++i) {
    float px, py, sx, sy;
    CoverHostPixel(v[i].p, view, px, py, sx, sy);
    const float w = float(view.target[0]), h = float(view.target[1]);
    const float x = std::fabs(uv[i][0].v * w - px) + uv[i][0].err * w, y = std::fabs(uv[i][1].v * h - py) + uv[i][1].err * h;
    if (!(x <= 1.0f / 2048.0f) || !(y <= 1.0f / 2048.0f))
      return false;
  }
  return true;
}

}  // namespace renut::gpu

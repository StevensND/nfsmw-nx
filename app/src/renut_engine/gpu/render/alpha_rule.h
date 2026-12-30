// Port 1547 (2026-12-27, renut_alpha_proof): between which two numbers the alpha of a draw's pixels lies. Many games leave the alpha test on
// ("greater than 0") for everything they draw, blended and with depth writes. A pixel shader that may discard has its depth and stencil
// tested after it, so every hidden pixel is shaded first, and it hides nothing from the GPU's coarse depth. Where no pixel of the draw can
// fail the test, the pipeline is the one without it, and the hidden pixels are never shaded.
//
// Read from the microcode of both shaders, for any game: which instructions the pixel shader's alpha needs, which interpolators, and
// what the vertex shader's outputs behind those need (component by component). Run with intervals (unseen_rule.h's): constants as they
// are, a vertex element between the least and the greatest value of its buffer, a texture's alpha between its least and greatest texel.
// Port 1212 does the same for an alpha that is a constant alone. Pure: tools/tests/alpha_rule_test.cpp.
#pragma once

#include <deque>

#include "unseen_rule.h"

namespace renut::gpu {

// A shader whose control flow is a straight line, as its record keeps it.
struct StraightShader {
  struct Link {
    uint8_t usage, usage_index, reg;
    bool centre;  // a pixel shader's: sampled at the pixel's centre under MSAA too, which may lie outside the triangle
  };
  std::vector<PositionProgram::Instruction> code;  // a fetch with usage 255: not one whose values are known
  std::vector<PositionProgram::Literal> literals;
  std::vector<Link> links;
  static constexpr size_t kMax = 160;
};

// Its instructions, or null: control flow other than a straight line, a register written by a computed index, or (a pixel shader) one that
// can discard by itself or writes its own depth. What only the alpha must not need (a predicate, an operation not run) is refused later.
inline std::shared_ptr<const StraightShader> ScanStraightShader(const uint8_t *container) {
  using namespace cover;
  if (!container)
    return nullptr;
  const uint32_t flags = Be32(container), virtual_size = Be32(container + 4), physical_size = Be32(container + 8),
                 shader = Be32(container + 0x18);
  if (((flags & 0xFFFFFF00u) != 0x102A1100u && (flags & 0xFFFFFF00u) != 0x102A1000u) || virtual_size > 0x10000 ||
      physical_size > 0x100000 || uint64_t(shader) + 36 > virtual_size)
    return nullptr;
  const bool pixel = !(flags & 1);
  auto out = std::make_shared<StraightShader>();
  if (!pixel) {
    bool sizes = false;
    if (!ReadVertexCode(container, out->code, sizes))
      return nullptr;
  } else {
    const uint32_t code_at = Be32(container + shader), code_size = Be32(container + shader + 4);
    if (code_at > physical_size || code_size > physical_size - code_at)
      return nullptr;
    const uint8_t *const code = container + virtual_size + code_at;
    const uint32_t code_words = code_size / 4;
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
            if ((in.w[0] >> 18) & 1)
              return nullptr;  // any register
            in.fetch = true;
            // A sample of a texture (not its weights, gradients or size), no predicate, the fetch constant's filter: from anywhere and at any
            // level, its value lies between the texture's least and greatest.
            if ((in.w[0] & 31) != 1 || (in.w[1] >> 31) || (((in.w[1] >> 21) & 7) != 7u && ((in.w[1] >> 21) & 7) != 0u))
              in.usage = 255;
          } else {
            const Alu alu(in.w);
            const uint32_t vop = alu.vector_op(), sop = alu.scalar_op();
            // The kills, with the predicate setters and the address register's between them (as ScanPixelProgram).
            if ((vop >= 20 && vop <= 27) || vop == 29 || (sop >= 27 && sop <= 41 && sop != 40) || sop == 23 || sop == 24)
              return nullptr;
            if (!alu.exports() && ((alu.vector_dest_relative() && alu.vector_mask()) || (alu.scalar_dest_relative() && alu.scalar_mask())))
              return nullptr;
            if (alu.exports() && alu.vector_dest() > 3)  // (61: the depth)
              return nullptr;
          }
          out->code.push_back(in);
          if (out->code.size() > StraightShader::kMax)
            return nullptr;
        }
      }
    }
    if (!ended)
      return nullptr;
  }
  if (out->code.empty() || out->code.size() > StraightShader::kMax || !ReadLiterals(container, pixel ? 256 : 0, out->literals))
    return nullptr;
  // The interpolators: a vertex shader's exports, a pixel shader's input registers (InterpolatorRegister).
  const uint32_t count = (Be32(container + shader + 20) >> 5) & 0x1F;
  uint64_t at = uint64_t(shader) + (pixel ? 32 : 36);
  if (!pixel)
    at += (uint64_t(Be32(container + shader + 24)) + Be32(container + shader + 28)) * 4;
  if (count > 16 || at + uint64_t(count) * 4 > virtual_size)
    return nullptr;
  // Which of them the GPU samples at a centroid: the shader's own two registers, as the translator reads them (XenosRecomp,
  // sc_sample_cntl in bits 2-3 of the header's word 3, the pattern in the high half of the pixel shader's word 6).
  const uint32_t control = (Be32(container + 12) >> 2) & 3, pattern = Be32(container + shader + 24) >> 16;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t e = Be32(container + at + i * 4), reg = (e >> 8) & 15;
    const bool centroid = control == 0 || (control == 2 && !((pattern >> reg) & 1));
    out->links.push_back({uint8_t((e >> 4) & 15), uint8_t(e & 15), uint8_t(reg), !centroid});
  }
  return out;
}

// Port 1732 (2026-12-27): what else than the textures a slice reads, component by component: the game's constants (a shader's own are none)
// and the draw's elements. While these stand its answer does, whatever moves beside them.
struct AlphaReads {
  struct Constant {
    uint8_t reg, components;
  };
  struct Element {
    uint8_t usage, usage_index, components;  // (components: of the element as fetched, before the fetch's own swizzle; 0: read, but nothing of it)
  };
  std::vector<Constant> constants;
  std::vector<Element> elements;
  void TakeConstant(uint32_t reg, uint32_t components) {
    for (Constant &c : constants)
      if (c.reg == reg) {
        c.components |= uint8_t(components);
        return;
      }
    constants.push_back({uint8_t(reg), uint8_t(components)});
  }
  void TakeElement(uint8_t usage, uint8_t usage_index, uint32_t components) {
    for (Element &e : elements)
      if (e.usage == usage && e.usage_index == usage_index) {
        e.components |= uint8_t(components);
        return;
      }
    elements.push_back({usage, usage_index, uint8_t(components)});
  }
};

namespace alpha {

using Code = std::vector<PositionProgram::Instruction>;

// Keeps the instructions of 'all' that the components 'want' of its exports 0-15 need, in order. 'need' becomes the registers' components
// read before anything wrote them, 'reads' what they read beside registers. False: one of them is an operation not run, predicated,
// relative, or a fetch not known.
inline bool Slice(const Code &all, uint8_t want[16], Code &kept, uint8_t need[64], AlphaReads &reads) {
  using namespace cover;
  std::fill(need, need + 64, uint8_t(0));
  bool previous = false;  // the scalar unit's last result
  const auto swizzled = [](const Alu &alu, int src, uint32_t components) {
    uint32_t m = 0;
    for (uint32_t i = 0; i < 4; ++i)
      if ((components >> i) & 1)
        m |= 1u << (((alu.swizzle(src) >> (2 * i)) + i) & 3);
    return uint8_t(m);
  };
  for (size_t i = all.size(); i-- > 0;) {
    const PositionProgram::Instruction &in = all[i];
    if (in.fetch) {
      uint8_t &dst = need[(in.w[0] >> 12) & 63];
      uint32_t written = 0;
      for (uint32_t c = 0; c < 4; ++c)
        written |= uint32_t(((in.w[1] >> (3 * c)) & 7) != 7) << c;
      if (!(dst & written))
        continue;
      if (in.usage == 255)
        return false;
      uint32_t components = 0;
      for (uint32_t c = 0; c < 4; ++c)
        if (const uint32_t s = (in.w[1] >> (3 * c)) & 7; ((dst & written) >> c & 1) && s < 4)
          components |= 1u << s;
      reads.TakeElement(in.usage, in.usage_index, components);
      dst &= uint8_t(~written);  // (where it reads does not matter: any of its values lies in the interval)
      kept.push_back(in);
      continue;
    }
    const Alu alu(in.w);
    uint8_t nothing = 0;
    uint8_t &vd = !alu.exports() ? need[alu.vector_dest()] : alu.vector_dest() < 16 ? want[alu.vector_dest()] : nothing;
    uint8_t &sd = alu.exports() ? vd : need[alu.scalar_dest()];
    const uint32_t vector = vd & alu.vector_writes(), scalar = sd & alu.scalar_writes(), fixed = vd & (alu.ones() | alu.zeros());
    const bool scalar_runs = scalar || (previous && alu.scalar_op() != kRetainPrev);
    if (!vector && !scalar_runs && !fixed)
      continue;
    if (alu.predicated() || alu.relative())
      return false;
    // The two halves read before either writes.
    vd &= uint8_t(~(alu.vector_writes() | alu.ones() | alu.zeros()));
    sd &= uint8_t(~alu.scalar_writes());
    if (vector) {
      const uint32_t op = alu.vector_op();
      const int operands = VectorOperands(op);
      if (!operands)
        return false;
      const uint32_t read = op == kDp4 ? 15u : op == kDp3 ? 7u : op == kDp2Add ? 3u : vector;
      for (int s = 0; s < operands; ++s) {
        const uint8_t components = swizzled(alu, s, op == kDp2Add && s == 2 ? 1u : read);
        if (alu.temp(s))
          need[alu.reg(s) & 63] |= components;
        else
          reads.TakeConstant(alu.reg(s), components);
      }
    }
    if (scalar_runs) {
      const uint32_t op = alu.scalar_op();
      if (!ScalarKnown(op))
        return false;
      if (ScalarUsesConstant(op)) {
        need[(op & 1) | (alu.temp(2) ? 2u : 0u) | (alu.swizzle(2) & 0x3C)] |= uint8_t(1u << (alu.swizzle(2) & 3));
        reads.TakeConstant(alu.reg(2), swizzled(alu, 2, 8u));
      } else if (op != kRetainPrev) {
        if (alu.temp(2))
          need[alu.reg(2) & 63] |= swizzled(alu, 2, 9u);
        else
          reads.TakeConstant(alu.reg(2), swizzled(alu, 2, 9u));
      }
      previous = ScalarReadsPrevious(op);
    }
    kept.push_back(in);
  }
  std::reverse(kept.begin(), kept.end());
  return !previous;
}

// One more than the highest register the instructions name, in either half, needed or not: RunParts reads and writes no other.
inline uint32_t RegistersOf(const Code &code) {
  using namespace cover;
  uint32_t top = 0;
  for (const PositionProgram::Instruction &in : code) {
    if (in.fetch) {
      top = std::max(top, (in.w[0] >> 12) & 63);
      continue;
    }
    const Alu alu(in.w);
    for (int s = 0; s < 3; ++s)
      if (alu.temp(s))
        top = std::max(top, alu.reg(s) & 63);
    if (ScalarUsesConstant(alu.scalar_op()))
      top = std::max(top, (alu.scalar_op() & 1) | (alu.temp(2) ? 2u : 0u) | (alu.swizzle(2) & 0x3C));
    if (!alu.exports())
      top = std::max({top, alu.vector_dest(), alu.scalar_dest()});
  }
  return top + 1;
}

// What reaches a pixel of a value that lies between a.lo and a.hi at the vertices, or in the texels: the plane through the vertices and
// the filter's weights round; 1/128 of the greatest is more than both. A value that is not the same everywhere ('soft') may also lie a
// little outside where a triangle is a sliver: a quarter of what lies between.
inline Part Reaching(const Part &a) {
  if (!a.finite())
    return unseen::Nothing(a.soft);
  const float most = std::max(std::fabs(a.lo), std::fabs(a.hi)), e = most * 0.0078125f + (a.soft ? (a.hi - a.lo) * 0.25f : 0.0f);
  return {a.lo - e, a.hi + e, a.soft, -1};
}

}  // namespace alpha

// What a pair of shaders needs to know of a draw.
struct AlphaPlan {
  enum Why : uint8_t { kFine, kPixelShader, kVertexShader, kInput, kOperation };
  Why why = kPixelShader;
  struct Input {
    uint8_t reg, exported, components;  // the pixel shader's register, the vertex shader's export
    bool centre;
  };
  std::shared_ptr<const StraightShader> vs, ps;
  alpha::Code vertex, pixel;
  std::vector<Input> inputs;
  uint32_t textures = 0;  // the fetch constants the alpha samples
  bool elements = false;  // it needs the vertices
  AlphaReads vertex_reads, pixel_reads;  // port 1732 (a pixel shader's elements: none)
  uint32_t registers = 64;  // of either program: how many are told to be unknown before it runs
};

inline AlphaPlan MakeAlphaPlan(std::shared_ptr<const StraightShader> vs, std::shared_ptr<const StraightShader> ps) {
  AlphaPlan p;
  if (!ps)
    return p;
  uint8_t want[16] = {8}, need[64];  // colour 0's alpha
  const auto refuse = [&](AlphaPlan::Why why) -> AlphaPlan {
    AlphaPlan none;
    none.why = why;
    return none;
  };
  if (!alpha::Slice(ps->code, want, p.pixel, need, p.pixel_reads) || want[0])
    return refuse(AlphaPlan::kOperation);
  p.pixel_reads.elements.clear();  // (its fetches are the textures')
  for (const PositionProgram::Instruction &in : p.pixel)
    if (in.fetch)
      p.textures |= 1u << ((in.w[0] >> 20) & 31);
  std::fill(want, want + 16, uint8_t(0));
  for (uint32_t r = 0; r < 64; ++r) {
    if (!need[r])
      continue;
    const StraightShader::Link *in = nullptr, *from = nullptr;
    for (const StraightShader::Link &l : ps->links)
      if (l.reg == r)
        in = &l;
    if (!in)
      return refuse(AlphaPlan::kInput);
    if (!vs)
      return refuse(AlphaPlan::kVertexShader);
    for (const StraightShader::Link &l : vs->links)
      if (l.usage == in->usage && l.usage_index == in->usage_index)
        from = &l;
    if (!from)
      return refuse(AlphaPlan::kInput);
    p.inputs.push_back({uint8_t(r), from->reg, need[r], in->centre});
    want[from->reg] |= need[r];
  }
  if (!p.inputs.empty()) {
    if (!alpha::Slice(vs->code, want, p.vertex, need, p.vertex_reads))
      return refuse(AlphaPlan::kOperation);
    for (uint8_t w : want)
      if (w)
        return refuse(AlphaPlan::kInput);
    for (uint8_t n : need)
      if (n)
        return refuse(AlphaPlan::kInput);  // the vertex's number, or a register nobody wrote
    for (const PositionProgram::Instruction &in : p.vertex)
      p.elements |= in.fetch;
  }
  // What a shader defines itself is read before the game's constant of that number (RunParts).
  const auto own = [](AlphaReads &reads, const StraightShader &shader) {
    std::erase_if(reads.constants, [&](const AlphaReads::Constant &c) {
      return std::any_of(shader.literals.begin(), shader.literals.end(), [&](const PositionProgram::Literal &l) { return l.reg == c.reg; });
    });
  };
  own(p.pixel_reads, *ps);
  if (vs)
    own(p.vertex_reads, *vs);
  p.registers = std::max(alpha::RegistersOf(p.pixel), alpha::RegistersOf(p.vertex));
  for (const AlphaPlan::Input &in : p.inputs)
    p.registers = std::max(p.registers, in.reg + 1u);
  p.vs = std::move(vs);
  p.ps = std::move(ps);
  p.why = AlphaPlan::kFine;
  return p;
}

// The alpha the pixel shader writes, for a plan that is fine. 'vertex_constant' and 'pixel_constant' as EvalPosition's 'constant';
// 'element(usage, usage_index, AlphaWritten out[4])' the least and greatest of a declared element's components over the draw's vertices,
// 'texel(slot, AlphaWritten &w)' of the texture's fourth component as the shader gets it; false: not known. 'multisampled': the target has
// more than one sample a pixel. {1, 0}: nothing is known of it.
template <typename VertexConstant, typename PixelConstant, typename Element, typename Texel>
AlphaWritten AlphaOf(const AlphaPlan &p, bool multisampled, VertexConstant &&vertex_constant, PixelConstant &&pixel_constant,
                     Element &&element, Texel &&texel) {
  if (p.why != AlphaPlan::kFine)
    return {};
  union Registers {  // (4 KB that nothing else writes first)
    Part r[64][4];
    Registers() {}
  } file;
  Part(&r)[64][4] = file.r;
  Part exports[17][4];
#if defined(RENUT_ALPHA_RULE_TEST)  // (a register read past the plan's count: a number, and a wrong one)
  std::fill(&r[0][0], &r[0][0] + 256, Part{0.5f, 0.5f, false, -1});
#endif
  const auto clear = [&] { std::fill(&r[0][0], &r[0][0] + 4 * std::min(p.registers, 64u), unseen::Nothing(true)); };
  const auto known = [](const AlphaWritten &w) {
    return w.lo <= w.hi && std::isfinite(w.lo) && std::isfinite(w.hi) ? Part{w.lo, w.hi, w.lo != w.hi, -1} : unseen::Nothing(true);
  };
  // Both shaders through one copy of RunParts (15 KB of code each).
  Part out[4], others[4];
  bool pixel = false;
  const auto constant = [&](uint32_t reg, float f[4]) { return pixel ? pixel_constant(reg, f) : vertex_constant(reg, f); };
  const auto exported = [&](uint32_t reg) { return !pixel ? exports[std::min(reg, 16u)] : reg ? others : out; };
  const auto fetch = [&](const PositionProgram::Instruction &in) {
    Part value[4] = {unseen::Nothing(true), unseen::Nothing(true), unseen::Nothing(true), unseen::Nothing(true)};
    AlphaWritten w[4];
    if (pixel) {
      if (texel((in.w[0] >> 20) & 31, w[3]))
        value[3] = alpha::Reaching({w[3].lo, w[3].hi, false, -1});
    } else if (element(uint32_t(in.usage), uint32_t(in.usage_index), w)) {
      std::transform(w, w + 4, value, known);
    } else {
      return false;
    }
    FetchInto(in, value, r);
    return true;
  };
  if (!p.vertex.empty()) {
    clear();
    if (!RunParts(p.vertex, p.vs->literals, r, constant, fetch, exported))
      return {};
  }
  clear();
  for (const AlphaPlan::Input &in : p.inputs)
    for (uint32_t c = 0; c < 4; ++c)
      if ((in.components >> c) & 1) {
        const Part &v = exports[in.exported][c];
        r[in.reg][c] = in.centre && multisampled && v.soft ? unseen::Nothing(true) : alpha::Reaching(v);
      }
  pixel = true;
  if (!RunParts(p.pixel, p.ps->literals, r, constant, fetch, exported) || !out[3].finite())
    return {};
  return {out[3].lo, out[3].hi};
}

// Port 1732 (2026-12-27, renut_alpha_proof_kept): the answers AlphaOf gave, kept. A scene asks for the same draws again in every frame, and
// AlphaOf runs two programs over intervals for each (~5 us on the console, 92 a frame in Beautiful Katamari's hub). It is a function of the
// pair of shaders and of a few numbers: the samples a pixel has, the textures' least and greatest alpha, those of the vertex elements'
// components the alpha needs, and the constants' components it reads. All of them are compared by their bits, so a kept answer is the one
// that would be worked out: nothing says "nothing changed" on anybody's word. The alpha test's function and reference are asked behind it.
//
// A draw whose numbers are new in every frame would pay each time and keep nothing: AlphaTries. Single threaded.
struct AlphaTries {  // of a pair of shaders: the answers it may still have worked out; one more every kFrames frames, and the ones used again back
  static constexpr uint32_t kMost = 64, kFrames = 4;
  uint32_t left = kMost, since = 0;
  bool Take(uint32_t frame) {
    if (const uint32_t more = (frame - since) / kFrames) {
      left = std::min(kMost, left + std::min(more, kMost));
      since = frame;
    }
    if (!left)
      return false;
    --left;
    return true;
  }
  void Back() { left = std::min(kMost, left + 1); }
};

class AlphaMemo {
 public:
  static constexpr uint32_t kWords = 48, kConstants = 24, kElements = 6;  // of one answer; a pair that reads more is refused
  static constexpr uint32_t kAsks = 1024, kAnswers = 1024, kWays = 8;     // (asks: all are forgotten together when there are more)
  enum class Said : uint8_t { kKnown, kShader, kPair, kTexture, kTexels, kVertices, kLater, kWaits };
  struct Constant {
    uint8_t reg, components;
    bool pixel;
  };
  struct Element {
    uint64_t type = 0;                                         // the caller's
    uint8_t usage = 0, usage_index = 0, components = 0, stream = 255;  // (stream: the caller's)
  };
  // A pair of shaders and a vertex declaration: what its answers depend on.
  struct alignas(64) Ask {
    uint64_t vs = 0, ps = 0;
    const void *entry = nullptr;
    uint32_t declaration = 0, textures = 0;
    uint64_t serial = 0;  // never the same for two
    Said refused = Said::kKnown;
    uint8_t constants = 0, elements = 0;
    AlphaTries tries;
    Element element[kElements];
    Constant constant[kConstants];
  };
  uint64_t kept = 0, made = 0, waited = 0, full = 0, asks = 0;  // counts

  AlphaMemo() : answers_(new Answer[kAnswers]) {}

  // The ask of the shaders whose containers have these hashes, 'entry' what else of the pixel shader's record counts. 'make(Ask &)' fills a
  // new one in (Describe, and the elements' types and streams). It stands until the next call. (A table with as many places again as asks,
  // looked through from the hash on: a scene's pairs never put each other out, which would make a plan again at every draw.)
  template <typename Make>
  Ask &AskOf(uint64_t vs, uint64_t ps, const void *entry, uint32_t declaration, Make &&make) {
    const uint64_t h = Mixed(Mixed(vs, declaration), ps);
    const uint32_t tag = uint32_t(h) | 1;  // (0: empty)
    size_t place = size_t(h >> 53);
    static_assert(kPlaces == 1u << 11 && kPlaces >= 2 * kAsks);
    for (; places_[place].tag; place = (place + 1) % kPlaces) {
      if (places_[place].tag != tag)
        continue;
      Ask &a = *places_[place].ask;
      if (a.vs == vs && a.ps == ps && a.declaration == declaration && a.entry == entry)
        return a;
    }
    if (asks_.size() >= kAsks) {
      asks_.clear();
      std::fill(std::begin(places_), std::end(places_), Place{});
      place = size_t(h >> 53);
    }
    Ask &a = asks_.emplace_back();
    places_[place] = {tag, &a};
    a.vs = vs, a.ps = ps, a.entry = entry, a.declaration = declaration;
    a.serial = ++asks;
    make(a);
    return a;
  }

  // What an ask takes from its plan.
  static void Describe(Ask &a, const AlphaPlan &p) {
    if (p.why != AlphaPlan::kFine) {
      a.refused = Said::kPair;
      return;
    }
    uint32_t words = 1 + 2 * uint32_t(std::popcount(p.textures));
    if (p.vertex_reads.elements.size() > kElements || p.vertex_reads.constants.size() + p.pixel_reads.constants.size() > kConstants) {
      a.refused = Said::kPair;
      return;
    }
    a.textures = p.textures;
    for (const AlphaReads::Element &e : p.vertex_reads.elements) {
      Element &to = a.element[a.elements++];
      to.usage = e.usage, to.usage_index = e.usage_index, to.components = e.components;
      words += 2 * uint32_t(std::popcount(e.components));
    }
    for (const bool pixel : {false, true})
      for (const AlphaReads::Constant &c : (pixel ? p.pixel_reads : p.vertex_reads).constants) {
        a.constant[a.constants++] = {c.reg, c.components, pixel};
        words += uint32_t(std::popcount(c.components));
      }
    if (words > kWords)
      a.refused = Said::kPair;
  }

  // The alpha of a draw's pixels, kept or worked out. 'zero_drops': an alpha of 0 fails its test. 'texel(slot, AlphaWritten &)' as AlphaOf's;
  // 'vertices(const Element &, AlphaWritten out[4], bool &later)' the element's bounds, false: not known (or later in the frame's); 'reg(pixel,
  // number)' a constant's sixteen bytes; 'run(AlphaWritten &)' works the answer out of the same state, and says kKnown or why not.
  // 'moves': set where the answer hangs on vertices or constants.
  template <typename Texel, typename Vertices, typename Register, typename Run>
  Said Of(Ask &a, bool multisampled, bool zero_drops, uint32_t frame, Texel &&texel, Vertices &&vertices, Register &&reg, Run &&run,
          AlphaWritten &out, bool &moves) {
    if (a.refused != Said::kKnown)
      return a.refused;
    alignas(8) uint32_t key[kWords + 1];
    uint32_t n = 0;
    key[n++] = multisampled;
    for (uint32_t bits = a.textures; bits; bits &= bits - 1) {
      AlphaWritten w;
      if (!texel(uint32_t(std::countr_zero(bits)), w))
        return Said::kTexture;
      if (w.lo == 0.0f && zero_drops)
        return Said::kTexels;
      key[n++] = std::bit_cast<uint32_t>(w.lo);
      key[n++] = std::bit_cast<uint32_t>(w.hi);
    }
    moves = true;
    for (uint32_t i = 0; i < a.elements; ++i) {
      AlphaWritten w[4];
      bool later = false;
      if (!vertices(a.element[i], w, later))
        return later ? Said::kLater : Said::kVertices;
      for (uint32_t bits = a.element[i].components; bits; bits &= bits - 1) {
        const AlphaWritten &c = w[std::countr_zero(bits)];
        key[n++] = std::bit_cast<uint32_t>(c.lo);
        key[n++] = std::bit_cast<uint32_t>(c.hi);
      }
    }
    for (uint32_t i = 0; i < a.constants; ++i) {
      const Constant &c = a.constant[i];
      const uint8_t *const at = reg(c.pixel, uint32_t(c.reg));
      for (uint32_t bits = c.components; bits; bits &= bits - 1)
        std::memcpy(&key[n++], at + 4 * std::countr_zero(bits), 4);
    }
    if (n & 1)
      key[n++] = 0;
    uint64_t h = a.serial;
    for (uint32_t i = 0; i < n; i += 2)
      h = Mixed(h, Pair(key + i));
    const size_t set = size_t(h >> 57) * kWays;
    static_assert(kAnswers == kWays << 7);
    const uint32_t tag = uint32_t(h) | 1;  // (0: empty)
    for (size_t place = set; place < set + kWays; ++place) {
      if (tags_[place] != tag)
        continue;
      Answer &e = answers_[place];
      uint64_t differ = e.ask ^ a.serial;
      for (uint32_t i = 0; i < n; i += 2)
        differ |= Pair(key + i) ^ Pair(e.key + i);
      if (differ)
        continue;
      ++kept;
      if (e.used != frame)
        e.used = frame;
      if (!e.again) {
        e.again = true;
        a.tries.Back();
      }
      out = e.w;
      return Said::kKnown;
    }
    if (!a.tries.Take(frame)) {
      ++waited;
      return Said::kWaits;
    }
    ++made;
    if (const Said said = run(out); said != Said::kKnown) {
      a.tries.Back();
      return said;
    }
    // Over an empty place, else over one that neither this frame nor the last has used: the longest unused of those that were never used
    // again, else of all. Where there is none it is not kept: more answers than places would put each other out in every frame.
    size_t to = kAnswers;
    uint64_t least = UINT64_MAX;
    for (size_t place = set; place < set + kWays; ++place) {
      const Answer &e = answers_[place];
      const uint32_t idle = frame - e.used;
      if (tags_[place] && idle < 2)
        continue;
      const uint64_t worth = !tags_[place] ? 0 : (uint64_t(e.again) << 32 | uint32_t(~idle)) + 1;
      if (worth < least)
        least = worth, to = place;
    }
    if (to == kAnswers) {
      ++full;
      return Said::kKnown;
    }
    Answer &e = answers_[to];
    tags_[to] = tag;
    e.ask = a.serial;
    e.used = frame;
    e.again = false;
    e.w = out;
    std::copy(key, key + n, e.key);
    return Said::kKnown;
  }

 private:
  struct alignas(64) Answer {
    uint64_t ask = 0;  // its ask's serial, which says how many words there are
    uint32_t used = 0;
    bool again = false;  // used a second time
    AlphaWritten w;
    uint32_t key[kWords] = {};
  };
  static uint64_t Pair(const uint32_t *p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
  }
  static uint64_t Mixed(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    return h ^ h >> 32;
  }
  static constexpr uint32_t kPlaces = 2048;
  struct Place {
    uint32_t tag = 0;
    Ask *ask = nullptr;
  };
  std::deque<Ask> asks_;  // (they stay where they are)
  std::unique_ptr<Answer[]> answers_;
  alignas(64) uint32_t tags_[kAnswers] = {};  // of the answers' keys, a set's together: an answer is four lines
  alignas(64) Place places_[kPlaces];
};

// The least and the greatest alpha of texels as the host's image stores them, in 255ths; of 'bytes' bytes of whole blocks or texels.
struct AlphaRange {
  uint8_t lo = 255, hi = 0;
  bool any() const { return lo <= hi; }
  void Take(uint32_t a, uint32_t b) {
    lo = uint8_t(std::min<uint32_t>(lo, a));
    hi = uint8_t(std::max<uint32_t>(hi, b));
  }
};
enum class AlphaStore : uint8_t { kNone, kLast8, kBc1, kBc2, kBc3 };  // kLast8: the last of a texel's four bytes

inline void AlphaOfRow(AlphaStore store, const uint8_t *row, size_t bytes, AlphaRange &range) {
  const auto word = [](const uint8_t *p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
  };
  constexpr uint64_t kThird = 0x249249249249ull;  // bit 0 of each of sixteen 3-bit indices
  switch (store) {
  case AlphaStore::kLast8: {
    uint32_t least = 0xFFFFFFFFu, most = 0;
    for (size_t i = 0; i + 4 <= bytes; i += 4) {
      uint32_t v;
      std::memcpy(&v, row + i, 4);
      least = std::min(least, v);  // (the last byte is the highest: it decides)
      most = std::max(most, v);
    }
    if (bytes >= 4)
      range.Take(least >> 24, most >> 24);
    break;
  }
  case AlphaStore::kBc1:  // 0 where the block has three colours and one of its indices is 3
    for (size_t i = 0; i + 8 <= bytes; i += 8) {
      const uint64_t b = word(row + i);
      const uint32_t c0 = uint32_t(b & 0xFFFF), c1 = uint32_t(b >> 16) & 0xFFFF, index = uint32_t(b >> 32);
      if (c0 <= c1 && (index & (index >> 1) & 0x55555555u))
        range.Take(0, 255);
      else
        range.Take(255, 255);
    }
    break;
  case AlphaStore::kBc2:
    for (size_t i = 0; i + 16 <= bytes; i += 16) {
      const uint64_t b = word(row + i);
      if (b == ~0ull) {
        range.Take(255, 255);
        continue;
      }
      for (uint32_t k = 0; k < 64; k += 4) {
        const uint32_t a = uint32_t((b >> k) & 15) * 17;
        range.Take(a, a);
      }
    }
    break;
  case AlphaStore::kBc3:
    for (size_t i = 0; i + 16 <= bytes; i += 16) {
      const uint64_t b = word(row + i), index = b >> 16;
      const uint32_t a0 = uint32_t(b & 255), a1 = uint32_t(b >> 8) & 255;
      range.Take(std::min(a0, a1), std::max(a0, a1));
      if (a0 <= a1) {  // six values: index 6 is 0 and index 7 is 255
        if ((index >> 2) & (index >> 1) & ~index & kThird)
          range.Take(0, 0);
        if ((index >> 2) & (index >> 1) & index & kThird)
          range.Take(255, 255);
      }
    }
    break;
  case AlphaStore::kNone:
    range.Take(0, 255);
    break;
  }
}

// The least and the greatest of a declared vertex element's components over 'count' vertices, as the vertex shader gets them: 'words'
// 32-bit floats, or (0) an 8_8_8_8 (four bytes, the first in the low bits of the swapped word), then the declaration's swizzle.
// False: a component of another kind; one that is no finite number is told as not known.
inline bool ElementBounds(const uint8_t *data, size_t count, uint32_t stride, uint32_t offset, uint32_t words, bool is_signed,
                          bool is_integer, const uint8_t swizzle[4], AlphaWritten out[4]) {
  if (!data || !count || words > 4 || uint64_t(offset) + 4 * std::max(words, 1u) > stride)
    return false;
  float lo[4], hi[4];
  data += offset;
  if (!words) {
    int least[4] = {255, 255, 255, 255}, most[4] = {-128, -128, -128, -128};
    for (size_t i = 0; i < count; ++i, data += stride)
      for (int b = 0; b < 4; ++b) {
        const int v = is_signed ? int(int8_t(data[3 - b])) : int(data[3 - b]);
        least[b] = std::min(least[b], v);
        most[b] = std::max(most[b], v);
      }
    const auto value = [&](int v) {
      return is_integer ? float(v) : is_signed ? std::max(float(v) / 127.0f, -1.0f) : float(v) / 255.0f;
    };
    for (int b = 0; b < 4; ++b)
      lo[b] = value(least[b]), hi[b] = value(most[b]);
  } else {
    bool finite[4] = {true, true, true, true};
    std::fill(lo, lo + 4, std::numeric_limits<float>::infinity());
    std::fill(hi, hi + 4, -std::numeric_limits<float>::infinity());
    for (size_t i = 0; i < count; ++i, data += stride)
      for (uint32_t k = 0; k < words; ++k) {
        const float v = std::bit_cast<float>(cover::Be32(data + 4 * k));
        finite[k] &= std::isfinite(v);
        lo[k] = v < lo[k] ? v : lo[k];
        hi[k] = v > hi[k] ? v : hi[k];
      }
    for (int k = 0; k < 4; ++k)
      if (!finite[k])
        lo[k] = 1.0f, hi[k] = 0.0f;
  }
  for (int i = 0; i < 4; ++i) {
    const uint8_t c = swizzle[i];
    if (c < (words ? words : 4u))
      out[i] = {lo[c], hi[c]};
    else if (c == 4 || c == 5)
      out[i] = {c == 5 ? 1.0f : 0.0f, c == 5 ? 1.0f : 0.0f};
    else
      return false;
  }
  return true;
}

}  // namespace renut::gpu

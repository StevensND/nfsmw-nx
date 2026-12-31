/**
 * @file    gpu/d3d/kept_states.h
 * @brief   Lists of states whose outcome is kept: what a pass of this game's effects sets, and the defaults its end puts back.
 *
 * tabletennis-nx (2026-12-29): the lists are the same in every frame (some 25 of them in a match), 5 to 30 states each. Gathering a list
 * (state_list.h) costs some 40 instructions a state, and its outcome is the same each time: for a sampler which bits of its fetch constant change
 * and to what. So it is worked out once and kept with a copy of the list: the list is compared, 16 bytes at a time, and the words of the device are
 * changed. The copy is what makes an answer right: whoever writes a list, its next use works it out again.
 *
 * What depends on more than the list is worked out each time: the anisotropic level where the list does not set the greatest anisotropy, the Z
 * filter's bits where it sets one filter of the two (SamplerWords::derives), and the rest by ApplySampler. A list with a state that is not
 * gathered is kept as one to do in the usual way.
 * tools/tests/state_list_test.cpp has it against the setters.
 */
#pragma once

#include <array>

#include "renut_engine/gpu/d3d/state_list.h"

namespace renut::gpu::native::setters {

// A sampler's part of a list: the bits of dword 0 and of dwords 3 and 4 that are set, and to what, as they lie in memory.
struct SamplerWords {
  u64 set34, to34;
  u32 set0, to0;
  u16 at;                         // its fetch constant
  u8 sampler;
  u8 derives;                     // kLevel, kFold
  u8 sets_level : 1, level : 7;   // the greatest anisotropy (one above 127: ApplySampler's)
  u8 chunk0, chunk3, chunk4;      // where the marks of the three dwords are
};
constexpr u8 kLevel = 1, kFold = 2;
static_assert(sizeof(SamplerWords) == 32);
struct SamplerRest {  // for ApplySampler
  StateChange change;
  u64 sampler;
};
struct DeviceWord {
  u32 at, raw;
};

// False: what comes out depends on the device's other bits.
[[gnu::always_inline]] inline bool WorkOut(u32 s, StateChange c, SamplerWords &w) {
  const u32 most = u8(c.to >> kAtAniso);
  if (s >= 16 || (c.set & kSetsThreshold) || most > 127)
    return false;
  u64 set = Set34(c.set), to = To34(c.to);
  u8 derives = 0;
  if (c.set & (kSetsFilters | kSetsAniso)) {
    const bool anisotropic = (to & 0xC00) != 0, both = (c.set & kSetsFilters) == kSetsFilters;
    if (!anisotropic && !both)
      return false;
    set |= u64(7) << 57 | 3;
    if (anisotropic && (c.set & kSetsAniso))
      to |= u64(AnisoFilterOf(most)) << 57;
    else if (anisotropic)
      derives |= kLevel;
    if (both)
      to |= FoldedZFilter(to);
    else
      derives |= kFold;
  }
  const u32 at = Fetch(s, 0);
  w = {.set34 = __builtin_bswap64(set),
       .to34 = __builtin_bswap64(to),
       .set0 = __builtin_bswap32(u32(c.set & kSetsAddress) << 10),
       .to0 = __builtin_bswap32(u32(c.to & kSetsAddress) << 10),
       .at = u16(at),
       .sampler = u8(s),
       .derives = derives,
       .sets_level = (c.set & kSetsAniso) != 0,
       .level = u8(most),
       .chunk0 = u8(__builtin_ctzll(TouchBit(at))),
       .chunk3 = u8(__builtin_ctzll(TouchBit(at + 12))),
       .chunk4 = u8(__builtin_ctzll(TouchBit(at + 16)))};
  return true;
}

// A list while it is worked out. Add..: false: a state that is not gathered.
struct ListOutcome {
  StateChange render = {}, sampler[kTextureSamplers] = {};
  u32 sampler_bits = 0;
  bool alpha_ref = false;
  u32 alpha_ref_raw = 0;

  bool AddRender(u32 offset, u32 value) {
    const u32 state = std::rotr(offset, 2);
    if (state == 25) {  // (RsAlphaRef)
      alpha_ref = true, alpha_ref_raw = __builtin_bswap32(std::bit_cast<u32>(float(value) * kInv255));
      return true;
    }
    const u64 row = RenderStateRow(state);
    if (!Gathers(row, value))
      return false;
    Gather(render, row, value);
    return true;
  }
  bool AddSampler(u32 s, u32 offset, u32 value) {
    const u32 state = std::rotr(offset, 2);
    if (s >= kTextureSamplers || state >= kSamplerStates)
      return false;
    const u64 row = kSamplerRows[state];
    if (Gathers(row, value))
      Gather(sampler[s], row, value);
    else if (state == kLodBiasState)
      Gather(sampler[s], kLodBiasRow, LodBiasField(value));
    else
      return false;
    sampler_bits |= 1u << s;
    return true;
  }
};

// A list, a copy of what it was worked out from, and what it comes to. The copy is two runs of bytes, then the outcome follows.
struct alignas(64) KeptList {
  u64 key[2] = {};
  u32 bytes[2] = {};  // of the two runs, each a multiple of 8
  StateChange render = {};
  u8 samplers = 0, rests = 0, words = 0;
  bool usual = false;  // to be done in the usual way
  u16 outcome = 0;     // where it is in `data`
  u16 rows = 0;        // (the defaults': how many rows of the game's tables)
  alignas(16) u8 data[13 * 64 - 48];

  // The runs are written by the caller (room for them: kMostRows). False: no room.
  static constexpr u32 kMostRows = 46;
  void Keep(const ListOutcome &o) {
    render = o.render;
    samplers = rests = words = 0;
    outcome = (bytes[0] + bytes[1] + 15) & ~15u;
    SamplerWords w[16];
    SamplerRest r[kTextureSamplers];
    for (u32 bits = o.sampler_bits; bits; bits &= bits - 1) {
      const u32 s = u32(__builtin_ctz(bits));
      if (WorkOut(s, o.sampler[s], w[samplers]))
        ++samplers;
      else
        r[rests++] = {o.sampler[s], s};
    }
    const DeviceWord word = {0x2904, o.alpha_ref_raw};
    words = o.alpha_ref;
    const size_t a = samplers * sizeof(SamplerWords), b = rests * sizeof(SamplerRest), c = words * sizeof(DeviceWord);
    usual = outcome + a + b + c > sizeof(data);
    if (usual)
      return;
    std::memcpy(data + outcome, w, a);
    std::memcpy(data + outcome + a, r, b);
    std::memcpy(data + outcome + a + b, &word, c);
  }
};

// Whether two runs of rows are the same.
[[gnu::always_inline]] inline bool SameRows(const u8 *a, const u8 *b, u32 bytes) {
  using Vector [[gnu::vector_size(16)]] = u64;
  const auto load = [](const u8 *at) {
    Vector v;
    std::memcpy(&v, at, 16);
    return v;
  };
  Vector other = {};
  const u8 *const end = a + (bytes & ~31u);
  for (; a != end; a += 32, b += 32)
    other |= (load(a) ^ load(b)) | (load(a + 16) ^ load(b + 16));
  u64 rest = 0;
  if (bytes & 16) {
    rest = (LoadRaw<u64>(a) ^ LoadRaw<u64>(b)) | (LoadRaw<u64>(a + 8) ^ LoadRaw<u64>(b + 8));
    a += 16, b += 16;
  }
  if (bytes & 8)
    rest |= LoadRaw<u64>(a) ^ LoadRaw<u64>(b);
  return !(other[0] | other[1] | rest);
}

// The device's words changed. False, and nothing done: a sampler has a Z filter of its own.
[[gnu::always_inline]] inline bool ApplyList(PlainDevice d, const KeptList &l) {
  const u8 *at = l.data + l.outcome;
  if (u32 n = l.samplers) {
    u64 z[2];
    std::memcpy(z, d.bytes + kZFilter, 16);
    if ((z[0] | z[1]) & 0xFCFCFCFCFCFCFCFCu) [[unlikely]]
      return false;
    u64 marks = 0;
    do {
      const SamplerWords &w = *reinterpret_cast<const SamplerWords *>(at);
      at += sizeof w;
      u8 *const words = d.bytes + w.at;
      const u64 is34 = LoadRaw<u64>(words + 12);
      u64 to34 = w.to34;
      if (w.derives) {
        if (w.derives & kLevel)
          to34 |= __builtin_bswap64(u64(AnisoFilterOf(d.B(kMaxAnisotropy + w.sampler))) << 57);
        if (w.derives & kFold)
          to34 |= __builtin_bswap64(FoldedZFilter(__builtin_bswap64((is34 & ~w.set34) | to34)));
      }
      const u64 x34 = (is34 ^ to34) & w.set34;
      const u32 is0 = LoadRaw<u32>(words), x0 = (is0 ^ w.to0) & w.set0;
      if (x0) {
        const u32 now = is0 ^ x0;
        std::memcpy(words, &now, 4);
        marks |= u64(1) << w.chunk0;
      }
      if (x34) {
        const u64 now = is34 ^ x34;
        std::memcpy(words + 12, &now, 8);
        marks |= u64(u32(x34) != 0) << w.chunk3 | u64(x34 >> 32 != 0) << w.chunk4;  // (dword 3 lies first)
      }
      if (w.sets_level)
        d.SetB(kMaxAnisotropy + w.sampler, w.level);
    } while (--n);
    if (marks)
      d.Mark(marks);
  }
  for (u32 n = l.rests; n; --n, at += sizeof(SamplerRest)) {
    const SamplerRest &r = *reinterpret_cast<const SamplerRest *>(at);
    ApplySampler(d, u32(r.sampler), r.change);
  }
  for (u32 n = l.words; n; --n, at += sizeof(DeviceWord)) {
    const DeviceWord &w = *reinterpret_cast<const DeviceWord *>(at);
    if (d.Raw(w.at) != w.raw) {
      d.Raw(w.at) = w.raw;
      d.Mark(PlainDevice::Bit(w.at));
    }
  }
  if (l.render.set)
    ApplyRenderStates(d, l.render);
  return true;
}

// Two places a key.
struct KeptLists {
  static constexpr u32 kSets = 64;
  KeptList list[kSets][2];
  u8 last[kSets] = {};

  [[gnu::always_inline]] static u32 SetOf(u64 a, u64 b) { return u32((a + b * 3) * 0x9E3779B97F4A7C15u >> 58); }
  // The list of that key, or none.
  [[gnu::always_inline]] KeptList *Find(u64 a, u64 b) {
    KeptList *const two = list[SetOf(a, b)];
    if (two[0].key[0] == a && two[0].key[1] == b) [[likely]]
      return &two[0];
    return two[1].key[0] == a && two[1].key[1] == b ? &two[1] : nullptr;
  }
  // A place for it.
  KeptList &Place(u64 a, u64 b) {
    if (KeptList *const known = Find(a, b))
      return *known;
    const u32 set = SetOf(a, b);
    return list[set][last[set] ^= 1];
  }
};

}  // namespace renut::gpu::native::setters

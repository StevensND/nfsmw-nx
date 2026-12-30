/**
 * @file    gpu/d3d/state_list.h
 * @brief   Several render states, or several states of a sampler, set in one go.
 *
 * tabletennis-nx (2026-12-29): a pass of this game's effects sets 3 to 6 render states and up to 30 sampler states and its end puts them
 * back, one call of a setter each: load a word of the device, insert a field, compare, store, mark. Here the states are first gathered
 * side by side in one register (StateChange), then the words are changed, each once.
 *
 * The words come out as from the setters (d3d_native_setters.h) called one after another, in any order: every state has a field of its
 * own, and what is made from several fields (the anisotropic filter's level, the Z filter, the blend control registers) is worked out
 * again by each setter that changes one of them, so the last one's answer counts, and that is the one from the final fields.
 * tools/tests/state_list_test.cpp has it against the setters.
 */
#pragma once

#include "renut_engine/gpu/d3d/d3d_native_setters.h"

namespace renut::gpu::native::setters {

// The states side by side in one word: the bits that are set, and to what.
struct StateChange {
  u64 set = 0, to = 0;
};
// A state's row in one word: bits 0-5 where its field is, 16-31 which bits of a value it takes, 32-63 the greatest value it is gathered for
// (above it the setter leaves other bits behind); -1: not gathered.
constexpr u64 Row(u32 shift, u32 mask, u32 most = 0x7FFFFFFF) { return u64(most) << 32 | mask << 16 | shift; }
constexpr u64 kNotGathered = Row(0, 0, ~0u);
[[gnu::always_inline]] constexpr bool Gathers(u64 row, u32 value) { return i64(value) <= (i64(row) >> 32); }
[[gnu::always_inline]] constexpr void Gather(StateChange &c, u64 row, u32 value) {
  const u64 field = (row >> 16 & 0xFFFF) << (row & 63);
  c.set |= field;
  c.to = (c.to & ~field) | ((u64(value) << (row & 63)) & field);
}

// ---- samplers ----------------------------------------------------------------------------------------------------------------------
// Where: address U, V, W (three bits each, as in the fetch constant), the mag and the min filter (0-2, or 4 = anisotropic), the mip filter,
// the LOD bias (converted), the greatest anisotropy, the trilinear threshold.
constexpr u32 kAtAddress = 0, kAtMag = 9, kAtMin = 12, kAtMip = 15, kAtBias = 17, kAtAniso = 27, kAtThreshold = 35;
constexpr u64 kSetsAddress = 0x1FF, kSetsFilters = u64(0x3F) << kAtMag, kSetsAniso = u64(0xFF) << kAtAniso,
              kSetsThreshold = u64(3) << kAtThreshold,
              kSetsWords34 = (u64(1) << kAtThreshold) - 1 - kSetsAddress;

constexpr u32 kLodBiasState = 7;
constexpr u64 kLodBiasRow = Row(kAtBias, 0x3FF);  // of the converted value
inline constexpr u64 kSamplerRows[kSamplerStates] = {
    Row(kAtAddress, 7), Row(kAtAddress + 3, 7), Row(kAtAddress + 6, 7), kNotGathered,  // address U, V, W; border color
    Row(kAtMag, 7, 7),  Row(kAtMin, 7, 7),      Row(kAtMip, 3),         kNotGathered,  // .. LOD bias
    kNotGathered,       Row(kAtAniso, 255, 255), kNotGathered,          kNotGathered,  // max mip; .. Z filters
    kNotGathered,       kNotGathered,           Row(kAtThreshold, 3),   kNotGathered,
    kNotGathered,       kNotGathered,           kNotGathered,           kNotGathered,
};
[[gnu::always_inline]] inline u32 LodBiasField(u32 value) { return u32(TruncateToI64(AsFloat(value) * 32.0f)) & 0x3FF; }  // SsMipMapLodBias

// The mag, min and mip filters' bits as they lie in dword 3 from bit 19 on, and the anisotropic flags as in dword 4 from bit 10 on.
[[gnu::always_inline]] inline u32 FilterBits(u64 fields) {
  return Extract(u32(fields), kAtMag, 2) | Extract(u32(fields), kAtMin, 2) << 2 | Extract(u32(fields), kAtMip, 2) << 4;
}
[[gnu::always_inline]] inline u32 FilterFlags(u64 fields) {
  return Extract(u32(fields), kAtMag + 2, 1) | Extract(u32(fields), kAtMin + 2, 1) << 1;
}

// The fields of dwords 3 (above) and 4 that hold the filters and the bias.
[[gnu::always_inline]] inline u64 Set34(u64 set) {
  return u64(FilterBits(set)) << 51 | FilterFlags(set) << 10 | (u32(set >> kAtBias) & 0x3FF) << 12;
}
[[gnu::always_inline]] inline u64 To34(u64 to) {  // (An anisotropic filter is a linear one as well: bit 0 of its field.)
  const u32 flags = FilterFlags(to);
  return u64(FilterBits(to) | (flags & 1) | (flags & 2) << 1) << 51 | flags << 10 | (u32(to >> kAtBias) & 0x3FF) << 12;
}
[[gnu::always_inline]] inline u32 FoldedZFilter(u64 dwords34) { return u32((dwords34 >> 51 & 1) | (dwords34 >> 52 & 2)); }

// (One copy each of this and ApplyRenderStates: a list has them in several places.)
[[gnu::noinline]] inline void ApplySampler(PlainDevice d, u32 s, StateChange c) {
  const u32 at = Fetch(s, 0);
  u8 *const words = d.bytes + at;
  u64 marks = 0;
  if (const u32 set = u32(c.set & kSetsAddress) << 10) {
    const u32 is = d.W(at), now = (is & ~set) | u32(c.to & kSetsAddress) << 10;
    if (now != is) {
      d.Raw(at) = __builtin_bswap32(now);
      marks = PlainDevice::Bit(at);
    }
  }
  if (c.set & kSetsWords34) {
    const u64 raw = LoadRaw<u64>(words + 12);
    u64 now = __builtin_bswap64(raw);  // dword 3 above dword 4
    if (c.set & kSetsAniso)
      d.SetB(kMaxAnisotropy + s, u8(c.to >> kAtAniso));
    now = (now & ~Set34(c.set)) | To34(c.to);
    const bool filters = (c.set & kSetsFilters) != 0;
    const u32 anisotropic = u32(now) & 0xC00;
    if ((c.set & kSetsAniso) || filters) {
      if (anisotropic)
        now = (now & ~(u64(7) << 57)) | u64(AnisoFilterOf(d.B(kMaxAnisotropy + s))) << 57;
      else if (filters)
        now &= ~(u64(7) << 57);
    }
    if (filters) {
      const u8 z = d.B(kZFilter + s);
      const u32 z_bits = z >> 2 ? ZFilterBits(u32(now >> 32), z) : FoldedZFilter(now);
      now = (now & ~u64(3)) | z_bits;
    }
    now = __builtin_bswap64(now);
    if (now != raw) {
      std::memcpy(words + 12, &now, 8);
      const u64 change = now ^ raw;
      marks |= (u32(change) ? PlainDevice::Bit(at + 12) : 0) | (change >> 32 ? PlainDevice::Bit(at + 16) : 0);
    }
  }
  if (c.set & kSetsThreshold) [[unlikely]]
    d.SetW(at + 20, Insert(d.W(at + 20), u32(c.to >> kAtThreshold), 3, 2));
  if (marks)
    d.Mark(marks);
}

// Sampler states one after another: a sampler's are gathered until another one's comes.
struct SamplerStates {
  PlainDevice d;
  u32 sampler = 0;
  StateChange change = {};

  // `offset`: the state's number times 4. False: nobody's number; what came before is set.
  [[gnu::always_inline]] bool Set(u32 s, u32 offset, u32 value) {
    const u32 state = std::rotr(offset, 2);
    if ((s >= kTextureSamplers) | (state >= kSamplerStates)) [[unlikely]]
      return Done(), false;
    if (s != sampler) {
      Done();
      sampler = s;
    }
    const u64 row = kSamplerRows[state];
    if (Gathers(row, value)) [[likely]] {
      Gather(change, row, value);
    } else if (state == kLodBiasState) {
      Gather(change, kLodBiasRow, LodBiasField(value));
    } else {
      Done();
      kSamplerStateFns<PlainDevice>[state](d, s, value);
    }
    return true;
  }
  [[gnu::always_inline]] void Done() {
    if (change.set)
      ApplySampler(d, sampler, change);
    change = {};
  }
};

// The same states for samplers 0 to 15: all that `Every` gathers. Each fetch constant is then the same fields in the same places, so two at a
// time are three vectors compared with three. False, and nothing done: a sampler has a Z filter of its own.
constexpr StateChange EverySamplerState(u32 lod_bias_field, const u32 (&value)[kSamplerStates]) {
  StateChange c;
  for (u32 state = 0; state < kSamplerStates; ++state)
    if (kSamplerRows[state] != kNotGathered)
      Gather(c, kSamplerRows[state], value[state]);
  Gather(c, kLodBiasRow, lod_bias_field);
  return c;
}
[[gnu::noinline]] inline bool ApplyToSamplers0To15(PlainDevice d, StateChange c) {
  using Vector [[gnu::vector_size(16)]] = u64;
  const auto load = [](const void *at) {
    Vector v;
    std::memcpy(&v, at, 16);
    return v;
  };
  const auto any = [](Vector v) { return (v[0] | v[1]) != 0; };
  constexpr u64 kBytes = 0x0101010101010101u;
  if (any(load(d.bytes + kZFilter) & (Vector{} + 0xFC * kBytes))) [[unlikely]]
    return false;
  const u32 level = u8(c.to >> kAtAniso);
  const Vector levels = Vector{} + level * kBytes;
  u64 marks = 0;
  if (any(load(d.bytes + kMaxAnisotropy) ^ levels)) [[unlikely]] {
    std::memcpy(d.bytes + kMaxAnisotropy, &levels, 16);
    marks = PlainDevice::Bit(kMaxAnisotropy) | PlainDevice::Bit(kMaxAnisotropy + 15);
  }
  u64 to34 = To34(c.to);
  to34 |= u64(to34 & 0xC00 ? AnisoFilterOf(level) : 0) << 57 | FoldedZFilter(to34);
  const auto pattern = [](u32 dword0, u64 dwords34, u32 dword5) {
    struct {
      u32 word[12];
    } p = {};
    for (u32 k = 0; k < 12; k += 6) {
      p.word[k] = __builtin_bswap32(dword0);
      p.word[k + 3] = __builtin_bswap32(u32(dwords34 >> 32));
      p.word[k + 4] = __builtin_bswap32(u32(dwords34));
      p.word[k + 5] = __builtin_bswap32(dword5);
    }
    return p;
  };
  static constexpr u64 kSetsAll = EverySamplerState(0x3FF, {}).set;
  const auto set = pattern(u32(kSetsAll & kSetsAddress) << 10, Set34(kSetsAll) | u64(7) << 57 | 3, 3u << 3);
  const auto to = pattern(u32(c.to & kSetsAddress) << 10, to34, u32(c.to >> kAtThreshold & 3) << 3);
  const Vector set0 = load(&set.word[0]), set1 = load(&set.word[4]), set2 = load(&set.word[8]);
  const Vector to0 = load(&to.word[0]), to1 = load(&to.word[4]), to2 = load(&to.word[8]);
  static_assert(off::TextureFetch % 16 == 0);  // (each vector lies in one chunk)
  for (u32 at = Fetch(0, 0); at != Fetch(16, 0); at += 48) {
    u8 *const words = d.bytes + at;
    const Vector x = (load(words) ^ to0) & set0, y = (load(words + 16) ^ to1) & set1, z = (load(words + 32) ^ to2) & set2;
    if (any(x | y | z)) [[unlikely]] {
      const auto change = [&](u32 k, Vector v) {
        if (any(v)) {
          v ^= load(words + k);
          std::memcpy(words + k, &v, 16);
          marks |= PlainDevice::Bit(at + k);
        }
      };
      change(0, x), change(16, y), change(32, z);
    }
  }
  if (marks) [[unlikely]]
    d.Mark(marks);
  return true;
}

// ---- render states -----------------------------------------------------------------------------------------------------------------
// Where: Z enable, func and write enable, alpha test and its func, the write mask of target 0, the blend state as it lies in the device's word
// (color source 0-4, op 5-7, destination 8-12, alpha 16-28), blending and separate alpha blending, and the cull and fill modes as they lie in
// theirs.
constexpr u32 kAtZEnable = 0, kAtZFunc = 1, kAtZWrite = 4, kAtAlphaTest = 5, kAtAlphaFunc = 6, kAtMask = 9, kAtBlend = 16, kAtSeparate = 45,
              kAtBlending = 46, kAtCull = 47, kAtFill = 50;
constexpr u32 kFirstRenderRow = 10, kRenderRows = 17;
inline constexpr u64 kRenderStateRows[kRenderRows + 1] = {
    Row(kAtZEnable, 1, 1),     Row(kAtZFunc, 7),        Row(kAtZWrite, 1),       // 10 ZEnable, ZFunc, ZWriteEnable
    Row(kAtFill, 0xFF),        Row(kAtCull, 7),                                  // 13 FillMode, CullMode
    Row(kAtBlending, 1, 1),    Row(kAtSeparate, 1, 1),  kNotGathered,            // 15 AlphaBlendEnable, Separate.., BlendFactor
    Row(kAtBlend, 0x1F),       Row(kAtBlend + 8, 0x1F), Row(kAtBlend + 5, 7),    // 18 SrcBlend, DestBlend, BlendOp
    Row(kAtBlend + 16, 0x1F),  Row(kAtBlend + 24, 0x1F), Row(kAtBlend + 21, 7),  // 21 .. for alpha
    Row(kAtAlphaTest, 1),      kNotGathered,            Row(kAtAlphaFunc, 7),    // 24 AlphaTestEnable, AlphaRef, AlphaFunc
    Row(kAtMask, 0xF, 0xF),                                                      // 53 ColorWriteEnable
};
[[gnu::always_inline]] constexpr u64 RenderStateRow(u32 state) {
  const u32 k = state - kFirstRenderRow;
  return k < kRenderRows ? kRenderStateRows[k] : state == 53 ? kRenderStateRows[kRenderRows] : kNotGathered;
}

[[gnu::noinline]] inline void ApplyRenderStates(PlainDevice d, StateChange c) {
  const u32 set = u32(c.set), to = u32(c.to);
  if (set & 0x1F) {
    const u32 bits = (Extract(set, kAtZEnable, 1) << 1) | Extract(set, kAtZWrite, 1) << 2 | Extract(set, kAtZFunc, 3) << 4;
    u32 value = (Extract(to, kAtZEnable, 1) << 1) | Extract(to, kAtZWrite, 1) << 2 | Extract(to, kAtZFunc, 3) << 4;
    if (set & 1) {
      d.SetW(kZEnable, to & 1);
      if (!d.W(off::DepthStencil))
        value &= ~2u;
    }
    d.SetW(off::DepthControl, (d.W(off::DepthControl) & ~bits) | value);
  }
  if (const u32 mode = u32(c.set >> kAtCull))  // (cull in bits 0-2, fill in 3-10)
    d.SetW(off::ModeControl, (d.W(off::ModeControl) & ~mode) | u32(c.to >> kAtCull));
  if (set & (0xFu << kAtAlphaTest)) {
    const u32 bits = Extract(set, kAtAlphaTest, 1) << 3 | Extract(set, kAtAlphaFunc, 3);
    d.SetW(off::ColorControl, (d.W(off::ColorControl) & ~bits) | Extract(to, kAtAlphaTest, 1) << 3 | Extract(to, kAtAlphaFunc, 3));
  }
  if (set & (0xFu << kAtMask)) {
    const u32 mask = Extract(to, kAtMask, 4);
    d.SetW(kColorWriteEnable, mask);
    d.SetW(off::ColorMask, Insert(d.W(off::ColorMask), d.W(off::RenderTargets) ? mask : 0, 0, 4));
  }
  if (const u32 blend = u32(c.set >> kAtBlend) & 0x7FFFFFFF) {  // (29 bits of the blend state, then the two flags)
    const u32 state_set = blend & 0x1FFFFFFF, flags_set = (blend >> 29) << 30;
    const u32 is = d.W(kBlendState), flags_is = d.W(kBlendFlags);
    const u32 state = (is & ~state_set) | (u32(c.to >> kAtBlend) & 0x1FFFFFFF);
    const u32 flags = (flags_is & ~flags_set) | u32(c.to >> kAtSeparate) << 30;
    d.SetWordFrom(kBlendState, is, state);
    d.SetWordFrom(kBlendFlags, flags_is, flags);
    // Blending or separate alpha set: the registers follow. Else they do while blending, the alpha fields only while separate.
    const bool separate = (flags & 0x40000000u) != 0;
    if (flags_set || ((flags & 0x80000000u) && ((state_set & 0xFFFF) || separate)))
      StoreBlendControl(d, flags & 0x80000000u ? BlendControl(state, separate) : 0x10001u, true);
  }
}

struct RenderStates {
  PlainDevice d;
  StateChange change = {};

  // `offset`: the state's number times 4 (the device's table of setters has the numbers of d3d_native_setters.h up to 56). False: the
  // setter has to be called through that table; what came before is set.
  [[gnu::always_inline]] bool Set(u32 offset, u32 value) {
    const u32 state = std::rotr(offset, 2), k = state - kFirstRenderRow;
    if (k < kRenderRows && Gathers(kRenderStateRows[k], value)) [[likely]] {
      Gather(change, kRenderStateRows[k], value);
      return true;
    }
    return SetOther(state, value);
  }
  // One whose number is known (d3d_native_setters.h).
  template <u32 State>
  [[gnu::always_inline]] void Put(u32 value) {
    constexpr u64 row = RenderStateRow(State);
    if (row != kNotGathered && Gathers(row, value)) [[likely]] {
      Gather(change, row, value);
    } else {
      Done();
      kRenderStateFns<PlainDevice>[State](d, value);
    }
  }
  [[gnu::noinline]] bool SetOther(u32 state, u32 value) {
    const u64 row = RenderStateRow(state);
    if (Gathers(row, value)) {
      Gather(change, row, value);
      return true;
    }
    Done();
    if (state - 10 >= 20 && state - 50 >= 4)  // (TtStatesDevice, hooks/state.cpp, has looked at the device's setters of 10-29 and 50-53)
      return false;
    kRenderStateFns<PlainDevice>[state](d, value);
    return true;
  }
  [[gnu::always_inline]] void Done() {
    if (change.set)
      ApplyRenderStates(d, change);
    change = {};
  }
};

}  // namespace renut::gpu::native::setters

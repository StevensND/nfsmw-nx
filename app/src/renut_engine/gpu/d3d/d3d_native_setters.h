/**
 * @file    gpu/d3d/d3d_native_setters.h
 * @brief   The render and sampler state setters of N&B's state tables, for the general device and for the drawing one.
 *
 * Port 1402 (host code round, 2026-12-27): out of d3d_native_state.cpp, their text unchanged but for the device's type: a
 * template argument now, so the hooks (hooks/state.cpp) have them whole for the drawing device (PlainDevice, d3d_native.h:
 * compare, store, mark) and everything else goes through d3d_native_state.cpp's one general copy of each (Device).
 */
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <type_traits>
#include <utility>

#if defined(__SWITCH__)
#include <arm_neon.h>  // port 1409: PlainScissorRect
#endif

#include "renut_engine/gpu/d3d/d3d_native.h"
#include "renut_engine/gpu/d3d/header_seq.h"
#include "renut_engine/gpu/d3d/state_census.h"  // port 1726
#include "renut_engine/gpu/d3d/texture_fetch_words.h"
#include "renut_engine/gpu/render/ask_ahead.h"  // port 1831

namespace renut::gpu::native::setters {

// ---------------------------------------------------------------------------
// The drawing device
// ---------------------------------------------------------------------------

// Port 1401 (host code round, 2026-12-27): the chunk bit of a device byte known only at run time and known to lie in a chunk, without
// the table: the fetch constants' twelve chunks and the tail's lie 128 lines apart, so both are the same shift.
constexpr uint64_t TouchBitInChunks(u32 offset) {
  return uint64_t(1) << (((offset >> 6) - (kTouchFetchBegin >> 6)) & 63);
}
constexpr bool TouchBitInChunksOk() {
  for (u32 at = kTouchFetchBegin; at < kTouchLines * 64; at += 4)
    if ((at < kTouchFetchEnd || at >= kTouchTailBegin) && TouchBitInChunks(at) != TouchBit(at))
      return false;
  return true;
}
static_assert(TouchBitInChunksOk(), "TouchBitInChunks is TouchBit");

// Port 1401: the drawing device while SetterHot::plain names it: Device's reads, and writes that ask nothing (see
// SetterHot::plain, d3d_native.h). Compare-on-set, one mark, no tag, no log: the same words in the device as Device's
// setters leave, and a mark for every line that holds a change (a word set twice in one call, back to what it was, marks
// nothing here).
struct PlainDevice {
  uint64_t id;  // SetterHot::plain
  u8 *base;     // guest memory (the Switch; elsewhere unused: guest addresses go through GuestPtr there)
  u8 *bytes;    // the device's

  [[gnu::always_inline]] PlainDevice(uint64_t plain, u8 *guest_base) : id(plain), base(guest_base) {
#if defined(__SWITCH__)
    bytes = guest_base + u32(plain);  // (one mapping without offsets, guest_memory.h)
#else
    bytes = GuestPtr<u8>(u32(plain));
#endif
  }
  [[gnu::always_inline]] Device General() const { return Device{u32(id), SlotOfMark(u32(id >> 32)), bytes}; }
  template <class T = be_u32>
  [[gnu::always_inline]] const T *Guest(u32 va) const {
#if defined(__SWITCH__)
    if (!base)
      __builtin_unreachable();  // (so that a caller's test for null falls away)
    return reinterpret_cast<const T *>(base + va);
#else
    return GuestPtr<const T>(va);
#endif
  }
  [[gnu::always_inline]] void Mark(uint64_t chunks) const {
    reinterpret_cast<TouchSlot *>(reinterpret_cast<u8 *>(&g_setter_block) + (id >> 32))->chunks |= chunks;
  }
  [[gnu::always_inline]] static uint64_t Bit(u32 offset) {
    return __builtin_constant_p(offset) ? TouchBit(offset) : TouchBitInChunks(offset);
  }
  [[gnu::always_inline]] u32 &Raw(u32 offset) const { return *reinterpret_cast<u32 *>(bytes + offset); }  // guest order
  [[gnu::always_inline]] u32 W(u32 offset) const { return *reinterpret_cast<const be_u32 *>(bytes + offset); }
  [[gnu::always_inline]] u16 H(u32 offset) const { return *reinterpret_cast<const be_u16 *>(bytes + offset); }
  [[gnu::always_inline]] u8 B(u32 offset) const { return bytes[offset]; }
  [[gnu::always_inline]] u64 Q(u32 offset) const { return *reinterpret_cast<const be_u64 *>(bytes + offset); }
  [[gnu::always_inline]] float F(u32 offset) const { return std::bit_cast<float>(W(offset)); }
  [[gnu::always_inline]] void SetW(u32 offset, u32 value) const {
    const u32 raw = __builtin_bswap32(value);
    if (Raw(offset) == raw) [[likely]]
      return;
    Raw(offset) = raw;
    Mark(Bit(offset));
  }
  [[gnu::always_inline]] bool ChangeW(u32 offset, u32 value) const {  // SetW, and whether it was another value (port 1831)
    const u32 raw = __builtin_bswap32(value);
    if (Raw(offset) == raw) [[likely]]
      return false;
    Raw(offset) = raw;
    Mark(Bit(offset));
    return true;
  }
  [[gnu::always_inline]] void SetH(u32 offset, u16 value) const {
    if (H(offset) == value) [[likely]]
      return;
    *reinterpret_cast<be_u16 *>(bytes + offset) = value;
    Mark(Bit(offset));
  }
  [[gnu::always_inline]] void SetB(u32 offset, u8 value) const {
    if (bytes[offset] == value) [[likely]]
      return;
    bytes[offset] = value;
    Mark(Bit(offset));
  }
  [[gnu::always_inline]] void SetQ(u32 offset, u64 value) const {
    if (Q(offset) == value) [[likely]]
      return;
    *reinterpret_cast<be_u64 *>(bytes + offset) = value;
    Mark(TouchBit(offset) | TouchBit(offset + 7));
  }
  [[gnu::always_inline]] void SetF(u32 offset, float value) const { SetW(offset, std::bit_cast<u32>(value)); }
  // SetW where the caller has read the word ('is') and nothing in between can have written it: not loaded again.
  [[gnu::always_inline]] void SetWordFrom(u32 offset, u32 is, u32 value) const {
    if (is == value) [[likely]]
      return;
    Raw(offset) = __builtin_bswap32(value);
    Mark(Bit(offset));
  }
  // N contiguous words: looked at together; when one differs they are written, and each line that holds a change is marked
  // (A/B 607, 735, 740-744). Two words at a time: one swap and one load for both. (Index sequences, not loops: GCC takes a
  // loop apart only after it has decided that the words need memory, and stored them all at every call.)
  template <u32 N>
  [[gnu::always_inline]] void SetWords(u32 offset, const u32 (&value)[N]) const {
    static_assert(N >= 2 && N <= 16);
    SetPairs(offset, value, std::make_index_sequence<N / 2>());
  }
  [[gnu::always_inline]] static void StorePair(u8 *at, u64 raw) {
#if defined(__aarch64__)
    asm("" : "+r"(raw));
#endif
    std::memcpy(at, &raw, 8);
  }
  [[gnu::always_inline]] u64 StoreIfOther(u32 offset, u32 raw) const {  // the mark it takes
    if (Raw(offset) == raw)
      return 0;
    Raw(offset) = raw;
    return Bit(offset);
  }
  template <u32 N, size_t... K>
  [[gnu::always_inline]] void SetPairs(u32 offset, const u32 (&value)[N], std::index_sequence<K...>) const {
    u8 *const at = bytes + offset;
    const u64 raw[] = {PairInRegister(value[2 * K], value[2 * K + 1])...};
    const u32 last = N & 1 ? __builtin_bswap32(value[N - 1]) : 0;
    u64 diff = (... | (LoadRaw<u64>(at + 8 * K) ^ raw[K]));
    if constexpr (N & 1)
      diff |= Raw(offset + 4 * (N - 1)) ^ last;
    if (!diff) [[likely]]
      return;
    if (__builtin_constant_p(offset) && (offset >> 6) == ((offset + 4 * N - 1) >> 6)) {  // one line
      (StorePair(at + 8 * K, raw[K]), ...);
      if constexpr (N & 1)
        Raw(offset + 4 * (N - 1)) = last;
      Mark(Bit(offset));
      return;
    }
    u64 marks = (... | (StoreIfOther(offset + 8 * K, u32(raw[K])) | StoreIfOther(offset + 8 * K + 4, u32(raw[K] >> 32))));
    if constexpr (N & 1)
      marks |= StoreIfOther(offset + 4 * (N - 1), last);
    Mark(marks);
  }
  // Port 1646 (speed round, 2026-12-27): for the setters a pass begins with (targets, surface info),
  // which nearly always change what they set: the words written whatever they were, and 'marks' gets each line that holds a
  // change, for one Mark at the setter's end. SetW's way (nothing written, and the writing out of the line of what is usual)
  // is for the setters that nearly never change anything.
  template <u32 Offset>
  [[gnu::always_inline]] static u64 Flag(u64 change) {
    constexpr uint64_t kBit = TouchBit(Offset);
    return kBit ? u64(change != 0) << (std::countr_zero(kBit) & 63) : 0;
  }
  template <u32 Offset>
  [[gnu::always_inline]] void Put(u32 value, u64 &marks) const {
    const u32 raw = __builtin_bswap32(value);
    marks |= Flag<Offset>(Raw(Offset) ^ raw);
    Raw(Offset) = raw;
  }
  template <u32 Offset>
  [[gnu::always_inline]] void PutByte(u8 value, u64 &marks) const {
    marks |= Flag<Offset>(bytes[Offset] ^ value);
    bytes[Offset] = value;
  }
  template <u32 Offset, u32 N>
  [[gnu::always_inline]] void PutWords(const u32 (&value)[N], u64 &marks) const {
    static_assert((Offset + 4 * N - 1) / 64 <= Offset / 64 + 1, "two lines at most");
    u64 change[2] = {0, 0};
    PutPairs<Offset>(value, change, std::make_index_sequence<N / 2>());
    if constexpr (N & 1) {
      constexpr u32 kLast = Offset + 4 * (N - 1);
      const u32 raw = __builtin_bswap32(value[N - 1]);
      change[kLast / 64 - Offset / 64] |= Raw(kLast) ^ raw;
      Raw(kLast) = raw;
    }
    marks |= Flag<Offset>(change[0]);
    if constexpr ((Offset + 4 * N - 1) / 64 != Offset / 64)
      marks |= Flag<Offset + 4 * N - 1>(change[1]);
  }
  template <u32 Offset, u32 N, size_t... K>
  [[gnu::always_inline]] void PutPairs(const u32 (&value)[N], u64 (&change)[2], std::index_sequence<K...>) const {
    (PutPair<Offset + 8 * K, Offset / 64>(PairInRegister(value[2 * K], value[2 * K + 1]), change), ...);
  }
  template <u32 Offset, u32 FirstLine>
  [[gnu::always_inline]] void PutPair(u64 raw, u64 (&change)[2]) const {
    const u64 other = LoadRaw<u64>(bytes + Offset) ^ raw;
    std::memcpy(bytes + Offset, &raw, 8);
    if constexpr (Offset / 64 == (Offset + 7) / 64) {
      change[Offset / 64 - FirstLine] |= other;
    } else {
      change[0] |= u32(other);
      change[1] |= other >> 32;
    }
  }
  // The tags of words 2-4 stay out of this device. (No setter marks words 0 and 1, the constants', through Dirty.)
  [[gnu::always_inline]] void Dirty(u32 /*word*/, u64) const {}
};

// SetScissorRect and its kin for the drawing device (d3d_native_state.cpp: the bodies below, one copy of each).
// They take the device as SetterHot::plain and the guest base: two registers.
void SetScissorRect(u64 plain, u8 *base, i32 left, i32 top, i32 right, i32 bottom);
void SetViewport(u64 plain, u8 *base, float x, float y, float width, float height, float min_z, float max_z);  // (x to height: numbers)
void SetViewportWords(u64 plain, u8 *base, const be_u32 *v);  // port 1723: D3DDevice_SetViewport's D3DVIEWPORT9
void SetSurfaceInfo(u64 plain, u8 *base, u32 surface);
void SetRenderTarget(u64 plain, u8 *base, u32 index, u32 surface);
void SetDepthStencilSurface(u64 plain, u8 *base, u32 surface);
void SetPredication(u64 plain, u8 *base, u32 mask);
[[gnu::always_inline]] inline void SetScissorRect(PlainDevice d, i32 left, i32 top, i32 right, i32 bottom) {
  SetScissorRect(d.id, d.base, left, top, right, bottom);
}
[[gnu::always_inline]] inline void SetViewport(PlainDevice d, float x, float y, float width, float height, float min_z,
                                               float max_z) {
  SetViewport(d.id, d.base, x, y, width, height, min_z, max_z);
}
[[gnu::always_inline]] inline void SetSurfaceInfo(PlainDevice d, u32 surface) { SetSurfaceInfo(d.id, d.base, surface); }
extern HeaderSeq g_header_seq;  // d3d_native_state.cpp

// ---------------------------------------------------------------------------
// The device's fields
// ---------------------------------------------------------------------------

// m_Pending words.
constexpr u32 kPendingStates = 2;   // the register packets
constexpr u32 kPendingFetch = 3;    // fetch constants, tessellation, points
constexpr u32 kPendingMisc = 4;     // m_MiscPacket and friends

// Render state storage in the CDevice-private area (TU3: 8 bytes further on
// than the first release from 0x2E30 to 0x3390, 4 from 0x2AC0).
constexpr u32 kBlendState = 0x2E40;       // D3D blend: src 0-4, op 5-7, dest 8-12, alpha at 16+ (katamari-nx: 0x2E50->0x2E40)
constexpr u32 kBlendFlags = 0x2E44;       // 31 blend enable, 30 separate alpha, HiZ fields (katamari-nx: 0x2E54->0x2E44)
constexpr u32 kScissorTestEnable = 0x2E48;  // katamari-nx: 0x2E58->0x2E48
constexpr u32 kColorWriteEnable = 0x2E4C;  // [4] (katamari-nx: 0x2E5C->0x2E4C)
constexpr u32 kZEnable = 0x2E5C;  // katamari-nx: 0x2E6C->0x2E5C
constexpr u32 kStencilEnable = 0x2E60;  // katamari-nx: 0x2E70->0x2E60
constexpr u32 kPointSpriteEnable = 0x2E64;  // katamari-nx: 0x2E74->0x2E64
constexpr u32 kPointSize = 0x2E6C;  // katamari-nx: 0x2E7C->0x2E6C
constexpr u32 kPointSizeMin = 0x2E70;  // katamari-nx: 0x2E80->0x2E70
constexpr u32 kPointSizeMax = 0x2E74;  // katamari-nx: 0x2E84->0x2E74
constexpr u32 kHighPrecisionBlend = 0x2EF4;  // [4] (katamari-nx: 0x2F04->0x2EF4)
constexpr u32 kPresentInterval = 0x3504;  // katamari-nx: 0x351C->0x3504
// dmc_devil-nx (527367bb): the fields d3d.h names are taken from it (its d3d_native_state.cpp does the same), so a
// port's remap of d3d.h moves them here too. The values are the same: 0x56F8, 0x3160, 0x2E24, 0x3190, 0x318C.
constexpr u32 kBehaviorFlags2 = d3d::kDeviceOffsetBehaviorFlags;  // katamari-nx: 0x5DAC->0x56F8
// Sampler state storage, a byte per sampler.
constexpr u32 kMaxAnisotropy = 0x2E8C;  // katamari-nx: 0x2E9C->0x2E8C
constexpr u32 kMaxMipLevel = 0x2EA6;  // katamari-nx: 0x2EB6->0x2EA6
constexpr u32 kMinMipLevel = 0x2EC0;  // katamari-nx: 0x2ED0->0x2EC0
constexpr u32 kZFilter = 0x2EDA;  // bit 0 mag, 1 min, 2 separate Z filtering (katamari-nx: 0x2EEA->0x2EDA)
// Viewport (SetViewport's arguments, clamped) and the register image values.
constexpr u32 kViewport = d3d::kDeviceOffsetViewport;  // x, y, width, height, min z, max z, 0 (katamari-nx: 0x3170->0x3160)
constexpr u32 kVportXScale = 0x2908;
constexpr u32 kVportZScale = 0x2918;
constexpr u32 kStreamDeclStrides = 0x2E30;  // u8[16] (katamari-nx: 0x2E40->0x2E30)
constexpr u32 kVertexDeclaration = d3d::kDeviceOffsetVertexDeclaration;  // katamari-nx: 0x2E30->0x2E24
constexpr u32 kVertexShader = d3d::kDeviceOffsetVertexShader;  // katamari-nx: 0x31A0->0x3190
constexpr u32 kPixelShader = d3d::kDeviceOffsetPixelShader;  // katamari-nx: 0x319C->0x318C
constexpr u32 kGprAllocation = 0x2AA8;
constexpr u32 kScreenExtentQueryMode = 0x2AA4;

constexpr float kInv255 = 0.003921568859368563f;  // flt_82000D08

// D3DMAXANISOTROPY to the fetch constant's aniso filter (dword_82003E38).
inline constexpr std::array<u32, 17> kAnisoFilter = {0, 0, 2, 2, 3, 3, 3, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5};
// Port 1649 (speed round, 2026-12-27): the table in one word, three bits an entry: no line of memory, and no division for the
// rest of 17 (a level is 1 to 16).
constexpr u64 kAnisoFilterBits = [] {
  u64 bits = 0;
  for (u32 k = 0; k < kAnisoFilter.size(); ++k)
    bits |= u64(kAnisoFilter[k]) << (3 * k);
  return bits;
}();
[[gnu::always_inline]] inline u32 AnisoFilterOf(u32 level) {
  if (level >= kAnisoFilter.size()) [[unlikely]]
    level %= u32(kAnisoFilter.size());
  return u32(kAnisoFilterBits >> (3 * level)) & 7;
}

[[gnu::always_inline]] inline float AsFloat(u32 bits) {
  return std::bit_cast<float>(bits);
}

constexpr u64 Bit(u32 n) {
  return u64(1) << n;
}

// The sampler's fetch constant dirty bit (D3DTag_FetchConstant).
constexpr u64 FetchBit(u32 fetch_constant) {
  return Bit(31 - fetch_constant);
}

[[gnu::always_inline]] inline u32 Fetch(u32 sampler, u32 dword) {
  return off::TextureFetch + sampler * 24 + dword * 4;
}

// ---------------------------------------------------------------------------
// Blend
// ---------------------------------------------------------------------------

// The blend state's low half in both halves; in the upper one a factor's bit 4 (a color factor's) is its bit 0 (the alpha
// factor of the same source). Port 1645 (speed round, 2026-12-27): 5 instructions for 9 (tools/tests/blend_repeat_test.py has
// it against the two steps N&B's code makes of it).
constexpr u32 BlendRepeated(u32 blend) {
  const u32 both = (blend & 0xFFFF) | blend << 16;
  const u32 color = both & 0x10100000u;
  return (both ^ color) | color >> 4;
}

// RB_BLENDCONTROL from the blend state: without separate alpha blending the
// alpha fields repeat the color ones.
[[gnu::always_inline]] inline u32 BlendControl(u32 blend, bool separate_alpha) {
  if (separate_alpha)
    return blend;
  return BlendRepeated(blend);
}

// BLENDCONTROL0-3 = value. The drawing device's (port 1402): the four words looked at together, nothing more when they hold
// it already; else one call, shared by the nine setters that come here. (The two orders N&B's setters store in give the same
// words and marks.)
void StoreBlendControl(Device d, u32 value, bool separate_order);  // d3d_native_state.cpp
void StoreBlendWords(u64 plain, u8 *base, u32 raw);                      // d3d_native_state.cpp (guest order)
[[gnu::always_inline]] inline void StoreBlendControl(PlainDevice d, u32 value, bool /*separate_order*/) {
  // (Port 1645: words 1 and 2 as one.)
  const u32 raw = __builtin_bswap32(value);
  static_assert(off::BlendControl2 == off::BlendControl1 + 4 && off::BlendControl3 == off::BlendControl1 + 8);
  if ((u64(d.Raw(off::BlendControl0) ^ raw) | (LoadRaw<u64>(d.bytes + off::BlendControl1) ^ (u64(raw) << 32 | raw)) |
       u64(d.Raw(off::BlendControl3) ^ raw)) == 0) [[likely]]
    return;
  StoreBlendWords(d.id, d.base, raw);
}

// Port 1645 (speed round, 2026-12-27): the blend state and the flags word behind it, for the drawing device: one load and one
// swap for both (there were two of the first and one of the second, each swapped). The state with the field set; the flags.
struct BlendState {
  u32 blend, flags;
};
[[gnu::always_inline]] inline BlendState SetBlendField(PlainDevice d, u32 value, u32 shift, u32 width) {
  const u64 both = kBlendFlags == kBlendState + 4 ? __builtin_bswap64(LoadRaw<u64>(d.bytes + kBlendState))
                                                  : u64(d.W(kBlendState)) << 32 | d.W(kBlendFlags);
  const u32 blend = Insert(u32(both >> 32), value, shift, width);
  if (blend != u32(both >> 32)) [[unlikely]] {
    d.Raw(kBlendState) = __builtin_bswap32(blend);
    d.Mark(TouchBit(kBlendState));
  }
  return {blend, u32(both)};
}
[[gnu::always_inline]] inline BlendState SetBlendField(Device d, u32 value, u32 shift, u32 width) {
  const u32 blend = Insert(d.W(kBlendState), value, shift, width);
  d.SetW(kBlendState, blend);
  return {blend, d.W(kBlendFlags)};
}

// SrcBlend/DestBlend/BlendOp (color): applied while blending is enabled.
template <class D>
[[gnu::always_inline]] inline void SetBlendColorField(D d, u32 value, u32 shift, u32 width) {
  const auto [blend, flags] = SetBlendField(d, value, shift, width);
  if (!(flags & 0x80000000u))
    return;
  StoreBlendControl(d, BlendControl(blend, (flags & 0x40000000u) != 0), true);
}

// The alpha fields: applied while blending with separate alpha.
template <class D>
[[gnu::always_inline]] inline void SetBlendAlphaField(D d, u32 value, u32 shift, u32 width) {
  const auto [blend, flags] = SetBlendField(d, value, shift, width);
  if (flags >> 30 != 3)
    return;
  StoreBlendControl(d, blend, true);
}

// ---------------------------------------------------------------------------
// Render states (off_82E506F0 order)
// ---------------------------------------------------------------------------

template <class D>
[[gnu::always_inline]] inline void RsNone(D, u32) {}

template <class D>
[[gnu::always_inline]] inline void RsZEnable(D d, u32 v) {  // 0x82635740
  d.SetW(kZEnable, v);
  if (!d.W(off::DepthStencil))
    v = 0;
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, 1, 1));
  d.Dirty(kPendingStates, 0x800 | 0x20000);
}
template <class D>
[[gnu::always_inline]] inline void RsZFunc(D d, u32 v) {  // 0x821CB040
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, 4, 3));
  d.Dirty(kPendingStates, 0x800 | 0x20000);
}
template <class D>
[[gnu::always_inline]] inline void RsZWriteEnable(D d, u32 v) {  // 0x82635780
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, 2, 1));
  d.Dirty(kPendingStates, 0x800);
}
template <class D>
[[gnu::always_inline]] inline void RsFillMode(D d, u32 v) {  // 0x8225D148
  d.SetW(off::ModeControl, Insert(d.W(off::ModeControl), v, 3, 8));
  d.Dirty(kPendingStates, 0x40);
}
template <class D>
[[gnu::always_inline]] inline void RsCullMode(D d, u32 v) {  // 0x8225D168
  d.SetW(off::ModeControl, (d.W(off::ModeControl) & ~7u) | (v & 7));
  d.Dirty(kPendingStates, 0x40);
}
template <class D>
[[gnu::always_inline]] inline void RsAlphaBlendEnable(D d, u32 v) {  // 0x821F9748
  const u32 flags = Insert(d.W(kBlendFlags), v, 31, 1);
  d.SetW(kBlendFlags, flags);
  u32 control = BlendControl(d.W(kBlendState), (flags & 0x40000000u) != 0);
  if (!v)
    control = 0x10001;
  StoreBlendControl(d, control, false);
}
template <class D>
[[gnu::always_inline]] inline void RsSeparateAlphaBlendEnable(D d, u32 v) {  // 0x821F96C0
  const u32 flags = Insert(d.W(kBlendFlags), v, 30, 1);
  d.SetW(kBlendFlags, flags);
  u32 control = BlendControl(d.W(kBlendState), v != 0);
  if (!(flags >> 31))
    control = 0x10001;
  StoreBlendControl(d, control, true);
}
template <class D>
[[gnu::always_inline]] inline void RsBlendFactor(D d, u32 v) {  // 0x8223D118
  d.SetF(0x28E8, float(v & 0xFF) * kInv255);           // blue
  d.SetF(0x28E4, float((v >> 8) & 0xFF) * kInv255);    // green
  d.SetF(0x28E0, float((v >> 16) & 0xFF) * kInv255);   // red
  d.SetF(0x28EC, float(v >> 24) * kInv255);            // alpha
  d.Dirty(kPendingStates, u64(0xF) << 33);
}
template <class D>
[[gnu::always_inline]] inline void RsSrcBlend(D d, u32 v) {  // 0x821FF1D0
  SetBlendColorField(d, v, 0, 5);
}
template <class D>
[[gnu::always_inline]] inline void RsDestBlend(D d, u32 v) {  // 0x821FF8D8
  SetBlendColorField(d, v, 8, 5);
}
template <class D>
[[gnu::always_inline]] inline void RsBlendOp(D d, u32 v) {  // 0x821F54F0
  SetBlendColorField(d, v, 5, 3);
}
template <class D>
[[gnu::always_inline]] inline void RsSrcBlendAlpha(D d, u32 v) {  // 0x82235CD8
  SetBlendAlphaField(d, v, 16, 5);
}
template <class D>
[[gnu::always_inline]] inline void RsDestBlendAlpha(D d, u32 v) {  // 0x821EFB00
  SetBlendAlphaField(d, v, 24, 5);
}
template <class D>
[[gnu::always_inline]] inline void RsBlendOpAlpha(D d, u32 v) {  // 0x821EE830
  SetBlendAlphaField(d, v, 21, 3);
}
template <class D>
[[gnu::always_inline]] inline void RsAlphaTestEnable(D d, u32 v) {  // 0x82635498
  d.SetW(off::ColorControl, Insert(d.W(off::ColorControl), v, 3, 1));
  d.Dirty(kPendingStates, 0x200 | 0x40000);
}
template <class D>
[[gnu::always_inline]] inline void RsAlphaRef(D d, u32 v) {  // 0x82635550
  d.SetF(0x2904, float(v) * kInv255);
  d.Dirty(kPendingStates, 0x8000000);
}
template <class D>
[[gnu::always_inline]] inline void RsAlphaFunc(D d, u32 v) {  // 0x826355B8
  d.SetW(off::ColorControl, (d.W(off::ColorControl) & ~7u) | (v & 7));
  d.Dirty(kPendingStates, 0x200);
}
template <class D>
[[gnu::always_inline]] inline void RsStencilEnable(D d, u32 v) {  // 0x826357C0
  d.SetW(kStencilEnable, v);
  if (!d.W(off::DepthStencil))
    v = 0;
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, 0, 1));
  d.Dirty(kPendingStates, 0x800 | 0x20000);
}

template <u32 Shift, u64 Bits, class D>
[[gnu::always_inline]] inline void RsDepthControlField(D d, u32 v) {
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, Shift, 3));
  d.Dirty(kPendingStates, Bits);
}

template <class D>
[[gnu::always_inline]] inline void RsTwoSidedStencilMode(D d, u32 v) {  // 0x82635800
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, 7, 1));
  d.Dirty(kPendingStates, 0x800 | 0x20000);
}
template <class D>
[[gnu::always_inline]] inline void RsStencilRef(D d, u32 v) {  // 0x826359D8
  d.SetB(0x2903, u8(v));
  d.Dirty(kPendingStates, 0x10000000);
}
template <class D>
[[gnu::always_inline]] inline void RsStencilMask(D d, u32 v) {  // 0x826359F8
  d.SetB(0x2902, u8(v));
  d.Dirty(kPendingStates, 0x10000000);
}
template <class D>
[[gnu::always_inline]] inline void RsStencilWriteMask(D d, u32 v) {  // 0x82635A18
  d.SetB(0x2901, u8(v));
  d.Dirty(kPendingStates, 0x10000000);
}
template <class D>
[[gnu::always_inline]] inline void RsCCWStencilRef(D d, u32 v) {  // 0x82635A38
  d.SetB(0x28FF, u8(v));
  d.Dirty(kPendingStates, 0x20000000);
}
template <class D>
[[gnu::always_inline]] inline void RsCCWStencilMask(D d, u32 v) {  // 0x82635A58
  d.SetB(0x28FE, u8(v));
  d.Dirty(kPendingStates, 0x20000000);
}
template <class D>
[[gnu::always_inline]] inline void RsCCWStencilWriteMask(D d, u32 v) {  // 0x82635A78
  d.SetB(0x28FD, u8(v));
  d.Dirty(kPendingStates, 0x20000000);
}
template <class D>
[[gnu::always_inline]] inline void RsClipPlaneEnable(D d, u32 v) {  // 0x8225D188
  d.SetW(off::ClipControl, (d.W(off::ClipControl) & ~0x3Fu) | v);
  d.SetW(0x28B4, v ? 0x1000u : 0u);
  d.Dirty(kPendingStates, 0x80 | Bit(44));
}
template <class D>
[[gnu::always_inline]] inline void RsPointSize(D d, u32 v) {  // 0x82635CC0
  d.SetW(kPointSize, v);
  const u16 size = u16(TruncateToI32(AsFloat(v) * 8.0f));
  d.SetH(0x2966, size);
  d.SetH(0x2964, size);
  d.Dirty(kPendingFetch, Bit(54));
}
template <class D>
[[gnu::always_inline]] inline void RsPointSizeMin(D d, u32 v) {  // 0x82635D20
  d.SetW(kPointSizeMin, v);
  d.SetH(0x296A, u16(TruncateToI32(AsFloat(v) * 16.0f)));
  d.Dirty(kPendingFetch, Bit(53));
}
template <class D>
[[gnu::always_inline]] inline void RsPointSpriteEnable(D d, u32 v) {  // 0x82635CB0
  d.SetW(kPointSpriteEnable, v);
}
template <class D>
[[gnu::always_inline]] inline void RsPointSizeMax(D d, u32 v) {  // 0x822371C0
  d.SetW(kPointSizeMax, v);
  d.SetH(0x2968, u16(TruncateToI32(AsFloat(v) * 16.0f)));
  d.Dirty(kPendingFetch, Bit(53));
}
template <class D>
[[gnu::always_inline]] inline void RsMultiSampleAntiAlias(D d, u32 v) {  // 0x82635B98
  d.SetW(off::ModeControl, Insert(d.W(off::ModeControl), v, 15, 1));
  d.Dirty(kPendingStates, 0x40);
}
template <class D>
[[gnu::always_inline]] inline void RsMultiSampleMask(D d, u32 v) {  // 0x82635BC8
  d.SetW(0x2A00, v & 0xFFFF);
  d.Dirty(kPendingMisc, 0x80000);
}
template <class D>
[[gnu::always_inline]] inline void RsScissorTestEnable(D d, u32 v) {  // 0x82635AA8
  d.SetW(kScissorTestEnable, v);
  SetScissorRect(d, i32(d.W(off::ScissorRect)), i32(d.W(off::ScissorRect + 4)),
                 i32(d.W(off::ScissorRect + 8)), i32(d.W(off::ScissorRect + 12)));
}
template <class D>
[[gnu::always_inline]] inline void RsSlopeScaleDepthBias(D d, u32 v) {  // 0x82635AC0
  const float scale = AsFloat(v) * 16.0f;
  u32 mode = d.W(off::ModeControl);
  mode = Insert(mode, (scale != 0.0f || d.F(0x2A54) != 0.0f) ? 1 : 0, 11, 1);
  const bool back = scale != 0.0f || d.F(0x2A5C) != 0.0f;
  d.SetF(0x2A50, scale);
  mode = Insert(mode, back ? 1 : 0, 12, 1);
  d.SetF(0x2A58, scale);
  d.SetW(off::ModeControl, mode);
  d.Dirty(kPendingMisc, Bit(45) | Bit(43));
  d.Dirty(kPendingStates, 0x40);
}
template <class D>
[[gnu::always_inline]] inline void RsDepthBias(D d, u32 v) {  // 0x821CAFA8
  const float bias = AsFloat(v);
  u32 mode = d.W(off::ModeControl);
  mode = Insert(mode, (d.F(0x2A50) != 0.0f || bias != 0.0f) ? 1 : 0, 11, 1);
  const bool back = d.F(0x2A58) != 0.0f || bias != 0.0f;
  d.SetF(0x2A54, bias);
  mode = Insert(mode, back ? 1 : 0, 12, 1);
  d.SetF(0x2A5C, bias);
  d.SetW(off::ModeControl, mode);
  d.Dirty(kPendingMisc, Bit(44) | Bit(42));
  d.Dirty(kPendingStates, 0x40);
}

template <u32 Target, class D>
[[gnu::always_inline]] inline void RsColorWriteEnable(D d, u32 v) {  // 0x821CAF70, 0x82635BF0, 0x82635C30, 0x82635C70
  d.SetW(kColorWriteEnable + Target * 4, v);
  if (!d.W(off::RenderTargets + Target * 4))
    v = 0;
  d.SetW(off::ColorMask, Insert(d.W(off::ColorMask), v, Target * 4, 4));
  d.Dirty(kPendingStates, Bit(37));
}

template <class D>
[[gnu::always_inline]] inline void RsTessellationMode(D d, u32 v) {  // 0x826363C8
  d.SetW(0x2978, (d.W(0x2978) & ~3u) | (v & 3));
  d.Dirty(kPendingFetch, Bit(49));
}
template <class D>
[[gnu::always_inline]] inline void RsMinTessellationLevel(D d, u32 v) {  // 0x82636358
  d.SetW(0x2980, v);
  d.Dirty(kPendingFetch, Bit(47));
}
template <class D>
[[gnu::always_inline]] inline void RsMaxTessellationLevel(D d, u32 v) {  // 0x82636390
  d.SetW(0x297C, v);
  d.Dirty(kPendingFetch, Bit(48));
}

// Wrap0-7 in PA_SU_WRAPPING0 (0x292C), Wrap8-15 in WRAPPING1 (0x2930). The
// first of each word ORs the value in unmasked, as N&B's code does.
template <u32 Index, class D>
[[gnu::always_inline]] inline void RsWrap(D d, u32 v) {  // 0x82635D88 + ...
  constexpr u32 kWord = Index < 8 ? 0x292C : 0x2930;
  constexpr u32 kShift = (Index % 8) * 4;
  u32 word = d.W(kWord);
  if constexpr (kShift == 0)
    word = (word & ~0xFu) | v;
  else if constexpr (kShift == 28)
    word = Insert(word, v, 28, 4);
  else
    word = (word & ~(0xFu << kShift)) | (v << kShift);
  d.SetW(kWord, word);
  d.Dirty(kPendingStates, Index < 8 ? 0x2000 : 0x1000);
}

template <class D>
[[gnu::always_inline]] inline void RsViewportEnable(D d, u32 v) {  // 0x821D53E8
  d.SetW(0x294C, v ? 0x43Fu : 0x400u);
  d.SetW(off::ClipControl, Insert(d.W(off::ClipControl), v ? 0 : 1, 16, 1));
  d.Dirty(kPendingStates, 0x20 | 0x80);
}

// RB_COLOR*_INFO's format for high precision blending (2, 3, 10 and 12 have
// an alternative), as HighPrecisionBlendEnable and SetRenderTarget apply it.
// 'slot' is the target's register (0, 2, 3, 4: DepthInfo sits at 1).
template <class D>
[[gnu::always_inline]] inline void ApplyHighPrecisionBlend(D d, u32 slot, u32 enable) {
  const u32 offset = off::Color0Info + slot * 4;
  const u32 info = d.W(offset);
  const u32 format = Extract(info, 16, 4);
  if (format != 2 && format != 3 && format != 10 && format != 12)
    return;
  if ((Extract(info, 19, 1) ^ enable) == 0)
    return;
  const u32 enabled = ~(enable - 1);
  const u32 low = ((format >> 1) - 3) & (enable - 1);
  u32 value = ((enabled << 16) & ((format + 3) << 17)) | (low << 16);
  value = (info & ~0xF0000u) | (value & 0xF0000u);
  d.SetW(offset, value);
  d.Dirty(kPendingStates, Bit(56 - slot));
}

template <u32 Target, class D>
[[gnu::always_inline]] inline void RsHighPrecisionBlendEnable(D d, u32 v) {  // 0x826360F8 + 0x98 * Target
  d.SetW(kHighPrecisionBlend + Target * 4, v);
  if (!d.W(off::RenderTargets + Target * 4))
    return;
  ApplyHighPrecisionBlend(d, Target ? Target + 1 : 0, v);
}

template <class D>
[[gnu::always_inline]] inline void RsHalfPixelOffset(D d, u32 v) {  // 0x82636400
  d.SetW(0x29C0, (d.W(0x29C0) & ~1u) | (v & 1));
  d.Dirty(kPendingMisc, Bit(35));
}
template <class D>
[[gnu::always_inline]] inline void RsPrimitiveResetEnable(D d, u32 v) {  // 0x82636438
  d.SetW(off::ModeControl, Insert(d.W(off::ModeControl), v, 21, 1));
  d.Dirty(kPendingStates, 0x40);
}
template <class D>
[[gnu::always_inline]] inline void RsPrimitiveResetIndex(D d, u32 v) {  // 0x82636468
  d.SetW(0x28D8, v);
  d.Dirty(kPendingStates, Bit(38));
}
template <class D>
[[gnu::always_inline]] inline void RsAlphaToMaskEnable(D d, u32 v) {  // 0x82636490
  d.SetW(off::ColorControl, Insert(d.W(off::ColorControl), v, 4, 1));
  d.Dirty(kPendingStates, 0x200);
}
template <class D>
[[gnu::always_inline]] inline void RsAlphaToMaskOffsets(D d, u32 v) {  // 0x826364C0
  d.SetW(off::ColorControl, Insert(d.W(off::ColorControl), v, 24, 8));
  d.Dirty(kPendingStates, 0x200);
}
template <class D>
[[gnu::always_inline]] inline void RsGuardBandX(D d, u32 v) {  // 0x826364E8
  d.SetW(0x29CC, v);
  d.Dirty(kPendingMisc, Bit(32));
}
template <class D>
[[gnu::always_inline]] inline void RsGuardBandY(D d, u32 v) {  // 0x82636518
  d.SetW(0x29C4, v);
  d.Dirty(kPendingMisc, Bit(34));
}
template <class D>
[[gnu::always_inline]] inline void RsDiscardBandX(D d, u32 v) {  // 0x82636548
  d.SetW(0x29D0, v);
  d.Dirty(kPendingMisc, 0x80000000u);
}
template <class D>
[[gnu::always_inline]] inline void RsDiscardBandY(D d, u32 v) {  // 0x82636570
  d.SetW(0x29C8, v);
  d.Dirty(kPendingMisc, Bit(33));
}
template <class D>
[[gnu::always_inline]] inline void RsHiStencilEnable(D d, u32 v) {  // 0x826365E0
  d.SetW(off::HiControl, Insert(d.W(off::HiControl), v, 3, 1));
  d.Dirty(kPendingStates, 0x100);
}
template <class D>
[[gnu::always_inline]] inline void RsHiStencilWriteEnable(D d, u32 v) {  // 0x82636610
  d.SetW(off::HiControl, Insert(d.W(off::HiControl), v, 2, 1));
  d.Dirty(kPendingStates, 0x100);
}
template <class D>
[[gnu::always_inline]] inline void RsHiStencilFunc(D d, u32 v) {  // 0x82636640
  d.SetW(off::HiControl, Insert(d.W(off::HiControl), v, 5, 1));
  d.Dirty(kPendingStates, 0x100);
}
template <class D>
[[gnu::always_inline]] inline void RsHiStencilRef(D d, u32 v) {  // 0x82636670
  d.SetB(0x2942, u8(v));
  d.Dirty(kPendingStates, 0x100);
}
template <class D>
[[gnu::always_inline]] inline void RsPresentInterval(D d, u32 v) {  // 0x82636690
  d.SetW(kPresentInterval, v);
}
template <class D>
[[gnu::always_inline]] inline void RsPresentImmediateThreshold(D d, u32 v) {  // 0x826366A0
  d.SetW(kBlendFlags, Insert(d.W(kBlendFlags), v, 23, 7));
}
template <class D>
[[gnu::always_inline]] inline void RsHiZEnable(D d, u32 v) {  // 0x826365A0
  d.SetW(kBlendFlags, Insert(d.W(kBlendFlags), v, 20, 3));
  d.Dirty(kPendingStates, 0x20000);
}
template <class D>
[[gnu::always_inline]] inline void RsHiZWriteEnable(D d, u32 v) {  // 0x82257938
  const u32 flags = Insert(d.W(kBlendFlags), v, 17, 3);
  d.SetW(kBlendFlags, flags);
  u64 predicated = d.Q(off::PredicatedPending2);
  if (!(d.B(off::Flags3) & 0x20) && (flags & 0xE0000) == 0x40000)
    predicated &= ~u64(0x100);
  else
    predicated |= 0x100;
  d.SetQ(off::PredicatedPending2, predicated);
  d.Dirty(kPendingStates, 0x100);
}
template <class D>
[[gnu::always_inline]] inline void RsLastPixel(D d, u32 v) {  // 0x82635660
  d.SetW(0x29B8, Insert(d.W(0x29B8), v, 10, 1));
  d.Dirty(kPendingMisc, Bit(37));
}
template <class D>
[[gnu::always_inline]] inline void RsLineWidth(D d, u32 v) {  // 0x82635698
  d.SetH(0x296E, u16(TruncateToI64(AsFloat(v) * 8.0f)));
  d.Dirty(kPendingFetch, Bit(52));
}
template <class D>
[[gnu::always_inline]] inline void RsBuffer2Frames(D d, u32 v) {  // 0x82635710
  const u32 flags = d.W(kBehaviorFlags2);
  d.SetW(kBehaviorFlags2, v ? (flags | 1) : (flags & ~1u));
}

constexpr u32 kRenderStates = 101;
template <class D>
inline constexpr void (*kRenderStateFns[kRenderStates])(D, u32) = {
    RsNone<D>, RsNone<D>, RsNone<D>, RsNone<D>, RsNone<D>, RsNone<D>, RsNone<D>, RsNone<D>, RsNone<D>, RsNone<D>,  // 0-9
    RsZEnable<D>,                                   // 10
    RsZFunc<D>,                                     // 11
    RsZWriteEnable<D>,                              // 12
    RsFillMode<D>,                                  // 13
    RsCullMode<D>,                                  // 14
    RsAlphaBlendEnable<D>,                          // 15
    RsSeparateAlphaBlendEnable<D>,                  // 16
    RsBlendFactor<D>,                               // 17
    RsSrcBlend<D>,                                  // 18
    RsDestBlend<D>,                                 // 19
    RsBlendOp<D>,                                   // 20
    RsSrcBlendAlpha<D>,                             // 21
    RsDestBlendAlpha<D>,                            // 22
    RsBlendOpAlpha<D>,                              // 23
    RsAlphaTestEnable<D>,                           // 24
    RsAlphaRef<D>,                                  // 25
    RsAlphaFunc<D>,                                 // 26
    RsStencilEnable<D>,                             // 27
    RsTwoSidedStencilMode<D>,                       // 28
    RsDepthControlField<11, 0x800 | 0x20000, D>,    // 29 StencilFail
    RsDepthControlField<17, 0x800 | 0x20000, D>,    // 30 StencilZFail
    RsDepthControlField<14, 0x800, D>,              // 31 StencilPass
    RsDepthControlField<8, 0x800, D>,               // 32 StencilFunc
    RsStencilRef<D>,                                // 33
    RsStencilMask<D>,                               // 34
    RsStencilWriteMask<D>,                          // 35
    RsDepthControlField<23, 0x800 | 0x20000, D>,    // 36 CCWStencilFail
    RsDepthControlField<29, 0x800 | 0x20000, D>,    // 37 CCWStencilZFail
    RsDepthControlField<26, 0x800, D>,              // 38 CCWStencilPass
    RsDepthControlField<20, 0x800, D>,              // 39 CCWStencilFunc
    RsCCWStencilRef<D>,                             // 40
    RsCCWStencilMask<D>,                            // 41
    RsCCWStencilWriteMask<D>,                       // 42
    RsClipPlaneEnable<D>,                           // 43
    RsPointSize<D>,                                 // 44
    RsPointSizeMin<D>,                              // 45
    RsPointSpriteEnable<D>,                         // 46
    RsPointSizeMax<D>,                              // 47
    RsMultiSampleAntiAlias<D>,                      // 48
    RsMultiSampleMask<D>,                           // 49
    RsScissorTestEnable<D>,                         // 50
    RsSlopeScaleDepthBias<D>,                       // 51
    RsDepthBias<D>,                                 // 52
    RsColorWriteEnable<0, D>,                       // 53
    RsColorWriteEnable<1, D>,                       // 54
    RsColorWriteEnable<2, D>,                       // 55
    RsColorWriteEnable<3, D>,                       // 56
    RsTessellationMode<D>,                          // 57
    RsMinTessellationLevel<D>,                      // 58
    RsMaxTessellationLevel<D>,                      // 59
    RsWrap<0, D>, RsWrap<1, D>, RsWrap<2, D>, RsWrap<3, D>, RsWrap<4, D>, RsWrap<5, D>, RsWrap<6, D>, RsWrap<7, D>,
    RsWrap<8, D>, RsWrap<9, D>, RsWrap<10, D>, RsWrap<11, D>, RsWrap<12, D>, RsWrap<13, D>, RsWrap<14, D>,
    RsWrap<15, D>,                                  // 60-75
    RsViewportEnable<D>,                            // 76
    RsHighPrecisionBlendEnable<0, D>,               // 77
    RsHighPrecisionBlendEnable<1, D>,               // 78
    RsHighPrecisionBlendEnable<2, D>,               // 79
    RsHighPrecisionBlendEnable<3, D>,               // 80
    RsHalfPixelOffset<D>,                           // 81
    RsPrimitiveResetEnable<D>,                      // 82
    RsPrimitiveResetIndex<D>,                       // 83
    RsAlphaToMaskEnable<D>,                         // 84
    RsAlphaToMaskOffsets<D>,                        // 85
    RsGuardBandX<D>,                                // 86
    RsGuardBandY<D>,                                // 87
    RsDiscardBandX<D>,                              // 88
    RsDiscardBandY<D>,                              // 89
    RsHiStencilEnable<D>,                           // 90
    RsHiStencilWriteEnable<D>,                      // 91
    RsHiStencilFunc<D>,                             // 92
    RsHiStencilRef<D>,                              // 93
    RsPresentInterval<D>,                           // 94
    RsPresentImmediateThreshold<D>,                 // 95
    RsHiZEnable<D>,                                 // 96
    RsHiZWriteEnable<D>,                            // 97
    RsLastPixel<D>,                                 // 98
    RsLineWidth<D>,                                 // 99
    RsBuffer2Frames<D>,                             // 100
};

// ---------------------------------------------------------------------------
// Sampler states (off_82E50BD0 order)
// ---------------------------------------------------------------------------

// The texture's Z filter (fetch dword 4, bits 0-1) from the min/mag filters
// in dword 3, or from the separate Z filter state when that is enabled.
[[gnu::always_inline]] inline u32 ZFilterBits(u32 dword3, u8 z_state) {
  const u32 folded = (dword3 & 0x80080000u) | ((dword3 >> 1) & 0x7FF7FFFFu);
  const u32 separate_mask = (u32(z_state) >> 2) - 1;  // 0 when separate, ~0 when not
  return ((Extract(folded, 19, 12) & separate_mask) + (u32(z_state) & ~separate_mask)) & 3;
}

template <class D>
[[gnu::always_inline]] inline void SsAddress(D d, u32 s, u32 v, u32 shift) {
  d.SetW(Fetch(s, 0), Insert(d.W(Fetch(s, 0)), v, shift, 3));
  d.Dirty(kPendingFetch, FetchBit(s));
}
template <class D>
[[gnu::always_inline]] inline void SsAddressU(D d, u32 s, u32 v) {  // 0x8224B2C0
  SsAddress(d, s, v, 10);
}
template <class D>
[[gnu::always_inline]] inline void SsAddressV(D d, u32 s, u32 v) {  // 0x821DB8C8
  SsAddress(d, s, v, 13);
}
template <class D>
[[gnu::always_inline]] inline void SsAddressW(D d, u32 s, u32 v) {  // 0x82636C30
  SsAddress(d, s, v, 16);
}
template <class D>
[[gnu::always_inline]] inline void SsBorderColor(D d, u32 s, u32 v) {  // 0x82636B90
  d.SetW(Fetch(s, 5), (d.W(Fetch(s, 5)) & ~3u) | (v ? 1u : 0u));
  d.Dirty(kPendingFetch, FetchBit(s));
}
// MagFilter (filter at dword 3 bits 19-20, aniso flag at dword 4 bit 10) and
// MinFilter (21-22, flag at 11); the aniso filter (dword 3 bits 25-27) is set
// while either is anisotropic.
void SsFilter(Device d, u32 s, u32 v, bool mag);  // d3d_native_state.cpp: with ssasr_renut_host50 N61's memo
// Port 1402 (host code round, 2026-12-27): the drawing device's: the same words worked out from the same two fetch words and two
// bytes. No memo: its test read those four and a line of its own to save the twelve instructions between.
[[gnu::always_inline]] inline void SsFilter(PlainDevice d, u32 s, u32 v, bool mag) {
  // Port 1649 (speed round, 2026-12-27): both words in one load, one test and one store. The usual sampler (neither filter
  // anisotropic, Z without a filter of its own: three bits asked for in one branch) has two fields to set and the Z filter's
  // bits straight from the two filters' low ones.
  const u32 at = Fetch(s, 3);
  const u64 raw = LoadRaw<u64>(d.bytes + at);
  const u64 both = __builtin_bswap64(raw);  // word 3 above word 4
  const u32 z = d.B(kZFilter + s);
  const u32 shift = mag ? 19 : 21;
  const u32 bit = mag ? 10 : 11;  // (of word 4: this filter is anisotropic; the other's is the bit beside it)
  u64 now;
  if (!((v | z) >> 2 | (u32(both) & (0xC00u ^ (1u << bit))))) [[likely]] {
    now = both & ~(u64(0x0E000000u | 3u << shift) << 32 | 1u << bit | 3u);
    now |= u64(v) << (32 + shift);  // (v is 0 to 3 here)
    now |= (now >> 51 & 1) | (now >> 52 & 2);
  } else {
    const u32 anisotropic = v >> 2;
    const u32 dword4 = u32(both);
    const u32 m = Extract(dword4, mag ? 11 : 10, 1) | anisotropic;
    const u32 field = m ? AnisoFilterOf(d.B(kMaxAnisotropy + s)) & ~(m - 1) : 0;
    const u32 bits = (field << (25 - shift)) | anisotropic | v;
    u32 dword3 = Insert(u32(both >> 32), bits, shift, 2);
    dword3 = (dword3 & ~0x0E000000u) | ((bits << shift) & 0x0E000000u);
    now = u64(dword3) << 32 | (Insert(dword4, anisotropic, bit, 1) & ~3u) | ZFilterBits(dword3, u8(z));
  }
  now = __builtin_bswap64(now);
  if (now == raw) [[likely]]
    return;
  std::memcpy(d.bytes + at, &now, 8);
  const u64 change = now ^ raw;
  if ((at >> 6) == ((at + 7) >> 6)) [[likely]]
    d.Mark(PlainDevice::Bit(at));
  else
    d.Mark((u32(change) ? PlainDevice::Bit(at) : 0) | (change >> 32 ? PlainDevice::Bit(at + 4) : 0));
}
template <class D>
[[gnu::always_inline]] inline void SsMagFilter(D d, u32 s, u32 v) {
  SsFilter(d, s, v, true);
}
template <class D>
[[gnu::always_inline]] inline void SsMinFilter(D d, u32 s, u32 v) {
  SsFilter(d, s, v, false);
}
template <class D>
[[gnu::always_inline]] inline void SsMipFilter(D d, u32 s, u32 v) {  // 0x8225D108
  d.SetW(Fetch(s, 3), Insert(d.W(Fetch(s, 3)), v, 23, 2));
  d.Dirty(kPendingFetch, FetchBit(s));
}
template <class D>
[[gnu::always_inline]] inline void SsMipMapLodBias(D d, u32 s, u32 v) {  // 0x82636A58
  const u32 bias = u32(TruncateToI64(AsFloat(v) * 32.0f));
  d.SetW(Fetch(s, 4), Insert(d.W(Fetch(s, 4)), bias, 12, 10));
  d.Dirty(kPendingFetch, FetchBit(s));
}
// MaxMipLevel / MinMipLevel, limited to the bound texture's own mip range.
template <class D>
[[gnu::always_inline]] inline void SsMaxMipLevel(D d, u32 s, u32 v) {  // 0x821FE6D8
  if (const u32 texture = d.W(off::Textures + s * 4)) {
    const auto *format = d.Guest(texture + 0x2C);
    u32 level = format ? Extract(*format, 2, 4) : 0;
    if (level <= v)
      level = v;
    d.SetW(Fetch(s, 4), Insert(d.W(Fetch(s, 4)), level, 2, 4));
    d.Dirty(kPendingFetch, FetchBit(s));
  }
  d.SetB(kMaxMipLevel + s, u8(v));
}
template <class D>
[[gnu::always_inline]] inline void SsMinMipLevel(D d, u32 s, u32 v) {  // 0x82636B10
  if (const u32 texture = d.W(off::Textures + s * 4)) {
    const auto *format = d.Guest(texture + 0x2C);
    u32 level = format ? Extract(*format, 6, 4) : 0;
    if (level >= v)
      level = v;
    d.SetW(Fetch(s, 4), Insert(d.W(Fetch(s, 4)), level, 6, 4));
    d.Dirty(kPendingFetch, FetchBit(s));
  }
  d.SetB(kMinMipLevel + s, u8(v));
}
template <class D>
[[gnu::always_inline]] inline void SsMaxAnisotropy(D d, u32 s, u32 v) {  // 0x82636938
  const u32 dword4 = d.W(Fetch(s, 4));
  if ((dword4 & 0x800) || (dword4 & 0x400)) {
    d.SetW(Fetch(s, 3), Insert(d.W(Fetch(s, 3)), AnisoFilterOf(v), 25, 3));
    d.Dirty(kPendingFetch, FetchBit(s));
  }
  d.SetB(kMaxAnisotropy + s, u8(v));
}
// MagFilterZ / MinFilterZ / SeparateZFilterEnable: bits 0 / 1 / 2 of the
// sampler's Z filter state, then the fetch constant's Z filter.
template <class D>
[[gnu::always_inline]] inline void SsZFilterState(D d, u32 s, u32 v, u32 bit) {  // 0x826367D8 / 0x826366F8 / 0x82636890
  const u8 z_state = u8((d.B(kZFilter + s) & ~(1u << bit)) | (v << bit));
  const u32 dword3 = d.W(Fetch(s, 3));
  d.SetW(Fetch(s, 4), (d.W(Fetch(s, 4)) & ~3u) | ZFilterBits(dword3, z_state));
  d.SetB(kZFilter + s, z_state);
  d.Dirty(kPendingFetch, FetchBit(s));
}
template <class D>
[[gnu::always_inline]] inline void SsMagFilterZ(D d, u32 s, u32 v) {
  SsZFilterState(d, s, v, 0);
}
template <class D>
[[gnu::always_inline]] inline void SsMinFilterZ(D d, u32 s, u32 v) {
  SsZFilterState(d, s, v, 1);
}
template <class D>
[[gnu::always_inline]] inline void SsSeparateZFilterEnable(D d, u32 s, u32 v) {
  SsZFilterState(d, s, v, 2);
}
template <class D>
[[gnu::always_inline]] inline void SsTrilinearThreshold(D d, u32 s, u32 v) {  // 0x82636C80
  d.SetW(Fetch(s, 5), Insert(d.W(Fetch(s, 5)), v, 3, 2));
  d.Dirty(kPendingFetch, FetchBit(s));
}
template <class D>
[[gnu::always_inline]] inline void SsAnisotropyBias(D d, u32 s, u32 v) {  // 0x826369B0
  const u32 bias = u32(TruncateToI64(AsFloat(v) * -8.0f));
  d.SetW(Fetch(s, 5), Insert(d.W(Fetch(s, 5)), bias, 5, 4));
  d.Dirty(kPendingFetch, FetchBit(s));
}
template <class D>
[[gnu::always_inline]] inline void SsHGradientExpBias(D d, u32 s, u32 v) {  // 0x82636CD8
  d.SetW(Fetch(s, 4), Insert(d.W(Fetch(s, 4)), v, 22, 5));
  d.Dirty(kPendingFetch, FetchBit(s));
}
template <class D>
[[gnu::always_inline]] inline void SsVGradientExpBias(D d, u32 s, u32 v) {  // 0x82636D30
  d.SetW(Fetch(s, 4), Insert(d.W(Fetch(s, 4)), v, 27, 5));
  d.Dirty(kPendingFetch, FetchBit(s));
}
template <class D>
[[gnu::always_inline]] inline void SsWhiteBorderColorW(D d, u32 s, u32 v) {  // 0x82636D88
  d.SetW(Fetch(s, 5), Insert(d.W(Fetch(s, 5)), v, 2, 1));
  d.Dirty(kPendingFetch, FetchBit(s));
}
template <class D>
[[gnu::always_inline]] inline void SsPointBorderEnable(D d, u32 s, u32 v) {  // 0x82636DE0
  d.SetW(Fetch(s, 1), Insert(d.W(Fetch(s, 1)), v ? 0 : 1, 11, 1));
  d.Dirty(kPendingFetch, FetchBit(s));
}

constexpr u32 kSamplerStates = 20;
constexpr u32 kTextureSamplers = 26;
template <class D>
inline constexpr void (*kSamplerStateFns[kSamplerStates])(D, u32, u32) = {
    SsAddressU<D>,             // 0
    SsAddressV<D>,             // 1
    SsAddressW<D>,             // 2
    SsBorderColor<D>,          // 3
    SsMagFilter<D>,            // 4
    SsMinFilter<D>,            // 5
    SsMipFilter<D>,            // 6
    SsMipMapLodBias<D>,        // 7
    SsMaxMipLevel<D>,          // 8
    SsMaxAnisotropy<D>,        // 9
    SsMagFilterZ<D>,           // 10
    SsMinFilterZ<D>,           // 11
    SsSeparateZFilterEnable<D>,  // 12
    SsMinMipLevel<D>,          // 13
    SsTrilinearThreshold<D>,   // 14
    SsAnisotropyBias<D>,       // 15
    SsHGradientExpBias<D>,     // 16
    SsVGradientExpBias<D>,     // 17
    SsWhiteBorderColorW<D>,    // 18
    SsPointBorderEnable<D>,    // 19
};

// ---------------------------------------------------------------------------
// The other setters, for either device
// ---------------------------------------------------------------------------
// Port 1404 (host code round, 2026-12-27): out of d3d_native_state.cpp, one text for both. For the general device each word is
// set on its own, as before renut_host_round3 (A/B 735-744: whose switches off now mean the general way); the drawing one's
// SetWords is their grouped compare.

template <class D>
[[gnu::always_inline]] inline bool BoundSurfacesTiled(D d) {  // TilingBoundSurfaces
  const u8 flags = d.B(off::Flags);
  if (!(flags & 0x30))  // (neither way is the usual one: a game that draws its main pass in tiles has both every frame)
    return false;
  if (flags & 0x10)
    return true;
#if defined(__SWITCH__)
  if constexpr (std::is_same_v<D, PlainDevice>) {  // port 1645: the four targets at once (20 instructions and 8 branches less)
    static_assert(off::DepthStencil == off::RenderTargets + 16);
    const uint32x4_t bound = vld1q_u32(reinterpret_cast<const u32 *>(d.bytes + off::RenderTargets));
    const uint32x4_t tiling = vld1q_u32(reinterpret_cast<const u32 *>(d.bytes + off::TilingSurfaces));
    const uint32x4_t other = vbicq_u32(bound, vceqq_u32(bound, tiling));  // (0 where there is none, or the tiling's)
    const u32 depth = d.Raw(off::DepthStencil);
    return !vgetq_lane_u64(vreinterpretq_u64_u32(vpmaxq_u32(other, other)), 0) &&
           (!depth || depth == d.Raw(off::TilingSurfaces + 16));
  }
#endif
  for (u32 i = 0; i < 5; ++i) {
    const u32 bound = d.W(off::RenderTargets + i * 4);  // 4 targets, then depth
    if (bound && bound != d.W(off::TilingSurfaces + i * 4))
      return false;
  }
  return true;
}

template <class D>
[[gnu::always_inline]] inline void TilePredicatedFlag(D d) {  // UpdateTilePredicated
  const u8 flags = d.B(off::Flags);
  const bool predicated = !(flags & 0x0C) && !d.W(off::PredicationSet) && !d.B(off::NoTilePredication) &&
                          BoundSurfacesTiled(d);
  d.SetB(off::Flags, u8((flags & 0xFE) | (predicated ? 1 : 0)));
}

// The window scissor: the rect (while ScissorTestEnable) within the viewport (x1, y1, width, height).
template <class D>
[[gnu::always_inline]] inline void WindowScissor(D d, i32 x1, i32 y1, i32 width, i32 height, i32 left, i32 top, i32 right,
                                                 i32 bottom) {
  i32 x2 = width + x1;
  i32 y2 = height + y1;
  if (d.W(kScissorTestEnable)) {
    x1 = x1 <= left ? left : x1;
    y1 = y1 <= top ? top : y1;
    x2 = x2 >= right ? right : x2;
    y2 = y2 >= bottom ? bottom : y2;
  }
  const u32 window[2] = {Insert(Insert(d.W(off::WindowScissorTL), u32(y1), 16, 15), u32(x1), 0, 15),
                         Insert(Insert(d.W(off::WindowScissorBR), u32(y2), 16, 15), u32(x2), 0, 15)};
  d.SetWords(off::WindowScissorTL, window);  // TL, BR (contiguous)
}

#if defined(__SWITCH__)
// Port 1409 (host code round, 2026-12-27): SetScissorRect for the drawing device in vector registers: the scalar form moved each of
// the viewport's words from the floating point registers to the general ones and gathered them again. The same operations
// on the same single floats and 32-bit integers as the body below (the other devices' and Windows' text). SetViewport stays
// scalar: in vector registers it had 31 instructions less and took longer (llvm-mca, Cortex-A57: 134 cycles for 76).
[[gnu::always_inline]] inline uint8x16_t Swapped(uint8x16_t v) { return vrev32q_u8(v); }
[[gnu::always_inline]] inline uint8x8_t Swapped(uint8x8_t v) { return vrev32_u8(v); }
// WindowScissor: 'corner' x1 and y1, 'end' x2 and y2, cut to 'rect' while ScissorTestEnable.
[[gnu::always_inline]] inline void PlainWindow(PlainDevice d, int32x2_t corner, int32x2_t end, int32x4_t rect) {
  if (d.Raw(kScissorTestEnable)) {
    corner = vmax_s32(corner, vget_low_s32(rect));
    end = vmin_s32(end, vget_high_s32(rect));
  }
  // The low halves of x1, y1, x2, y2 are the two words (y above x, 15 bits each: bits 15 and 31 stay the device's).
  static_assert(off::WindowScissorBR == off::WindowScissorTL + 4);
  const uint8x8_t words = Swapped(vreinterpret_u8_s16(vmovn_s32(vcombine_s32(corner, end))));
  u8 *const at = d.bytes + off::WindowScissorTL;
  const u64 is = LoadRaw<u64>(at);
  const u64 change = (is ^ vget_lane_u64(vreinterpret_u64_u8(words), 0)) & 0xFF7FFF7FFF7FFF7Full;
  if (change) [[unlikely]] {
    PlainDevice::StorePair(at, is ^ change);
    d.Mark(TouchBit(off::WindowScissorTL) | TouchBit(off::WindowScissorBR));  // (one line here; a port's layout may have two)
  }
}

[[gnu::always_inline]] inline void PlainScissorRect(PlainDevice d, i32 left, i32 top, i32 right, i32 bottom) {
  const u32 rect[4] = {u32(left), u32(top), u32(right), u32(bottom)};
  d.SetWords(off::ScissorRect, rect);
  const float32x4_t viewport = vreinterpretq_f32_u8(Swapped(vld1q_u8(d.bytes + kViewport)));
  // TruncateToI32: a NaN is the most negative number.
  const int32x4_t at = vbslq_s32(vceqq_f32(viewport, viewport), vcvtq_s32_f32(viewport), vdupq_n_s32(INT32_MIN));
  const int32x4_t cut = vreinterpretq_s32_u64(
      vcombine_u64(vcreate_u64(u64(rect[1]) << 32 | rect[0]), vcreate_u64(u64(rect[3]) << 32 | rect[2])));
  PlainWindow(d, vget_low_s32(at), vadd_s32(vget_low_s32(at), vget_high_s32(at)), cut);
}
#endif

template <class D>
[[gnu::always_inline]] inline void ScissorRectBody(D d, i32 left, i32 top, i32 right, i32 bottom) {
#if defined(__SWITCH__)
  if constexpr (std::is_same_v<D, PlainDevice>)
    return PlainScissorRect(d, left, top, right, bottom);
#endif
  const u32 rect[4] = {u32(left), u32(top), u32(right), u32(bottom)};
  d.SetWords(off::ScissorRect, rect);
  WindowScissor(d, TruncateToI32(d.F(kViewport)), TruncateToI32(d.F(kViewport + 4)), TruncateToI32(d.F(kViewport + 8)),
                TruncateToI32(d.F(kViewport + 12)), left, top, right, bottom);
}

// TruncateToI32 of a value that is a number (port 1404): the test for a NaN falls away.
[[gnu::always_inline]] inline i32 TruncateNumber(float value) {
#if defined(__SWITCH__)
  i32 r;
  asm("fcvtzs %w0, %s1" : "=r"(r) : "w"(value));
  return r;
#else
  return TruncateToI32(value);
#endif
}
// SetViewport's x, y, width and height: the drawing device's callers (the hook of the integer form, SurfaceInfoBody) make
// them of integers or constants: numbers. The general way has the float form's too (D3D_SetViewport).
template <class D>
[[gnu::always_inline]] inline i32 TruncateRect(float value) {
  if constexpr (std::is_same_v<D, PlainDevice>)
    return TruncateNumber(value);
  else
    return TruncateToI32(value);
}

// Port 1646 (speed round, 2026-12-27): a pass begins with SetRenderTarget and SetSurfaceInfo, a few times a frame each. What
// they cost is code out of the cache more than work: half of their samples stand on the first instruction of a function
// or of a block jumped to. For the drawing device each is one straight piece now, without the blocks to the side a changed
// word went to (they do change words): the same words in the same places as the bodies further down (the other devices'),
// and the same lines marked. (Tried for SetViewport and SetDepthStencilSurface too, for SetViewport twice: more cycles, by
// llvm-mca, in this form, and in vector registers the viewport 110 for 76. They stay as they were.)
//
// Port 1722: SetSurfaceInfo(surface) whole. It ends in SetViewport(0, 0, 65535, 65535, 0, 1) under a scissor of the same size, so
// the viewport and the window are the size of the surface drawn to ('bound': the first target, else the depth surface) and
// nothing has to be cut, whether the scissor test is on or not. 1646 went to SetViewport for it: 40 instructions more than before.
// 'tiled': BoundSurfacesTiled.
[[gnu::always_inline]] inline void PlainSurfaceReset(PlainDevice d, u32 surface, u32 bound, bool tiled, u64 &marks) {
  const u32 info = d.Guest(surface)[6];
  const u32 msaa = Extract(info, 16, 2);
  d.Put<0x29BC>(msaa == 0 ? 0u : msaa == 1 ? 0x8001u : 0xC003u, marks);
  d.Put<off::SurfaceInfo>(info, marks);
  constexpr u32 kOne = 0x3F800000u, kMost = 0xFFFFu;  // 1.0f; the scissor's right and bottom
  if (!bound) [[unlikely]] {  // (no viewport without a surface)
    const u32 rect[4] = {0u, 0u, kMost, kMost};
    return d.PutWords<off::ScissorRect>(rect, marks);
  }
  const u32 size = d.Guest(bound)[9];
  i32 width = i32((size >> 18) + 1), height = i32(Extract(size, 3, 15) + 1);  // 1 to 16384, 1 to 32768
  if (tiled) {
    width = std::min(i32(d.W(off::TilingExtent)), i32(kMost));
    height = std::min(i32(d.W(off::TilingExtent + 4)), i32(kMost));
    if ((width | height) < 0)
      width = height = 0;
  }
  const u32 w = std::bit_cast<u32>(float(width)), h = std::bit_cast<u32>(float(height));
  // (0 to 65535: half of one is an exponent less, of 0 it is 0)
  const u32 half_w = width ? w - 0x00800000u : 0u, half_h = height ? h - 0x00800000u : 0u;
  if constexpr (off::ScissorRect == kViewport + 28) {
    const u32 words[11] = {0u, 0u, w, h, 0u, kOne, 0u, 0u, 0u, kMost, kMost};
    d.PutWords<kViewport>(words, marks);
  } else {
    const u32 viewport[7] = {0u, 0u, w, h, 0u, kOne, 0u}, rect[4] = {0u, 0u, kMost, kMost};
    d.PutWords<kViewport>(viewport, marks);
    d.PutWords<off::ScissorRect>(rect, marks);
  }
  d.Put<off::WindowScissorTL>(d.W(off::WindowScissorTL) & 0x80008000u, marks);
  d.Put<off::WindowScissorBR>((d.W(off::WindowScissorBR) & 0x80008000u) | (u32(height) & 0x7FFF) << 16 | (u32(width) & 0x7FFF), marks);
  const u32 scale[6] = {half_w, half_w, half_h ^ 0x80000000u, half_h, kOne, 0u};
  d.PutWords<kVportXScale>(scale, marks);
}
// The flags byte with bit 0 as TilePredicatedFlag sets it.
[[gnu::always_inline]] inline u8 PlainTilePredicated(PlainDevice d, bool tiled) {
  const u8 flags = d.B(off::Flags);
  const bool predicated = tiled && !(flags & 0x0C) && !d.Raw(off::PredicationSet) && !d.B(off::NoTilePredication);
  return u8((flags & 0xFE) | u8(predicated));
}

template <class D>
[[gnu::always_inline]] inline void ViewportBody(D d, float x, float y, float width, float height, float min_z, float max_z) {
  u32 surface = d.W(off::RenderTargets);
  if (!surface)
    surface = d.W(off::DepthStencil);
  if (!surface)
    return;
  i32 surface_width, surface_height;
  if (BoundSurfacesTiled(d)) {
    surface_width = i32(d.W(off::TilingExtent));
    surface_height = i32(d.W(off::TilingExtent + 4));
  } else {
    const be_u32 *const size = d.Guest(surface + 0x24);
    const u32 s = size ? u32(*size) : 0;
    surface_width = i32((s >> 18) + 1);
    surface_height = i32(Extract(s, 3, 15) + 1);
  }
  const i32 ix = TruncateRect<D>(x);
  const i32 iy = TruncateRect<D>(y);
  const i32 wanted_right = TruncateRect<D>(width) + ix;
  const i32 wanted_bottom = TruncateRect<D>(height) + iy;
  const i32 right = wanted_right < surface_width ? wanted_right : surface_width;
  const i32 bottom = wanted_bottom < surface_height ? wanted_bottom : surface_height;
  i32 clamped_width = right - ix;
  i32 clamped_height = bottom - iy;
  if ((clamped_width | clamped_height) < 0) {
    clamped_width = 0;
    clamped_height = 0;
  }
  const float fw = float(clamped_width);
  const float fh = float(clamped_height);
  const u32 viewport[7] = {std::bit_cast<u32>(x),     std::bit_cast<u32>(y),     std::bit_cast<u32>(fw), std::bit_cast<u32>(fh),
                           std::bit_cast<u32>(min_z), std::bit_cast<u32>(max_z), 0u};
  d.SetWords(kViewport, viewport);
  // SetScissorRect with the rect the device holds: the rect stays, the window follows the viewport just written.
  WindowScissor(d, ix, iy, TruncateNumber(fw), TruncateNumber(fh), i32(d.W(off::ScissorRect)), i32(d.W(off::ScissorRect + 4)),
                i32(d.W(off::ScissorRect + 8)), i32(d.W(off::ScissorRect + 12)));
  const float half_width = fw * 0.5f;
  const float half_height = fh * 0.5f;
  const u32 scale[6] = {std::bit_cast<u32>(half_width),   std::bit_cast<u32>(half_width + x),
                        std::bit_cast<u32>(-half_height), std::bit_cast<u32>(half_height + y),
                        std::bit_cast<u32>(max_z - min_z), std::bit_cast<u32>(min_z)};
  d.SetWords(kVportXScale, scale);  // XScale, XOffset, YScale, YOffset, ZScale (+0x10), ZOffset
  d.Dirty(kPendingStates, 0x07E00000);
}

#if defined(__SWITCH__)
// Port 1723 (speed round, 2026-12-27): D3DDevice_SetViewport for the drawing device, from the game's six words themselves.
// The hook made floats of the four integers, SetViewport integers of the floats, and floats again of what it had cut. Here the
// cut is made in the integers, two words in a register, and the words are written and marked in one piece (Put's way: a
// viewport nearly always changes something). False, with nothing written: the other way has to do it (a number of 32768 or more,
// a viewport that begins outside the surface, no surface).
[[gnu::always_inline]] inline bool PlainViewportWords(PlainDevice d, const u8 *v) {
  static_assert(off::WindowScissorBR == off::WindowScissorTL + 4);
  const auto host = [](u64 raw) {  // two words: the first in the low half
    __asm__("rev32 %0, %0" : "+r"(raw));
    return raw;
  };
  const auto two = [](u32 low, u32 high) { return u64(high) << 32 | low; };
  constexpr u64 kLarge = 0xFFFF8000FFFF8000ull;
  const u64 at = host(LoadRaw<u64>(v)), asked = host(LoadRaw<u64>(v + 8)), depths = LoadRaw<u64>(v + 16);  // x y, width height, z
  u32 surface = d.Raw(off::RenderTargets);
  if (!surface) {
    surface = d.Raw(off::DepthStencil);
    if (!surface) [[unlikely]]
      return false;
  }
  u64 size;
  if (BoundSurfacesTiled(d)) {
    size = host(LoadRaw<u64>(d.bytes + off::TilingExtent));
  } else {
    const u32 s = d.Guest(__builtin_bswap32(surface))[9];
    size = two((s >> 18) + 1, Extract(s, 3, 15));
    size += 1ull << 32;
  }
  // (a surface 32768 high goes the other way too)
  if ((at | asked | size) & kLarge) [[unlikely]]
    return false;
  const u32 x = u32(at), y = u32(at >> 32);
  const u32 right = std::min(x + u32(asked), u32(size)), bottom = std::min(y + u32(asked >> 32), u32(size >> 32));
  if (right < x || bottom < y) [[unlikely]]
    return false;
  const u64 cut = two(right - x, bottom - y);
  u64 marks = 0;
  // The window: y above x, 15 bits each, first the corner, then the end; bits 15 and 31 stay the device's.
  u64 window = two(y << 16 | x, bottom << 16 | right);
  if (d.Raw(kScissorTestEnable)) {
    const i32 left = d.W(off::ScissorRect), top = d.W(off::ScissorRect + 4);
    const i32 to_right = d.W(off::ScissorRect + 8), to_bottom = d.W(off::ScissorRect + 12);
    const u32 x1 = u32(std::max(i32(x), left)), y1 = u32(std::max(i32(y), top));
    const u32 x2 = u32(std::min(i32(right), to_right)), y2 = u32(std::min(i32(bottom), to_bottom));
    window = two((y1 & 0x7FFF) << 16 | (x1 & 0x7FFF), (y2 & 0x7FFF) << 16 | (x2 & 0x7FFF));
  }
  const u64 window_is = LoadRaw<u64>(d.bytes + off::WindowScissorTL);
  const u64 window_other = (window_is ^ host(window)) & 0xFF7FFF7FFF7FFF7Full;
  const u64 window_new = window_is ^ window_other;
  std::memcpy(d.bytes + off::WindowScissorTL, &window_new, 8);
  if constexpr (off::WindowScissorTL / 64 == off::WindowScissorBR / 64) {
    marks |= PlainDevice::Flag<off::WindowScissorTL>(window_other);
  } else {
    marks |= PlainDevice::Flag<off::WindowScissorTL>(u32(window_other)) | PlainDevice::Flag<off::WindowScissorBR>(window_other >> 32);
  }
  // (Registers of two words: what puts four together takes three steps on this processor.)
  const float32x2_t from = vcvt_f32_u32(vcreate_u32(at)), extent = vcvt_f32_u32(vcreate_u32(cut));
  const float32x2_t half = vcvt_n_f32_u32(vcreate_u32(cut), 1);  // (half of it, exactly)
  const float32x2_t middle = vadd_f32(half, from);
  const float32x2_t z = vreinterpret_f32_u8(vrev32_u8(vcreate_u8(depths)));  // min, max
  const float32x2_t span = vsub_f32(vrev64_f32(z), z);                       // max - min
  const auto put = [](u8 *to, float32x2_t value) {  // the two words written; what was other there
    const uint8x8_t raw = vrev32_u8(vreinterpret_u8_f32(value)), other = veor_u8(vld1_u8(to), raw);
    vst1_u8(to, raw);
    return vreinterpret_u64_u8(other);
  };
  u8 *const view_at = d.bytes + kViewport, *const scale_at = d.bytes + kVportXScale;
  const uint64x1_t view_other = vorr_u64(put(view_at, from), put(view_at + 8, extent));
  // XScale, XOffset; YScale (down is up: negative), YOffset; ZScale, ZOffset
  const uint64x1_t scale_other = vorr_u64(vorr_u64(put(scale_at, vzip1_f32(half, middle)), put(scale_at + 8, vzip2_f32(vneg_f32(half), middle))),
                                          put(scale_at + 16, vzip1_f32(span, z)));
  // min z and max z as they came; the word behind them is 0
  const u64 view_change = vget_lane_u64(view_other, 0) | (LoadRaw<u64>(view_at + 16) ^ depths) | d.Raw(kViewport + 24);
  const u64 scale_change = vget_lane_u64(scale_other, 0);
  std::memcpy(view_at + 16, &depths, 8);
  d.Raw(kViewport + 24) = 0;
  constexpr bool kOneLineEach = kViewport / 64 == (kViewport + 27) / 64 && kVportXScale / 64 == (kVportXScale + 23) / 64;
  if constexpr (kOneLineEach) {
    marks |= PlainDevice::Flag<kViewport>(view_change) | PlainDevice::Flag<kVportXScale>(scale_change);
  } else {  // (a port's layout: both lines of a group that holds a change)
    if (view_change)
      marks |= TouchBit(kViewport) | TouchBit(kViewport + 27);
    if (scale_change)
      marks |= TouchBit(kVportXScale) | TouchBit(kVportXScale + 23);
  }
  d.Mark(marks);
  return true;
}
#endif

template <class D>
[[gnu::always_inline]] inline void SurfaceInfoBody(D d, u32 surface) {
  const be_u32 *const s = surface ? d.Guest(surface) : nullptr;
  if (!s)
    return;
  if constexpr (std::is_same_v<D, PlainDevice>) {  // port 1722
    const u32 target = d.W(off::RenderTargets);
    u64 marks = 0;
    PlainSurfaceReset(d, surface, target ? target : d.W(off::DepthStencil), BoundSurfacesTiled(d), marks);
    return d.Mark(marks);
  }
  const u32 info = s[6];
  const u32 msaa = Extract(info, 16, 2);
  d.SetW(0x29BC, msaa == 0 ? 0u : msaa == 1 ? 0x8001u : 0xC003u);
  d.SetW(off::SurfaceInfo, info);
  d.Dirty(kPendingStates, Bit(57));
  d.Dirty(kPendingMisc, Bit(36));
  const u32 rect[4] = {0u, 0u, 0xFFFFu, 0xFFFFu};
  d.SetWords(off::ScissorRect, rect);
  SetViewport(d, 0.0f, 0.0f, 65535.0f, 65535.0f, 0.0f, 1.0f);  // unk_820018DC
}

// Port 1646: SetRenderTarget(0, surface) for the drawing device.
[[gnu::always_inline]] inline void PlainFirstTarget(PlainDevice d, u32 surface) {
  u64 marks = 0;
  d.Put<off::RenderTargets>(surface, marks);
  u32 enable = 0;
  u8 flags3 = d.B(off::Flags3) & 0xF7;
  if (surface) [[likely]] {
    enable = d.W(kColorWriteEnable);
    const u32 info = d.Guest(surface)[7];
    d.Put<off::Color0Info>(info, marks);
    ApplyHighPrecisionBlend(d, 0, d.W(kHighPrecisionBlend));
    // (5, 7 and 15: the float formats)
    flags3 |= u8((0x80A0u >> Extract(info, 16, 4)) & 1) << 3;
  }
  d.PutByte<off::Flags3>(flags3, marks);
  d.Put<off::ColorMask>(Insert(d.W(off::ColorMask), enable, 0, 4), marks);
  // (TilePredicatedFlag comes after SetSurfaceInfo there: neither reads what the other writes.)
  const bool tiled = BoundSurfacesTiled(d);  // (port 1722: once for both that ask)
  d.PutByte<off::Flags>(PlainTilePredicated(d, tiled), marks);
  const u32 sized = surface ? surface : d.W(off::DepthStencil);
  if (sized) [[likely]]
    PlainSurfaceReset(d, sized, sized, tiled, marks);  // (the first target is 'surface' by now)
  d.Mark(marks);
}

template <class D>
[[gnu::always_inline]] inline void RenderTargetBody(D d, u32 index, u32 surface) {
  if (index >= 4)
    return;
  if constexpr (std::is_same_v<D, PlainDevice>) {
    if (!index)
      return PlainFirstTarget(d, surface);
  }
  d.SetW(off::RenderTargets + index * 4, surface);
  u32 enable = d.W(kColorWriteEnable + index * 4);
  const be_u32 *const s = surface ? d.Guest(surface) : nullptr;
  if (s) {
    const u32 slot = index ? index + 1 : 0;
    d.SetW(off::Color0Info + slot * 4, s[7]);
    d.Dirty(kPendingStates, Bit(56 - slot));
    ApplyHighPrecisionBlend(d, slot, d.W(kHighPrecisionBlend + index * 4));
  }
  if (index == 0) {
    u8 flags3 = d.B(off::Flags3) & 0xF7;
    if (s) {
      const u32 format = (u32(s[7]) >> 16) & 0xF;
      if (format == 5 || format == 7 || format == 15) {
        flags3 |= 8;
        d.Dirty(kPendingStates, 0x100000);
      }
    }
    d.SetB(off::Flags3, flags3);
    const u32 sized = s ? surface : d.W(off::DepthStencil);
    if (sized)
      SetSurfaceInfo(d, sized);
    TilePredicatedFlag(d);
  }
  if (!surface)
    enable = 0;
  d.SetW(off::ColorMask, Insert(d.W(off::ColorMask), enable, index * 4, 4));
  d.Dirty(kPendingStates, Bit(37));
}

template <class D>
[[gnu::always_inline]] inline void DepthStencilBody(D d, u32 surface) {
  d.SetW(off::DepthStencil, surface);
  u32 control = d.W(off::DepthControl) & ~3u;
  if (const be_u32 *const s = surface ? d.Guest(surface) : nullptr) {
    if (!d.W(off::RenderTargets))
      SetSurfaceInfo(d, surface);
    d.SetW(off::DepthInfo, s[7]);
    const u32 hi_control = s[8];
    d.SetW(off::HiControl, hi_control);
    d.SetB(off::Flags2, u8(Insert(d.B(off::Flags2), hi_control, 5, 1)));
    if ((d.B(off::Flags3) & 0x20) && BoundSurfacesTiled(d))
      d.SetW(off::SurfaceInfo, Insert(d.W(off::SurfaceInfo), d.W(off::OnePassPitch), 18, 14));
    d.Dirty(kPendingStates, Bit(55) | 0x100 | 0x20000);
    control |= (d.W(kZEnable) & 1) << 1 | (d.W(kStencilEnable) & 1);
  } else {
    d.SetW(off::HiControl, d.W(off::HiControl) & ~0xFu);
    d.SetB(off::Flags2, d.B(off::Flags2) & 0xDF);
    d.Dirty(kPendingStates, 0x100);
  }
  TilePredicatedFlag(d);
  d.SetW(off::DepthControl, control);
  d.Dirty(kPendingStates, 0x800 | 0x20000);
}

template <class D>
[[gnu::always_inline]] inline void PredicationBody(D d, u32 mask) {
  // Predication, RunPredicationState, PredicationSet (contiguous) and TilePredication, RunPredication (contiguous).
  const u32 first[3] = {mask ? mask : ~0u, 0u, mask ? 1u : 0u};
  d.SetWords(off::Predication, first);
  if (!mask)
    TilePredicatedFlag(d);
  else
    d.SetB(off::Flags, d.B(off::Flags) & 0xFE);
  const u32 second[2] = {mask, 0u};
  d.SetWords(off::TilePredication, second);
}

// ---------------------------------------------------------------------------
// SetTexture, SetStreamSource and SetIndices on the drawing device
// ---------------------------------------------------------------------------
// Port 1403 (host code round, 2026-12-27): with every item on (A/B 595, 598, 607, 719, 744 and 758, ssasr_renut_host50 H19 and
// H72: PublishPlainDevice). 'false': nothing done, the general setter has to (an argument out of range). When the header
// list says another header is due, the same setter out of the way looks for the place first (Look).

// The next headers asked for (HeaderSeq). A header may cross a line: the fence words are at +8, a buffer's address words
// at +24, a texture's fetch words end at +52.
[[gnu::always_inline]] inline void AskForHeader(PlainDevice d, u32 va) {
  const u8 *const at = d.Guest<u8>(va);
  __builtin_prefetch(at);
  __builtin_prefetch(at + 48);
}

// The header list's step for a call that reads the header at 'va' (not 0). False: not where the list has it (Look finds it).
template <bool Look>
[[gnu::always_inline]] inline bool NoteHeader(PlainDevice d, u32 va) {
  HeaderSeq &seq = g_header_seq;
  state_census::Add(Look ? state_census::kHeaderLooked : state_census::kHeaderCalls);
  if constexpr (Look) {
    const HeaderSeq::Ahead ahead = seq.Note(va);
    if (ahead.next)
      AskForHeader(d, ahead.next);
    if (ahead.next2)
      AskForHeader(d, ahead.next2);
    return true;
  } else {
    u32 ahead;
    if (!seq.Step(va, &ahead)) [[unlikely]]
      return false;
    AskForHeader(d, ahead);
    return true;
  }
}
// Port 1831: whether a setter that brings something new asks for what the draw will look up of it.
[[gnu::always_inline]] inline bool AsksForRecords() { return (g_setter_hot.round4 & kRound4AskRecords) != 0; }
[[gnu::noinline]] void SetTextureLook(u64 plain, u8 *base, u32 sampler, u32 texture);  // d3d_native_state.cpp, the two
[[gnu::noinline]] void SetStreamSourceLook(u64 plain, u8 *base, u32 stream, u32 vertex_buffer, u32 offset, u32 stride);

// TagResourceFence for the previous resource (not 0): its Fence word is the device's fence.
// Port 1644 (speed round, 2026-12-27): written without a look at what it is (H19 compared, to leave the line clean). The look
// was all a setter read of the previous resource, a line of its own that is often out of the cache by the time the resource
// is let go: the call waited for it (SetIndices: 5 of its 18 samples), and the header lists carried it only to have it here in
// time. A store waits for nothing, the line comes while the thread goes on. The same word is there afterwards, always.
[[gnu::always_inline]] inline void TagPrevious(PlainDevice d, u32 previous) {
  const u32 fence = d.Raw(off::FenceTag);  // (guest order, both)
  if (fence) [[likely]]
    const_cast<u32 *>(d.Guest<u32>(previous))[2] = fence;
}

template <bool Look = false>
[[gnu::always_inline]] inline bool PlainSetTexture(PlainDevice d, u32 sampler, u32 texture) {
  if (sampler >= kTextureSamplers) [[unlikely]]
    return false;
  const u32 slot = off::Textures + sampler * 4;
  const u32 previous = d.W(slot);
  if (texture) {
    if (!NoteHeader<Look>(d, texture)) [[unlikely]] {
      SetTextureLook(d.id, d.base, sampler, texture);
      return true;
    }
    const u32 fetch = Fetch(sampler, 0);
    u8 *const at = d.bytes + fetch;
    const TextureFetchChange change =
        ChangedFetchWords(d.Guest<u8>(texture), at, d.B(kMaxMipLevel + sampler), d.B(kMinMipLevel + sampler));
    if (change.pair[0] | change.pair[1] | change.pair[2]) {
      u64 marks = 0;  // (a line ends between two pairs or nowhere: the constants are 8-aligned)
      static_assert(off::TextureFetch % 8 == 0);
      for (u32 k = 0; k < 3; ++k) {
        reinterpret_cast<u64 *>(at)[k] ^= change.pair[k];
        marks |= change.pair[k] ? TouchBitInChunks(fetch + 8 * k) : 0;
      }
      d.Mark(marks);
      if (AsksForRecords()) [[likely]]  // port 1831
        ask_ahead::Texture(texture, d.W(fetch), d.W(fetch + 4));
    }
  } else if (g_setter_hot.null_clears) [[unlikely]] {
    return false;  // (asura_renut_set_texture_null_clears_fetch)
  }
  d.SetWordFrom(slot, previous, texture);
  if (previous)
    TagPrevious(d, previous);
  return true;
}

template <bool Look = false>
[[gnu::always_inline]] inline bool PlainSetStreamSource(PlainDevice d, u32 stream, u32 vertex_buffer, u32 offset, u32 stride) {
  if (stream >= 16) [[unlikely]]
    return false;
  const u32 slot = off::StreamSources + stream * 4;
  const u32 previous = d.W(slot);
  if (vertex_buffer) {
    if (!NoteHeader<Look>(d, vertex_buffer)) [[unlikely]] {
      SetStreamSourceLook(d.id, d.base, stream, vertex_buffer, offset, stride);
      return true;
    }
    const be_u32 *const buffer = d.Guest(vertex_buffer);
    // Stream n is VertexFetch[17 - n]: its two words, 8-aligned, as one.
    const u32 fetch = off::VertexFetch + (17 - stream) * 8;
    static_assert(off::VertexFetch % 8 == 0);
    const u64 pair = u64(GpuAddress(u32(buffer[6]) + offset)) << 32 | (u32(buffer[7]) - offset);
    if (d.Q(fetch) != pair) {
      *reinterpret_cast<be_u64 *>(d.bytes + fetch) = pair;
      d.Mark(TouchBitInChunks(fetch));
    }
  }
  if (previous)
    TagPrevious(d, previous);
  d.SetWordFrom(slot, previous, vertex_buffer);
  d.SetB(off::StreamStrides + stream, u8(stride >> 2));
  return true;
}

// (Port 1644: it reads no header, so it has no place in the header list any more, nor a look for one.)
[[gnu::always_inline]] inline bool PlainSetIndices(PlainDevice d, u32 index_buffer) {
  const u32 previous = d.W(off::IndexBuffer);
  if (previous)
    TagPrevious(d, previous);
  d.SetWordFrom(off::IndexBuffer, previous, index_buffer);
  if (AsksForRecords() && previous != index_buffer && index_buffer)  // port 1831
    ask_ahead::IndexHeader(d.Guest<u8>(index_buffer));
  return true;
}

// Port 1401: a hook's short way (banjo_renut_select.h: QuickHook): the body, with the drawing device 'd', when r3 is that
// one. Written in namespace banjo::renut_gpu, before the hook; the body returns whether it did the call.
#define RENUT_QUICK_HOOK(function, ...)                                                                  \
  template <>                                                                                            \
  struct QuickHook<function> {                                                                           \
    static constexpr bool kHas = true;                                                                   \
    [[gnu::always_inline]] static bool Run(PPCContext &ctx, uint8_t *base) {                             \
      const u64 plain = ::renut::gpu::native::g_setter_hot.plain;                                        \
      if (u32(plain) != ctx.r3.u32) [[unlikely]]                                                         \
        return false;                                                                                    \
      const ::renut::gpu::native::setters::PlainDevice d(plain, base);                                                         \
      __VA_ARGS__                                                                                        \
    }                                                                                                    \
  };

}  // namespace renut::gpu::native::setters

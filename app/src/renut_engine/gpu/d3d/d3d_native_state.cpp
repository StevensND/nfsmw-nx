/**
 * @file    gpu/d3d/d3d_native_state.cpp
 * @brief   N&B's D3D state-setting calls, natively (see d3d_native.h).
 *
 * The render and sampler state setters are the functions of N&B's state
 * tables (off_82E506F0, 101 render states; off_82E50BD0, 20 sampler states:
 * getter, setter, default), each ported from its disassembly. The rest are
 * D3DDevice_Set* and the CDevice internals they share. Their register
 * packets, which N&B's D3D writes into the ring, are left out.
 */
#include "renut_engine/gpu/d3d/d3d_native.h"
#include "renut_engine/gpu/d3d/d3d_native_setters.h"
#include "renut_engine/gpu/d3d/code_ahead.h"    // port 1720
#include "renut_engine/gpu/d3d/state_census.h"  // port 1640
#include <rex/latched_switch.h>  // port 459
#include "renut_engine/gpu/banjo_renut_select.h"  // port 1401: ActiveNow
#include "renut_engine/gpu/ab_word.h"  // port 2027
#include "renut_engine/gpu/ssasr_host50.h"  // ssasr-nx (2026-11-26, batch 4)
#include "renut_engine/gpu/host_batch.h"  // blur-nx (2026-11-18, the Renut host batch: the census's #35)
#include "renut_engine/gpu/host30_ab.h"  // renut-ultimate (2026-12-18): group A/B targets 695-699

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include <rex/cvar.h>  // asura-nx: asura_renut_set_texture_null_clears_fetch (backend/video.cpp)
#include <rex/logging.h>  // ssasr-nx (2026-11-27): the PC self-check of SsFilter's shortcut

namespace renut::gpu::native {

namespace setters {

// (port 1402: the general device's; the drawing one's first test is in d3d_native_setters.h)
void StoreBlendControl(Device d, u32 value, bool separate_order) {
  // The two orders N&B's setters store in; the values are the same.
  if (separate_order) {
    d.SetW(off::BlendControl0, value);
    d.SetW(off::BlendControl1, value);
    d.SetW(off::BlendControl2, value);
    d.SetW(off::BlendControl3, value);
  } else {
    d.SetW(off::BlendControl2, value);
    d.SetW(off::BlendControl0, value);
    d.SetW(off::BlendControl1, value);
    d.SetW(off::BlendControl3, value);
  }
  d.Dirty(kPendingStates, 0x400 | 4 | 2 | 1);
}

// Port 1402: a blend that changed, on the drawing device.
void StoreBlendWords(u64 plain, u8 *base, u32 raw) {
  // (Port 1645: one mark for both lines, each only where a word of it changes, as four setters gave them.)
  const PlainDevice d(plain, base);
  const u64 both = u64(raw) << 32 | raw;
  u8 *const last = d.bytes + off::BlendControl1;
  constexpr u64 kFirst = TouchBit(off::BlendControl0), kSecond = TouchBit(off::BlendControl1), kThird = TouchBit(off::BlendControl3);
  const u64 first = d.Raw(off::BlendControl0) ^ raw, second = LoadRaw<u64>(last) ^ both, third = d.Raw(off::BlendControl3) ^ raw;
  u64 marks = first ? kFirst : 0;
  if constexpr (kSecond == kThird && (off::BlendControl1 >> 6) == ((off::BlendControl1 + 7) >> 6)) {
    marks |= second | third ? kSecond : 0;
  } else {
    marks |= (u32(second) ? kSecond : 0) | (second >> 32 ? TouchBit(off::BlendControl2) : 0) | (third ? kThird : 0);
  }
  d.Raw(off::BlendControl0) = raw;
  PlainDevice::StorePair(last, both);
  d.Raw(off::BlendControl3) = raw;
  d.Mark(marks);
}

namespace {
// ssasr-nx (2026-11-28, the heavy scenes' host top 10, ssasr_renut_host50 N61): 98 % of the sampler state calls change
// nothing (the census), SsFilter 0.51 ms a frame of the game thread in the heavy windows. Its result is a function of
// v, mag, the fetch words 3 and 4, the anisotropy byte and the Z filter byte, and it is idempotent (applying the same v
// to its own output gives that output). So a call with the same v and mag as this sampler's last, finding the words
// it left and the same two bytes, would write nothing: only its dirty tag (as the original always sets it). Per touch
// slot (a device is drawn by one thread at a time), mag and min apart.
struct SsFilterMemo {
  u32 v = 0;  // (port 1409: it was ~0, which kept 14 KB of entries in the program file; 'valid' is asked first)
  u32 dword3 = 0;
  u32 dword4 = 0;
  u8 aniso = 0;
  u8 z = 0;
  bool valid = false;
};
SsFilterMemo g_ssfilter_memo[kTouchSlots][2][26];
// renut-ultimate (2026-12-18, A/B 736): the drawing device's own memo (a sink slot, so N61 left it out: a sink's slot may
// be another device's too). Its test compares the device's current words with the result it stored, so a hit is the
// computation's own answer whichever device wrote it; this one is the drawing thread's.
SsFilterMemo g_ssfilter_memo_draw[2][26];
}  // namespace
void SsFilter(Device d, u32 s, u32 v, bool mag) {  // 0x821FE308 / 0x821FE3D0
  const bool memo_on = ::ssasr::host50::On(::ssasr::host50::N(61)) && d.slot - 1 < kTouchSlots - 1 && s < 26;  // (a slot of its own)
  SsFilterMemo *memo = memo_on ? &g_ssfilter_memo[d.slot][mag ? 1 : 0][s] : nullptr;
  if (!memo && (g_setter_hot.round3 & kRound3SsFilter) && d.va && d.va == g_setter_hot.dev_va && s < 26 &&
      ::ssasr::host50::On(::ssasr::host50::N(61)))
    memo = &g_ssfilter_memo_draw[mag ? 1 : 0][s];
  if (memo && memo->valid && memo->v == v && memo->dword4 == d.W(Fetch(s, 4)) && memo->dword3 == d.W(Fetch(s, 3)) &&
      memo->aniso == d.B(kMaxAnisotropy + s) && memo->z == d.B(kZFilter + s)) {
#if defined(__SWITCH__)
    d.Dirty(kPendingFetch, FetchBit(s));
    return;
#else
    static uint64_t checked = 0;  // PC: the full computation below runs anyway and must leave the words as they are
    ++checked;
#endif
  }
#if !defined(__SWITCH__)
  const bool memo_hit = memo && memo->valid && memo->v == v && memo->dword4 == d.W(Fetch(s, 4)) &&
                        memo->dword3 == d.W(Fetch(s, 3)) && memo->aniso == d.B(kMaxAnisotropy + s) &&
                        memo->z == d.B(kZFilter + s);
  const u32 hit_d3 = d.W(Fetch(s, 3)), hit_d4 = d.W(Fetch(s, 4));
#endif
  const u32 anisotropic = v >> 2;
  const u32 dword4 = d.W(Fetch(s, 4));
  const u32 other = Extract(dword4, mag ? 11 : 10, 1);
  const u32 new4 = Insert(dword4, anisotropic, mag ? 10 : 11, 1);
  d.SetW(Fetch(s, 4), new4);
  // ssasr-nx (2026-11-27, the host follow-up; the console's samples: 18.5 % of SsFilter on the table load after the
  // device byte and its modulo): aniso & ~(m - 1) is 0 when neither filter is anisotropic (m == 0), so the byte and the
  // table are read only when one is. The same value either way (the byte, at kMaxAnisotropy + s, is not the fetch word the
  // setter above writes).
  const u32 m = other | anisotropic;
  const u32 aniso_field = m ? kAnisoFilter[d.B(kMaxAnisotropy + s) % kAnisoFilter.size()] & ~(m - 1) : 0u;
#if !defined(__SWITCH__)
  {  // PC self-check: the original form's value
    const u32 aniso = kAnisoFilter[d.B(kMaxAnisotropy + s) % kAnisoFilter.size()];
    static bool said = false;
    if ((aniso & ~(m - 1)) != aniso_field && !said) {
      said = true;
      REXLOG_ERROR("[d3d] SsFilter's shortcut differs: sampler {} value {} mag {}: {:#x} not {:#x}", s, v, mag,
                   aniso_field, aniso & ~(m - 1));
    }
  }
#endif
  u32 dword3 = d.W(Fetch(s, 3));
  if (mag) {
    const u32 bits = (aniso_field << 6) | anisotropic | v;
    dword3 = Insert(dword3, bits, 19, 2);
    dword3 = (dword3 & ~0x0E000000u) | ((bits << 19) & 0x0E000000u);
  } else {
    const u32 bits = (aniso_field << 4) | anisotropic | v;
    dword3 = Insert(dword3, bits, 21, 2);
    dword3 = (dword3 & ~0x0E000000u) | ((bits << 21) & 0x0E000000u);
  }
  d.SetW(Fetch(s, 3), dword3);
  d.SetW(Fetch(s, 4), (new4 & ~3u) | ZFilterBits(dword3, d.B(kZFilter + s)));
  d.Dirty(kPendingFetch, FetchBit(s));
#if !defined(__SWITCH__)
  if (memo_hit && (d.W(Fetch(s, 3)) != hit_d3 || d.W(Fetch(s, 4)) != hit_d4)) {
    static bool said = false;
    if (!said) {
      said = true;
      REXLOG_ERROR("[d3d] SsFilter's memo (N61) would have skipped a change: sampler {} value {} mag {}", s, v, mag);
    }
  }
#endif
  if (memo) {
    memo->v = v;
    memo->dword3 = d.W(Fetch(s, 3));
    memo->dword4 = d.W(Fetch(s, 4));
    memo->aniso = d.B(kMaxAnisotropy + s);
    memo->z = d.B(kZFilter + s);
    memo->valid = true;
  }
}
}  // namespace setters

using namespace setters;

namespace {

// N&B's state tables: {getter, setter, default} per state.
constexpr u32 kRenderStateTable = 0x82AD8E48;  // katamari-nx: 0x82D8A948->0x82AD8E48
constexpr u32 kSamplerStateTable = 0x82AD9308;  // katamari-nx: 0x82D8AE28->0x82AD9308

u32 TableWord(u32 table, u32 index, u32 field) {
  const auto *p = GuestPtr<const be_u32>(table + index * 12 + field * 4);
  return p ? u32(*p) : 0;
}

}  // namespace

// ---------------------------------------------------------------------------

void SetRenderState(Device device, u32 state, u32 value) {
  if (::renut::gpu::host_batch::CensusOn())  // blur-nx (2026-11-18, the census's #35)
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kSetterCalls);
  if (device && state < kRenderStates)
    kRenderStateFns<Device>[state](device, value);
}

void SetSamplerState(Device device, u32 sampler, u32 state, u32 value) {
  if (::renut::gpu::host_batch::CensusOn())  // blur-nx (2026-11-18, the census's #35)
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kSetterCalls);
  if (device && sampler < kTextureSamplers && state < kSamplerStates)
    kSamplerStateFns<Device>[state](device, sampler, value);
}

// ssasr-nx (2026-11-26, batch 4 #10, #11, #50; ssasr_renut_host50): a hooked setter's state known at compile time.
// Port 1402 (host code round, 2026-12-27): that is QuickHook's now (hooks/state.cpp: the drawing device's setter whole in the
// hook), and what it leaves (another device, a switch off its default, a census) comes here, one call for every state
// through the table, with #50's timing for a build that counts. The 111 instantiations are gone.
void SetRenderStateHooked(u32 device_va, u32 state, u32 value) {
  const Device device = DeviceAt(device_va);
  if (!g_setter_hot.fixed_states || !::ssasr::host50::CensusOn()) {  // (#11 off, or nothing to count: the plain call)
    SetRenderState(device, state, value);
    return;
  }
  const uint64_t t0 = ::ssasr::host50::Ticks();
  if (device && state < kRenderStates)
    kRenderStateFns<Device>[state](device, value);
  ::ssasr::host50::Add(::ssasr::host50::kStateCalls);
  ::ssasr::host50::Add(::ssasr::host50::kStateTicks, ::ssasr::host50::Ticks() - t0);
}
void SetSamplerStateHooked(u32 device_va, u32 sampler, u32 state, u32 value) {
  const Device device = DeviceAt(device_va);
  if (!g_setter_hot.fixed_samplers || !::ssasr::host50::CensusOn()) {  // (#10 off, or nothing to count)
    SetSamplerState(device, sampler, state, value);
    return;
  }
  const uint64_t before = device ? g_touch[device.slot].chunks : 0;
  if (device)
    g_touch[device.slot].chunks = 0;
  const uint64_t t0 = ::ssasr::host50::Ticks();
  if (device && sampler < kTextureSamplers && state < kSamplerStates)
    kSamplerStateFns<Device>[state](device, sampler, value);
  ::ssasr::host50::Add(::ssasr::host50::kSamplerCalls);
  ::ssasr::host50::Add(::ssasr::host50::kSamplerTicks, ::ssasr::host50::Ticks() - t0);
  if (device) {
    if (!g_touch[device.slot].chunks)
      ::ssasr::host50::Add(::ssasr::host50::kSamplerSame);  // #10: it wrote no new value
    g_touch[device.slot].chunks |= before;
  }
}

// The getters (0x82635478-0x82636E40), each a read of the state's storage.
// Entries 0-9 of the table share a getter returning 0.
// Port 1408 (host code round, 2026-12-27): nearly all of them are one field of one word of the device: a table of those (offset, bit,
// width), where each was its own piece of code behind a jump table; the four that are worked out stay code. The device's
// address in, not its touch slot: nothing is written.
struct StateField {
  u16 offset;
  u8 shift, width;  // width 0: worked out (ComputedRenderState)
};
constexpr StateField Byte(u32 offset) { return {u16(offset & ~3u), u8((3 - (offset & 3)) * 8), 8}; }
constexpr StateField RenderStateField(u32 state) {
  switch (state) {
    case 10: return {kZEnable, 0, 32};
    case 11: return {off::DepthControl, 4, 3};  // ZFunc
    case 12: return {off::DepthControl, 2, 1};  // ZWriteEnable
    case 13: return {off::ModeControl, 3, 8};  // FillMode
    case 14: return {off::ModeControl, 0, 3};  // CullMode
    case 15: return {kBlendFlags, 31, 1};  // AlphaBlendEnable
    case 16: return {kBlendFlags, 30, 1};  // SeparateAlphaBlendEnable
    case 18: return {kBlendState, 0, 5};  // SrcBlend
    case 19: return {kBlendState, 8, 5};  // DestBlend
    case 20: return {kBlendState, 5, 3};  // BlendOp
    case 21: return {kBlendState, 16, 5};  // SrcBlendAlpha
    case 22: return {kBlendState, 24, 5};  // DestBlendAlpha
    case 23: return {kBlendState, 21, 3};  // BlendOpAlpha
    case 24: return {off::ColorControl, 3, 1};  // AlphaTestEnable
    case 26: return {off::ColorControl, 0, 3};  // AlphaFunc
    case 27: return {kStencilEnable, 0, 32};
    case 28: return {off::DepthControl, 7, 1};  // TwoSidedStencilMode
    case 29: return {off::DepthControl, 11, 3};  // StencilFail
    case 30: return {off::DepthControl, 17, 3};  // StencilZFail
    case 31: return {off::DepthControl, 14, 3};  // StencilPass
    case 32: return {off::DepthControl, 8, 3};  // StencilFunc
    case 33: return Byte(0x2903);  // StencilRef
    case 34: return Byte(0x2902);  // StencilMask
    case 35: return Byte(0x2901);  // StencilWriteMask
    case 36: return {off::DepthControl, 23, 3};  // CCWStencilFail
    case 37: return {off::DepthControl, 29, 3};  // CCWStencilZFail
    case 38: return {off::DepthControl, 26, 3};  // CCWStencilPass
    case 39: return {off::DepthControl, 20, 3};  // CCWStencilFunc
    case 40: return Byte(0x28FF);  // CCWStencilRef
    case 41: return Byte(0x28FE);  // CCWStencilMask
    case 42: return Byte(0x28FD);  // CCWStencilWriteMask
    case 43: return {off::ClipControl, 0, 6};  // ClipPlaneEnable
    case 44: return {kPointSize, 0, 32};
    case 45: return {kPointSizeMin, 0, 32};
    case 46: return {kPointSpriteEnable, 0, 32};
    case 47: return {kPointSizeMax, 0, 32};
    case 48: return {off::ModeControl, 15, 1};  // MultiSampleAntiAlias
    case 49: return {0x2A00, 0, 32};  // MultiSampleMask
    case 50: return {kScissorTestEnable, 0, 32};
    case 52: return {0x2A54, 0, 32};  // DepthBias
    case 57: return {0x2978, 0, 2};  // TessellationMode
    case 58: return {0x2980, 0, 32};  // MinTessellationLevel
    case 59: return {0x297C, 0, 32};  // MaxTessellationLevel
    case 76: return {0x294C, 0, 1};  // ViewportEnable
    case 81: return {0x29C0, 0, 1};  // HalfPixelOffset
    case 82: return {off::ModeControl, 21, 1};  // PrimitiveResetEnable
    case 83: return {0x28D8, 0, 32};  // PrimitiveResetIndex
    case 84: return {off::ColorControl, 4, 1};  // AlphaToMaskEnable
    case 85: return Byte(off::ColorControl);  // AlphaToMaskOffsets
    case 86: return {0x29CC, 0, 32};  // GuardBand_X
    case 87: return {0x29C4, 0, 32};  // GuardBand_Y
    case 88: return {0x29D0, 0, 32};  // DiscardBand_X
    case 89: return {0x29C8, 0, 32};  // DiscardBand_Y
    case 90: return {off::HiControl, 3, 1};  // HiStencilEnable
    case 91: return {off::HiControl, 2, 1};  // HiStencilWriteEnable
    case 92: return {off::HiControl, 5, 1};  // HiStencilFunc
    case 93: return Byte(off::HiControl + 2);  // HiStencilRef
    case 94: return {kPresentInterval, 0, 32};
    case 95: return {kBlendFlags, 23, 7};  // PresentImmediateThreshold
    case 96: return {kBlendFlags, 20, 3};  // HiZEnable
    case 97: return {kBlendFlags, 17, 3};  // HiZWriteEnable
    case 98: return {0x29B8, 10, 1};  // LastPixel
    case 100: return {kBehaviorFlags2, 0, 1};  // Buffer2Frames
    case 53: case 54: case 55: case 56:  // ColorWriteEnable0-3
      return {u16(kColorWriteEnable + (state - 53) * 4), 0, 32};
    case 77: case 78: case 79: case 80:  // HighPrecisionBlendEnable0-3
      return {u16(kHighPrecisionBlend + (state - 77) * 4), 0, 32};
    default:
      if (state >= 60 && state <= 75) {  // Wrap0-15, a nibble each
        const u32 wrap = state - 60;
        return {u16(0x292C + (wrap / 8) * 4), u8((wrap % 8) * 4), 4};
      }
      return {0, 0, 0};
  }
}
constexpr u32 kFirstReadState = 10;
constexpr std::array<StateField, kRenderStates - kFirstReadState> kRenderStateFields = [] {
  std::array<StateField, kRenderStates - kFirstReadState> f{};
  for (u32 i = 0; i < f.size(); ++i)
    f[i] = RenderStateField(kFirstReadState + i);
  return f;
}();
static_assert([] {  // every state is one or the other, and a field stays within its word
  for (u32 i = 0; i < kRenderStateFields.size(); ++i) {
    const u32 state = kFirstReadState + i;
    const bool computed = state == 17 || state == 25 || state == 51 || state == 99;
    const StateField &f = kRenderStateFields[i];
    if ((f.width == 0) != computed || f.shift + f.width > 32 || (f.offset & 3))
      return false;
  }
  return true;
}());

[[gnu::noinline]] static u32 ComputedRenderState(const Device d, u32 state) {
  // A [0, 1] float as a byte: fmadds by 255 and 0.5 (flt_821258F4, flt_82000C74), fctidz.
  auto byte = [](float v) { return u32(TruncateToI64(std::fma(v, 255.0f, 0.5f))); };
  switch (state) {
    case 17: {  // BlendFactor (sub_826355E8): ARGB from the RGBA floats
      const u32 r = byte(d.F(0x28E0)), g = byte(d.F(0x28E4)), b = byte(d.F(0x28E8));
      const u32 a = byte(d.F(0x28EC));
      return (a << 24) | ((r & 0xFF) << 16) | ((g & 0xFF) << 8) | (b & 0xFF);
    }
    case 25: return byte(d.F(0x2904));                          // AlphaRef (sub_82635588)
    case 51: return std::bit_cast<u32>(d.F(0x2A50) * 0.0625f);  // SlopeScaleDepthBias (flt_82000B58)
    case 99: return std::bit_cast<u32>(float(d.H(0x296E)) * 0.125f);  // LineWidth (sub_826356D8)
    default: return 0;
  }
}

u32 GetRenderState(u32 device_va, u32 state) {
  const Device d = ReadDevice(device_va);
  if (!d || state - kFirstReadState >= kRenderStateFields.size())
    return 0;
  const StateField f = kRenderStateFields[state - kFirstReadState];
  if (!f.width) [[unlikely]]
    return ComputedRenderState(d, state);
  return (d.W(f.offset) >> f.shift) & (~0u >> (32 - f.width));
}

u32 GetSamplerState(u32 device_va, u32 s, u32 state) {
  const Device d = ReadDevice(device_va);  // (port 1408)
  if (!d || s >= kTextureSamplers)
    return 0;
  auto fetch = [&](u32 dword) { return d.W(Fetch(s, dword)); };
  switch (state) {
    case 0: return Extract(fetch(0), 10, 3);         // AddressU
    case 1: return Extract(fetch(0), 13, 3);         // AddressV
    case 2: return Extract(fetch(0), 16, 3);         // AddressW
    case 3: return (fetch(5) & 3) ? ~0u : 0;         // BorderColor
    case 4:                                          // MagFilter: anisotropic, or the mag filter
      return Extract(fetch(4), 10, 1) ? 4 : Extract(fetch(3), 19, 2);
    case 5:                                          // MinFilter
      return Extract(fetch(4), 11, 1) ? 4 : Extract(fetch(3), 21, 2);
    case 6: return Extract(fetch(3), 23, 2);         // MipFilter
    case 7:                                          // MipMapLodBias: signed 10 bits, / 32
      return std::bit_cast<u32>(float(i32(fetch(4) << 10) >> 22) * 0.03125f);
    case 8: return d.B(kMaxMipLevel + s);
    case 9: return d.B(kMaxAnisotropy + s);
    case 10: return d.B(kZFilter + s) & 1;           // MagFilterZ
    case 11: return (d.B(kZFilter + s) >> 1) & 1;    // MinFilterZ
    case 12: return (d.B(kZFilter + s) >> 2) & 1;    // SeparateZFilterEnable
    case 13: return d.B(kMinMipLevel + s);
    case 14: return Extract(fetch(5), 3, 2);         // TrilinearThreshold
    case 15:                                         // AnisotropyBias (sub_82636A10): -signed 4 bits / 8
      return std::bit_cast<u32>(-(float(i32(fetch(5) << 23) >> 28) * 0.125f));
    case 16: return u32(i32(fetch(4) << 5) >> 27);   // HGradientExpBias
    case 17: return u32(i32(fetch(4)) >> 27);        // VGradientExpBias
    case 18: return Extract(fetch(5), 2, 1);         // WhiteBorderColorW
    case 19: return Extract(~fetch(1), 11, 1);       // PointBorderEnable
    default: return 0;
  }
}

// D3D::InitializeApiState (0x82641BC8), its first part: each state's getter
// and setter go into the device's dispatch tables (the game's inline
// SetRenderState calls through them, and so reaches the hooked setters), and
// the state is set to its default; then every sampler's texture is unset.
void InitializeStateTables(Device device) {
  if (!device)
    return;
  for (u32 i = 0; i < kRenderStates; ++i) {
    device.SetW(off::SetRenderStateCall + i * 4, TableWord(kRenderStateTable, i, 1));
    device.SetW(off::GetRenderStateCall + i * 4, TableWord(kRenderStateTable, i, 0));
    kRenderStateFns<Device>[i](device, TableWord(kRenderStateTable, i, 2));
  }
  for (u32 sampler = 0; sampler < kTextureSamplers; ++sampler) {
    for (u32 i = 0; i < kSamplerStates; ++i) {
      device.SetW(off::SetSamplerStateCall + i * 4, TableWord(kSamplerStateTable, i, 1));
      device.SetW(off::GetSamplerStateCall + i * 4, TableWord(kSamplerStateTable, i, 0));
      kSamplerStateFns<Device>[i](device, sampler, TableWord(kSamplerStateTable, i, 2));
    }
    SetTexture(device, sampler, 0);
  }
}

void TagResourceFence(Device device, u32 resource, bool read_fence) {
  auto *header = GuestPtr<be_u32>(resource);
  if (!header)
    return;
  if (const u32 fence = device.W(off::FenceTag)) {
    // ssasr-nx (2026-11-27, batch 5 H19, H20): written only when it holds another value (a store to a resource's
    // header line at every set otherwise; the same word either way).
    if (!::ssasr::host50::On(::ssasr::host50::H(19))) {
      header[2] = fence;  // Fence
      if (read_fence)
        header[3] = fence;  // ReadFence
    } else {
      if (u32(header[2]) != fence)
        header[2] = fence;
      if (read_fence && u32(header[3]) != fence)
        header[3] = fence;
    }
  }
  // Otherwise (a device recording a command buffer) N&B's D3D adds the
  // resource to the buffer's list, which fences it when the buffer runs; the
  // buffers run on the host (command_buffers.h), so the list is left out.
}

}  // namespace renut::gpu::native
REXCVAR_DECLARE(bool, renut_header_prefetch_ahead);  // (defined with renut_stream_prev_prefetch, below)
REXCVAR_DECLARE(bool, renut_stream_prev_prefetch);
REXCVAR_DECLARE(bool, renut_header_prefetch_two);  // renut-ultimate (2026-12-18, A/B 719)
REXCVAR_DECLARE(bool, renut_set_texture_batch);
REXCVAR_DECLARE(bool, renut_setter_hot_line);
REXCVAR_DECLARE(bool, renut_setter_device_cached);
REXCVAR_DECLARE(int32_t, katamari_diag_viewport_log_s);  // hooks/state.cpp
REXCVAR_DEFINE_BOOL(renut_code_ahead, true, "Banjo/Enhancements",
                    "Port 1720 (Switch): the code of the drawing thread's seldom Direct3D calls (a pass's targets, viewport, clear, "
                    "resolve, the kick and the swap) is asked for some calls ahead, in the last frame's order. In-run A/B 1142");
namespace renut::gpu::native {
// pgr4-nx (2026-12-10, the game thread's host code; renut_header_prefetch_ahead, A/B 598). The census of e147c on the
// line: SetTexture 104,500 calls a second at 206 ns, SetStreamSource 98,000 at 193 ns: each waits on one guest header
// line from memory (the texture's or buffer's header, read to build its fetch words; SetIndices waits on the previous
// index buffer's, for its fence). With ~1 us of game code between two setter calls, a header asked for one call ahead
// lands in time. Which one: a frame repeats the last one's draws, and so its setters' headers, in order. Each such call
// on the drawing device notes the header line it reads (a frame's list; the last frame's kept), finds itself in the
// last frame's list (where the last call left off, or a few entries either way), and asks for the next entry's header.
// A hint only (prfm): a wrong guess fetches a line nobody reads. The lists change places at the Swap (HeaderSeqFrame).
// pgr4-nx (2026-12-11): the fields every call reads first on the struct's first line, with the setters' switches set
// once a frame (RefreshSetterLatches, at the Swap: the A/B words of 595, 598 and 607 and H72's item were read at every
// call, each from a line of its own). Port 1403: the list itself is header_seq.h's.
namespace setters {
static HeaderWords g_header_words;
constinit HeaderSeq g_header_seq(g_header_words);
}  // namespace setters
// pgr4-nx (2026-12-11, A/B 610; see SetterHot in d3d_native.h): the setter line, once a frame (the copies are kept by
// SyncSetterHot at every write of their globals).
void RefreshSetterHot() {
  SetterHot &h = g_setter_hot;
  h.fixed_states = ::ssasr::host50::On(11);
  h.fixed_samplers = ::ssasr::host50::On(10);
  h.on = REXCVAR_GET(renut_setter_hot_line) && banjo::renut_gpu::g_ab_off_plain != 610;
  h.dev_on = REXCVAR_GET(renut_setter_device_cached) && banjo::renut_gpu::g_ab_off_plain != 612;
  static std::atomic<int8_t> null_clears_slot{0};  // port 459: latched without a guard (port 1403: asked here, once a frame)
  h.null_clears = ::rex::LatchedFlag(null_clears_slot, [] { return bool(REXCVAR_QUERY(bool, asura_renut_set_texture_null_clears_fetch)); });
  SyncSetterHot();
}
// Port 1401 (host code round, 2026-12-27; it was inline in d3d_native.h): the line's copies, and what is worked out of them.
[[gnu::always_inline]] static inline void CopySetterGlobals() {
  SetterHot &h = g_setter_hot;
  h.touch_compare = g_touch_compare;
  h.tags_apart = g_tags_apart;
  h.chain_tags_apart_slot = g_chain_tags_apart_slot;
  h.chain_prefetch_slot = g_chain_prefetch_slot;
  h.log_slot = g_log_slot;
  h.chain_shadow = g_chain_shadow;
  h.apart_slots = ApartSlots(g_tags_apart, g_chain_tags_apart_slot, kTouchSlots);
}
void SyncSetterHot() {
  CopySetterGlobals();
  PublishPlainDevice();
}
// Port 1648 (speed round, 2026-12-27): the drawing device, at the delta chain's rebase, once a frame. The same device as at the last
// frame's, every copy what its global says and the short way open: nothing to write, and none of its twenty conditions
// (each a key or a flag on a line of its own, twice here and a third time at the Swap) to ask.
void SetDrawingDevice(u32 va, u32 slot, u8 *bytes) {
  SetterHot &h = g_setter_hot;
  if (u32(h.plain) == va && h.dev_slot == slot && h.dev_bytes == bytes && h.touch_compare == g_touch_compare &&
      h.tags_apart == g_tags_apart && h.chain_tags_apart_slot == g_chain_tags_apart_slot &&
      h.chain_prefetch_slot == g_chain_prefetch_slot && h.log_slot == g_log_slot && h.chain_shadow == g_chain_shadow) [[likely]]
    return;
  CopySetterGlobals();
  // pgr4-nx (2026-12-11, A/B 612): the drawing device for DeviceAt (the same slot TouchSlotOf gives it, its bytes)
  h.dev_slot = slot;
  h.dev_bytes = bytes;
  h.dev_va = va;
  PublishPlainDevice();  // port 1401 (host code round, 2026-12-27): the hooks' short way for this device
}
// Port 1569 (memory round 3, 2026-12-27): it asked for host50's N61 (SsFilter's memo) too, an idea that is off by default,
// and the short way has no memo (d3d_native_setters.h: SsFilter works the words out, the same ones): with the default
// settings no setter of any game ever went it, and nothing said so. Each condition has a name now for the 10 s line
// (PlainDeviceMissing), and tools/tests/usual_way_test.py holds them against the defaults.
#define RENUT_PLAIN_USUAL(X) \
  X("Renut's renderer", banjo::renut_gpu::ActiveNow()) \
  X("a census", !::ssasr::host50::CensusOn() && !::renut::gpu::host_batch::CensusOn()) \
  X("renut_header_prefetch_ahead", s.prefetch > 0) \
  X("renut_header_prefetch_two", s.two > 0) \
  X("renut_stream_prev_prefetch", s.stream_prev > 0) \
  X("renut_set_texture_batch", s.texture_batch > 0) \
  X("host50's H72", s.h72 > 0) \
  X("renut_host_round4", (h.round4 & kRound4ListLines) != 0) \
  X("host50's H19", ::ssasr::host50::On(::ssasr::host50::H(19))) \
  X("A/B 669", banjo::renut_gpu::g_ab_off_plain != 669) \
  X("katamari_diag_viewport_log_s", !(REXCVAR_GET(katamari_diag_viewport_log_s) > 0)) /* hooks/state.cpp's [vplog] */
// PlainDeviceWord's own, in its order.
#define RENUT_PLAIN_DEVICE(X) \
  X("renut_setter_hot_line", h.on) \
  X("host50's 11", h.fixed_states) \
  X("host50's 10", h.fixed_samplers) \
  X("banjo_renut_touch_compare", h.touch_compare) \
  X("banjo_renut_tags_apart", h.tags_apart) \
  X("renut_host_round3", h.round3 == kRound3All) \
  X("the drawing device", h.dev_va != 0 && h.dev_va != ~u32(0) && h.dev_slot >= kTouchSlots && h.dev_slot < 32) \
  X("its tags apart (host50's H3, the marked compare)", h.dev_slot == h.chain_tags_apart_slot) \
  X("renut_setter_shadow_prefetch_off", h.dev_slot != h.chain_prefetch_slot) \
  X("the setter log", h.dev_slot != h.log_slot)
#define RENUT_PLAIN_HOLDS(name, holds) bool(holds),
#define RENUT_PLAIN_NAME(name, holds) name,
void PublishPlainDevice() {
  const SetterSwitches &s = setters::g_header_seq.is;
  const SetterHot &h = g_setter_hot;
  const bool holds[] = {RENUT_PLAIN_USUAL(RENUT_PLAIN_HOLDS)};
  bool usual = true;
  for (const bool one : holds)
    usual = usual && one;
  g_setter_hot.plain = PlainDeviceWord(h, usual, kTouchSlots, kRound3All);
}
u32 PlainDeviceMissing() {
  const SetterSwitches &s = setters::g_header_seq.is;
  const SetterHot &h = g_setter_hot;
  const bool holds[] = {RENUT_PLAIN_USUAL(RENUT_PLAIN_HOLDS) RENUT_PLAIN_DEVICE(RENUT_PLAIN_HOLDS)};
  static_assert(std::size(holds) <= 32);
  u32 missing = 0;
  for (size_t i = 0; i < std::size(holds); ++i)
    missing |= u32(!holds[i]) << i;
  return missing;
}
std::string PlainDeviceNames(u32 missing) {
  static constexpr const char *kNames[] = {RENUT_PLAIN_USUAL(RENUT_PLAIN_NAME) RENUT_PLAIN_DEVICE(RENUT_PLAIN_NAME)};
  std::string out;
  for (size_t i = 0; i < std::size(kNames); ++i) {
    if ((missing >> i) & 1) {
      out += out.empty() ? "" : ", ";
      out += kNames[i];
    }
  }
  return out;
}
#undef RENUT_PLAIN_HOLDS
#undef RENUT_PLAIN_NAME
// Port 1401: Device's changed values (d3d_native.h).
void StoreWord(Device d, u32 offset, u32 value) {
  *reinterpret_cast<be_u32 *>(d.bytes + offset) = value;
  d.TouchLogged(offset, 4);
}
void StoreHalf(Device d, u32 offset, u32 value) {
  *reinterpret_cast<be_u16 *>(d.bytes + offset) = u16(value);
  d.TouchLogged(offset, 2);
}
void StoreByte(Device d, u32 offset, u32 value) {
  d.bytes[offset] = u8(value);
  d.TouchLogged(offset, 1);
}
void StoreQuad(Device d, u32 offset, u64 value) {
  *reinterpret_cast<be_u64 *>(d.bytes + offset) = value;
  d.TouchLogged(offset, 8);
}
void StoreWords(Device d, u32 offset, u32 count, u64 first, u64 second, u64 third, u64 fourth) {
  const u64 raw[4] = {first, second, third, fourth};
  for (u32 k = 0; k < count; ++k)
    d.SetW(offset + 4 * k, __builtin_bswap32(u32(raw[k / 2] >> (32 * (k & 1)))));
}
void DirtyPending(Device d, u32 word, u64 bits) { d.SetPending(word, d.Pending(word) | bits); }
[[gnu::cold, gnu::noinline]] void RefreshSetterLatches() {
  SetterSwitches &s = g_header_seq.is;
  const int ab = banjo::renut_gpu::g_ab_off_plain;
  s.prefetch = REXCVAR_GET(renut_header_prefetch_ahead) && ab != 598 ? 1 : 0;
  s.stream_prev = REXCVAR_GET(renut_stream_prev_prefetch) && ab != 595 ? 1 : 0;
  s.texture_batch = REXCVAR_GET(renut_set_texture_batch) && ab != 607 ? 1 : 0;
  s.h72 = ::ssasr::host50::On(::ssasr::host50::H(72)) ? 1 : 0;
  static std::atomic<int8_t> two_key_slot{0};  // port 1178
  const bool two_key = ::rex::LatchedFlag(two_key_slot, [] { return bool(REXCVAR_GET(renut_header_prefetch_two)); });
  s.two = two_key && !::banjo::renut_gpu::H30AbOff(ab, 719) ? 1 : 0;  // renut-ultimate (2026-12-18, A/B 719)
  s.stay = ab == 1141 ? 0 : ab == 1144 ? 1 : 2;  // ports 1643 and 1725
  g_code_ahead.order.on = REXCVAR_GET(renut_code_ahead) && ab != 1142;  // port 1720
  s.frames = 0;  // port 1648
  s.read_ab = ab;
  RefreshSetterHot();  // pgr4-nx (2026-12-11, A/B 610)
}
[[gnu::always_inline]] inline const SetterSwitches &SetterLatches() {
  if (g_header_seq.is.prefetch < 0) [[unlikely]]
    RefreshSetterLatches();
  return g_header_seq.is;
}
// The general way's note of the header a setter reads (port 1403: the list's own steps are header_seq.h's; NoteHeader in
// d3d_native_setters.h is the drawing device's).
void HeaderSeqNote(const Device &d, u32 va) {
  if (d.slot < kTouchSlots)  // the drawing device only (a sink: no touch slot of its own)
    return;
  SetterLatches();
  const HeaderSeq::Ahead ahead = g_header_seq.Note(va);
  for (const u32 next : {ahead.next, ahead.next2}) {
    if (const auto *at = GuestPtr<const u8>(next)) {
      __builtin_prefetch(at);       // the fence words (+8) and a buffer's address words (+24)
      __builtin_prefetch(at + 48);  // a texture's fetch words end at +52 (a header may cross a line)
    }
  }
}
// Port 1720 (code_ahead.h).
constinit CodeAhead g_code_ahead;
#if defined(__SWITCH__)
[[gnu::cold, gnu::noinline]] CodePiece::CodePiece(CodeSite site, uintptr_t at, uint32_t lines) {
  for (uintptr_t &p : g_code_ahead.of[uint32_t(site)].piece)
    if (!p) {
      p = (at & ~uintptr_t(63)) | (lines & 63);
      return;
    }
}
// (The pieces' lines: what a usual call runs, from the function's first on; a port's functions are the same but for a few bytes.)
[[gnu::noinline]] void CodeAsk(CodeSite site) {
  CodeAhead &c = g_code_ahead;
  state_census::AddSite(uint32_t(site));
  const uint32_t then = c.order.Step(uint32_t(site), [&c](uint32_t next) {
    state_census::Add(state_census::kCodeAsked);
    for (const uintptr_t piece : c.of[next].piece) {
      if (!piece)
        break;
      const uintptr_t end = piece + 64 * (piece & 63);
      for (uintptr_t at = piece; at != end; at += 64)
        __asm__ __volatile__("prfm pldl2keep, [%0]" : : "r"(at));
    }
  });
  __builtin_prefetch(&c.of[then]);  // (port 1887: 14 of this function's 78 samples waited for that line)
}
RENUT_CODE_PIECE(g_code_target, kTarget, static_cast<void (*)(u64, u8 *, u32, u32)>(&setters::SetRenderTarget), 14);
RENUT_CODE_PIECE(g_code_depth, kDepth, static_cast<void (*)(u64, u8 *, u32)>(&setters::SetDepthStencilSurface), 14);
RENUT_CODE_PIECE(g_code_surface, kSurface, static_cast<void (*)(u64, u8 *, u32)>(&setters::SetSurfaceInfo), 10);
RENUT_CODE_PIECE(g_code_viewport, kViewport, &setters::SetViewportWords, 10);
RENUT_CODE_PIECE(g_code_predication, kPredication, static_cast<void (*)(u64, u8 *, u32)>(&setters::SetPredication), 7);
RENUT_CODE_PIECE(g_code_clear, kClear, static_cast<void (*)(Device, u32, const Rect *)>(&Clear), 14);
RENUT_CODE_PIECE(g_code_resolve, kResolve, static_cast<void (*)(Device, u32, u32, float, u32, u32)>(&Resolve), 12);
RENUT_CODE_PIECE(g_code_reset, kSwap, static_cast<void (*)(Device)>(&ResetAllState), 3);
#endif
void HeaderSeqFrame() {
  g_header_seq.Frame();
  g_code_ahead.order.Frame();
  // pgr4-nx (2026-12-11): the setters' switches, once a frame. Port 1648 (speed round, 2026-12-27): when an A/B's half begins or
  // ends, and every 64th frame; in between nothing they are made of changes but by a write that publishes itself
  // (SyncSetterHot's callers) or by hand (a diagnostic key: a second later). About 25 lines of code and 20 of keys, all out
  // of the cache by the next Swap. While the short way is shut they are read at every Swap, as before.
  SetterSwitches &s = g_header_seq.is;
  if (g_setter_hot.plain != kNoPlainDevice && s.read_ab == banjo::renut_gpu::g_ab_off_plain && ++s.frames < 64) [[likely]]
    return;
  RefreshSetterLatches();
}

// void D3DDevice_SetTexture(D3DDevice*, DWORD Sampler, D3DBaseTexture*,
//     UINT64 PendingMask3) [0x821FE558]. The fetch constant takes the texture's
// header, keeping the sampler state bits; its mip range is narrowed by the
// sampler's MaxMipLevel / MinMipLevel.
void setters::SetTextureLook(u64 plain, u8 *base, u32 sampler, u32 texture) {
  PlainSetTexture<true>(PlainDevice(plain, base), sampler, texture);
}
void setters::SetStreamSourceLook(u64 plain, u8 *base, u32 stream, u32 vertex_buffer, u32 offset, u32 stride) {
  PlainSetStreamSource<true>(PlainDevice(plain, base), stream, vertex_buffer, offset, stride);
}
void SetTexture(Device device, u32 sampler, u32 texture) {
  if (!device || sampler >= kTextureSamplers)
    return;
  HeaderSeqNote(device, texture);  // pgr4-nx (2026-12-10, A/B 598)
  const SetterSwitches &latch = SetterLatches();  // pgr4-nx (2026-12-11): H72's item and 607's switch, set once a frame
  const u32 previous = device.W(off::Textures + sampler * 4);
  // ssasr-nx (2026-11-27, batch 5 H72): the previous texture's header line asked for now (TagResourceFence reads and
  // may write its fence words at the end: a miss on a random header line, behind this one's own work).
  if (previous && previous != texture && latch.h72 > 0)
    __builtin_prefetch(GuestPtr<const u8>(previous) + 8);
  if (const auto *header = GuestPtr<const be_u32>(texture)) {
    // Port 1402 (host code round, 2026-12-27): the six final words at once, as A/B 607 had it (the interim value of word 4 is
    // never stored); the drawing device's way has the same function (texture_fetch_words.h says which bits stay).
    const u32 at = Fetch(sampler, 0);
    const TextureFetchChange change = ChangedFetchWords(reinterpret_cast<const u8 *>(header), device.bytes + at,
                                                        device.B(kMaxMipLevel + sampler), device.B(kMinMipLevel + sampler));
    if ((change.pair[0] | change.pair[1] | change.pair[2]) ||
        !SetterField(g_setter_hot.touch_compare, g_touch_compare)) {
      const auto word_pair = [&](u32 k) { return LoadRaw<u64>(device.bytes + at + 8 * k) ^ change.pair[k]; };
      StoreWords(device, at, 6, word_pair(0), word_pair(1), word_pair(2), 0);
    }
    device.Dirty(kPendingFetch, FetchBit(sampler));
  } else {
    // asura-nx (asura_renut_set_texture_null_clears_fetch): SetTexture(NULL) clears the fetch constant's type
    // (invalid), so the slot reads as unbound. (Port 1403: the key from the setters' line, RefreshSetterHot.)
    if (g_setter_hot.null_clears) [[unlikely]] {
      device.SetW(Fetch(sampler, 0), device.W(Fetch(sampler, 0)) & ~3u);
      device.Dirty(kPendingFetch, FetchBit(sampler));
    }
  }
  device.SetW(off::Textures + sampler * 4, texture);
  if (previous)
    TagResourceFence(device, previous, false);
}

}  // namespace renut::gpu::native
// pgr4-nx (2026-12-10, the game thread's host code; A/B 595): SetStreamSource waits on two guest header lines one after
// the other, the new buffer's (its address words: 1.0 % of the main game thread on that load in e144) and then the
// previous buffer's (TagResourceFence's fence words, 0.3 %). With another buffer before, that one's header line is asked
// for first (a hint), so the two misses overlap. Read once into a plain flag (-1: not read yet), not a static's guard.
REXCVAR_DEFINE_BOOL(renut_stream_prev_prefetch, true, "Renut",
                    "Renut's renderer: SetStreamSource asks for the previous vertex buffer's header line before it "
                    "reads the new one's, so the fence update's miss overlaps. A hint only. In-run A/B 595")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_header_prefetch_two, true, "Renut",
                    "Renut's renderer: renut_header_prefetch_ahead asks for the next two setter calls' headers. A hint. "
                    "In-run A/B 719")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_header_prefetch_ahead, true, "Renut",
                    "Renut's renderer: each texture, vertex buffer and index buffer setter on the drawing device asks "
                    "for the guest header the next such call will read, from the last frame's sequence of them. A hint "
                    "only. In-run A/B 598")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// (pgr4-nx, 2026-12-10, A/B 600: the next call's previous resource's header asked for as well: e152's balanced A/B,
// 39 pairs, main thread +0.016 ms (se 0.009): no gain, taken out.)
// pgr4-nx (2026-12-11, the main game thread's host code; A/B 607): SetTexture set the sampler's six fetch words one
// SetW at a time (seven calls: word 4 twice), each a compare, and for a changed word its chunk's mark, the chain
// shadow's line asked for and the setter log's test, every one reloading the setters' globals after the store before
// it (a byte store may alias them): ~1.2 % of e153's main thread on those lines in SetTexture. Now the six final words
// are worked out first (word 4 once: its last value), compared as a group, the changed ones written, and their lines
// marked once. The device ends the same; a line is marked only if a word in it changed (the old form also marked word
// 4's line when its first, interim value differed and its final one did not: a compare of an unchanged chunk). With the
// setter log on (the submit worker) or compare-on-set off: as before.
// pgr4-nx (2026-12-11, A/B 612): e159's balanced A/B (08:11-08:30, 29 pairs): main thread +0.014 ms (se 0.009), no
// gain (the touch map's and the guest base's lines were in the cache after all): off by default.
REXCVAR_DEFINE_BOOL(renut_setter_device_cached, false, "Renut",
                    "Renut's renderer: a setter hook on the drawing device takes its touch slot and bytes from the "
                    "setter line (set at the delta chain's rebase), not from the touch map and the guest base. Off: "
                    "looked up at every call, as before. In-run A/B 612")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_setter_hot_line, true, "Renut",
                    "Renut's renderer: the setters' switches and globals (compare-on-set, the delta chain's slots and "
                    "shadow, the setter log's slot, the tags-apart flags, the render and sampler state hooks' items) "
                    "read from one cache line. Off: each from its own place, as before. In-run A/B 610")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_set_texture_batch, true, "Renut",
                    "Renut's renderer: SetTexture works out the sampler's six fetch words first and writes the changed "
                    "ones as a group, marking their lines once. Off: one compared write at a time, as before. In-run "
                    "A/B 607")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace renut::gpu::native {

// void D3DDevice_SetStreamSource(D3DDevice*, UINT StreamNumber, D3DVertexBuffer*,
//     UINT OffsetInBytes, UINT Stride, UINT64 PendingMask3) [0x821F9438]
void SetStreamSource(Device device, u32 stream, u32 vertex_buffer, u32 offset, u32 stride) {
  if (!device || stream >= 16)
    return;
  HeaderSeqNote(device, vertex_buffer);  // pgr4-nx (2026-12-10, A/B 598)
  // pgr4-nx (2026-12-10, A/B 595): see renut_stream_prev_prefetch.
  {
    // (pgr4-nx, 2026-12-11: the key and A/B 595's half from the setters' line, set once a frame)
    const bool v = SetterLatches().stream_prev > 0;
    const u32 previous = device.W(off::StreamSources + stream * 4);
    if (v && previous && previous != vertex_buffer)
      if (const auto *prev = GuestPtr<const u8>(previous))
        __builtin_prefetch(prev + 8);
  }
  if (const auto *buffer = GuestPtr<const be_u32>(vertex_buffer)) {
    // Stream n is VertexFetch[17 - n], in fetch constant (95 - n) / 3.
    const u32 fetch = off::VertexFetch + (17 - stream) * 8;
    device.SetW(fetch, GpuAddress(u32(buffer[6]) + offset));
    device.SetW(fetch + 4, u32(buffer[7]) - offset);
    device.Dirty(kPendingFetch, FetchBit((95 - stream) / 3));
  }
  const u32 previous = device.W(off::StreamSources + stream * 4);
  if (previous)
    TagResourceFence(device, previous, false);
  device.SetW(off::StreamSources + stream * 4, vertex_buffer);
  const u32 dwords = stride >> 2;
  device.SetB(off::StreamStrides + stream, u8(dwords));
  if (dwords && dwords != device.B(kStreamDeclStrides + stream))
    device.Dirty(kPendingStates, 0x80000);
}

// void D3DDevice_SetIndices(D3DDevice*, D3DIndexBuffer*) [0x821DE438]
void SetIndices(Device device, u32 index_buffer) {
  if (!device)
    return;
  const u32 previous = device.W(off::IndexBuffer);
  HeaderSeqNote(device, previous);  // pgr4-nx (2026-12-10, A/B 598): the header it reads is the previous buffer's
  if (previous)
    TagResourceFence(device, previous, false);
  device.SetW(off::IndexBuffer, index_buffer);
}

// void D3DDevice_SetVertexDeclaration(D3DDevice*, D3DVertexDeclaration*) [0x821D5060]
void SetVertexDeclaration(Device device, u32 declaration) {
  if (!device)
    return;
  device.SetW(kVertexDeclaration, declaration);
  device.Dirty(kPendingStates, 0x80000);
}

// N&B's SetVertexShader/SetPixelShader (0x821F90D8 / 0x821F58A8) also bind
// the shader's microcode and literal constants. The renderer's shaders are
// records with recompiled code that carry their literals, so only the device
// slot (and the bound-shader flag) is kept.
void SetVertexShader(Device device, u32 shader) {
  if (!device)
    return;
  device.SetW(kVertexShader, shader);
  device.SetB(off::Flags2, device.B(off::Flags2) & 0x7F);
}

void SetPixelShader(Device device, u32 shader) {
  if (!device)
    return;
  device.SetW(kPixelShader, shader);
}

bool TilingBoundSurfaces(Device device) { return BoundSurfacesTiled(device); }

void UpdateTilePredicated(Device device) { TilePredicatedFlag(device); }

// Port 1645 (speed round, 2026-12-27): the setters our own code calls (BeginTiling, EndTiling, the present, a surface set by
// another setter) take the drawing device's way too when it is that device: SetterHot::plain, or 0. They ran the general
// text (every word through StoreWord, five questions each), code of its own that nothing else in a frame has in the
// cache. The same words and marks as the hooks' short way for the same call.
static u64 PlainOf(const Device &d) {
  const u64 plain = g_setter_hot.plain;
  return d.va && u32(plain) == d.va ? plain : 0;
}
static u8 *BaseOf(const Device &d) { return d.bytes - d.va; }  // (guest memory's; elsewhere than on the Switch unused)

// void D3DDevice_SetScissorRect(D3DDevice*, const RECT*) [0x821F2368]: the
// window scissor is the rect (while ScissorTestEnable) within the viewport.
// (Port 1404: this and the setters below are bodies in d3d_native_setters.h, compiled for either device.)
void SetScissorRect(Device device, i32 left, i32 top, i32 right, i32 bottom) {
  if (const u64 plain = PlainOf(device))
    return setters::SetScissorRect(plain, BaseOf(device), left, top, right, bottom);
  if (device)
    ScissorRectBody(device, left, top, right, bottom);
  // SetSurfaceClip (0x821F2460) then writes the clip into the ring only.
}
void setters::SetScissorRect(u64 plain, u8 *base, i32 left, i32 top, i32 right, i32 bottom) {
  ScissorRectBody(PlainDevice(plain, base), left, top, right, bottom);
}

// D3D::SetViewport(D3DDevice*, float X, Y, Width, Height, MinZ, MaxZ)
// [0x821F2110]: clamped to the bound surface (or the tiling extent), with
// the PA_CL_VPORT values; nothing without a target or depth surface.
void SetViewport(Device device, float x, float y, float width, float height, float min_z,
                 float max_z) {
  const float sum = x + y + width + height;  // (numbers only: PlainDevice's way takes nothing else; port 1404)
  if (const u64 plain = PlainOf(device); plain && sum == sum)
    return setters::SetViewport(plain, BaseOf(device), x, y, width, height, min_z, max_z);
  if (::renut::gpu::host_batch::CensusOn())  // blur-nx (2026-11-18, the census's #35)
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kSetterCalls);
  if (device)
    ViewportBody(device, x, y, width, height, min_z, max_z);
}
void setters::SetViewport(u64 plain, u8 *base, float x, float y, float width, float height, float min_z, float max_z) {
  ViewportBody(PlainDevice(plain, base), x, y, width, height, min_z, max_z);
  CodeStep(CodeSite::kViewport);  // (port 1720; last, here and below: nothing is to be kept over it)
}

void setters::SetViewportWords(u64 plain, u8 *base, const be_u32 *v) {
#if defined(__SWITCH__)
  if (PlainViewportWords(PlainDevice(plain, base), reinterpret_cast<const u8 *>(v))) [[likely]]
    return CodeStep(CodeSite::kViewport);
#endif
  SetViewport(plain, base, float(u32(v[0])), float(u32(v[1])), float(u32(v[2])), float(u32(v[3])), AsFloat(v[4]), AsFloat(v[5]));
}

// void D3DDevice_SetViewport(D3DDevice*, const D3DVIEWPORT9*) [0x821F2090]
void SetViewport(Device device, u32 viewport_va) {
  const auto *v = GuestPtr<const be_u32>(viewport_va);
  if (!v)
    return;
  SetViewport(device, float(double(u32(v[0]))), float(double(u32(v[1]))),
              float(double(u32(v[2]))), float(double(u32(v[3]))), AsFloat(v[4]), AsFloat(v[5]));
}

// D3D::SetSurfaceInfo(CDevice*, D3DSurface*) [0x82248F20]: RB_SURFACE_INFO and
// the MSAA config from the surface; the scissor and viewport reset to it.
void SetSurfaceInfo(Device device, u32 surface) {
  if (const u64 plain = PlainOf(device))
    return setters::SetSurfaceInfo(plain, BaseOf(device), surface);
  if (device)
    SurfaceInfoBody(device, surface);
}
void setters::SetSurfaceInfo(u64 plain, u8 *base, u32 surface) {
  SurfaceInfoBody(PlainDevice(plain, base), surface);
  CodeStep(CodeSite::kSurface);
}

// void D3DDevice_SetRenderTarget(D3DDevice*, DWORD Index, D3DSurface*) [0x82248BD0]
void SetRenderTarget(Device device, u32 index, u32 surface) {
  if (const u64 plain = PlainOf(device))
    return setters::SetRenderTarget(plain, BaseOf(device), index, surface);
  if (device)
    RenderTargetBody(device, index, surface);
}
void setters::SetRenderTarget(u64 plain, u8 *base, u32 index, u32 surface) {
  if (AsksForRecords())
    ask_ahead::Target(surface);  // port 1887
  RenderTargetBody(PlainDevice(plain, base), index, surface);
  CodeStep(CodeSite::kTarget);
}

// void D3DDevice_SetDepthStencilSurface(D3DDevice*, D3DSurface*) [0x82248FB0]
void SetDepthStencilSurface(Device device, u32 surface) {
  if (const u64 plain = PlainOf(device))
    return setters::SetDepthStencilSurface(plain, BaseOf(device), surface);
  if (device)
    DepthStencilBody(device, surface);
}
void setters::SetDepthStencilSurface(u64 plain, u8 *base, u32 surface) {
  if (AsksForRecords())
    ask_ahead::Target(surface);  // port 1887
  DepthStencilBody(PlainDevice(plain, base), surface);
  CodeStep(CodeSite::kDepth);
}

// void D3DDevice_SetPredication(D3DDevice*, DWORD PredicationMask) [0x821F9A48]
void SetPredication(Device device, u32 mask) {
  if (const u64 plain = PlainOf(device))
    return setters::SetPredication(plain, BaseOf(device), mask);
  if (device)
    PredicationBody(device, mask);
}
void setters::SetPredication(u64 plain, u8 *base, u32 mask) {
  PredicationBody(PlainDevice(plain, base), mask);
  CodeStep(CodeSite::kPredication);
}

// void D3DDevice_SetCommandBufferPredication(D3DDevice*, DWORD TilePredication,
//     DWORD RunPredication) [0x826411C0]
void SetCommandBufferPredication(Device device, u32 tile_predication, u32 run_predication) {
  if (!device)
    return;
  if (auto *buffer = GuestPtr<be_u32>(device.W(off::CommandBuffer)))
    buffer[0x6C / 4] = u32(buffer[0x6C / 4]) | 0x40;
  if (!tile_predication && !run_predication) {
    device.SetW(off::PredicationSet, 0);
    UpdateTilePredicated(device);
    device.SetW(off::RunPredicationState, 0);
    device.SetW(off::Predication, ~0u);
  } else {
    device.SetW(off::Predication, tile_predication);
    device.SetB(off::Flags, device.B(off::Flags) & 0xFE);
    device.SetW(off::PredicationSet, 1);
    device.SetW(off::RunPredicationState, run_predication);
  }
  device.SetW(off::TilePredication, tile_predication);
  device.SetW(off::RunPredication, run_predication);
}

// D3D::CleanupGprAllocationSetup (0x82637208): the state a GPR allocation
// change invalidates.
void CleanupGprAllocationSetup(Device device) {
  if (!device)
    return;
  device.Dirty(kPendingStates, Bit(41) | Bit(40) | Bit(39));
  device.Dirty(kPendingFetch, Bit(35));
  device.Dirty(kPendingStates, 0x80 | 0x40 | 0x20);
  device.Dirty(kPendingMisc, 0x80000);
  device.Dirty(kPendingStates, Bit(44) | 0x80000 | 0x100000 | 0x800 | 0x100 | 8 | Bit(37));
  device.Dirty(kPendingFetch, Bit(54));
  device.Dirty(kPendingMisc, Bit(35));
  device.Dirty(kPendingFetch, 0x80000000u);
  // Then SetSurfaceClip, which writes the clip into the ring only.
}

// void D3DDevice_SetShaderGPRAllocation(D3DDevice*, DWORD Flags,
//     DWORD VertexShaderCount, DWORD PixelShaderCount) [0x821EFD38]
void SetShaderGPRAllocation(Device device, u32 flags, u32 vertex_count, u32 pixel_count) {
  if (!device)
    return;
  if (!vertex_count && !pixel_count) {
    vertex_count = 64;
    pixel_count = 64;
  }
  u32 allocation = 0;
  if (!(flags & 1)) {
    pixel_count = Insert(pixel_count, vertex_count, 8, 7);
    allocation = device.W(kGprAllocation);
    allocation = Insert(allocation, pixel_count, 4, 7);
    allocation = (allocation & ~0x7F000u) | ((pixel_count << 4) & 0x7F000u);
  }
  device.SetW(kGprAllocation, allocation);
  // The register writes go into the ring.
  CleanupGprAllocationSetup(device);
}

// void D3DDevice_SetScreenExtentQueryMode(D3DDevice*, D3DSCREENEXTENTQUERYMODE)
// [0x826414C0]
void SetScreenExtentQueryMode(Device device, u32 mode) {
  if (!device)
    return;
  device.SetW(kScreenExtentQueryMode, Insert(device.W(kScreenExtentQueryMode), mode, 12, 2));
}

// void D3DDevice_UnsetAll(D3DDevice*) [0x82634C10]: everything but the
// device's own (InitializePresentationParameters') surfaces.
void UnsetAll(Device device) {
  if (!device)
    return;
  for (u32 i = 0; i < 4; ++i) {
    if (device.W(off::RenderTargets + i * 4) != device.W(off::AutoBackBuffer))
      SetRenderTarget(device, i, 0);
  }
  if (device.W(off::DepthStencil) != device.W(off::AutoDepthStencil))
    SetDepthStencilSurface(device, 0);
  SetVertexShader(device, 0);
  SetPixelShader(device, 0);
  device.SetW(kVertexDeclaration, 0);
  device.Dirty(kPendingStates, 0x80000);
  SetIndices(device, 0);
  for (u32 stream = 0; stream < 16; ++stream)
    SetStreamSource(device, stream, 0, 0, 4);
  for (u32 sampler = 0; sampler < kTextureSamplers; ++sampler)
    SetTexture(device, sampler, 0);
}

// D3D::ResetAllState(CDevice*, BOOL) [0x82255C98]: besides the packets that
// restore the predication and the screen extent mode, every dirty mask set.
void ResetAllState(Device device) {
  if (!device)
    return;
  // Port 1409 (host code round, 2026-12-27): all five full already, as nearly always: SetPending would write nothing.
  const auto full = [&](u32 word) { return LoadRaw<u64>(device.bytes + Device::PendingAt(word)); };
  if (!~(full(0) & full(1) & full(2) & full(3) & full(4)) && SetterField(g_setter_hot.touch_compare, g_touch_compare)) [[likely]]
    return;
  for (u32 word = 0; word < 5; ++word)
    device.SetPending(word, ~u64(0));
}

// D3D::InvalidateConstants (0x82634B90): an invalidate packet, after which
// the constants are not known to be loaded.
void InvalidateConstants(Device device) {
  if (!device)
    return;
  device.SetB(off::Flags3, device.B(off::Flags3) & 0xFE);
  device.SetB(off::Flags1, device.B(off::Flags1) & 0xFB);
}

// D3D::InvalidateConstants (0x82640010): a cache flush packet, then a wait
// for the current fence.
void InvalidateConstantsAndWait(Device device) {
  if (!device)
    return;
  if (const u32 fence = device.W(off::FenceTag))
    BlockOnFence(device.va, fence);
  // The original then spins while the word at +0x2B04 is non-zero; nothing
  // sets it on a device without GPU hardware.
}

// ---------------------------------------------------------------------------
// Clear and Resolve
// ---------------------------------------------------------------------------

namespace {

// Per D3DFORMAT (low 6 bits) its format description; 0xF00 marks a float
// depth format (word_82005200).
constexpr u32 kFormatTable = 0x820FA9D0;  // katamari-nx: 0x82005200->0x820FA9D0
// The register packets between RB_COPY_CONTROL and RB_COPY_DEST_INFO.
constexpr u32 kCopyControl = 0x2A18;
constexpr u32 kCopyDestInfo = 0x2A24;
constexpr u32 kCopyDepthClear = 0x2A28;  // RB_DEPTH_CLEAR's HiZ part
constexpr u32 kDepthClear = 0x2A2C;      // RB_DEPTH_CLEAR

// slw / srw: the shift amount is 6 bits, and 32 or more gives 0.
u32 Slw(u32 value, u32 amount) {
  amount &= 63;
  return amount >= 32 ? 0 : value << amount;
}
u32 Srw(u32 value, u32 amount) {
  amount &= 63;
  return amount >= 32 ? 0 : value >> amount;
}

// The state flush both begin with: the dirty register packets go into the
// ring and their bits are cleared. (Its SetPending_Predicated, 0x82239418,
// clears only bits these masks clear too.)
void FlushStatePackets(Device d) {
  d.TouchTags();  // banjo-nx (2026-10-26, banjo_renut_tags): what they covered stays marked
  // Port 1107: constants the game set before its clear, not state tags: they stay for the next draw's capture (Burnout's
  // bloom pass ran with the scene's constants, and the picture went black).
  if (d3d::kInlineConstantTags)
    return;
  if (const u64 states = d.Pending(kPendingStates))
    d.SetPending(kPendingStates, states & ~(u64(0x1FFFF) | (u64(0x1FFFFFFFFF) << 21)));
  d.SetPending(kPendingFetch, d.Pending(kPendingFetch) & ~(u64(0x1FFFFF) << 34));
  d.SetPending(kPendingMisc, d.Pending(kPendingMisc) & ~u64(0x3FFFFFFFFF));
}

// Port 1407 (host code round, 2026-12-27): whether a Dirty of words 2-4 leaves anything in this device (Device::Dirty's own two
// tests). Not in the drawing one, whose tags are apart: Clear and Resolve asked it 14 to 20 times a call, and worked out
// clears tile by tile for tags nobody was given. Asked once now, and all that only makes tags is in DirtyForClear.
[[gnu::always_inline]] inline bool KeepsTags(const Device &d) {
  return !d3d::kInlineConstantTags && !((g_setter_hot.apart_slots >> d.slot) & 1);
}

// What both leave dirty for the draws after them: they load their own
// shaders and state.
void DirtyAfterClear(Device d) {
  d.Dirty(kPendingStates, Bit(41) | Bit(40) | Bit(39) | 0x80 | 0x40 | 0x20 | Bit(44));
  d.Dirty(kPendingFetch, Bit(35));
  d.Dirty(kPendingMisc, 0x80000);
}

// D3D::ClearRects (0x821D3D20): the dirty bits of one rect clear.
void DirtyClearRects(Device d) {
  d.Dirty(kPendingFetch, 0x80000000u);
  d.Dirty(kPendingStates, Bit(57) | Bit(56) | 0x800 | 8);
  d.Dirty(kPendingMisc, Bit(36));
}

// D3D::ClearSurface (0x821DBFC8): one color target's clear (or, with target
// -1, the depth/stencil one), with the depth/stencil clear while flags have
// it; tiled, in each tile it covers.
void ClearSurface(Device d, u32 flags, i32 target, i32 x1, i32 y1, i32 x2, i32 y2) {
  u32 color_info = 0;
  if (target >= 0) {
    const u32 surface = d.W(off::RenderTargets + u32(target) * 4);
    if (const auto *s = surface ? GuestPtr<const be_u32>(surface) : nullptr)
      color_info = s[7];
  }
  if (flags & 0x20)
    d.Dirty(kPendingStates, 0x10000000);
  // A fast clear: only without a depth/stencil part, and over at least a
  // tile.
  if (!(flags & 0x30)) {
    const u32 format = Extract(color_info, 16, 4);
    if (format != 5 && format != 7 && format != 15) {
      const u32 msaa = Extract(d.W(off::SurfaceInfo), 16, 2);
      const i32 min_width = msaa >= 2 ? 40 : 80;
      const i32 min_height = msaa == 0 ? 16 : 8;
      if (x2 - x1 >= min_width && y2 - y1 >= min_height)
        d.Dirty(kPendingStates, 0x100 | Bit(55) | 0x10000000);
    }
  }
  if (!TilingBoundSurfaces(d)) {
    DirtyClearRects(d);
    return;
  }
  u32 predication = d.W(off::Predication);
  if ((d.B(off::Flags3) & 0x20) && (d.B(off::Flags) & 0x40) && (predication & 0x15555555u)) {
    if (flags & 0x30)
      DirtyClearRects(d);
    predication &= 0xEAAAAAAAu;
  }
  const u32 tiles = d.W(off::TileCount);
  for (u32 i = 0; i < tiles; ++i) {
    const u32 tile = off::TileRects + i * 16;
    const i32 left = std::max(x1, i32(d.W(tile)));
    const i32 top = std::max(y1, i32(d.W(tile + 4)));
    const i32 right = std::min(x2, i32(d.W(tile + 8)));
    const i32 bottom = std::min(y2, i32(d.W(tile + 12)));
    if (left < right && top < bottom && (Slw(3, i * 2) & predication))
      DirtyClearRects(d);
  }
}

// Clear's tags, for a device that keeps them (port 1407: out of Clear, unchanged).
[[gnu::noinline]] void DirtyForClear(Device device, u32 flags, i32 x1, i32 y1, i32 x2, i32 y2) {
  DirtyAfterClear(device);
  device.Dirty(kPendingStates, 0x80000 | 0x100000);
  if (!(flags & 0xF)) {
    ClearSurface(device, flags, -1, x1, y1, x2, y2);
  } else {
    device.Dirty(kPendingStates, Bit(37) | 0x200 | 0x400);
    for (u32 i = 0; i < 4; ++i) {
      if ((flags & (1u << i)) && device.W(off::RenderTargets + i * 4)) {
        ClearSurface(device, flags, i32(i), x1, y1, x2, y2);
        flags &= ~0xF0u;  // depth and stencil with the first target
      }
    }
  }
  device.Dirty(kPendingStates, 0x20000);
}

// Resolve's, after the flush (port 1407: out of Resolve, unchanged).
[[gnu::noinline]] void DirtyForResolve(Device device, u32 flags, const be_u32 *texture) {
  if (flags & 0x200)
    device.Dirty(kPendingStates, 0x20000);
  DirtyAfterClear(device);
  // The source color target's info, for a destination with field 2-3 of
  // dword 7 at 3 and a target in EDRAM format 1 (8_8_8_8_GAMMA).
  const u32 source = flags & 7;
  if (texture && Extract(texture[0x1C / 4], 2, 2) == 3 && source != 4) {
    const u32 slot = source ? source + 1 : 0;
    if ((device.W(off::Color0Info + slot * 4) & 0xF0000) == 0x10000)
      device.Dirty(kPendingStates, Bit(56 - slot));
  }
  device.Dirty(kPendingStates, 0x80000 | 8 | 0x18000 | 0x800 | 0x100);
  device.Dirty(kPendingFetch, 0x80000000u);
}

// RB_DEPTH_CLEAR for a resolve's depth/stencil clear (sub_821C9D00): 24-bit
// depth, or float depth in the depth surface's (or the parameters') format.
void SetDepthClear(Device d, u32 parameters, float z, u32 stencil) {
  bool float_depth;
  if (parameters) {
    const auto *table = GuestPtr<const be_u16>(kFormatTable);
    const auto *p = GuestPtr<const be_u32>(parameters);
    float_depth = table && p && (u32(table[p[2] & 0x3F]) & 0xF00) != 0;
  } else {
    float_depth = (d.H(off::DepthInfo) & 1) != 0;
  }
  u32 value, high;
  if (!float_depth) {
    value = (u32(TruncateToI64(z * 16777215.0f)) << 8) | stencil;  // flt_8219F884
    high = u32(TruncateToI64(z * 2047.0f));                         // flt_8219F880
  } else {
    const u32 bits = std::bit_cast<u32>(z);
    u32 depth;
    if (bits & 0x80000000u) {
      depth = 0;
    } else if ((bits >> 23) < 0x71) {
      const u32 shift = 0x71 - ((bits >> 23) & 0xFF);
      depth = Srw((Slw(1, shift - 1) + (bits & 0x7FFFFF)) | 0x800000, shift);
    } else {
      depth = ((bits & 0x07800000) | (bits + 4)) >> 3;
    }
    value = Insert(stencil, depth, 8, 24);
    high = value >> 21;
  }
  d.SetW(kDepthClear, value);
  const u32 stencil_differs = stencil != d.B(off::HiControl + 2) ? 0x800 : 0;
  const u32 hi_bit = (~d.W(off::HiControl) & 0x20) << 6;
  d.SetW(kCopyDepthClear, (stencil_differs ^ hi_bit) | high);
  d.Dirty(kPendingMisc, 0x300);
}

#if defined(__SWITCH__)
// Port 1647 (speed round, 2026-12-27): Clear and Resolve for the drawing device (SetterHot::plain: its setters leave no tags). What is
// left of them is the rect, four flag bytes that are one word, and the tags of the game's own inline setters, which are
// nearly always all given to a draw by then. They went a byte at a time through StoreByte, each with the general questions.
// The bits to clear in the flags' bytes 2 and 3, then the bits to set in byte 1.
[[gnu::always_inline]] inline void PlainPacketsOut(setters::PlainDevice d, u8 clear2, u8 clear3, u8 set1, u64 marks) {
  if (LoadRaw<u64>(d.bytes + Device::PendingAt(kPendingStates)) | LoadRaw<u64>(d.bytes + Device::PendingAt(kPendingFetch)) |
      LoadRaw<u64>(d.bytes + Device::PendingAt(kPendingMisc))) [[unlikely]]
    FlushStatePackets(d.General());
  if constexpr (off::Flags % 4 == 0 && off::Flags1 == off::Flags + 1 && off::Flags2 == off::Flags + 2 &&
                off::Flags3 == off::Flags + 3) {
    const u32 raw = (d.Raw(off::Flags) & ~(u32(clear2) << 16 | u32(clear3) << 24)) | u32(set1) << 8;
    d.Put<off::Flags>(__builtin_bswap32(raw), marks);
  } else {  // (a port's device may keep them apart)
    d.PutByte<off::Flags1>(u8(d.B(off::Flags1) | set1), marks);
    d.PutByte<off::Flags2>(u8(d.B(off::Flags2) & ~clear2), marks);
    d.PutByte<off::Flags3>(u8(d.B(off::Flags3) & ~clear3), marks);
  }
  d.Mark(marks);
}
void PlainClear(setters::PlainDevice d, u32 flags, const Rect *rect) {
  int32x2_t first, last;
  if (rect) {
    static_assert(sizeof(Rect) == 16);
    const int32x4_t all = vld1q_s32(&rect->x1);
    first = vget_low_s32(all), last = vget_high_s32(all);
  } else {
    const u32 target = d.Raw(off::RenderTargets);
    const u32 surface = __builtin_bswap32(target ? target : d.Raw(off::DepthStencil));
    if (!surface)
      return;
    const u32 size = d.Guest(surface)[9];
    first = vdup_n_s32(0);
    last = vcreate_s32(BoundSurfacesTiled(d) ? u64(d.W(off::TilingExtent + 4)) << 32 | d.W(off::TilingExtent)
                                             : u64(Extract(size, 3, 15) + 1) << 32 | ((size >> 18) + 1));
  }
  if (!d.Raw(off::DepthStencil) && !(flags & ~0xF0u))
    return;
  // Within the viewport, and the scissor while it is enabled. (TruncateToI32: a NaN is the most negative number.)
  const float32x4_t viewport = vreinterpretq_f32_u8(setters::Swapped(vld1q_u8(d.bytes + kViewport)));
  const int32x4_t at = vbslq_s32(vceqq_f32(viewport, viewport), vcvtq_s32_f32(viewport), vdupq_n_s32(INT32_MIN));
  first = vmax_s32(first, vget_low_s32(at));
  last = vmin_s32(last, vadd_s32(vget_low_s32(at), vget_high_s32(at)));
  if (d.Raw(kScissorTestEnable)) {
    const int32x4_t cut = vreinterpretq_s32_u8(setters::Swapped(vld1q_u8(d.bytes + off::ScissorRect)));
    first = vmax_s32(first, vget_low_s32(cut));
    last = vmin_s32(last, vget_high_s32(cut));
  }
  if (vget_lane_u64(vreinterpret_u64_u32(vcle_s32(last, first)), 0))
    return;
  PlainPacketsOut(d, 0, 1, 4, 0);
}
void PlainResolve(setters::PlainDevice d, u32 flags, u32 dest_texture, float clear_z, u32 clear_stencil, u32 parameters) {
  if (flags & 0x200)
    SetDepthClear(d.General(), parameters, clear_z, clear_stencil);
  if (dest_texture) {
    u32 *const texture = const_cast<u32 *>(d.Guest<u32>(dest_texture));
    const u32 fence = d.Raw(off::FenceTag);  // (guest order, both)
    texture[2] = fence;  // Fence
    if (fence)
      texture[3] = fence;  // ReadFence
  }
  u64 marks = 0;
  d.Put<kCopyControl>(0, marks);
  d.Put<kCopyDestInfo>(0, marks);
  PlainPacketsOut(d, 8, 1, flags & 0x200 ? 4 : 0, marks);
}
#endif

}  // namespace

void Clear(Device device, u32 flags, const Rect *rect) {
#if defined(__SWITCH__)
  if (const u64 plain = PlainOf(device)) {  // port 1647
    PlainClear(setters::PlainDevice(plain, BaseOf(device)), flags, rect);
    return CodeStep(CodeSite::kClear);      // port 1720: the drawing device's calls alone, one thread
  }
#endif
  if (!device)
    return;
  Rect r;
  if (rect) {
    r = *rect;
  } else {
    // D3DDevice_ClearF: the bound target's size, or the tiling extent.
    const u32 target = device.W(off::RenderTargets);
    const u32 surface = target ? target : device.W(off::DepthStencil);
    const auto *s = surface ? GuestPtr<const be_u32>(surface) : nullptr;
    if (!s)
      return;
    const u32 size = s[9];
    r = {0, 0, i32((size >> 18) + 1), i32(Extract(size, 3, 15) + 1)};
    if (TilingBoundSurfaces(device)) {
      r.x2 = i32(device.W(off::TilingExtent));
      r.y2 = i32(device.W(off::TilingExtent + 4));
    }
  }
  if (!device.W(off::DepthStencil)) {
    flags &= ~0xF0u;
    if (!flags)
      return;
  }
  // Within the viewport, and the scissor while it is enabled.
  const i32 vx = TruncateToI32(device.F(kViewport));
  const i32 vy = TruncateToI32(device.F(kViewport + 4));
  const i32 vw = TruncateToI32(device.F(kViewport + 8));
  const i32 vh = TruncateToI32(device.F(kViewport + 12));
  i32 x1 = std::max(r.x1, vx);
  i32 y1 = std::max(r.y1, vy);
  i32 x2 = std::min(r.x2, vw + vx);
  i32 y2 = std::min(r.y2, vh + vy);
  if (device.W(kScissorTestEnable)) {
    x1 = std::max(x1, i32(device.W(off::ScissorRect)));
    y1 = std::max(y1, i32(device.W(off::ScissorRect + 4)));
    x2 = std::min(x2, i32(device.W(off::ScissorRect + 8)));
    y2 = std::min(y2, i32(device.W(off::ScissorRect + 12)));
  }
  if (x2 <= x1 || y2 <= y1)
    return;
  FlushStatePackets(device);
  device.SetB(off::Flags3, device.B(off::Flags3) & 0xFE);
  if (KeepsTags(device))
    DirtyForClear(device, flags, x1, y1, x2, y2);
  // SetSurfaceClip writes the window scissor into the ring.
  device.SetB(off::Flags1, device.B(off::Flags1) | 4);
}

// The copy's register images (RB_COPY_*, the destination's address, pitch and
// format, and the packed clear color) are only read by the GPU's copy; their
// dirty bits are kept.
void Resolve(Device device, u32 flags, u32 dest_texture, float clear_z, u32 clear_stencil,
             u32 parameters) {
#if defined(__SWITCH__)
  if (const u64 plain = PlainOf(device)) {  // port 1647
    PlainResolve(setters::PlainDevice(plain, BaseOf(device)), flags, dest_texture, clear_z, clear_stencil, parameters);
    return CodeStep(CodeSite::kResolve);
  }
#endif
  if (!device)
    return;
  auto *texture = dest_texture ? GuestPtr<be_u32>(dest_texture) : nullptr;
  const bool keeps_tags = KeepsTags(device);  // port 1407
  if (keeps_tags)
    device.Dirty(kPendingMisc, texture && Extract(texture[0x30 / 4], 9, 2) == 2 ? 0x3C00 | 4 : 0x3C00);  // 4, a volume: RB_COPY_DEST's slice
  if (flags & 0x200)
    SetDepthClear(device, parameters, clear_z, clear_stencil);
  if (flags & 0x100)
    device.Dirty(kPendingMisc, 0xC0);  // SetColorClear (0x8225EB58)
  FlushStatePackets(device);
  device.SetB(off::Flags2, device.B(off::Flags2) & 0xF7);
  if (flags & 0x200)
    device.SetB(off::Flags1, device.B(off::Flags1) | 4);
  device.SetB(off::Flags3, device.B(off::Flags3) & 0xFE);
  if (keeps_tags)
    DirtyForResolve(device, flags, texture);
  const u32 fence = device.W(off::FenceTag);
  if (texture)
    texture[2] = fence;  // Fence
  device.SetW(kCopyControl, 0);
  device.SetW(kCopyDestInfo, 0);
  if (texture && fence)
    texture[3] = fence;  // ReadFence
  // Without a fence (a device recording a command buffer) the destination
  // goes into the buffer's resource list, the GPU's.
}

// ---------------------------------------------------------------------------
// Memexport
// ---------------------------------------------------------------------------

namespace {

constexpr u32 kExportAddress = 0x2898;       // [Index]: the stream's GPU address
constexpr u32 kExportCount = 0x34A8;         // BeginExports not yet ended (katamari-nx: 0x34C0->0x34A8)
constexpr u32 kExportNanVertexDone = 0x34AC;  // katamari-nx: 0x34C4->0x34AC
constexpr u32 kExportFlags = 0x34B0;  // katamari-nx: 0x34C8->0x34B0
// N&B's switches for the two GPU workarounds below (dword_82E1A9E4/9E8). katamari-nx: XDK 2.0.5632 has no memexport
// (no BeginExport / EndExport, the export hooks are not registered), so no such words: 0 = not set.
constexpr u32 kSkipExportNanVertex = 0;
constexpr u32 kSkipExport512Pixels = 0;

u32 GuestWord(u32 va) {
  if (!va)
    return 0;
  const auto *p = GuestPtr<const be_u32>(va);
  return p ? u32(*p) : 0;
}

// DoBeginExportNanVertex (0x8263D740): a draw of one NaN vertex, from its own
// shaders and state.
void ExportNanVertex(Device d) {
  if (GuestWord(kSkipExportNanVertex))
    return;
  d.Dirty(kPendingStates, 0x80000 | Bit(41) | Bit(40) | Bit(39) | 8);
}

// DoEndExport512Pixels (0x8263D898): a 512-pixel draw, from its own shaders
// and state.
void Export512Pixels(Device d) {
  if (GuestWord(kSkipExport512Pixels))
    return;
  d.Dirty(kPendingStates, Bit(41) | Bit(40) | Bit(39));
  d.Dirty(kPendingFetch, Bit(35));
  d.Dirty(kPendingStates, 0x80 | 0x40 | 0x20);
  d.Dirty(kPendingMisc, 0x80000);
  d.Dirty(kPendingStates, Bit(44) | 0x80000 | 0x100000 | 0x800 | 0x100 | 8 | Bit(37));
  d.Dirty(kPendingFetch, Bit(54));
  d.Dirty(kPendingMisc, Bit(35));
  // Then SetSurfaceClip, which writes the clip into the ring only.
}

}  // namespace

void BeginExport(Device device, u32 index, u32 resource, u32 flags) {
  const auto *r = resource ? GuestPtr<const be_u32>(resource) : nullptr;
  if (!device || !r || index > 51)
    return;
  u32 address;
  switch (r[0] & 0xF) {  // Common: the resource type
    case 1:  // vertex buffer
      address = r[6] & ~3u;
      break;
    case 3:  // texture: its base, or its mips without one
      address = r[8] & ~0xFFFu;
      if (!address)
        address = r[12] & ~0xFFFu;
      break;
    default:
      address = r[6];
      break;
  }
  device.SetW(kExportAddress + index * 4, GpuAddress(address));
  device.Dirty(kPendingStates, Bit(51 - index));
  if (!device.W(kExportCount) && (flags == 0xA || !device.W(kExportNanVertexDone)))
    ExportNanVertex(device);
  device.SetW(kExportFlags, flags & 3);
  device.SetW(kExportNanVertexDone, 0);
  device.SetW(kExportCount, device.W(kExportCount) + 1);
}

// The written range's cache invalidation (InvalidateCaches 0x8223A388) goes
// into the ring.
void EndExport(Device device, u32 index, u32 resource, u32 flags) {
  if (!device || index > 51)
    return;
  device.SetW(kExportAddress + index * 4, 0);
  if (auto *r = resource ? GuestPtr<be_u32>(resource) : nullptr) {
    if (const u32 fence = device.W(off::FenceTag)) {
      r[2] = fence;  // Fence
      r[3] = fence;  // ReadFence
    }
    // Otherwise the command buffer's resource list, the GPU's.
  }
  const u32 count = device.W(kExportCount) - 1;
  device.SetW(kExportCount, count);
  if (count || flags == 1)
    ExportNanVertex(device);
  else if (flags != 2)
    Export512Pixels(device);
  device.SetW(kExportNanVertexDone, (!count && flags == 1) ? 1 : 0);
}

// banjo-nx (2026-10-26, banjo_renut_tags): the slots of d3d_native.h.
Device DeviceOf(u32 va) { return DeviceAt(va); }  // port 1408
u32 TouchSlotSlow(u32 va) {
  u32 slot = 0;
  if (va) {
    for (u32 i = 1; i < kTouchSlots; ++i) {
      if (g_touch_va[i].load(std::memory_order_acquire) == va) {
        slot = i;
        break;
      }
    }
  }
  const u32 index = TouchMapIndex(va);
  if (!slot)
    slot = kTouchSlots + index % kTouchSinks;
  g_touch_map[index].store(uint64_t(va) << 32 | slot, std::memory_order_relaxed);
  return slot;
}

void TrackDeviceTouches(u32 va) {
  if (!va)
    return;
  if (g_setter_hot.dev_va == va) {  // pgr4-nx (A/B 612): a device made at the drawing device's address: its slot anew
    g_setter_hot.dev_va = 0;
    PublishPlainDevice();  // port 1401
  }
  for (u32 i = 1; i < kTouchSlots; ++i) {
    if (g_touch_va[i].load(std::memory_order_acquire) == va) {
      g_touch[i].chunks = ~uint64_t(0);  // made again: nothing known
      return;
    }
  }
  for (u32 i = 1; i < kTouchSlots; ++i) {
    u32 expected = 0;
    if (g_touch_va[i].load(std::memory_order_relaxed) != 0)
      continue;
    // Every chunk marked before the slot is anyone's: the device's first op compares them all.
    g_touch[i].chunks = ~uint64_t(0);
    if (g_touch_va[i].compare_exchange_strong(expected, va, std::memory_order_acq_rel)) {
      g_touch_map[TouchMapIndex(va)].store(uint64_t(va) << 32 | i, std::memory_order_release);
      return;
    }
  }
  // No slot left: the device marks its threads' sinks and is compared whole.
}

}  // namespace renut::gpu::native

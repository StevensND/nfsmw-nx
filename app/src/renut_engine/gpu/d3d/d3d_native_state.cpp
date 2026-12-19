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
#include <rex/latched_switch.h>  // port 459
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

namespace {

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
constexpr std::array<u32, 17> kAnisoFilter = {0, 0, 2, 2, 3, 3, 3, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5};

float AsFloat(u32 bits) {
  return std::bit_cast<float>(bits);
}

constexpr u64 Bit(u32 n) {
  return u64(1) << n;
}

// The sampler's fetch constant dirty bit (D3DTag_FetchConstant).
constexpr u64 FetchBit(u32 fetch_constant) {
  return Bit(31 - fetch_constant);
}

u32 Fetch(u32 sampler, u32 dword) {
  return off::TextureFetch + sampler * 24 + dword * 4;
}

// ---------------------------------------------------------------------------
// Blend
// ---------------------------------------------------------------------------

// RB_BLENDCONTROL from the blend state: without separate alpha blending the
// alpha fields repeat the color ones.
u32 BlendControl(u32 blend, bool separate_alpha) {
  if (separate_alpha)
    return blend;
  u32 alpha = (blend & 0x1010) | ((blend & 0xFFFF) << 4);
  alpha = (alpha << 12) & 0xFFFF0000u;
  alpha &= ~0x00100000u;
  alpha &= ~0x10000000u;
  return alpha | (blend & 0xFFFF);
}

void StoreBlendControl(Device d, u32 value, bool separate_order) {
  // renut-ultimate (2026-12-18, A/B 735): the four words (1-3 contiguous, 0 on the line before) as two grouped compares:
  // the same final words in either order below, the same lines marked (only those holding a change).
  if (GroupedWritesOk(d, kRound3Blend)) {
    const u32 three[3] = {value, value, value};
    d.SetWordsCompared(off::BlendControl1, three);
    const u32 one[1] = {value};
    d.SetWordsCompared(off::BlendControl0, one);
    d.Dirty(kPendingStates, 0x400 | 4 | 2 | 1);
    return;
  }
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

// SrcBlend/DestBlend/BlendOp (color): applied while blending is enabled.
void SetBlendColorField(Device d, u32 value, u32 shift, u32 width) {
  d.SetW(kBlendState, Insert(d.W(kBlendState), value, shift, width));
  const u32 flags = d.W(kBlendFlags);
  if (!(flags & 0x80000000u))
    return;
  StoreBlendControl(d, BlendControl(d.W(kBlendState), (flags & 0x40000000u) != 0), true);
}

// The alpha fields: applied while blending with separate alpha.
void SetBlendAlphaField(Device d, u32 value, u32 shift, u32 width) {
  const u32 blend = Insert(d.W(kBlendState), value, shift, width);
  d.SetW(kBlendState, blend);
  const u32 flags = d.W(kBlendFlags);
  if (!(flags & 0x80000000u) || !(flags & 0x40000000u))
    return;
  StoreBlendControl(d, blend, true);
}

// ---------------------------------------------------------------------------
// Render states (off_82E506F0 order)
// ---------------------------------------------------------------------------

void RsNone(Device, u32) {}

void RsZEnable(Device d, u32 v) {  // 0x82635740
  d.SetW(kZEnable, v);
  if (!d.W(off::DepthStencil))
    v = 0;
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, 1, 1));
  d.Dirty(kPendingStates, 0x800 | 0x20000);
}
void RsZFunc(Device d, u32 v) {  // 0x821CB040
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, 4, 3));
  d.Dirty(kPendingStates, 0x800 | 0x20000);
}
void RsZWriteEnable(Device d, u32 v) {  // 0x82635780
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, 2, 1));
  d.Dirty(kPendingStates, 0x800);
}
void RsFillMode(Device d, u32 v) {  // 0x8225D148
  d.SetW(off::ModeControl, Insert(d.W(off::ModeControl), v, 3, 8));
  d.Dirty(kPendingStates, 0x40);
}
void RsCullMode(Device d, u32 v) {  // 0x8225D168
  d.SetW(off::ModeControl, (d.W(off::ModeControl) & ~7u) | (v & 7));
  d.Dirty(kPendingStates, 0x40);
}
void RsAlphaBlendEnable(Device d, u32 v) {  // 0x821F9748
  const u32 flags = Insert(d.W(kBlendFlags), v, 31, 1);
  d.SetW(kBlendFlags, flags);
  u32 control = BlendControl(d.W(kBlendState), (flags & 0x40000000u) != 0);
  if (!v)
    control = 0x10001;
  StoreBlendControl(d, control, false);
}
void RsSeparateAlphaBlendEnable(Device d, u32 v) {  // 0x821F96C0
  const u32 flags = Insert(d.W(kBlendFlags), v, 30, 1);
  d.SetW(kBlendFlags, flags);
  u32 control = BlendControl(d.W(kBlendState), v != 0);
  if (!(flags >> 31))
    control = 0x10001;
  StoreBlendControl(d, control, true);
}
void RsBlendFactor(Device d, u32 v) {  // 0x8223D118
  d.SetF(0x28E8, float(v & 0xFF) * kInv255);           // blue
  d.SetF(0x28E4, float((v >> 8) & 0xFF) * kInv255);    // green
  d.SetF(0x28E0, float((v >> 16) & 0xFF) * kInv255);   // red
  d.SetF(0x28EC, float(v >> 24) * kInv255);            // alpha
  d.Dirty(kPendingStates, u64(0xF) << 33);
}
void RsSrcBlend(Device d, u32 v) {  // 0x821FF1D0
  SetBlendColorField(d, v, 0, 5);
}
void RsDestBlend(Device d, u32 v) {  // 0x821FF8D8
  SetBlendColorField(d, v, 8, 5);
}
void RsBlendOp(Device d, u32 v) {  // 0x821F54F0
  SetBlendColorField(d, v, 5, 3);
}
void RsSrcBlendAlpha(Device d, u32 v) {  // 0x82235CD8
  SetBlendAlphaField(d, v, 16, 5);
}
void RsDestBlendAlpha(Device d, u32 v) {  // 0x821EFB00
  SetBlendAlphaField(d, v, 24, 5);
}
void RsBlendOpAlpha(Device d, u32 v) {  // 0x821EE830
  SetBlendAlphaField(d, v, 21, 3);
}
void RsAlphaTestEnable(Device d, u32 v) {  // 0x82635498
  d.SetW(off::ColorControl, Insert(d.W(off::ColorControl), v, 3, 1));
  d.Dirty(kPendingStates, 0x200 | 0x40000);
}
void RsAlphaRef(Device d, u32 v) {  // 0x82635550
  d.SetF(0x2904, float(v) * kInv255);
  d.Dirty(kPendingStates, 0x8000000);
}
void RsAlphaFunc(Device d, u32 v) {  // 0x826355B8
  d.SetW(off::ColorControl, (d.W(off::ColorControl) & ~7u) | (v & 7));
  d.Dirty(kPendingStates, 0x200);
}
void RsStencilEnable(Device d, u32 v) {  // 0x826357C0
  d.SetW(kStencilEnable, v);
  if (!d.W(off::DepthStencil))
    v = 0;
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, 0, 1));
  d.Dirty(kPendingStates, 0x800 | 0x20000);
}

template <u32 Shift, u64 Bits>
void RsDepthControlField(Device d, u32 v) {
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, Shift, 3));
  d.Dirty(kPendingStates, Bits);
}

void RsTwoSidedStencilMode(Device d, u32 v) {  // 0x82635800
  d.SetW(off::DepthControl, Insert(d.W(off::DepthControl), v, 7, 1));
  d.Dirty(kPendingStates, 0x800 | 0x20000);
}
void RsStencilRef(Device d, u32 v) {  // 0x826359D8
  d.SetB(0x2903, u8(v));
  d.Dirty(kPendingStates, 0x10000000);
}
void RsStencilMask(Device d, u32 v) {  // 0x826359F8
  d.SetB(0x2902, u8(v));
  d.Dirty(kPendingStates, 0x10000000);
}
void RsStencilWriteMask(Device d, u32 v) {  // 0x82635A18
  d.SetB(0x2901, u8(v));
  d.Dirty(kPendingStates, 0x10000000);
}
void RsCCWStencilRef(Device d, u32 v) {  // 0x82635A38
  d.SetB(0x28FF, u8(v));
  d.Dirty(kPendingStates, 0x20000000);
}
void RsCCWStencilMask(Device d, u32 v) {  // 0x82635A58
  d.SetB(0x28FE, u8(v));
  d.Dirty(kPendingStates, 0x20000000);
}
void RsCCWStencilWriteMask(Device d, u32 v) {  // 0x82635A78
  d.SetB(0x28FD, u8(v));
  d.Dirty(kPendingStates, 0x20000000);
}
void RsClipPlaneEnable(Device d, u32 v) {  // 0x8225D188
  d.SetW(off::ClipControl, (d.W(off::ClipControl) & ~0x3Fu) | v);
  d.SetW(0x28B4, v ? 0x1000u : 0u);
  d.Dirty(kPendingStates, 0x80 | Bit(44));
}
void RsPointSize(Device d, u32 v) {  // 0x82635CC0
  d.SetW(kPointSize, v);
  const u16 size = u16(TruncateToI32(AsFloat(v) * 8.0f));
  d.SetH(0x2966, size);
  d.SetH(0x2964, size);
  d.Dirty(kPendingFetch, Bit(54));
}
void RsPointSizeMin(Device d, u32 v) {  // 0x82635D20
  d.SetW(kPointSizeMin, v);
  d.SetH(0x296A, u16(TruncateToI32(AsFloat(v) * 16.0f)));
  d.Dirty(kPendingFetch, Bit(53));
}
void RsPointSpriteEnable(Device d, u32 v) {  // 0x82635CB0
  d.SetW(kPointSpriteEnable, v);
}
void RsPointSizeMax(Device d, u32 v) {  // 0x822371C0
  d.SetW(kPointSizeMax, v);
  d.SetH(0x2968, u16(TruncateToI32(AsFloat(v) * 16.0f)));
  d.Dirty(kPendingFetch, Bit(53));
}
void RsMultiSampleAntiAlias(Device d, u32 v) {  // 0x82635B98
  d.SetW(off::ModeControl, Insert(d.W(off::ModeControl), v, 15, 1));
  d.Dirty(kPendingStates, 0x40);
}
void RsMultiSampleMask(Device d, u32 v) {  // 0x82635BC8
  d.SetW(0x2A00, v & 0xFFFF);
  d.Dirty(kPendingMisc, 0x80000);
}
void RsScissorTestEnable(Device d, u32 v) {  // 0x82635AA8
  d.SetW(kScissorTestEnable, v);
  SetScissorRect(d, i32(d.W(off::ScissorRect)), i32(d.W(off::ScissorRect + 4)),
                 i32(d.W(off::ScissorRect + 8)), i32(d.W(off::ScissorRect + 12)));
}
void RsSlopeScaleDepthBias(Device d, u32 v) {  // 0x82635AC0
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
void RsDepthBias(Device d, u32 v) {  // 0x821CAFA8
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

template <u32 Target>
void RsColorWriteEnable(Device d, u32 v) {  // 0x821CAF70, 0x82635BF0, 0x82635C30, 0x82635C70
  d.SetW(kColorWriteEnable + Target * 4, v);
  if (!d.W(off::RenderTargets + Target * 4))
    v = 0;
  d.SetW(off::ColorMask, Insert(d.W(off::ColorMask), v, Target * 4, 4));
  d.Dirty(kPendingStates, Bit(37));
}

void RsTessellationMode(Device d, u32 v) {  // 0x826363C8
  d.SetW(0x2978, (d.W(0x2978) & ~3u) | (v & 3));
  d.Dirty(kPendingFetch, Bit(49));
}
void RsMinTessellationLevel(Device d, u32 v) {  // 0x82636358
  d.SetW(0x2980, v);
  d.Dirty(kPendingFetch, Bit(47));
}
void RsMaxTessellationLevel(Device d, u32 v) {  // 0x82636390
  d.SetW(0x297C, v);
  d.Dirty(kPendingFetch, Bit(48));
}

// Wrap0-7 in PA_SU_WRAPPING0 (0x292C), Wrap8-15 in WRAPPING1 (0x2930). The
// first of each word ORs the value in unmasked, as N&B's code does.
template <u32 Index>
void RsWrap(Device d, u32 v) {  // 0x82635D88 + ...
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

void RsViewportEnable(Device d, u32 v) {  // 0x821D53E8
  d.SetW(0x294C, v ? 0x43Fu : 0x400u);
  d.SetW(off::ClipControl, Insert(d.W(off::ClipControl), v ? 0 : 1, 16, 1));
  d.Dirty(kPendingStates, 0x20 | 0x80);
}

// RB_COLOR*_INFO's format for high precision blending (2, 3, 10 and 12 have
// an alternative), as HighPrecisionBlendEnable and SetRenderTarget apply it.
// 'slot' is the target's register (0, 2, 3, 4: DepthInfo sits at 1).
void ApplyHighPrecisionBlend(Device d, u32 slot, u32 enable) {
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

template <u32 Target>
void RsHighPrecisionBlendEnable(Device d, u32 v) {  // 0x826360F8 + 0x98 * Target
  d.SetW(kHighPrecisionBlend + Target * 4, v);
  if (!d.W(off::RenderTargets + Target * 4))
    return;
  ApplyHighPrecisionBlend(d, Target ? Target + 1 : 0, v);
}

void RsHalfPixelOffset(Device d, u32 v) {  // 0x82636400
  d.SetW(0x29C0, (d.W(0x29C0) & ~1u) | (v & 1));
  d.Dirty(kPendingMisc, Bit(35));
}
void RsPrimitiveResetEnable(Device d, u32 v) {  // 0x82636438
  d.SetW(off::ModeControl, Insert(d.W(off::ModeControl), v, 21, 1));
  d.Dirty(kPendingStates, 0x40);
}
void RsPrimitiveResetIndex(Device d, u32 v) {  // 0x82636468
  d.SetW(0x28D8, v);
  d.Dirty(kPendingStates, Bit(38));
}
void RsAlphaToMaskEnable(Device d, u32 v) {  // 0x82636490
  d.SetW(off::ColorControl, Insert(d.W(off::ColorControl), v, 4, 1));
  d.Dirty(kPendingStates, 0x200);
}
void RsAlphaToMaskOffsets(Device d, u32 v) {  // 0x826364C0
  d.SetW(off::ColorControl, Insert(d.W(off::ColorControl), v, 24, 8));
  d.Dirty(kPendingStates, 0x200);
}
void RsGuardBandX(Device d, u32 v) {  // 0x826364E8
  d.SetW(0x29CC, v);
  d.Dirty(kPendingMisc, Bit(32));
}
void RsGuardBandY(Device d, u32 v) {  // 0x82636518
  d.SetW(0x29C4, v);
  d.Dirty(kPendingMisc, Bit(34));
}
void RsDiscardBandX(Device d, u32 v) {  // 0x82636548
  d.SetW(0x29D0, v);
  d.Dirty(kPendingMisc, 0x80000000u);
}
void RsDiscardBandY(Device d, u32 v) {  // 0x82636570
  d.SetW(0x29C8, v);
  d.Dirty(kPendingMisc, Bit(33));
}
void RsHiStencilEnable(Device d, u32 v) {  // 0x826365E0
  d.SetW(off::HiControl, Insert(d.W(off::HiControl), v, 3, 1));
  d.Dirty(kPendingStates, 0x100);
}
void RsHiStencilWriteEnable(Device d, u32 v) {  // 0x82636610
  d.SetW(off::HiControl, Insert(d.W(off::HiControl), v, 2, 1));
  d.Dirty(kPendingStates, 0x100);
}
void RsHiStencilFunc(Device d, u32 v) {  // 0x82636640
  d.SetW(off::HiControl, Insert(d.W(off::HiControl), v, 5, 1));
  d.Dirty(kPendingStates, 0x100);
}
void RsHiStencilRef(Device d, u32 v) {  // 0x82636670
  d.SetB(0x2942, u8(v));
  d.Dirty(kPendingStates, 0x100);
}
void RsPresentInterval(Device d, u32 v) {  // 0x82636690
  d.SetW(kPresentInterval, v);
}
void RsPresentImmediateThreshold(Device d, u32 v) {  // 0x826366A0
  d.SetW(kBlendFlags, Insert(d.W(kBlendFlags), v, 23, 7));
}
void RsHiZEnable(Device d, u32 v) {  // 0x826365A0
  d.SetW(kBlendFlags, Insert(d.W(kBlendFlags), v, 20, 3));
  d.Dirty(kPendingStates, 0x20000);
}
void RsHiZWriteEnable(Device d, u32 v) {  // 0x82257938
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
void RsLastPixel(Device d, u32 v) {  // 0x82635660
  d.SetW(0x29B8, Insert(d.W(0x29B8), v, 10, 1));
  d.Dirty(kPendingMisc, Bit(37));
}
void RsLineWidth(Device d, u32 v) {  // 0x82635698
  d.SetH(0x296E, u16(TruncateToI64(AsFloat(v) * 8.0f)));
  d.Dirty(kPendingFetch, Bit(52));
}
void RsBuffer2Frames(Device d, u32 v) {  // 0x82635710
  const u32 flags = d.W(kBehaviorFlags2);
  d.SetW(kBehaviorFlags2, v ? (flags | 1) : (flags & ~1u));
}

using RenderStateFn = void (*)(Device, u32);
constexpr u32 kRenderStates = 101;
constexpr RenderStateFn kRenderStateFns[kRenderStates] = {
    RsNone, RsNone, RsNone, RsNone, RsNone, RsNone, RsNone, RsNone, RsNone, RsNone,  // 0-9
    RsZEnable,                                   // 10
    RsZFunc,                                     // 11
    RsZWriteEnable,                              // 12
    RsFillMode,                                  // 13
    RsCullMode,                                  // 14
    RsAlphaBlendEnable,                          // 15
    RsSeparateAlphaBlendEnable,                  // 16
    RsBlendFactor,                               // 17
    RsSrcBlend,                                  // 18
    RsDestBlend,                                 // 19
    RsBlendOp,                                   // 20
    RsSrcBlendAlpha,                             // 21
    RsDestBlendAlpha,                            // 22
    RsBlendOpAlpha,                              // 23
    RsAlphaTestEnable,                           // 24
    RsAlphaRef,                                  // 25
    RsAlphaFunc,                                 // 26
    RsStencilEnable,                             // 27
    RsTwoSidedStencilMode,                       // 28
    RsDepthControlField<11, 0x800 | 0x20000>,    // 29 StencilFail
    RsDepthControlField<17, 0x800 | 0x20000>,    // 30 StencilZFail
    RsDepthControlField<14, 0x800>,              // 31 StencilPass
    RsDepthControlField<8, 0x800>,               // 32 StencilFunc
    RsStencilRef,                                // 33
    RsStencilMask,                               // 34
    RsStencilWriteMask,                          // 35
    RsDepthControlField<23, 0x800 | 0x20000>,    // 36 CCWStencilFail
    RsDepthControlField<29, 0x800 | 0x20000>,    // 37 CCWStencilZFail
    RsDepthControlField<26, 0x800>,              // 38 CCWStencilPass
    RsDepthControlField<20, 0x800>,              // 39 CCWStencilFunc
    RsCCWStencilRef,                             // 40
    RsCCWStencilMask,                            // 41
    RsCCWStencilWriteMask,                       // 42
    RsClipPlaneEnable,                           // 43
    RsPointSize,                                 // 44
    RsPointSizeMin,                              // 45
    RsPointSpriteEnable,                         // 46
    RsPointSizeMax,                              // 47
    RsMultiSampleAntiAlias,                      // 48
    RsMultiSampleMask,                           // 49
    RsScissorTestEnable,                         // 50
    RsSlopeScaleDepthBias,                       // 51
    RsDepthBias,                                 // 52
    RsColorWriteEnable<0>,                       // 53
    RsColorWriteEnable<1>,                       // 54
    RsColorWriteEnable<2>,                       // 55
    RsColorWriteEnable<3>,                       // 56
    RsTessellationMode,                          // 57
    RsMinTessellationLevel,                      // 58
    RsMaxTessellationLevel,                      // 59
    RsWrap<0>, RsWrap<1>, RsWrap<2>, RsWrap<3>, RsWrap<4>, RsWrap<5>, RsWrap<6>, RsWrap<7>,
    RsWrap<8>, RsWrap<9>, RsWrap<10>, RsWrap<11>, RsWrap<12>, RsWrap<13>, RsWrap<14>,
    RsWrap<15>,                                  // 60-75
    RsViewportEnable,                            // 76
    RsHighPrecisionBlendEnable<0>,               // 77
    RsHighPrecisionBlendEnable<1>,               // 78
    RsHighPrecisionBlendEnable<2>,               // 79
    RsHighPrecisionBlendEnable<3>,               // 80
    RsHalfPixelOffset,                           // 81
    RsPrimitiveResetEnable,                      // 82
    RsPrimitiveResetIndex,                       // 83
    RsAlphaToMaskEnable,                         // 84
    RsAlphaToMaskOffsets,                        // 85
    RsGuardBandX,                                // 86
    RsGuardBandY,                                // 87
    RsDiscardBandX,                              // 88
    RsDiscardBandY,                              // 89
    RsHiStencilEnable,                           // 90
    RsHiStencilWriteEnable,                      // 91
    RsHiStencilFunc,                             // 92
    RsHiStencilRef,                              // 93
    RsPresentInterval,                           // 94
    RsPresentImmediateThreshold,                 // 95
    RsHiZEnable,                                 // 96
    RsHiZWriteEnable,                            // 97
    RsLastPixel,                                 // 98
    RsLineWidth,                                 // 99
    RsBuffer2Frames,                             // 100
};

// ---------------------------------------------------------------------------
// Sampler states (off_82E50BD0 order)
// ---------------------------------------------------------------------------

// The texture's Z filter (fetch dword 4, bits 0-1) from the min/mag filters
// in dword 3, or from the separate Z filter state when that is enabled.
u32 ZFilterBits(u32 dword3, u8 z_state) {
  const u32 folded = (dword3 & 0x80080000u) | ((dword3 >> 1) & 0x7FF7FFFFu);
  const u32 separate_mask = (u32(z_state) >> 2) - 1;  // 0 when separate, ~0 when not
  return ((Extract(folded, 19, 12) & separate_mask) + (u32(z_state) & ~separate_mask)) & 3;
}

void SsAddress(Device d, u32 s, u32 v, u32 shift) {
  d.SetW(Fetch(s, 0), Insert(d.W(Fetch(s, 0)), v, shift, 3));
  d.Dirty(kPendingFetch, FetchBit(s));
}
void SsAddressU(Device d, u32 s, u32 v) {  // 0x8224B2C0
  SsAddress(d, s, v, 10);
}
void SsAddressV(Device d, u32 s, u32 v) {  // 0x821DB8C8
  SsAddress(d, s, v, 13);
}
void SsAddressW(Device d, u32 s, u32 v) {  // 0x82636C30
  SsAddress(d, s, v, 16);
}
void SsBorderColor(Device d, u32 s, u32 v) {  // 0x82636B90
  d.SetW(Fetch(s, 5), (d.W(Fetch(s, 5)) & ~3u) | (v ? 1u : 0u));
  d.Dirty(kPendingFetch, FetchBit(s));
}
// MagFilter (filter at dword 3 bits 19-20, aniso flag at dword 4 bit 10) and
// MinFilter (21-22, flag at 11); the aniso filter (dword 3 bits 25-27) is set
// while either is anisotropic.
// ssasr-nx (2026-11-28, the heavy scenes' host top 10, ssasr_renut_host50 N61): 98 % of the sampler state calls change
// nothing (the census), SsFilter 0.51 ms a frame of the game thread in the heavy windows. Its result is a function of
// v, mag, the fetch words 3 and 4, the anisotropy byte and the Z filter byte, and it is idempotent (applying the same v
// to its own output gives that output). So a call with the same v and mag as this sampler's last, finding the words
// it left and the same two bytes, would write nothing: only its dirty tag (as the original always sets it). Per touch
// slot (a device is drawn by one thread at a time), mag and min apart.
struct SsFilterMemo {
  u32 v = ~0u;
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
void SsMagFilter(Device d, u32 s, u32 v) {
  SsFilter(d, s, v, true);
}
void SsMinFilter(Device d, u32 s, u32 v) {
  SsFilter(d, s, v, false);
}
void SsMipFilter(Device d, u32 s, u32 v) {  // 0x8225D108
  d.SetW(Fetch(s, 3), Insert(d.W(Fetch(s, 3)), v, 23, 2));
  d.Dirty(kPendingFetch, FetchBit(s));
}
void SsMipMapLodBias(Device d, u32 s, u32 v) {  // 0x82636A58
  const u32 bias = u32(TruncateToI64(AsFloat(v) * 32.0f));
  d.SetW(Fetch(s, 4), Insert(d.W(Fetch(s, 4)), bias, 12, 10));
  d.Dirty(kPendingFetch, FetchBit(s));
}
// MaxMipLevel / MinMipLevel, limited to the bound texture's own mip range.
void SsMaxMipLevel(Device d, u32 s, u32 v) {  // 0x821FE6D8
  if (const u32 texture = d.W(off::Textures + s * 4)) {
    const auto *format = GuestPtr<const be_u32>(texture + 0x2C);
    u32 level = format ? Extract(*format, 2, 4) : 0;
    if (level <= v)
      level = v;
    d.SetW(Fetch(s, 4), Insert(d.W(Fetch(s, 4)), level, 2, 4));
    d.Dirty(kPendingFetch, FetchBit(s));
  }
  d.SetB(kMaxMipLevel + s, u8(v));
}
void SsMinMipLevel(Device d, u32 s, u32 v) {  // 0x82636B10
  if (const u32 texture = d.W(off::Textures + s * 4)) {
    const auto *format = GuestPtr<const be_u32>(texture + 0x2C);
    u32 level = format ? Extract(*format, 6, 4) : 0;
    if (level >= v)
      level = v;
    d.SetW(Fetch(s, 4), Insert(d.W(Fetch(s, 4)), level, 6, 4));
    d.Dirty(kPendingFetch, FetchBit(s));
  }
  d.SetB(kMinMipLevel + s, u8(v));
}
void SsMaxAnisotropy(Device d, u32 s, u32 v) {  // 0x82636938
  const u32 dword4 = d.W(Fetch(s, 4));
  if ((dword4 & 0x800) || (dword4 & 0x400)) {
    d.SetW(Fetch(s, 3), Insert(d.W(Fetch(s, 3)), kAnisoFilter[v % kAnisoFilter.size()], 25, 3));
    d.Dirty(kPendingFetch, FetchBit(s));
  }
  d.SetB(kMaxAnisotropy + s, u8(v));
}
// MagFilterZ / MinFilterZ / SeparateZFilterEnable: bits 0 / 1 / 2 of the
// sampler's Z filter state, then the fetch constant's Z filter.
void SsZFilterState(Device d, u32 s, u32 v, u32 bit) {  // 0x826367D8 / 0x826366F8 / 0x82636890
  const u8 z_state = u8((d.B(kZFilter + s) & ~(1u << bit)) | (v << bit));
  const u32 dword3 = d.W(Fetch(s, 3));
  d.SetW(Fetch(s, 4), (d.W(Fetch(s, 4)) & ~3u) | ZFilterBits(dword3, z_state));
  d.SetB(kZFilter + s, z_state);
  d.Dirty(kPendingFetch, FetchBit(s));
}
void SsMagFilterZ(Device d, u32 s, u32 v) {
  SsZFilterState(d, s, v, 0);
}
void SsMinFilterZ(Device d, u32 s, u32 v) {
  SsZFilterState(d, s, v, 1);
}
void SsSeparateZFilterEnable(Device d, u32 s, u32 v) {
  SsZFilterState(d, s, v, 2);
}
void SsTrilinearThreshold(Device d, u32 s, u32 v) {  // 0x82636C80
  d.SetW(Fetch(s, 5), Insert(d.W(Fetch(s, 5)), v, 3, 2));
  d.Dirty(kPendingFetch, FetchBit(s));
}
void SsAnisotropyBias(Device d, u32 s, u32 v) {  // 0x826369B0
  const u32 bias = u32(TruncateToI64(AsFloat(v) * -8.0f));
  d.SetW(Fetch(s, 5), Insert(d.W(Fetch(s, 5)), bias, 5, 4));
  d.Dirty(kPendingFetch, FetchBit(s));
}
void SsHGradientExpBias(Device d, u32 s, u32 v) {  // 0x82636CD8
  d.SetW(Fetch(s, 4), Insert(d.W(Fetch(s, 4)), v, 22, 5));
  d.Dirty(kPendingFetch, FetchBit(s));
}
void SsVGradientExpBias(Device d, u32 s, u32 v) {  // 0x82636D30
  d.SetW(Fetch(s, 4), Insert(d.W(Fetch(s, 4)), v, 27, 5));
  d.Dirty(kPendingFetch, FetchBit(s));
}
void SsWhiteBorderColorW(Device d, u32 s, u32 v) {  // 0x82636D88
  d.SetW(Fetch(s, 5), Insert(d.W(Fetch(s, 5)), v, 2, 1));
  d.Dirty(kPendingFetch, FetchBit(s));
}
void SsPointBorderEnable(Device d, u32 s, u32 v) {  // 0x82636DE0
  d.SetW(Fetch(s, 1), Insert(d.W(Fetch(s, 1)), v ? 0 : 1, 11, 1));
  d.Dirty(kPendingFetch, FetchBit(s));
}

using SamplerStateFn = void (*)(Device, u32, u32);
constexpr u32 kSamplerStates = 20;
constexpr SamplerStateFn kSamplerStateFns[kSamplerStates] = {
    SsAddressU,             // 0
    SsAddressV,             // 1
    SsAddressW,             // 2
    SsBorderColor,          // 3
    SsMagFilter,            // 4
    SsMinFilter,            // 5
    SsMipFilter,            // 6
    SsMipMapLodBias,        // 7
    SsMaxMipLevel,          // 8
    SsMaxAnisotropy,        // 9
    SsMagFilterZ,           // 10
    SsMinFilterZ,           // 11
    SsSeparateZFilterEnable,  // 12
    SsMinMipLevel,          // 13
    SsTrilinearThreshold,   // 14
    SsAnisotropyBias,       // 15
    SsHGradientExpBias,     // 16
    SsVGradientExpBias,     // 17
    SsWhiteBorderColorW,    // 18
    SsPointBorderEnable,    // 19
};

// N&B's state tables: {getter, setter, default} per state.
constexpr u32 kRenderStateTable = 0x82AD8E48;  // katamari-nx: 0x82D8A948->0x82AD8E48
constexpr u32 kSamplerStateTable = 0x82AD9308;  // katamari-nx: 0x82D8AE28->0x82AD9308
constexpr u32 kTextureSamplers = 26;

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
    kRenderStateFns[state](device, value);
}

void SetSamplerState(Device device, u32 sampler, u32 state, u32 value) {
  if (::renut::gpu::host_batch::CensusOn())  // blur-nx (2026-11-18, the census's #35)
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kSetterCalls);
  if (device && sampler < kTextureSamplers && state < kSamplerStates)
    kSamplerStateFns[state](device, sampler, value);
}

// ssasr-nx (2026-11-26, batch 4 #10, #11, #50; ssasr_renut_host50): a hooked setter's state as a template argument, so
// its function is the table's entry at compile time (a direct call, which the compiler may inline) instead of
// SetRenderState's census test and an indirect call through the table. The hooks (hooks/state.cpp) call these for
// the states they hook; the census (#50) times them.
template <u32 State>
[[gnu::hot]] void SetRenderStateFixed(Device device, u32 value) {
  static_assert(State < kRenderStates);
  if (::ssasr::host50::CensusOn()) [[unlikely]] {
    const uint64_t t0 = ::ssasr::host50::Ticks();
    if (device)
      kRenderStateFns[State](device, value);
    ::ssasr::host50::Add(::ssasr::host50::kStateCalls);
    ::ssasr::host50::Add(::ssasr::host50::kStateTicks, ::ssasr::host50::Ticks() - t0);
    return;
  }
  if (device)
    kRenderStateFns[State](device, value);
}
template <u32 State>
[[gnu::hot]] void SetSamplerStateFixed(Device device, u32 sampler, u32 value) {
  static_assert(State < kSamplerStates);
  if (::ssasr::host50::CensusOn()) [[unlikely]] {
    const uint64_t before = device ? g_touch[device.slot].chunks : 0;
    if (device)
      g_touch[device.slot].chunks = 0;
    const uint64_t t0 = ::ssasr::host50::Ticks();
    if (device && sampler < kTextureSamplers)
      kSamplerStateFns[State](device, sampler, value);
    ::ssasr::host50::Add(::ssasr::host50::kSamplerCalls);
    ::ssasr::host50::Add(::ssasr::host50::kSamplerTicks, ::ssasr::host50::Ticks() - t0);
    if (device) {
      if (!g_touch[device.slot].chunks)
        ::ssasr::host50::Add(::ssasr::host50::kSamplerSame);  // #10: it wrote no new value
      g_touch[device.slot].chunks |= before;
    }
    return;
  }
  if (device && sampler < kTextureSamplers)
    kSamplerStateFns[State](device, sampler, value);
}
template void SetRenderStateFixed<10>(Device, u32);
template void SetRenderStateFixed<11>(Device, u32);
template void SetRenderStateFixed<12>(Device, u32);
template void SetRenderStateFixed<13>(Device, u32);
template void SetRenderStateFixed<14>(Device, u32);
template void SetRenderStateFixed<15>(Device, u32);
template void SetRenderStateFixed<16>(Device, u32);
template void SetRenderStateFixed<17>(Device, u32);
template void SetRenderStateFixed<18>(Device, u32);
template void SetRenderStateFixed<19>(Device, u32);
template void SetRenderStateFixed<20>(Device, u32);
template void SetRenderStateFixed<21>(Device, u32);
template void SetRenderStateFixed<22>(Device, u32);
template void SetRenderStateFixed<23>(Device, u32);
template void SetRenderStateFixed<24>(Device, u32);
template void SetRenderStateFixed<25>(Device, u32);
template void SetRenderStateFixed<26>(Device, u32);
template void SetRenderStateFixed<27>(Device, u32);
template void SetRenderStateFixed<28>(Device, u32);
template void SetRenderStateFixed<29>(Device, u32);
template void SetRenderStateFixed<30>(Device, u32);
template void SetRenderStateFixed<31>(Device, u32);
template void SetRenderStateFixed<32>(Device, u32);
template void SetRenderStateFixed<33>(Device, u32);
template void SetRenderStateFixed<34>(Device, u32);
template void SetRenderStateFixed<35>(Device, u32);
template void SetRenderStateFixed<36>(Device, u32);
template void SetRenderStateFixed<37>(Device, u32);
template void SetRenderStateFixed<38>(Device, u32);
template void SetRenderStateFixed<39>(Device, u32);
template void SetRenderStateFixed<40>(Device, u32);
template void SetRenderStateFixed<41>(Device, u32);
template void SetRenderStateFixed<42>(Device, u32);
template void SetRenderStateFixed<43>(Device, u32);
template void SetRenderStateFixed<44>(Device, u32);
template void SetRenderStateFixed<45>(Device, u32);
template void SetRenderStateFixed<46>(Device, u32);
template void SetRenderStateFixed<47>(Device, u32);
template void SetRenderStateFixed<48>(Device, u32);
template void SetRenderStateFixed<49>(Device, u32);
template void SetRenderStateFixed<50>(Device, u32);
template void SetRenderStateFixed<51>(Device, u32);
template void SetRenderStateFixed<52>(Device, u32);
template void SetRenderStateFixed<53>(Device, u32);
template void SetRenderStateFixed<54>(Device, u32);
template void SetRenderStateFixed<55>(Device, u32);
template void SetRenderStateFixed<56>(Device, u32);
template void SetRenderStateFixed<57>(Device, u32);
template void SetRenderStateFixed<58>(Device, u32);
template void SetRenderStateFixed<59>(Device, u32);
template void SetRenderStateFixed<60>(Device, u32);
template void SetRenderStateFixed<61>(Device, u32);
template void SetRenderStateFixed<62>(Device, u32);
template void SetRenderStateFixed<63>(Device, u32);
template void SetRenderStateFixed<64>(Device, u32);
template void SetRenderStateFixed<65>(Device, u32);
template void SetRenderStateFixed<66>(Device, u32);
template void SetRenderStateFixed<67>(Device, u32);
template void SetRenderStateFixed<68>(Device, u32);
template void SetRenderStateFixed<69>(Device, u32);
template void SetRenderStateFixed<70>(Device, u32);
template void SetRenderStateFixed<71>(Device, u32);
template void SetRenderStateFixed<72>(Device, u32);
template void SetRenderStateFixed<73>(Device, u32);
template void SetRenderStateFixed<74>(Device, u32);
template void SetRenderStateFixed<75>(Device, u32);
template void SetRenderStateFixed<76>(Device, u32);
template void SetRenderStateFixed<77>(Device, u32);
template void SetRenderStateFixed<78>(Device, u32);
template void SetRenderStateFixed<79>(Device, u32);
template void SetRenderStateFixed<80>(Device, u32);
template void SetRenderStateFixed<81>(Device, u32);
template void SetRenderStateFixed<82>(Device, u32);
template void SetRenderStateFixed<83>(Device, u32);
template void SetRenderStateFixed<84>(Device, u32);
template void SetRenderStateFixed<85>(Device, u32);
template void SetRenderStateFixed<86>(Device, u32);
template void SetRenderStateFixed<87>(Device, u32);
template void SetRenderStateFixed<88>(Device, u32);
template void SetRenderStateFixed<89>(Device, u32);
template void SetRenderStateFixed<90>(Device, u32);
template void SetRenderStateFixed<91>(Device, u32);
template void SetRenderStateFixed<92>(Device, u32);
template void SetRenderStateFixed<93>(Device, u32);
template void SetRenderStateFixed<94>(Device, u32);
template void SetRenderStateFixed<95>(Device, u32);
template void SetRenderStateFixed<96>(Device, u32);
template void SetRenderStateFixed<97>(Device, u32);
template void SetRenderStateFixed<98>(Device, u32);
template void SetRenderStateFixed<99>(Device, u32);
template void SetRenderStateFixed<100>(Device, u32);
template void SetSamplerStateFixed<0>(Device, u32, u32);
template void SetSamplerStateFixed<1>(Device, u32, u32);
template void SetSamplerStateFixed<2>(Device, u32, u32);
template void SetSamplerStateFixed<3>(Device, u32, u32);
template void SetSamplerStateFixed<4>(Device, u32, u32);
template void SetSamplerStateFixed<5>(Device, u32, u32);
template void SetSamplerStateFixed<6>(Device, u32, u32);
template void SetSamplerStateFixed<7>(Device, u32, u32);
template void SetSamplerStateFixed<8>(Device, u32, u32);
template void SetSamplerStateFixed<9>(Device, u32, u32);
template void SetSamplerStateFixed<10>(Device, u32, u32);
template void SetSamplerStateFixed<11>(Device, u32, u32);
template void SetSamplerStateFixed<12>(Device, u32, u32);
template void SetSamplerStateFixed<13>(Device, u32, u32);
template void SetSamplerStateFixed<14>(Device, u32, u32);
template void SetSamplerStateFixed<15>(Device, u32, u32);
template void SetSamplerStateFixed<16>(Device, u32, u32);
template void SetSamplerStateFixed<17>(Device, u32, u32);
template void SetSamplerStateFixed<18>(Device, u32, u32);
template void SetSamplerStateFixed<19>(Device, u32, u32);

// The getters (0x82635478-0x82636E40), each a read of the state's storage.
// Entries 0-9 of the table share a getter returning 0.
u32 GetRenderState(Device d, u32 state) {
  if (!d)
    return 0;
  auto bits = [&d](u32 offset, u32 shift, u32 width) { return Extract(d.W(offset), shift, width); };
  // A [0, 1] float as a byte: fmadds by 255 and 0.5 (flt_821258F4, flt_82000C74), fctidz.
  auto byte = [](float v) { return u32(TruncateToI64(std::fma(v, 255.0f, 0.5f))); };
  switch (state) {
    case 10: return d.W(kZEnable);
    case 11: return bits(off::DepthControl, 4, 3);   // ZFunc
    case 12: return bits(off::DepthControl, 2, 1);   // ZWriteEnable
    case 13: return bits(off::ModeControl, 3, 8);    // FillMode
    case 14: return bits(off::ModeControl, 0, 3);    // CullMode
    case 15: return d.W(kBlendFlags) >> 31;          // AlphaBlendEnable
    case 16: return bits(kBlendFlags, 30, 1);        // SeparateAlphaBlendEnable
    case 17: {  // BlendFactor (sub_826355E8): ARGB from the RGBA floats
      const u32 r = byte(d.F(0x28E0)), g = byte(d.F(0x28E4)), b = byte(d.F(0x28E8));
      const u32 a = byte(d.F(0x28EC));
      return (a << 24) | ((r & 0xFF) << 16) | ((g & 0xFF) << 8) | (b & 0xFF);
    }
    case 18: return bits(kBlendState, 0, 5);         // SrcBlend
    case 19: return bits(kBlendState, 8, 5);         // DestBlend
    case 20: return bits(kBlendState, 5, 3);         // BlendOp
    case 21: return bits(kBlendState, 16, 5);        // SrcBlendAlpha
    case 22: return bits(kBlendState, 24, 5);        // DestBlendAlpha
    case 23: return bits(kBlendState, 21, 3);        // BlendOpAlpha
    case 24: return bits(off::ColorControl, 3, 1);   // AlphaTestEnable
    case 25: return byte(d.F(0x2904));               // AlphaRef (sub_82635588)
    case 26: return bits(off::ColorControl, 0, 3);   // AlphaFunc
    case 27: return d.W(kStencilEnable);
    case 28: return bits(off::DepthControl, 7, 1);   // TwoSidedStencilMode
    case 29: return bits(off::DepthControl, 11, 3);  // StencilFail
    case 30: return bits(off::DepthControl, 17, 3);  // StencilZFail
    case 31: return bits(off::DepthControl, 14, 3);  // StencilPass
    case 32: return bits(off::DepthControl, 8, 3);   // StencilFunc
    case 33: return d.B(0x2903);                     // StencilRef
    case 34: return d.B(0x2902);                     // StencilMask
    case 35: return d.B(0x2901);                     // StencilWriteMask
    case 36: return bits(off::DepthControl, 23, 3);  // CCWStencilFail
    case 37: return bits(off::DepthControl, 29, 3);  // CCWStencilZFail
    case 38: return bits(off::DepthControl, 26, 3);  // CCWStencilPass
    case 39: return bits(off::DepthControl, 20, 3);  // CCWStencilFunc
    case 40: return d.B(0x28FF);                     // CCWStencilRef
    case 41: return d.B(0x28FE);                     // CCWStencilMask
    case 42: return d.B(0x28FD);                     // CCWStencilWriteMask
    case 43: return bits(off::ClipControl, 0, 6);    // ClipPlaneEnable
    case 44: return d.W(kPointSize);
    case 45: return d.W(kPointSizeMin);
    case 46: return d.W(kPointSpriteEnable);
    case 47: return d.W(kPointSizeMax);
    case 48: return bits(off::ModeControl, 15, 1);   // MultiSampleAntiAlias
    case 49: return d.W(0x2A00);                     // MultiSampleMask
    case 50: return d.W(kScissorTestEnable);
    case 51: return std::bit_cast<u32>(d.F(0x2A50) * 0.0625f);  // SlopeScaleDepthBias (flt_82000B58)
    case 52: return d.W(0x2A54);                     // DepthBias
    case 53: case 54: case 55: case 56:              // ColorWriteEnable0-3
      return d.W(kColorWriteEnable + (state - 53) * 4);
    case 57: return bits(0x2978, 0, 2);              // TessellationMode
    case 58: return d.W(0x2980);                     // MinTessellationLevel
    case 59: return d.W(0x297C);                     // MaxTessellationLevel
    case 76: return bits(0x294C, 0, 1);              // ViewportEnable
    case 77: case 78: case 79: case 80:              // HighPrecisionBlendEnable0-3
      return d.W(kHighPrecisionBlend + (state - 77) * 4);
    case 81: return bits(0x29C0, 0, 1);              // HalfPixelOffset
    case 82: return bits(off::ModeControl, 21, 1);   // PrimitiveResetEnable
    case 83: return d.W(0x28D8);                     // PrimitiveResetIndex
    case 84: return bits(off::ColorControl, 4, 1);   // AlphaToMaskEnable
    case 85: return d.B(off::ColorControl);          // AlphaToMaskOffsets
    case 86: return d.W(0x29CC);                     // GuardBand_X
    case 87: return d.W(0x29C4);                     // GuardBand_Y
    case 88: return d.W(0x29D0);                     // DiscardBand_X
    case 89: return d.W(0x29C8);                     // DiscardBand_Y
    case 90: return bits(off::HiControl, 3, 1);      // HiStencilEnable
    case 91: return bits(off::HiControl, 2, 1);      // HiStencilWriteEnable
    case 92: return bits(off::HiControl, 5, 1);      // HiStencilFunc
    case 93: return d.B(off::HiControl + 2);         // HiStencilRef
    case 94: return d.W(kPresentInterval);
    case 95: return bits(kBlendFlags, 23, 7);        // PresentImmediateThreshold
    case 96: return bits(kBlendFlags, 20, 3);        // HiZEnable
    case 97: return bits(kBlendFlags, 17, 3);        // HiZWriteEnable
    case 98: return bits(0x29B8, 10, 1);             // LastPixel
    case 99: return std::bit_cast<u32>(float(d.H(0x296E)) * 0.125f);  // LineWidth (sub_826356D8)
    case 100: return bits(kBehaviorFlags2, 0, 1);    // Buffer2Frames
    default:
      if (state >= 60 && state <= 75) {  // Wrap0-15, a nibble each
        const u32 wrap = state - 60;
        return bits(0x292C + (wrap / 8) * 4, (wrap % 8) * 4, 4);
      }
      return 0;
  }
}

u32 GetSamplerState(Device d, u32 s, u32 state) {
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
    kRenderStateFns[i](device, TableWord(kRenderStateTable, i, 2));
  }
  for (u32 sampler = 0; sampler < kTextureSamplers; ++sampler) {
    for (u32 i = 0; i < kSamplerStates; ++i) {
      device.SetW(off::SetSamplerStateCall + i * 4, TableWord(kSamplerStateTable, i, 1));
      device.SetW(off::GetSamplerStateCall + i * 4, TableWord(kSamplerStateTable, i, 0));
      kSamplerStateFns[i](device, sampler, TableWord(kSamplerStateTable, i, 2));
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
namespace banjo::renut_gpu {
extern int g_ab_off_plain;
}  // namespace banjo::renut_gpu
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
// call, each from a line of its own).
struct alignas(64) HeaderSeq {
  static constexpr u32 kMax = 16384;  // a frame's noted calls (~11,000 on the line)
  u32 *cur = a, *prev = b;
  u32 n = 0, prev_n = 0, at = 0;
  int8_t prefetch = -1;       // renut_header_prefetch_ahead, less A/B 598's off half (-1: not set yet)
  int8_t stream_prev = -1;    // renut_stream_prev_prefetch, less A/B 595's (SetStreamSource)
  int8_t texture_batch = -1;  // renut_set_texture_batch, less A/B 607's (SetTexture)
  int8_t h72 = -1;            // ssasr_renut_host50 H72 (SetTexture)
  int8_t two = 0;             // renut-ultimate (2026-12-18): renut_header_prefetch_two, less A/B 719's off half
  alignas(64) u32 a[kMax] = {};
  u32 b[kMax] = {};
};
HeaderSeq g_header_seq;
// pgr4-nx (2026-12-11, A/B 610; see SetterHot in d3d_native.h): the setter line, once a frame (the copies are kept by
// SyncSetterHot at every write of their globals).
void RefreshSetterHot() {
  SetterHot &h = g_setter_hot;
  SyncSetterHot();
  h.fixed_states = ::ssasr::host50::On(11);
  h.fixed_samplers = ::ssasr::host50::On(10);
  h.on = REXCVAR_GET(renut_setter_hot_line) && banjo::renut_gpu::g_ab_off_plain != 610;
  h.dev_on = REXCVAR_GET(renut_setter_device_cached) && banjo::renut_gpu::g_ab_off_plain != 612;
}
[[gnu::cold, gnu::noinline]] void RefreshSetterLatches() {
  HeaderSeq &s = g_header_seq;
  const int ab = banjo::renut_gpu::g_ab_off_plain;
  s.prefetch = REXCVAR_GET(renut_header_prefetch_ahead) && ab != 598 ? 1 : 0;
  s.stream_prev = REXCVAR_GET(renut_stream_prev_prefetch) && ab != 595 ? 1 : 0;
  s.texture_batch = REXCVAR_GET(renut_set_texture_batch) && ab != 607 ? 1 : 0;
  s.h72 = ::ssasr::host50::On(::ssasr::host50::H(72)) ? 1 : 0;
  static const bool two_key = REXCVAR_GET(renut_header_prefetch_two);
  s.two = two_key && !::banjo::renut_gpu::H30AbOff(ab, 719) ? 1 : 0;  // renut-ultimate (2026-12-18, A/B 719)
  RefreshSetterHot();  // pgr4-nx (2026-12-11, A/B 610)
}
[[gnu::always_inline]] inline const HeaderSeq &SetterLatches() {
  if (g_header_seq.prefetch < 0) [[unlikely]]
    RefreshSetterLatches();
  return g_header_seq;
}
[[gnu::always_inline]] inline void HeaderSeqNote(const Device &d, u32 va) {
  if (d.slot < kTouchSlots)  // the drawing device only (a sink: no touch slot of its own)
    return;
  HeaderSeq &s = g_header_seq;
  if (s.n < HeaderSeq::kMax) {
    // pgr4-nx (2026-12-10): the two lists' lines 16 entries on asked for (the last frame's read in order, this one's
    // written in order: e152's SetTexture waited on those loads at a new line every 16 calls).
    // renut-ultimate (2026-12-18, A/B 758): at a new line of each list only (sixteen entries a line), not at every call.
    if (!(g_setter_hot.round4 & kRound4ListLines) || (s.n & 15u) == 0)
      __builtin_prefetch(s.cur + s.n + 16, 1);
    if (!(g_setter_hot.round4 & kRound4ListLines) || (s.at & 15u) == 0)
      __builtin_prefetch(s.prev + s.at + 16);
    s.cur[s.n++] = va;
  }
  if (s.prefetch <= 0) {  // (A/B 598's off half folded in: RefreshSetterLatches)
    if (s.prefetch == 0)
      return;
    RefreshSetterLatches();
    if (!s.prefetch)
      return;
  }
  u32 i = s.at;
  if (i >= s.prev_n || s.prev[i] != va) {  // not where the last call left off: look a little either way
    const u32 lo = i > 4 ? i - 4 : 0;
    const u32 hi = i + 12 < s.prev_n ? i + 12 : s.prev_n;
    u32 j = lo;
    while (j < hi && s.prev[j] != va)
      ++j;
    if (j >= hi) {
      s.at = i + 1;  // lost here: no guess this time
      return;
    }
    i = j;
  }
  s.at = i + 1;
  if (i + 1 < s.prev_n) {
    if (const auto *next = GuestPtr<const u8>(s.prev[i + 1])) {
      __builtin_prefetch(next);       // the fence words (+8) and a buffer's address words (+24)
      __builtin_prefetch(next + 48);  // a texture's fetch words end at +52 (a header may cross a line)
    }
  }
  // renut-ultimate (2026-12-18, Katamari's draw thread; renut_header_prefetch_two, A/B 719): the call after the next one's
  // header too (a draw's setters come close together: one ahead can land late). A hint.
  if (s.two > 0 && i + 2 < s.prev_n) {
    if (const auto *next2 = GuestPtr<const u8>(s.prev[i + 2])) {
      __builtin_prefetch(next2);
      __builtin_prefetch(next2 + 48);
    }
  }
}
void HeaderSeqFrame() {
  HeaderSeq &s = g_header_seq;
  u32 *const t = s.prev;
  s.prev = s.cur;
  s.cur = t;
  s.prev_n = s.n;
  s.n = 0;
  s.at = 0;
  RefreshSetterLatches();  // pgr4-nx (2026-12-11): the setters' switches, once a frame
}

// void D3DDevice_SetTexture(D3DDevice*, DWORD Sampler, D3DBaseTexture*,
//     UINT64 PendingMask3) [0x821FE558]. The fetch constant takes the texture's
// header, keeping the sampler state bits; its mip range is narrowed by the
// sampler's MaxMipLevel / MinMipLevel.
[[gnu::hot]] void SetTexture(Device device, u32 sampler, u32 texture) {
  if (!device || sampler >= kTextureSamplers)
    return;
  HeaderSeqNote(device, texture);  // pgr4-nx (2026-12-10, A/B 598)
  const HeaderSeq &latch = SetterLatches();  // pgr4-nx (2026-12-11): H72's item and 607's switch, set once a frame
  const u32 previous = device.W(off::Textures + sampler * 4);
  // ssasr-nx (2026-11-27, batch 5 H72): the previous texture's header line asked for now (TagResourceFence reads and
  // may write its fence words at the end: a miss on a random header line, behind this one's own work).
  if (previous && previous != texture && latch.h72 > 0)
    __builtin_prefetch(GuestPtr<const u8>(previous) + 8);
  if (const auto *header = GuestPtr<const be_u32>(texture)) {
    const u32 t0 = header[7];   // +0x1C, the header's fetch constant
    const u32 t1 = header[8];
    const u32 t2 = header[9];
    const u32 t3 = header[10];
    const u32 t4 = header[11];
    const u32 t5 = header[12];
    const u32 f0 = device.W(Fetch(sampler, 0));
    const u32 f1 = device.W(Fetch(sampler, 1));
    const u32 f3 = device.W(Fetch(sampler, 3));
    const u32 f4 = device.W(Fetch(sampler, 4));
    const u32 f5 = device.W(Fetch(sampler, 5));
    const u32 mip_base = (t5 & 0x1FFFFE00u) + (((t5 >> 20) + 0x200u) & 0x1000u);
    if (latch.texture_batch > 0 && SetterField(g_setter_hot.touch_compare, g_touch_compare) &&
        device.slot != SetterField(g_setter_hot.log_slot, g_log_slot)) {
      // pgr4-nx (2026-12-11, A/B 607; see renut_set_texture_batch): the six final words, then one grouped write.
      u32 dword4 = (t4 & 0x3FC) | (f4 & 0xFFFFFC03u);
      u32 max_level = device.B(kMaxMipLevel + sampler);
      if (Extract(t4, 2, 4) > max_level)
        max_level = Extract(t4, 2, 4);
      dword4 = Insert(dword4, max_level, 2, 4);
      u32 min_level = device.B(kMinMipLevel + sampler);
      const u32 texture_min = Extract(t4, 6, 4);  // (header[11], read above)
      if (texture_min < min_level)
        min_level = texture_min;
      dword4 = Insert(dword4, min_level, 6, 4);
      const u32 words[6] = {(t0 & ~0x3FFC00u) | (f0 & 0x3FFC00u), (GpuAddress(t1) & ~0x800u) | (f1 & 0x800u), t2,
                            (t3 & ~0x7FF80000u) | (f3 & 0x7FF80000u), dword4, (mip_base & ~0x1FFu) | (f5 & 0x1FFu)};
      device.SetWordsCompared(Fetch(sampler, 0), words);
      device.Dirty(kPendingFetch, FetchBit(sampler));
      device.SetW(off::Textures + sampler * 4, texture);
      if (previous)
        TagResourceFence(device, previous, false);
      return;
    }
    device.SetW(Fetch(sampler, 2), t2);
    u32 dword4 = (t4 & 0x3FC) | (f4 & 0xFFFFFC03u);
    device.SetW(Fetch(sampler, 4), dword4);
    device.SetW(Fetch(sampler, 0), (t0 & ~0x3FFC00u) | (f0 & 0x3FFC00u));
    device.SetW(Fetch(sampler, 1), (GpuAddress(t1) & ~0x800u) | (f1 & 0x800u));
    device.SetW(Fetch(sampler, 3), (t3 & ~0x7FF80000u) | (f3 & 0x7FF80000u));
    device.SetW(Fetch(sampler, 5), (mip_base & ~0x1FFu) | (f5 & 0x1FFu));
    u32 max_level = device.B(kMaxMipLevel + sampler);
    if (Extract(t4, 2, 4) > max_level)
      max_level = Extract(t4, 2, 4);
    dword4 = Insert(dword4, max_level, 2, 4);
    u32 min_level = device.B(kMinMipLevel + sampler);
    const u32 texture_min = Extract(header[11], 6, 4);
    if (texture_min < min_level)
      min_level = texture_min;
    dword4 = Insert(dword4, min_level, 6, 4);
    device.SetW(Fetch(sampler, 4), dword4);
    device.Dirty(kPendingFetch, FetchBit(sampler));
  } else {
    // asura-nx (asura_renut_set_texture_null_clears_fetch): SetTexture(NULL) clears the fetch constant's type
    // (invalid), so the slot reads as unbound.
    static std::atomic<int8_t> clears_fetch_latch{0};  // port 459: latched without a guard
    const bool clears_fetch = ::rex::LatchedFlag(clears_fetch_latch, [&] { return bool(REXCVAR_QUERY(bool, asura_renut_set_texture_null_clears_fetch)); });
    if (clears_fetch) [[unlikely]] {
      device.SetW(Fetch(sampler, 0), device.W(Fetch(sampler, 0)) & ~3u);
      device.Dirty(kPendingFetch, FetchBit(sampler));
    }
  }
  device.SetW(off::Textures + sampler * 4, texture);
  if (previous)
    TagResourceFence(device, previous, false);
}

}  // namespace renut::gpu::native
namespace banjo::renut_gpu {
extern int g_ab_off_plain;
}  // namespace banjo::renut_gpu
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
[[gnu::hot]] void SetStreamSource(Device device, u32 stream, u32 vertex_buffer, u32 offset, u32 stride) {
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
    if (GroupedWritesOk(device, kRound3StreamWords)) {  // renut-ultimate (2026-12-18, A/B 744): one grouped compare
      const u32 words[2] = {GpuAddress(u32(buffer[6]) + offset), u32(buffer[7]) - offset};
      device.SetWordsCompared(fetch, words);
    } else {
      device.SetW(fetch, GpuAddress(u32(buffer[6]) + offset));
      device.SetW(fetch + 4, u32(buffer[7]) - offset);
    }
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
[[gnu::hot]] void SetIndices(Device device, u32 index_buffer) {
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

bool TilingBoundSurfaces(Device device) {
  const u8 flags = device.B(off::Flags);
  if (flags & 0x10)
    return true;
  if (!(flags & 0x20))
    return false;
  for (u32 i = 0; i < 5; ++i) {
    const u32 bound = device.W(off::RenderTargets + i * 4);  // 4 targets, then depth
    if (bound && bound != device.W(off::TilingSurfaces + i * 4))
      return false;
  }
  return true;
}

void UpdateTilePredicated(Device device) {
  const u8 flags = device.B(off::Flags);
  const bool predicated = !device.W(off::PredicationSet) && !(flags & 0x08) && !(flags & 0x04) &&
                          !device.B(0x2F93) && TilingBoundSurfaces(device);  // katamari-nx: 0x2FA3->0x2F93
  device.SetB(off::Flags, u8((flags & 0xFE) | (predicated ? 1 : 0)));
}

// void D3DDevice_SetScissorRect(D3DDevice*, const RECT*) [0x821F2368]: the
// window scissor is the rect (while ScissorTestEnable) within the viewport.
void SetScissorRect(Device device, i32 left, i32 top, i32 right, i32 bottom) {
  if (!device)
    return;
  i32 x1 = TruncateToI32(device.F(kViewport));
  i32 y1 = TruncateToI32(device.F(kViewport + 4));
  const i32 width = TruncateToI32(device.F(kViewport + 8));
  const i32 height = TruncateToI32(device.F(kViewport + 12));
  const bool grouped = GroupedWritesOk(device, kRound3Scissor);  // renut-ultimate (2026-12-18, A/B 741): 4 + 2 words
  if (grouped) {
    const u32 rect[4] = {u32(left), u32(top), u32(right), u32(bottom)};
    device.SetWordsCompared(off::ScissorRect, rect);
  } else {
    device.SetW(off::ScissorRect, u32(left));
    device.SetW(off::ScissorRect + 4, u32(top));
    device.SetW(off::ScissorRect + 8, u32(right));
    device.SetW(off::ScissorRect + 12, u32(bottom));
  }
  i32 x2 = width + x1;
  i32 y2 = height + y1;
  if (device.W(kScissorTestEnable)) {
    if (x1 <= left)
      x1 = left;
    if (y1 <= top)
      y1 = top;
    if (x2 >= right)
      x2 = right;
    if (y2 >= bottom)
      y2 = bottom;
  }
  u32 tl = device.W(off::WindowScissorTL);
  u32 br = device.W(off::WindowScissorBR);
  tl = Insert(tl, u32(y1), 16, 15);
  br = Insert(br, u32(y2), 16, 15);
  tl = Insert(tl, u32(x1), 0, 15);
  br = Insert(br, u32(x2), 0, 15);
  if (grouped) {
    const u32 window[2] = {tl, br};
    device.SetWordsCompared(off::WindowScissorTL, window);  // TL, BR (contiguous)
  } else {
    device.SetW(off::WindowScissorTL, tl);
    device.SetW(off::WindowScissorBR, br);
  }
  // SetSurfaceClip (0x821F2460) then writes the clip into the ring only.
}

// D3D::SetViewport(D3DDevice*, float X, Y, Width, Height, MinZ, MaxZ)
// [0x821F2110]: clamped to the bound surface (or the tiling extent), with
// the PA_CL_VPORT values; nothing without a target or depth surface.
void SetViewport(Device device, float x, float y, float width, float height, float min_z,
                 float max_z) {
  if (::renut::gpu::host_batch::CensusOn())  // blur-nx (2026-11-18, the census's #35)
    ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kSetterCalls);
  if (!device)
    return;
  const u32 target = device.W(off::RenderTargets);
  const u32 surface = target ? target : device.W(off::DepthStencil);
  if (!surface)
    return;
  i32 surface_width, surface_height;
  if (TilingBoundSurfaces(device)) {
    surface_width = i32(device.W(off::TilingExtent));
    surface_height = i32(device.W(off::TilingExtent + 4));
  } else {
    const auto *size = GuestPtr<const be_u32>(surface + 0x24);
    const u32 s = size ? u32(*size) : 0;
    surface_width = i32((s >> 18) + 1);
    surface_height = i32(Extract(s, 3, 15) + 1);
  }
  const i32 ix = TruncateToI32(x);
  const i32 iy = TruncateToI32(y);
  i32 right = surface_width;
  if (TruncateToI32(width) + ix < right)
    right = TruncateToI32(width) + ix;
  i32 bottom = TruncateToI32(height) + iy;
  if (bottom >= surface_height)
    bottom = surface_height;
  i32 clamped_width = right - ix;
  i32 clamped_height = bottom - iy;
  if (clamped_width < 0 || clamped_height < 0) {
    clamped_width = 0;
    clamped_height = 0;
  }
  const float fw = float(clamped_width);
  const float fh = float(clamped_height);
  // renut-ultimate (2026-12-18, A/B 740): the seven viewport words and the six scale / offset words (each contiguous, one
  // line each) as two grouped compares: the same words, in the same place in the order (before / after the scissor),
  // the same lines marked.
  const bool grouped = GroupedWritesOk(device, kRound3Viewport);
  if (grouped) {
    const u32 words[7] = {std::bit_cast<u32>(x),     std::bit_cast<u32>(y),     std::bit_cast<u32>(fw), std::bit_cast<u32>(fh),
                          std::bit_cast<u32>(min_z), std::bit_cast<u32>(max_z), 0u};
    device.SetWordsCompared(kViewport, words);
  } else {
    device.SetF(kViewport, x);
    device.SetF(kViewport + 4, y);
    device.SetF(kViewport + 16, min_z);
    device.SetF(kViewport + 20, max_z);
    device.SetF(kViewport + 12, fh);
    device.SetW(kViewport + 24, 0);
    device.SetF(kViewport + 8, fw);
  }
  SetScissorRect(device, i32(device.W(off::ScissorRect)), i32(device.W(off::ScissorRect + 4)),
                 i32(device.W(off::ScissorRect + 8)), i32(device.W(off::ScissorRect + 12)));
  const float half_width = fw * 0.5f;
  const float half_height = fh * 0.5f;
  if (grouped) {
    const u32 words[6] = {std::bit_cast<u32>(half_width),  std::bit_cast<u32>(half_width + x),
                          std::bit_cast<u32>(-half_height), std::bit_cast<u32>(half_height + y),
                          std::bit_cast<u32>(max_z - min_z), std::bit_cast<u32>(min_z)};
    device.SetWordsCompared(kVportXScale, words);  // XScale, XOffset, YScale, YOffset, ZScale (+0x10), ZOffset
  } else {
    device.SetF(kVportZScale, max_z - min_z);
    device.SetF(kVportZScale + 4, min_z);
    device.SetF(kVportXScale, half_width);
    device.SetF(kVportXScale + 4, half_width + x);
    device.SetF(kVportXScale + 8, -half_height);
    device.SetF(kVportXScale + 12, half_height + y);
  }
  device.Dirty(kPendingStates, 0x07E00000);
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
  const auto *s = GuestPtr<const be_u32>(surface);
  if (!device || !s)
    return;
  const u32 info = s[6];
  const u32 msaa = Extract(info, 16, 2);
  device.SetW(0x29BC, msaa == 0 ? 0u : msaa == 1 ? 0x8001u : 0xC003u);
  device.SetW(off::SurfaceInfo, info);
  device.Dirty(kPendingStates, Bit(57));
  device.Dirty(kPendingMisc, Bit(36));
  if (GroupedWritesOk(device, kRound3SurfaceInfo)) {  // renut-ultimate (2026-12-18, A/B 742): one grouped compare
    const u32 rect[4] = {0u, 0u, 0xFFFFu, 0xFFFFu};
    device.SetWordsCompared(off::ScissorRect, rect);
  } else {
    device.SetW(off::ScissorRect, 0);
    device.SetW(off::ScissorRect + 4, 0);
    device.SetW(off::ScissorRect + 8, 0xFFFF);
    device.SetW(off::ScissorRect + 12, 0xFFFF);
  }
  SetViewport(device, 0.0f, 0.0f, 65535.0f, 65535.0f, 0.0f, 1.0f);  // unk_820018DC
}

// void D3DDevice_SetRenderTarget(D3DDevice*, DWORD Index, D3DSurface*) [0x82248BD0]
void SetRenderTarget(Device device, u32 index, u32 surface) {
  if (!device || index >= 4)
    return;
  device.SetW(off::RenderTargets + index * 4, surface);
  if (const auto *s = GuestPtr<const be_u32>(surface)) {
    const u32 slot = index ? index + 1 : 0;
    device.SetW(off::Color0Info + slot * 4, s[7]);
    device.Dirty(kPendingStates, Bit(56 - slot));
    ApplyHighPrecisionBlend(device, slot, device.W(kHighPrecisionBlend + index * 4));
  }
  u32 enable = device.W(kColorWriteEnable + index * 4);
  if (index == 0) {
    u8 flags3 = device.B(off::Flags3) & 0xF7;
    device.SetB(off::Flags3, flags3);
    if (const auto *s = GuestPtr<const be_u32>(surface)) {
      const u32 format = (u32(s[7]) >> 16) & 0xF;
      if (format == 5 || format == 7 || format == 15) {
        device.SetB(off::Flags3, flags3 | 8);
        device.Dirty(kPendingStates, 0x100000);
      }
      SetSurfaceInfo(device, surface);
    } else if (const u32 depth = device.W(off::DepthStencil)) {
      SetSurfaceInfo(device, depth);
    }
    UpdateTilePredicated(device);
  }
  if (!device.W(off::RenderTargets + index * 4))
    enable = 0;
  device.SetW(off::ColorMask, Insert(device.W(off::ColorMask), enable, index * 4, 4));
  device.Dirty(kPendingStates, Bit(37));
}

// void D3DDevice_SetDepthStencilSurface(D3DDevice*, D3DSurface*) [0x82248FB0]
void SetDepthStencilSurface(Device device, u32 surface) {
  if (!device)
    return;
  device.SetW(off::DepthStencil, surface);
  if (const auto *s = GuestPtr<const be_u32>(surface)) {
    if (!device.W(off::RenderTargets))
      SetSurfaceInfo(device, surface);
    device.SetW(off::DepthInfo, s[7]);
    const u32 hi_control = s[8];
    device.SetW(off::HiControl, hi_control);
    device.SetB(off::Flags2, u8(Insert(device.B(off::Flags2), hi_control, 5, 1)));
    if ((device.B(off::Flags3) & 0x20) && TilingBoundSurfaces(device))
      device.SetW(off::SurfaceInfo, Insert(device.W(off::SurfaceInfo), device.W(0x336C), 18, 14));  // katamari-nx: 0x337C->0x336C
    device.Dirty(kPendingStates, Bit(55) | 0x100 | 0x20000);
  } else {
    device.SetW(off::HiControl, device.W(off::HiControl) & ~0xFu);
    device.SetB(off::Flags2, device.B(off::Flags2) & 0xDF);
    device.Dirty(kPendingStates, 0x100);
  }
  UpdateTilePredicated(device);
  const bool depth = device.W(off::DepthStencil) != 0;
  const u32 z_enable = depth ? device.W(kZEnable) : 0;
  device.SetW(off::DepthControl, Insert(device.W(off::DepthControl), z_enable, 1, 1));
  device.Dirty(kPendingStates, 0x800 | 0x20000);
  const u32 stencil_enable = depth ? device.W(kStencilEnable) : 0;
  device.SetW(off::DepthControl, (device.W(off::DepthControl) & ~1u) | (stencil_enable & 1));
  device.Dirty(kPendingStates, 0x800 | 0x20000);
}

// void D3DDevice_SetPredication(D3DDevice*, DWORD PredicationMask) [0x821F9A48]
void SetPredication(Device device, u32 mask) {
  if (!device)
    return;
  // renut-ultimate (2026-12-18, A/B 743): Predication, RunPredicationState, PredicationSet (contiguous) and
  // TilePredication, RunPredication (contiguous) as two grouped compares. UpdateTilePredicated reads PredicationSet (set
  // before it, as before) and none of the others; the flags byte as before.
  if (GroupedWritesOk(device, kRound3Predication)) {
    const u32 first[3] = {mask ? mask : ~0u, 0u, mask ? 1u : 0u};
    device.SetWordsCompared(off::Predication, first);
    if (!mask)
      UpdateTilePredicated(device);
    else
      device.SetB(off::Flags, device.B(off::Flags) & 0xFE);
    const u32 second[2] = {mask, 0u};
    device.SetWordsCompared(off::TilePredication, second);
    return;
  }
  if (!mask) {
    device.SetW(off::PredicationSet, 0);
    UpdateTilePredicated(device);
    device.SetW(off::Predication, ~0u);
  } else {
    device.SetW(off::Predication, mask);
    device.SetB(off::Flags, device.B(off::Flags) & 0xFE);
    device.SetW(off::PredicationSet, 1);
  }
  device.SetW(off::RunPredicationState, 0);
  device.SetW(off::TilePredication, mask);
  device.SetW(off::RunPredication, 0);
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
  if (const u64 states = d.Pending(kPendingStates))
    d.SetPending(kPendingStates, states & ~(u64(0x1FFFF) | (u64(0x1FFFFFFFFF) << 21)));
  d.SetPending(kPendingFetch, d.Pending(kPendingFetch) & ~(u64(0x1FFFFF) << 34));
  d.SetPending(kPendingMisc, d.Pending(kPendingMisc) & ~u64(0x3FFFFFFFFF));
}

// What both leave dirty for the draws after them: they load their own
// shaders and state.
void DirtyAfterClear(Device d) {
  d.Dirty(kPendingStates, Bit(41) | Bit(40) | Bit(39));
  d.Dirty(kPendingFetch, Bit(35));
  d.Dirty(kPendingStates, 0x80 | 0x40 | 0x20);
  d.Dirty(kPendingMisc, 0x80000);
  d.Dirty(kPendingStates, Bit(44));
}

// D3D::ClearRects (0x821D3D20): the dirty bits of one rect clear.
void DirtyClearRects(Device d) {
  d.Dirty(kPendingFetch, 0x80000000u);
  d.Dirty(kPendingStates, Bit(57) | Bit(56));
  d.Dirty(kPendingMisc, Bit(36));
  d.Dirty(kPendingStates, 0x800 | 8);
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

}  // namespace

void Clear(Device device, u32 flags, const Rect *rect) {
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
  // SetSurfaceClip writes the window scissor into the ring.
  device.SetB(off::Flags1, device.B(off::Flags1) | 4);
  device.Dirty(kPendingStates, 0x20000);
}

// The copy's register images (RB_COPY_*, the destination's address, pitch and
// format, and the packed clear color) are only read by the GPU's copy; their
// dirty bits are kept.
void Resolve(Device device, u32 flags, u32 dest_texture, float clear_z, u32 clear_stencil,
             u32 parameters) {
  if (!device)
    return;
  auto *texture = dest_texture ? GuestPtr<be_u32>(dest_texture) : nullptr;
  if (texture && Extract(texture[0x30 / 4], 9, 2) == 2)  // a volume: RB_COPY_DEST's slice
    device.Dirty(kPendingMisc, 4);
  device.Dirty(kPendingMisc, 0x3C00);
  if (flags & 0x200)
    SetDepthClear(device, parameters, clear_z, clear_stencil);
  if (flags & 0x100)
    device.Dirty(kPendingMisc, 0xC0);  // SetColorClear (0x8225EB58)
  FlushStatePackets(device);
  device.SetB(off::Flags2, device.B(off::Flags2) & 0xF7);
  if (flags & 0x200) {
    device.SetB(off::Flags1, device.B(off::Flags1) | 4);
    device.Dirty(kPendingStates, 0x20000);
  }
  device.SetB(off::Flags3, device.B(off::Flags3) & 0xFE);
  DirtyAfterClear(device);
  // The source color target's info, for a destination with field 2-3 of
  // dword 7 at 3 and a target in EDRAM format 1 (8_8_8_8_GAMMA).
  const u32 source = flags & 7;
  if (texture && Extract(texture[0x1C / 4], 2, 2) == 3 && source != 4) {
    const u32 slot = source ? source + 1 : 0;
    if ((device.W(off::Color0Info + slot * 4) & 0xF0000) == 0x10000)
      device.Dirty(kPendingStates, Bit(56 - slot));
  }
  const u32 fence = device.W(off::FenceTag);
  if (texture)
    texture[2] = fence;  // Fence
  device.Dirty(kPendingStates, 0x80000 | 8);
  device.Dirty(kPendingFetch, 0x80000000u);
  device.Dirty(kPendingStates, 0x18000 | 0x800 | 0x100);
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
  if (g_setter_hot.dev_va == va)  // pgr4-nx (A/B 612): a device made at the drawing device's address: its slot anew
    g_setter_hot.dev_va = 0;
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

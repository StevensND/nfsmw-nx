/**
 * @file    gpu/d3d/d3d.h
 * @brief   The guest's D3D (XDK of 2005) as Need for Speed: Most Wanted uses it.
 *
 * It takes the place of Renut's d3d.h (Banjo, XDK of 2008). Renut's names are kept where the meaning is the same, so
 * that the rest of the engine reads alike. Offsets taken from NFSMW's recompiled PowerPC.
 * All of them with a static_assert.
 *
 *
 * Differences that matter when Renut's code is ported:
 *  - The resource header has 12 bytes and the reference count goes in the low byte of Common.
 *  - The surface carries a whole fetch constant; its size is in word 2 of that fetch.
 *  - The ring is at +0/+4/+8 and the dirty masks at +0x10..+0x30 (in Banjo, the other way round).
 *  - The shadows of the register groups are 0x440 higher (0x2000 at +0x2CC0).
 *  - The tiling predicate is 0 for "no predicate" (Banjo: ~0).
 *  - A single device, without recording devices or command buffers.
 */
#pragma once

#include <atomic>
// nfsmw-nx (2026-12-09): NFSMW's device for the base's renderer,
// which gpu/d3d/d3d.h includes with NFSMW_MOTOR_BASE. Added for the base's renderer: m_ClipPlanes
// in Device, kDeviceAllocSize, kDeviceOffsetAaMask, and kDeviceOffsetVertexShader as the snapshot's slot (the live word
// is kDeviceOffsetVertexShaderLive: backend/queued.cpp carries it in DrawCapture::vertex_shader).

#include <cstddef>
#include <cstring>

#include <rex/types.h>

namespace renut::gpu::d3d {

// ---------------------------------------------------------------------------
// Resources
// ---------------------------------------------------------------------------

// Internal type: Common bits 16-18 (D3DResource_GetType 825954C0 turns them into D3D9's numbering).
enum class ResourceType : u32 {
  VertexBuffer = 1,
  IndexBuffer = 2,
  Texture = 3,  // 2D, cube, volume and "array": told apart by the fetch's dimension (dword[5] bits 9-10)
  Surface = 4,
};
constexpr u32 kCommonTypeShift = 16;
constexpr u32 kCommonTypeMask = 0x7;
constexpr u32 kCommonRefCountMask = 0xFF;            // the reference count goes here
constexpr u32 kCommonBindStep = 0x80000;             // bits 19-23: bindings to the device
constexpr u32 kCommonSurfaceOfTexture = 0x02000000;  // surface that is a level of a texture (parent at +44)
constexpr u32 kCommonHigh = 0x80000000u;             // IB: 32-bit indices; surface: the D3D's EDRAM

inline ResourceType CommonType(u32 common) {
  return static_cast<ResourceType>((common >> kCommonTypeShift) & kCommonTypeMask);
}

struct Resource {
  be_u32 Common;     // +0x00
  be_u32 Fence;      // +0x04
  be_u32 BaseFlush;  // +0x08  0xFFFF0000 when created
};
static_assert(sizeof(Resource) == 12);

struct TextureFetchConstant {
  be_u32 dword[6];
};
static_assert(sizeof(TextureFetchConstant) == 24);

// The texture keeps the CPU addresses of the base (dword[1]) and the mips (dword[5]); SetTexture (8258A648) turns them
// into GPU ones when it copies the fetch to the device.
constexpr u32 CpuToGpuAddress(u32 cpu_address) {
  return (cpu_address & 0x1FFFFFFFu) + (((cpu_address >> 20) + 0x200u) & 0x1000u);
}

struct VertexFetchConstant {
  be_u32 dword[2];
};
static_assert(sizeof(VertexFetchConstant) == 8);

// D3DBaseTexture / Texture / CubeTexture / VolumeTexture: 40 bytes (CreateTexture 8258A0A0).
struct BaseTexture {
  Resource resource;            // +0x00
  be_u32 MipFlush;              // +0x0C  0xFFFF0000
  TextureFetchConstant Format;  // +0x10
};
static_assert(sizeof(BaseTexture) == 40);
static_assert(offsetof(BaseTexture, Format) == 0x10);

// D3DBaseTexture_GetLevelCount (82589A88): mip_max_level + 1.
inline u32 TextureLevelCount(const TextureFetchConstant& f) {
  return ((u32(f.dword[4]) >> 6) & 0xF) + 1;
}
// The fetch's dimension (dword[5] bits 9-10): 0 1D, 1 2D, 2 3D, 3 cube.
inline u32 FetchDimension(const TextureFetchConstant& f) {
  return (u32(f.dword[5]) >> 9) & 3;
}

// The surface's EDRAM registers (CreateSurface 8258A1C0).
struct SurfaceRegisters {
  be_u32 SurfaceInfo;  // +0x30 RB_SURFACE_INFO: pitch 0-13, msaa 16-17, hiz_pitch 18-31
  be_u32 ColorInfo;    // +0x34 RB_COLOR_INFO (base 0-11, format 16-19, exp_bias 20-25) or RB_DEPTH_INFO
  be_u32 HiControl;    // +0x38 RB_HIZCONTROL
};
static_assert(sizeof(SurfaceRegisters) == 12);

// D3DSurface: 64 bytes. It carries a whole texture fetch; the size is in Format.dword[2].
struct Surface {
  Resource resource;            // +0x00
  be_u32 Unused0C;              // +0x0C
  TextureFetchConstant Format;  // +0x10
  be_u32 EdramSize;             // +0x28  bytes (5120 a tile)
  be_u32 Parent;                // +0x2C  parent texture if Common & kCommonSurfaceOfTexture
  SurfaceRegisters desc;        // +0x30
  be_u32 Unused3C;              // +0x3C
};
static_assert(sizeof(Surface) == 64);
static_assert(offsetof(Surface, Format) == 0x10);
static_assert(offsetof(Surface, EdramSize) == 0x28);
static_assert(offsetof(Surface, Parent) == 0x2C);
static_assert(offsetof(Surface, desc) == 0x30);

// The view of a surface in the form of Renut's SurfaceDesc (in Banjo, the block that follows the header), in host
// values: the engine (render/surfaces.cpp, graphics_options.cpp) reads it field by field.
//  - Size: word 2 of the surface's fetch (SurfaceWidth/SurfaceHeight below).
//  - Format: word 1 of that fetch; its bits 0-5 are the GPU's texture format, the only thing the engine looks at in a
//    D3DFORMAT (IsDepthFormat, "format_word & 0x3F"). NFSMW does not keep the D3DFORMAT in the surface.
struct SurfaceDesc {
  u32 SurfaceInfo;
  u32 ColorInfo;
  u32 HiControl;
  u32 Size;
  u32 Format;
  u32 EdramSize;
};
inline SurfaceDesc SurfaceDescOf(const Surface &s) {
  return SurfaceDesc{u32(s.desc.SurfaceInfo), u32(s.desc.ColorInfo), u32(s.desc.HiControl),
                     u32(s.Format.dword[2]),  u32(s.Format.dword[1]), u32(s.EdramSize)};
}
// The base's renderer reads a surface through this (gpu/d3d/d3d.h has the same, from Katamari's header).
inline SurfaceDesc SurfaceDescOf(const u8 *surface) {
  return SurfaceDescOf(*reinterpret_cast<const Surface *>(surface));
}

// Size of a surface (or 2D texture) from word 2 of its fetch (ClearF 8259A548). In Renut, SurfaceWidth and
// SurfaceHeight read Banjo's Size word: here they receive Format.dword[2].
inline u32 SurfaceWidth(u32 fetch_dword2) {
  return (fetch_dword2 & 0x1FFF) + 1;
}
inline u32 SurfaceHeight(u32 fetch_dword2) {
  return ((fetch_dword2 >> 13) & 0x1FFF) + 1;
}
inline u32 SurfaceMultiSample(u32 surface_info) {
  return (surface_info >> 16) & 3;
}
inline u32 SurfaceEdramBase(u32 color_info) {
  return color_info & 0xFFF;
}

// D3DVertexBuffer: 20 bytes (CreateVertexBuffer 82595570).
struct VertexBuffer {
  Resource resource;           // +0x00
  VertexFetchConstant Format;  // +0x0C  dword[0] = CPU address | 3; dword[1] = bytes | endian 2
};
static_assert(sizeof(VertexBuffer) == 20);
static_assert(offsetof(VertexBuffer, Format) == 0x0C);

// D3DIndexBuffer: 20 bytes (CreateIndexBuffer 825956D0).
struct IndexBuffer {
  Resource resource;  // +0x00  Common & kCommonHigh = 32-bit indices
  be_u32 Address;     // +0x0C  CPU address
  be_u32 Size;        // +0x10  bytes
};
static_assert(sizeof(IndexBuffer) == 20);
static_assert(offsetof(IndexBuffer, Address) == 0x0C);

constexpr u32 kIndexBufferCommon32Bit = kCommonHigh;
// The endian is not in the object: the draw uses 8in16 (1) or 8in32 (2) by the width (82593C50).
inline u32 IndexBufferEndian(u32 common) {
  return (common & kCommonHigh) ? 2u : 1u;
}

// D3DVertexShader / D3DPixelShader / D3DVertexDeclaration: only the common header.
struct Shader {
  Resource resource;
};
static_assert(sizeof(Shader) == 12);

// The microcode container CreateVertexShader (8259C038) and CreatePixelShader (8259BC90) receive. In 2005
// (0x102A0E0x) virtualSize and physicalSize are where they are in 2008: the shader cache's key is the XXH3 of those
// virtualSize + physicalSize bytes, as the game passes them (thirdparty/reblue-XenosRecomp, NFSMW_RECOMP).
struct ShaderContainer2005 {
  be_u32 flags;  // 0x102A0E00 | (1 for a vertex one)
  be_u32 virtualSize;
  be_u32 physicalSize;
  be_u32 definitionTableOffset;
  be_u32 constantTableOffset;
  be_u32 shaderOffset;
};
static_assert(sizeof(ShaderContainer2005) == 24);
// The engine (shader_library.cpp: HashShaderContainer) only reads virtualSize and physicalSize, in the same place.
using ShaderContainer = ShaderContainer2005;
constexpr u32 kShaderContainerFlags2005 = 0x102A0E00u;  // flags & 0xFFFFFF00 (Banjo: 0x102A1100)

// Depth D3DFORMAT: bits 0-5 = 22 (D24S8, 0x2D200196, the one the game uses) or 23 (D24FS8).
constexpr u32 kFormatD24S8 = 0x2D200196u;
inline bool IsDepthFormat(u32 d3d_format) {
  const u32 f = d3d_format & 0x3F;
  return f == 22 || f == 23;
}

// ---------------------------------------------------------------------------
// Device (20,608 bytes; CreateDevice 825A1658 keeps it in the global 0x82A2CF60)
// ---------------------------------------------------------------------------

constexpr u32 kDeviceGlobal = 0x82A2CF60;
constexpr u32 kTextureFetchSlots = 26;
constexpr u32 kVertexFetchConstants = 18;
constexpr u32 kFirstVertexFetchIndex = 78;  // Xenos index of VertexFetch[0], as in Banjo
constexpr u32 kRenderStates = 97;
constexpr u32 kSamplerStates = 20;

// _D3DConstants: the same register image as in 2008.
struct Constants {
  TextureFetchConstant TextureFetch[kTextureFetchSlots];  // +0x000
  VertexFetchConstant VertexFetch[kVertexFetchConstants];  // +0x270
  be_f32 VertexShaderF[256][4];                           // +0x300
  be_f32 PixelShaderF[256][4];                            // +0x1300
  be_u32 VertexShaderB[4];                                // +0x2300
  be_u32 PixelShaderB[4];                                 // +0x2310
  be_u32 VertexShaderI[16];                               // +0x2320
  be_u32 PixelShaderI[16];                                // +0x2360
};
static_assert(sizeof(Constants) == 9120);
static_assert(offsetof(Constants, VertexShaderF) == 0x300);
static_assert(offsetof(Constants, VertexShaderB) == 0x2300);

// The register packets: the same form as in 2008 (Banjo has them at +0x2880..; here 0x440 higher).
struct DestinationPacket {  // registers 0x2000..0x200F
  be_u32 SurfaceInfo;       // +0x00
  be_u32 Color0Info;        // +0x04
  be_u32 DepthInfo;         // +0x08
  be_u32 Color1Info;        // +0x0C
  be_u32 Color2Info;        // +0x10
  be_u32 Color3Info;        // +0x14
  be_u32 CoherDestBase[8];  // +0x18
  be_u32 ScreenScissorTL;   // +0x38
  be_u32 ScreenScissorBR;   // +0x3C
};
static_assert(sizeof(DestinationPacket) == 64);

struct WindowPacket {  // 0x2080..0x2082
  be_u32 WindowOffset;
  be_u32 WindowScissorTL;
  be_u32 WindowScissorBR;
};
static_assert(sizeof(WindowPacket) == 12);

struct ValuesPacket {           // 0x2100..0x2114
  be_u32 MaxVtxIndx;            // +0x00
  be_u32 MinVtxIndx;            // +0x04
  be_u32 IndxOffset;            // +0x08
  be_u32 MultiPrimIbResetIndx;  // +0x0C
  be_u32 ColorMask;             // +0x10
  be_f32 BlendRed;              // +0x14
  be_f32 BlendGreen;            // +0x18
  be_f32 BlendBlue;             // +0x1C
  be_f32 BlendAlpha;            // +0x20
  be_u32 Unused[3];             // +0x24
  be_u32 StencilRefMaskBF;      // +0x30
  be_u32 StencilRefMask;        // +0x34
  be_f32 AlphaRef;              // +0x38
  be_f32 VportXScale;           // +0x3C
  be_f32 VportXOffset;          // +0x40
  be_f32 VportYScale;           // +0x44
  be_f32 VportYOffset;          // +0x48
  be_f32 VportZScale;           // +0x4C
  be_f32 VportZOffset;          // +0x50
};
static_assert(sizeof(ValuesPacket) == 84);

struct ProgramPacket {  // 0x2180..0x2184
  be_u32 ProgramControl;
  be_u32 ContextMisc;
  be_u32 InterpolatorControl;
  be_u32 Wrapping0;
  be_u32 Wrapping1;
};
static_assert(sizeof(ProgramPacket) == 20);

struct ControlPacket {      // 0x2200..0x220B
  be_u32 DepthControl;      // +0x00
  be_u32 BlendControl0;     // +0x04
  be_u32 ColorControl;      // +0x08
  be_u32 HiControl;         // +0x0C
  be_u32 ClipControl;       // +0x10
  be_u32 ModeControl;       // +0x14
  be_u32 VteControl;        // +0x18
  be_u32 Unused;            // +0x1C
  be_u32 EdramModeControl;  // +0x20
  be_u32 BlendControl1;     // +0x24
  be_u32 BlendControl2;     // +0x28
  be_u32 BlendControl3;     // +0x2C
};
static_assert(sizeof(ControlPacket) == 48);

struct Device {
  be_u32 m_pRing;                              // +0x0000  last word written
  be_u32 m_pRingReserveEnd;                    // +0x0004  end of the reserved room
  be_u32 m_pRingSoftLimit;                     // +0x0008  the segment's soft limit (KickOff 82597268)
  be_u32 m_ReferenceCount;                     // +0x000C
  be_u64 m_Pending[5];                         // +0x0010  dirty masks (see kPending*)
  u8 pad_0038[0x60 - 0x38];                    // +0x0038
  be_u32 m_SetRenderStateCall[kRenderStates];  // +0x0060
  be_u32 m_SetSamplerStateCall[kSamplerStates];  // +0x01E4
  be_u32 m_GetRenderStateCall[kRenderStates];  // +0x0234
  be_u32 m_GetSamplerStateCall[kSamplerStates];  // +0x03B8
  u8 pad_0408[0x480 - 0x408];                  // +0x0408
  Constants m_Constants;                       // +0x0480
  u8 pad_2820[0x2CC0 - 0x2820];                // +0x2820  not fully mapped (fences at +10384..+10400, the blocks' byte at +10432)
  DestinationPacket m_DestinationPacket;       // +0x2CC0 (11456)
  WindowPacket m_WindowPacket;                 // +0x2D00 (11520)
  ValuesPacket m_ValuesPacket;                 // +0x2D0C (11532)
  ProgramPacket m_ProgramPacket;               // +0x2D60 (11616)
  ControlPacket m_ControlPacket;               // +0x2D74 (11636)
  u8 m_TessellatorPacket[84];                  // +0x2DA4 (11684)  0x2280..
  u8 m_MiscPacket[152];                        // +0x2DF8 (11768)  0x2300..
  u8 m_PointPacket[32];                        // +0x2E90 (11920)  0x2380..
  u8 private_2EB0[12848 - 0x2EB0];             // +0x2EB0
  be_f32 m_ClipPlanes[6][4];                   // +0x3230 (12848)  SetClipPlane (in Banjo, +0x2820, the public part)
  u8 private_[0x5080 - 12944];                 // +0x3290 (12944)
};
static_assert(sizeof(Device) == 0x5080);
static_assert(offsetof(Device, m_Pending) == 0x10);
static_assert(offsetof(Device, m_SetRenderStateCall) == 96);
static_assert(offsetof(Device, m_SetSamplerStateCall) == 484);
static_assert(offsetof(Device, m_GetRenderStateCall) == 564);
static_assert(offsetof(Device, m_GetSamplerStateCall) == 952);
static_assert(offsetof(Device, m_Constants) == 0x480);
static_assert(offsetof(Device, m_DestinationPacket) == 11456);
static_assert(offsetof(Device, m_WindowPacket) == 11520);
static_assert(offsetof(Device, m_ValuesPacket) == 11532);
static_assert(offsetof(Device, m_ProgramPacket) == 11616);
static_assert(offsetof(Device, m_ControlPacket) == 11636);
static_assert(offsetof(Device, m_TessellatorPacket) == 11684);
static_assert(offsetof(Device, m_MiscPacket) == 11768);
static_assert(offsetof(Device, m_PointPacket) == 11920);
static_assert(offsetof(Device, m_ClipPlanes) == 12848);
constexpr u32 kDeviceAllocSize = 0x5080;  // CreateDevice 825A1658

// Dirty masks (m_Pending, 64 bits big-endian; FlushState 825A40C0 flushes and clears them):
//  [0] +0x10 VS constants (1 bit = 4 vectors)    [1] +0x18 PS constants
//  [2] +0x20 fetch (high 32 bits), booleans (bit 31), group 0x2000 (bits 29-14)
//  [3] +0x28 groups 0x2100 (63-43), 0x2180 (42-38), 0x2200 (37-26), 0x2280 (25-5); bit 61 = VGT_INDX_OFFSET
//  [4] +0x30 groups 0x2300 (63-26), 0x2380 (25-18), planes 0x2388 (17-12), streams 0x400, shader load 0x1E0
constexpr u64 kPendingStreams = 0x400;
constexpr u64 kPendingShaderLoad = 0x1E0;

// Private fields and bound objects (guest addresses).
constexpr u32 kDeviceOffsetFenceCompletion = 10384;  // -> the word of the last completed fence
constexpr u32 kDeviceOffsetFenceGpuAddress = 10388;  // the fence's GPU address (MEM_WRITE)
constexpr u32 kDeviceOffsetFenceTag = 10396;         // current fence (the next to be closed)
constexpr u32 kDeviceOffsetOwnerThread = 10376;
constexpr u32 kDeviceOffsetBlocks = 10432;           // 0x28C0: 0x01/0x20 ZPass, 0x02 ZPass pending, 0x04
                                                     // extensions, 0x08 825AB9A0's block, 0x10 tiling
constexpr u32 kDeviceOffsetVertexDeclaration = 11408;
constexpr u32 kDeviceOffsetBlendApi = 11448;          // API blend state (SrcBlend... by bits)
constexpr u32 kDeviceOffsetVisibilityTable = 12234;  // visibility word by query
constexpr u32 kDeviceOffsetVisibilityQuery = 12299;  // active query (byte; 0 = none)
constexpr u32 kDeviceOffsetIndexBuffer = 12532;
constexpr u32 kDeviceOffsetRenderTargets = 12536;     // [4]
constexpr u32 kDeviceOffsetDepthStencil = 12552;
constexpr u32 kDeviceOffsetStreamSources = 12556;     // [16] {offset, VB}
// The VB of stream n (SetStreamSource 8258D968 keeps {offset, VB} of 8 bytes; Banjo, only the VB).
constexpr u32 StreamSourceBufferOffset(u32 stream) {
  return kDeviceOffsetStreamSources + stream * 8 + 4;
}
constexpr u32 kDeviceOffsetStreamStrides = 12688;     // u8[16], stride / 4
constexpr u32 kDeviceOffsetTextures = 12704;          // [26]
constexpr u32 kDeviceOffsetViewport = 12808;          // 6 words (D3DVIEWPORT9): X, Y, width, height integers; MinZ, MaxZ
// PA_SU_VTX_CNTL (register 0x2302, the third of packet 0x2300): bit 0 pix_center (D3DRS_HALFPIXELOFFSET). In Banjo it
// is at dev+0x29C0 (its packets go 0x440 lower); the engine read it there.
constexpr u32 kDeviceOffsetVtxCntl = 0x2DF8 + 2 * 4;  // m_MiscPacket + 8 = 0x2E00
constexpr u32 kDeviceOffsetScissorRect = 12832;
constexpr u32 kDeviceOffsetClipPlanes = 12848;        // [6][4] floats
constexpr u32 kDeviceOffsetPixelShader = 12944;
// The live VS, 7.5 KB past the snapshot.
constexpr u32 kDeviceOffsetVertexShaderLive = 20456;
// Its copy, after the PS, where the engine expects it (Banjo and Katamari have it there). The game does not use that word
// (looked up in the recompiled code: no D3D function reads or writes +12948); MirrorVertexShader sets it at the start of each
// draw, and the engine reads only this one.
constexpr u32 kDeviceOffsetVertexShader = kDeviceOffsetPixelShader + 4;
// Tiling predicate of the draws that follow: 0 = no predicate (Banjo: ~0). Bits 2i and 2i+1 = tile i.
constexpr u32 kDeviceOffsetPredication = 12960;
constexpr u32 kDeviceOffsetTilingSurfaces = 12972;    // targets and depth when the tiling begins
constexpr u32 kDeviceOffsetTileCount = 12992;
constexpr u32 kDeviceOffsetTileRects = 12996;         // [n] {x1, y1, x2, y2}
constexpr u32 kDeviceOffsetRecordingBlock = 13520;    // block being recorded (do not kick)
constexpr u32 kDeviceOffsetVerticesRingEnd = 13636;   // the write EndVertices restores
constexpr u32 kDeviceOffsetPresentInterval = 13772;
constexpr u32 kDeviceOffsetFrontBuffer = 13976;
constexpr u32 kDeviceOffsetSwapFence = 14024;         // the current Swap's fence (14028 the previous one)
constexpr u32 kDeviceOffsetGammaRamp = 14060;         // 1.536 bytes
constexpr u32 kDeviceOffsetVblankCount = 15600;
// The engine asks for them for its own vblank interrupt (guest/vblank.cpp), which only starts in a port that hooks
// SetVerticalBlankCallback: NFSMW does not, its D3D keeps the count itself.
constexpr u32 kDeviceOffsetVBlankCallback = kDeviceOffsetVblankCount - 4, kDeviceOffsetVBlankCount = kDeviceOffsetVblankCount;
constexpr u32 kDeviceOffsetCommandBuffer = 0;         // 0: this XDK records no command buffers (RecordsNow, queued.cpp)
constexpr u32 kDeviceOffsetSwapCount = 20476;         // +1 a Swap (825A5588)

// Inside m_TessellatorPacket (registers 0x2280..): PA_SU_POINT_SIZE (+0), PA_SU_POINT_MINMAX (+4) and VGT_HOS_CNTL and
// its levels (+0x14..+0x1C), in the same order as in Banjo. NFSMW does not tessellate, but the engine reads them.
constexpr u32 kDeviceOffsetTessellationControl = 11684 + 0x14;
constexpr u32 kDeviceOffsetMaxTessellationLevel = 11684 + 0x18;
constexpr u32 kDeviceOffsetMinTessellationLevel = 11684 + 0x1C;

// The snapshot of the device each draw takes (backend/queued.cpp): the first kDeviceSnapshotSize bytes, up to and with the
// predicate (12960).
constexpr u32 kDeviceSnapshotSize = 12968;  // 0x32A8
// PA_SC_AA_MASK (register 0x2312): m_MiscPacket + 0x48. In Banjo/Katamari, dev+0x2A00.
constexpr u32 kDeviceOffsetAaMask = 0x2DF8 + 0x48;
static_assert(kDeviceOffsetPixelShader + 4 <= kDeviceSnapshotSize);
static_assert(kDeviceOffsetPredication + 4 <= kDeviceSnapshotSize);
static_assert(kDeviceOffsetTextures + 26 * 4 <= kDeviceSnapshotSize);
static_assert(kDeviceOffsetVertexShader + 4 <= kDeviceSnapshotSize);
inline void MirrorVertexShader(u8 *device) {
  std::memcpy(device + kDeviceOffsetVertexShader, device + kDeviceOffsetVertexShaderLive, 4);
}

// The private words between the integer constants and the packets (0x2820-0x2CC0): the fences and the block byte are in
// 0x2880's chunk, which is read; from 0x2900 to the chunk before the declaration's (+11408), nothing the engine reads.
constexpr u32 kDeviceUnreadBegin = 10496, kDeviceUnreadEnd = 11392;
// The states' private copies, with the declaration among them (d3d_native.h, kStateTagChunks; NFSMW's TagChunks is apart).
constexpr u32 kDeviceOffsetPrivateStates = kDeviceUnreadEnd, kDeviceOffsetPrivateStatesEnd = 0x2CC0;
// The masks of the constants put inline are the usual ones, 0 and 1 (early_xdk_rule.h).
inline constexpr bool kInlineConstantTags = false;
static_assert(kDeviceUnreadBegin % 64 == 0 && kDeviceUnreadEnd == (kDeviceOffsetVertexDeclaration & ~63u));

// The dirty masks our FlushState (nfsmw_motor/dibujos.cpp) has already cleaned in the device, as the original does, before the
// engine captures the draw. The engine reads them added to the device's (PendingMask) and spends them with
// native::ClearDeviceMasks, which does not touch the device's: they belong to the game's D3D. One device and its thread; if
// another thread crossed a FlushState (while loading), what is lost lasts one frame at most (the chain starts each one with
// the whole device).
struct alignas(64) FlushedMasks {
  std::atomic<u64> word[5]{};
};
inline constinit FlushedMasks g_flushed_masks{};
[[gnu::always_inline]] inline void NoteFlushedMask(u32 i, u64 bits) {
  if (bits)
    g_flushed_masks.word[i].store(g_flushed_masks.word[i].load(std::memory_order_relaxed) | bits, std::memory_order_relaxed);
}
[[gnu::always_inline]] inline u64 PendingMask(const Device *device, u32 i) {
  return u64(device->m_Pending[i]) | g_flushed_masks.word[i].load(std::memory_order_relaxed);
}
// The groups of constants marked (bit 63 - group).
[[gnu::always_inline]] inline u64 PendingVertexGroups(const Device *device) { return PendingMask(device, 0); }
[[gnu::always_inline]] inline u64 PendingPixelGroups(const Device *device) { return PendingMask(device, 1); }

constexpr u32 kMaxStreams = 16;
constexpr u32 kMaxRenderTargets = 4;

// Stream n → VertexFetch[17 - n] (Xenos 95 - n) (825A2D80).
constexpr u32 StreamFetchIndex(u32 stream) {
  return kVertexFetchConstants - 1 - stream;
}

}  // namespace renut::gpu::d3d

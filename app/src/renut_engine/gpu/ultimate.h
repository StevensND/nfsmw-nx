#pragma once
// renut-ultimate: the switches of the fixes ported into this base from the other ports (CATALOGUE.md, MERGES.md). Each fix
// keeps its own switch, on by default, and says where it came from and how it was proven.
#include <cstdint>

#include "renut_engine/gpu/banjo_renut_tuning.h"  // latched_key.h too; pgr4-nx (A/B 548): the switch table

namespace banjo::renut_gpu {
// pgr4-nx (2026-12-05, the user's 24 h render-thread task): the switches the draw path reads at every draw, latched once
// (LatchUltimateSwitches, on the first read) and read inline: each was a call into this file and its static's guard (0.1-0.3 %
// of the render thread each in the console profile). The values are the configuration's; the functions that read
// them are ultimate.cpp's *Read.
[[gnu::cold, gnu::noinline]] void LatchUltimateSwitches();
struct UltLatched {  // port 1441: a byte a switch that says itself whether it was latched (latched_key.h)
  ::renut::gpu::LatchedKey<&LatchUltimateSwitches> const_nan_flush;
  ::renut::gpu::LatchedKey<&LatchUltimateSwitches> texture_scale_size_check;
  ::renut::gpu::LatchedKey<&LatchUltimateSwitches> fetch3d_on_2d;
  ::renut::gpu::LatchedKey<&LatchUltimateSwitches> target_gamma_bias;
  ::renut::gpu::LatchedKey<&LatchUltimateSwitches, false> dmc_wide_alpha;
};
extern UltLatched g_ult;
[[gnu::always_inline]] inline const UltLatched &Ult() { return g_ult; }

// Port 1441 (host code round, 2026-12-27): the switches below that running code asks (each draw, texture, clear, resolve or
// stream) answer in line from one line of bytes: 0 not asked yet, 1 off, 2 on. Each was a call into ultimate.cpp, there an
// acquire of its static's guard and the static: 13 instructions and three lines of its own. A switch's key is still read at
// the switch's own first ask (NAME_late_, once; of two threads that ask first at once, the first to write decides, as with
// the static's guard). RENUT_ULT_SWITCH_OFF: the key is false by default, so "off" is tested first.
enum UltSwitch : uint8_t {
  kUlt_TextureMemoFetchOnlyOn,
  kUlt_TargetBiasRgbOn,
  kUlt_ExportOnlyDrawsOn,
  kUlt_MissingInputW1On,
  kUlt_Fixed16ClampOn,
  kUlt_Fixed16FloatOn,
  kUlt_TextureFetchOnlyOn,
  kUlt_EdramClearOverlapOn,
  kUlt_Deko3DSunkClearsOn,
  kUlt_ResolveClearsBothOn,
  kUlt_ResolveReadbackOn,
  kUlt_RecordsLockFreeOn,
  kUlt_TextureKeepOnSignsOn,
  kUlt_TextureSignsOn,
  kUlt_DepthBiasOn,
  kUlt_StripMarkersOn,
  kUlt_VertexHalvesOnePassKeyOn,
  kUlt_ExportsHeldOn,
  kUlt_DiagFormatsOn,
  kUlt_DepthCoversColourOn,
  kUlt_Float32PointFilterOn,
  kUlt_DepthRestoreOn,
  kUlt_Fixed16SnormOn,
  kUlt_IlomiloRectDepthClampOn,
  kUlt_Deko3DCopyWaitOn,
  kUltSwitchCount
};
extern uint8_t g_ult_switches[kUltSwitchCount];
#define RENUT_ULT_SWITCH(NAME)                         \
  [[gnu::cold, gnu::noinline]] bool NAME##_late_();    \
  [[gnu::always_inline]] inline bool NAME() {          \
    const uint8_t now = g_ult_switches[kUlt_##NAME];   \
    if (now & 2)                                       \
      return true;                                     \
    if (now & 1) [[likely]]                            \
      return false;                                    \
    return NAME##_late_();                             \
  }
#define RENUT_ULT_SWITCH_OFF(NAME)                     \
  [[gnu::cold, gnu::noinline]] bool NAME##_late_();    \
  [[gnu::always_inline]] inline bool NAME() {          \
    const uint8_t now = g_ult_switches[kUlt_##NAME];   \
    if (now & 1)                                       \
      return false;                                    \
    if (now & 2) [[likely]]                            \
      return true;                                     \
    return NAME##_late_();                             \
  }
int Deko3DUserClipEnable();  // banjo_deko3d_user_clip_enable (rr6-nx)
[[gnu::always_inline]] inline bool ConstNanFlushOn() {  // pgr4-nx (A/B 548): through the switch table
  return DrawSwitchValue(kDsConstNanFlush, [] { return Ult().const_nan_flush; });
}  // banjo_renut_const_nan_flush (kameo-nx)
RENUT_ULT_SWITCH(StripMarkersOn)  // rr6_strip_markers (rr6-nx)
bool FetchOverPointerOn();  // rr6_fetch_over_pointer (rr6-nx)
bool FetchOwnerSameDataOn();  // renut_fetch_owner_same_data (port 63, Viva Pinata's finding)
[[gnu::always_inline]] inline bool TextureScaleSizeCheckOn() { return Ult().texture_scale_size_check; }  // sasrt_texture_scale_size_check (port 64, sasrt-nx's GPU hang)
RENUT_ULT_SWITCH(ResolveClearsBothOn)  // banjo_renut_resolve_clears_both (kameo-nx)
[[gnu::always_inline]] inline bool Fetch3DOn2DOn() { return Ult().fetch3d_on_2d; }  // banjo_renut_fetch3d_on_2d (kameo-nx)
bool CullBothOn();  // banjo_renut_cull_both (kameo-nx)
RENUT_ULT_SWITCH(DepthBiasOn)  // rr6_depth_bias (rr6-nx; kameo-nx's banjo_renut_poly_offset is the same registers)
bool Deko3DDepthResolveOn();  // sasrt_deko3d_depth_resolve (sasrt-nx)
bool Deko3DDepthResolveLazyOn();  // ultimate_deko3d_depth_resolve_lazy (renut-ultimate, 2026-11-08)
RENUT_ULT_SWITCH(Deko3DSunkClearsOn)  // renut_deko3d_sunk_clears (port 1289)
bool Deko3DCoveredClearsOn();  // renut_covered_clears (port 1545; asked once)
bool DrawIntoSwapImageOn();  // renut_draw_into_swap_image (port 1546; asked once)
bool Deko3DSunkStencilOn();  // renut_deko3d_sunk_stencil (port 1530; asked once)
RENUT_ULT_SWITCH(Deko3DCopyWaitOn)  // sasrt_deko3d_copy_wait (sasrt-nx)
bool Deko3DClearNewOn();  // sasrt_renut_deko3d_clear_new (sasrt-nx)
bool Deko3DVolumeAsArrayOn();  // sasrt_renut_deko3d_volume_as_array (sasrt-nx; pacman-nx's banjo_renut_volume_stacked)
bool VsKillAndOn();  // banjo_deko3d_vs_kill_and (vivapinata-nx): constant 914 of the deko3d shaders
RENUT_ULT_SWITCH(ExportOnlyDrawsOn)  // banjo_renut_export_only_draws (vivapinata-nx)
bool VertexFiniteOn();  // banjo_renut_vertex_finite (vivapinata-nx)
RENUT_ULT_SWITCH(VertexHalvesOnePassKeyOn)
[[gnu::always_inline]] inline bool VertexHalvesOnePassOn() {  // renut_vertex_halves_one_pass (pgr4-nx, A/B 487)
  return VertexHalvesOnePassKeyOn() && g_ab_off_plain != 487;
}
RENUT_ULT_SWITCH(EdramClearOverlapOn)  // vivapinata_edram_clear_overlap (vivapinata-nx)
RENUT_ULT_SWITCH(DepthCoversColourOn)  // rr6_depth_covers_colour (rr6-nx)
RENUT_ULT_SWITCH(MissingInputW1On)  // keflings_renut_missing_input_w1 (keflings-nx)
bool Deko3DZeroStreamSlotOn();  // ncaa14_deko3d_zero_stream_slot (port 899; ncaa14-nx, 2026-12-09)
RENUT_SWITCH_HOT(LoopConstantsOn, ::banjo::renut_gpu::kDsLoopConstantsOn)  // pgr4-nx (2026-12-09, the inlining pass)
//  // halo3_renut_loop_constants (halo3-nx)
RENUT_SWITCH_HOT(UserClipPlaneOn, ::banjo::renut_gpu::kDsUserClipPlane)  // pgr4-nx (2026-12-09)
//  // rr6_user_clip_plane (rr6-nx, vivapinata-nx)
bool XmaCacheGovernorOn();  // blur_xma_cache_governor (blur-nx): the XMA frame cache under the memory governor
RENUT_SWITCH_HOT(IlomiloClipDisableOn, ::banjo::renut_gpu::kDsIlomiloClipDisable)  // pgr4-nx (2026-12-09)
//  // ilomilo_renut_clip_disable (ilomilo-nx): PA_CL_CLIP_CNTL clip_disable -> depth clamp
RENUT_ULT_SWITCH_OFF(IlomiloRectDepthClampOn)  // ilomilo_renut_rect_depth_clamp (ilomilo-nx): rectangle lists clamp depth
bool IlomiloGsNoClipOn();  // ilomilo_renut_gs_no_clip (ilomilo-nx): the geometry shaders without the clip distance
bool PointLeanGsOn();  // renut_point_lean_gs (port 1148, gracemeria-nx): point sprites with the fog and the point coordinate alone
RENUT_ULT_SWITCH(TextureSignsOn)     // sasrt_renut_texture_signs (sasrt-nx)
bool TextureExpAdjustOn(); // sasrt_renut_texture_exp_adjust (sasrt-nx)
bool TextureIntFormatOn(); // sasrt_renut_texture_int_format (sasrt-nx)
bool TextureIntExactOn(); // renut_texture_int_exact (port 569)
[[gnu::always_inline]] inline bool TargetGammaBiasOn() { return Ult().target_gamma_bias; }  // halo3_renut_target_gamma_bias (halo3-nx)
RENUT_ULT_SWITCH(TargetBiasRgbOn)  // blur_renut_target_bias_rgb (blur-nx, 2026-11-17): the bias on the colour too
RENUT_ULT_SWITCH(Fixed16FloatOn)  // sasrt_renut_fixed16_float (sasrt-nx)
RENUT_ULT_SWITCH(Fixed16ClampOn)  // sasrt_renut_fixed16_clamp (sasrt-nx)
bool Fixed16Fp32On();   // mua2_fixed16_fp32 (mua2-nx, port 938): those targets as FP32
RENUT_ULT_SWITCH_OFF(Fixed16SnormOn)  // mua2_fixed16_snorm (mua2-nx, port 939): two-channel ones as SNORM16 holding the value / 32
RENUT_ULT_SWITCH_OFF(DepthRestoreOn)  // sasrt_renut_depth_restore (sasrt-nx)
bool ReverseDepthRemapOn();  // sasrt_renut_reverse_depth_remap (sasrt-nx)
int SplitFrameMb();  // banjo_renut_split_frame_mb (kameo-nx)
RENUT_ULT_SWITCH(TextureKeepOnSignsOn)  // sasrt_renut_texture_keep_on_signs (sasrt-nx)
bool ConstantF4PendingOn();  // sasrt_renut_constant_f4_pending (sasrt-nx)
RENUT_ULT_SWITCH(ResolveReadbackOn)  // sasrt_renut_resolve_readback (sasrt-nx)
RENUT_ULT_SWITCH(ExportsHeldOn)  // sasrt_renut_exports_held (sasrt-nx)
RENUT_ULT_SWITCH(TextureFetchOnlyOn)  // sasrt_renut_texture_fetch_only (sasrt-nx)
RENUT_ULT_SWITCH(TextureMemoFetchOnlyOn)  // sasrt_renut_texture_memo_fetch_only (sasrt-nx; needs the one above)
bool TextureMemoFetchOnlyVerifyOn();  // sasrt_renut_texture_memo_fetch_only_verify (sasrt-nx)
bool ReplayInheritSameOn();  // ultimate_renut_replay_inherit_same (renut-ultimate audit)
bool HeldExportsGuardOn();  // ultimate_renut_held_exports_guard (renut-ultimate audit)
bool PlainFetchesOn();  // sasrt_gpu_plain_fetches (sasrt-nx; port 44)
RENUT_ULT_SWITCH(RecordsLockFreeOn)  // rr6_records_lockfree (rr6-nx; port 47): guest/guest_records.cpp's table
// sasrt-nx's formats batch (2026-11-11, port 75): render/format.cpp, surfaces.cpp, textures.cpp, draw.cpp.
bool Format10BitExactOn();  // renut_format_10bit_exact (sasrt-nx; rows 6, 8, 10, 74, 93)
bool FormatEdramAsVariantsOn();  // renut_format_edram_as_variants (sasrt-nx; found on the way)
bool Format7e3Rg11b10On();  // renut_format_7e3_rg11b10 (sasrt-nx; rows 7, 66, 73, 95, 96; NOT exact, off)
bool DepthFloatNoStencilOn();  // renut_depth_float_no_stencil (sasrt-nx; row 26; a speed trade, off)
RENUT_ULT_SWITCH(Float32PointFilterOn)  // renut_float32_point_filter (sasrt-nx; row 38)
RENUT_ULT_SWITCH(DiagFormatsOn)  // renut_diag_formats (sasrt-nx; the diagnostic, logging only)
bool ZeroLevelRecheckOn();  // dishonored_renut_zero_level_recheck (dishonored-nx; port 104)
bool VertexReadableCheckOn();  // dishonored_renut_vertex_readable_check (dishonored-nx; port 101)
RENUT_SWITCH_HOT(Clamp7e3On, ::banjo::renut_gpu::kDsClamp7e3)  // pgr4-nx (2026-12-09)
//  // dishonored_renut_clamp_7e3 (dishonored-nx; port 106)
[[gnu::always_inline]] inline bool DmcWideAlphaOn() {  // pgr4-nx (A/B 548)
  return DrawSwitchValue(kDsDmcWideAlpha, [] { return Ult().dmc_wide_alpha; });
}  // dmc_renut_target_wide_alpha (dmc_devil-nx, DMC-11; with blur_renut_target_bias_rgb, off)
}  // namespace banjo::renut_gpu

/**
 * @file    gpu/backend/video.cpp
 * @brief   Device creation, bindless tables, resource retirement and command
 *          list management for the native renderer.
 */
#include "renut_engine/gpu/backend/video.h"

// ssasr-nx (2026-12-01): banjo_renut_deko3d.cpp
bool SsasrPresentComputeOn();
#include "renut_engine/gpu/host_batch.h"  // blur-nx (2026-11-18, the Renut host batch)

#include <cstdio>
#include <mutex>
#include <new>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <vector>
#include <algorithm>  // blur-nx (2026-11-17, audit #4): std::max
#include <functional>  // pgr3-nx (2026-12-02, #119): the ring cleaner's work
#include <set>
#include <atomic>
#include <chrono>  // banjo-nx (2026-10-20): banjo_deko3d_latency_trim
#include <string>
#include <fmt/format.h>

#if defined(_WIN32)
#include <io.h>
#include <share.h>
#endif

#include <plume_render_interface.h>
#include <plume_render_interface_builders.h>

#include "renut_engine/perf/frame_stats.h"
#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/job_ring.h"  // port 1443 (tested: tools/tests/ring_cleaner_order_test.py)
#include "renut_engine/gpu/backend/stage_ahead.h"  // port 1564
#include "renut_engine/gpu/backend/latched_switch.h"
#include "renut_engine/gpu/backend/readback_early_rule.h"  // port 1255 (tested: tools/tests/readback_early_rule_test.cpp)
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/backend/native_window.h"
#include "renut_engine/gpu/guest/vblank.h"  // port 1106
#include "renut_engine/gpu/render/blend_probe.h"  // port 1543
#include "renut_engine/gpu/render/gpu_untile.h"  // port 1187
#include "renut_engine/gpu/render/pipeline.h"
#include "renut_engine/gpu/backend/queued.h"  // port 1419: NoPlainDraws
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/video_internal.h"
#if defined(NFSMW_MOTOR_BASE)
#include "consultas_oclusion.h"  // nfsmw-nx (2026-12-09): src/nfsmw_motor, NFSMW's occlusion queries
#include "lecturas_resueltas.h"  // and its resolved reads (the exposure)
#endif
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/ultimate.h"  // ilomilo-nx (2026-11-25): IlomiloGsNoClipOn
#include "renut_engine/gpu/banjo_renut_record.h"  // banjo-nx (package 28b): banjo_renut_record_worker
#include "renut_engine/gpu/render/surfaces.h"  // banjo-nx (2026-10-28): NoteGpuFrameForDynamicResolution
#include "renut_engine/gpu/render/textures.h"  // port 506: ReclaimUploadMemoryLocked
#include <rex/frame_latency.h>  // banjo-nx (2026-10-20): the latency probe's "input -> GPU done"
#include <rex/sys_counters.h>  // port 1699: ReportIsWritten
#include <rex/cvar.h>  // sa2-nx (2026-10-20): pacman_renut_double_buffer
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>  // banjo-nx (2026-10-20, banjo_deko3d_latency_trim): fence copies
#endif
#if defined(RENUT_LSFG)
#include "renut_engine/gpu/backend/lsfg_present.h"  // port 1116: ended with the device
#endif

#include "host_shaders/depth_resolve_ms_ps.spirv.h"
#include "host_shaders/depth_resolve_ps.spirv.h"
#include "host_shaders/depth_resolve_float_ps.spirv.h"  // sasrt-nx (2026-11-08)
#include "host_shaders/depth_resolve_ms_float_ps.spirv.h"  // port 1290
#include "host_shaders/present_ps.spirv.h"
#include "host_shaders/present_lut_ps.spirv.h"  // vivapinata-nx (2026-11-12)
#include "host_shaders/present_vs.spirv.h"
#include "host_shaders/rectangle_list_gs.spirv.h"
#include "host_shaders/point_sprite_gs.spirv.h"
#include "host_shaders/rectangle_list_noclip_gs.spirv.h"  // ilomilo-nx (2026-11-25)
#include "host_shaders/point_sprite_noclip_gs.spirv.h"    // ilomilo-nx (2026-11-25)
#include "host_shaders/point_sprite_lean_gs.spirv.h"           // port 1148
#include "host_shaders/point_sprite_lean_noclip_gs.spirv.h"    // port 1148
#include "host_shaders/stream_convert_cs.spirv.h"
#include "host_shaders/fetch_copy_cs.spirv.h"  // sasrt-nx (2026-11-08)
#include "host_shaders/guest_untile_cs.spirv.h"  // port 1187
#include "host_shaders/texel_readback_cs.spirv.h"  // sasrt-nx (2026-11-08)
#include "host_shaders/rcp_table_cs.spirv.h"  // ssasr-nx (2026-12-01)
#include "host_shaders/rcp_mantissa_cs.spirv.h"  // ssasr-nx (2026-12-01)
#include "host_shaders/present_lut_cs.spirv.h"  // ssasr-nx (2026-12-01)
#include "host_shaders/target_readback_cs.spirv.h"
#if defined(NFSMW_MOTOR_BASE)
#include "host_shaders/depth_reduce_cs.spirv.h"  // nfsmw-nx (nfsmw_tapados)
#endif
#include "host_shaders/texture_mip_ps.spirv.h"
#include "host_shaders/resolve_copy_ps.spirv.h"
#include "host_shaders/resolve_ms2_ps.spirv.h"  // port 752
#include "host_shaders/resolve_ms4_ps.spirv.h"
#include "host_shaders/resolve_ms8_ps.spirv.h"  // port 1974
#include "host_shaders/resolve_ms8_linear_ps.spirv.h"  // port 1982
#include "host_shaders/stencil_from_colour_ps.spirv.h"  // port 550
#include "host_shaders/view_fp10_encode_ps.spirv.h"  // halo3-nx
#include "host_shaders/view_fp10_encode_1x_ps.spirv.h"  // asura-nx
#include "host_shaders/view_fp10_decode_ps.spirv.h"  // asura-nx
#include "host_shaders/view_fp10_decode_m0_ps.spirv.h"  // asura-nx
#include "host_shaders/s4ep2_view_bits_ps.spirv.h"  // S4ep2-XBLA-nx
#include "host_shaders/sample_grid_resolve_ps.spirv.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_ps.spirv.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_src_ms_ps.spirv.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_dst_ms_ps.spirv.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_ms_ms_ps.spirv.h"  // blur-nx (port 76)
#if defined(PLUME_DEKO3D)  // banjo-nx (2026-10-17): the deko3d back end's (tools/deko3d_host_shader.py)
#include "host_shaders/depth_resolve_ms_ps.deko3d.h"
#include "host_shaders/depth_resolve_ps.deko3d.h"
#include "host_shaders/depth_resolve_float_ps.deko3d.h"  // sasrt-nx (2026-11-08)
#include "host_shaders/depth_resolve_ms_float_ps.deko3d.h"  // port 1290
#include "host_shaders/present_ps.deko3d.h"
#include "host_shaders/present_lut_ps.deko3d.h"  // vivapinata-nx (2026-11-12)
#include "host_shaders/present_vs.deko3d.h"
#include "host_shaders/rectangle_list_gs.deko3d.h"
#include "host_shaders/point_sprite_gs.deko3d.h"
#include "host_shaders/rectangle_list_noclip_gs.deko3d.h"  // ilomilo-nx (2026-11-25)
#include "host_shaders/point_sprite_noclip_gs.deko3d.h"    // ilomilo-nx (2026-11-25)
#include "host_shaders/point_sprite_lean_gs.deko3d.h"           // port 1148
#include "host_shaders/point_sprite_lean_noclip_gs.deko3d.h"    // port 1148
#include "host_shaders/stream_convert_cs.deko3d.h"
#include "host_shaders/fetch_copy_cs.deko3d.h"  // sasrt-nx (2026-11-08)
#include "host_shaders/guest_untile_cs.deko3d.h"  // port 1187
#include "host_shaders/texel_readback_cs.deko3d.h"  // sasrt-nx (2026-11-08)
#include "host_shaders/rcp_table_cs.deko3d.h"  // ssasr-nx (2026-12-01)
#include "host_shaders/rcp_mantissa_cs.deko3d.h"  // ssasr-nx (2026-12-01)
#include "host_shaders/present_lut_cs.deko3d.h"  // ssasr-nx (2026-12-01)
#include "host_shaders/target_readback_cs.deko3d.h"
#if defined(NFSMW_MOTOR_BASE)
#include "host_shaders/depth_reduce_cs.deko3d.h"  // nfsmw-nx (nfsmw_tapados)
#endif
#include "host_shaders/texture_mip_ps.deko3d.h"
#include "host_shaders/resolve_copy_ps.deko3d.h"
#include "host_shaders/resolve_ms2_ps.deko3d.h"  // port 752
#include "host_shaders/resolve_ms4_ps.deko3d.h"
#include "host_shaders/resolve_ms8_ps.deko3d.h"  // port 1974
#include "host_shaders/resolve_ms8_linear_ps.deko3d.h"  // port 1982
#include "host_shaders/stencil_from_colour_ps.deko3d.h"  // port 550
#include "host_shaders/view_fp10_encode_ps.deko3d.h"  // halo3-nx
#include "host_shaders/view_fp10_encode_1x_ps.deko3d.h"  // asura-nx
#include "host_shaders/view_fp10_decode_ps.deko3d.h"  // asura-nx
#include "host_shaders/view_fp10_decode_m0_ps.deko3d.h"  // asura-nx
#include "host_shaders/s4ep2_view_bits_ps.deko3d.h"  // S4ep2-XBLA-nx
#include "host_shaders/sample_grid_resolve_ps.deko3d.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_ps.deko3d.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_src_ms_ps.deko3d.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_dst_ms_ps.deko3d.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_ms_ms_ps.deko3d.h"  // blur-nx (port 76)
#endif
#if defined(_WIN32)
#include "host_shaders/depth_resolve_ms_ps.dxil.h"
#include "host_shaders/depth_resolve_ps.dxil.h"
#include "host_shaders/depth_resolve_float_ps.dxil.h"  // sasrt-nx (2026-11-08)
#include "host_shaders/depth_resolve_ms_float_ps.dxil.h"  // port 1290
#include "host_shaders/present_ps.dxil.h"
#include "host_shaders/present_lut_ps.dxil.h"  // vivapinata-nx (2026-11-12)
#include "host_shaders/present_vs.dxil.h"
#include "host_shaders/rectangle_list_gs.dxil.h"
#include "host_shaders/point_sprite_gs.dxil.h"
#include "host_shaders/rectangle_list_noclip_gs.dxil.h"  // ilomilo-nx (2026-11-25)
#include "host_shaders/point_sprite_noclip_gs.dxil.h"    // ilomilo-nx (2026-11-25)
#include "host_shaders/point_sprite_lean_gs.dxil.h"           // port 1148
#include "host_shaders/point_sprite_lean_noclip_gs.dxil.h"    // port 1148
#include "host_shaders/stream_convert_cs.dxil.h"
#include "host_shaders/fetch_copy_cs.dxil.h"  // sasrt-nx (2026-11-08)
#include "host_shaders/guest_untile_cs.dxil.h"  // port 1187
#include "host_shaders/texel_readback_cs.dxil.h"  // sasrt-nx (2026-11-08)
#include "host_shaders/rcp_table_cs.dxil.h"  // ssasr-nx (2026-12-01)
#include "host_shaders/rcp_mantissa_cs.dxil.h"  // ssasr-nx (2026-12-01)
#include "host_shaders/present_lut_cs.dxil.h"  // ssasr-nx (2026-12-01)
#include "host_shaders/target_readback_cs.dxil.h"
#if defined(NFSMW_MOTOR_BASE)
#include "host_shaders/depth_reduce_cs.dxil.h"  // nfsmw-nx (nfsmw_tapados)
#endif
#include "host_shaders/texture_mip_ps.dxil.h"
#include "host_shaders/resolve_copy_ps.dxil.h"
#include "host_shaders/resolve_ms2_ps.dxil.h"  // port 752
#include "host_shaders/resolve_ms4_ps.dxil.h"
#include "host_shaders/resolve_ms8_ps.dxil.h"  // port 1974
#include "host_shaders/resolve_ms8_linear_ps.dxil.h"  // port 1982
#include "host_shaders/stencil_from_colour_ps.dxil.h"  // port 550
#include "host_shaders/view_fp10_encode_ps.dxil.h"  // halo3-nx
#include "host_shaders/view_fp10_encode_1x_ps.dxil.h"  // asura-nx
#include "host_shaders/view_fp10_decode_ps.dxil.h"  // asura-nx
#include "host_shaders/view_fp10_decode_m0_ps.dxil.h"  // asura-nx
#include "host_shaders/s4ep2_view_bits_ps.dxil.h"  // S4ep2-XBLA-nx
#include "host_shaders/sample_grid_resolve_ps.dxil.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_ps.dxil.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_src_ms_ps.dxil.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_dst_ms_ps.dxil.h"  // blur-nx (port 76)
#include "host_shaders/edram_inherit_ms_ms_ps.dxil.h"  // blur-nx (port 76)
#endif

// sa2-nx (2026-10-20, sa2_renut_double_buffer). pacman-nx: on by default, the user's call (2026-11-03). renut-ultimate: off by
// default, as in sa2-nx (a latency against stutter choice for each game's toml).
// sasrt-nx (2026-11-11, port 80; its stutter hunt, run cache1: the race's three 280-350 ms frames were the render thread
// waiting for the ring cleaner's range in progress, the cleaner at 0x3B on the system core kept off it by other work
// there). A clean (dc cvac, plume Deko3DBuffer::unmap) can be repeated and run on two cores at once: the render thread
// cleans that range itself instead of waiting for the thread to finish it (RingCleaner::Wait).
// banjo-nx (2026-11-21, the next batch's item 5): banjo_renut_record.h StageCall.
// Port 506 (dmc_devil-nx v1.0.1, 546fed5: its repeated createBuffer failures, GPU memory short).
REXCVAR_DEFINE_BOOL(dmc_upload_ring_reclaim, true, "Banjo/Renut",
                    "An upload chunk that could not be made: cold, parked and pooled textures released and deko3d's spare "
                    "GPU memory given back, the chunk tried again, then smaller chunks (8 MB, 4 MB, the request). false: "
                    "one try, the upload failing as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(dmc_upload_ring_fail_inject, 0, "Banjo/Debug",
                     "A test of dmc_upload_ring_reclaim: every this many new upload chunks, the full-size tries are "
                     "refused as a driver short of memory would (0: off; a test run only)")
    .range(0, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_stage_submit, true, "Banjo/Enhancements",
                    "deko3d command stage (banjo_deko3d_command_stage): the stage ends the frame's list, submits it "
                    "(once the ring cleaner has its ranges) and presents, in stream order: the render thread hands the "
                    "frame over and goes on, instead of waiting for the stage to play the frame's last commands. "
                    "In-run A/B target 183 (its off half: the render thread drains, ends and submits as before)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sasrt_ring_cleaner_take_over, true, "Banjo/Enhancements",
                    "From sasrt-nx: a submit that needs the range the ring cleaner thread is cleaning cleans it itself (a "
                    "cache clean by address, repeatable) instead of waiting for the thread, which runs at the lowest "
                    "priority on the system core and was kept off it for 280-350 ms at SASRT's race start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// asura-nx (v1.0.0), two keys, off by default:
// asura_renut_null_texel_opaque: "Xbox 360 D3D unbound texture reads opaque black (0, 0, 0, 1); alpha 0 kills UE3 shadow
// frustum stencil alpha-test" (the null textures' texel, made once at the start). Not verified on hardware.
// asura_renut_set_texture_null_clears_fetch (d3d/d3d_native_state.cpp): SetTexture(NULL) clears the slot's fetch
// constant type, so the slot reads as unbound. It undoes rr6_fetch_over_pointer's rule (rr6-nx found that the GPU keeps
// sampling the fetch constant SetTexture(NULL) leaves as it was) for the games that turn it on.
REXCVAR_DEFINE_BOOL(asura_renut_null_texel_opaque, false, "Banjo/Renut",
                    "From asura-nx: an unbound texture reads (0, 0, 0, 1), not (0, 0, 0, 0). false: as before. Read at "
                    "start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(asura_renut_set_texture_null_clears_fetch, false, "Banjo/Renut",
                    "From asura-nx: SetTexture(NULL) clears the slot's fetch constant type (an unbound slot); this "
                    "overrides rr6_fetch_over_pointer for SetTexture(NULL). false: the fetch constant left as it was, as "
                    "before. Read at start")
    .lifecycle(::rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(pacman_renut_double_buffer, false, "PacMan/Renderer",
                    "Renut's renderer: a swapchain of 2 images instead of 3 (input latency: a finished frame is shown at "
                    "the next refresh instead of queueing behind one already waiting). A frame that misses a refresh then "
                    "waits a whole one. Takes effect at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

bool PreshaderRcpWanted();  // port 532: render/draw.cpp (ssasr_gpu_preshader_rcp)

// S4ep2-XBLA-nx (s4ep2_frame_capture): the texture each bindless slot was last given (render/draw.cpp reads a sampled
// slot's image from it); kept only with the key on (a freed slot is cleared in DrainSlot).
plume::RenderTexture *g_s4_slot_textures[kTextureDescriptorCount] = {};
static bool S4SlotTableOn() {
  static constinit std::atomic<int8_t> on{0};  // port 1443: no guard (a freed slot, a slot's texture)
  return LatchedSwitch(on, [] { return REXCVAR_QUERY(bool, s4ep2_frame_capture); });
}

// banjo-nx (2026-10-19, CPU proposal 5): State is inline (video.h): a load of this pointer, set by the first call.
VideoState *g_state = nullptr;

VideoState::VideoState() = default;
VideoState::~VideoState() = default;
VideoState &StateSlow() {
  static VideoState s;
  g_state = &s;
  return s;
}

namespace {
// ssasr-nx (2026-12-01): a slot's query size noted as its descriptor is written (defined below).
void NoteTextureSlotDims(VideoState &s, uint32_t slot, plume::RenderTexture *texture, plume::RenderTextureView *view);

constexpr plume::RenderFormat kSwapChainFormat = plume::RenderFormat::B8G8R8A8_UNORM;

[[gnu::cold]] bool BuildUtilityLayout(VideoState &s) {
  plume::RenderDescriptorSetBuilder textures;
  textures.begin();
  textures.addTexture(0, kTextureDescriptorCount);
  textures.end(true, kTextureDescriptorCount);

  plume::RenderDescriptorSetBuilder samplers;
  samplers.begin();
  samplers.addSampler(0, kSamplerDescriptorCount);
  samplers.end(true, kSamplerDescriptorCount);

  // The two bindless tables are created once and shared by every layout that
  // includes them (plume's D3D12 backend draws sets from one global heap).
  s.texture_set = textures.create(s.device.get());
  s.sampler_set = samplers.create(s.device.get());
  if (!s.texture_set || !s.sampler_set) {
    RGPU_ERROR("Bindless descriptor set creation failed");
    return false;
  }
  s.texture_slot_used.assign(kTextureDescriptorCount, false);
  s.sampler_slot_used.assign(kSamplerDescriptorCount, false);
  s.texture_slot_used[kNullTextureSlot] = true;
  s.sampler_slot_used[kLinearClampSamplerSlot] = true;
  s.sampler_slot_used[kPointClampSamplerSlot] = true;
  s.sampler_slot_used[kLinearBorderSamplerSlot] = true;

  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, true);
  layout.addDescriptorSet(textures);  // set 0 -> t0, space0
  layout.addDescriptorSet(samplers);  // set 1 -> s0, space1
  // banjo-nx (2026-10-18): the bindless table again, read as uint (the depth resolve's stencil views).
  layout.addDescriptorSet(textures);  // set 2 -> t0, space2
  layout.addPushConstant(0, 2, sizeof(UtilityPush),
                         plume::RenderShaderStageFlag::VERTEX |
                             plume::RenderShaderStageFlag::PIXEL);  // b0, space2
  layout.end();
  s.utility_layout = layout.create(s.device.get());
  if (!s.utility_layout) {
    RGPU_ERROR("Utility pipeline layout creation failed");
    return false;
  }
  return true;
}

[[gnu::cold]] bool BuildSamplers(VideoState &s) {
  plume::RenderSamplerDesc linear;
  linear.minFilter = plume::RenderFilter::LINEAR;
  linear.magFilter = plume::RenderFilter::LINEAR;
  linear.mipmapMode = plume::RenderMipmapMode::LINEAR;
  linear.addressU = linear.addressV = linear.addressW = plume::RenderTextureAddressMode::CLAMP;
  s.linear_clamp_sampler = s.device->createSampler(linear);

  plume::RenderSamplerDesc point = linear;
  point.minFilter = plume::RenderFilter::NEAREST;
  point.magFilter = plume::RenderFilter::NEAREST;
  point.mipmapMode = plume::RenderMipmapMode::NEAREST;
  s.point_clamp_sampler = s.device->createSampler(point);

  plume::RenderSamplerDesc border = linear;  // port 1866
  border.addressU = border.addressV = border.addressW = plume::RenderTextureAddressMode::BORDER;
  border.borderColor = plume::RenderBorderColor::TRANSPARENT_BLACK;
  s.linear_border_sampler = s.device->createSampler(border);

  if (!s.linear_clamp_sampler || !s.point_clamp_sampler || !s.linear_border_sampler) {
    RGPU_ERROR("Sampler creation failed");
    return false;
  }
  s.sampler_set->setSampler(kLinearClampSamplerSlot, s.linear_clamp_sampler.get());
  s.sampler_set->setSampler(kPointClampSamplerSlot, s.point_clamp_sampler.get());
  s.sampler_set->setSampler(kLinearBorderSamplerSlot, s.linear_border_sampler.get());
  for (uint32_t slot = kPointClampSamplerSlot + 1; slot < kLinearBorderSamplerSlot; ++slot)
    s.sampler_set->setSampler(slot, s.linear_clamp_sampler.get());  // vivapinata-nx: an empty texture slot's word plus a variant
  return true;
}

[[gnu::cold]] bool BuildNullTexture(VideoState &s) {
  constexpr auto kFormat = plume::RenderFormat::R8G8B8A8_UNORM;
  s.null_texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(1, 1, 1, kFormat));
  s.null_texture_3d =
      s.device->createTexture(plume::RenderTextureDesc::Texture3D(1, 1, 1, 1, kFormat));
  s.null_texture_cube = s.device->createTexture(plume::RenderTextureDesc::Texture(
      plume::RenderTextureDimension::TEXTURE_2D, 1, 1, 1, 1, 6, kFormat,
      plume::RenderTextureFlag::CUBE));
  if (!s.null_texture || !s.null_texture_3d || !s.null_texture_cube) {
    RGPU_ERROR("Null texture creation failed");
    return false;
  }
  s.null_texture->setName("renut null texture");
  s.null_texture_3d->setName("renut null texture 3d");
  s.null_texture_cube->setName("renut null texture cube");
  s.null_texture_view =
      s.null_texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
  s.null_texture_3d_view =
      s.null_texture_3d->createTextureView(plume::RenderTextureViewDesc::Texture3D(kFormat));
  s.null_texture_cube_view =
      s.null_texture_cube->createTextureView(plume::RenderTextureViewDesc::TextureCube(kFormat));
  if (!s.null_texture_view || !s.null_texture_3d_view || !s.null_texture_cube_view)
    return false;
  // Every slot starts pointing at the 2D one, so a stale index still reads a
  // live (zero) descriptor. Contents are uploaded on the first command list.
  for (uint32_t i = 0; i < kTextureDescriptorCount; ++i) {
    s.texture_set->setTexture(i, s.null_texture.get(), plume::RenderTextureLayout::SHADER_READ,
                              s.null_texture_view.get());
  }
  s.texture_set->setTexture(kNullTexture3DSlot, s.null_texture_3d.get(),
                            plume::RenderTextureLayout::SHADER_READ, s.null_texture_3d_view.get());
  s.texture_set->setTexture(kNullTextureCubeSlot, s.null_texture_cube.get(),
                            plume::RenderTextureLayout::SHADER_READ,
                            s.null_texture_cube_view.get());
  s.texture_slot_used[kNullTexture3DSlot] = true;
  s.texture_slot_used[kNullTextureCubeSlot] = true;
  // ssasr-nx (2026-12-01): the slots' query sizes (all the 2D null's, then the 3D and cube nulls')
  s.texture_slot_dims.assign(kTextureDescriptorCount, std::array<uint32_t, 3>{});
  {
    std::array<uint32_t, 3> null_dims{};
#if defined(PLUME_DEKO3D)
    plume::Deko3DViewQuerySize(s.null_texture.get(), s.null_texture_view.get(), null_dims.data());
#endif
    s.texture_slot_dims.assign(kTextureDescriptorCount, null_dims);
    const bool null_ok = null_dims[0] && null_dims[1] && null_dims[0] <= 16384 && null_dims[1] <= 16384;
    s.texture_slot_dims_ok.assign((kTextureDescriptorCount + 63) / 64, null_ok ? ~uint64_t(0) : 0);  // pgr4-nx (A/B 503); port 1617
    NoteTextureSlotDims(s, kNullTexture3DSlot, s.null_texture_3d.get(), s.null_texture_3d_view.get());
    NoteTextureSlotDims(s, kNullTextureCubeSlot, s.null_texture_cube.get(), s.null_texture_cube_view.get());
  }
  // banjo-nx (2026-10-17): banjo_renut_diag_poison_slots, a test of the eviction rules.
  if (banjo::renut_gpu::PoisonSlotsOn()) {
    s.poison_texture = s.device->createTexture(plume::RenderTextureDesc::Texture2D(1, 1, 1, kFormat));
    if (s.poison_texture) {
      s.poison_texture->setName("banjo-nx poison texture");
      s.poison_texture_view =
          s.poison_texture->createTextureView(plume::RenderTextureViewDesc::Texture2D(kFormat));
    }
    if (!s.poison_texture_view)
      s.poison_texture.reset();
  }
  return true;
}

// ssasr-nx (2026-12-01, the Sunshine Tour shader work): the GPU's own reciprocals of 1 .. kRcpTableCount
// (rcp_table_cs: 1.0 / n is MUFU.RCP of n on deko3d), for the game shaders' texel steps (tools/deko3d_glsl_opt.py pass
// rcptab, render/draw.cpp ssasr_gpu_texel_step_rcp). Recorded once at the start of a command list; read back when that
// slot's frame has run (CompleteRcpTableLocked). Without the table the texel steps divide as before.
constexpr uint32_t kRcpTableCount = 16384;
constexpr uint32_t kRcpMantissas = 8388608u, kRcpTests = 4096u, kMinMaxTests = 16u;  // rcp_mantissa_cs.hlsl
constexpr uint32_t kRcpMantissaWords = kRcpMantissas + kRcpTests + 2u * kMinMaxTests;
void CompleteRcpMantissasLocked(VideoState &s);
void RequestRcpTableLocked(VideoState &s) {
  s.rcp_table_requested = true;
#if defined(PLUME_DEKO3D)
  if (!IsDeko3D() || !s.rcp_table_pipeline || !s.target_readback_layout)
    return;
  s.rcp_table_buffer = s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(kRcpTableCount * 4));
  if (!s.rcp_table_buffer)
    return;
  s.rcp_table_set = detail::CreateTargetReadbackSet(s);
  if (!s.rcp_table_set)
    return;
  s.rcp_table_set->setBuffer(0, s.rcp_table_buffer.get());
  plume::RenderCommandList *cmd = s.command_list;
  cmd->setComputePipelineLayout(s.target_readback_layout.get());
  cmd->setPipeline(s.rcp_table_pipeline.get());
  cmd->setComputeDescriptorSet(s.texture_set.get(), 0);
  cmd->setComputeDescriptorSet(s.rcp_table_set.get(), 1);
  uint32_t push[8] = {kRcpTableCount, 0, 0, 0, 0, 0, 0, 0};  // RcpTablePush (rcp_table_cs.hlsl)
  static_assert(sizeof(push) == sizeof(TargetReadbackPush));
  cmd->setComputePushConstants(0, push, 0, sizeof(push));
  cmd->dispatch(kRcpTableCount / 64, 1, 1);
  // ssasr-nx (2026-12-01, the second set): the significands' reciprocals and the model's test values (rcp_mantissa_cs).
  // Port 532: only with ssasr_gpu_preshader_rcp on (off by default): the model is for it alone, and its readback is
  // 32 MB at start. Off, the model is never ready and the second set never runs (as when the model failed).
  if (s.rcp_mantissa_pipeline && PreshaderRcpWanted()) {
    s.rcp_mantissa_buffer =
        s.device->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(kRcpMantissaWords) * 4));
    s.rcp_mantissa_set = s.rcp_mantissa_buffer ? detail::CreateTargetReadbackSet(s) : nullptr;
    if (s.rcp_mantissa_set) {
      s.rcp_mantissa_set->setBuffer(0, s.rcp_mantissa_buffer.get());
      cmd->setPipeline(s.rcp_mantissa_pipeline.get());
      cmd->setComputeDescriptorSet(s.rcp_mantissa_set.get(), 1);
      uint32_t none[8] = {};
      cmd->setComputePushConstants(0, none, 0, sizeof(none));
      cmd->dispatch((kRcpMantissas + kRcpTests + kMinMaxTests + 255) / 256, 1, 1);
    }
  }
  banjo::renut_gpu::record::FlushL2(cmd);
  s.rcp_table_slot = int(s.frame);
#endif
}

// The test value k of rcp_mantissa_cs.hlsl's RcpTestInput (the same 32 specials, then the same hash).
constexpr uint32_t kRcpSpecial[32] = {
    0x00000000u, 0x80000000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7FFFFFFFu, 0x00000001u, 0x807FFFFFu,
    0x00800000u, 0x80800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7E800000u, 0x7EC00000u, 0x7F000000u, 0x7F400000u,
    0x3F800000u, 0xBF800000u, 0x40000000u, 0x3F000000u, 0x40400000u, 0x3FC00000u, 0x00FFFFFFu, 0x01000000u,
    0x7E7FFFFFu, 0x7EFFFFFFu, 0x3F7FFFFFu, 0x3F800001u, 0x447A0000u, 0x3A83126Fu, 0x4B800000u, 0x34000000u};
constexpr uint32_t kMinMaxA[16] = {
    0x7FC00000u, 0x3F800000u, 0x00000000u, 0x80000000u, 0x7FC00000u, 0xFF7FFFFFu, 0x7F800000u, 0xFF800000u,
    0x00000001u, 0x80000001u, 0x3F800000u, 0xBF800000u, 0x7FC00000u, 0x7F7FFFFFu, 0x80000000u, 0x3F000000u};
constexpr uint32_t kMinMaxB[16] = {
    0x3F800000u, 0x7FC00000u, 0x80000000u, 0x00000000u, 0xFF7FFFFFu, 0x7FC00000u, 0x7F7FFFFFu, 0xFF7FFFFFu,
    0x00000000u, 0x00000000u, 0x40000000u, 0x3F800000u, 0x7FC00000u, 0x7F800000u, 0x3F800000u, 0xBF000000u};
uint32_t RcpTestInput(uint32_t k) {
  if (k < 32u)
    return kRcpSpecial[k];
  const uint32_t h = k * 2654435761u;
  const uint32_t e = 1u + (h >> 24) % 254u;
  const uint32_t m = (h * 2246822519u) >> 9;
  return ((k & 1u) << 31) | (e << 23) | (m & 0x7FFFFFu);
}

void CompleteRcpMantissasLocked(VideoState &s) {
#if defined(PLUME_DEKO3D)
  if (!s.rcp_mantissa_buffer)
    return;
  const plume::RenderRange range(0, uint64_t(kRcpMantissaWords) * 4);
  const auto *data = static_cast<const uint32_t *>(s.rcp_mantissa_buffer->map(0, &range));
  if (!data) {
    RGPU_WARN("[ssasr] reciprocal model: the readback buffer did not map (preshader reciprocals off)");
    s.rcp_mantissa_buffer.reset();
    return;
  }
  const bool table_ok = plume::Deko3DSetRcpMantissas(data);
  uint32_t rcp_bad = 0, minmax_bad = 0, first_bad = 0, first_bad_got = 0;
  for (uint32_t k = 0; k < kRcpTests; ++k) {
    const uint32_t in = RcpTestInput(k), got = data[kRcpMantissas + k], want = plume::Deko3DGpuRcp(in);
    if (got != want && !rcp_bad++) {
      first_bad = in;
      first_bad_got = got;
    }
  }
  uint32_t ties = 0;
  for (uint32_t t = 0; t < kMinMaxTests; ++t) {
    const uint32_t a = kMinMaxA[t], b = kMinMaxB[t];
    const uint32_t mn = data[kRcpMantissas + kRcpTests + 2 * t], mx = data[kRcpMantissas + kRcpTests + 2 * t + 1];
    // two zeros of other signs (after the flush) or two NaNs: not a case the preshader makes (one operand is a constant
    // other than zero), reported only
    const auto flushed_zero = [](uint32_t v) { return (v & 0x7F800000u) == 0; };
    const auto nan = [](uint32_t v) { return (v & 0x7F800000u) == 0x7F800000u && (v & 0x7FFFFFu); };
    if ((flushed_zero(a) && flushed_zero(b)) || (nan(a) && nan(b))) {
      ++ties;
      continue;
    }
    minmax_bad += (mn != plume::Deko3DGpuMinMax(a, b, false)) + (mx != plume::Deko3DGpuMinMax(a, b, true));
  }
  s.rcp_mantissa_buffer->unmap();
  s.rcp_mantissa_buffer.reset();
  const bool ready = table_ok && rcp_bad == 0 && minmax_bad == 0;
  plume::Deko3DSetRcpModelReady(ready);
  RGPU_INFO("[ssasr] reciprocal model: the GPU's reciprocals of 2^23 significands {}; {} test reciprocals of {} differ "
            "from the model (first: {:08X} -> {:08X}), {} min / max of {} ({} pairs of zeros or NaNs not tested): {} "
            "(ssasr_gpu_preshader_rcp)",
            table_ok ? "taken" : "not taken (too many beyond an ulp)", rcp_bad, kRcpTests, first_bad, first_bad_got,
            minmax_bad, 2 * (kMinMaxTests - ties), ties, ready ? "on" : "off");
#else
  (void)s;
#endif
}

[[gnu::cold, gnu::noinline]] void CompleteRcpTableNow(VideoState &s) {
#if defined(PLUME_DEKO3D)
  s.rcp_table_slot = -1;
  CompleteRcpMantissasLocked(s);  // ssasr-nx (2026-12-01, the second set)
  const plume::RenderRange range(0, uint64_t(kRcpTableCount) * 4);
  const auto *data = static_cast<const uint32_t *>(s.rcp_table_buffer->map(0, &range));
  if (!data) {
    RGPU_WARN("[ssasr] reciprocal table: the readback buffer did not map (pass rcptab off)");
    return;
  }
  std::vector<uint32_t> bits(data, data + kRcpTableCount);
  s.rcp_table_buffer->unmap();
  // How far the GPU's reciprocals are from the correctly rounded ones (in ulps), and the powers of two's.
  uint32_t exact = 0, pow2_exact = 0, pow2 = 0, worst = 0, sane = 0;
  for (uint32_t n = 1; n <= kRcpTableCount; ++n) {
    const float want = float(1.0 / double(n));
    uint32_t want_bits;
    std::memcpy(&want_bits, &want, 4);
    const uint32_t got = bits[n - 1];
    const uint32_t ulps = got > want_bits ? got - want_bits : want_bits - got;
    exact += ulps == 0;
    worst = std::max(worst, ulps);
    sane += ulps <= 4;
    if ((n & (n - 1)) == 0) {
      ++pow2;
      pow2_exact += ulps == 0;
    }
  }
  if (sane != kRcpTableCount) {
    RGPU_WARN("[ssasr] reciprocal table: {} of {} within 4 ulps of 1/n (worst {}): not taken (pass rcptab off)", sane,
              kRcpTableCount, worst);
    return;
  }
  plume::Deko3DSetRcpTable(bits.data(), kRcpTableCount);
  RGPU_INFO("[ssasr] reciprocal table: the GPU's 1/n for n = 1..{}: {} correctly rounded, the rest at most {} ulps "
            "away; powers of two {} of {} exact (ssasr_gpu_texel_step_rcp)",
            kRcpTableCount, exact, worst, pow2_exact, pow2);
#else
  (void)s;
#endif
}
inline void CompleteRcpTableLocked(VideoState &s, uint32_t slot) {  // port 1443: asked at every frame, done once
#if defined(PLUME_DEKO3D)
  if (s.rcp_table_slot == int(slot) && s.rcp_table_buffer) [[unlikely]]
    CompleteRcpTableNow(s);
#else
  (void)s;
  (void)slot;
#endif
}

// Zero-fills the null textures (every subresource is a single texel).
[[gnu::cold]] bool InitializeNullTextures(VideoState &s) {
  UploadAllocation zero = s.uploads[s.frame].Allocate(256, 512);
  if (!zero)
    return false;
  std::memset(zero.cpu, 0, 256);
  if (REXCVAR_GET(asura_renut_null_texel_opaque))  // asura-nx: (0, 0, 0, 1)
    static_cast<uint8_t *>(zero.cpu)[3] = 0xFF;
  plume::RenderCommandList *cmd = s.command_list;
  plume::RenderTexture *textures[] = {s.null_texture.get(), s.null_texture_3d.get(),
                                      s.null_texture_cube.get()};
  const uint32_t slices[] = {1, 1, 6};
  for (uint32_t t = 0; t < 3; ++t) {
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(textures[t], plume::RenderTextureLayout::COPY_DEST));
    for (uint32_t slice = 0; slice < slices[t]; ++slice) {
      cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(textures[t], 0, slice),
                             plume::RenderTextureCopyLocation::PlacedFootprint(
                                 zero.ref.ref, plume::RenderFormat::R8G8B8A8_UNORM, 1, 1, 1, 64,
                                 zero.ref.offset));
    }
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(textures[t], plume::RenderTextureLayout::SHADER_READ));
  }
  // banjo-nx: the poison texture's one texel, magenta and opaque.
  if (s.poison_texture) {
    UploadAllocation magenta = s.uploads[s.frame].Allocate(256, 512);
    if (!magenta)
      return false;
    const uint8_t texel[4] = {0xFF, 0x00, 0xFF, 0xFF};
    std::memset(magenta.cpu, 0, 256);
    std::memcpy(magenta.cpu, texel, sizeof(texel));
    cmd->barriers(plume::RenderBarrierStage::COPY,
                  plume::RenderTextureBarrier(s.poison_texture.get(), plume::RenderTextureLayout::COPY_DEST));
    cmd->copyTextureRegion(plume::RenderTextureCopyLocation::Subresource(s.poison_texture.get(), 0, 0),
                           plume::RenderTextureCopyLocation::PlacedFootprint(
                               magenta.ref.ref, plume::RenderFormat::R8G8B8A8_UNORM, 1, 1, 1, 64,
                               magenta.ref.offset));
    cmd->barriers(plume::RenderBarrierStage::GRAPHICS,
                  plume::RenderTextureBarrier(s.poison_texture.get(), plume::RenderTextureLayout::SHADER_READ));
  }
  return true;
}

[[gnu::cold]] bool BuildPresentPipeline(VideoState &s) {
  s.present_vs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(present_vs), "present_vs");
  s.present_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(present_ps), "present_ps");
  if (!s.present_vs || !s.present_ps)
    return false;

  plume::RenderGraphicsPipelineDesc desc;
  desc.pipelineLayout = s.utility_layout.get();
  desc.vertexShader = s.present_vs.get();
  desc.pixelShader = s.present_ps.get();
  desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
  desc.cullMode = plume::RenderCullMode::NONE;
  desc.renderTargetCount = 1;
  desc.renderTargetFormat[0] = kSwapChainFormat;
  desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
  desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
  s.present_pipeline = s.device->createGraphicsPipeline(desc);
  if (!s.present_pipeline) {
    RGPU_ERROR("Present pipeline creation failed");
    return false;
  }
  s.present_pipeline->setName("renut present");
  // vivapinata-nx (2026-11-12, vivapinata_present_lut): the scan-out with the gamma ramp as a 256 x 256 table
  // (present_lut_ps.hlsl); optional: without it the scan-out is present_ps's.
  s.present_lut_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(present_lut_ps), "present_lut_ps");
  if (s.present_lut_ps) {
    desc.pixelShader = s.present_lut_ps.get();
    s.present_lut_pipeline = s.device->createGraphicsPipeline(desc);
    if (s.present_lut_pipeline)
      s.present_lut_pipeline->setName("renut present (gamma table)");
  }
  return true;
}

// See depth_resolve.hlsli; present_vs draws the fullscreen triangle.
[[gnu::cold]] bool BuildDepthResolvePipelines(VideoState &s) {
  // banjo-nx (2026-10-18): the colour resolves drawn on deko3d (DrawResolveCopy); optional.
  s.resolve_copy_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(resolve_copy_ps), "resolve_copy_ps");
  // Port 752 (renut_ms_resolve_draw, off): the multisampled colour resolves drawn; only with the key.
  if (REXCVAR_QUERY(bool, renut_ms_resolve_draw)) {
    s.resolve_ms_ps[0] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(resolve_ms2_ps), "resolve_ms2_ps");
    s.resolve_ms_ps[1] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(resolve_ms4_ps), "resolve_ms4_ps");
  }
  // Port 1974: eight samples' always (the level can change while the game runs); null: the 2D engine, half of the samples.
  if (IsDeko3D()) {
    s.resolve_ms_ps[2] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(resolve_ms8_ps), "resolve_ms8_ps");
    s.resolve_ms_ps[3] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(resolve_ms8_linear_ps), "resolve_ms8_linear_ps");  // port 1982
  }
  // Port 550 (fnxf_xiii-2): a depth target's stencil from the colour over its EDRAM (renut_edram_stencil); optional.
  s.stencil_from_colour_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(stencil_from_colour_ps), "stencil_from_colour_ps");
  // halo3-nx (2026-11-03): one EDRAM view read through another (SyncColorViewLocked).
  s.view_fp10_encode_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(view_fp10_encode_ps), "view_fp10_encode_ps");
  // asura-nx: the other 32bpp EDRAM view pairs, only with asura_renut_view_sync_32bpp (draw.cpp).
  if (REXCVAR_QUERY(bool, asura_renut_view_sync_32bpp)) {
    s.view_fp10_encode_1x_ps =
        CreateHostShader(s.device.get(), RENUT_HOST_SHADER(view_fp10_encode_1x_ps), "view_fp10_encode_1x_ps");
    s.view_fp10_decode_ps =
        CreateHostShader(s.device.get(), RENUT_HOST_SHADER(view_fp10_decode_ps), "view_fp10_decode_ps");
    s.view_fp10_decode_m0_ps =
        CreateHostShader(s.device.get(), RENUT_HOST_SHADER(view_fp10_decode_m0_ps), "view_fp10_decode_m0_ps");
    // S4ep2-XBLA-nx: the 32_FLOAT pairs too, only with s4ep2_view_sync_32float (draw.cpp).
    if (REXCVAR_QUERY(bool, s4ep2_view_sync_32float))
      s.s4ep2_view_bits_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(s4ep2_view_bits_ps), "s4ep2_view_bits_ps");
  }
  // blur-nx (2026-11-10, port 76; its key 216: blur_renut_sample_grid_resolve): a multisampled view resolved from its
  // sample grid's 1x target. Optional: without it the view's own target is resolved.
  s.sample_grid_resolve_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(sample_grid_resolve_ps), "sample_grid_resolve_ps");
  // blur-nx (2026-11-11, port 76; its key 220: blur_renut_edram_inherit): one EDRAM view written into another (1x /
  // multisampled each side). Optional: without one that form takes nothing.
  s.edram_inherit_ps = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(edram_inherit_ps), "edram_inherit_ps");
  s.edram_inherit_src_ms_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(edram_inherit_src_ms_ps), "edram_inherit_src_ms_ps");
  s.edram_inherit_dst_ms_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(edram_inherit_dst_ms_ps), "edram_inherit_dst_ms_ps");
  s.edram_inherit_ms_ms_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(edram_inherit_ms_ms_ps), "edram_inherit_ms_ms_ps");
  s.depth_resolve_ps[0] =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(depth_resolve_ps), "depth_resolve_ps");
  s.depth_resolve_ps[1] = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(depth_resolve_ms_ps),
                                           "depth_resolve_ms_ps");
  for (uint32_t i = 0; i < 2; ++i) {
    if (!s.depth_resolve_ps[i])
      return false;
    plume::RenderGraphicsPipelineDesc desc;
    desc.pipelineLayout = s.utility_layout.get();
    desc.vertexShader = s.present_vs.get();
    desc.pixelShader = s.depth_resolve_ps[i].get();
    desc.primitiveTopology = plume::RenderPrimitiveTopology::TRIANGLE_LIST;
    desc.cullMode = plume::RenderCullMode::NONE;
    desc.renderTargetCount = 2;
    desc.renderTargetFormat[0] = kDepthResolveFormat;
    desc.renderTargetFormat[1] = kDepthResolveWordsFormat;
    desc.renderTargetBlend[0] = plume::RenderBlendDesc::Copy();
    desc.renderTargetBlend[1] = plume::RenderBlendDesc::Copy();
    desc.depthTargetFormat = plume::RenderFormat::UNKNOWN;
    s.depth_resolve_pipeline[i] = s.device->createGraphicsPipeline(desc);
    if (!s.depth_resolve_pipeline[i]) {
      RGPU_ERROR("Depth resolve pipeline creation failed");
      return false;
    }
    s.depth_resolve_pipeline[i]->setName(i ? "renut depth resolve (msaa)" : "renut depth resolve");
    // banjo-nx (2026-10-19, banjo_renut_depth_words_lazy): the depth only (the words target bound, not written).
    desc.renderTargetBlend[1].renderTargetWriteMask = 0;
    s.depth_resolve_float_pipeline[i] = s.device->createGraphicsPipeline(desc);
    if (s.depth_resolve_float_pipeline[i])
      s.depth_resolve_float_pipeline[i]->setName(i ? "renut depth resolve, depth only (msaa)"
                                                   : "renut depth resolve, depth only");
    // Port 1290 (renut_depth_resolve_ms_float_ps): the multisampled one's float-only shader. Null: the masked pipeline above.
    if (i == 1 && REXCVAR_QUERY(bool, renut_depth_resolve_ms_float_ps)) {
      s.depth_float_ms_ps =
          CreateHostShader(s.device.get(), RENUT_HOST_SHADER(depth_resolve_ms_float_ps), "depth_resolve_ms_float_ps");
      if (s.depth_float_ms_ps) {
        desc.pixelShader = s.depth_float_ms_ps.get();
        s.depth_float_ms_pipeline = s.device->createGraphicsPipeline(desc);
      }
      if (s.depth_float_ms_pipeline)
        s.depth_float_ms_pipeline->setName("renut depth resolve, the float alone (msaa)");
      // Port 1531 (renut_depth_resolve_ms_one_target): that shader with the float target alone. Null: both targets, as before.
      if (s.depth_float_ms_ps && REXCVAR_QUERY(bool, renut_depth_resolve_ms_one_target)) {
        plume::RenderGraphicsPipelineDesc one = desc;
        one.renderTargetCount = 1;
        s.depth_float_ms_only_pipeline = s.device->createGraphicsPipeline(one);
        if (s.depth_float_ms_only_pipeline)
          s.depth_float_ms_only_pipeline->setName("renut depth resolve, the float alone, one target (msaa)");
      }
    }
    // sasrt-nx (2026-11-08, sasrt_gpu_depth_resolve_float_ps): the same pipeline with the float-only shader.
    if (i == 0) {
      s.sasrt_depth_float_ps =
          CreateHostShader(s.device.get(), RENUT_HOST_SHADER(depth_resolve_float_ps), "depth_resolve_float_ps");
      if (s.sasrt_depth_float_ps) {
        desc.pixelShader = s.sasrt_depth_float_ps.get();
        s.sasrt_depth_float_pipeline = s.device->createGraphicsPipeline(desc);
      }
      if (s.sasrt_depth_float_pipeline)
        s.sasrt_depth_float_pipeline->setName("sasrt depth resolve, the float alone");
      // dmc_devil-nx (e3cbf45e, its A/B 261 "single-RT depth resolve float-only framebuffer & lazy words"): the
      // float-only pipeline with one target. The key is the render side's, read by name: off, or not defined in a
      // build without that patch, nothing is made.
      if (s.sasrt_depth_float_ps && REXCVAR_QUERY(bool, dmc_gpu_depth_resolve_float_only_fb)) {
        plume::RenderGraphicsPipelineDesc float_only = desc;
        float_only.renderTargetCount = 1;
        s.sasrt_depth_float_only_pipeline = s.device->createGraphicsPipeline(float_only);
        if (s.sasrt_depth_float_only_pipeline)
          s.sasrt_depth_float_only_pipeline->setName("dmc depth resolve, the float alone, one target");
      }
    }
  }
  return true;
}

// Optional: without geometry shaders rectangle lists stay triangle lists and
// point sprites single pixels.
[[gnu::cold]] void BuildRectangleListShader(VideoState &s) {
  if (!s.device->getCapabilities().geometryShader) {
    RGPU_WARN("No geometry shader support; rectangle lists are drawn as triangle lists and "
              "point sprites as points");
    return;
  }
  s.rectangle_list_gs =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(rectangle_list_gs), "rectangle_list_gs");
  s.point_sprite_gs =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(point_sprite_gs), "point_sprite_gs");
  // ilomilo-nx (2026-11-25, ilomilo_renut_gs_no_clip): see shaders/host/rectangle_list_gs.hlsl.
  if (banjo::renut_gpu::IlomiloGsNoClipOn()) {
    s.rectangle_list_noclip_gs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(rectangle_list_noclip_gs),
                                                  "rectangle_list_noclip_gs");
    s.point_sprite_noclip_gs =
        CreateHostShader(s.device.get(), RENUT_HOST_SHADER(point_sprite_noclip_gs), "point_sprite_noclip_gs");
  }
  // Port 1148 (gracemeria-nx, renut_point_lean_gs): see point_sprite_gs.hlsl; used on deko3d alone (pipeline.cpp).
  if (IsDeko3D() && banjo::renut_gpu::PointLeanGsOn()) {
    s.point_sprite_lean_gs =
        CreateHostShader(s.device.get(), RENUT_HOST_SHADER(point_sprite_lean_gs), "point_sprite_lean_gs");
    if (banjo::renut_gpu::IlomiloGsNoClipOn())
      s.point_sprite_lean_noclip_gs = CreateHostShader(
          s.device.get(), RENUT_HOST_SHADER(point_sprite_lean_noclip_gs), "point_sprite_lean_noclip_gs");
  }
}

// See shaders/host/stream_convert_cs.hlsl.
plume::RenderDescriptorSetBuilder StreamConvertSetBuilder() {
  plume::RenderDescriptorSetBuilder buffers;
  buffers.begin();
  buffers.addReadWriteByteAddressBuffer(0, kStreamConvertBuffers);  // u0, space0
  buffers.end();
  return buffers;
}

// Optional: without it, draws that read memexport results as vertices wait
// for them on the CPU.
[[gnu::cold]] void BuildStreamConvertPipeline(VideoState &s) {
  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  layout.addDescriptorSet(StreamConvertSetBuilder());
  layout.addPushConstant(0, 1, sizeof(StreamConvertPush), plume::RenderShaderStageFlag::COMPUTE);
  layout.end();
  s.stream_convert_layout = layout.create(s.device.get());
  s.stream_convert_cs =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(stream_convert_cs), "stream_convert_cs");
  if (s.stream_convert_layout && s.stream_convert_cs) {
    s.stream_convert_pipeline = s.device->createComputePipeline(plume::RenderComputePipelineDesc(
        s.stream_convert_layout.get(), s.stream_convert_cs.get(), 64, 1, 1));
  }
  if (!s.stream_convert_pipeline) {
    RGPU_WARN("Stream conversion pipeline creation failed; draws reading memexport results as "
              "vertices wait for them");
    return;
  }
  s.stream_convert_pipeline->setName("renut stream convert");
}

// sasrt-nx (2026-11-08, sasrt_gpu_fetch_copy_compute): see shaders/host/fetch_copy_cs.hlsl.
plume::RenderDescriptorSetBuilder FetchCopySetBuilder() {
  plume::RenderDescriptorSetBuilder buffers;
  buffers.begin();
  buffers.addReadWriteByteAddressBuffer(0, kFetchCopyBuffers);  // u0, space0
  buffers.end();
  return buffers;
}

// Optional (deko3d only): without it the fetch data is copied by the copy engine, as before.
[[gnu::cold]] void BuildFetchCopyPipeline(VideoState &s) {
  if (!IsDeko3D())
    return;
  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  layout.addDescriptorSet(FetchCopySetBuilder());
  layout.addPushConstant(0, 1, sizeof(FetchCopyPush), plume::RenderShaderStageFlag::COMPUTE);
  layout.end();
  s.fetch_copy_layout = layout.create(s.device.get());
  s.fetch_copy_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(fetch_copy_cs), "fetch_copy_cs");
  if (s.fetch_copy_layout && s.fetch_copy_cs) {
    s.fetch_copy_pipeline = s.device->createComputePipeline(
        plume::RenderComputePipelineDesc(s.fetch_copy_layout.get(), s.fetch_copy_cs.get(), 64, 1, 1));
  }
  if (!s.fetch_copy_pipeline) {
    RGPU_WARN("[sasrt] fetch copy pipeline creation failed: the copy engine copies the fetch data (as before)");
    return;
  }
  s.fetch_copy_pipeline->setName("sasrt fetch copy");
}

// Port 1187 (mf2_nx, renut_gpu_untile): see shaders/host/guest_untile_cs.hlsl.
plume::RenderDescriptorSetBuilder GuestUntileSetBuilder() {
  plume::RenderDescriptorSetBuilder buffers;
  buffers.begin();
  buffers.addReadWriteByteAddressBuffer(0, 2);  // u0, space0
  buffers.end();
  return buffers;
}

// Only with the key on, deko3d only: without it the CPU untiles, as before.
[[gnu::cold]] void BuildGuestUntilePipeline(VideoState &s) {
  if (!IsDeko3D() || !GpuUntileKeyOn())
    return;
  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  layout.addDescriptorSet(GuestUntileSetBuilder());
  layout.addPushConstant(0, 1, sizeof(GuestUntilePush), plume::RenderShaderStageFlag::COMPUTE);
  layout.end();
  s.guest_untile_layout = layout.create(s.device.get());
  s.guest_untile_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(guest_untile_cs), "guest_untile_cs");
  if (s.guest_untile_layout && s.guest_untile_cs) {
    s.guest_untile_pipeline = s.device->createComputePipeline(
        plume::RenderComputePipelineDesc(s.guest_untile_layout.get(), s.guest_untile_cs.get(), 8, 8, 1));
  }
  if (!s.guest_untile_pipeline) {
    RGPU_WARN("[untile] renut_gpu_untile: pipeline creation failed: the CPU untiles (as before)");
    return;
  }
  s.guest_untile_pipeline->setName("renut guest untile");
}

// See shaders/host/target_readback_cs.hlsl.
plume::RenderDescriptorSetBuilder TargetReadbackSetBuilder() {
  plume::RenderDescriptorSetBuilder buffers;
  buffers.begin();
  buffers.addReadWriteByteAddressBuffer(0, 1);  // u0, space1
  buffers.end();
  return buffers;
}

// ssasr-nx (2026-12-01, the present work, ssasr_present_compute): present_lut_cs's layout (the bindless table, the gamma
// table's words, a push block; the swapchain image is image binding 0, a storage descriptor in the bindless table:
// plume::Deko3DBindComputeImage), pipeline and table sets.
#if defined(PLUME_DEKO3D)
plume::RenderDescriptorSetBuilder PresentCsTableSetBuilder() {
  plume::RenderDescriptorSetBuilder b;
  b.begin();
  b.addReadWriteByteAddressBuffer(0, 1);  // u0, space1
  b.end();
  return b;
}
#endif
[[gnu::cold]] void BuildPresentComputePipeline(VideoState &s) {
#if defined(PLUME_DEKO3D)
  if (!IsDeko3D() || !SsasrPresentComputeOn())
    return;
  plume::RenderDescriptorSetBuilder textures;
  textures.begin();
  textures.addTexture(0, kTextureDescriptorCount);
  textures.end(true, kTextureDescriptorCount);
  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  layout.addDescriptorSet(textures);                    // set 0 -> t0, space0
  layout.addDescriptorSet(PresentCsTableSetBuilder());  // set 1 -> u0, space1
  layout.addPushConstant(0, 3, 32, plume::RenderShaderStageFlag::COMPUTE);  // b0, space3
  layout.end();
  s.present_cs_layout = layout.create(s.device.get());
  s.present_lut_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(present_lut_cs), "present_lut_cs");
  if (s.present_cs_layout && s.present_lut_cs)
    s.present_cs_pipeline = s.device->createComputePipeline(
        plume::RenderComputePipelineDesc(s.present_cs_layout.get(), s.present_lut_cs.get(), 16, 16, 1));
  for (uint32_t k = 0; k < kFramesInFlight && s.present_cs_pipeline; ++k) {
    s.present_cs_table[k] = s.device->createBuffer(plume::RenderBufferDesc::UploadBuffer(256 * 4));
    s.present_cs_table_set[k] = s.present_cs_table[k] ? PresentCsTableSetBuilder().create(s.device.get()) : nullptr;
    if (!s.present_cs_table_set[k]) {
      s.present_cs_pipeline.reset();
      break;
    }
    s.present_cs_table_set[k]->setBuffer(0, s.present_cs_table[k].get());
    s.present_cs_table_version[k] = 0;
  }
  if (s.present_cs_pipeline)
    s.present_cs_pipeline->setName("ssasr compute scan-out");
  else
    RGPU_WARN("[ssasr] compute scan-out pipeline creation failed: the scan-out draws as before");
#else
  (void)s;
#endif
}

// Optional: without it, render targets the game reads back on the CPU (photo
// mode's photos, guest/photo_capture.cpp) are not read back.
[[gnu::cold]] void BuildTargetReadbackPipeline(VideoState &s) {
  plume::RenderDescriptorSetBuilder textures;  // the bindless table, as BuildUtilityLayout's
  textures.begin();
  textures.addTexture(0, kTextureDescriptorCount);
  textures.end(true, kTextureDescriptorCount);

  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  layout.addDescriptorSet(textures);                    // set 0 -> t0, space0
  layout.addDescriptorSet(TargetReadbackSetBuilder());  // set 1 -> u0, space1
  layout.addPushConstant(0, 2, sizeof(TargetReadbackPush),
                         plume::RenderShaderStageFlag::COMPUTE);  // b0, space2
  layout.end();
  s.target_readback_layout = layout.create(s.device.get());
  s.target_readback_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(target_readback_cs),
                                          "target_readback_cs");
  if (s.target_readback_layout && s.target_readback_cs) {
    s.target_readback_pipeline = s.device->createComputePipeline(plume::RenderComputePipelineDesc(
        s.target_readback_layout.get(), s.target_readback_cs.get(), 8, 8, 1));
  }
#if defined(NFSMW_MOTOR_BASE)
  // nfsmw-nx (2026-12-09, nfsmw_tapados): the depth reduction, in the same layout (its push is the same eight words).
  s.depth_reduce_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(depth_reduce_cs), "depth_reduce_cs");
  if (s.target_readback_layout && s.depth_reduce_cs) {
    s.depth_reduce_pipeline = s.device->createComputePipeline(plume::RenderComputePipelineDesc(
        s.target_readback_layout.get(), s.depth_reduce_cs.get(), 8, 8, 1));
    if (s.depth_reduce_pipeline)
      s.depth_reduce_pipeline->setName("nfsmw depth reduce");
  }
#endif
  if (!s.target_readback_pipeline) {
    RGPU_WARN("Render target readback pipeline creation failed; photos stay black");
    return;
  }
  s.target_readback_pipeline->setName("renut target readback");
  // sasrt-nx (2026-11-08, sasrt_gpu_texel_readback_compute; deko3d only): the 1x1 float readback in the same layout.
  if (IsDeko3D()) {
    s.texel_readback_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(texel_readback_cs), "texel_readback_cs");
    if (s.texel_readback_cs)
      s.texel_readback_pipeline = s.device->createComputePipeline(plume::RenderComputePipelineDesc(
          s.target_readback_layout.get(), s.texel_readback_cs.get(), 1, 1, 1));
    if (s.texel_readback_pipeline)
      s.texel_readback_pipeline->setName("sasrt texel readback");
    else
      RGPU_WARN("[sasrt] texel readback pipeline creation failed: the copy engine reads the 1x1 resolves back (as before)");
    // ssasr-nx (2026-12-01): the GPU's reciprocals of 1 .. 16384, made once (render/draw.cpp RequestRcpTableLocked).
    s.rcp_table_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(rcp_table_cs), "rcp_table_cs");
    if (s.rcp_table_cs)
      s.rcp_table_pipeline = s.device->createComputePipeline(plume::RenderComputePipelineDesc(
          s.target_readback_layout.get(), s.rcp_table_cs.get(), 64, 1, 1));
    if (s.rcp_table_pipeline)
      s.rcp_table_pipeline->setName("ssasr reciprocal table");
    else
      RGPU_WARN("[ssasr] reciprocal table pipeline creation failed: the texel steps divide as before (pass rcptab off)");
    // ssasr-nx (2026-12-01, the second set): the reciprocals of every significand, for plume::Deko3DGpuRcp.
    s.rcp_mantissa_cs = CreateHostShader(s.device.get(), RENUT_HOST_SHADER(rcp_mantissa_cs), "rcp_mantissa_cs");
    if (s.rcp_mantissa_cs)
      s.rcp_mantissa_pipeline = s.device->createComputePipeline(plume::RenderComputePipelineDesc(
          s.target_readback_layout.get(), s.rcp_mantissa_cs.get(), 256, 1, 1));
    if (s.rcp_mantissa_pipeline)
      s.rcp_mantissa_pipeline->setName("ssasr reciprocal model");
    BuildPresentComputePipeline(s);  // ssasr-nx (2026-12-01)
  }
}

} // namespace

namespace detail {

std::unique_ptr<plume::RenderDescriptorSet> CreateStreamConvertSet(VideoState &s) {
  return StreamConvertSetBuilder().create(s.device.get());
}

std::unique_ptr<plume::RenderDescriptorSet> CreateFetchCopySet(VideoState &s) {
  return FetchCopySetBuilder().create(s.device.get());
}

std::unique_ptr<plume::RenderDescriptorSet> CreateGuestUntileSet(VideoState &s) {  // port 1187
  return GuestUntileSetBuilder().create(s.device.get());
}

std::unique_ptr<plume::RenderDescriptorSet> CreateTargetReadbackSet(VideoState &s) {
  return TargetReadbackSetBuilder().create(s.device.get());
}

} // namespace detail

namespace detail {

[[gnu::cold]] bool BuildSwapChainTargets(VideoState &s) {
  s.swap_framebuffers.clear();
  s.present_semaphores.clear();
  const uint32_t count = s.swap_chain->getTextureCount();
  for (uint32_t i = 0; i < count; ++i) {
    const plume::RenderTexture *texture = s.swap_chain->getTexture(i);
    plume::RenderFramebufferDesc desc(&texture, 1);
    auto framebuffer = s.device->createFramebuffer(desc);
    if (!framebuffer) {
      RGPU_ERROR("Swapchain framebuffer {} creation failed", i);
      s.swap_framebuffers.clear();
      return false;
    }
    s.swap_framebuffers.push_back(std::move(framebuffer));
    s.present_semaphores.push_back(s.device->createCommandSemaphore());
  }
  // ssasr-nx (2026-12-01, ssasr_present_compute): the images' storage descriptors written again at their first compute
  // scan-out (backend/present.cpp; a build follows a wait for the GPU, so no frame in flight reads the old ones).
  s.present_cs_image_written.assign(s.present_cs_image_written.size(), false);
  return count != 0;
}

namespace {
// banjo-nx (2026-11-21, batch 2): WaitSlotLocked waited for the slot's submitted frame (DrainSlot's RetiredFreeScope).
bool g_slot_played[kFramesInFlight] = {};
}  // namespace

// Port 1443: DrainSlot's two parts for the frames that gave something back, out of the frame's straight way.
[[gnu::noinline]] static void PoolRetired(VideoState &s, uint32_t slot) {
  constexpr uint64_t kTexturePoolBytes = 96ull << 20;
  constexpr size_t kTexturePoolCount = 48;
  for (VideoState::PooledTexture &p : s.retired_pool[slot]) {
    s.texture_pool_bytes += p.bytes;
    s.texture_pool.push_back(std::move(p));
  }
  s.retired_pool[slot].clear();
  size_t drop = 0;
  while (drop < s.texture_pool.size() &&
         (s.texture_pool_bytes > kTexturePoolBytes || s.texture_pool.size() - drop > kTexturePoolCount)) {
    s.texture_pool_bytes -= s.texture_pool[drop].bytes;
    ++drop;
  }
  if (drop) {
    s.texture_pool.erase(s.texture_pool.begin(), s.texture_pool.begin() + ptrdiff_t(drop));
    s.texture_pool_dropped.fetch_add(drop, std::memory_order_relaxed);
  }
  s.texture_pool_kept.store(s.texture_pool.size(), std::memory_order_relaxed);
  s.texture_pool_kept_bytes.store(s.texture_pool_bytes, std::memory_order_relaxed);
}
[[gnu::noinline]] static void ClearRetiredSlots(VideoState &s, uint32_t slot) {
  for (uint32_t index : s.retired_texture_slots[slot]) {
    if (index >= kFirstDynamicTextureSlot && index < kTextureDescriptorCount) {
      if (S4SlotTableOn()) [[unlikely]]
        g_s4_slot_textures[index] = nullptr;  // S4ep2-XBLA-nx: the frame captures' table
      // banjo-nx: banjo_renut_diag_poison_slots points it at magenta instead.
      const bool poison = s.poison_texture != nullptr;
      s.texture_set->setTexture(index, poison ? s.poison_texture.get() : s.null_texture.get(),
                                plume::RenderTextureLayout::SHADER_READ,
                                poison ? s.poison_texture_view.get() : s.null_texture_view.get());
      NoteTextureSlotDims(s, index, poison ? s.poison_texture.get() : s.null_texture.get(),
                          poison ? s.poison_texture_view.get() : s.null_texture_view.get());  // ssasr-nx
      if (s.texture_slot_used[index] && s.texture_slots_in_use)
        --s.texture_slots_in_use;
      s.texture_slot_used[index] = false;
    }
  }
  s.retired_texture_slots[slot].clear();
}

void DrainSlot(VideoState &s, uint32_t slot) {
  // banjo-nx (2026-11-21, batch 2, banjo_deko3d_stage_retired_free): see WaitSlotLocked.
  const banjo::renut_gpu::record::RetiredFreeScope retired_free(g_slot_played[slot]);
  g_slot_played[slot] = false;
  s.retired_framebuffers[slot].clear();
  s.retired_views[slot].clear();
  s.retired_textures[slot].clear();
  // blur-nx (2026-11-17, audit #4, blur_renut_texture_pool): the slot's frame is done with its given-back images: into
  // the pool (after the views above, which name them), the oldest dropped past kTexturePoolBytes or kTexturePoolCount.
  if (!s.retired_pool[slot].empty())
    PoolRetired(s, slot);
  s.retired_buffers[slot].clear();
  s.retired_sets[slot].clear();
  ReleaseCacheCopiesLocked(slot);
  GpuUntileSlotDoneLocked(slot);  // port 1187
  s.exported_streams_used[slot] = 0;
  s.gpu_fetch_data_used[slot] = 0;
  s.memexport_scratch_used[slot] = 0;
  if (!s.retired_texture_slots[slot].empty())
    ClearRetiredSlots(s, slot);
  s.uploads[slot].Reset();
}

// ---------------------------------------------------------------------------
// banjo-nx (2026-10-19): the ring cleaner (render-thread proposal 23) and the kick submits (input latency)
// ---------------------------------------------------------------------------
// The upload ring is CPU-cached memory: what the CPU wrote is cleaned to memory before the GPU reads it
// (UploadRing::Publish at a submit). At each kick, once the kick's fills are written, the ranges written since the last
// hand-off go to a thread on the background core (a clean by address reaches the line in any core's cache); a submit
// waits for the ranges its lists use, and takes over any the thread has not started (so a busy background core never
// holds the render thread up). Nothing writes a range after it is handed off: the ring only grows, and the fills of a
// kick are written before its hand-off.
// The kick submits: the list recorded up to a kick ends there (once it holds kKickSubmitDraws draws, at most
// kKickLists times a frame) and goes to the GPU at the next kick (its ranges are cleaned by then), or at the present,
// before the frame's last list; the GPU runs the commands in the order they were recorded either way.
namespace {

constexpr uint32_t kKickSubmitDraws = 200;
constexpr uint32_t kKickListsAFrame = 3;
// banjo-nx (2026-10-20, banjo_deko3d_eager_kicks): smaller lists, more of them, each submitted at its own kick.
constexpr uint32_t kEagerKickDraws = 100;
static_assert(kKickListsAFrame <= VideoState::kKickLists);
// Port 164 (from fnxf_xiii, its note of 2026-11-05; banjo_deko3d_progressive_submit): the piece was 200 draws, at most
// 3 a frame; fnxf_xiii's gameplay frame had ~195 (up to ~400), so a frame almost never split and the GPU started it
// only at the present (submit -> GPU done 17-18 of its 19 ms; a late Swap or a render-thread spike then missed the
// refresh). Now a quarter of the previous frame's draws (40 at least), up to kKickLists pieces: the GPU works on the
// frame while the game and the render thread still make the rest.
constexpr uint32_t kPiecesAFrame = 4;
constexpr uint32_t kPieceMinDraws = 40;
uint32_t PieceDraws(const VideoState &s) {
  return std::max(kPieceMinDraws, s.last_frame_draws / kPiecesAFrame);
}

// pgr4-nx (2026-12-08): see RingCleaner::Clean.
// Off by default: console e49 +0.7 % a draw and -0.4 fps (73 cycles), no gain.
REXCVAR_DEFINE_BOOL(renut_upload_clean_evict, false, "Renut",
                    "Renut's renderer, the Switch: the upload ring's published ranges cleaned and dropped from the CPU "
                    "caches (dc civac) instead of cleaned and kept (dc cvac), leaving the shared L2 to the render "
                    "thread. The same bytes for the GPU. In-run A/B 521")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool UploadCleanEvictOn() {
  static constinit std::atomic<int8_t> on{0};  // port 1443: no guard (LatchedSwitch), here and below
  return LatchedSwitch(on, [] { return REXCVAR_GET(renut_upload_clean_evict); }) && banjo::renut_gpu::g_ab_off_plain != 521;
}
class RingCleaner {
public:
  // Port 1657 (host code round 2, 2026-12-27; in-run A/B 1156): what a kick hands over: a few KB of ranges (1.4 KB a hand-off in a small
  // scene: 22 lines, half a microsecond) are cleaned here at once. Handed to the thread they cost two locks and the system call that
  // wakes it here, and there a thread switch each way for those lines. Only with nothing handed over before that is not done:
  // a range waits for the work before it, and the ticket 0 says that there is nothing to wait for.
  static constexpr uint64_t kCleanHere = 4096;  // (and kLeftAtKick, below)
  uint64_t HandOver(const std::vector<UploadRing::Range> &ranges) {
    if (jobs_.load(std::memory_order_acquire) == 0 && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 1156) [[likely]] {
      uint64_t bytes = 0;
      for (const UploadRing::Range &r : ranges)
        bytes += r.end - r.begin;
      if (bytes <= kCleanHere) {
        for (const UploadRing::Range &r : ranges) {
          Clean(r);
          banjo::renut_gpu::CountKickSubmit(3);
        }
        return 0;
      }
    }
    return Enqueue(ranges);
  }
  // The ranges, cleaned in order; the ticket that Wait takes for them.
  uint64_t Enqueue(const std::vector<UploadRing::Range> &ranges) {
    if (ranges.empty()) {
      // renut-ultimate (audit, 2026-12-15): work handed over and not done yet is waited for even with no range after it.
      // Port 1657: and so are the ranges: a kick that ends no list drops its ticket, and a list ended at a later one behind which
      // nothing was written went to the GPU without a look at them.
      std::lock_guard lock(mutex_);
      return jobs_.load(std::memory_order_relaxed) ? last_ticket_ : 0;
    }
    std::unique_lock lock(mutex_);
    Start();
    AddJobsLocked(int32_t(ranges.size()));
    for (const UploadRing::Range &r : ranges)
      queue_.push_back({r, ++last_ticket_, 0, work_issued_});
    const uint64_t ticket = last_ticket_;
    LetGoAndWake(lock);
    return ticket;
  }

  // pgr3-nx (2026-12-02, the per-draw batch's #119, pgr3_fills_off_thread): work queued with the ranges (the kick's
  // vertex conversions, which write upload memory): run by the cleaner thread, or by a Wait that takes it, in queue
  // order; a range queued after it is cleaned only once every work queued before the range is done (whoever runs
  // either). Returns the work's number (from 1, the render thread's NoteDeferredReads), whose completion is reported to
  // the render thread in order (DeferredReadsDone).
  uint64_t EnqueueWork(std::function<void()> &&work) {
    std::unique_lock lock(mutex_);
    Start();
    AddJobsLocked(1);
    const uint64_t seq = ++work_issued_;
    queue_.push_back({UploadRing::Range{}, ++last_ticket_, seq, work_issued_ - 1});
    works_.push_back(std::move(work));
    last_work_ticket_ = last_ticket_;
    if (kick_ && idle_) {
      wake_left_ = true;
      return seq;
    }
    LetGoAndWake(lock);
    return seq;
  }

  // tabletennis-nx (2026-12-29, tt_kick_one_wake): a kick hands over its work, and microseconds later the ranges. As the kernel signals a
  // sleeping thread it gives it the lock, so the second hand-over waited for that thread to come up and let go (47 us a kick, on the
  // thread that draws). Now the ranges' hand-over wakes it for both, or the kick's end when no range came. Nobody waits for
  // the thread itself: who waits for a job takes it from the queue. Both called under State().mutex, as the hand-overs are.
  void KickBegins() { kick_ = true; }
  void KickEnds() {
    kick_ = false;
    if (!wake_left_) [[likely]]
      return;
    std::unique_lock lock(mutex_);
    LetGoAndWake(lock);
  }

  // renut-ultimate (audit, 2026-12-15): every work handed over so far is done (video.h, WaitBackgroundReads).
  void WaitWork() {
    uint64_t ticket;
    {
      std::lock_guard lock(mutex_);
      if (work_done_ >= work_issued_)
        return;
      ticket = last_work_ticket_;
    }
    Wait(ticket);
  }

  // Every range up to 'ticket' (all of them for UINT64_MAX) is clean: those not started are cleaned here, and one the
  // thread is cleaning is waited for. (Tickets are in order: a range up to 'ticket' is queued, being cleaned, or done.)
  // pgr3-nx (#119): work up to 'ticket' is done too (taken here, or waited for).
  // renut-ultimate (audit, 2026-12-15): two threads may wait at once (the render thread and the command stage): a job one
  // of them took is in neither the queue nor working_, and the other went on before it was done (a range not clean yet,
  // or now vertices not converted yet, at its submit). taken_ holds those jobs' tickets, and they are waited for too.
  void Wait(uint64_t ticket) {
    // Port 1657: everything handed over so far is done (what the ticket stands for was counted before the ticket was given): no lock.
    if (!ticket || jobs_.load(std::memory_order_acquire) == 0) [[likely]]
      return;
    std::unique_lock lock(mutex_);
    if (ticket == UINT64_MAX)
      ticket = last_ticket_;
    for (;;) {
      while (!queue_.empty() && queue_.front().ticket <= ticket) {
        const Job job = queue_.Take();
        Taken mine{job.ticket, taken_};
        taken_ = &mine;
        RunJobLocked(job, lock, 2);
        Taken **at = &taken_;
        while (*at != &mine)
          at = &(*at)->next;
        *at = mine.next;
        AddJobsLocked(-1);
        if (waiters_)
          done_cv_.notify_all();
      }
      if (!BusyLocked(ticket))
        return;
      // sasrt-nx (2026-11-11, port 80, sasrt_ring_cleaner_take_over): the range in progress cleaned here too; every range
      // up to 'ticket' is then clean (the queue's were taken above; a later job of the thread has a later ticket).
      // pgr3-nx (#119): not work, and not a range still waiting for work queued before it.
      static constinit std::atomic<int8_t> take_over{0};
      if (working_ != 0 && working_ <= ticket && !working_is_work_ && working_after_work_ <= work_done_ &&
          !TakenLocked(ticket) && LatchedSwitch(take_over, [] { return REXCVAR_GET(sasrt_ring_cleaner_take_over); })) {
        const UploadRing::Range r = working_range_;
        lock.unlock();
        Clean(r);
        banjo::renut_gpu::CountKickSubmit(2);
        return;
      }
      render_thread::WaitScope wait("renderer: a kick's submit");
      ++waiters_;
      done_cv_.wait(lock, [&] { return !BusyLocked(ticket); });
      --waiters_;
    }
  }

private:
  // Port 1443 (idea 6438): a wake is a system call on the Switch whether or not somebody waits. The thread sleeps only with
  // idle_ set, and those who wait for a job's end are counted in waiters_, both under mutex_: with neither, nobody to wake.
  // Port 1659 (host code round 2, 2026-12-27; seen in mf2_nx's cleaner): the lock let go before the signal. A thread signalled while the lock is
  // held cannot have it: the kernel notes it in the lock's word as waiting, and letting go becomes a second system call, on the
  // thread that draws. The job is in the queue before the lock is let go, and the sleeper looks at the queue under it, so it sees the job
  // whenever the signal comes; who signals takes idle_ back, so that a second hand-over before the thread is up signals nobody.
  void LetGoAndWake(std::unique_lock<std::mutex> &lock) {
    const bool wake = idle_;
    idle_ = false;
    wake_left_ = false;
    lock.unlock();
    if (wake)
      cv_.notify_one();
  }
  // Port 1657: the jobs handed over and not done, written under mutex_ alone; who reads 0 without it sees what the jobs did.
  void AddJobsLocked(int32_t n) {
    jobs_.store(jobs_.load(std::memory_order_relaxed) + uint32_t(n), std::memory_order_release);
  }

  struct Job {
    UploadRing::Range range;
    uint64_t ticket;
    uint64_t work_seq;    // pgr3-nx (#119): work instead of a range (the next of works_): its number; 0: a range
    uint64_t after_work;  // the work queued before this job: done before it runs
  };

  // Port 1443 (idea 6459): a job a waiting thread runs now, on that thread's own stack while it runs it (it was a vector of
  // tickets: a heap block, and a find, a test and an erase written out for long lists where one or two threads wait).
  struct Taken {
    uint64_t ticket;
    Taken *next;
  };
  // Whether a waiting thread runs a job up to 'ticket' it took (taken_), and whether anyone runs one.
  bool TakenLocked(uint64_t ticket) const {
    for (const Taken *t = taken_; t; t = t->next) {
      if (t->ticket <= ticket)
        return true;
    }
    return false;
  }
  bool BusyLocked(uint64_t ticket) const { return (working_ != 0 && working_ <= ticket) || TakenLocked(ticket); }

  // pgr3-nx (#119): a job taken from the queue, run with mutex_ held at entry and exit ('counter': CountKickSubmit's).
  void RunJobLocked(const Job &job, std::unique_lock<std::mutex> &lock, int counter) {
    if (job.work_seq) {
      RunWorkLocked(job, lock);
      return;
    }
    if (job.after_work > work_done_) [[unlikely]]
      AwaitWorkLocked(job.after_work, lock);
    mutex_.unlock();  // (the mutex itself: 'lock' holds it at entry and at exit, and asked that at each step)
    Clean(job.range);
    banjo::renut_gpu::CountKickSubmit(counter);
    mutex_.lock();
  }

  // Port 1443: once for both callers (it stood in the thread's loop and in Wait). The function leaves works_ before the lock is
  // first let go: the jobs are taken in order under the lock, so it is this job's.
  [[gnu::noinline]] void RunWorkLocked(const Job &job, std::unique_lock<std::mutex> &lock) {
    const std::function<void()> work = works_.Take();
    if (job.after_work > work_done_)
      AwaitWorkLocked(job.after_work, lock);
    lock.unlock();
    work();
    lock.lock();
    if (work_finished_.empty() && job.work_seq == work_done_ + 1) [[likely]] {
      ++work_done_;  // port 1443: done in order, the usual: no node made to be taken out again
    } else {
      work_finished_.insert(job.work_seq);
      while (!work_finished_.empty() && *work_finished_.begin() == work_done_ + 1) {
        work_finished_.erase(work_finished_.begin());
        ++work_done_;
      }
    }
    const uint64_t done = work_done_;
    if (waiters_)
      done_cv_.notify_all();
    lock.unlock();
    render_thread::DeferredReadsDone(done);
    lock.lock();
  }
  [[gnu::cold, gnu::noinline]] void AwaitWorkLocked(uint64_t after_work, std::unique_lock<std::mutex> &lock) {
    render_thread::WaitScope wait("renderer: a kick's work");  // (counted only on the render thread)
    ++waiters_;
    done_cv_.wait(lock, [&] { return work_done_ >= after_work; });
    --waiters_;
  }

  static void Clean(const UploadRing::Range &r) {
#if defined(__aarch64__)
    // pgr4-nx (2026-12-08, the 16.5 ms goal; renut_upload_clean_evict, A/B 521): the published upload lines cleaned and
    // dropped from the caches (dc civac) rather than cleaned and kept (dc cvac, CPU proposal 14, so that the ring's
    // next pass would find them): ~3.3 MB of uploads a frame in PGR4's race, more than the cores' shared 2 MB L2, so a
    // kept line is gone before the next pass writes it, and meanwhile holds L2 room the render thread's lines need
    // (A/B 518 found the render thread slowed by what shares the L2). The GPU reads the same bytes from memory.
    if (UploadCleanEvictOn()) {
      if (auto *cpu = static_cast<uint8_t *>(r.buffer->map(0, nullptr))) {
        const uintptr_t end = uintptr_t(cpu + r.end);
        for (uintptr_t p = uintptr_t(cpu + r.begin) & ~uintptr_t(63); p < end; p += 64)
          asm volatile("dc civac, %0" ::"r"(p) : "memory");
        asm volatile("dsb ish" ::: "memory");
        return;
      }
    }
#endif
    const plume::RenderRange range(r.begin, r.end);
    r.buffer->unmap(0, &range);  // plume: cleans the range of a persistently mapped buffer
  }

  void Start() {
    if (started_)
      return;
    started_ = true;
    banjo::renut_gpu::StartLongLivedThread(
        [] { Instance().Run(); }, 64 * 1024);
  }

  void Run() {
    banjo::renut_gpu::OnBackgroundThreadStart("ring cleaner");
    // blur-nx (2026-11-18, the Renut host batch's #11, blur_renut_ring_cleaner_priority / A/B 233): above the game
    // threads on the background core, so that the ranges are clean before a submit needs them (the race: the render
    // thread cleaned 835 of 1,946 ranges a 10 s itself, the cleaner behind the game threads there). Set again when the
    // A/B half changes it.
    // Port 1443 (idea 6462): asked again only when the A/B half is another one (the key and its value are init-only).
    int priority = ::renut::gpu::host_batch::BackgroundPriority(), half = 0;
    const auto follow = [&priority, &half] {
      half = banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed);  // (the word On asks)
      const int want = ::renut::gpu::host_batch::On(::renut::gpu::host_batch::kCleanerPriority)
                           ? ::renut::gpu::host_batch::CleanerPriority()
                           : ::renut::gpu::host_batch::BackgroundPriority();
      if (want != priority) {
        ::renut::gpu::host_batch::SetThisThreadPriority(want);
        priority = want;
      }
    };
    follow();
    std::unique_lock lock(mutex_);
    for (;;) {
      while (queue_.empty()) {
        idle_ = true;
        cv_.wait(lock);
        idle_ = false;
      }
      if (banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != half) [[unlikely]]
        follow();
      const Job job = queue_.Take();
      working_ = job.ticket;
      working_range_ = job.range;  // port 80: a waiting submit may clean it too (sasrt_ring_cleaner_take_over)
      working_is_work_ = job.work_seq != 0;  // pgr3-nx (#119)
      working_after_work_ = job.after_work;
      RunJobLocked(job, lock, 1);
      working_ = 0;
      AddJobsLocked(-1);
      if (waiters_)
        done_cv_.notify_all();
    }
  }

public:
  static RingCleaner &Instance() {  // (port 1443: a load and a test; the guard and the maker stood in each caller)
    RingCleaner *const made = made_.load(std::memory_order_acquire);
    return made ? *made : Make();
  }

private:
  static constinit inline std::atomic<RingCleaner *> made_{nullptr};
  [[gnu::cold, gnu::noinline]] static RingCleaner &Make() {
    // Port 1443: never destroyed (its thread, detached, still waits in it). In the program's own memory, as the static object was.
    alignas(RingCleaner) static unsigned char room[sizeof(RingCleaner)];
    static RingCleaner &cleaner = *new (room) RingCleaner;
    made_.store(&cleaner, std::memory_order_release);
    return cleaner;
  }

  std::mutex mutex_;
  std::condition_variable cv_, done_cv_;
  bool idle_ = false;  // the thread sleeps in cv_ (LetGoAndWake)
  bool kick_ = false, wake_left_ = false;  // between KickBegins and KickEnds; work was queued then with the thread asleep, and it was not woken
  JobRing<Job> queue_;
  JobRing<std::function<void()>> works_;  // the functions of the queue's work, in its order
  std::atomic<uint32_t> jobs_{0};         // port 1657: in the queue, being done by the thread, or taken by who waits
  uint64_t last_ticket_ = 0, working_ = 0;  // working_: the ticket of the range being cleaned, 0 for none
  UploadRing::Range working_range_{};        // port 80: the range being cleaned (valid while working_ != 0)
  bool started_ = false;
  // pgr3-nx (#119): work numbered from 1; done: every number up to work_done_ (work_finished_: done out of order).
  std::set<uint64_t> work_finished_;
  uint64_t work_issued_ = 0, work_done_ = 0, working_after_work_ = 0;
  uint64_t last_work_ticket_ = 0;  // the ticket of the work handed over last
  bool working_is_work_ = false;
  Taken *taken_ = nullptr;       // the jobs waiting threads run now (Wait)
  uint32_t waiters_ = 0;         // the threads in done_cv_
};

bool UseRingCleaner() {
  return IsDeko3D() && banjo::renut_gpu::RingCleanerOn();
}

// banjo-nx (2026-11-21, item 5): the frame's end and submit made by the command stage (StageSubmitCall, in stream order),
// when its list is the stage's and the ring cleaner takes the ranges (no latency trim: its fence copies follow the
// render thread's submit). g_stage_submit[slot]: the StageCall of the slot's last such submit (WaitSlotLocked waits for
// it before the slot's fence).
uint64_t g_stage_submit[kFramesInFlight] = {};
bool StageSubmitOn(VideoState &s) {
#if defined(PLUME_DEKO3D)
  static constinit std::atomic<int8_t> on{0};
  return LatchedSwitch(on, [] { return REXCVAR_GET(banjo_deko3d_stage_submit); }) &&
         banjo::renut_gpu::record::IsProxy(s.command_list) && UseRingCleaner() &&
         !banjo::renut_gpu::LatencyTrimOn() && banjo::renut_gpu::g_ab_off_plain != 183;
#else
  (void)s;
  return false;
#endif
}
struct StageSubmitArgs {
  plume::RenderCommandQueue *queue;
  const plume::RenderCommandList *lists[2];
  uint32_t count;
  plume::RenderCommandSemaphore *wait, *signal;
  plume::RenderCommandFence *fence;
  uint64_t ticket;  // the ring cleaner's, for the frame's ranges
  uint64_t copy_ticket;  // pgr4-nx (A/B 526): the kick copier's, for the frame's last fetch copies
};
void StageSubmitCall(const void *a) {
  StageSubmitArgs args;
  std::memcpy(&args, a, sizeof(args));
  RingCleaner::Instance().Wait(args.ticket);
  render_thread::KickCopiesWait(args.copy_ticket);  // pgr4-nx (A/B 526): made and cleaned before the GPU reads them
  const_cast<plume::RenderCommandList *>(args.lists[args.count - 1])->end();
  plume::RenderCommandSemaphore *waits[] = {args.wait};
  plume::RenderCommandSemaphore *signals[] = {args.signal};
  args.queue->executeCommandLists(args.lists, args.count, args.wait ? waits : nullptr, args.wait ? 1 : 0,
                                  args.signal ? signals : nullptr, args.signal ? 1 : 0, args.fence);
  stage_ahead::NextFrame();  // port 1564: once a frame, on the stage's thread
}

// pgr4-nx (2026-12-05, the user's 24 h render-thread task; banjo_deko3d_stage_kick_submit, A/B 253): an eager kick's list
// (banjo_deko3d_eager_kicks: every list at its own kick) ended and submitted by the command stage, as the frame's last
// list is (StageSubmitCall): the render thread drained the stage at each kick to end the list itself, waiting for the
// worker to play what it had recorded (the 10 s report: ~630 ms of waits in ~840 drains, about 1.9 ms a frame of the
// render thread, in WaitScope so not in its busy time, but on the frame's path). The call is recorded after the list's
// last command and handed over with them (a chunk takes the list open when it is handed over: Publish), so the
// worker ends the list once it has played all of it, after the ring cleaner has its ranges, and submits it; the render
// thread goes on into the next list at once. No fence: with no latency trim (StageSubmitOn's condition) nothing reads
// the kick fences. A submit the render thread makes itself drains the stage first (SubmitAndWaitLocked, the present),
// so the queue is never used from both at once; WaitSlotLocked's wait for the frame's staged submit covers the kick
// submits recorded before it.
REXCVAR_DEFINE_BOOL(banjo_deko3d_stage_kick_submit, true, "Renut",
                    "Renut's renderer (deko3d, with the command stage's submit on): an eager kick's command list is "
                    "ended and submitted by the command stage after its last command, as the frame's last list is, "
                    "instead of the render thread waiting for the stage to drain at each kick")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr4-nx (2026-12-05): the StageCall of the last kick handed to the stage (0: none since the last wait). The render
// thread's own queue operations wait for it first (WaitStagedKicksLocked): a deko3d queue is one thread's at a time.
// Without it the swap chain's acquire at the present ran on the render thread while the worker submitted the
// frame's kick lists: a GPU fault in the menus once, and once nvservices itself went down (the console off the
// network), both within the first hour of 472.
uint64_t g_last_kick_call = 0;
bool StageKickSubmitOn(VideoState &s) {
  static constinit std::atomic<int8_t> on{0};
  return LatchedSwitch(on, [] { return REXCVAR_GET(banjo_deko3d_stage_kick_submit); }) &&
         banjo::renut_gpu::g_ab_off_plain != 253 && StageSubmitOn(s);
}
struct StageKickArgs {
  plume::RenderCommandQueue *queue;
  plume::RenderCommandList *list;
  uint64_t ticket;  // the ring cleaner's, for the ranges written up to the kick
  uint64_t copy_ticket;  // pgr4-nx (A/B 526): the kick copier's, for the kick's fetch copies
};
void StageKickCall(const void *a) {
  StageKickArgs args;
  std::memcpy(&args, a, sizeof(args));
  RingCleaner::Instance().Wait(args.ticket);
  render_thread::KickCopiesWait(args.copy_ticket);  // pgr4-nx (A/B 526): made and cleaned before the GPU reads them
  args.list->end();
  const plume::RenderCommandList *lists[] = {args.list};
  args.queue->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, nullptr);
}

// deadpool-nx (2026-11-17, its checkpoint 8c90b5ca): PublishAll.
REXCVAR_DEFINE_BOOL(deadpool_publish_all_direct, true, "Banjo/Enhancements",
                    "deadpool-nx (exact): at a submit the upload ranges written since the last hand-off are cleaned by "
                    "the submitting thread (UploadRing::Publish) once the ring cleaner has the ones handed to it, "
                    "instead of being queued to the cleaner only to be waited for (RingCleaner::Wait takes queued ranges "
                    "over anyway): no queue lock, no wake of the cleaner. The same ranges cleaned. false: the base's")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1443: the ranges the slot's ring has written since the last hand-off, to the cleaner; the ticket to wait for. The list
// is kept from one hand-off to the next (each made and freed its own; all of them under State().mutex).
constinit std::vector<UploadRing::Range> g_hand_off;
constexpr uint64_t kLeftAtKick = RingCleaner::kCleanHere / 2;  // port 1885: what a kick that ends no list leaves to the next one
uint64_t HandOffLocked(VideoState &s, uint32_t slot) {
  g_hand_off.clear();
  s.uploads[slot].HandOff(g_hand_off);
  return RingCleaner::Instance().HandOver(g_hand_off);  // port 1657
}

// Every range written so far is clean (handed to the cleaner and waited for, the rest by Publish).
void PublishAll(VideoState &s, uint32_t slot) {
  static constinit std::atomic<int8_t> direct_key{0};
  const bool direct = LatchedSwitch(direct_key, [] { return REXCVAR_GET(deadpool_publish_all_direct); });
  render_thread::KickCopiesWait(UINT64_MAX);  // pgr4-nx (A/B 526): every fetch copy made before the submit
  if (UseRingCleaner() && direct) {
    RingCleaner::Instance().Wait(UINT64_MAX);  // deadpool-nx: the handed-off ones; Publish cleans the rest here
  } else if (UseRingCleaner()) {
    HandOffLocked(s, slot);
    RingCleaner::Instance().Wait(UINT64_MAX);
  }
  s.uploads[slot].Publish();
}

plume::RenderCommandList *SlotList(VideoState &s, uint32_t slot) {
  return s.slot_list[slot] ? s.slot_list[slot] : s.command_lists[slot].get();
}

} // namespace

// banjo-nx (2026-11-21, item 5): video_internal.h.
bool SubmitWasStaged(uint32_t slot) { return g_stage_submit[slot] != 0; }
// LSFG GPU round (2026-12-17): StageSubmitOn for present.cpp.
bool StageSubmitPlanned(VideoState &s) { return StageSubmitOn(s); }
// pgr4-nx (2026-12-05): video_internal.h.
void WaitStagedKicksLocked() {
  if (g_last_kick_call) {
    banjo::renut_gpu::record::WaitStageCall(g_last_kick_call);
    g_last_kick_call = 0;
  }
}

namespace {

// After the slot's fence has been waited: its frame's GPU time, the sum of its
// lists' spans (so the gaps where the GPU waited on the CPU are left out).
void CollectGpuTime(VideoState &s, uint32_t slot) {
  const uint32_t lists = s.timed_lists[slot];
  s.timed_lists[slot] = 0;
  plume::RenderQueryPool *pool = s.timestamps[slot].get();
  if (!pool || !lists)
    return;
  pool->queryResults(2 * lists);  // port 1659: those written, not all 64 (each is a read of the memory the GPU writes)
  const uint64_t *ns = pool->getResults();
  uint64_t total = 0;
  for (uint32_t i = 0; i < lists; ++i) {
    if (ns[2 * i + 1] > ns[2 * i])
      total += ns[2 * i + 1] - ns[2 * i];
  }
  frame_stats::OnGpuFrame(double(total) / 1e6);
  NoteGpuFrameForDynamicResolution(double(total) / 1e6);  // banjo-nx (2026-10-28, GPU block)
}

} // namespace

// Port 1443: 'list' begins as the slot's open one (it stood at four places).
static void BeginListLocked(VideoState &s, plume::RenderCommandList *list) {
  s.command_list = banjo::renut_gpu::record::Wrap(list);
  s.command_list->begin();
  s.list_open = true;
  s.list_draws = 0;
  ++s.list_generation;
  BeginListTiming(s);
}

void BeginListTiming(VideoState &s) {
#if defined(NFSMW_MOTOR_BASE)
  ReiniciarOclusionLocked(s);  // nfsmw-nx (Deko3D-NFSMW's): outside any pass, as the list begins
#endif
  gpu_profile::BeginList(s);
  s.timing_open = false;
  plume::RenderQueryPool *pool = s.timestamps[s.frame].get();
  uint32_t &lists = s.timed_lists[s.frame];
  if (!pool || lists >= VideoState::kTimedLists)
    return;
  // Vulkan queries are reset before they are written again, outside any
  // render pass: at the frame's first list, all of them.
  if (lists == 0 && !IsDeko3D())  // (port 1659: on deko3d a command that does nothing)
    s.command_list->resetQueryPool(pool, 0, 2 * VideoState::kTimedLists);
  s.command_list->writeTimestamp(pool, 2 * lists);
  s.timing_open = true;
}

void EndListTiming(VideoState &s, bool last_in_frame) {
  gpu_profile::EndList(s, last_in_frame);
  plume::RenderQueryPool *pool = s.timestamps[s.frame].get();
  if (!pool || !s.timing_open)
    return;
  uint32_t &lists = s.timed_lists[s.frame];
  s.command_list->writeTimestamp(pool, 2 * lists + 1);
  ++lists;
  s.timing_open = false;
  // Vulkan returns no results while any query of the pool is unwritten.
  if (last_in_frame && IsVulkan()) {
    for (uint32_t i = 2 * lists; i < 2 * VideoState::kTimedLists; ++i)
      s.command_list->writeTimestamp(pool, i);
  }
}

// banjo-nx (2026-10-20, input latency, banjo_deko3d_latency_trim). Where the GPU is the limit, the render thread used to
// finish recording a frame long before the GPU could start it (the frame waited in the queue behind the one the GPU
// was running: about the GPU's frame time less the recording time, 30 ms and more in the heaviest scenes), and the game
// thread, released by the render thread, read its controller that much earlier than it needed to. With the key on,
// each kick submission signals a fence, and after a frame is submitted and presented the render thread waits until
// the GPU has finished all but the frame's last part (its last kick list): the next frame is recorded, and the game
// thread released, only then, while the GPU still has that last part to run. If the GPU then finishes the frame before
// the next frame sends it any work (it would sit idle), holding back stops for kTrimBackoffFrames frames.
namespace {
#if defined(PLUME_DEKO3D)
struct LatencyTrim {
  std::unique_ptr<plume::RenderCommandFence> kick_fences[kFramesInFlight][VideoState::kKickLists];
  uint32_t kick_submits[kFramesInFlight] = {};  // fenced kick submissions of the slot's frame
  plume::Deko3DFenceCopy last_kick[kFramesInFlight];  // the last of them
  plume::Deko3DFenceCopy frame_end[kFramesInFlight];  // the slot's frame's final submission
  bool sent[kFramesInFlight] = {};  // the slot's frame has sent the GPU work
  bool held_back = false;           // the frame before the open one was held back
  uint32_t backoff = 0;
  // The 10 s report's (read by the game thread without the lock).
  std::atomic<uint64_t> frames{0}, held{0}, held_us{0}, starved{0};
};
LatencyTrim g_trim;
constexpr uint32_t kTrimBackoffFrames = 60;
#endif
uint64_t g_presenting_swap = 0;                    // the guest Swap the frame being presented ends
uint64_t g_slot_swap[kFramesInFlight] = {};        // the guest Swap each slot's frame ends (0: none)
bool g_gpu_done_noted[kFramesInFlight] = {true, true};
}  // namespace

// The slot's frame's GPU work is done, the first time that is seen: the latency probe's "input -> GPU done". Seen at
// the kicks and the presents (a few ms late at most) or at the wait for the slot (exact when the wait blocked).
// Port 1699 (host code round, 2026-12-27): only for a report: a fence was tested for it at every kick until it had come.
void NoteGpuDoneSeenLocked(uint32_t slot, bool waited) {
  if (g_gpu_done_noted[slot] || !rex::syscount::ReportIsWritten())
    return;
#if defined(PLUME_DEKO3D)
  if (!waited && !plume::Deko3DFenceCopyDone(g_trim.frame_end[slot]))
    return;
#else
  if (!waited)
    return;
#endif
  g_gpu_done_noted[slot] = true;
  rex::latency::NoteGpuDone(g_slot_swap[slot]);
}

// Port 1255 (nfsmw-nx, 2026-12-26; reworked: backend/readback_early_rule.h): the frame before's resolve readbacks written at the
// first kick that finds its fence signalled, not when its slot comes round. No more submits and no waits. Its memory exports stay
// where they are.
REXCVAR_DEFINE_BOOL(renut_readback_early, false, "Renut",
                    "deko3d: the small textures a game reads back after resolving them (an exposure's brightness) are in its memory "
                    "as soon as the GPU has finished their frame, up to a frame sooner. The same bytes. Off: when the game sees a "
                    "new value then follows the GPU's speed from frame to frame; for a game that waits for such a texture")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
EarlyReadbacks<kFramesInFlight> g_early_readbacks;
bool ReadbackEarlyOn() {
  static constinit std::atomic<int8_t> on{0};
  return LatchedSwitch(on, [] { return REXCVAR_GET(renut_readback_early) && IsDeko3D(); });
}
#if defined(PLUME_DEKO3D)
void PublishReadbacksEarlyLocked(VideoState &s) {
  const uint32_t published = g_early_readbacks.Look(
      s.frame,
      [&s](uint32_t slot) {
        if (!banjo::renut_gpu::record::StageCallDone(g_stage_submit[slot]))
          return false;
        plume::Deko3DFenceCopy fence = plume::Deko3DCopyFence(s.fences[slot].get());
        return plume::Deko3DFenceCopyDone(fence);
      },
      [](uint32_t slot) { CompleteResolveReadbacksLocked(slot); });
  static uint64_t frames = 0;
  if (published && ((frames += published) == 1 || (frames & 0xFFF) == 0))
    RGPU_INFO("[renut] renut_readback_early: {} frames' resolve readbacks written early", frames);
}
#endif
}  // namespace

#if defined(PLUME_DEKO3D)
// The slot's frame sends the GPU its first work. If the frame before was held back and the GPU has finished it, the GPU
// sat idle: no holding back for a while.
void FirstGpuWorkLocked(uint32_t slot) {
  LatencyTrim &t = g_trim;
  if (t.sent[slot])
    return;
  t.sent[slot] = true;
  const uint32_t prev = (slot + kFramesInFlight - 1) % kFramesInFlight;
  if (t.held_back && plume::Deko3DFenceCopyDone(t.frame_end[prev])) {
    t.starved.fetch_add(1, std::memory_order_relaxed);
    t.backoff = kTrimBackoffFrames;
  }
  t.held_back = false;
}
#endif

void LatencyTrimLocked(VideoState &s) {
#if defined(PLUME_DEKO3D)
  LatencyTrim &t = g_trim;
  t.frames.fetch_add(1, std::memory_order_relaxed);
  const uint32_t prev = (s.frame + kFramesInFlight - 1) % kFramesInFlight;  // the frame just submitted
  NoteGpuDoneSeenLocked((prev + kFramesInFlight - 1) % kFramesInFlight, false);
  if (!banjo::renut_gpu::LatencyTrimOn())
    return;
  if (t.backoff) {
    --t.backoff;
    return;
  }
  if (!t.kick_submits[prev])
    return;  // no kick list in the frame: nothing to wait for short of the whole frame
  const auto start = std::chrono::steady_clock::now();
  {
    render_thread::WaitScope wait("renderer: the last frame's kick on the GPU");
    plume::Deko3DFenceCopyWait(t.last_kick[prev], s.device.get());
  }
  const uint64_t us = uint64_t(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
  if (us >= 500) {
    t.held_back = true;
    t.held.fetch_add(1, std::memory_order_relaxed);
    t.held_us.fetch_add(us, std::memory_order_relaxed);
  }
#else
  (void)s;
#endif
}

[[gnu::cold]] std::string LatencyTrimReport() {
#if defined(PLUME_DEKO3D)
  LatencyTrim &t = g_trim;
  if (!banjo::renut_gpu::LatencyTrimOn())
    return {};
  const uint64_t frames = t.frames.exchange(0, std::memory_order_relaxed);
  const uint64_t held = t.held.exchange(0, std::memory_order_relaxed);
  const uint64_t held_us = t.held_us.exchange(0, std::memory_order_relaxed);
  const uint64_t starved = t.starved.exchange(0, std::memory_order_relaxed);
  return fmt::format("latency trim (banjo_deko3d_latency_trim): {} of {} frames held back {:.1f} ms on average; the "
                     "GPU ran dry after one {} times (held back no more for {} frames each)",
                     held, frames, held ? double(held_us) / 1000.0 / double(held) : 0.0, starved, kTrimBackoffFrames);
#else
  return {};
#endif
}

void WaitSlotLocked(VideoState &s, uint32_t slot) {
  if (!s.submitted[slot])
    return;
  g_early_readbacks.Waited(slot);  // port 1255
  // banjo-nx (2026-11-21, batch 2): every command of the slot's frame is played once this returns (its staged submit
  // waited for below, or the stage drained at its submit): its retired objects go at DrainSlot without a drain.
  g_slot_played[slot] = true;
  // banjo-nx (2026-11-21, item 5): a submit the command stage makes: made before its fence is waited for.
  if (g_stage_submit[slot]) {
    banjo::renut_gpu::record::WaitStageCall(g_stage_submit[slot]);
    g_stage_submit[slot] = 0;
  }
  NoteGpuDoneSeenLocked(slot, false);  // banjo-nx (2026-10-20): done already (seen now)
  {
    render_thread::WaitScope wait("renderer: a frame on the GPU");
    s.queue->waitForCommandFence(s.fences[slot].get());
  }
  NoteGpuDoneSeenLocked(slot, true);
  s.submitted[slot] = false;
  CollectGpuTime(s, slot);
  gpu_profile::Collect(s, slot);
  // banjo-nx (2026-10-19, banjo_deko3d_kick_submit): every list of the slot's frame has run: its kick lists are free.
  s.kick_lists_used[slot] = 0;
  s.slot_list[slot] = nullptr;
}

void WaitAllSubmitted(VideoState &s) {
  // Oldest slot first, so its memexport results land before newer ones.
  for (uint32_t k = 1; k <= kFramesInFlight; ++k) {
    const uint32_t i = (s.frame + k) % kFramesInFlight;
    if (s.submitted[i]) {
      WaitSlotLocked(s, i);
      CompleteMemExportsLocked(i);
#if defined(NFSMW_MOTOR_BASE)
      CompletarLecturasLocked(i);     // nfsmw-nx (Deko3D-NFSMW's lecturas_resueltas.h)
      TapadosCompletarLocked(i);      // nfsmw-nx (nfsmw_tapados: render/draw.cpp)
      CompletarOclusionLocked(s, i);  // and consultas_oclusion.h
#endif
      CompleteRcpTableLocked(s, i);  // ssasr-nx (2026-12-01)
      if (s.present_check_slot == int(i)) [[unlikely]]
        CompletePresentCheckLocked(s, i);  // ssasr-nx (2026-12-01)
      if (i != s.frame)
        DrainSlot(s, i);
    }
  }
}

void SubmitAndWaitLocked(VideoState &s) {
  if (!s.list_open)
    return;
  const uint32_t cur = s.frame;
  FinishRecordingLocked(s);
  EndListTiming(s, false);
  banjo::renut_gpu::record::Drain();  // banjo-nx (banjo_renut_record_worker): played on the real list first
  plume::RenderCommandList *current = SlotList(s, cur);
  current->end();
  PublishAll(s, cur);  // banjo-nx: banjo_renut_upload_cached (and the cleaner's ranges, 2026-10-19)
  // banjo-nx (2026-10-19, banjo_deko3d_kick_submit): the list ended at the last kick first.
  const plume::RenderCommandList *lists[] = {s.pending_list ? s.pending_list : current, current};
  const uint32_t count = s.pending_list ? 2 : 1;
  s.pending_list = nullptr;
  s.queue->executeCommandLists(lists, count, nullptr, 0, nullptr, 0, s.fences[cur].get());
  banjo::renut_gpu::NoteWorkloadSubmit();  // deadpool-nx (deadpool_switch_profiler_counters)
  {
    render_thread::WaitScope wait("renderer: this frame on the GPU (a read-back)");
    s.queue->waitForCommandFence(s.fences[cur].get());
  }
  s.submitted[cur] = false;
  // The slot's upload ring and retired objects stay: the rest of the frame
  // records into the same slot. banjo-nx: every list of it has run, so its first list is free again.
  s.kick_lists_used[cur] = 0;
  s.slot_list[cur] = nullptr;
  BeginListLocked(s, s.command_lists[cur].get());
}

// nfsmw-nx (2026-12-09, Deko3D-NFSMW's of 2026-11-08, build 283): the CPU's results without waiting for the frame's end.
bool SubmitPrefixLocked(VideoState &s, plume::RenderCommandFence *fence) {
  if (!s.list_open)
    return false;
  const uint32_t cur = s.frame;
  if (!fence || s.kick_lists_used[cur] >= VideoState::kKickLists) {
    SubmitAndWaitLocked(s);
    return false;
  }
  auto &next = s.kick_lists[cur][s.kick_lists_used[cur]];
  if (!next)
    next = s.queue->createCommandList();
  if (!next) {
    SubmitAndWaitLocked(s);
    return false;
  }
  FinishRecordingLocked(s);
  EndListTiming(s, false);
  banjo::renut_gpu::record::Drain();  // played on the real list first, as SubmitAndWaitLocked
  plume::RenderCommandList *current = SlotList(s, cur);
  current->end();
  PublishAll(s, cur);
  const plume::RenderCommandList *lists[] = {s.pending_list ? s.pending_list : current, current};
  const uint32_t count = s.pending_list ? 2 : 1;
  s.pending_list = nullptr;
  s.queue->executeCommandLists(lists, count, nullptr, 0, nullptr, 0, fence);
  banjo::renut_gpu::NoteWorkloadSubmit();
  ++s.kick_lists_used[cur];
  s.slot_list[cur] = next.get();
  s.command_list = banjo::renut_gpu::record::Wrap(next.get());
  s.command_list->begin();
  s.list_draws = 0;
  ++s.list_generation;
  BeginListTiming(s);
  return true;
}

void SubmitAndAdvance(VideoState &s, plume::RenderCommandSemaphore *wait,
                      plume::RenderCommandSemaphore *signal) {
  const uint32_t cur = s.frame;
  if (s.list_open && StageSubmitOn(s)) {
    // banjo-nx (2026-11-21, item 5): the stage ends and submits the frame after its last commands; the render thread
    // hands the ring's ranges to the cleaner (the stage waits for them) and goes on.
    FinishRecordingLocked(s);
    EndListTiming(s, true);
    plume::RenderCommandList *current = SlotList(s, cur);
    StageSubmitArgs args{};
    args.queue = s.queue.get();
    args.lists[0] = s.pending_list ? s.pending_list : current;
    args.lists[1] = current;
    args.count = s.pending_list ? 2 : 1;
    args.wait = wait;
    args.signal = signal;
    args.fence = s.fences[cur].get();
    args.ticket = HandOffLocked(s, cur);
    args.copy_ticket = render_thread::KickCopiesLastTicket();  // pgr4-nx (A/B 526)
    s.pending_list = nullptr;
    g_stage_submit[cur] = banjo::renut_gpu::record::StageCall(&StageSubmitCall, &args, sizeof(args));
    banjo::renut_gpu::record::Hand();
    s.list_open = false;
    s.command_list = nullptr;
    banjo::renut_gpu::NoteWorkloadSubmit();  // deadpool-nx: the frame's list handed to the command stage's submit
    s.submitted[cur] = true;
    g_slot_swap[cur] = g_presenting_swap;
    g_gpu_done_noted[cur] = g_presenting_swap == 0;
    s.last_frame_draws = s.frame_draws;  // port 164 (banjo_deko3d_progressive_submit)
    s.frame_draws = 0;
  } else if (s.list_open) {
    FinishRecordingLocked(s);
    EndListTiming(s, true);
    banjo::renut_gpu::record::Drain();  // banjo-nx (banjo_renut_record_worker)
    plume::RenderCommandList *current = SlotList(s, cur);
    current->end();
    s.list_open = false;
    s.command_list = nullptr;
    PublishAll(s, cur);  // banjo-nx: banjo_renut_upload_cached (and the cleaner's ranges, 2026-10-19)
    // banjo-nx (2026-10-19, banjo_deko3d_kick_submit): the list ended at the last kick first.
    const plume::RenderCommandList *lists[] = {s.pending_list ? s.pending_list : current, current};
    const uint32_t count = s.pending_list ? 2 : 1;
    s.pending_list = nullptr;
    plume::RenderCommandSemaphore *waits[] = {wait};
    plume::RenderCommandSemaphore *signals[] = {signal};
    s.queue->executeCommandLists(lists, count, wait ? waits : nullptr, wait ? 1 : 0,
                                 signal ? signals : nullptr, signal ? 1 : 0,
                                 s.fences[cur].get());
    banjo::renut_gpu::NoteWorkloadSubmit();  // deadpool-nx (deadpool_switch_profiler_counters)
    s.submitted[cur] = true;
    // banjo-nx (2026-10-20, input latency): the guest Swap this frame ends, for the probe's "input -> GPU done".
    g_slot_swap[cur] = g_presenting_swap;
    g_gpu_done_noted[cur] = g_presenting_swap == 0;
    s.last_frame_draws = s.frame_draws;  // port 164 (banjo_deko3d_progressive_submit)
    s.frame_draws = 0;
#if defined(PLUME_DEKO3D)
    g_trim.frame_end[cur] = plume::Deko3DCopyFence(s.fences[cur].get());
    FirstGpuWorkLocked(cur);
#endif
  }
  g_presenting_swap = 0;
  if (ReadbackEarlyOn())  // port 1255
    g_early_readbacks.Submitted(cur, s.submitted[cur] && ResolveReadbacksWaitingLocked(cur));

  // Record into the other slot next; the GPU keeps working on this one.
  s.frame = (cur + 1) % kFramesInFlight;
  WaitSlotLocked(s, s.frame);
#if defined(PLUME_DEKO3D)
  g_trim.kick_submits[s.frame] = 0;  // banjo-nx (2026-10-20, banjo_deko3d_latency_trim): the slot's new frame
  g_trim.last_kick[s.frame] = {};
  g_trim.sent[s.frame] = false;
#endif
  CompleteMemExportsLocked(s.frame);
#if defined(NFSMW_MOTOR_BASE)
  CompletarLecturasLocked(s.frame);     // nfsmw-nx (Deko3D-NFSMW's lecturas_resueltas.h)
  TapadosCompletarLocked(s.frame);      // nfsmw-nx (nfsmw_tapados: render/draw.cpp)
  CompletarOclusionLocked(s, s.frame);  // and consultas_oclusion.h
#endif
  CompleteRcpTableLocked(s, s.frame);  // ssasr-nx (2026-12-01)
  if (s.present_check_slot == int(s.frame)) [[unlikely]]
    CompletePresentCheckLocked(s, s.frame);  // ssasr-nx (2026-12-01, ssasr_present_compute_check)
  s.timed_lists[s.frame] = 0;
  DrainSlot(s, s.frame);
}

} // namespace detail

[[gnu::cold]] bool Video::CreateHostDevice() {
  auto &s = State();
  std::lock_guard lock(s.mutex);
  if (s.host_ready)
    return true;

  plume::RenderWindow render_window{};
  if (!GetNativeRenderWindow(render_window))
    return false;

#if defined(_WIN32)
  // plume reports its failures (vkQueueSubmit, swapchain creation, ...) on
  // stderr, which a Windows GUI process without a console discards.
  // Opened shared (freopen_s denies other readers), so it can be read while
  // the game runs.
  if (_fileno(stderr) < 0) {
    std::error_code ec;
    std::filesystem::create_directories("logs", ec);
    FILE *file = nullptr;
    if (freopen_s(&file, "NUL", "w", stderr) == 0) {
      if (FILE *log = _fsopen("logs/plume_stderr.log", "w", _SH_DENYNO)) {
        _dup2(_fileno(log), _fileno(stderr));
        setvbuf(stderr, nullptr, _IONBF, 0);
        RGPU_INFO("plume's error messages go to logs/plume_stderr.log");
      }
    }
  }
#endif

  banjo::renut_gpu::BeforeDeviceCreated();  // banjo-nx: plume's pipeline cache and barriers (banjo_renut_tuning.h)
  s.render_interface = CreateRenderInterface();
  if (!s.render_interface) {
    RGPU_ERROR("{} render interface creation failed", BackendName(ActiveBackend()));
    return false;
  }
  s.device = s.render_interface->createDevice();
  if (!s.device) {
    RGPU_ERROR("{} device creation failed", BackendName(ActiveBackend()));
    return false;
  }
  banjo::renut_gpu::OnDeviceCreated(s.device.get());
  s.backend_description =
      std::string(BackendName(ActiveBackend())) + " on " + s.device->getDescription().name;
  RGPU_INFO("Renderer: {}", s.backend_description);

  s.queue = s.device->createCommandQueue(plume::RenderCommandListType::DIRECT);
  if (!s.queue) {
    RGPU_ERROR("Command queue creation failed");
    return false;
  }
  for (uint32_t i = 0; i < kFramesInFlight; ++i) {
    s.command_lists[i] = s.queue->createCommandList();
    s.fences[i] = s.device->createCommandFence();
    s.acquire_semaphores[i] = s.device->createCommandSemaphore();
    if (!s.command_lists[i] || !s.fences[i] || !s.acquire_semaphores[i]) {
      RGPU_ERROR("Frame {} command objects creation failed", i);
      return false;
    }
    // banjo-nx: on Vulkan each chunk carries the draws' uniform buffer descriptor sets (upload_ring.h).
    if (!s.uploads[i].Init(s.device.get(), i == 0 ? "upload ring 0" : "upload ring 1", UsesVulkanBindings(),
                           banjo::renut_gpu::UploadCached()))
      return false;
    if (REXCVAR_GET(dmc_upload_ring_reclaim))  // port 506: render/textures.cpp ReclaimUploadMemoryLocked
      s.uploads[i].SetReclaimCallback([] { ReclaimUploadMemoryLocked(); });
    s.uploads[i].SetFailInject(uint32_t(std::max(REXCVAR_GET(dmc_upload_ring_fail_inject), 0)));  // port 506's test
    if (s.device->getCapabilities().queryPools)
      s.timestamps[i] = s.device->createQueryPool(2 * VideoState::kTimedLists);
  }

  // One image beyond the frames in flight, so acquiring never waits on scanout.
  // sa2-nx (2026-10-20, sa2_renut_double_buffer): two images, so a finished frame is shown at the next refresh instead
  // of queueing behind one already waiting for it; a frame that misses a refresh then waits a whole one.
  static const bool double_buffer = REXCVAR_GET(pacman_renut_double_buffer);
  const uint32_t images = double_buffer ? 2u : kFramesInFlight + 1;
  // ssasr-nx (2026-12-01, ssasr_present_compute): RGBA8 images on deko3d, which a compute shader can store to (deko3d's
  // render targets take their format from the image: the present and overlay pipelines are the same either way).
#if defined(PLUME_DEKO3D)
  const plume::RenderFormat swap_format =
      IsDeko3D() && (SsasrPresentComputeOn() || banjo::renut_gpu::DrawIntoSwapImageOn())  // port 1546
          ? plume::RenderFormat::R8G8B8A8_UNORM : kSwapChainFormat;
#else
  const plume::RenderFormat swap_format = kSwapChainFormat;
#endif
  plume::RenderSwapChainDesc swap_desc(render_window, swap_format, images, false, kFramesInFlight);
  RGPU_INFO("Swapchain: {} images{}", images, double_buffer ? " (pacman_renut_double_buffer)" : "");
  s.swap_chain = s.queue->createSwapChain(swap_desc);
  // plume's Vulkan swapchain is created lazily by resize.
  if (s.swap_chain && IsVulkan())
    s.swap_chain->resize();
  if (!s.swap_chain) {
    RGPU_ERROR("Swapchain creation failed");
    return false;
  }
  // banjo-nx: a window that starts minimized (window_start_minimized, the automated tests) has no
  // surface extent yet: PresentLocked builds the swapchain's targets once it has one (needsResize),
  // presenting nothing until then, as it does while minimized.
  if (s.swap_chain->isEmpty() || !detail::BuildSwapChainTargets(s)) {
    if (s.swap_chain->getWidth() && s.swap_chain->getHeight()) {
      RGPU_ERROR("Swapchain creation failed");
      return false;
    }
    RGPU_INFO("Swapchain: the window has no size yet (minimized); presenting starts when it has one");
  }

  if (!BuildUtilityLayout(s) || !BuildSamplers(s) || !BuildNullTexture(s) ||
      !BuildPresentPipeline(s) || !BuildDepthResolvePipelines(s) || !BuildDrawLayout(s)) {
    return false;
  }
  BuildRectangleListShader(s);
  BuildStreamConvertPipeline(s);
  BuildFetchCopyPipeline(s);  // sasrt-nx (2026-11-08)
  BuildGuestUntilePipeline(s);  // port 1187
  BuildTargetReadbackPipeline(s);
  // Optional: without it, scaled resolve destinations keep one level.
  s.texture_mip_ps =
      CreateHostShader(s.device.get(), RENUT_HOST_SHADER(texture_mip_ps), "texture_mip_ps");
  if (BlendProbeWanted()) [[unlikely]]  // port 1543 (renut_diag_blend_exact)
    BlendProbe(s);
  StartPipelinePrebuild();

  s.host_ready = true;
  return true;
}

bool Video::HostReady() {
  auto &s = State();
  std::lock_guard lock(s.mutex);
  return s.host_ready;
}

void Video::BeginShutdown() {
  auto &s = State();
  s.shutting_down.store(true, std::memory_order_release);
  NoPlainDraws();  // port 1419: the draws' hooks look at it again
  vblank::Stop();  // port 1106
  StopPipelinePrebuild();
  render_thread::Stop();
  std::lock_guard lock(s.mutex);
  if (s.queue)
    detail::WaitAllSubmitted(s);
#if defined(RENUT_LSFG)
  banjo::renut_gpu::record::Drain();  // a hand-over to LSFG still in the stage's stream
  lsfg_present::Shutdown();           // port 1116
#endif
  banjo::renut_gpu::BeforeDeviceDestroyed();  // banjo-nx: the pipeline cache's last save
}

plume::RenderDevice *Video::Device() {
  return State().device.get();
}

void Video::SetGuestDevice(uint32_t device_va) {
  auto &s = State();
  std::lock_guard lock(s.mutex);
  s.guest_device.store(device_va, std::memory_order_release);
  s.guest_ready = device_va != 0;
}

uint32_t Video::GuestDevice() {
  return State().guest_device.load(std::memory_order_acquire);
}

// Port 718 (FNV-NX v1.1, its 6b932cf, present.cpp): on deko3d the output's size is the renderer's own (the display
// mode's, Deko3DSetSwapChainSize; the swap chain's needsResize rebuilds it when that changes). A window notification
// (the operation mode's, an applet's) can come with the size unchanged: the swap chain was rebuilt for nothing, its
// images freed and made again (and once more when the size did change). A failed present still asks for its rebuild
// (present.cpp). false: every window notification rebuilds the swap chain, as before.
REXCVAR_DEFINE_BOOL(renut_deko3d_window_resize_skip, true, "Renut",
                    "deko3d: a window size notification does not rebuild the swap chain (its size is the renderer's "
                    "own and a change of it rebuilds it). false: every notification rebuilds it, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

void Video::RequestResize() {
  static const bool skip = REXCVAR_GET(renut_deko3d_window_resize_skip);
  if (skip && IsDeko3D()) {
    static std::atomic<uint32_t> logs{0};
    if (logs.fetch_add(1, std::memory_order_relaxed) < 4)
      RGPU_INFO("[renut] window size notification: no swap chain rebuild on deko3d (port 718)");
    return;
  }
  State().resize_requested.store(true, std::memory_order_release);
}

void Video::SetOverlayHook(OverlayHook hook) {
  auto &s = State();
  std::lock_guard lock(s.mutex);
  s.overlay_hook = std::move(hook);
}

bool Video::OpenCommandListLocked() {  // port 1443: EnsureCommandListLocked with no list open
  auto &s = State();
  if (!s.host_ready || s.shutting_down.load(std::memory_order_acquire))
    return false;

  // banjo-nx (banjo_renut_record_worker, package 28b): the proxy over the slot's list, played by the worker.
  detail::BeginListLocked(s, detail::SlotList(s, s.frame));

  if (!s.null_texture_initialized) [[unlikely]]
    s.null_texture_initialized = InitializeNullTextures(s);
  if (!s.rcp_table_requested) [[unlikely]]  // ssasr-nx (2026-12-01): once, at the start of a list
    RequestRcpTableLocked(s);
  return true;
}

void Video::NotePresentingSwap(uint64_t swap) {
  detail::g_presenting_swap = swap;  // the render thread, right before the present that submits the frame
}

std::string Video::LatencyTrimReport() {
  return detail::LatencyTrimReport();  // atomics: no lock (the game thread's report)
}

// pgr3-nx (2026-12-02, the per-draw batch's #119): video.h.
uint64_t QueueBackgroundReads(std::function<void()> &&work) {
  if (!detail::UseRingCleaner())
    return 0;
  return detail::RingCleaner::Instance().EnqueueWork(std::move(work));
}
// tabletennis-nx (2026-12-29): video.h.
REXCVAR_DEFINE_BOOL(tt_kick_one_wake, true, "Tabletennis",
                    "Renut's renderer, deko3d: a kick wakes the upload ring cleaner's thread once, after its last hand-over, not between the "
                    "vertex conversions' and the upload ranges', which then waited for that thread. The same work in the same order. "
                    "false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
KickHandOver::KickHandOver() {
  static constinit std::atomic<int8_t> key{0};
  if (LatchedSwitch(key, [] { return REXCVAR_GET(tt_kick_one_wake); }) && ::banjo::renut_gpu::TtAbOn(100107) && detail::UseRingCleaner())
    detail::RingCleaner::Instance().KickBegins();
  else
    on = false;
}
KickHandOver::~KickHandOver() {
  if (on)
    detail::RingCleaner::Instance().KickEnds();
}
// renut-ultimate (audit, 2026-12-15): video.h.
void WaitBackgroundReads() {
  if (detail::UseRingCleaner())
    detail::RingCleaner::Instance().WaitWork();
}

// Port 1443: the list ended at a kick (s.pending_list) to the GPU, once for KickLocked's two places (the last kick's list, and
// with an eager kick this one's). 'fenced': with a fence that says how far the GPU has got, when one is left.
[[gnu::noinline]] static void SubmitPendingLocked(VideoState &s, uint32_t cur, bool fenced) {
  if (detail::UseRingCleaner())
    detail::RingCleaner::Instance().Wait(s.pending_ticket);
  else
    s.uploads[cur].Publish();
  render_thread::KickCopiesWait(UINT64_MAX);  // pgr4-nx (A/B 526): its fetch copies made and cleaned
  const plume::RenderCommandList *lists[] = {s.pending_list};
  // banjo-nx (2026-10-20, banjo_deko3d_latency_trim): a fence for each kick submission, how far the GPU has got.
  plume::RenderCommandFence *fence = nullptr;
#if defined(PLUME_DEKO3D)
  detail::LatencyTrim &t = detail::g_trim;
  if (fenced && t.kick_submits[cur] < VideoState::kKickLists) {
    std::unique_ptr<plume::RenderCommandFence> &f = t.kick_fences[cur][t.kick_submits[cur]];
    if (!f)
      f = s.device->createCommandFence();
    fence = f.get();
  }
#else
  (void)fenced;
#endif
  s.queue->executeCommandLists(lists, 1, nullptr, 0, nullptr, 0, fence);
  banjo::renut_gpu::NoteWorkloadSubmit();  // deadpool-nx (deadpool_switch_profiler_counters)
#if defined(PLUME_DEKO3D)
  if (fence) {
    t.last_kick[cur] = plume::Deko3DCopyFence(fence);
    ++t.kick_submits[cur];
  }
  detail::FirstGpuWorkLocked(cur);
#endif
  s.pending_list = nullptr;
  banjo::renut_gpu::CountKickSubmit(0);
}

void Video::KickLocked(bool leaves) {
  auto &s = State();
  if (!s.list_open || !IsDeko3D())
    return;
  const uint32_t cur = s.frame;
#if defined(PLUME_DEKO3D)
  // banjo-nx (2026-10-20): the frame before done? Seen at every kick (package 36i noted it only where a list went out
  // at the next kick, so with banjo_deko3d_eager_kicks "input -> GPU done" was seen later, not done later).
  detail::NoteGpuDoneSeenLocked((cur + kFramesInFlight - 1) % kFramesInFlight, false);
  if (detail::ReadbackEarlyOn())  // port 1255
    detail::PublishReadbacksEarlyLocked(s);
#endif
#if defined(NFSMW_MOTOR_BASE)
  SondearLuminanciasLocked(s);  // nfsmw-nx (2026-12-15, nfsmw_lum_sondeo): lecturas_resueltas.h
#endif
  // The open list ends here when it holds enough draws; the frame goes on in a kick list of the slot.
  const bool eager = banjo::renut_gpu::EagerKicksOn();
  const bool progressive = !eager && banjo::renut_gpu::ProgressiveSubmitOn();  // port 164
  // banjo-nx (2026-11-21, A/B 179's off half: no list ends at a kick, the frame goes at the present: the render thread's
  // submits a frame against the input latency banjo_deko3d_kick_submit buys).
  const bool ends = banjo::renut_gpu::KickSubmitOn() && banjo::renut_gpu::g_ab_off_plain != 179 &&
                    s.list_draws >= (eager ? detail::kEagerKickDraws : progressive ? detail::PieceDraws(s) : detail::kKickSubmitDraws) &&
                    s.kick_lists_used[cur] < (eager || progressive ? VideoState::kKickLists : detail::kKickListsAFrame);
  // Port 1885 (idea 9211): most kicks end no list and find none that waits: the GPU gets nothing of what was written until a later kick or the
  // present, each of which hands over all that was written up to it. A few hundred bytes wait for that; more go now, so that the cleaner has
  // its head start and what is left for the last hand-over stays with what a kick cleans itself (RingCleaner::kCleanHere).
  if (leaves && !ends && !s.pending_list && s.uploads[cur].HandOffBytes() < detail::kLeftAtKick) [[likely]]
    return;
  // The ring written up to this kick (its fills included) to the cleaner.
  uint64_t ticket = 0;
  if (detail::UseRingCleaner())
    ticket = detail::HandOffLocked(s, cur);
  // The list ended at the last kick: its memory is clean (its ranges were handed off then).
  if (s.pending_list) {
    SubmitPendingLocked(s, cur, banjo::renut_gpu::LatencyTrimOn());
#if defined(PLUME_DEKO3D)
    detail::NoteGpuDoneSeenLocked((cur + kFramesInFlight - 1) % kFramesInFlight, false);
#endif
  }
  if (!ends)
    return;
  std::unique_ptr<plume::RenderCommandList> &next = s.kick_lists[cur][s.kick_lists_used[cur]];
  if (!next) {
    next = s.queue->createCommandList();
    if (!next)
      return;
  }
  detail::EndListTiming(s, false);
#if defined(PLUME_DEKO3D)
  // pgr4-nx (2026-12-05, A/B 253): the eager kick's end and submit to the command stage (detail::StageKickCall).
  if (eager && !s.pending_list && detail::StageKickSubmitOn(s)) {
    plume::RenderCommandList *current = detail::SlotList(s, cur);
    detail::StageKickArgs args{s.queue.get(), current, ticket, render_thread::KickCopiesLastTicket()};
    detail::g_last_kick_call = banjo::renut_gpu::record::StageCall(&detail::StageKickCall, &args, sizeof(args));
    banjo::renut_gpu::record::Hand();  // (its chunk goes out for 'current': the next commands are the next list's)
    ++s.kick_lists_used[cur];
    s.slot_list[cur] = next.get();
    detail::BeginListLocked(s, next.get());
    banjo::renut_gpu::NoteWorkloadSubmit();  // deadpool-nx (deadpool_switch_profiler_counters)
    detail::FirstGpuWorkLocked(cur);
    banjo::renut_gpu::CountKickSubmit(0);
    return;
  }
#endif
  banjo::renut_gpu::record::Drain();
  plume::RenderCommandList *current = detail::SlotList(s, cur);
  current->end();
  s.pending_list = current;
  s.pending_ticket = detail::UseRingCleaner() ? ticket : 0;
  ++s.kick_lists_used[cur];
  s.slot_list[cur] = next.get();
  detail::BeginListLocked(s, next.get());
#if defined(PLUME_DEKO3D)
  // banjo-nx (2026-10-20, banjo_deko3d_latency_trim): the frame's first list goes to the GPU at its own kick, not at
  // the next one (its memory cleaned first: the cleaner is waited for): after a frame held back, the GPU then has the
  // next frame's first part as soon as it is recorded.
  // banjo-nx (2026-10-20, banjo_deko3d_eager_kicks): every list at its own kick, so the GPU works while the render
  // thread is still replaying the frame.
  if (((banjo::renut_gpu::LatencyTrimOn() && !detail::g_trim.sent[cur]) || eager) && s.pending_list)
    SubmitPendingLocked(s, cur, true);
#endif
}

// (Video::CommandListLocked, Video::UploadsLocked: inline in video.h since 2026-12-09)

// ssasr-nx (2026-12-01, the Sunshine Tour shader work): a slot's query size noted as its descriptor is written.
namespace {
void NoteTextureSlotDims(VideoState &s, uint32_t slot, plume::RenderTexture *texture, plume::RenderTextureView *view) {
  if (slot >= s.texture_slot_dims.size())
    return;
  std::array<uint32_t, 3> dims{};
#if defined(PLUME_DEKO3D)
  plume::Deko3DViewQuerySize(texture, view, dims.data());
#else
  (void)texture;
  (void)view;
#endif
  if (s.texture_slot_dims[slot] != dims) {
    s.texture_slot_dims[slot] = dims;
    if (slot / 64 < s.texture_slot_dims_ok.size()) {  // pgr4-nx (A/B 503); port 1617
      const uint64_t ok = dims[0] && dims[1] && dims[0] <= 16384 && dims[1] <= 16384;
      uint64_t &word = s.texture_slot_dims_ok[slot / 64];
      word = (word & ~(uint64_t(1) << (slot % 64))) | ok << (slot % 64);
    }
    ++g_texture_slot_dims_epoch;  // pgr4-nx (2026-12-09): the global (video.h), inline for the draws
  }
}
}  // namespace

const uint32_t *Video::TextureSlotDimsLocked(uint32_t slot) {
  static const uint32_t kNone[3] = {};
  auto &s = State();
  return slot < s.texture_slot_dims.size() ? s.texture_slot_dims[slot].data() : kNone;
}

const uint64_t *Video::TextureSlotDimsOkLocked(uint32_t &count) {  // pgr4-nx (A/B 503); port 1617
  auto &s = State();
  count = uint32_t(s.texture_slot_dims_ok.size() * 64);
  return s.texture_slot_dims_ok.data();
}

uint32_t Video::AllocateTextureSlotLocked() {
  auto &s = State();
  for (uint32_t i = kFirstDynamicTextureSlot; i < kTextureDescriptorCount; ++i) {
    if (!s.texture_slot_used[i]) {
      s.texture_slot_used[i] = true;
      ++s.texture_slots_in_use;
      return i;
    }
  }
  RGPU_ERROR("Bindless texture table full ({} slots)", kTextureDescriptorCount);
  return kInvalidDescriptor;
}

void Video::SetTextureSlotLocked(uint32_t slot, plume::RenderTexture *texture,
                                 plume::RenderTextureView *view) {
  if (slot >= kTextureDescriptorCount)
    return;
  if (S4SlotTableOn()) [[unlikely]]
    g_s4_slot_textures[slot] = texture;  // S4ep2-XBLA-nx: the frame captures' table
  State().texture_set->setTexture(slot, texture, plume::RenderTextureLayout::SHADER_READ, view);
  NoteTextureSlotDims(State(), slot, texture, view);  // ssasr-nx (2026-12-01)
}

uint32_t Video::TextureSlotsInUseLocked() {
  return State().texture_slots_in_use;
}

void Video::FreeTextureSlotLocked(uint32_t slot) {
  auto &s = State();
  if (slot >= kFirstDynamicTextureSlot && slot < kTextureDescriptorCount)
    s.retired_texture_slots[s.frame].push_back(slot);
}

void Video::RetireLocked(std::unique_ptr<plume::RenderTexture> texture) {
  if (texture) {
    auto &s = State();
    s.retired_textures[s.frame].push_back(std::move(texture));
  }
}

// blur-nx (2026-11-17, audit #4, blur_renut_texture_pool).
namespace {
bool SamePoolDesc(const plume::RenderTextureDesc &a, const plume::RenderTextureDesc &b) {
  return a.dimension == b.dimension && a.width == b.width && a.height == b.height && a.depth == b.depth &&
         a.mipLevels == b.mipLevels && a.arraySize == b.arraySize && a.format == b.format &&
         a.multisampling.sampleCount == b.multisampling.sampleCount && !a.multisampling.sampleLocationsEnabled &&
         !b.multisampling.sampleLocationsEnabled && a.textureArrangement == b.textureArrangement &&
         a.optimizedClearValue == nullptr && b.optimizedClearValue == nullptr && a.flags == b.flags &&
         a.committed == b.committed;
}
uint64_t PoolBytes(const plume::RenderTextureDesc &d) {
  // An estimate for the pool's cap: 8 bytes a texel at most, the levels' third more.
  const uint64_t texels = uint64_t(d.width) * d.height * std::max(d.depth, 1u) * std::max(d.arraySize, 1u) *
                          std::max<uint64_t>(uint64_t(d.multisampling.sampleCount), 1);
  return texels * 8 * (d.mipLevels > 1 ? 4 : 3) / 3;
}
}  // namespace

void Video::RetirePooledLocked(std::unique_ptr<plume::RenderTexture> texture, const plume::RenderTextureDesc &desc) {
  if (!texture)
    return;
  auto &s = State();
  s.retired_pool[s.frame].push_back({desc, std::move(texture), PoolBytes(desc)});
}

std::unique_ptr<plume::RenderTexture> Video::TakePooledLocked(const plume::RenderTextureDesc &desc) {
  auto &s = State();
  // Newest first: the image the same destination gave back a frame or two ago.
  for (size_t i = s.texture_pool.size(); i-- > 0;) {
    if (SamePoolDesc(s.texture_pool[i].desc, desc)) {
      std::unique_ptr<plume::RenderTexture> t = std::move(s.texture_pool[i].texture);
      s.texture_pool_bytes -= s.texture_pool[i].bytes;
      s.texture_pool.erase(s.texture_pool.begin() + ptrdiff_t(i));
      s.texture_pool_hits.fetch_add(1, std::memory_order_relaxed);
      s.texture_pool_kept.store(s.texture_pool.size(), std::memory_order_relaxed);
      s.texture_pool_kept_bytes.store(s.texture_pool_bytes, std::memory_order_relaxed);
      return t;
    }
  }
  s.texture_pool_misses.fetch_add(1, std::memory_order_relaxed);
  return nullptr;
}

size_t Video::DropTexturePoolLocked() {
  // renut-ultimate (2026-11-17, port 148): the pool holds up to 96 MB of images that Retire would have destroyed; with
  // the heap or the GPU budget short they go before any cold texture does. The images of retired_pool, still in a frame
  // in flight, join the pool at their DrainSlot and go at the next check.
  auto &s = State();
  const size_t n = s.texture_pool.size();
  if (!n)
    return 0;
  s.texture_pool.clear();
  s.texture_pool_bytes = 0;
  s.texture_pool_dropped.fetch_add(n, std::memory_order_relaxed);
  s.texture_pool_kept.store(0, std::memory_order_relaxed);
  s.texture_pool_kept_bytes.store(0, std::memory_order_relaxed);
  return n;
}

std::string Video::TexturePoolReportLocked() {
  // (Called by the 10 s report on the game thread: only the atomics.)
  auto &s = State();
  const uint64_t hits = s.texture_pool_hits.exchange(0, std::memory_order_relaxed);
  const uint64_t misses = s.texture_pool_misses.exchange(0, std::memory_order_relaxed);
  const uint64_t dropped = s.texture_pool_dropped.exchange(0, std::memory_order_relaxed);
  if (!hits && !misses)
    return {};
  return fmt::format("texture pool (blur_renut_texture_pool): {} images reused, {} made new, {} dropped; {} kept "
                     "({:.1f} MB)",
                     hits, misses, dropped, s.texture_pool_kept.load(std::memory_order_relaxed),
                     double(s.texture_pool_kept_bytes.load(std::memory_order_relaxed)) / (1024.0 * 1024.0));
}

void Video::RetireLocked(std::unique_ptr<plume::RenderTextureView> view) {
  if (view) {
    auto &s = State();
    s.retired_views[s.frame].push_back(std::move(view));
  }
}

void Video::RetireLocked(std::unique_ptr<plume::RenderBuffer> buffer) {
  if (buffer) {
    auto &s = State();
    s.retired_buffers[s.frame].push_back(std::move(buffer));
  }
}

void Video::RetireLocked(std::unique_ptr<plume::RenderFramebuffer> framebuffer) {
  if (framebuffer) {
    auto &s = State();
    s.retired_framebuffers[s.frame].push_back(std::move(framebuffer));
  }
}

// pgr3-nx (2026-12-14), with a switch here: video.h.
REXCVAR_DEFINE_BOOL(renut_retire_replaced_framebuffers, true, "Renut",
                    "Renut's renderer: a framebuffer of the interface scaling, FXAA and SMAA passes that is made again goes "
                    "once the GPU is done with the frame, not at once: at once the render thread waits for the command "
                    "stage to play all it holds (PGR3: 232 waits a 10 s, 12 with this). The same picture. false: at once")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
void Video::DropFramebufferLocked(std::unique_ptr<plume::RenderFramebuffer> &framebuffer) {
  static constinit std::atomic<int8_t> retire{0};
  if (LatchedSwitch(retire, [] { return REXCVAR_GET(renut_retire_replaced_framebuffers); }))
    RetireLocked(std::move(framebuffer));
  framebuffer.reset();
}

void Video::RetireLocked(std::unique_ptr<plume::RenderDescriptorSet> set) {
  if (set) {
    auto &s = State();
    s.retired_sets[s.frame].push_back(std::move(set));
  }
}

bool Video::UploadRGBA8Locked(plume::RenderTexture *texture, uint32_t width, uint32_t height,
                              const uint8_t *rgba) {
  auto &s = State();
  if (!s.list_open || !texture || !rgba || width == 0 || height == 0)
    return false;

  // D3D12 requires 256-byte aligned row pitches for buffer->texture copies.
  const uint32_t row_bytes = width * 4;
  const uint32_t row_pitch = (row_bytes + 255u) & ~255u;
  UploadAllocation staging = s.uploads[s.frame].Allocate(uint64_t(row_pitch) * height, 512);
  if (!staging)
    return false;
  auto *dst = static_cast<uint8_t *>(staging.cpu);
  for (uint32_t y = 0; y < height; ++y)
    std::memcpy(dst + size_t(y) * row_pitch, rgba + size_t(y) * row_bytes, row_bytes);

  s.command_list->barriers(plume::RenderBarrierStage::COPY,
                           plume::RenderTextureBarrier(texture, plume::RenderTextureLayout::COPY_DEST));
  s.command_list->copyTextureRegion(
      plume::RenderTextureCopyLocation::Subresource(texture, 0),
      plume::RenderTextureCopyLocation::PlacedFootprint(staging.ref.ref,
                                                        plume::RenderFormat::R8G8B8A8_UNORM, width,
                                                        height, 1, row_pitch / 4,
                                                        staging.ref.offset));
  s.command_list->barriers(plume::RenderBarrierStage::GRAPHICS,
                           plume::RenderTextureBarrier(texture, plume::RenderTextureLayout::SHADER_READ));
  return true;
}

} // namespace renut::gpu

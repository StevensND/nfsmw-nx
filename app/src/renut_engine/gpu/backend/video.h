/**
 * @file    gpu/backend/video.h
 * @brief   The native renderer's device, frame ring and shared GPU state.
 *
 * Threading: the render thread (render_thread.h) records draws and presents
 * the work the game's threads queue; the UI thread draws the ImGui overlay
 * into the same command list, marshalled synchronously from Present while the
 * render thread waits, and presents the overlay alone while the game stalls.
 * Every mutation of VideoState happens under VideoState::mutex.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <array>  // ssasr-nx (2026-12-01)
#include <vector>

#include <plume_render_interface.h>

#include "renut_engine/gpu/render/draw_epochs.h"  // port 1600: g_texture_slot_dims_epoch
#include "renut_engine/gpu/render/upload_ring.h"

namespace renut::gpu {

constexpr uint32_t kFramesInFlight = 2;
constexpr uint32_t kTextureDescriptorCount = 8192;
// vivapinata-nx: 256 before the families below; asura-nx: 1024 before.
#if defined(PLUME_DEKO3D)
constexpr uint32_t kSamplerDescriptorCount = 4096;  // Maxwell TSC max (12-bit sampler ID in DkResHandle)
#else
// renut-ultimate (port 310's hardening): 1024 as before off deko3d: plume_d3d12.cpp's sampler heap holds 1024
// (SamplerDescriptorHeapSize), and 2048 stopped the PC's D3D12 start ("Allocator was unable to find free space").
constexpr uint32_t kSamplerDescriptorCount = 1024;
#endif
constexpr uint32_t kInvalidDescriptor = UINT32_MAX;

// Fixed bindless slots. The table is shared by the 2D, 3D and cube arrays the
// recompiled shaders declare, so each dimension has its own null texture.
constexpr uint32_t kNullTextureSlot = 0;        // 2D, transparent black; retired slots point here
constexpr uint32_t kNullTexture3DSlot = 1;
constexpr uint32_t kNullTextureCubeSlot = 2;
constexpr uint32_t kFirstDynamicTextureSlot = 3;
constexpr uint32_t kLinearClampSamplerSlot = 0;
constexpr uint32_t kPointClampSamplerSlot = 1;
// vivapinata-nx (2026-11-03): each sampler made takes this many consecutive slots (render/textures.cpp SamplerSlotUncached), and a
// shader may add up to 4 to a word. The words of an empty texture slot are the fixed samplers above, so the slots up to 5 are filled.
constexpr uint32_t kSamplerVariants = 5;
constexpr uint32_t kLinearBorderSamplerSlot = 6;  // port 1866: linear, 0 outside the picture (TAA's history)
constexpr uint32_t kFirstDynamicSamplerSlot = 7;

// Depth resolve outputs (shaders/host/depth_resolve.hlsli): the destination
// texture, and the guest words for 8_8_8_8 textures over its memory.
constexpr plume::RenderFormat kDepthResolveFormat = plume::RenderFormat::R32_FLOAT;
constexpr plume::RenderFormat kDepthResolveWordsFormat = plume::RenderFormat::R8G8B8A8_UNORM;

// Matches UtilityPush in shaders/host/utility.hlsli.
struct UtilityPush {
  float scale[2];
  float translate[2];
  uint32_t texture_index;
  uint32_t sampler_index;
  float param0;
  float param1;
};
static_assert(sizeof(UtilityPush) == 32);

// Matches StreamConvertPush in shaders/host/stream_convert_cs.hlsl.
constexpr uint32_t kStreamConvertMaxElements = 8;
// halo3-nx (2026-11-03): a stream of more elements takes several dispatches, 8 elements each (each writes only its own). Halo 3's particles have
// 12: with the limit at 8 they could not be built on the GPU, and every update draw waited for the GPU to read the pool back.
constexpr uint32_t kStreamConvertTotalElements = 16;
struct StreamConvertPush {
  uint32_t source;
  uint32_t source_offset;
  uint32_t dest_offset;
  uint32_t vertices;
  uint32_t guest_stride_words;
  uint32_t host_stride_words;
  uint32_t element_count;
  uint32_t pad;
  uint32_t elements[2 * kStreamConvertMaxElements];
};
static_assert(sizeof(StreamConvertPush) == 96);
// sasrt-nx (2026-11-08, sasrt_gpu_fetch_copy_compute): matches FetchCopyPush in shaders/host/fetch_copy_cs.hlsl; its
// set: the slots' export buffers, the upload chunk, the fetch data buffer.
struct FetchCopyPush {
  uint32_t source;  // 0 / 1 the slots' export buffers, 2 the upload chunk
  uint32_t source_offset;
  uint32_t dest_offset;
  uint32_t words;
};
static_assert(sizeof(FetchCopyPush) == 16);
constexpr uint32_t kFetchCopyBuffers = 4;
// Port 1187 (mf2_nx, renut_gpu_untile): matches GuestUntilePush in shaders/host/guest_untile_cs.hlsl; its set: the upload
// chunk, the slot's rows buffer.
struct GuestUntilePush {
  uint32_t source_offset;
  uint32_t dest_offset;
  uint32_t blocks_w;
  uint32_t blocks_h;
  uint32_t pitch_blocks;
  uint32_t origin;
  uint32_t row_pitch;
  uint32_t format;
};
static_assert(sizeof(GuestUntilePush) == 32);
// stream_convert_cs: the export buffers of the slots come first in its set.
constexpr uint32_t kStreamConvertBuffers = kFramesInFlight + 1;
constexpr uint32_t kStreamConvertMaxStrideWords = 255;

// Matches TargetReadbackPush in shaders/host/target_readback_cs.hlsl.
struct TargetReadbackPush {
  uint32_t texture_index;
  uint32_t width;  // guest pixels
  uint32_t height;
  uint32_t scale_numerator;
  uint32_t scale_denominator;
  uint32_t pad[3];
};
static_assert(sizeof(TargetReadbackPush) == 32);

// What Present scans out: a sampleable host texture and its tracked layout.
struct PresentImage {
  plume::RenderTexture *texture = nullptr;
  plume::RenderTextureLayout *layout = nullptr;  // updated by Present's barriers
  uint32_t descriptor = kInvalidDescriptor;
  uint32_t width = 0;   // full texture size
  uint32_t height = 0;
  uint32_t source_width = 0;   // region to scan out (0 = whole texture)
  uint32_t source_height = 0;
  float gamma = 0.0f;  // banjo-nx (banjo_renut_diag_show_texture): the scan-out's exponent, 0 = the output gamma
  // vivapinata-nx (2026-11-12, vivapinata_present_lut): the texture holds 8-bit unorm channels (a load gives n / 255)
  bool unorm8 = false;
};

using OverlayHook = std::function<void(plume::RenderCommandList *, plume::RenderFramebuffer *,
                                       uint32_t width, uint32_t height)>;

struct VideoState {
  [[gnu::cold]] VideoState();   // port 1447: both in video.cpp, made for size (they run once)
  [[gnu::cold]] ~VideoState();
  std::unique_ptr<plume::RenderInterface> render_interface;
  std::unique_ptr<plume::RenderDevice> device;
  std::unique_ptr<plume::RenderCommandQueue> queue;
  std::string backend_description;

  // Frame ring. command_list aliases command_lists[frame] while one is open.
  std::unique_ptr<plume::RenderCommandList> command_lists[kFramesInFlight];
  std::unique_ptr<plume::RenderCommandFence> fences[kFramesInFlight];
  std::unique_ptr<plume::RenderCommandSemaphore> acquire_semaphores[kFramesInFlight];
  bool submitted[kFramesInFlight] = {};
  UploadRing uploads[kFramesInFlight];
  uint32_t frame = 0;
  plume::RenderCommandList *command_list = nullptr;
  bool list_open = false;
  // banjo-nx (2026-10-19, banjo_deko3d_kick_submit): a slot's frame may record into more lists, submitted at the
  // game's kicks: the list the slot records into now (command_lists[slot] or one of kick_lists[slot]), the kick lists
  // taken in the slot's frame, the list ended at the last kick and not yet submitted (with the cleaner's ticket for
  // its memory), and the draws recorded into the open list.
  static constexpr uint32_t kKickLists = 6;  // banjo-nx (2026-10-20): 3 a frame, 6 with banjo_deko3d_eager_kicks
  std::unique_ptr<plume::RenderCommandList> kick_lists[kFramesInFlight][kKickLists];
  plume::RenderCommandList *slot_list[kFramesInFlight] = {};
  uint32_t kick_lists_used[kFramesInFlight] = {};
  plume::RenderCommandList *pending_list = nullptr;
  uint64_t pending_ticket = 0;
  uint32_t list_draws = 0;
  // Port 164 (banjo_deko3d_progressive_submit): the frame's draws so far and the previous frame's (the piece size).
  uint32_t frame_draws = 0, last_frame_draws = 0;
  // Bumped each time a command list begins; bound state cached against an
  // older value has to be set again.
  uint64_t list_generation = 0;

  // GPU time for the FPS overlay: a timestamp pair around each command list a
  // slot submits in its frame (memexport flushes submit mid-frame), summed
  // once the slot's fence has been waited. Null without query pool support.
  static constexpr uint32_t kTimedLists = 32;
  std::unique_ptr<plume::RenderQueryPool> timestamps[kFramesInFlight];
  uint32_t timed_lists[kFramesInFlight] = {};  // pairs begun in the slot's frame
  bool timing_open = false;                    // the open list wrote its first timestamp
  // Swapchain; present semaphores are per swapchain image (a binary semaphore
  // can only be re-signalled once its image has been re-acquired).
  std::unique_ptr<plume::RenderSwapChain> swap_chain;
  std::vector<std::unique_ptr<plume::RenderFramebuffer>> swap_framebuffers;
  std::vector<std::unique_ptr<plume::RenderCommandSemaphore>> present_semaphores;
  std::atomic<bool> resize_requested{false};

  // Bindless tables, shared by every pipeline layout.
  std::unique_ptr<plume::RenderDescriptorSet> texture_set;
  std::unique_ptr<plume::RenderDescriptorSet> sampler_set;
  std::vector<bool> texture_slot_used;
  uint32_t texture_slots_in_use = 0;  // dynamic slots taken (TextureSlotsInUseLocked)
  // ssasr-nx (2026-12-01, the Sunshine Tour shader work): each slot's level-0 query size (what the texture size buffer
  // has for it: width, height, depth or layers; deko3d only, zeros elsewhere), and a count of the changes to it
  // (TextureSlotDimsLocked, render/draw.cpp's stacked layer counts and texel step sizes).
  std::vector<std::array<uint32_t, 3>> texture_slot_dims;
  // (texture_slot_dims_epoch: g_texture_slot_dims_epoch since 2026-12-09)
  // pgr4-nx (2026-12-08, A/B 503): per slot, whether its width and height are known and at most 16384 (the texel step
  // words' test at scale code 0), kept with the sizes (TextureSlotDimsOk: one byte read instead of a call a word).
  // Port 1617 (host code round 2, 2026-12-27): a bit a slot (8,192 slots in 16 cache lines), not a byte (128 lines, one read cold by
  // most draws with another texture).
  std::vector<uint64_t> texture_slot_dims_ok;
  std::vector<bool> sampler_slot_used;
  std::unique_ptr<plume::RenderTexture> null_texture;
  std::unique_ptr<plume::RenderTextureView> null_texture_view;
  std::unique_ptr<plume::RenderTexture> null_texture_3d;
  std::unique_ptr<plume::RenderTextureView> null_texture_3d_view;
  std::unique_ptr<plume::RenderTexture> null_texture_cube;
  std::unique_ptr<plume::RenderTextureView> null_texture_cube_view;
  // banjo-nx: banjo_renut_diag_poison_slots' magenta texture, which slots given back point at (null without the key).
  std::unique_ptr<plume::RenderTexture> poison_texture;
  std::unique_ptr<plume::RenderTextureView> poison_texture_view;
  bool null_texture_initialized = false;
  // ssasr-nx (2026-12-01, the Sunshine Tour shader work): the GPU's reciprocal table (rcp_table_cs), dispatched in the
  // first command list and read once its slot's frame has run (plume::Deko3DSetRcpTable).
  bool rcp_table_requested = false;
  int rcp_table_slot = -1;
  std::unique_ptr<plume::RenderBuffer> rcp_table_buffer;
  std::unique_ptr<plume::RenderDescriptorSet> rcp_table_set;
  std::unique_ptr<plume::RenderBuffer> rcp_mantissa_buffer;
  std::unique_ptr<plume::RenderDescriptorSet> rcp_mantissa_set;
  std::unique_ptr<plume::RenderSampler> linear_clamp_sampler;
  std::unique_ptr<plume::RenderSampler> linear_border_sampler;
  std::unique_ptr<plume::RenderSampler> point_clamp_sampler;

  // Renderer-owned pipelines (overlay, present).
  std::unique_ptr<plume::RenderPipelineLayout> utility_layout;
  std::unique_ptr<plume::RenderShader> present_vs;
  std::unique_ptr<plume::RenderShader> present_ps;
  std::unique_ptr<plume::RenderPipeline> present_pipeline;
  // vivapinata-nx (2026-11-12, vivapinata_present_lut): present_lut_ps.hlsl's (none: the plain one)
  std::unique_ptr<plume::RenderShader> present_lut_ps;
  std::unique_ptr<plume::RenderPipeline> present_lut_pipeline;
  float output_gamma = 1.0f;
  // The guest texture the last Swap scanned out; stall presents (the guest not
  // presenting for a while) show it again rather than a black frame.
  uint32_t last_front_buffer = 0;
  // Depth resolves (draw.cpp): [0] single-sampled source, [1] multisampled.
  std::unique_ptr<plume::RenderShader> depth_resolve_ps[2];
  std::unique_ptr<plume::RenderShader> resolve_copy_ps;  // banjo-nx (2026-10-18): DrawResolveCopy
  std::unique_ptr<plume::RenderShader> stencil_from_colour_ps;  // port 550: EdramStencilFromColourLocked
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> resolve_copy_pipelines;  // by format
  // Port 752 (renut_ms_resolve_draw; made only with it): [0] 2x, [1] 4x; the pipelines by format * 2 + (1 for 2x).
  std::unique_ptr<plume::RenderShader> resolve_ms_ps[4];  // 2, 4 and (port 1974) 8 samples; 3: 8 by the filter (port 1982)
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> resolve_ms_pipelines;
  // halo3-nx (2026-11-03): SyncColorViewLocked's, by the target's format.
  std::unique_ptr<plume::RenderShader> view_fp10_encode_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> view_fp10_encode_pipelines;
  // asura-nx (asura_renut_view_sync_32bpp): the other 32bpp EDRAM pairs, by the target's format; made only with the
  // key on.
  std::unique_ptr<plume::RenderShader> view_fp10_encode_1x_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> view_fp10_encode_1x_pipelines;
  std::unique_ptr<plume::RenderShader> view_fp10_decode_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> view_fp10_decode_pipelines;
  std::unique_ptr<plume::RenderShader> view_fp10_decode_m0_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> view_fp10_decode_m0_pipelines;
  // S4ep2-XBLA-nx (s4ep2_view_sync_32float, with asura_renut_view_sync_32bpp): the 32_FLOAT pairs, by the target's
  // format; made only with both keys on.
  std::unique_ptr<plume::RenderShader> s4ep2_view_bits_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> s4ep2_view_bits_pipelines;
  // blur-nx (2026-11-10, port 76; its key 216: blur_renut_sample_grid_resolve) and its pipelines by destination format.
  std::unique_ptr<plume::RenderShader> sample_grid_resolve_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> sample_grid_pipelines;
  // blur-nx (2026-11-11, port 76; its key 220: blur_renut_edram_inherit): the source / destination sample forms, and the
  // pipelines by destination format and both sample counts.
  std::unique_ptr<plume::RenderShader> edram_inherit_ps;
  std::unique_ptr<plume::RenderShader> edram_inherit_src_ms_ps;
  std::unique_ptr<plume::RenderShader> edram_inherit_dst_ms_ps;
  std::unique_ptr<plume::RenderShader> edram_inherit_ms_ms_ps;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> edram_inherit_pipelines;
  std::unique_ptr<plume::RenderPipeline> depth_resolve_pipeline[2];
  // banjo-nx (2026-10-19, banjo_renut_depth_words_lazy): the same with the words target's writes masked off.
  std::unique_ptr<plume::RenderPipeline> depth_resolve_float_pipeline[2];
  // sasrt-nx (2026-11-08, sasrt_gpu_depth_resolve_float_ps): the single-sampled depth-only pipeline with the float-only
  // shader (depth_resolve_float_ps).
  std::unique_ptr<plume::RenderShader> sasrt_depth_float_ps;
  std::unique_ptr<plume::RenderPipeline> sasrt_depth_float_pipeline;
  std::unique_ptr<plume::RenderShader> depth_float_ms_ps;  // port 1290 (renut_depth_resolve_ms_float_ps): multisampled
  std::unique_ptr<plume::RenderPipeline> depth_float_ms_pipeline;
  std::unique_ptr<plume::RenderPipeline> depth_float_ms_only_pipeline;  // port 1531 (renut_depth_resolve_ms_one_target): one target
  // dmc_devil-nx (e3cbf45e, its A/B 261): the same with one target, the float alone (a framebuffer of the destination
  // only, no words target bound). Made only with dmc_gpu_depth_resolve_float_only_fb on (render/draw.cpp's
  // ResolveDepth); null otherwise, which leaves every depth resolve as before.
  std::unique_ptr<plume::RenderPipeline> sasrt_depth_float_only_pipeline;
  // Host mip levels of scaled resolve destinations (textures.cpp); null when
  // it failed to build, which leaves them single-level.
  std::unique_ptr<plume::RenderShader> texture_mip_ps;
  // Expands rectangle-list draws (pipeline.cpp); null without geometry shader
  // support, which leaves them drawn as triangle lists.
  std::unique_ptr<plume::RenderShader> rectangle_list_gs;
  // Expands point-list draws into point sprites (pipeline.cpp); null like
  // rectangle_list_gs, which leaves them single-pixel points.
  std::unique_ptr<plume::RenderShader> point_sprite_gs;
  // ilomilo-nx (2026-11-25, ilomilo_renut_gs_no_clip): the two without the clip distance, for the draws whose vertex
  // shader writes none (pipeline.cpp); null when the key is off or without geometry shader support.
  std::unique_ptr<plume::RenderShader> rectangle_list_noclip_gs;
  std::unique_ptr<plume::RenderShader> point_sprite_noclip_gs;
  // Port 1148 (gracemeria-nx, renut_point_lean_gs): point sprites with the fog and the point coordinate alone, for pixel
  // shaders that read no other interpolator (pipeline.cpp); null when the key is off or not on deko3d.
  std::unique_ptr<plume::RenderShader> point_sprite_lean_gs;
  std::unique_ptr<plume::RenderShader> point_sprite_lean_noclip_gs;

  // Layout of the recompiled guest shaders (see pipeline.h).
  std::unique_ptr<plume::RenderPipelineLayout> draw_layout;
  // Memexport (see draw.cpp), per slot: the buffer shader exports store to
  // (root UAV / device address), and the readback buffer their results are
  // copied into. A slot's results reach guest memory once its fence is waited.
  std::unique_ptr<plume::RenderBuffer> memexport_buffer[kFramesInFlight];
  uint64_t memexport_capacity[kFramesInFlight] = {};
  std::unique_ptr<plume::RenderBuffer> memexport_readback[kFramesInFlight];
  uint64_t memexport_readback_capacity[kFramesInFlight] = {};
  // Seeds from the slot's own earlier windows pass through here (a buffer
  // cannot be copied into itself); allocated linearly through the slot's frame.
  std::unique_ptr<plume::RenderBuffer> memexport_scratch[kFramesInFlight];
  uint64_t memexport_scratch_capacity[kFramesInFlight] = {};
  uint64_t memexport_scratch_used[kFramesInFlight] = {};
  // Vertex streams built on the GPU from export windows (stream_convert_cs;
  // draw.cpp): null when the pipeline could not be made, and draws wait for
  // the exports instead. The set is replaced, never rewritten, when the
  // buffers change (earlier dispatches of the slot still use it).
  std::unique_ptr<plume::RenderPipelineLayout> stream_convert_layout;
  std::unique_ptr<plume::RenderShader> stream_convert_cs;
  std::unique_ptr<plume::RenderPipeline> stream_convert_pipeline;
  std::unique_ptr<plume::RenderDescriptorSet> stream_convert_set;
  const plume::RenderBuffer *stream_convert_set_buffers[kStreamConvertBuffers] = {};
  // sasrt-nx (2026-11-08, sasrt_gpu_fetch_copy_compute; deko3d only): the fetch data copies on the 3D engine
  // (fetch_copy_cs; draw.cpp UploadVertexFetchData). A set per slot, replaced (never rewritten) when its buffers change.
  std::unique_ptr<plume::RenderPipelineLayout> fetch_copy_layout;
  std::unique_ptr<plume::RenderShader> fetch_copy_cs;
  std::unique_ptr<plume::RenderPipeline> fetch_copy_pipeline;
  std::unique_ptr<plume::RenderDescriptorSet> fetch_copy_set[kFramesInFlight];
  const plume::RenderBuffer *fetch_copy_set_buffers[kFramesInFlight][kFetchCopyBuffers] = {};
  // sasrt-nx (2026-11-08, sasrt_gpu_fetch_copy_compute): the memexport windows' seeds (draw.cpp PrepareMemExportLocked)
  // through fetch_copy_cs too: the set whose destination is the slot's export buffer.
  std::unique_ptr<plume::RenderDescriptorSet> seed_copy_set[kFramesInFlight];
  std::unique_ptr<plume::RenderDescriptorSet> readback_copy_set[kFramesInFlight];  // sasrt_gpu_readback_compute
  const plume::RenderBuffer *readback_copy_set_buffers[kFramesInFlight][kFetchCopyBuffers] = {};
  const plume::RenderBuffer *seed_copy_set_buffers[kFramesInFlight][kFetchCopyBuffers] = {};
  std::unique_ptr<plume::RenderDescriptorSet> pending_copy_set[kFramesInFlight];  // port 1145: renut_gpu_pending_seed_compute
  const plume::RenderBuffer *pending_copy_set_buffers[kFramesInFlight][kFetchCopyBuffers] = {};
  uint64_t pending_copy_set_sizes[kFramesInFlight][kFramesInFlight] = {};
  // Port 1187 (mf2_nx, renut_gpu_untile; render/gpu_untile.cpp; deko3d only, null with the key off): the untile's pipeline,
  // each slot's set (replaced, never rewritten), its rows buffer and, for the verify, that buffer's readback.
  std::unique_ptr<plume::RenderPipelineLayout> guest_untile_layout;
  std::unique_ptr<plume::RenderShader> guest_untile_cs;
  std::unique_ptr<plume::RenderPipeline> guest_untile_pipeline;
  std::unique_ptr<plume::RenderDescriptorSet> guest_untile_set[kFramesInFlight];
  const plume::RenderBuffer *guest_untile_set_buffers[kFramesInFlight][2] = {};
  std::unique_ptr<plume::RenderBuffer> guest_untile_rows[kFramesInFlight];
  uint64_t guest_untile_rows_bytes[kFramesInFlight] = {};
  uint64_t guest_untile_rows_used[kFramesInFlight] = {};
  uint32_t guest_untile_idle[kFramesInFlight] = {};
  std::unique_ptr<plume::RenderBuffer> guest_untile_readback[kFramesInFlight];
  uint64_t guest_untile_readback_bytes[kFramesInFlight] = {};
  std::unique_ptr<plume::RenderBuffer> exported_streams[kFramesInFlight];
  uint64_t exported_streams_capacity[kFramesInFlight] = {};
  uint64_t exported_streams_used[kFramesInFlight] = {};
  // Vertex fetch data (vfetchMemory / vfetchBound) some of whose buffers are
  // copied from export windows on the GPU (UploadVertexFetchData).
  std::unique_ptr<plume::RenderBuffer> gpu_fetch_data[kFramesInFlight];
  uint64_t gpu_fetch_data_capacity[kFramesInFlight] = {};
  uint64_t gpu_fetch_data_used[kFramesInFlight] = {};
  // Render target readback for the CPU (target_readback_cs; draw.cpp
  // ReadRenderTargetLocked): null when it could not be made.
  std::unique_ptr<plume::RenderPipelineLayout> target_readback_layout;
  std::unique_ptr<plume::RenderShader> target_readback_cs;
  std::unique_ptr<plume::RenderPipeline> target_readback_pipeline;
#if defined(NFSMW_MOTOR_BASE)
  // nfsmw-nx (2026-12-09, Deko3D-NFSMW's of 2026-12-08, nfsmw_tapados): the scene's depth reduced for the CPU
  // (depth_reduce_cs, in target_readback_layout; render/draw.cpp TapadosReducirLocked): null when it could not be made.
  std::unique_ptr<plume::RenderShader> depth_reduce_cs;
  std::unique_ptr<plume::RenderPipeline> depth_reduce_pipeline;
#endif
  // sasrt-nx (2026-11-08, sasrt_gpu_texel_readback_compute; deko3d only): a 1x1 float resolve's texel for the CPU
  // (texel_readback_cs, in target_readback_layout).
  std::unique_ptr<plume::RenderShader> texel_readback_cs;
  std::unique_ptr<plume::RenderPipeline> texel_readback_pipeline;
  // ssasr-nx (2026-12-01, deko3d only): the GPU's reciprocals of 1 .. 16384 (render/draw.cpp RequestRcpTableLocked).
  std::unique_ptr<plume::RenderShader> rcp_table_cs;
  std::unique_ptr<plume::RenderPipeline> rcp_table_pipeline;
  // ssasr-nx (2026-12-01, the second set): the GPU's reciprocal of every significand and its test values
  // (rcp_mantissa_cs; plume::Deko3DGpuRcp).
  std::unique_ptr<plume::RenderShader> rcp_mantissa_cs;
  std::unique_ptr<plume::RenderPipeline> rcp_mantissa_pipeline;
  // ssasr-nx (2026-12-01, the present work): the scan-out through the gamma table by the compute engine (present_lut_cs,
  // ssasr_present_compute): its layout and pipeline, a storage descriptor for each swapchain image and a table buffer and
  // set for each frame slot (the table version each holds); the check's target, framebuffer, readbacks and the slot
  // whose check waits.
  std::unique_ptr<plume::RenderShader> present_lut_cs;
  std::unique_ptr<plume::RenderPipelineLayout> present_cs_layout;
  std::unique_ptr<plume::RenderPipeline> present_cs_pipeline;
  std::vector<uint32_t> present_cs_image_slots;  // a bindless slot for each swapchain image, its load / store descriptor
  std::vector<bool> present_cs_image_written;   // the slot's descriptor is the image's (cleared at each swapchain build)
  std::unique_ptr<plume::RenderBuffer> present_cs_table[kFramesInFlight];
  std::unique_ptr<plume::RenderDescriptorSet> present_cs_table_set[kFramesInFlight];
  uint32_t present_cs_table_version[kFramesInFlight] = {};
  std::unique_ptr<plume::RenderTexture> present_check_target;
  std::unique_ptr<plume::RenderFramebuffer> present_check_framebuffer;
  std::unique_ptr<plume::RenderBuffer> present_check_readback[2];
  uint32_t present_check_width = 0, present_check_height = 0, present_check_row = 0;
  int present_check_slot = -1;
  std::unique_ptr<plume::RenderDescriptorSet> texel_readback_set[kFramesInFlight];
  const plume::RenderBuffer *texel_readback_set_buffer[kFramesInFlight] = {};

  // Destruction deferred until the slot's fence has been waited.
  std::vector<std::unique_ptr<plume::RenderTexture>> retired_textures[kFramesInFlight];
  std::vector<std::unique_ptr<plume::RenderTextureView>> retired_views[kFramesInFlight];
  std::vector<std::unique_ptr<plume::RenderBuffer>> retired_buffers[kFramesInFlight];
  std::vector<std::unique_ptr<plume::RenderFramebuffer>> retired_framebuffers[kFramesInFlight];
  std::vector<std::unique_ptr<plume::RenderDescriptorSet>> retired_sets[kFramesInFlight];
  // blur-nx (2026-11-17, audit #4, blur_renut_texture_pool): render-target images given back by Retire, by the slot of
  // the frame that last used them, and the images whose frame has finished, kept for Create to reuse (no new image,
  // no GPU address mapping: 65 a second, 24 ms of the render thread in Blur's race).
  struct PooledTexture {
    plume::RenderTextureDesc desc;
    std::unique_ptr<plume::RenderTexture> texture;
    uint64_t bytes = 0;
  };
  std::vector<PooledTexture> retired_pool[kFramesInFlight];
  std::vector<PooledTexture> texture_pool;  // oldest first
  uint64_t texture_pool_bytes = 0;
  // Counted on the render thread, read and reset by the 10 s report (the game thread): atomics.
  std::atomic<uint64_t> texture_pool_hits{0}, texture_pool_misses{0}, texture_pool_dropped{0};
  std::atomic<uint64_t> texture_pool_kept{0}, texture_pool_kept_bytes{0};
  std::vector<uint32_t> retired_texture_slots[kFramesInFlight];

  OverlayHook overlay_hook;

  std::mutex mutex;
  bool host_ready = false;   // device + swapchain + utility pipelines
  bool guest_ready = false;  // guest D3D device created on top of it
  std::atomic<uint32_t> guest_device{0};
  // steady_clock milliseconds of the last guest Swap presentation.
  std::atomic<int64_t> last_guest_present_ms{0};
  std::atomic<bool> shutting_down{false};
};

// The renderer's state (constructed on first use). banjo-nx (2026-10-19): inline, a pointer load after the first call.
// Port 1443 (host code round, 2026-12-27): the first call's part cold, so that every user's code goes straight on.
extern VideoState *g_state;
[[gnu::cold, gnu::noinline]] VideoState &StateSlow();
inline VideoState &State() {
  VideoState *s = g_state;
  if (s) [[likely]]
    return *s;
  return StateSlow();
}

// pgr4-nx (2026-12-09): the slots' dims epoch (Video::TextureSlotDimsEpochLocked): moved by any slot's size change;
// never reset (a new VideoState keeps counting), so a kept answer never meets an old number again.
// pgr3-nx (2026-12-02, the per-draw batch's #119, pgr3_fills_off_thread): 'work' (guest reads that write upload memory:
// the kick's vertex conversions) run on the ring cleaner's thread, ahead of the upload ranges handed to it after this
// call (those are cleaned only once it is done). Returns its number for render_thread::NoteDeferredReads; 0 (nothing
// queued: the caller runs it) without the ring cleaner.
uint64_t QueueBackgroundReads(std::function<void()> &&work);
// tabletennis-nx (2026-12-29, tt_kick_one_wake): around a kick's flush and Video::KickLocked, under State().mutex: the ring cleaner's thread is
// woken once for what they hand over.
struct KickHandOver {
  KickHandOver();
  ~KickHandOver();
  KickHandOver(const KickHandOver &) = delete;
  KickHandOver &operator=(const KickHandOver &) = delete;
  bool on = true;
};
// renut-ultimate (audit, 2026-12-15): returns once every work handed to QueueBackgroundReads is done (those not started are
// run here). Before the render thread itself writes guest memory they may read (a memory export's results), or frees
// host memory they may read (the kept exports).
void WaitBackgroundReads();

class Video {
public:
  // UI thread. Creates the plume device, swapchain and renderer pipelines.
  // Idempotent; safe before the guest runtime exists.
  static bool CreateHostDevice();
  static bool HostReady();

  // Stops recording/presenting. Resources are intentionally leaked at exit.
  static void BeginShutdown();

  static plume::RenderDevice *Device();

  // Called from the UI thread on window resize; applied at the next present.
  static void RequestResize();

  static void SetOverlayHook(OverlayHook hook);

  // Guest D3DDevice_Swap: scan out 'image' (nullptr = no guest image this
  // frame) plus the overlay, submit and present.
  // Port 957: 'swap' (the guest's Swap ordinal; 0: none) asks the present for display_sync's cadence hold just before the image is queued.
  static void Present(const PresentImage *image, uint64_t swap = 0);
  // banjo-nx (2026-10-20, banjo_renut_game_gamma): the device's corrected gamma ramp at a Swap (768 big-endian words,
  // red, green, blue: the 10-bit entry << 6, d3d/hooks/device.cpp StoreGamma); the present applies it when the key is
  // on. Any thread.
  static void NoteGameGamma(const uint8_t *ramp, bool piecewise);  // halo3-nx: piecewise, D3DDevice_SetPWLGamma's form
  // banjo-nx (2026-10-20, input latency): the guest Swap the next present ends (the render thread, right before it),
  // and banjo_deko3d_latency_trim's 10 s report line (empty when off).
  static void NotePresentingSwap(uint64_t swap);
  static std::string LatencyTrimReport();
  // pgr4-nx (2026-12-07, renut_present_cpu_acquire; backend/present.cpp): the render thread's waits at its presents, the
  // 10 s line (atomics: any thread; empty with no present).
  static std::string PresentWaitReport();
  // Port 1821 (renut_direct_wait_outside): until the display has the next present's image ready, without the renderer's lock or turn (the
  // Swap's thread in the direct mode, before the frame's present). Takes nothing: the present asks for the image as ever.
  static void WaitForDisplay();
  // banjo-nx (2026-10-19, latency batch 3, renut_engine/display_sync.cpp): the guest presents so far, and whether the
  // GPU has finished the frame of the 'index'-th (1-based): 1 yes, 0 not yet, -1 unknown (no such present, or a back
  // end without fence copies). Any thread; PresentDone never waits.
  static uint64_t PresentCount();
  static int PresentDone(uint64_t index);

  // UI pump: presents just the overlay whenever the guest is not presenting
  // (before it starts, and while it stalls in loads or movie decode), so the
  // overlay stays usable. Skips the tick instead of waiting when the renderer
  // is busy.
  static void PresentOverlayOnly();

  // The guest D3DDevice (guest VA) created by the Direct3D_CreateDevice hook.
  static void SetGuestDevice(uint32_t device_va);
  static uint32_t GuestDevice();

  // --- Callers must hold State().mutex for everything below. ---

  // Opens the current frame's command list if it is not open yet.
  // Port 1443: the open list is the usual answer, in line (asked at every draw, clear, copy and upload).
  static bool EnsureCommandListLocked() {
    if (State().list_open) [[likely]]
      return true;
    return OpenCommandListLocked();
  }
  static bool OpenCommandListLocked();
  // banjo-nx (2026-10-19, banjo_deko3d_kick_submit / banjo_deko3d_ring_cleaner): the game kicked its ring and its
  // fills are done (QueueKickFlush): the upload ring written so far goes to the cleaner, the list ended at the last
  // kick to the GPU, and the open list ends here when it holds enough draws. And a draw recorded into the open list.
  // Port 1885, 'leaves': a kick that sends and ends no list leaves a little of what was written to the next one.
  static void KickLocked(bool leaves = false);
  static void NoteDrawLocked() {  // port 1443: in line (two counts)
    auto &s = State();
    ++s.list_draws;
    ++s.frame_draws;  // port 164
  }
  // pgr4-nx (2026-12-09, the inlining pass): both inline (State() is; they were calls into video.cpp).
  static plume::RenderCommandList *CommandListLocked() { return State().command_list; }
  static UploadRing &UploadsLocked() {
    auto &s = State();
    return s.uploads[s.frame];
  }

  // blur-nx (2026-11-17, audit #4, blur_renut_texture_pool): a render-target image given back (reused once the in-flight
  // frames are done with it), and one of the same description taken from the pool (null: none there; make one).
  static void RetirePooledLocked(std::unique_ptr<plume::RenderTexture> texture, const plume::RenderTextureDesc &desc);
  static std::unique_ptr<plume::RenderTexture> TakePooledLocked(const plume::RenderTextureDesc &desc);
  static std::string TexturePoolReportLocked();
  // renut-ultimate (2026-11-17, port 148): the pool's images destroyed now (memory pressure: textures.cpp's
  // EvictColdTexturesLocked). They are out of every frame in flight already (DrainSlot put them there). The number gone.
  static size_t DropTexturePoolLocked();
  static uint32_t AllocateTextureSlotLocked();
  static void SetTextureSlotLocked(uint32_t slot, plume::RenderTexture *texture,
                                   plume::RenderTextureView *view);
  // Rewritten to the null texture once the in-flight frames are done with it.
  static void FreeTextureSlotLocked(uint32_t slot);
  // ssasr-nx (2026-12-01): slot's level-0 query size as the shaders' texture size buffer has it (3 words; zeros for a
  // slot out of range or off deko3d), and a count that changes whenever any slot's size does.
  static const uint32_t *TextureSlotDimsLocked(uint32_t slot);
  // pgr4-nx (2026-12-08, A/B 503): the slots' TextureSlotDimsOk bits (port 1617: slot s is bit s % 64 of word s / 64) and the
  // slots' count (render thread; valid once the null textures are made).
  static const uint64_t *TextureSlotDimsOkLocked(uint32_t &count);
  // pgr4-nx (2026-12-09, the inlining pass): inline, g_texture_slot_dims_epoch (above the class): the fast draw's
  // spec test called into video.cpp for it at every draw (152 bytes with State()'s guard; 563 measured
  // -0.77 % for the call left out by another route).
  static uint64_t TextureSlotDimsEpochLocked() { return g_texture_slot_dims_epoch; }
  // The bindless texture slots taken (freed ones count until the in-flight
  // frames are done with them).
  static uint32_t TextureSlotsInUseLocked();

  static void RetireLocked(std::unique_ptr<plume::RenderTexture> texture);
  static void RetireLocked(std::unique_ptr<plume::RenderTextureView> view);
  static void RetireLocked(std::unique_ptr<plume::RenderBuffer> buffer);
  static void RetireLocked(std::unique_ptr<plume::RenderFramebuffer> framebuffer);
  // Empties 'framebuffer' (one about to be made again): retired, or destroyed with renut_retire_replaced_framebuffers off.
  static void DropFramebufferLocked(std::unique_ptr<plume::RenderFramebuffer> &framebuffer);
  static void RetireLocked(std::unique_ptr<plume::RenderDescriptorSet> set);

  // Records an RGBA8 upload into 'texture' (mip 0) through the frame's upload ring.
  static bool UploadRGBA8Locked(plume::RenderTexture *texture, uint32_t width,
                                uint32_t height, const uint8_t *rgba);
};

} // namespace renut::gpu

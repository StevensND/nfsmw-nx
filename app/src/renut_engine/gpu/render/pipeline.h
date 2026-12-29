/**
 * @file    gpu/render/pipeline.h
 * @brief   The pipeline layout of the recompiled guest shaders and the
 *          pipeline cache.
 *
 * Binding contract (shader_common.h, RENUT_RECOMP):
 *   set 0/1/2  bindless Texture2D / Texture3D / TextureCube (one shared table)
 *   set 3      bindless samplers
 *   set 4      the texture table again, as Texture2DArray (stacked textures)
 *   D3D12      b0/b1/b2 space4 root CBVs: VS constants, PS constants,
 *              SharedConstants; t0 space5 root SRV: this draw's vertex fetch
 *              data (ByteAddressBuffer)
 *   Vulkan     push constants: the three constant buffers' device addresses;
 *              vertex fetch data is read through its address in
 *              SharedConstants
 */
#pragma once

#include <atomic>
#include <cstdint>

#include <plume_render_interface.h>

#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/backend/video.h"

struct ShaderCacheEntry;

namespace renut::gpu {

constexpr uint32_t kDrawRootVertexConstants = 0;
constexpr uint32_t kDrawRootPixelConstants = 1;
constexpr uint32_t kDrawRootSharedConstants = 2;
constexpr uint32_t kDrawRootVertexFetchData = 3;
constexpr uint32_t kDrawRootMemExport = 4;  // u0 space6, the memexport buffer

struct DrawPushConstants {
  uint64_t vertex_constants;
  uint64_t pixel_constants;
  uint64_t shared_constants;
};

// banjo-nx: sets 5-7 of the draw layout on Vulkan, one dynamic uniform buffer each (render/upload_ring.h): the
// vertex shader's float constants, the pixel shader's, SharedConstants.
constexpr uint32_t kVertexConstantsSet = 5;
constexpr uint32_t kPixelConstantsSet = 6;
constexpr uint32_t kSharedConstantsSet = 7;

bool BuildDrawLayout(VideoState &s);

// Everything a pipeline is built from. Compared and hashed as raw bytes, so
// it is always zero-initialised before filling.
struct PipelineKey {
  const void *vertex_shader;  // ShaderCacheEntry (static, unlike the host shader objects)
  const void *pixel_shader;   // ShaderCacheEntry, nullptr without a pixel shader
  uint64_t layout_hash;       // the declaration's host input layout
  plume::RenderPrimitiveTopology topology;
  plume::RenderFormat color_formats[d3d::kMaxRenderTargets];
  plume::RenderFormat depth_format;
  uint32_t color_count;
  uint32_t samples;
  uint32_t blend_control[d3d::kMaxRenderTargets];
  uint32_t color_mask;
  uint32_t depth_control;
  uint32_t stencil_ref_mask;
  uint32_t stencil_ref_mask_bf;
  uint32_t mode_control;
  uint32_t alpha_to_coverage;
  uint32_t per_instance_streams;  // tessellated draws: vertex streams are per instance
  uint32_t rectangle_list;        // triangle list expanded by rectangle_list_gs
  uint32_t point_sprite;          // point list expanded by point_sprite_gs
  // banjo-nx (banjo_gpu_bool_spec, package 27): the bool constants the two shaders test, as their specialization
  // constants 1000 + N (N the unified index: vertex shader bools 0-127, pixel shader bools 128-255; banjo_bool_spec.h in
  // the translator), and the draw's values of them. All zero: the generic pipeline, whose shaders read every bool at run
  // time (as before). A specialised key not built yet draws with the generic one while a prebuild worker builds it.
  uint32_t bool_mask[8];
  uint32_t bool_values[8];
  // banjo-nx (banjo_gpu_blend_skip, package 27): the pixel shader's specialization constant 900 (BlendSkipMode).
  uint32_t blend_skip;
  // banjo-nx (banjo_gpu_output_trim, package 28): the pixel shader's specialization constant 901 (OutputTrimMask).
  uint32_t output_trim;
  // banjo-nx (banjo_deko3d_alpha_spec, 2026-10-18): the alpha test's compare function + 1 (SharedConstants.
  // alpha_test_func; 8 = always, the test off), the pixel shader's specialization constant 903 (tools/deko3d_glsl_opt.py,
  // pass alpha); 0 = read at run time. Like the bools: a key with it not built yet draws with the generic one (0).
  uint32_t alpha_func;
  // Bits 0-2 the in-run A/B's off halves (draw.cpp); halo3-nx: bits 4-7 the targets of the guest's gamma format, bits 8-31 the
  // targets' colour exponent biases (6 bits each). The key is compared and hashed as bytes.
  // sasrt-nx (2026-11-08, sasrt_gpu_clip_spec): bit 3 set: the draw's vertex shader writes its user clip distance (a
  // plane is set, or the key is off); clear: constant 929 = 0 and the clip slot off. Lists made before have it clear.
  uint32_t reserved;
  // vivapinata-nx (2026-11-03, banjo-nx's banjo_gpu_fetch_spec): a tessellated draw's own values for its vertex shader: the type
  // words of its first four bound fetches + 1 as constants 920-923, the patch kind (SharedConstants.tessellation[0]) + 1 as 904.
  // 0: read at run time (every other draw). Like the bools: a key not built yet draws with the generic one.
  uint32_t fetch_types[4];
  uint32_t tess_kind;
  // renut-ultimate (port 44, 2026-11-08; sasrt-nx's sasrt_gpu_plain_fetches, was fetch_pad, 0): the pixel shader's
  // constant 926, bit r for each fetch constant it samples whose words have no signs, gamma or exponent adjust
  // (render/draw.cpp PlainFetchMask; tools/deko3d_glsl_opt.py pass plainfetch). 0: read at run time. Like the bools: a
  // key not built yet draws with the generic one. Kept in the list's key as before (the field's place and the key's size
  // are the same).
  uint32_t fetch_pad;
  // sasrt-nx (2026-11-08, the third GPU round; list version 6): the draw's values its shaders read at run time, as
  // specialization constants (render/draw.cpp SasrtSpecWordsOf; 0: read at run time, the generic pipeline a key not built
  // yet draws with):
  //   [0] the vertex shader's 932: bit 0 set: bit 1 is screen_space != 0; bit 2 set: bit 3 is depth_remap[0] != 0
  //   [1] [2] [3] the pixel shader's 934 935 936: bit 31 set: bit r is fetch constant r's 3D word's stacked / layer
  //       filter / Z wrap bit
  //   [4] the vertex shader's 937: bit i set: fetch slot 64 + i's byte order is in [5] (938, i < 16) or [6] (939),
  //       two bits at 2 * (i % 16)
  //   [7] the pixel shader's 910 (32 registers at most) when bit 0 (sasrt_gpu_gpr_cap) or bit 1 (sasrt_gpu_gpr_cap_filter)
  //   [8] the vertex shader's 940: bit r set: float constant r (r < 31) is an export address register whose z word (as
  //       the shader's constant buffer has it) is [9], [10] or [11] (941-943) by its order among the set bits
  //   [12]-[19] the fifth round (2026-11-09): fetch constants 0-7's conversion words (950-957, 16 bits each) and their 3D
  //       (958-965) and cube (966-973) exponents (8 bits each)
  //   [20]-[27] ssasr-nx (2026-11-30, ssasr_gpu_fetch_conversion_hi; list version 8): the same for fetch constants 8-15:
  //       [20]-[23] the conversion words (constants 1308-1315), [24]-[25] the 3D exponents (1324-1331), [26]-[27] the
  //       cube exponents (1340-1347). The race's pixel shaders read fetch constant 12 (the stacked shadow texture, ~25
  //       samples a pixel) and 14-15 at run time: 5,799 of SSASR's 6,337.
  //   [28]-[33] ssasr-nx (2026-11-30, ssasr_gpu_fetch_scale_spec; list version 8): the texture words' resolution scale
  //       codes (bits 26-28) of fetch constants 0-15, 4 bits a fetch constant (bit 3 set: known, bits 0-2 the code):
  //       [28] [29] the 2D words of 0-7 / 8-15 (constants 1350 / 1351), [30] [31] the 3D words (1352 / 1353), [32] [33]
  //       the cube words (1354 / 1355). Read at run time otherwise whenever the draw is not at 1x (sasrt_gpu_one_x folds
  //       only then): a seven-way select at each fetch, at 612 and 837 lines in every draw.
  //   [34] ssasr-nx (2026-11-30, the shader census; list version 8): for the pixel shader, bit 0 set: its constant 1360
  //       = 1, the texel step keeps its size round trip (ssasr_gpu_size_roundtrip off or A/B 312's off half; tools/
  //       deko3d_glsl_opt.py pass sizert; clear, the default: without it where the code is known 0); bit 2 set: its
  //       constant 1378 = 1, the draw's pixel origin is (0, 0) (ssasr_gpu_pixel_origin_spec, A/B 313; pass porigin)
  //   [35] the vertex shader's constant 1377: bit 0 set, tessellation[3] (what the host vertex index lacks) is 0
  //       (ssasr_gpu_base_index_spec, A/B 314; pass vfetch)
  uint32_t sasrt_words[36];
  // ssasr-nx (2026-11-30, the shader census; list version 8): the vertex shader's bound fetches (vfetchBound: inputs the
  // declaration places; render/draw.cpp BoundSpecWords, tools/deko3d_glsl_opt.py pass vfetch) as the draw has them, 0:
  // read at run time (the generic pipeline). Constant 1361 + k for bound fetch k: bits 0-4 the fetch index - 64 with bit
  // 5 (ssasr_gpu_vfetch_index, A/B 308); the offset (bits 8-15) and stride (16-23) in dwords with bit 6
  // (ssasr_gpu_vfetch_layout, A/B 309); the fetch slot's byte order (24-25) with bit 7 (ssasr_gpu_vfetch_order, A/B 310),
  // and bit 27 with it: the order's selects folded (ssasr_gpu_vfetch_order_select, A/B 315).
  uint32_t bound_fetch_words[16];
  // The type words + 1 of bound fetches 4-15 (fetch_types has 0-3): the generic fetch's switch over fifteen formats
  // becomes one format's decode, as 920-923 do for 0-3. [0]-[4], fetches 4-8: constants 980-984 (port 419,
  // sleeping-dogs-nx's 9 slots: renut_fetch_spec_slots, tools/deko3d_glsl_opt.py pass fetchspec; and ssasr-nx's
  // ssasr_gpu_vfetch_types_hi, pass vfetch, which gives fetches 4-8 the same ids); [5]-[11], fetches 9-15: constants
  // 1389-1395 (ssasr_gpu_vfetch_types_hi, A/B 311). Port 461 (2026-12-01): one field for both, list version 9.
  uint32_t fetch_types_hi[12];
};
static_assert(sizeof(PipelineKey) % 8 == 0, "the key is compared and hashed in 8-byte words (port 419 had a pad word)");

// banjo-nx (banjo_gpu_blend_skip): for the key's other fields, 1 when its one target keeps its value for a source alpha
// of 0 or less, 2 when it does for a whole source of 0 or less, 0 otherwise (shader_common.h, banjoBlendSkip).
uint32_t BlendSkipMode(const PipelineKey &key);

// banjo-nx (banjo_gpu_output_trim): for the key's other fields, the colour channels (4 bits a target, RGBA) the
// pixel shader may leave 0: unwritten (write mask, a target's format, no target), and the alpha only when no written
// colour channel blends with it and alpha to coverage is off (shader_common.h, banjoTrim).
uint32_t OutputTrimMask(const PipelineKey &key);

struct HostVertexLayout;

// The live objects a key was made from, used only when the pipeline is built.
struct PipelineInputs {
  plume::RenderShader *vertex_shader = nullptr;
  plume::RenderShader *pixel_shader = nullptr;
  const HostVertexLayout *layout = nullptr;  // the declaration's (key.layout_hash)
};

// Built pipeline for the key, compiling it on first use unless the pipeline
// list (below) built it ahead. nullptr on failure (logged once per key).
plume::RenderPipeline *GetPipelineLocked(const PipelineKey &key, const PipelineInputs &inputs);
// Port 1344 (FSR 3.1): one for the caller alone, kept in no cache and no list (render/fsr3_objects.cpp).
std::unique_ptr<plume::RenderPipeline> BuildPipelineLocked(const PipelineKey &key, const PipelineInputs &inputs);
// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_chain_reuse): GetPipelineLocked's calls so far, and the prebuild epoch.
uint64_t PipelineLookupsLocked();
// pgr4-nx (2026-12-09, the inlining pass): inline (a 16-byte call, 0.25 % of PGR4's line-bench render thread in e95).
extern std::atomic<uint64_t> g_prebuild_epoch;  // (alignas(64) where defined, pipeline.cpp)
inline uint64_t PrebuildEpochLocked() { return g_prebuild_epoch.load(std::memory_order_relaxed); }

// The pipeline list: every pipeline a draw needed is written to a file
// (renut_pipeline_list), and at the next start worker threads build the ones
// listed there before the game draws with them, so a scene the game has
// shown before costs no compile on the render thread. A listed pipeline is
// built once the game has made its shaders (PipelineShaderLoaded), so only
// what the levels played this session use is built. Start once the draw
// layout and host shaders exist; Stop at shutdown.
void StartPipelinePrebuild();
void StopPipelinePrebuild();

// The game made a shader object of this cache entry (any thread, any time).
void PipelineShaderLoaded(const ShaderCacheEntry *entry);

// For the memory report: pipelines the draws use, pipelines built ahead from
// the list that no draw has asked for yet (all of them stay built), and listed
// pipelines whose shaders the game has not made.
struct PipelineCounts {
  size_t built = 0;
  size_t prebuilt_unused = 0;
  size_t waiting = 0;
  size_t listed = 0;
  size_t released = 0;  // banjo-nx (2026-10-28): prebuilt ones given back unused so far (ReleaseIdlePrebuiltPipelines)
};
PipelineCounts PipelineCountsLocked();
// banjo-nx (2026-10-28, per-draw night): whether the last GetPipelineLocked answer was provisional (a specialised key's
// generic pipeline while its own is built: the answer changes with the prebuild epoch). Render thread.
bool LastPipelineProvisionalLocked();
// banjo-nx (2026-10-28, the heap): the prebuilt pipelines no draw has taken for banjo_renut_prebuild_release_s go
// back to the heap (their jobs stay: built again if a draw asks). Render thread, once a frame (checks every 20 s).
// Port 1699: 'now' and the answer, when to come again, in rex::chrono::RawTicks (backend/memory_report.h LookAtHeap); UINT64_MAX: never.
uint64_t ReleaseIdlePrebuiltPipelines(uint64_t now_ticks);

} // namespace renut::gpu

// banjo-nx (2026-10-17): banjo-nx's tuning of Renut's renderer for the Switch's A57 and NVK, called from a few places
// in Renut's files (tools/renut_patches/banjo.patch). Each part has its own key in the enhancement table
// (src/cpu/banjo_enhancements.cpp); docs/renut-renderer-port.md describes them.
//
//   - Thread placement: Renut's render thread and its pipeline prebuild workers are plain std::threads, which libnx
//     starts on the process's default core. The render thread goes to banjo_ring_core (the core banjo-nx's own ring
//     thread, the same job, is pinned to), the workers to banjo_background_compile_core at a lower priority, and
//     there are banjo_prewarm_threads of them. No effect on the PC.
//   - banjo_renut_pipeline_cache: the driver's compiled pipelines persist in cache/renut_pipelines.bin (plume's
//     persistent VkPipelineCache, from UnleashedRecomp-NX), so a start builds the listed pipelines from the file
//     instead of compiling them (banjo_mesa_disk_cache_off leaves Mesa's own disk cache off).
//   - banjo_renut_precise_barriers: plume's barrier access masks derived from the layouts and declared accesses
//     instead of MEMORY_READ | MEMORY_WRITE on both sides, which NVK turns into cache flushes and invalidations
//     (UnleashedRecomp-NX's SwitchPreciseBarriers).
//   - banjo_renut_pmull_hash (ARM only): the content hashes Renut takes of guest data every frame (vertex streams,
//     index ranges, texture samples and the CPU-written textures' contents) use banjo-nx's PMULL-folded 64-bit CRC
//     (me/masseffect/banjo_pmull_fingerprint.h, banjo_ring_pmull_fingerprint) instead of XXH3: half the instructions
//     per byte on the A57. The shader containers keep XXH3 (the shader cache is keyed by it).
#pragma once

#include <atomic>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

#include <xxhash.h>

#include <rex/cvar.h>

#include "renut_engine/gpu/latched_key.h"

// Port 1446 (host code round, 2026-12-27): keys read at a draw, a transition or a submit whose reader below was a call of three
// instructions: read in line (as they are at that moment, as before: a change by the menu or the console acts at once).
REXCVAR_DECLARE(bool, banjo_deko3d_latency_trim);
REXCVAR_DECLARE(bool, banjo_deko3d_eager_kicks);         // port 1699
REXCVAR_DECLARE(bool, banjo_deko3d_progressive_submit);  // port 1699
REXCVAR_DECLARE(bool, banjo_deko3d_barrier_lean);
REXCVAR_DECLARE(int32_t, banjo_renut_composite_min_width);
REXCVAR_DECLARE(int32_t, banjo_renut_fur_shells);
REXCVAR_DECLARE(int32_t, banjo_renut_portrait_fur_shells);
REXCVAR_DECLARE(int32_t, banjo_renut_fur_shells_percent);
REXCVAR_DECLARE(int32_t, banjo_renut_portrait_fur_shells_percent);

namespace plume {
struct RenderDevice;
struct RenderPipeline;
}

// banjo-nx (2026-10-19): whether the generated code marks the store cards (app/src/cpu/banjo_hot_guest.cpp).
extern "C" const bool g_banjo_store_cards;
// Port 655: whether every card mark also zeroes its group (banjo_hot_guest.cpp; renut_card_groups acts only then).
extern "C" const bool g_banjo_card_groups;

namespace banjo::renut_gpu {

[[gnu::cold, gnu::noinline]] void LatchTuning();
// banjo-nx (2026-10-19, CPU proposal 5): the switches the render thread reads per draw, read inline (they were
// out-of-line functions with a static guard each).
struct Latched {
  // Port 1441 (host code round, 2026-12-27): each switch says itself whether it was latched (latched_key.h), so a read is
  // one load and one test; there was a 'ready' flag to load and test first. Off: the keys that are false by default.
  using On = ::renut::gpu::LatchedKey<&LatchTuning>;
  using Off = ::renut::gpu::LatchedKey<&LatchTuning, false>;
  // banjo-nx (2026-11-20, render-thread batch #4): the 10 s report's per-draw counts (logs on): off with log_level
  // "off", the release's default, where nothing reads them.
  Off counts;
  On bool_spec;
  On tess_grid;
  On depth_only;
  On output_trim;
  On depth_words_view;
  On tess_spec;
  On fetch_spec;
  On alpha_spec;
  On draw_resolves;
  On resolve_skip;
  On depth_words_lazy;
  On depth_handover;
  On depth24;
  On push_constants;
  On kick_submit;
  On late_input;
  On ring_cleaner;
  Off push_constants_verify;
  Off diag_gpu_shaders;
  Off diag_trim_poison;
  On half_pixel_offset;
  On point_minmax_radius;
  On depth_words_stencil;
  On alpha_to_mask_test;
  Off blend_skip;
  On exact_streams;
  On keep_gpu_written;
  Off poison_slots;
  On shared_dedupe;
  On queue_notify_idle;
  On neon_swap;
  On capture_pool;
  On push_point_only;
  On pipeline_memo;
  On cpu_memos;
  On store_cards;
  Off store_cards_verify;
  // bangaio-nx (2026-10-29, the v4 console profile: a load-acquire of a function static's guard for each switch
  // CaptureDelta read, every draw on the game thread): the delta chain's switches (backend/queued.cpp).
  On deltas_narrow;
  Off deltas_verify;
  On neon_compare;
  On capture_batches;
  On small_captures;
  On delta_masks;
  On delta_prefetch;  // bangaio-nx (2026-10-29, v6)
  On color_handover;
  On expand_alias;
  On resolve_keep_dest;
  On occlusion_queries;
  On stack_surface_headers;
  On sample_grid_resolve;
  On surface_size_guard;
  Off wipe_overwritten;
  On resolve_exp_bias;
  Off depth_slices;
  On ms_slice_resolve;
  Off edram_inherit;
  On scanout_handover;
  On depth_handover_sampled;
  On depth_read_layout;
  On resolve_keeps_target;
  On present_no_pow;
  On present_texel_load;
  On gamma_upload_once;
  On depth_handover_readonly;
  Off depth_resolve_skip_unread;
};
extern Latched g_latched;
extern std::atomic<bool> g_latched_ready;
#if defined(SSASR_NO_AB)
}  // namespace banjo::renut_gpu
#include "renut_engine/gpu/ssasr_no_ab.h"  // ssasr-nx (2026-11-26, batch 4 #41): the word a constant
namespace banjo::renut_gpu {
#else
extern std::atomic<int> g_ab_off;
// banjo-nx (2026-11-20, render-thread batch #3): g_ab_off as a plain int, written with it at each A/B switch (AbApply, on
// the render thread): the draw path's checks read this one, which the compiler can keep in a register between them.
extern int g_ab_off_plain;
#endif
// tabletennis-nx (2026-12-29): the targets of this port's keys (from 100000 up, banjo_renut_ab_target's rule): whether key n's part is on in the half
// that runs. Target 100000 has all of them off at once, one that ends in 00 its hundred: 1001xx textures and passes, 1002xx issuing draws,
// 1003xx vertex data, 1004xx draw records, 1005xx Direct3D's calls. The word is asked again in each half where a key is a bit of a switch word.
[[gnu::always_inline]] inline bool TtAbOn(int n) {
  const int off = g_ab_off_plain;
  return off < 100000 || (off != 100000 && off != n && off != n / 100 * 100);
}
// pgr4-nx (2026-12-09, the 20 ms goal; renut_draw_switch_table, A/B 544): the draw path's fixed switches (a key read once,
// with the A/B half) as a byte each in one 128-byte table: 0 not asked yet in this half, 1 off, 2 on. Each kept its own
// function-local static (its value and its guard), ~40 of them over ~11 MB of the data segment: a line apiece that a
// draw read at every draw, gone from the cache again by the next (the line bench's profile, e74: 6.1 % of the render
// thread's samples on switch reads). Filled by each switch's own function at its first call in an A/B half
// (DrawSwitchFill), cleared at each A/B switch (AbApply, after the GPU round's answers). A/B 544's off half stores
// nothing: every read is the switch's own function, as before. The same answers. Render-thread switches only (a game
// thread's fill could land after the render thread's clear and outlive its half).
enum DrawSwitchId : uint8_t {
  kDsRsKeyWords,
  kDsSparseStreams,
  kDsDropUnusedDepth,
  kDsRsIdWays,
  kDsEdramInheritViewSync,
  kDsTileTwins,
  kDsSpecCensus,
  kDsCardGroups,
  kDsPageSerialGroups,
  kDsConstGroups,
  kDsKeptTargetsUnhanded,
  kDsChunkStreams,
  kDsDynamicBuffers,
  kDsMeshNext,
  kDsDiagPush,
  kDsFetchNoneKept,
  kDsSpecLinesNarrow,
  kDsHostPackets,
  kDsTexSlotsKept,
  kDsAsuraViewSync32bpp,
  kDsClearRepeat,
  kDsTextureMemo4Way,
  kDsSasrtProfileVs,
  kDsMeshObjects,
  kDsIbHeaderPrefetch,
  kDsStageSwap,
  kDsSasrtExpShadowNofill,
  kDsFetchUploadMemo,
  kDsRangeProofMemo,
  kDsMeshBindWords,
  kDsChunkWordsNeon,
  kDsChainWordFields,
  kDsGiveReadonly,
  kDsChainResume,
  kDsAllSurfaceHeaders,
  kDsIlomiloClipDisable,
  kDsClamp7e3,
  kDsAsuraShadowDirtyRectOn,
  kDsChainReuseOn,
  kDsSasrtExpNoExports,
  kDsSecondSightingOn,
  kDsChangingFirstOn,
  kDsRangeCensusOn,
  kDsDmcColorHandOverReadonlyOn,
  kDsClipPlaneKeptOn,
  kDsPersistentSharedVerifyOn,
  kDsPointFastStateOn,
  kDsPointFastDrawOn,
  kDsFetch3DKeptOn,
  kDsFetchFiltersOn,
  kDsReuseCensusOn,
  kDsQuadIndicesOn,
  kDsWholeCensusOn,
  kDsWholeNoOverlapOn,
  kDsWrittenBackoffOn,
  kDsFetchCensusOn,
  kDsFetchSameKeptOn,
  kDsAsuraSpecWrittenTargetsOn,
  kDsSpecKeepsOn,
  kDsSpecBoundOnlyOn,
  kDsTexSlotChunksOn,
  kDsFastTargetWordsOn,
  kDsSteadyCensusOn,
  kDsKeySpecKeptOn,
  kDsTerrainDiagOn,
  kDsRttStaticDiagOn,
  kDsUnleashedCensusOn,
  kDsLiteralGroupsKeptOn,
  kDsConstEmptyExitOn,
  kDsConstSkipCompareOn,
  kDsMeshTwoWayOn,
  kDsMeshReproveByObjectOn,
  kDsMeshReprovePrefetchOn,
  kDsFillFirstPassSkipOn,
  kDsStreamSourceMemoOn,
  kDsGeometryObjectsOn,
  kDsRangeSourceMemoOn,
  kDsBoundFetchEndianOn,
  kDsFetchCacheOn,
  kDsFetchFamilyOn,
  kDsTextureEpochPrefetchOn,
  kDsTextureMemo8kOn,
  kDsFetchByBaseOn,
  kDsFetchByBaseCensusOn,
  kDsFetchContainedOn,
  kDsFetchContainedFirstOn,
  kDsFetchPoolSkipContainedOn,
  kDsFetchCacheSmallOnlyOn,
  kDsTextureSlotSkipOn,
  kDsBindCensusOn,
  kDsSsasrFetchConvHiOn,
  kDsSsasrScaleSpecOn,
  kDsSsasrSizeRoundTripOn,
  kDsAsuraFixed16BiasOn,
  kDsDrawKindsCensusOn,
  kDsDepthWordsCensusOn,
  // The third batch (A/B 547): the hot functions' own local switch statics, and two more switch functions.
  kDsBatch3First,
  kDsFdlConfig = kDsBatch3First,  // FastDrawVerifyOn's: 1 | verify << 4 (FdlWordMake)
  kDsFdlWholeVerify,
  kDsFdlShadowCensus,
  kDsMohWholeVerify,
  kDsWgtWholeBuffers,
  kDsFtDefaultsCopy,
  kDsFtObjectsVerify,
  kDsFtSkipVerify,
  kDsPfcLiteralsResident,
  kDsBsStreamMask,
  kDsUvfFetchLead,
  kDsUvfVerify,
  kDsSampleMask,
  kDsEdramCarry,
  kDsDepthRestore,
  kDsSmallKeeps,  // port 647 (renut_draw_small_keeps)
  kDsSpecHeld,  // renut_spec_held (A/B 549): its own A/B, kept with the third batch
  kDsStepMemo,  // renut_step_inputs_kept (A/B 551): the same
  kDsMemoBindGen,  // renut_memo_bind_gen (A/B 552): the same
  kDsFastForceAny,  // banjo_renut_diag_fast_force given (A/B 553)
  kDsSpecTable,  // renut_spec_table (A/B 558)
  kDsSpecStamp,  // renut_spec_stamps (A/B 559)
  kDsKeySpecByKeep,  // renut_key_spec_by_keep (A/B 560)
  kDsHandOverCensus,  // A/B 564: DeviceForDraw's three census switches, one byte (1 | word << 1 | key << 2 | classes << 3)
  kDsImmediateKeys,  // A/B 564: ImmediatePacketKeysOn (renut_immediate_packet_keys and the host packets)
  kDsMemoMatchFirst,  // renut_memo_match_first (A/B 565)
  // The fourth batch (A/B 548): the latched structs' switches the draw path reads at every draw (Latch's, Ult's,
  // the GPU round's and the host batch's answers, the back end, queued.cpp's latched flags), each its own line and GOT
  // entry before.
  kDsBatch4First,
  kDsIsDeko3D = kDsBatch4First,
  kDsRt3DepthBiasFields,
  kDsHbWholeRepeat,
  kDsHbPipelineTwoWay,
  kDsDeltasVerify,
  kDsBindingReset,
  kDsChainConstants,
  kDsCpuMemos,
  kDsPushConstantsVerify,
  kDsStoreCardsVerify,
  kDsStoreCards,
  kDsPushConstants,
  kDsDiagGpuShaders,
  kDsConstNanFlush,
  kDsDmcWideAlpha,
  // (The fifth batch, A/B 554 -- the counts switch, the GPU profile's timed flag mirrored at each list's start, the
  // repeat ring's answer, three A/B switches at the render thread's sites -- measured +0.31 % on the line: taken out.)
  // The sixth batch (A/B 555): the draw's last fixed reads: whether any per-draw diagnostic that FastDrawLocked's entry
  // test reads (the resolve trace, the S4 frame capture, the stream dump) is configured, the workload counters' switch
  // (deadpool_switch_profiler_counters) and renut_rr_covered_skip (RrNoteDraw).
  kDsBatch6First,
  kDsFdlDiagAny = kDsBatch6First,
  kDsWorkload,
  kDsRrCoveredSkip,
  // The seventh batch (A/B 557): the capture pool's switches at the render thread's give-back (Give(render_thread)),
  // filled only there (CapturePoolOn takes the A/B half), and the steady census' switch for PagesClean's timer.
  kDsBatch7First,
  kDsCapturePoolRt = kDsBatch7First,
  kDsCaptureBatchesRt,
  // The eighth batch (2026-12-09, the inlining pass, no A/B of its own): switches that stayed calls with a function-local
  // static: renut_edram_stencil's EsOn (draw.cpp, 0.48 % of the line bench's render thread in e95), halo3's
  // LoopConstantsOn (ultimate.cpp).
  kDsBatch8First,
  kDsEdramStencilOn = kDsBatch8First,
  kDsLoopConstantsOn,
  kDsPageSerialSupers,  // pgr4-nx (A/B 568)
  kDsMemoSetSecondLines,  // pgr4-nx (A/B 569)
  kDsProfileMarkKept,  // pgr4-nx (A/B 571)
  kDsChunkFieldOne,  // pgr4-nx (A/B 573)
  kDsUserClipPlane,  // pgr4-nx (2026-12-09): rr6_user_clip_plane
  kDsClipPlaneSkip,  // pgr4-nx (2026-12-09): deadpool_clip_plane_skip
  kDsRound3Keeps,  // port 659 (renut_draw_round3_keeps)
  kDsCullBoth,  // pgr4-nx (2026-12-09): the draw-state keys read, and sasrt_gpu_skip_cull_both's
  kDsInertDraws,  // pgr4-nx (2026-12-09): sasrt_gpu_skip_inert_draws' gpu_round answer
  kDsFastPrefetchesLate,  // pgr4-nx (A/B 574)
  kDsMeshPrefetchHitLines,  // pgr4-nx (A/B 575)
  kDsTargetWritesPrefetchOff,  // pgr4-nx (A/B 576)
  kDsKeptHeadersPrefetch,  // pgr4-nx (A/B 580)
  kDsTextureMemo16k,  // pgr4-nx (A/B 581)
  kDsMeshObjects16k,  // pgr4-nx (A/B 582)
  kDsChainFieldsSkip,  // pgr4-nx (A/B 583)
  kDsRecordOpsInline,  // pgr4-nx (A/B 588)
  kDsZeroStreamOnce,  // pgr4-nx (A/B 590)
  kDsGiveBatchBig,  // pgr4-nx (A/B 592)
  kDsPgr3ViewportSkip,  // pgr3-nx (A/B 428)
  kDsPgr3RingL2,        // pgr3-nx (A/B 430)
  kDsPgr3DiagNofill,    // pgr3-nx (A/B 432)
  kDsCardGroupSpans,  // port 1102: renut_card_group_direct_spans
  kDsCount,
  // renut_draw_switch_table, set once as the render thread starts (LatchTuning); kept by the reset. pgr4-nx (A/B 551):
  // the table's last byte (192 bytes now: 127 entries filled its first two lines).
  kDsTableOn = 191
};
// Port 1421 (host code round, 2026-12-27): and words of answers, a bit each, of the functions that ask many of them at a draw
// (render/draw.cpp FdlWord): 0 is "not made in this half", as a byte's 0; cleared with the bytes.
enum DrawSwitchWord : unsigned { kDwFastDraw, kDwPagesClean, kDwFastDrawTail, kDwSpecWords, kDwMesh, kDwFill, kDwEntry,
                                 kDwPass,  // port 1621 (render/draw.cpp PassWord)
                                 kDwCount = 8 };
struct alignas(64) DrawSwitchTable {
  uint8_t v[192];
  uint64_t w[kDwCount];
};
static_assert(kDsCount <= kDsTableOn);
extern DrawSwitchTable g_draw_switches;
void ResetDrawSwitches();  // AbApply: every switch asked again in the new half
// Stores the answer (A/B 544's on half) and returns it. Inline: A/B 544's off half then reads each switch as before,
// with one load of the table's own line more (the first form called out here at every read: an off half 4 ms slower
// than the code before it, so that half was no baseline).
// Whether this half may keep answer 'id' in the table: the table on, not A/B 544's off half, nor 546's for the second
// batch, nor 547's for the third, nor 548's for the fourth, nor 555's for the sixth, nor 557's for the seventh.
[[gnu::always_inline]] inline bool DrawSwitchAllowed(unsigned id) {
  return g_draw_switches.v[kDsTableOn] && g_ab_off_plain != 544 &&
         (g_ab_off_plain != 546 || id < kDsAsuraShadowDirtyRectOn || id >= kDsBatch3First) &&
         (g_ab_off_plain != 547 || id < kDsBatch3First || id >= kDsBatch4First) &&
         (g_ab_off_plain != 548 || id < kDsBatch4First || id >= kDsBatch6First) &&
         (g_ab_off_plain != 555 || id < kDsBatch6First || id >= kDsBatch7First) &&
         (g_ab_off_plain != 557 || id < kDsBatch7First || id >= kDsBatch8First);
}
// Port 1420 (host code round, 2026-12-27): one function out of line and cold (banjo_renut_tuning.cpp). It runs once a switch
// in an A/B half, and its tests stood inline, about 100 bytes, at every place that reads a switch, between the hot blocks.
// With renut_draw_switch_table off, or in A/B 544's off half, every read still asks its switch's own function, as before.
[[gnu::cold, gnu::noinline]] bool DrawSwitchFill(unsigned id, bool value);
template <typename F>
[[gnu::cold, gnu::noinline]] bool DrawSwitchAsk(unsigned id, F value) {
  return DrawSwitchFill(id, value());
}
// pgr4-nx (2026-12-09, A/B 548): a latched switch read through the table at its hot sites: the table's answer, else
// value (read as before) kept for the half. Only for answers fixed within an A/B half (a key, a latched struct's field,
// the GPU round's or the host batch's answer, which AbApply makes again before it clears the table); one with an A/B
// dependence only where the render thread reads it.
// (Port 1420: a byte is 0, 1 or 2, so bit 1 alone says "on", one test and branch; "not asked yet" is looked at after it, and
// what asks is a cold call.)
template <typename F>
[[gnu::always_inline]] inline bool DrawSwitchValue(unsigned id, F value) {
  const uint8_t v = g_draw_switches.v[id];
  if (v & 2)
    return true;
  if (v) [[likely]]
    return false;
  return DrawSwitchAsk(id, value);
}
// A local switch static of a hot function from the table (A/B 547): NAME = RENUT_DRAW_SWITCH_LOCAL(id, expression).
#define RENUT_DRAW_SWITCH_LOCAL(id, expr)                                             \
  ::banjo::renut_gpu::DrawSwitchValue(id, [] {                                        \
    static const bool renut_ds_v_ = (expr);                                           \
    return renut_ds_v_;                                                               \
  })
// A switch function's first line: its answer from the table when this half has one.
#define RENUT_DRAW_SWITCH_KNOWN(id)                                                     \
  if (const uint8_t renut_ds_ = ::banjo::renut_gpu::g_draw_switches.v[id]; renut_ds_ & 2) \
    return true;                                                                      \
  else if (renut_ds_) [[likely]]                                                      \
  return false
// pgr4-nx (2026-12-09, the inlining pass; the user: inlining on purpose is allowed): a switch function as two parts:
// NAME, always inline, the table's answer (a byte load and a compare); NAME##_slow_, cold and out of line, the
// function's old body (its static, its fill). Whole switch functions grew past GCC's inlining limits in draw.cpp (17
// of its 96 were calls in e98 that e82 had inlined, EdramCarryOn and KeySpecKeptOn among them at every draw), and the
// inlined ones carried their static's guard code into FastDrawLocked.
#define RENUT_SWITCH_HOT(NAME, ID)                                                      \
  [[gnu::cold, gnu::noinline]] bool NAME##_slow_();                                   \
  [[gnu::always_inline]] inline bool NAME() {                                         \
    const uint8_t renut_ds_ = ::banjo::renut_gpu::g_draw_switches.v[ID];              \
    if (renut_ds_ & 2)                                                                \
      return true;                                                                    \
    if (renut_ds_) [[likely]]                                                         \
      return false;                                                                   \
    return NAME##_slow_();                                                            \
  }
// Port 659 (the base's hardening of pgr4-nx's third round): one key for its six exact keeps that came with an in-run
// A/B but no key: the aliased-colour call only with the depth restore (550), FastForceFields only with a window given
// (553), the entry test's diagnostics flags only when one is configured (555), the ring run's later lines prefetched
// (556), the vertex shader's texture sampling
// kept with the fast state (567), the give-back's sizes read before the draw (570). renut_draw_round3_keeps = false:
// each as before (each still has its own A/B too). The switch table's batches, 564, 566 and 572 change only where an
// answer is kept (the same answers), as the table of port 654 does: no key.
RENUT_SWITCH_HOT(DrawRound3KeepsOn, kDsRound3Keeps)
// banjo-nx (2026-10-19, render-thread proposal 11): always inline (it was emitted out of line and called 7 times a draw).
// banjo-nx (2026-10-27, render thread night): a plain load of the flag, not a load-acquire: an LDAR at each of the
// switches a draw reads kept the A57 from starting the draw's later loads early (0.3-0.4 % of the render thread at
// each site in the setters2 console profile). The values come from the configuration only, the render thread latches
// them as it starts (OnRenderThreadStart), before any draw; a thread that finds the flag unset latches them itself.
// Port 1441: nothing to test here: the switch that is read does it (struct Latched).
[[gnu::always_inline]] inline const Latched &Latch() { return g_latched; }
// Port 1444 (host code round, 2026-12-27): a count of the 10 s report made at a draw, a bind, a resolve or a kick: skipped in line
// where nothing reads it (Latch().counts: banjo_renut_draw_counts, and the report's lines logged at all), as CountSharedConstants
// and its like are since batch #4 (2026-11-20). These were a call each, with its loads and stores, in a release too. The body
// asks once more (counts not latched yet: MaybeOn).
#define RENUT_COUNTED(NAME, PARAMS, ARGS)              \
  [[gnu::cold, gnu::noinline]] void NAME##Now PARAMS;  \
  [[gnu::always_inline]] inline void NAME PARAMS {     \
    if (Latch().counts.MaybeOn()) [[unlikely]]         \
      NAME##Now ARGS;                                  \
  }

// A relative path from a key (renut_pipeline_list) next to the executable rather than in the working directory, which
// the Switch's loader does not promise to be the NRO's folder (banjo-nx's own caches live there too).
std::filesystem::path NextToExecutable(const std::string &path);

// Starts 'fn' on a thread that is never joined: a std::thread elsewhere, a pthread with 'stack_bytes' of stack on the
// Switch (std::thread::detach throws there, and std::thread cannot choose its stack). Port 680 (prototype-nx,
// renut_thread_start_fallback): false when no thread could be made on the Switch (logged, never a throw); a caller whose
// thread is a helper (`optional`: the pipeline list's writer, port 1261) goes on without it; any other caller gets the old
// std::thread fallback after the retries and the libnx attempt, so a missing essential thread never goes unnoticed.
bool StartLongLivedThread(void (*fn)(), size_t stack_bytes, bool optional = false);

// Port 431 (Theft4-NX; renut_name_host_threads): names the calling host thread for the CPU profiler and the named
// thread tables (switch_thread_priorities, _cores), after its own priority and core; nothing off the Switch or with the
// key off.
void NameHostThread(const char *name);
// On the render thread, as it starts (backend/render_thread.cpp).
void OnRenderThreadStart();
void OnDirectStart();  // port 1800: in its place without a render thread
// ssasr-nx (2026-11-27, the thread batch T1): on the submit worker, as it starts: the render thread's priority, pinned
// to 'core' (ssasr_submit_worker_core; -1: not pinned).
void OnSubmitWorkerStart(int32_t core);
// On an untile helper of render/textures.cpp, as it starts (port 171: core 0 or 2, the render thread's priority).
void OnCopyHelperStart(uint32_t index);
// On a pipeline prebuild worker, as it starts (render/pipeline.cpp).
void OnPrebuildWorkerStart();
// On any other background worker of the renderer, as it starts (the content verifier, render/draw.cpp): the
// background core and priority, as the prebuild workers.
void OnBackgroundThreadStart(const char *what);
// blur-nx (2026-11-18, the Renut host batch's #11): OnBackgroundThreadStart's priority.
int BackgroundThreadPriority();
// How many prebuild workers to start; Renut's own count off the Switch.
uint32_t PrebuildWorkers(uint32_t renut_count);
// banjo-nx (2026-10-28, the heap): banjo_renut_prebuild_release_s (0: prebuilt pipelines stay).
uint32_t PrebuildReleaseSeconds();
// banjo_renut_upload_cached (the Switch only): the upload ring in CPU-cached memory (backend/video.cpp).
bool UploadCached();
// banjo_renut_push_point_only: the draw's push constant only for point sprites (render/draw.cpp).
[[gnu::always_inline]] inline bool PushPointOnly() { return Latch().push_point_only && g_ab_off_plain != 4; }
// banjo_renut_pipeline_memo (2026-10-19, CPU proposal 6): the GetPipelineLocked memo.
[[gnu::always_inline]] inline bool PipelineMemoOn() { return Latch().pipeline_memo; }
// banjo_renut_cpu_memos (2026-10-19, CPU proposals 2, 4, 8, 11): the render thread's per-draw lookups memoised.
[[gnu::always_inline]] inline bool CpuMemosOn() {  // pgr4-nx (A/B 548): through the switch table
  return DrawSwitchValue(kDsCpuMemos, [] { return Latch().cpu_memos; });
}
// banjo_renut_store_cards (2026-10-19, CPU proposal 1): cached vertex and index copies proven by the store cards
// (tools/store_cards.py) instead of a hash at every kick; on only when the generated code marks them.
[[gnu::always_inline]] inline bool StoreCardsOn() {  // pgr4-nx (A/B 548)
  return DrawSwitchValue(kDsStoreCards, [] { return Latch().store_cards; });
}
// banjo_renut_store_cards_verify (PC test): every copy the cards prove is hashed as well; a difference names a writer of
// guest memory that marks no card.
[[gnu::always_inline]] inline bool StoreCardsVerifyOn() {  // pgr4-nx (A/B 548)
  return DrawSwitchValue(kDsStoreCardsVerify, [] { return Latch().store_cards_verify; });
}
// pgr4-nx (2026-12-09, the inlining pass): inline (a call at every PagesClean, 0.15 % in e105).
extern std::atomic<uint64_t> g_cards_clean, g_cards_clean_bytes, g_cards_dirty;
inline void CountCards(uint64_t bytes, bool clean) {
  if (clean) {
    g_cards_clean.store(g_cards_clean.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    g_cards_clean_bytes.store(g_cards_clean_bytes.load(std::memory_order_relaxed) + bytes, std::memory_order_relaxed);
  } else {
    g_cards_dirty.store(g_cards_dirty.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }
}
void CountCardsMissed(uint64_t bytes);
// banjo-nx (2026-10-23, batch 6, banjo_renut_kick_reuse): an earlier kick's fetch copy (kind 0) or converted stream (1)
// of this frame drawn again instead of a new one; kind 2: verify mode found its bytes stale (not used).
RENUT_COUNTED(CountKickReuse, (int kind, uint64_t bytes), (kind, bytes))
// banjo-nx (2026-10-19, render-thread proposal 1): texture checks answered by the cards (bytes not hashed), hashed,
// dynamic re-uploads not made, and (verify mode) textures changed under clean cards.
RENUT_COUNTED(CountTextureCards, (uint64_t bytes, int what), (bytes, what))
RENUT_COUNTED(CountTextureCardsClean, (uint64_t textures, uint64_t bytes), (textures, bytes))  // port 1613: 'what' 0 of several
// banjo_renut_capture_pool: draw captures from a pool (backend/queued.cpp).
[[gnu::always_inline]] inline bool CapturePoolOn() { return Latch().capture_pool && g_ab_off_plain != 5; }
// banjo_renut_neon_swap (ARM): the vertex conversion's byte swaps 16 bytes at a time (render/vertex_format.cpp).
[[gnu::always_inline]] inline bool NeonSwapOn() { return Latch().neon_swap; }
// banjo_renut_queue_notify_idle: a queued item wakes the render thread only while it waits (backend/render_thread.cpp).
[[gnu::always_inline]] inline bool QueueNotifyIdleOn() { return Latch().queue_notify_idle; }
// banjo_renut_shared_dedupe: a draw whose SharedConstants equal the last upload's reuses it (render/draw.cpp), counted
// for the [renut] report.
[[gnu::always_inline]] inline bool SharedDedupeOn() { return Latch().shared_dedupe && g_ab_off_plain != 3; }
// sasrt-nx (2026-11-09, the render-thread round, RT4; port 54): inline (a load and a store, as Bump in
// banjo_renut_tuning.cpp), not a call into another file at every draw (~0.7 % of Sonic Transformed's render thread without
// LTO). The same counts.
extern std::atomic<uint64_t> g_shared_reused, g_shared_uploaded;
// sasrt-nx (2026-11-09; port 54): the draws so far (CountSharedConstants: every draw, the render thread only), for the
// A/B halves' draws a frame and render-thread microseconds a draw.
extern uint64_t g_ab_draws;
[[gnu::always_inline]] inline void CountSharedConstants(bool reused) {
  // The A/B halves' draw count (a plain add) is kept with the counts off too (the base, port 244): a measured run's
  // in-run A/B keeps its draws a frame and microseconds a draw.
  ++g_ab_draws;
  if (!Latch().counts)  // banjo-nx (2026-11-20, batch #4)
    return;
  std::atomic<uint64_t> &c = reused ? g_shared_reused : g_shared_uploaded;
  c.store(c.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

// banjo_renut_exact_streams (package 27): Renut keeps converted copies of vertex streams and index ranges whose guest
// bytes held for a few flushes, and checks them on a background thread once every 4 frames, so a range the game
// rewrites can draw from its old copy for about 5 frames. With the key a copy is hashed whole on its first use after
// each kick (the point where the game may learn the GPU is done and rewrite the buffer; render/draw.cpp), as banjo-nx's
// renderer proves its persistent vertex blocks: a changed range is converted again before the draw. Not an
// enhancement but the exact rule: no master switch. Counted for the [renut] report: checks, bytes hashed, stale copies
// caught (and, with the key off, the ones Renut's background check found after the fact).
[[gnu::always_inline]] inline bool ExactStreamsOn() { return Latch().exact_streams && g_ab_off_plain != 6; }
RENUT_COUNTED(CountExactCheck, (uint64_t bytes, bool stale, bool repeat_in_frame), (bytes, stale, repeat_in_frame))
RENUT_COUNTED(CountKick, (), ())        // a KickOff reached the render thread (FlushVertexFillsLocked)
RENUT_COUNTED(CountDrawKind, (bool depth_only, bool depth_only_plain, bool writes_nothing, bool partial_mask), (depth_only, depth_only_plain, writes_nothing, partial_mask))  // package 28
// blur-nx (2026-11-13, #47 of Blur's docs/cpu-near-exact-50-1113.md): a draw's shaders that index their float
// constants (their masks hold every register: all of them uploaded), and the registers the others upload.
RENUT_COUNTED(CountConstantUse, (bool vs_indexed, bool ps_indexed, uint32_t registers), (vs_indexed, ps_indexed, registers))
RENUT_COUNTED(CountExactMemoHit, (uint64_t bytes), (bytes))  // a check answered by the interval memo (no bytes read)
RENUT_COUNTED(CountFenceQuery, (), ())  // the game asked whether a fence is done (BlockOnFence / IsFencePending)
void CountLateStale(uint64_t copies);
// banjo_renut_stream_cache_pressure (2026-10-23): copies refused at the stream cache's cap, and the bytes the pressure
// pass dropped (render/draw.cpp, every 60 frames).
bool StreamCachePressureOn();
void CountStreamCachePressure(uint64_t refused, uint64_t dropped_bytes);

// banjo_renut_memory_policy (package 27; on by default on the Switch): Renut's memory limits are sized for a PC's
// gigabytes; NVK on the console gives about 1,280 MB of GPU memory budget. Not an enhancement (no master switch): the
// same picture, made to fit. Its parameters, each with Renut's own number when the policy is off:
//   - cold host textures (not bound for 120 frames) are released, and made again from guest memory if bound later,
//     when less than banjo_renut_textures_reserve_mb of the budget is left or the bindless table is three quarters
//     full (render/textures.cpp); 0 when off. Never a texture bound since (the lists in flight are 2 frames), never
//     one the GPU wrote (banjo_renut_keep_gpu_written); sa2-nx's rule, after its console glitches came from too little
//     eviction (a full descriptor table) and stale resolve memory, not from evicting;
//   - the converted-stream cache stops taking copies at banjo_renut_stream_cache_mb (render/draw.cpp), and a copy no
//     draw read for banjo_renut_stream_cache_idle_s goes;
//   - upload ring chunks a heavy frame added (a loading frame's texture uploads) are released after
//     banjo_renut_upload_trim_frames frames without such a frame (render/upload_ring.cpp).
uint64_t TextureReserveBytes();
uint64_t StreamCacheMaxBytes(uint64_t renut_max);
// sasrt-nx (2026-11-09, sasrt_memory_governor; port 58): the heap's free MB (surfaces.cpp's governor, every 10 frames on
// the Switch; UINT32_MAX before the first look and on other platforms), and whether it is under sasrt_memory_low_mb /
// sasrt_memory_critical_mb.
extern std::atomic<uint32_t> g_heap_free_mb;
// sasrt-nx 1.0.1 (2026-11-24, sasrt_memory_cpu_governor): the CPU side's room in MB (the heap's room and the GPU region's
// free bottom; surfaces.cpp sets it with g_heap_free_mb), whether that watch is on, its low mark, and the room the region
// leaves the CPU side (sasrt_region_cpu_reserve_mb, bytes; 0: plume's 32 MB).
extern std::atomic<uint32_t> g_cpu_free_mb;
bool CpuGovernorOn();
uint32_t CpuLowMarkMb();
uint64_t RegionCpuReserveBytes();
bool MemoryLow();
bool MemoryCritical();
// sasrt-nx (2026-11-09 night, sasrt_memory_emergency; port 58): the governor's looks left in an emergency (a texture or
// a block plume could not make); MemoryLow and MemoryCritical answer true meanwhile. And the low mark in MB.
extern std::atomic<uint32_t> g_memory_emergency_looks;
uint32_t MemoryLowMarkMb();
uint64_t StreamCacheIdleFrames(uint64_t renut_frames);
uint32_t UploadTrimResets(uint32_t renut_resets, uint32_t frames_in_flight);
void CountReserveEviction(uint64_t textures);

// banjo_renut_keep_gpu_written (package 27): a host texture the GPU wrote (a resolve destination) is never released by
// an eviction rule. Renut's resolves stay on the GPU (nothing is written back to guest memory), so such a texture made
// again from guest memory would hold whatever that memory holds: Renut's own backstop released them after 3,600 idle
// frames. The game freeing or reusing their memory still replaces them. Not an enhancement: no master switch.
[[gnu::always_inline]] inline bool KeepGpuWritten() { return Latch().keep_gpu_written; }
// banjo_gpu_nvk_draw_contract under Renut's renderer (package 27; the Switch): NVK's per-draw paths (draw emission in
// one go, only the dirty cbuf slots and dynamic state groups, pipeline prefetch) and its dynamic descriptors by
// differences (masseffect_native_set4_differences: sets 5-7 are re-bound with new offsets every draw) are process-wide
// requests in NVK (nvk_switch_dibujo / nvk_switch_set4 in the linked Mesa, each exact and checked by its own guard).
// banjo-nx's renderer makes them; with Renut's renderer nobody did. Called once a frame from the render thread
// (requests, guards), every 10 s from the report (NVK's own figures), and before each pipeline bind (the prefetch hint).
void ControlNvkLocked();

// banjo_gpu_bool_spec under Renut's renderer (package 27; Vulkan): the bools a draw's shaders test as specialization
// constants with the draw's values (banjo_bool_spec.h in the translator, the key's bool words in render/pipeline.h). A
// combination not built yet draws with the generic pipeline while a prebuild worker builds it. In-run A/B target 7.
[[gnu::always_inline]] inline bool BoolSpecOn() { return Latch().bool_spec && g_ab_off_plain != 7; }
// banjo_gpu_blend_skip under Renut's renderer (package 27; Vulkan): pixels the blend would not change are discarded
// (BlendSkipMode in render/pipeline.cpp, banjoBlendSkip in shader_common.h). In-run A/B target 8.
[[gnu::always_inline]] inline bool BlendSkipOn() { return Latch().blend_skip && g_ab_off_plain != 8; }
// banjo_renut_alpha_to_mask_test (2026-10-18): alpha to coverage on a single-sample target drawn as an alpha test at 0.5.
[[gnu::always_inline]] inline bool AlphaToMaskTestOn() { return Latch().alpha_to_mask_test; }
// banjo_renut_depth_words_stencil (2026-10-18): the depth resolve's words carry the stencil.
[[gnu::always_inline]] inline bool DepthWordsStencilOn() { return Latch().depth_words_stencil; }
// banjo_renut_point_minmax_radius (2026-10-18): PA_SU_POINT_MINMAX read as radii (value / 8 is the diameter).
[[gnu::always_inline]] inline bool PointMinMaxRadiusOn() { return Latch().point_minmax_radius; }
// banjo_renut_half_pixel_offset (2026-10-18): the viewport moved half a pixel for D3D9 pixel centres.
[[gnu::always_inline]] inline bool HalfPixelOffsetOn() { return Latch().half_pixel_offset; }
// banjo_gpu_depth_only under Renut's renderer (package 28): depth-only draws without their pixel shader
// (DrawsWithoutPixelShader in render/draw.cpp). In-run A/B target 11. Counted for the [renut] report.
[[gnu::always_inline]] inline bool DepthOnlyOn() { return Latch().depth_only && g_ab_off_plain != 11; }
RENUT_COUNTED(CountDepthOnly, (), ())
// banjo_gpu_output_trim under Renut's renderer (package 28; Vulkan): the colour channels a pipeline never uses are 0
// from the pixel shader's exits on (OutputTrimMask in render/pipeline.cpp, banjoTrim in shader_common.h). A/B 12.
[[gnu::always_inline]] inline bool OutputTrimOn() { return Latch().output_trim && g_ab_off_plain != 12; }
[[gnu::always_inline]] inline bool DiagTrimPoison() { return Latch().diag_trim_poison; }  // banjo_renut_diag_trim_poison: its test
[[gnu::always_inline]] inline bool DiagGpuShadersOn() {  // pgr4-nx (A/B 548)
  return DrawSwitchValue(kDsDiagGpuShaders, [] { return Latch().diag_gpu_shaders; });
}  // banjo_renut_diag_gpu_shaders (package 28b): the GPU profile split by pixel shader
// banjo_gpu_depth_words_view under Renut's renderer (package 28): textures over a depth resolve's memory sample its
// words texture through a view instead of a copy (WordsViewSlot in render/textures.cpp). In-run A/B target 13. Counted:
// binds of such a texture through the view or with the copy path.
[[gnu::always_inline]] inline bool DepthWordsViewOn() { return Latch().depth_words_view && g_ab_off_plain != 13; }
// banjo_renut_record_worker's half of the in-run A/B (target 14), read when a command list is opened.
bool RecordWorkerAbOn();
// banjo-nx (2026-11-20, render-thread batch #31): inline (a call into this file at ~1 draw in 1 in Showdown Town, from
// every texture path's memo answers) and skipped with log_level "off" (the 10 s line is all that reads it).
extern std::atomic<uint64_t> g_words_viewed, g_words_copied;
[[gnu::always_inline]] inline void CountDepthWords(bool viewed) {
  if (!Latch().counts)
    return;
  std::atomic<uint64_t> &c = viewed ? g_words_viewed : g_words_copied;
  c.store(c.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
// vivapinata-nx (2026-11-12, vivapinata_depth_resolve_skip_unread, A/B 156; port 115): left out (0), drawn late from an
// unchanged source (1), drawn late from newer content or not at all (2).
[[gnu::always_inline]] inline bool DepthResolveSkipUnreadOn() {
  return Latch().depth_resolve_skip_unread && g_ab_off_plain != 156;
}
bool DepthResolveSkipUnread1xOn();  // port 1075 (nfsmw-nx): the same for single-sampled targets, off
RENUT_COUNTED(CountDepthResolveSkip, (int what), (what))
// banjo_deko3d_draw_resolves (2026-10-18): colour resolves drawn instead of copied on deko3d.
[[gnu::always_inline]] inline bool DrawResolvesOn() { return Latch().draw_resolves; }
// 2026-10-18, a census: binds of a depth resolve's float (R32F) target, not its words. banjo-nx (2026-11-20, batch #31):
// inline and skipped with log_level "off", as CountDepthWords (1.0 million calls a 10 s in the city: a draw's).
extern std::atomic<uint64_t> g_depth_float_sampled;
[[gnu::always_inline]] inline void CountDepthFloatSampled() {
  if (!Latch().counts)
    return;
  g_depth_float_sampled.store(g_depth_float_sampled.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
// banjo_deko3d_depth_compression / banjo_deko3d_zcull (2026-10-18): read before the deko3d device is made.
bool Deko3DDepthCompressionOn();
bool Deko3DZcullOn();
// 2026-10-30, from sasrt-nx: banjo_deko3d_msaa_positions, _a2c_dither, _strip_restart (plume Deko3DOptions).
bool Deko3DMsaaPositionsOn();
bool Deko3DA2cDitherOn();
bool Deko3DStripRestartOn();
bool Deko3DGpuRegionOn();  // banjo-nx (2026-10-28, h10): banjo_deko3d_gpu_region
// banjo_deko3d_barrier_merge / _lean (2026-10-19, GPU): fewer pipeline drains and texture cache invalidations.
bool Deko3DBarrierMergeOn();
[[gnu::always_inline]] inline bool Deko3DBarrierLeanOn() { return REXCVAR_GET(banjo_deko3d_barrier_lean); }
bool DepthWriteAfterReadIdleOn();  // port 587 (ds2-nx 4a53af4): ds2_depth_write_after_read_idle
bool Deko3DVtxDedupeOn();  // banjo-nx (2026-10-26)
bool Deko3DTextureSkipOn();  // banjo-nx (2026-10-27)
bool Deko3DProvisionalCountOn();  // banjo-nx (2026-10-28): banjo_deko3d_provisional_count
bool Deko3DAsyncVariantsOn();  // banjo_deko3d_async_variants (2026-10-21)
// banjo_deko3d_alpha_spec (2026-10-18): the alpha test's function in the pipeline key (constant 903).
[[gnu::always_inline]] inline bool AlphaSpecOn() { return Latch().alpha_spec; }
// banjo_deko3d_tess_spec / banjo_deko3d_vs_outputs (2026-10-18): constants 904 and 905 of the deko3d shaders.
[[gnu::always_inline]] inline bool TessSpecOn() { return Latch().tess_spec; }
// banjo_gpu_fetch_spec: a tessellated draw's constants 904 and 920-923 (render/draw.cpp FetchSpecWords).
[[gnu::always_inline]] inline bool FetchSpecOn() { return Latch().fetch_spec; }
bool Deko3DVsOutputsOn();
// banjo_deko3d_uam_prmt (2026-10-18): uam's PRMT pass, and the DKSH cache file that goes with it.
bool Deko3DUamPrmtOn();
// banjo_deko3d_early_hoist: constant 907 of the deko3d GLSL (tools/deko3d_glsl_opt.py earlyhoist) left at 1.
bool EarlyHoistOn();
// banjo_deko3d_txq_constants / banjo_deko3d_txq_verify (2026-10-19, GPU): constant 908 of the deko3d GLSL
// (tools/deko3d_glsl_opt.py txq): 1 the texture size buffer (default), 0 the texture query, 2 both and magenta where
// they differ.
uint32_t TxqMode();
// banjo_renut_stall_present (2026-10-19): the overlay pump re-presents the last front buffer while the guest stalls.
bool StallPresentOn();
// banjo_deko3d_early_z (2026-10-19, GPU): constant 909 for draws that write neither depth nor stencil.
bool EarlyZOn();
// banjo_deko3d_gpr32 (2026-10-19, GPU A/B): constant 910 (the fur family compiled with 32 GPRs at most).
bool Gpr32On();
// banjo_deko3d_light_branch (2026-10-20, GPU A/B): constant 911 (the listed lit shaders' lights in branches on their
// attenuation test, tools/deko3d_glsl_opt.py lightbranch).
bool LightBranchOn();
// banjo_deko3d_skin_once (2026-10-20, GPU A/B): constant 913 (the fur's vertex shaders skin once a frame,
// tools/deko3d_glsl_opt.py skinonce; render/draw.cpp FurSkinLocked). CountSkinOnce: 0 wrote, 1 read, 2 plain, 3 no room.
bool SkinOnceOn();
// banjo_deko3d_eager_kicks (2026-10-20, input latency A/B): kick lists of 100 draws, up to 6 a frame, each submitted at
// its own kick (backend/video.cpp KickLocked); false in the off half of the in-run A/B (target 18).
// Port 1699 (host code round, 2026-12-27): in line, both are asked at a kick (8 to 20 a frame), each on a line of code of its own.
[[gnu::always_inline]] inline bool EagerKicksOn() { return REXCVAR_GET(banjo_deko3d_eager_kicks) && g_ab_off_plain != 18; }
[[gnu::always_inline]] inline bool ProgressiveSubmitOn() { return REXCVAR_GET(banjo_deko3d_progressive_submit); }  // port 164 (kInitOnly)
// banjo_renut_smaa (2026-10-21): SMAA on the final composite (render/smaa.cpp); false in the off half of the in-run A/B
// (target 19). Its preset (1 medium, 2 high), luma threshold and the composite's pixel shaders (hex, comma separated).
// pgr4-nx (2026-12-11): each console mode's anti-aliasing (renut_aa_handheld / _docked: Off, SMAA, FXAA; unset: SMAA's
// keys), worked out once a frame with the console's mode (NoteConsoleMode). SmaaOn and FxaaOn answer from it.
constexpr int32_t kAaOff = 0, kAaSmaa = 1, kAaFxaa = 2, kAaTaa = 3, kAaCmaa2 = 4;  // (3: port 1866; 4: port 2060)
extern std::atomic<int32_t> g_bench_aa, g_aa_mode;  // the bench cycle's (-1: none), the frame's (-1: before the first)
int32_t AaModeAsked();
inline int32_t AaMode() {  // port 1446: in line, with SmaaOn and FxaaOn (asked at every composite and resolve)
  if (const int32_t b = g_bench_aa.load(std::memory_order_relaxed); b >= 0) [[unlikely]]
    return b;  // renut_diag_bench_cycle
  if (const int32_t m = g_aa_mode.load(std::memory_order_relaxed); m >= 0) [[likely]]
    return m;
  return AaModeAsked();
}
inline bool FxaaOn() { return AaMode() == kAaFxaa; }  // FXAA on the final composite (render/fxaa.cpp)
// SMAA: pgr4-nx (2026-12-11): from the per-frame anti-aliasing mode (renut_aa_*; SMAA's keys where those are unset).
// Port 2060 (CMAA2; render/cmaa2.cpp): it runs where SMAA does and by its rules (in place, on the composite, before the upscale), and SMAA stands in where it
// cannot: what asks for SMAA means either. Cmaa2Chosen: which of the two. (In-run A/B 1360: no anti-aliasing in the off half.)
inline bool Cmaa2Chosen() { return AaMode() == kAaCmaa2; }
inline bool SmaaOn() {
  const int32_t mode = AaMode();
  return (mode == kAaSmaa && g_ab_off_plain != 19) || (mode == kAaCmaa2 && g_ab_off_plain != 1360);
}
// Port 1866 (TAA; render/taa.cpp): the choice, and whether it runs (in-run A/B 1028: no anti-aliasing in the off half). TaaSmaaElse: SMAA stands
// in where it cannot (renut_taa_smaa_else).
inline bool TaaChosen() { return AaMode() == kAaTaa; }
inline bool TaaOn() { return TaaChosen() && g_ab_off_plain != 1028; }
bool TaaSmaaElse();
// pgr4-nx (2026-12-11, renut_fxaa_fused): FXAA folded into the bilinear upscale (render/ui_scale.cpp).
bool FxaaFusedOn();
// pgr4-nx (2026-12-11, renut_smaa_fused): SMAA's blend folded into the bilinear upscale (render/ui_scale.cpp).
bool SmaaFusedOn();
// pgr4-nx (2026-12-11, renut_diag_bench_cycle "fc:N" / "fm:N"): the phase's renut_fxaa_copy / renut_fsr_masked, -1 none.
int32_t BenchFxaaCopy();
int32_t BenchFsrMasked();
// FSR 1's sharpening (banjo_renut_upscale_filter 2): renut_fsr_sharpness's stops as RCAS's linear factor.
float FsrSharpnessLinear();
// The user (2026-12-18): MAKO Scaler's sharpness (banjo_renut_upscale_filter 6), 0 to 1.
float MakoSharpness();
// The user (2026-12-18): MAKO's fast form (renut_mako_fast) and its flat threshold (renut_mako_flat; 0 none).
bool MakoFastOn();
bool MakoFp16On();  // renut_mako_fp16 (the deko3d back end's packed-half sum)
float MakoFlat();
// pgr4-nx (2026-12-11): renut_fsr_flat (EASU's and RCAS's flat test), renut_fxaa_threshold / _min (FXAA's edge test).
float FsrFlat();
// pgr4-nx (2026-12-11): renut_fsr_masked (or renut_diag_bench_cycle "fm:N"): FSR 1 in three passes, its mask.
bool FsrMaskedOn();
float FxaaThreshold();
float FxaaThresholdMin();
// Port 540 (pgr3-nx): MSAA and SMAA per console mode. MsaaPerMode / SmaaPerMode: the per-mode keys (msaa_level_handheld /
// _docked, banjo_renut_smaa_handheld / _docked) rule (decided once; false for a config that sets only msaa_level /
// banjo_renut_smaa, or with renut_msaa_smaa_per_mode off); the game menu shows a row for each mode then.
// NoteConsoleMode: the console's mode as latched at this frame (render/surfaces.cpp), so SmaaOn stays a load.
bool MsaaPerMode();
bool SmaaPerMode();
void NoteConsoleMode(bool docked);
bool ConsoleModeDocked();  // that latched mode (asked directly before the first latch)
int SmaaQuality();
double SmaaThreshold();
std::string SmaaAfterPsList();
// The user (2026-12-18, Katamari): banjo_renut_composite_after_ps's pairs and banjo_renut_ui_follow_ps's list.
std::string CompositeAfterPsList();
std::string UiFollowPsList();
[[gnu::always_inline]] inline int32_t CompositeMinWidth() { return REXCVAR_GET(banjo_renut_composite_min_width); }  // port 821: banjo_renut_composite_min_width
std::string SmaaAlsoAfterPsList();  // ssasr-nx (2026-12-01): banjo_renut_smaa_also_after_ps
int32_t SmaaCompareSeconds();  // banjo_renut_diag_smaa_compare_s
void CountSkinOnce(uint32_t kind);
// 2026-10-20: a texture bind whose fetch constant has an exponent adjust (not applied by Renut).
RENUT_COUNTED(CountExpAdjust, (int adjust), (adjust))
// A write that missed an entry of the same shader and size: bit 0 vertex data, 1 bone data, 2 indices, 3 first
// vertex, 4 shared constants differed.
void CountSkinMiss(uint32_t fields);
// banjo_renut_diag_null_ps (2026-10-20, diagnostic): constant 912 (the fur family discards at once).
bool NullPsOn();
// banjo_renut_device_swizzle (2026-10-20, the colour flash): textures sampled through the device fetch constant's
// swizzle, not their header's.
bool DeviceSwizzleOn();
// banjo_deko3d_latency_trim (2026-10-20, input latency): hold the render thread after a present until the GPU has
// finished all but the frame's last part (backend/video.cpp).
[[gnu::always_inline]] inline bool LatencyTrimOn() { return REXCVAR_GET(banjo_deko3d_latency_trim); }
// Counts a bind through the device's swizzle in frame 'frame' (the periodic report's "[flash] device swizzle" line).
RENUT_COUNTED(CountDeviceSwizzle, (uint32_t frame), (frame))
// Counts a bind whose texture header describes the same data as the device fetch constant but differs in the
// masked dwords set in 'dwords' (bit i = dword i): the "[flash] header vs device" line.
RENUT_COUNTED(CountHeaderDescDiffer, (uint32_t dwords), (dwords))
// banjo_renut_fur_shells (2026-10-20, NOT exact): 1 every fur shell drawn; N every Nth of a mesh's run of shells.
[[gnu::always_inline]] inline uint32_t FurShellEvery() { return uint32_t(REXCVAR_GET(banjo_renut_fur_shells)); }
// banjo_renut_portrait_fur_shells: the same for targets of 128 x 128 or less (the dialogue portrait).
[[gnu::always_inline]] inline uint32_t PortraitFurShellEvery() { return uint32_t(REXCVAR_GET(banjo_renut_portrait_fur_shells)); }
// banjo_renut_fur_shells_percent (2026-10-21, NOT exact): the share of each fur part's shells drawn (100 = all).
[[gnu::always_inline]] inline uint32_t FurShellPercent() { return uint32_t(REXCVAR_GET(banjo_renut_fur_shells_percent)); }
// banjo_renut_portrait_fur_shells_percent / banjo_renut_portrait_msaa_samples (2026-10-21, NOT exact): the dialogue
// portrait (targets of 128 x 128 or less): its fur shells' share (100 = as the rest) and its MSAA samples (0 = the
// game's, 1 = none, 2 = 2x).
[[gnu::always_inline]] inline uint32_t PortraitFurShellPercent() { return uint32_t(REXCVAR_GET(banjo_renut_portrait_fur_shells_percent)); }
uint32_t PortraitMsaaSamples();
// msaa_level (2026-11-02, katamari-nx, the player's setting): the most samples any target gets: 4 (the game's), 2 or 1;
// 8 (port 1974): every target the game makes with MSAA gets eight.
uint32_t MsaaLevel();
RENUT_COUNTED(CountFurShell, (bool drawn), (drawn))
// banjo-nx (2026-10-23): banjo_renut_chain_reuse's answer for one draw (what: 0 targets, 1 textures, 2 viewport,
// 3 pipeline key, 4 pipeline), for the "[renut] chain reuse" line.
void CountChainReuse(int what, bool reused);
// banjo-nx (2026-10-26): many answers at once ([what][0] draws, [what][1] reused), from the render thread's own counts.
RENUT_COUNTED(CountChainReuseN, (const uint64_t counts[5][2]), (counts))
// uam's banjo flags (banjo_deko3d_uam_prmt, banjo_deko3d_uam_gvn, banjo_deko3d_uam_uniform_branches,
// banjo_deko3d_uam_wide_rows); 1471 by default.
unsigned Deko3DUamFlags();
// Port 794: uam's second word of switches (1: dFdy as Mesa had it, renut_deko3d_uam_dfdy_exact = false; 4: no colour-output
// check, renut_deko3d_uam_final_check = false; 8 to 512, 2048 and 4096: ports 1203, 1204, 1208 and 1209 undone; 1024: port 1205
// on); 0 by default.
unsigned Deko3DUamFlags2();
// banjo_background_compile_core / banjo_deko3d_compile_priority (2026-10-18): the uam thread's core and priority.
int Deko3DCompileCore();
// sasrt-nx (2026-11-22, sasrt_compile_threads_core -1): what places the uam thread (every core of the process), or null
// (then it is pinned to Deko3DCompileCore, -1 none).
void (*Deko3DCompileThreadPlacer())();
int Deko3DCompilePriority();
int Deko3DBackgroundCompileShare();  // banjo_deko3d_background_compile_share (2026-10-23)
bool Deko3DCompileWaitBoostOn();  // banjo_deko3d_compile_wait_boost (2026-10-23)
bool Deko3DFastFirstCompileOn();  // banjo_deko3d_fast_first_compile (port 56, from mk9-nx)
bool Deko3DAsyncCacheReadsOn();  // banjo_deko3d_async_cache_reads (2026-10-23)
void CountDrawnResolve();
void CountSmaa();  // banjo_renut_smaa: a frame done
// banjo-nx (2026-10-21, internal resolution, NOT exact): the 3D image's heights by mode, the display's when docked, the
// upscale's filter (0 bilinear, 1 bicubic), and a composite scaled up for the HUD (or drawn at the display's size).
int32_t RenderHeightHandheld();
int32_t RenderHeightDocked();
int32_t DisplayHeightDocked();
bool ShrinksPlain(int32_t lines, int32_t display);  // port 1997 (renut_shrink_plain): an image of 'lines' for a display of 'display' is made smaller by the linear pass
bool PictureShrinksPlain();                         // so is the console's mode's fixed resolution, as set
int UpscaleFilter();
// pgr4-nx (2026-12-11, renut_diag_bench_cycle): at each GPU profile report, the next phase after N reports (render
// thread); the current phase's text, "" when off (the report line names it).
void BenchCycleOnReport();
std::string BenchCyclePhase();
bool HostMipsOn();  // banjo_renut_host_mips (read at start)
void CountUiUpscale(bool scaled);
// A UI depth target filled (true), or a draw that kept a depth target smaller than its colour target (false).
void CountUiDepth(bool filled);
// 2026-10-20 (the Renut CPU port from sa2-nx): where the render thread's draws come from: immediate (a whole device
// copy queued by the game thread: render/draw.h CountImmediateDraw since port 1814), or replayed from a recorded command
// buffer (device deltas): these.
extern std::atomic<uint64_t> g_draws_replayed;
inline void CountReplayedDraws(uint64_t draws) {
  g_draws_replayed.store(g_draws_replayed.load(std::memory_order_relaxed) + draws, std::memory_order_relaxed);
}
// banjo_renut_resolve_skip (2026-10-19): a resolve whose source and destination are as at the same resolve before is
// not done again (render/draw.cpp ResolveStateLocked); counted per kind.
[[gnu::always_inline]] inline bool ResolveSkipOn() { return Latch().resolve_skip; }
// banjo_renut_depth_words_lazy (2026-10-19): depth resolve words only where read; counted 0 a resolve without them,
// 1 written late, 2 read stale (the source had changed).
[[gnu::always_inline]] inline bool DepthWordsLazyOn() { return Latch().depth_words_lazy; }
RENUT_COUNTED(CountLazyWords, (int what), (what))
// 2026-10-20: a draw's fetch data checked for the 16-byte alignment the aw4 shader pass relies on.
RENUT_COUNTED(CountFetchAlignment, (bool aligned), (aligned))
// banjo_deko3d_depth_handover (2026-10-19, GPU): depth resolves left in their target's image (render/draw.cpp, "Depth
// hand-over"). Counted: 0 resolves handed over, 1 binds of a target's image, 2 images taken at a whole clear,
// 3 resolves done after all (the target bound or gone, or the destination needed in its texture), 4 of them from a
// taken image, 5 contents lost (none expected).
[[gnu::always_inline]] inline bool DepthHandOverOn() { return Latch().depth_handover; }
// banjo-nx (2026-10-28, GPU block): banjo_deko3d_depth_handover_readonly (A/B 64).
[[gnu::always_inline]] inline bool DepthHandOverReadOnlyOn() {
  return Latch().depth_handover_readonly && g_ab_off_plain != 64;
}
// kameo-nx (2026-11-03, the GPU round from the third console run; docs/kameo-notes.md). A/B targets 73-79.
[[gnu::always_inline]] inline bool ColorHandOverOn() { return Latch().color_handover && g_ab_off_plain != 73; }
// blur-nx (2026-11-10/11, port 76): its renderer fixes, A/B targets 211-221 (210 and 214 not ported).
[[gnu::always_inline]] inline bool ExpandAliasOn() { return Latch().expand_alias && g_ab_off_plain != 211; }
[[gnu::always_inline]] inline bool ResolveKeepDestOn() { return Latch().resolve_keep_dest && g_ab_off_plain != 212; }
[[gnu::always_inline]] inline bool OcclusionQueriesOn() { return Latch().occlusion_queries && g_ab_off_plain != 213; }
[[gnu::always_inline]] inline bool StackSurfaceHeadersOn() { return Latch().stack_surface_headers && g_ab_off_plain != 215; }
[[gnu::always_inline]] inline bool SampleGridResolveOn() { return Latch().sample_grid_resolve && g_ab_off_plain != 216; }
[[gnu::always_inline]] inline bool SurfaceSizeGuardOn() { return Latch().surface_size_guard && g_ab_off_plain != 217; }
[[gnu::always_inline]] inline bool WipeOverwrittenOn() { return Latch().wipe_overwritten && g_ab_off_plain != 218; }
[[gnu::always_inline]] inline bool ResolveExpBiasOn() { return Latch().resolve_exp_bias && g_ab_off_plain != 219; }
[[gnu::always_inline]] inline bool DepthSlicesOn() { return Latch().depth_slices; }
[[gnu::always_inline]] inline bool EdramInheritOn() { return Latch().edram_inherit && g_ab_off_plain != 220; }
[[gnu::always_inline]] inline bool MsSliceResolveOn() { return Latch().ms_slice_resolve && g_ab_off_plain != 221; }
[[gnu::always_inline]] inline bool ScanOutHandOverOn() { return Latch().scanout_handover && g_ab_off_plain != 74; }
[[gnu::always_inline]] inline bool DepthHandOverSampledOn() { return Latch().depth_handover_sampled && g_ab_off_plain != 75; }
[[gnu::always_inline]] inline bool DepthReadLayoutOn() { return Latch().depth_read_layout && g_ab_off_plain != 76; }
[[gnu::always_inline]] inline bool ResolveKeepsTargetOn() { return Latch().resolve_keeps_target && g_ab_off_plain != 77; }
[[gnu::always_inline]] inline bool PresentNoPowOn() { return Latch().present_no_pow && g_ab_off_plain != 78; }
[[gnu::always_inline]] inline bool PresentTexelLoadOn() { return Latch().present_texel_load && g_ab_off_plain != 79; }
[[gnu::always_inline]] inline bool GammaUploadOnceOn() { return Latch().gamma_upload_once; }
// The colour hand-over's counts, as CountHandOver's: 0 not drawn, 1 binds of an image, 2 taken at a whole clear, 3 drawn after
// all, 4 of them from a taken image, 5 lost, 7 drawn for a draw writing the target, 8 for a draw sampling it, 9 other.
RENUT_COUNTED(CountColorHandOver, (int what), (what))
// Why a colour resolve was drawn: 0 smaller than the target, into a texture of another size; 1 part of a target into a
// texture of its size; 2 whole, but the texture is another size or scale; 3 the texture has levels; 4 format or kind.
RENUT_COUNTED(CountColorNotLeft, (int why), (why))
// banjo_deko3d_depth24 (2026-10-19, GPU): D24S8 depth targets as 24-bit unorm (render/format.cpp).
[[gnu::always_inline]] inline bool Depth24On() { return Latch().depth24; }
// banjo_deko3d_push_constants (2026-10-19, render-thread proposals 2 and 5): the float constants and SharedConstants
// pushed into fixed uniform buffers by what changed (render/draw.cpp, "Pushed constants"); _verify checks the model.
[[gnu::always_inline]] inline bool PushConstantsOn() {  // pgr4-nx (A/B 548)
  return DrawSwitchValue(kDsPushConstants, [] { return Latch().push_constants; });
}
// banjo_deko3d_kick_submit (2026-10-19, input latency): a frame's command lists are submitted at the game's kicks, not
// only at the present; banjo_deko3d_ring_cleaner (render-thread proposal 23): the upload ring cleaned by another core.
[[gnu::always_inline]] inline bool KickSubmitOn() { return Latch().kick_submit; }
// banjo_late_input (2026-10-19, input latency): backend/render_thread.cpp.
[[gnu::always_inline]] inline bool LateInputOn() { return Latch().late_input; }
[[gnu::always_inline]] inline bool RingCleanerOn() { return Latch().ring_cleaner; }
RENUT_COUNTED(CountKickSubmit, (int what), (what))
[[gnu::always_inline]] inline bool PushConstantsVerifyOn() {  // pgr4-nx (A/B 548)
  return DrawSwitchValue(kDsPushConstantsVerify, [] { return Latch().push_constants_verify; });
}
// sasrt-nx (2026-11-09, RT4; port 54): inline, as CountSharedConstants.
extern std::atomic<uint64_t> g_pushed[4];
[[gnu::always_inline]] inline void CountPushedConstants(uint64_t bytes, int what) {
  if (!Latch().counts)  // banjo-nx (2026-11-20, batch #4)
    return;
  g_pushed[what].store(g_pushed[what].load(std::memory_order_relaxed) + bytes, std::memory_order_relaxed);
}
// banjo-nx (2026-10-19, render-thread proposal 23): upload ring bytes cleaned at the submits.
RENUT_COUNTED(CountRingPublished, (uint64_t bytes), (bytes))
RENUT_COUNTED(CountHandOver, (int what), (what))
RENUT_COUNTED(CountSkippedResolve, (bool depth), (depth))
// banjo_renut_cache_save_quiet (package 28): a pipeline was built (render/pipeline.cpp Build, any thread).
void NotePipelineBuilt();
// banjo_gpu_tess_grid under Renut's renderer (package 27): tessellated draws indexed by grid vertex, so the vertex
// shader runs once per grid vertex instead of once per triangle corner (TessellationGridFor in render/draw.cpp). In-run
// A/B target 9. Counted: corners drawn and grid vertices, for the [renut] report.
[[gnu::always_inline]] inline bool TessGridOn() { return Latch().tess_grid && g_ab_off_plain != 9; }
RENUT_COUNTED(CountTessGrid, (uint64_t corners, uint64_t vertices), (corners, vertices))
enum class BoolSpecEvent { kDraw, kGeneric, kBuilt };
RENUT_COUNTED(CountBoolSpec, (BoolSpecEvent event), (event))
void ReportNvk();
#if REX_PLATFORM_SWITCH
extern bool g_nvk_preload;
void PreloadPipeline(plume::RenderPipeline *pipeline);
#endif
inline void BeforePipelineBind([[maybe_unused]] plume::RenderPipeline *pipeline) {  // port 1446: one test a bind
#if REX_PLATFORM_SWITCH
  if (g_nvk_preload) [[unlikely]]
    PreloadPipeline(pipeline);
#endif
}
// banjo_renut_diag_poison_slots (a test): a descriptor slot given back points at a magenta texture instead of the null
// one, so a draw that still samples a released texture shows magenta in the captures (backend/video.cpp).
[[gnu::always_inline]] inline bool PoisonSlotsOn() { return Latch().poison_slots; }
int DiagBuildDelayMs();
void ResolveTraceFrameStart();  // banjo_renut_diag_resolve_trace: the render thread's frame boundary
// banjo-nx (2026-10-19, render-thread proposal 22): inline (read per resolve, per bind and per target change).
extern std::atomic<bool> g_trace_frame;
inline bool ResolveTraceOn() { return g_trace_frame.load(std::memory_order_relaxed); }  // this frame is traced  // banjo_renut_diag_build_delay_ms (a test): a wait before every pipeline build

// Around the plume device (backend/video.cpp): before it is created, after, and at shutdown once the prebuild has
// stopped and the queue is idle.
void BeforeDeviceCreated();
void OnDeviceCreated(plume::RenderDevice *device);
void BeforeDeviceDestroyed();

// The report and the in-run A/B (banjo_renut_ab_target, banjo_renut_ab_s), fed by renut_engine/perf/frame_stats.cpp:
// every 10 s one "[renut]" line (game frames, the render thread's busy time and the GPU's time per frame); with a
// target, its part switched off and on every banjo_renut_ab_s seconds and the two halves' figures in a
// "[renut A/B]" line. Targets: 1 precise barriers, 2 the render thread's pin to banjo_ring_core (the Switch),
// 3 SharedConstants reuse, 4 the push constant skip, 5 the capture pool, 6 banjo_renut_exact_streams (its cost).
void StatsGameFrame(std::chrono::steady_clock::time_point now);  // a D3DDevice_Swap (game thread); port 1691: when it came
void StatsRenderThreadFrame(double busy_ms);  // the render thread's frame (render thread)
void StatsGpuFrame(double ms);             // a frame's GPU time

// deadpool-nx (2026-11-17, deadpool_switch_profiler_counters): the render thread's counts of a frame for the Switch
// profiler's per-frame line (sdk/src/ui/switch_perf.cpp), plain adds on the render thread, given to it by
// StatsRenderThreadFrame. Nothing is counted with the key off.
struct WorkloadFrame {
  uint64_t draws = 0;
  uint64_t submits = 0;
  uint64_t resolves = 0;
  uint64_t tex_uploads = 0;
  uint64_t upload_bytes = 0;  // textures uploaded and streams converted
};
extern WorkloadFrame g_workload_frame;
extern bool g_workload_on;  // deadpool_switch_profiler_counters, latched once (BeforeDeviceCreated)
[[gnu::always_inline]] inline void NoteWorkloadDraw() {
  if (DrawSwitchValue(kDsWorkload, [] { return g_workload_on; }))  // pgr4-nx (A/B 555)
    ++g_workload_frame.draws;
}
[[gnu::always_inline]] inline void NoteWorkloadStreamConvert(uint64_t bytes) {
  if (DrawSwitchValue(kDsWorkload, [] { return g_workload_on; }))  // pgr4-nx (A/B 555)
    g_workload_frame.upload_bytes += bytes;
}
[[gnu::always_inline]] inline void NoteWorkloadSubmit() {
  if (DrawSwitchValue(kDsWorkload, [] { return g_workload_on; }))  // pgr4-nx (A/B 555)
    ++g_workload_frame.submits;
}
[[gnu::always_inline]] inline void NoteWorkloadResolve() {
  if (DrawSwitchValue(kDsWorkload, [] { return g_workload_on; }))  // pgr4-nx (A/B 555)
    ++g_workload_frame.resolves;
}
[[gnu::always_inline]] inline void NoteWorkloadTexUpload(uint64_t bytes) {
  if (DrawSwitchValue(kDsWorkload, [] { return g_workload_on; })) {  // pgr4-nx (A/B 555)
    ++g_workload_frame.tex_uploads;
    g_workload_frame.upload_bytes += bytes;
  }
}

// banjo_renut_pmull_hash: chosen once, before the renderer's first draw (BeforeDeviceCreated), after a self-test.
extern bool g_pmull_hash;
uint64_t PmullHash(const void *data, size_t size, uint64_t seed);

// The content hash of guest data: only ever compared with hashes this function made in the same session.
inline uint64_t ContentHash64(const void *data, size_t size, uint64_t seed = 0) {
  if (g_pmull_hash)
    return PmullHash(data, size, seed);
  return XXH3_64bits_withSeed(data, size, seed);
}

}  // namespace banjo::renut_gpu

// banjo-nx (2026-10-17): see banjo_renut_tuning.h.
#include "banjo_switch_default.h"  // banjo-nx (port 251): BANJO_SWITCH_DEFAULT
#include "renut_engine/gpu/backend/latched_switch.h"  // port 1446
#include "renut_engine/gpu/backend/cold_start.h"  // port 1562
#include "renut_engine/gpu/backend/stage_ahead.h"  // port 1564
#include "renut_engine/gpu/render/frame_objects.h"  // port 1563
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/video.h"
#include <rex/frame_latency.h>
#include <rex/made_at_start.h>  // port 1493
#include "cpu/cast_sites.h"  // port 1863
#include "renut_engine/display_sync.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/d3d/d3d_native.h"  // banjo-nx (2026-10-26): g_touch_compare
#include "renut_engine/gpu/d3d/tags_narrow_map.h"  // ssasr-nx (941eac99, N18; port 388)
#include "renut_engine/gpu/backend/queued.h"
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/pass_counts.h"  // port 1620
#include "renut_engine/gpu/render/textures.h"  // blur-nx (2026-11-17, audit #4/#5): ResolveRemakeReport
#include "renut_engine/gpu/stage_census.h"  // blur-nx (2026-11-17, audit #17-#22, #30)
#include "renut_engine/gpu/host_batch.h"  // blur-nx (2026-11-18, the Renut host batch)
#include "renut_engine/gpu/ssasr_host50.h"  // ssasr-nx (2026-11-26, batch 4)
#include "renut_engine/perf/frame_stats.h"  // blur-nx (2026-11-13): #37's census
#include "renut_engine/gpu/render/mode_pick_rule.h"  // port 540: MSAA and SMAA per mode
#include "renut_engine/gpu/render/fsr3.h"  // port 1343
#include "renut_engine/gpu/render/cmaa2.h"  // port 2060
#include "renut_engine/gpu/render/taa.h"   // port 1866
#include "renut_engine/gpu/render/graphics_options.h"  // banjo-nx (2026-10-28): dynamic resolution's ranges
#include "renut_engine/gpu/guest/command_buffers.h"  // banjo-nx (2026-10-26): TagsReport
#include "renut_engine/gpu/banjo_renut_record.h"
#if defined(PLUME_DEKO3D)
#include "renut_engine/gpu/banjo_renut_deko3d.h"
#include <plume_deko3d.h>  // banjo-nx (2026-10-27): A/B 39's flag
#endif

#include <algorithm>
#include <array>  // port 1553
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdlib>  // pgr4-nx (2026-12-11): renut_diag_bench_cycle
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>  // pgr4-nx (2026-12-11): renut_diag_bench_cycle

#include <rex/platform.h>

#if REX_PLATFORM_SWITCH
#include <pthread.h>
#include <switch.h>  // port 680 (prototype-nx): StartLongLivedThread's threadCreate fallback
#include <rex/mem_where.h>  // port 1540
#include <rex/sys_counters.h>  // deadpool-nx (deadpool_switch_profiler_counters): RexSwitchPerfAdd
#include "profiler/switch_cpu_profiler.h"  // banjo-nx (2026-10-28): the A/B halves' CPU a frame
// Port 431 (Theft4-NX's U20): a thread's name (sdk/src/ui/switch_perf.cpp; libnx's handle of the calling thread).
extern "C" void RexSwitchPerfSetThreadName(uint32_t handle, const char *name);
extern "C" uint32_t threadGetCurHandle(void);
extern "C" [[gnu::weak]] void RexLibraryCallsWaits(bool on);  // port 1699: sdk/src/core/library_calls_switch.cpp (A/B 1190)
#endif

#include <plume_render_interface.h>
#if REX_PLATFORM_SWITCH
#include <plume_vulkan.h>  // the VkPipeline of a plume pipeline (BeforePipelineBind)
#endif

#include <cctype>  // pgr4-nx (2026-12-11): renut_aa_* compared without case
#include <cmath>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/filesystem/device_path_rule.h>  // port 2072
#include <rex/logging.h>

// kameo-nx (2026-11-05): the latency test's clock, at the end of this file.
void BanjoTlbTestTick();

#include "cpu/banjo_enhancements.h"
#include "renut_engine/gpu/sasrt_gpu_round.h"  // sasrt-nx (2026-11-08)

namespace banjo::hot {
void Report();  // app/src/cpu/banjo_hot_guest.cpp: at most once every 10 s
}
#include "me/masseffect/banjo_pmull_fingerprint.h"
#include "me/me_platform_compat.h"  // RexSwitchPinCurrentThreadToCore and the priority helper (no-ops off the Switch)
#include "renut_engine/gpu/backend/backend.h"
#include "shader_cache.h"

// banjo-nx's own renderer defines these (me_native_system.cpp, masseffect_native_draws.cpp); they mean the same job
// here: the renderer's main thread and its background pipeline compiles.
REXCVAR_DECLARE(std::string, log_level);  // sdk/src/core/logging.cpp (banjo-nx 2026-11-20, batch #4)
REXCVAR_DECLARE(int32_t, banjo_ring_core);
REXCVAR_DECLARE(bool, renut_taa_smaa_else);  // render/taa.cpp
REXCVAR_DECLARE(int32_t, banjo_background_compile_core);
// banjo-nx (2026-10-27, the user's request: NetherSX2_nx's 4-core mode). See sdk/src/core/threading_switch.h.
// OFF by default since the first four-core console run (2026-10-27): with them there, core 3 (half the system's) was
// full at times and audio stuttered; they run on banjo_background_compile_core again.
// Port 681 (prototype-nx, 2026-12-09, the renderer's report on the game thread: 3.1 ms on average, 15 ms at worst):
// the seconds between the renderer's reports in the log; 10: as before.
// Port 744 (prototype-nx r111, 2026-12-10): 0, no report at all, nor the per-draw counts only it reads.
// Port 954 (hydro-thunder-nx 92606f50, 2026-12-14; its Crimson Skies' "Report" level): measuring pacing without the report's own cost.
REXCVAR_DEFINE_BOOL(renut_report_pacing_only, false, "Banjo/Renut",
                    "The renderer's periodic report is only its frame-pacing lines (and the [display] line), at warning level "
                    "(measure pacing with log_level \"warn\" and nothing else logged or built: the full report costs about 95 ms "
                    "on the game thread). false: the full report, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(prototype_report_seconds, 10, "Banjo/Renut",
                     "Ports 681 and 744 (prototype-nx): seconds between the renderer's reports in the log (the [renut] "
                     "N s lines and the ones with them; built on the game thread), 10 at least. 10: as before; 0: none, "
                     "nor the counts they read (a release's choice)")
    .range(0, 600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_system_core_compiles, false, "Banjo/Threads",
                    "When the process has the system core (four cores granted, banjo_system_core 1 or 2): the uam "
                    "shader compiles and the pipeline prebuild workers run there instead of on "
                    "banjo_background_compile_core (off by default: core 3 was full with them and audio stuttered). "
                    "No effect with the usual three cores")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx (2026-11-22, after base port 254 showed what a pinned compile does behind port 251's command stage on core 3:
// in RR6 races one took 250-354 s): the shader compile threads (the uam thread and its spare-chunk thread, the pipeline
// prebuild workers, the list writer, the cache saver) placed by this one key, the ring cleaner (not a compile) left to
// banjo_system_core_compiles. The user: first "Let the shader compiles float around instead", then "Or restrict it to
// core 2 actually": 2 by default (the game's core 2, as banjo_background_compile_core's default). -1: every core of the
// process (with four cores, the system core too), no preferred core: the kernel places them (floating). -2: as before
// (banjo_background_compile_core / banjo_system_core_compiles / banjo_system_core_uam).
REXCVAR_DEFINE_INT32(sasrt_compile_threads_core, 2, "Banjo/Threads",
                     "The shader compile threads' core (uam, the pipeline prebuild workers, the list writer, the cache "
                     "saver): 0-3 pinned there (2: the user, 2026-11-22), -1 every core with no preferred one "
                     "(floating), -2 as banjo_background_compile_core / banjo_system_core_compiles / "
                     "banjo_system_core_uam place them")
    .range(-2, 3)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-10-28, 's request): the uam thread alone on the system core, with the background compiles held
// to banjo_deko3d_background_compile_share (10 %) by their rests. The pipeline prebuild workers (bursts at area loads,
// banjo_system_core_compiles) stay off it.
// Port 254 (2026-11-22,  to rr6-nx): off by default. Port 251's command stage (0x2E) and
// warm helper (0x2F) keep the system core busy in play, above this thread (0x3B): in RR6 races a compile there took
// 250-354 s and the prebuild waiting on it held every specialised pipeline back (GPU +1.2 ms); on core 2, 169 ms.
REXCVAR_DEFINE_BOOL(banjo_system_core_uam, false, "Banjo/Threads",
                    "When the process has the system core (four cores granted, banjo_system_core 1 or 2): the uam "
                    "shader compile thread runs there (at the lowest priority an application gets, so the audio "
                    "threads there go first; its background compiles rest to banjo_deko3d_background_compile_share of "
                    "the core) instead of on banjo_background_compile_core, the game's core 2. The pipeline prebuild "
                    "workers stay where banjo_system_core_compiles puts them. Off by default (port 254: port 251's "
                    "command stage and warm helper keep that core busy). No effect with the usual three cores")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DECLARE(int32_t, banjo_prewarm_threads);
// banjo-nx's renderer's NVK keys (masseffect_native_draws.cpp), applied to Renut's renderer too (ControlNvkLocked).
REXCVAR_DECLARE(bool, banjo_gpu_nvk_draw_contract);
REXCVAR_DECLARE(bool, masseffect_native_nvk_emission);
REXCVAR_DECLARE(bool, masseffect_native_nvk_cbufs);
REXCVAR_DECLARE(bool, masseffect_native_nvk_dynamic);
REXCVAR_DECLARE(bool, masseffect_native_nvk_preload);
REXCVAR_DECLARE(int32_t, masseffect_native_nvk_measure);
REXCVAR_DECLARE(bool, masseffect_native_set4_differences);
// banjo-nx's renderer's robustness key (masseffect_native_draws.cpp), for Renut's pipelines too (package 27).
REXCVAR_DECLARE(bool, banjo_gpu_robustness_off);
REXCVAR_DECLARE(bool, banjo_gpu_bool_spec);  // the same key for Renut's pipelines (package 27)
REXCVAR_DECLARE(bool, banjo_gpu_blend_skip);  // likewise
REXCVAR_DECLARE(bool, banjo_gpu_tess_grid);   // likewise
// bangaio-nx (2026-10-29): the delta chain's switches (backend/queued.cpp), latched below.
REXCVAR_DECLARE(bool, banjo_renut_snapshot_deltas);
REXCVAR_DECLARE(bool, banjo_renut_snapshot_deltas_narrow);
REXCVAR_DECLARE(bool, banjo_renut_snapshot_deltas_verify);
REXCVAR_DECLARE(bool, banjo_renut_neon_compare);
REXCVAR_DECLARE(bool, banjo_renut_capture_batches);
REXCVAR_DECLARE(bool, banjo_renut_small_captures);
REXCVAR_DECLARE(bool, banjo_renut_delta_masks);
REXCVAR_DECLARE(bool, banjo_renut_delta_prefetch);

// banjo-nx (2026-10-17, package 30): banjo_gpu_blend_skip under Renut's renderer, off. With it on, matched frames of
// the intro cutscene on the PC (Vulkan) blurred what the depth of field keeps sharp (Kazooie, the radio) where the
// emulated renderer does not; off, or the five big material shaders left out of it, or banjo_gpu_bool_spec off, they
// matched. On deko3d (the console, Ryujinx) the river water was missing with it on and drawn with it off. Why its
// discard is not the blend's no-op there is not found yet; the native renderer keeps banjo_gpu_blend_skip.
// banjo-nx (2026-10-26, setter rewrite): d3d_native.h g_touch_compare.
// banjo-nx (2026-11-20, render-thread batch): the 10 s report's per-draw counts (Latch.counts).
// Port 431 (2026-11-30; Theft4-NX's U20, github.com/TheGabr0-AI/Theft4-NX sync-clean): the renderer's host threads named.
REXCVAR_DEFINE_BOOL(renut_name_host_threads, true, "Renut",
                    "Switch: the renderer's host threads take names as they start (\"renut render\", \"renut submit\", "
                    "\"renut untile N\", \"renut stage\", \"renut record\", \"rnbg <what>\" for the background "
                    "workers, \"uam compile\" and \"rnbg spare\" in plume): the CPU profiler's rows say which thread is "
                    "which (\"thread\" before), and switch_thread_priorities / switch_thread_cores / "
                    "switch_yield_backoff_exempt can name them (a prefix there that matches one of these now applies to "
                    "it). false: unnamed, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 432 (Theft4-NX's U26): the draw counts follow the logger's level.
REXCVAR_DEFINE_BOOL(renut_draw_counts_by_level, true, "Renut",
                    "banjo_renut_draw_counts only where the 10 s report's lines are logged: the core logger at info, "
                    "debug or trace (log_level, or a per-category level); at warn or error they were counted for lines "
                    "never written. false: counted at every level but \"off\", as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_draw_counts, true, "Banjo/Renut",
                    "The 10 s report's per-draw statistics counts (the GPU round's item counts, plume's binds and "
                    "barriers, the shared and pushed constant counts, the depth counters): a load and a store each, "
                    "several a draw. Off: those lines show zeros, the render thread saves their work. Always off with "
                    "log_level \"off\" (the release); this key turns them off with the logs kept (a measured run)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_touch_compare, true, "Banjo/Enhancements",
                    "Renut's renderer (2026-10-26): the native D3D setters store a device field and mark its chunk for "
                    "the recording only when the value changes (compare-on-set, as Unleashed's setters), so a recorded "
                    "op compares the chunks that changed rather than all the game set again. Exact. A/B 26. Off: every "
                    "write stored and marked, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// ssasr-nx (2026-11-27, batch 5's N18 after the thread batch, 941eac99; port 388; d3d_native.h TagChunks): named state
// tags stand for the chunks of the fields the game's code stores beside them, not all 17 render-state chunks (ssasr-nx:
// tags 2.10 and 2.17 on 91-98 % of its tagged draws, 22 chunks a draw compared and copied, 13.6 narrowed; no console
// gain there, 30.6 against 30.5 ms). The map is the game's (its code, its XDK's device layout): none in the base, so on
// without one does nothing. The port's mid-asm hooks at the D3D library's processors that set tags from run-time masks
// call native::MarkStateTagsWide; the mark check turns it off at a change it would have missed.
REXCVAR_DEFINE_BOOL(ssasr_tags_narrow, false, "SSASR/Enhancements",
                    "The state tags ssasr_tags_narrow_map names stand for its chunks alone, not all 17 render-state "
                    "chunks (the port's mid-asm hooks mark all 17 where the D3D library sets tags from run-time "
                    "masks). Off, or no map: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(ssasr_tags_narrow_map, "", "SSASR/Enhancements",
                      "With ssasr_tags_narrow: TAG=OFFSET+SIZE,...;TAG=... (m_Pending word 2's bits and the device "
                      "ranges each stands for; d3d/tags_narrow_map.h). A fault anywhere rejects the whole map (logged)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_tags_apart, true, "Banjo/Enhancements",
                    "Renut's renderer (2026-10-26): a recording device's native setters keep their dirty tags out of "
                    "the device (their writes mark their chunks already), so a recorded op compares the render state's "
                    "16 chunks only when the game's own inline code tagged them. The periodic check "
                    "(banjo_renut_tags_check) turns it off at the first change it finds unmarked. A/B 27. Off: the "
                    "setters' tags in the device, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(banjo_renut_blend_skip, false, "Banjo/Enhancements",
                    "Renut's renderer: banjo_gpu_blend_skip (off since package 30: it broke the depth of field with "
                    "banjo_gpu_bool_spec, and the deko3d renderer's river water)");

REXCVAR_DEFINE_BOOL(banjo_renut_half_pixel_offset, true, "Banjo/Enhancements",
                    "Renut's renderer: D3D9 pixel centres (PA_SU_VTX_CNTL.pix_center 0) move the viewport half a pixel, "
                    "as the GPU and Xenia do (before 2026-10-18 everything drew half a pixel up-left: the depth of "
                    "field's blur a whole 320x180 texel, the halo above Kazooie's crest)");

REXCVAR_DEFINE_BOOL(banjo_renut_point_minmax_radius, true, "Banjo/Enhancements",
                    "Renut's renderer: the point size limits (PA_SU_POINT_MINMAX) are radii, as the hardware and Xenia "
                    "read them (before 2026-10-18 they were taken as diameters: the depth of field's largest bokeh sprites "
                    "drew at half size)");

REXCVAR_DEFINE_BOOL(banjo_renut_depth_words_stencil, true, "Banjo/Enhancements",
                    "Renut's renderer: a depth resolve's guest words carry the stencil (they read 0 before 2026-10-18), "
                    "which the depth of field tests to keep the characters sharp");

REXCVAR_DEFINE_BOOL(banjo_renut_alpha_to_mask_test, true, "Banjo/Enhancements",
                    "Renut's renderer: alpha to coverage on a single-sample target is an alpha test at 0.5, as the "
                    "native renderer's banjo_native_alpha_to_mask_test (without it NVIDIA GPUs dither the grass, fur and "
                    "foliage edges in a checker pattern: the 'non-square pixels', 2026-10-18)");

REXCVAR_DEFINE_BOOL(banjo_gpu_depth_only, true, "Banjo/Enhancements",
                    "Renut's renderer (package 28; Unleashed / Marathon's depth-only pipelines): a draw that writes no "
                    "colour into a depth target, without the alpha test or alpha to coverage, whose pixel shader "
                    "neither kills pixels, writes depth nor exports to memory, is drawn without the shader (the "
                    "rasterizer writes the same depth and stencil); its constants and textures are not set up. Shadow "
                    "maps and depth passes: about half the draws. Same image");
REXCVAR_DEFINE_BOOL(banjo_gpu_output_trim, true, "Banjo/Enhancements",
                    "Renut's renderer (package 28, Vulkan; Unleashed / Marathon's trimmed pixel outputs): the colour "
                    "channels a pipeline never writes (write mask, the target's format, no target) are 0 from the "
                    "pixel shader's exits on, after the alpha test, through a specialization constant from the "
                    "pipeline key, so NAK drops what computed only them (the colour of alpha-tested shadow draws, the "
                    "channels of masked passes). The alpha stays when a written channel blends with it or alpha to "
                    "coverage is on. No new pipelines (the key has the mask already). Same image");
REXCVAR_DEFINE_BOOL(banjo_gpu_depth_words_view, true, "Banjo/Enhancements",
                    "Renut's renderer (package 28; fewer resolve copies): a texture over a depth resolve's memory (the "
                    "guest words, an 8_8_8_8 fetch; the game reads nearly every depth resolve so) samples a view of "
                    "the resolve's words texture instead of a copy of the whole texture made at its first bind after "
                    "each resolve (a 4-byte read and write a texel). The same bytes: every draw binds its textures "
                    "again, so the draws after a resolve read its words either way. Off in packages 28b-32 (the depth of field "
                    "was broken by other causes then: the blend skip, the stencil, the half pixel); on again since "
                    "2026-10-18 with the depth of field matching the emulated renderer");
REXCVAR_DEFINE_BOOL(banjo_deko3d_draw_resolves, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-18): single-sampled colour resolves are drawn (a texel copy into the "
                    "destination as a render target) instead of copied on the copy engine, which needs the whole GPU "
                    "idle before and after it. Same bits");
REXCVAR_DEFINE_BOOL(banjo_deko3d_depth_compression, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-18): depth/stencil targets get the GPU's hardware compression, as the "
                    "colour targets have (the main pass reads and writes far less depth memory). Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_alpha_spec, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-18): the alpha test's function is part of the pipeline (specialization "
                    "constant 903 of the deko3d shaders): a draw without the alpha test has no compare and no discard "
                    "in its pixel shader, and the GPU tests depth before shading. Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_tess_spec, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-18): a pipeline that is not a tessellated draw's gives its vertex shader "
                    "the patch kind 0 as specialization constant 904: the tessellation code goes. No new pipelines. "
                    "Same pixels");
REXCVAR_DEFINE_BOOL(banjo_gpu_fetch_spec, true, "Banjo/Enhancements",
                    "deko3d renderer (banjo-nx 2026-10-31; vivapinata-nx 2026-11-03: this game's terrain): a tessellated draw "
                    "gives its vertex shader its patch kind (constant 904) and the vertex types of its first four bound "
                    "fetches (920-923): the other patch kinds' code and the fetch's format switch go. New pipelines, kept in "
                    "the DKSH cache; until one is built the draw uses the generic one. A/B 69. Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_vs_outputs, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-18): a pipeline's vertex shader writes only the outputs its pixel shader "
                    "reads (none for depth-only draws: the shadow maps), specialization constant 905: the others and "
                    "what computes them go. Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_uam_prmt, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-18): uam turns the shaders' byte swaps (the big-endian words the vertex "
                    "fetch reads from memory: bones, skinned vertices) into Maxwell's PRMT, one instruction each. Off: "
                    "the shifts and masks as before, with a DKSH cache of their own (deko3d_shaders_f446.bin, "
                    "compiled by the console as it goes). Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_uam_gvn, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-18): uam's value numbering over the dominator tree: what a shader computes "
                    "again later (the texture fetch of the early alpha test, repeated by the main body; equivalent "
                    "if / else branches) is reused, where it does not cost the pixel shader a step of 8 registers. "
                    "Off: a DKSH cache of its own (deko3d_shaders_f<flags>.bin, compiled by the console as it goes). "
                    "Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_uam_uniform_branches, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-18): uam leaves out the reconvergence point (SSY / SYNC) of an if / else "
                    "whose condition comes from constant buffers only (the same for every thread: it cannot diverge). "
                    "Off: a DKSH cache of its own (deko3d_shaders_f<flags>.bin, compiled by the console as it goes). "
                    "Same pixels");
REXCVAR_DEFINE_BOOL(banjo_renut_stall_present, false, "Banjo/Enhancements",
                    "The colour flash (2026-10-19): while the game stalls (loading) the overlay pump re-presents the "
                    "last front buffer every 16 ms (true, as before). Off: nothing is presented then unless a menu or "
                    "notification is up (the display keeps the last frame, as the console does), and a front buffer "
                    "no resolve wrote is never shown");
REXCVAR_DEFINE_BOOL(banjo_renut_device_swizzle, true, "Banjo/Enhancements",
                    "The colour flash (2026-10-20): a texture whose header in guest memory describes the same data as "
                    "the device's fetch constant but differs in the fields SetTexture copies unchanged (signs, pitch, "
                    "tiling, swizzle, number format, exponent adjust, mip address) is sampled through the device's "
                    "fetch constant (what the GPU reads): the header is a temporary the game has rewritten (RenderDoc "
                    "capture of Ryujinx: a bloom level read through the swizzle 1,1,0,0 turned the whole frame "
                    "yellow). The same pixels whenever the header is current. Off: the header's, as before");
REXCVAR_DEFINE_INT32(banjo_renut_portrait_fur_shells, 1, "Banjo/Enhancements",
                     "NOT exact, the user's call (2026-10-20): banjo_renut_fur_shells for the fur drawn into targets of "
                     "128 x 128 or less (the dialogue portrait, 96 x 96, where 21 shells cost ~2.5 ms of the heaviest "
                     "frames for a few thousand pixels). 1 every shell; 3 draws 7 of 21")
    .range(1, 7);
REXCVAR_DEFINE_INT32(banjo_renut_fur_shells, 1, "Banjo/Enhancements",
                     "NOT exact, the user's call (2026-10-20): 1 draws every fur shell (as the game). N > 1: of each fur "
                     "part's draws in a frame (the game draws every part of the body once a shell; a part = the same "
                     "shaders and index range; the fur family of tools/nullps_shaders.txt), every Nth is drawn, the "
                     "first always: 2 draws 11 of Banjo's 21 shells (thinner fur, the same length). The fur is about "
                     "18 ms of the heaviest frame's GPU at the stock clock")
    .range(1, 4);
REXCVAR_DEFINE_INT32(banjo_renut_fur_shells_percent, 100, "Banjo/Enhancements",
                     "NOT exact, the user's call (2026-10-21): the share of each fur part's shells drawn, spread evenly "
                     "(75: three of every four, the 4th, 8th, ... left out: 16 of Banjo's 21, his outermost shell drawn, "
                     "so the fur keeps its length), the first always (it writes the skin-once rows); the dialogue "
                     "portrait's too. 100 draws every shell as "
                     "the game. Below 100 it takes the place of banjo_renut_fur_shells and banjo_renut_portrait_fur_shells")
    .range(25, 100);
REXCVAR_DEFINE_INT32(banjo_renut_portrait_fur_shells_percent, 100, "Banjo/Enhancements",
                     "NOT exact, the user's call (2026-10-21): banjo_renut_fur_shells_percent for the fur drawn into "
                     "targets of 128 x 128 or less (the dialogue portrait, 96 x 96): 50 draws every other shell (11 of "
                     "21, the first always). 100: the same share as the rest of the fur")
    .range(25, 100);
// renut-ultimate (2026-11-12, port 118, 's choice): MSAA off by default in the base (1), SMAA on
// (banjo_renut_smaa) smooths the edges instead. A game sets 4 (its own) or 2 in its toml.
REXCVAR_DEFINE_INT32(msaa_level, 1, "Katamari/Graphics",
                     "Samples per pixel of the game's MSAA targets: 1 (off, the base's default: SMAA smooths the edges "
                     "instead), 2, 4 (the game's own) or 8 (more than the console had: smoother, much more GPU work and "
                     "memory; 4 where the device has no eight or their targets cannot be made). Fewer: rougher edges, "
                     "less GPU work");
// Port 540 (pgr3-nx's 2026-12-03 hand-off; hardened): each console mode its own MSAA and SMAA, for a game that wants
// 4x on the TV and none handheld. A key's default is the single key's (msaa_level 1, banjo_renut_smaa true), so a config
// that sets none of them is unchanged. A config that sets only msaa_level / banjo_renut_smaa still means both modes
// (SplitModeKeys, decided once from where the keys' values came from). The mode is the one latched at each frame
// (NoteConsoleMode, from surfaces.cpp's latch): a dock or an undock remakes the MSAA targets at that frame, as a menu
// change of msaa_level does.
namespace renut::gpu {
bool ConsoleDocked();  // render/surfaces.cpp
}  // namespace renut::gpu
REXCVAR_DEFINE_BOOL(renut_msaa_smaa_per_mode, true, "Katamari/Graphics",
                    "Port 540 (pgr3-nx): MSAA and SMAA can differ between handheld and docked: msaa_level_handheld / "
                    "msaa_level_docked and banjo_renut_smaa_handheld / banjo_renut_smaa_docked rule (their defaults are "
                    "the single keys', so nothing changes for a config that sets none), except for a config that sets "
                    "only msaa_level / banjo_renut_smaa, which stays both modes'. false: only msaa_level and "
                    "banjo_renut_smaa, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(msaa_level_handheld, 1, "Katamari/Graphics",
                     "Handheld mode: samples per pixel of the game's MSAA targets, 1 (off), 2, 4 (the game's own) or 8. "
                     "msaa_level's, for this mode; applied at once (the game menu's row)");
REXCVAR_DEFINE_INT32(msaa_level_docked, 1, "Katamari/Graphics",
                     "TV mode (docked): samples per pixel of the game's MSAA targets, 1 (off), 2, 4 (the game's own) or 8. "
                     "msaa_level's, for this mode; applied at once (the game menu's row)");
REXCVAR_DEFINE_BOOL(banjo_renut_smaa_handheld, true, "Banjo/Enhancements",
                    "Handheld mode: SMAA 1x on the game's 3D image (banjo_renut_smaa's, for this mode). Applied at once");
REXCVAR_DEFINE_BOOL(banjo_renut_smaa_docked, true, "Banjo/Enhancements",
                    "TV mode (docked): SMAA 1x on the game's 3D image (banjo_renut_smaa's, for this mode). Applied at "
                    "once");
REXCVAR_DEFINE_INT32(banjo_renut_portrait_msaa_samples, 0, "Banjo/Enhancements",
                     "NOT exact, the user's call (2026-10-21): the samples of the colour and depth targets of 128 x 128 "
                     "or less that the game makes with MSAA (the dialogue portrait's 96 x 96 box, 4x). 0 as the game; 2: "
                     "2x (half the samples to test, write and resolve; the edges still smoothed); 1: single-sampled (no "
                     "MSAA: its resolves plain copies, without their GPU stalls, its edges not smoothed: SMAA runs "
                     "before the HUD, the portrait is part of it). Only lowers a count. disable_msaa covers only the "
                     "scene target")
    .range(0, 2);
// Port 163 (from fnxf_xiii, its notes of 2026-10-21 to 11-17; fnxf_xiii's default, flags 77247): see Deko3DUamFlags.
// Off by default: the shaders' code changes (a graphics-breaking key is off in the base; fnxf_xiii's own version once
// overwrote a pixel shader's colour output, fixed here in all four moving passes), and another DKSH cache file
// (deko3d_shaders.bin is the 1471 flags' only).
REXCVAR_DEFINE_BOOL(banjo_deko3d_uam_pressure, false, "Banjo/Enhancements",
                    "deko3d: uam's register pressure passes (values computed at their first use, also across blocks; a "
                    "shader still above 56 registers compiled again with rematerialisation and the hoist). fnxf_xiii: "
                    "about 9 registers fewer on pixel shaders above 56, the 34 above 64 all at 64 or fewer. Another "
                    "shader cache. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_uam_wide_rows, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-20, GPU): uam reads each bone row of tools/deko3d_glsl_opt.py's aw4 view "
                    "(a uvec4 of storage buffer 15) with one 128-bit load instead of four 32-bit ones (banjo flag 1024): "
                    "the fur vertex shader 48 -> 12 loads, 596 -> 560 instructions; the console's profile shows those "
                    "vertex shaders memory-bound. Same words, same pixels. Aligned by construction: the fetch data's "
                    "storage binding starts on 256 bytes (render/draw.cpp) and a row is element n of 16 bytes. Off: the "
                    "32-bit loads, with a DKSH cache of its own (deko3d_shaders_f447.bin)");
// dmc_devil-nx (e3cbf45e, its audited batch's uam items #37-#39; it shipped them unconditionally in uam with the cache tag
// uam110-sw8-bnx5): each as a banjo flag of its own here, all off, so the default flags stay 1471 and deko3d_shaders.bin
// stays what every port's cache was built with. One on changes Deko3DUamFlags and so the DKSH cache's file name
// (deko3d_shaders_f<flags>.bin, banjo_renut_deko3d.cpp LoadCache): the console compiles into a new cache, or a port builds
// one with tools/deko3d_variant_cache.py and UAM_BANJO_FLAGS=<the flags> in uam's environment. The port gives no timings.
REXCVAR_DEFINE_BOOL(dmc_deko3d_uam_shared_barrier, false, "Banjo/Enhancements",
                    "From dmc_devil-nx (uam flag 1048576): Maxwell scheduling, a variable-latency write or read with no "
                    "consumer in its block on the shared scoreboard barrier 5, so 0-4 stay free inside the block. The "
                    "same results. Another DKSH cache. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(dmc_deko3d_uam_prmt_latency, false, "Banjo/Enhancements",
                    "From dmc_devil-nx (uam flag 2097152), NOT checked against the hardware: PRMT scheduled with a "
                    "latency of 6 (the other integer operations') instead of 15. Wrong results if the GPU takes longer. "
                    "Another DKSH cache. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(dmc_deko3d_uam_uniform_phi, false, "Banjo/Enhancements",
                    "From dmc_devil-nx (uam flag 4194304, with banjo_deko3d_uam_uniform_branches): a phi of uniform "
                    "values whose block every thread reaches through uniform branches counts as uniform, so more "
                    "branches lose their reconvergence point. Another DKSH cache. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(dmc_deko3d_uam_rescue_40, false, "Banjo/Enhancements",
                    "From dmc_devil-nx (uam flag 8388608, with banjo_deko3d_uam_pressure): the register rescue for "
                    "shaders above 40 registers (not 56), with value numbering for the costly operations only. More "
                    "compile time; another DKSH cache. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_diag_null_ps, false, "Banjo/Diagnostics",
                    "Diagnostic (2026-10-20): the fur family's pixel shaders (tools/nullps_shaders.txt) discard at once, so the GPU profile shows their draws' vertex and rasterisation cost alone. The fur vanishes: a measurement, not a picture (configs/banjo_renut_diag_fur_vertex_only.toml)");
// renut-ultimate (2026-11-12, port 118, 's choice): on by default in the base. It acts only in a game whose
// final composite pixel shader is in banjo_renut_smaa_after_ps (N&B's by default): a game that has not set its own runs
// SMAA on no frame (the 10 s "SMAA ... frames" line says 0), and while SMAA is on the colour hand-over is off unless
// sasrt_gpu_handover_with_smaa is on.
REXCVAR_DEFINE_BOOL(banjo_renut_smaa, true, "Banjo/Enhancements",
                    "SMAA 1x (2026-10-21, the user's request; Jimenez et al.'s SMAA, MIT: app/thirdparty/smaa): "
                    "anti-aliasing of the game's 3D image right after its final composite (a draw with one of the pixel "
                    "shaders of banjo_renut_smaa_after_ps), before the HUD is drawn over it, so the HUD and its text stay "
                    "as they are. A copy and three full-screen passes at the target's size (luma edges, blending "
                    "weights, neighbourhood blending; render/smaa.cpp); the in-run A/B target 19 measures its GPU time. "
                    "It smooths the 3D image's edges: not the game's own picture. On by default in the base; a game "
                    "lists its own composite in banjo_renut_smaa_after_ps, or SMAA runs on no frame");
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-19, 's call): high by default; the base's is medium (1).
REXCVAR_DEFINE_INT32(banjo_renut_smaa_quality, 2, "Banjo/Enhancements",
#else
REXCVAR_DEFINE_INT32(banjo_renut_smaa_quality, 1, "Banjo/Enhancements",
#endif
                     "banjo_renut_smaa's preset: 1 = SMAA's medium (8 search steps, no diagonal or corner detection), "
                     "2 = high (16 search steps, diagonal search of 8, corner rounding 25: smoother diagonals, more GPU "
                     "time)")
    .range(1, 2);
REXCVAR_DEFINE_DOUBLE(banjo_renut_smaa_threshold, 0.1, "Banjo/Enhancements",
                      "banjo_renut_smaa's luma edge threshold (SMAA's presets: 0.15 low, 0.1 medium and high, 0.05 "
                      "ultra): lower finds more edges (and softens more texture detail)");
// Port 821 (tekken6-nx, 2026-12-06): Tekken's copy shader also copies into 1024x576 targets earlier in some frames (dialog
// screens); only a draw into a target at least this wide (guest pixels) is the final composite.
REXCVAR_DEFINE_INT32(banjo_renut_composite_min_width, 0, "Banjo/Enhancements",
                     "banjo_renut_smaa_after_ps: a composite draw counts only when its target is at least this many "
                     "guest pixels wide (0 = any, the default). Tekken 6: 1280, the front target; its copy shader also "
                     "writes 1024x576 targets in some frames")
    .range(0, 8192);
// 2026-12-18, "figure out how to hook SMAA, FXAA and upscaling for katamari": Beautiful Katamari's frame (an emulator
// draw log): the 3D scene into one target, two blur passes and the depth-of-field composite (464A90A8C7EB2388) into a second,
// a copy of that (1A1FE07D0DD2A67A) back into the first, the HUD over it, and the same copy shader once more into the second
// target, which goes to the front buffer. The copy shader is also the 2D menus' final copy: as the composite it counts only
// after the depth-of-field composite (banjo_renut_composite_after_ps); and the final copy follows the redirect to the display's
// resolution (banjo_renut_ui_follow_ps), or the frame went back to the internal resolution before the screen.
REXCVAR_DEFINE_STRING(banjo_renut_composite_after_ps, "", "Banjo/Enhancements",
                      "banjo_renut_smaa_after_ps: pairs COMPOSITE:EARLIER (16-digit hex pixel shader hashes, comma "
                      "separated): the composite shader counts only in a frame where a draw by EARLIER came before it "
                      "(a copy shader that other frames, 2D menus, also use). Empty (the default): every listed "
                      "composite counts. Katamari: 1A1FE07D0DD2A67A:464A90A8C7EB2388")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(banjo_renut_ui_follow_ps, "", "Banjo/Enhancements",
                      "Internal resolution: pixel shaders (hex hashes, comma separated) of a final copy. After the "
                      "frame's composite has been scaled to the display's resolution, a draw by one of these into "
                      "another target of the composite target's size and format (once a frame) gets a target at the "
                      "display's resolution too, and the rest of the frame's lookups of that target answer it (the "
                      "copy to the front buffer's target). The draw must write the whole target. Empty (the default): "
                      "off. Katamari: 1A1FE07D0DD2A67A")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09): NFSMW's race composite, VisualTreatment (p_000139) and its depth-of-field form (p_000140),
// as Deko3D-NFSMW's nfsmw_smaa_tras_ps (build 280; 286F09AFE7774F9A composes the 640x360 reflection, not the frame).
REXCVAR_DEFINE_STRING(banjo_renut_smaa_after_ps, "19C0C358044A29BF,0913C1A98DC608E8", "Banjo/Enhancements",
#else
REXCVAR_DEFINE_STRING(banjo_renut_smaa_after_ps, "981A6A58F2ABFA42", "Banjo/Enhancements",
#endif
                      "banjo_renut_smaa: pixel shaders (16-digit hex hashes, comma separated) whose draw is the frame's "
                      "final composite; SMAA runs on its target right after it, once a frame. N&B: 981A6A58F2ABFA42, "
                      "the bloom and depth-of-field composite before the HUD (emulator trace of 2026-10-21)");
// ssasr-nx (2026-12-01, for 1.0.1): composites
// SMAA also follows that are not the gameplay frame's (the menus' own: SSASR's 3D menus composite with D6F2FBF7B8B8BD8C,
// the race's shader with other constants). banjo_renut_smaa_after_ps also says which frames are gameplay (the internal
// resolution and the HUD's upscale follow its shaders: render/surfaces.cpp, render/ui_scale.cpp), so a menu composite
// listed there would draw the menus at the race's resolution; listed here, SMAA alone runs after it (once a frame, before
// the menu's 2D, as after the race's).
REXCVAR_DEFINE_STRING(banjo_renut_smaa_also_after_ps, "", "Banjo/Enhancements",
                      "banjo_renut_smaa: more pixel shaders (16-digit hex hashes, comma separated) whose draw is a "
                      "composite SMAA runs after (the menus' own), without counting the frame as gameplay as "
                      "banjo_renut_smaa_after_ps does (no internal resolution or HUD upscale). SSASR: D6F2FBF7B8B8BD8C");
// banjo-nx (2026-10-21, internal resolution, 's request; sa2-nx and Peggle 2 switch resolution by mode too).
REXCVAR_DEFINE_INT32(banjo_renut_render_height_handheld, 720, "Banjo/Enhancements",
                     "NOT exact, the user's request (2026-10-21): on deko3d, the height of the 3D image in handheld mode: "
                     "720 = the game's 1280x720; 648 = 1152x648 (0.81 of the pixels to shade); any height from 360 to "
                     "1080, rounded to a multiple of 9 (whole pixels at every 16:9 size the game uses; package 36z2). "
                     "The HUD, menus and text stay at the display's resolution: right after the game's final "
                     "composite (banjo_renut_smaa_after_ps) and SMAA the image is scaled to it "
                     "(banjo_renut_upscale_filter) and the HUD is drawn over the full-size copy (render/ui_scale.cpp). "
                     "Frames without that composite for half a second (menus, loading) are drawn at the display's "
                     "resolution whole. Shadow maps and the post-processing buffers keep the console's sizes. From the "
                     "next frame")
    .range(360, 1080);  // port 196 (S4ep1-nx's): from 480; a game drawing 1920x1080 is half at 360 (960x540)
REXCVAR_DEFINE_INT32(banjo_renut_render_height_docked, 720, "Banjo/Enhancements",
                     "NOT exact, the user's request (2026-10-21): banjo_renut_render_height_handheld for docked mode "
                     "(864 = 1536x864, 1.2x the game's; 900 = 1600x900; with banjo_renut_display_height_docked = 1080 "
                     "the HUD at 1920x1080). From the next frame on deko3d (blur-nx 2026-11-18), else read at start")
    .range(360, 1080);  // port 196 (S4ep1-nx's): from 480
REXCVAR_DEFINE_INT32(banjo_renut_display_height_docked, 720, "Banjo/Enhancements",
                     "The display's resolution when docked on deko3d (2026-10-21; the swapchain change from sa2-nx "
                     "1.0.3.1): 720 = 1280x720, which the console scales to the TV; 1080 = the swapchain made at "
                     "1920x1080 and the HUD, menus and text drawn at it (1.5x). Docking and undocking switch at the next "
                     "frame")
    .range(720, 1080);
REXCVAR_DEFINE_BOOL(banjo_renut_host_mips, true, "Banjo/Enhancements",
                    "Renut's renderer: a resolve destination drawn above 1x (docked: the 3D image at 1.2x, the HUD at "
                    "1.5x) gets an extra host mip level, rebuilt after every resolve, so minified reads of it filter as "
                    "the guest's 1x texture would (Renut's, made for 1440p and 4K). Off (2026-10-21, NOT exact above "
                    "1x): level 0 only, as at 1x and in handheld mode; the console log of 36z had it at 4 ms a docked "
                    "frame (\"resolve host mip levels\")");
REXCVAR_DEFINE_INT32(banjo_renut_upscale_filter, 0, "Banjo/Enhancements",
                     "The scaling of the 3D image from banjo_renut_render_height_* to the display's resolution "
                     "(2026-10-21): 0 = bilinear (one sample a pixel: the cheapest; the user's choice, every config), "
                     "1 = bicubic Catmull-Rom (five bilinear samples a pixel, sharper), 2 = AMD FidelityFX Super "
                     "Resolution 1 (pgr4-nx 2026-12-11: EASU's edge-adaptive upscale, then RCAS's sharpening, "
                     "renut_fsr_sharpness; render/ui_scale.cpp), 3 = nearest (the nearest texel: the cheapest pass, "
                     "blocky), 4 = the Switch GPU's 2D engine scaling linearly (no shader), 5 = FSR 1 Lite (pgr4-nx "
                     "2026-12-11: EASU alone, no RCAS: cheaper, a little softer), 6 = MAKO Scaler (the user 2026-12-18: "
                     "MAKO's one-pass sharpened cubic with anti-ringing and bounded sharpening, renut_mako_sharpness; "
                     "shaders/host/ui_upscale_mako_ps.hlsl), 7 = FSR 3.1 (port 1341, from mf2_nx / tw2de_nx: AMD "
                     "FidelityFX Super Resolution 3.1, temporal: detail and anti-aliasing out of the frames before, in "
                     "place of SMAA / FXAA; deko3d only; render/fsr3.cpp, renut_fsr3_*; where it cannot run, "
                     "renut_fsr3_fallback's). The game menu's Upscaling row: 3, 0, 2 (FSR Full), 5 "
                     "(FSR Lite), 6 (MAKO) or 7 (FSR 3.1)")
    .range(0, 7);
// pgr4-nx (2026-12-11):
// RCAS's sharpness in stops (AMD's scale: 0 the sharpest, each stop halves it), with banjo_renut_upscale_filter 2.
// pgr4-nx (2026-12-11, the user: FXAA at 40-45 % of SMAA's cost, FSR 1 at 40-45 % of its first form's): the thresholds
// that decide which pixels take the full filter. FSR: a pixel whose taps' green spans less than renut_fsr_flat takes
// the bilinear sample (EASU) or stays as it is (RCAS). FXAA: an edge needs a contrast of renut_fxaa_threshold against
// its brightest luma, and at least renut_fxaa_threshold_min.
// 2026-12-18, "can we add mako spatial upscaling as an option to the base ... we don't need it's smaa": MAKO Scaler's
// sharpening (github.com/eugeniosegala/MAKO, GPL-3.0-or-later), with banjo_renut_upscale_filter 6.
REXCVAR_DEFINE_DOUBLE(renut_mako_sharpness, 0.8, "Renut",
                      "MAKO Scaler (banjo_renut_upscale_filter 6): its sharpening, 0 (none: the clamped cubic with "
                      "anti-ringing alone) to 1; MAKO's own default 0.8")
    .range(0.0, 1.0);
// 2026-12-18, "I want it to be as cheap as FSR 1 full at minimum ... do all 4 on by default": MAKO's fast form and
// its flat test.
REXCVAR_DEFINE_BOOL(renut_mako_fast, true, "Renut",
                    "MAKO Scaler (banjo_renut_upscale_filter 6), its fast form: the middle of its nine taps from the four "
                    "texels it loads anyway, and on the deko3d back end its source a bound texture (uam's short loads: "
                    "304 instructions and 53 registers against 316 and 72); the same filter. false: the plain port "
                    "(shaders/host/ui_upscale_mako_ps.hlsl)");
REXCVAR_DEFINE_BOOL(renut_mako_fp16, true, "Renut",
                    "MAKO Scaler's fast form on the deko3d back end: its eight samples summed in packed halves (TEXS.F16, uam "
                    "patch 19): 292 instructions and 48 registers against 304 and 53; the sum to about 1/2048 of its size. "
                    "false: the FP32 fast form. No effect on the PC back ends");
REXCVAR_DEFINE_DOUBLE(renut_mako_flat, 1.0 / 32.0, "Renut",
                      "MAKO Scaler's fast form: where the 2x2 texels around a pixel span less than this in R, G and B, "
                      "their bilinear sample (as FSR 1's renut_fsr_flat; NOT exact: MAKO's result there differs from it by "
                      "less than twice this); 0: every pixel filtered")
    .range(0.0, 0.25);
REXCVAR_DEFINE_DOUBLE(renut_fsr_flat, 1.0 / 32.0, "Renut",
                      "FSR 1 (banjo_renut_upscale_filter 2): a pixel whose neighbourhood's green spans less than this "
                      "takes the bilinear sample in EASU and no sharpening in RCAS (cheaper, the same picture where "
                      "there is no edge); 0: every pixel filtered")
    .range(0.0, 0.25);
REXCVAR_DEFINE_DOUBLE(renut_fxaa_threshold, 0.125, "Renut",
                      "FXAA: the local contrast an edge needs, relative to its brightest luma (the console form's 0.125; "
                      "higher: fewer pixels smoothed, cheaper)")
    .range(0.03, 0.5);
REXCVAR_DEFINE_DOUBLE(renut_fxaa_threshold_min, 0.0625, "Renut",
                      "FXAA: the least contrast an edge needs, in dark areas (0.05-0.0833 in FXAA's presets)")
    .range(0.0, 0.25);
REXCVAR_DEFINE_DOUBLE(renut_fsr_sharpness, 0.25, "Renut",
                      "FSR 1's sharpening (RCAS) with banjo_renut_upscale_filter 2, in stops: 0 the sharpest, each stop "
                      "half as sharp (AMD's scale); 0.25 by default")
    .range(0.0, 2.0);
// pgr4-nx (2026-12-11, the user: FSR 1 at 2.5-3.0 ms): FSR 1 in three passes (render/ui_scale.cpp): the bilinear sample
// everywhere with a depth mask of the pixels EASU and RCAS change (shaders/host/fsr_flat_ps.hlsl), then each where the
// mask says (the depth test drops the rest before they are shaded). The same image; at an upscale only.
REXCVAR_DEFINE_BOOL(renut_fsr_masked, false, "Renut",
                    "FSR 1 (banjo_renut_upscale_filter 2) in three passes: a flat pass marks the pixels EASU and RCAS "
                    "change, then each runs there alone. The same image");
// pgr4-nx (2026-12-11): each console mode's anti-aliasing of the 3D
// image, the game menu's two rows: "Off", "SMAA" (banjo_renut_smaa's passes) or "FXAA" (render/fxaa.cpp: one pass,
// cheaper than SMAA). Unset (the default ""): SMAA's keys as before (banjo_renut_smaa_handheld / _docked, or
// banjo_renut_smaa): on is "SMAA", off "Off" (LatchAaKeys writes that into the key at start, so the menu shows it).
// pgr4-nx (2026-12-11, the user: the console runs shorter): settings taken in turn during one run, so one boot measures
// several (the GPU profile's labels per phase). Phases separated by ',': "aa:off", "aa:smaa", "aa:fxaa" (the anti-
// aliasing), "up:N" (banjo_renut_upscale_filter N), "msaa:N" (msaa_level N), "fu:N" / "su:N" (renut_fxaa_fused / renut_smaa_fused), "fc:N" (renut_fxaa_copy),
// "fm:N" (renut_fsr_masked), "base" (nothing changed) and "set:NAME=VALUE" (port 2012: any setting that can change while the game runs, put
// back after its phase; tools/gpu_bench.py compares each phase with the "base" before and after it); each holds for
// renut_diag_bench_cycle_reports GPU profile reports (renut_gpu_profile on), then the next, round. Each report's line
// names its phase ("[cycle aa:smaa]"); the first of a phase mixes the two (frames in flight): the reader skips it.
REXCVAR_DEFINE_STRING(renut_diag_bench_cycle, "", "Renut/Diagnostics",
                      "Diagnostics: settings in turn at the GPU profile's reports (aa:off|smaa|fxaa|taa|cmaa2, up:N, msaa:N, fu:N, su:N, fc:N, fm:N, mf:N "
                      "(MAKO: 0 plain, 1 fast, 2 fast without the flat test, 3 FP16), base, set:NAME=VALUE, "
                      "separated by commas); empty off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_diag_bench_cycle_reports, 4, "Renut/Diagnostics",
                     "Diagnostics: GPU profile reports each phase of renut_diag_bench_cycle holds")
    .range(1, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr4-nx (2026-12-11): FXAA and the bilinear upscale in one pass
// (shaders/host/fxaa_upscale_ps.hlsl) when FXAA's image is upscaled with banjo_renut_upscale_filter 0; false: FXAA into
// its texture, then the upscale reads it (two passes). Off: e170's console A/B at 612p to 720p had the one pass at
// 4.23 ms against the two passes' 1.80 (FXAA 1.22, the upscale 0.58): each output pixel redoes FXAA for the edge texels
// of its 2x2 footprint, and 26 % of the city's source texels are edges (FXAA's edge path 1.05 times an output pixel
// against 0.19; 56 % of the 32-pixel warps on the slow path).
REXCVAR_DEFINE_BOOL(renut_fxaa_fused, false, "Renut",
                    "FXAA with the bilinear upscale after it: both in one pass (no FXAA texture written and read "
                    "again; slower on the console: 4.23 ms against 1.80). false: two passes");
// pgr4-nx (2026-12-11): SMAA's blend and the
// bilinear upscale in one pass (shaders/host/smaa_upscale_ps.hlsl; its edge pass then writes no colour copy) when
// SMAA's image is upscaled with banjo_renut_upscale_filter 0. Not the two-pass form's bytes (no rounding in between).
// Off: e171's console A/B at 612p to 720p, SMAA's labels with the upscale and the HUD's: 2.91 ms against the separate
// passes' 2.57 (the edge pass without its colour copy 0.12 ms cheaper, but the one pass 1.43 against the blend's 0.29
// and the upscale's 0.66: each output pixel blends the weighted texels of its 2x2 footprint again).
REXCVAR_DEFINE_BOOL(renut_smaa_fused, false, "Renut",
                    "SMAA with the bilinear upscale after it: its blend in the upscale's pass (no blend pass, no colour "
                    "copy; slower on the console: 2.91 ms against 2.57). false: separate passes");
REXCVAR_DEFINE_STRING(renut_aa_handheld, "", "Renut",
                      "Handheld mode's anti-aliasing of the game's 3D image: Off, SMAA, FXAA (cheaper than SMAA), CMAA2 (port 2060) or TAA (port 1866). "
                      "Unset: SMAA as banjo_renut_smaa_handheld (or banjo_renut_smaa) says. Applied at once");
REXCVAR_DEFINE_STRING(renut_aa_docked, "", "Renut",
                      "TV mode's (docked) anti-aliasing of the game's 3D image: Off, SMAA, FXAA (cheaper than SMAA), CMAA2 (port 2060) or TAA (port 1866). "
                      "Unset: SMAA as banjo_renut_smaa_docked (or banjo_renut_smaa) says. Applied at once");
REXCVAR_DEFINE_INT32(banjo_renut_diag_smaa_compare_s, 0, "Banjo/Diagnostics",
                     "banjo_renut_smaa comparison pictures (2026-10-21): every N seconds the same frame's 3D image "
                     "before and after SMAA (the HUD not drawn yet) as capturas/smaa_NNN_off.tga and _on.tga next to "
                     "the NRO, at full size (0 = off; render/smaa.cpp). With CMAA2 chosen (port 2062): capturas/cmaa2_NNN_off.tga and _on.tga "
                     "(to run Intel's own passes on the first and compare)");
// Port 164 (from fnxf_xiii, its note of 2026-11-05): backend/video.cpp detail::PieceDraws.
REXCVAR_DEFINE_BOOL(banjo_deko3d_progressive_submit, true, "Banjo/Enhancements",
                    "deko3d: a frame's command list ends at a kick once it holds a quarter of the previous frame's draws "
                    "(40 at least, up to 6 pieces a frame), so the GPU works on the frame while the game and the render "
                    "thread still make the rest (fnxf_xiii: a 195-draw frame never reached the fixed 200 and went to the "
                    "GPU only at the present). banjo_deko3d_eager_kicks, when set, keeps its fixed 100. false: 200 draws, "
                    "3 pieces, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_eager_kicks, false, "Banjo/Enhancements",
                    "Input latency A/B (2026-10-20): the frame goes to the GPU in more, earlier parts: a command list ends at a game kick once it holds 100 draws (not 200, at most 6 a frame, not 3) and goes to the GPU at that kick (its upload memory cleaned first), not at the next one. At the frame cap the GPU then works while the render thread is still replaying the frame instead of mostly after the present: the frame is done sooner after its controller read (the [latency] line's \"input -> GPU done\"). The same commands in the same order (configs/banjo_deko3d_eager_kicks_ab.toml; in-run A/B target 18)");
REXCVAR_DEFINE_BOOL(banjo_deko3d_skin_once, false, "Banjo/Enhancements",
                    "GPU A/B (2026-10-20): the fur's skinned meshes (tools/skinonce_shaders.txt) skinned once a frame: a part's first draw of the frame writes each vertex's three skinned matrix rows to a buffer (constant 913, shared word v[84].z = 1), its other shells read them there (= 2) instead of loading 12 bone rows and blending them (the vertex shader about half as long). Only where every input of the skinning is the same draw for draw (shaders, index and vertex buffers, bone data and its constants); the same rows, bit for bit, so the same pixels (configs/banjo_deko3d_skin_once_on.toml; in-run A/B target 17)");
REXCVAR_DEFINE_BOOL(banjo_deko3d_light_branch, false, "Banjo/Enhancements",
                    "GPU A/B (2026-10-20): in the heaviest lit pixel shaders (tools/lightbranch_shaders.txt) each point light's work runs in a branch on its attenuation test, so warps whose pixels the light does not reach skip it (a light is about 35 instructions); where every light reaches, the branches cost a few instructions. The same pixels; whether it is faster is the console's to say (configs/banjo_deko3d_light_branch_on.toml)");
REXCVAR_DEFINE_BOOL(banjo_deko3d_gpr32, false, "Banjo/Enhancements",
                    "GPU A/B (2026-10-19): the pixel shaders of 33-40 GPRs (the fur family, the top of the GPU profile) "
                    "compiled with 32 at most, so the GPU keeps every warp slot (64 instead of about 48) to hide texture "
                    "latency, at the price of a few spills (the fur shader: 15 loads, 5 stores). The same pixels; "
                    "whether it is faster is the console's to say (configs/banjo_deko3d_gpr32_on.toml)");
REXCVAR_DEFINE_BOOL(banjo_deko3d_early_z, true, "Banjo/Enhancements",
                    "GPU (2026-10-19): a pixel shader that discards (alpha test) in a draw that writes neither depth "
                    "nor stencil (the blended fur shells, particles) gets its depth test before it "
                    "(layout(early_fragment_tests), constant 909): the pixels the depth test rejects no longer run it. "
                    "The same pixels: with no depth or stencil write the discard has nothing to undo");
REXCVAR_DEFINE_BOOL(banjo_deko3d_txq_constants, true, "Banjo/Enhancements",
                    "GPU (2026-10-19): a pixel shader's texture size queries of level 0 read the size from a buffer "
                    "plume deko3d fills from the views it binds, instead of a texture instruction per pixel (A5E2, the "
                    "full-screen pass second in the GPU profile, ran 4 fetches and 4 queries a pixel; the fur shells' "
                    "stacked textures 1). Specialization constant 908 (tools/deko3d_glsl_opt.py, pass txq)");
REXCVAR_DEFINE_BOOL(banjo_deko3d_txq_verify, false, "Banjo/Enhancements",
                    "Test of banjo_deko3d_txq_constants: the shaders run the query as before and paint the pixel "
                    "magenta where the buffer's size differs (constant 908 = 2; the variants compile at run time)");
REXCVAR_DEFINE_BOOL(banjo_deko3d_early_hoist, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-18): in a pixel shader with Renut's early alpha test, the main body's first "
                    "texture region (the fur's texture-array or 2D fetch) goes ahead of the test, so uam drops the "
                    "test's copy of it (specialization constant 907; the fur shader 4 texture fetches fewer, 2 more "
                    "registers). Same pixels");
REXCVAR_DEFINE_BOOL(banjo_renut_depth_words_lazy, true, "Banjo/Enhancements",
                    "Renut's renderer (2026-10-19): a depth resolve writes its words target (the 8_8_8_8 view of the "
                    "resolved memory, depth and stencil as bytes) only for destinations something reads that way (on "
                    "the emulator route: the depth of field's, 1 of 5 resolves a frame; the shadow maps' never), and "
                    "in the first 300 resolves of each. A read of words not written is served by writing them then "
                    "from the unchanged source; the 10 s depth resolve line counts both. Same pixels");
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-11): on in NFSMW, single-sampled depth too (render/draw.cpp): its scene depth resolve is never read.
REXCVAR_DEFINE_BOOL(vivapinata_depth_resolve_skip_unread, true, "Banjo/Enhancements",
#else
REXCVAR_DEFINE_BOOL(vivapinata_depth_resolve_skip_unread, false, "Banjo/Enhancements",
#endif
                    "vivapinata-nx (2026-11-12, NOT exact in principle, off; A/B 156): a depth resolve of a "
                    "multisampled target into a destination nothing has read yet is not drawn. The first time anything "
                    "reads such a destination (sampled, or through its words) its resolve is drawn then (from the "
                    "target's newer content if it has changed since: that once not the same pixels) and every later "
                    "one. For a game that leaves depth resolves unread (Viva Pinata samples its copies: nothing to skip)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1075 (nfsmw-nx, 2026-12-26: "multisampled = true" there): Most Wanted resolves its 1280x720 scene depth every frame, a
// part of a 1280x736 target (so never handed over), and nothing reads it: ~1.7 ms of its GPU frame on its console.
#if defined(NFSMW_MOTOR_BASE)
REXCVAR_DEFINE_BOOL(renut_depth_resolve_skip_unread_1x, true, "Renut",  // nfsmw-nx: its game's
#else
REXCVAR_DEFINE_BOOL(renut_depth_resolve_skip_unread_1x, false, "Renut",
#endif
                    "vivapinata_depth_resolve_skip_unread's rule for single-sampled depth targets (either key alone acts on "
                    "its own targets): a depth resolve into a destination nothing has read yet is not drawn until "
                    "something reads it, and always after. Off: not exact in principle, the first read finds the target's "
                    "newer content when it has changed since. For a game whose log (sasrt_gpu_diag_depth_words) shows depth "
                    "resolves that are never read")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool banjo::renut_gpu::DepthResolveSkipUnread1xOn() {
  return REXCVAR_GET(renut_depth_resolve_skip_unread_1x);  // (kInitOnly: port 1446, no guard)
}
REXCVAR_DEFINE_BOOL(banjo_deko3d_depth_handover, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-19, GPU): a depth resolve of a whole depth target into a texture of its "
                    "size that needs no words is not drawn: the texture is sampled from the target's image until the "
                    "target is bound again (then the resolve is drawn after all), and at the target's next whole clear "
                    "the texture takes that image and the target another. The shadow maps, resolved and cleared once a "
                    "frame, are never copied. The float a resolve writes is the depth it loads: same pixels");
// kameo-nx (2026-11-03, the GPU round from the third console run; docs/kameo-notes.md).
REXCVAR_DEFINE_BOOL(banjo_deko3d_color_handover, true, "Banjo/Enhancements",
                    "deko3d renderer: a whole colour resolve into a texture of its size and format is not drawn: the "
                    "texture is sampled from the target's image until a draw writes the target (then it is drawn after "
                    "all), and at the target's next whole clear the texture takes that image and the target another. "
                    "Kameo's 512x512 render-to-texture loop, resolve-and-clear 12 times a frame, is never copied. Every "
                    "texel is the one the copy would write: same pixels. About 20 MB of GPU memory more");
REXCVAR_DEFINE_BOOL(banjo_deko3d_scanout_handover, true, "Banjo/Enhancements",
                    "deko3d renderer: the frame's last resolve, left in the target's image (banjo_deko3d_color_handover), "
                    "is scanned out from there, not copied first. Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_depth_handover_sampled, true, "Banjo/Enhancements",
                    "deko3d renderer: a draw that writes neither depth nor stencil samples a depth resolve from the image "
                    "of its own depth target, which it only tests, instead of having the resolve drawn first. Kameo draws "
                    "2 full-screen depth resolves a frame for this. Same pixels: the image does not change in that draw");
REXCVAR_DEFINE_BOOL(banjo_deko3d_depth_read_layout, true, "Banjo/Enhancements",
                    "deko3d renderer: a depth target just sampled stays in the read layout while draws that write neither "
                    "depth nor stencil use it: no barrier each way between them. Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_resolve_keeps_target, true, "Banjo/Enhancements",
                    "deko3d renderer: a colour resolve that draws nothing leaves the render targets bound. Same pixels");
REXCVAR_DEFINE_BOOL(banjo_renut_present_no_pow, true, "Banjo/Enhancements",
                    "The scan-out skips its pow at an output gamma of 1. Its inputs are 8-bit values and its output is "
                    "8-bit, so the result rounds the same: same pixels");
REXCVAR_DEFINE_BOOL(banjo_renut_present_texel_load, true, "Banjo/Enhancements",
                    "The scan-out loads the texel when the frame covers the output one to one, instead of filtering at "
                    "its centre: same pixels");
REXCVAR_DEFINE_BOOL(banjo_renut_gamma_upload_once, true, "Banjo/Enhancements",
                    "The game's gamma ramp is copied to its texture when it changes, and every frame only for the first "
                    "300 (a frame's list can be dropped at start-up). The copy, every frame, cost a full GPU barrier "
                    "before it and another with an L2 invalidate after it. Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_depth_handover_readonly, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-28, GPU block): a handed-over depth resolve (banjo_deko3d_depth_handover) "
                    "is not drawn when its target is bound again for draws that write neither depth nor stencil (the "
                    "image stays as the resolve read it); only before a draw that writes them, a draw that samples it "
                    "with the target bound, or the target's next whole clear (the texture takes the image). The "
                    "night_final city drew all 438 handed resolves a 10 s after all at such binds. Same pixels. "
                    "In-run A/B target 64");
REXCVAR_DEFINE_BOOL(banjo_deko3d_depth24, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-19, GPU): a D24S8 depth target (the shadow maps, small render-to-texture "
                    "targets) as 24-bit unorm depth with stencil, the Xenos's own format, instead of 32-bit float: half "
                    "the bytes written by its draws and read by its resolves and samples. Its depth is then the 24-bit "
                    "value the Xbox 360 keeps (the float target held more bits than the console). The 20e4 float depth "
                    "(D24FS8) stays 32-bit float");
REXCVAR_DEFINE_BOOL(banjo_deko3d_push_constants, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-19, render-thread proposals 2 and 5): a draw's float constants and "
                    "SharedConstants go into three fixed uniform buffers as pipelined updates (dkCmdBufPushConstants) "
                    "of the 64-byte groups that differ from what the GPU holds, instead of a new ring allocation of "
                    "the whole set per draw (4,352 and 1,344 bytes), cleaned at the submit and bound again. Same values "
                    "for every register a shader reads");
REXCVAR_DEFINE_BOOL(banjo_deko3d_push_constants_verify, false, "Banjo/Diagnostics",
                    "banjo_deko3d_push_constants: after every draw's updates, checks that the model of the uniform "
                    "buffers holds the guest's value of every register the shaders read (and their literals), and "
                    "logs a draw where it does not (a test: slower)");
// renut-ultimate (2026-11-16, port 145; tw2de_nx's tw2de_async_present of 2026-11-13, ON at the user's word: "port the
// speed ups as on by default"). Read by name in sdk/src/ui/switch_perf.cpp at the first present.
REXCVAR_DEFINE_BOOL(banjo_async_present, true, "Banjo/Enhancements",
                    "Switch (tw2de_nx): the window's two binder calls of a present (queue the image, dequeue the next "
                    "one: 2.7 ms a frame in tw2de_nx's heaviest stretch) are made by a helper thread, so the renderer's "
                    "feed thread records the next frame instead of waiting for the compositor's answers. The same calls "
                    "in the same order. false: on the presenting thread, as before");
// Port 1111 (nfsmw-nx's issue 38, tekken6-nx, 2026-12-26). Read by name in sdk/src/ui/switch_perf.cpp.
REXCVAR_DEFINE_BOOL(switch_dequeue_retry, true, "Banjo/Enhancements",
                    "Switch: when the display refused the buffer that banjo_async_present asked for ahead of time (the "
                    "console was being docked or undocked), the present asks again itself instead of ending the game "
                    "with error 2359-0001. Nothing changes while no request is refused. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// deadpool-nx (2026-11-17, its checkpoint 8c90b5ca): StatsRenderThreadFrame and banjo_renut_tuning.h's NoteWorkload*.
REXCVAR_DEFINE_BOOL(deadpool_switch_profiler_counters, false, "Banjo/Diagnostics",
                    "deadpool-nx (a diagnostic): Renut's renderer counts a frame's draws, submits, resolves, texture "
                    "uploads, uploaded MB (textures and converted streams) and pipelines made for the Switch profiler's "
                    "per-frame line (counters 5, 7, 9, 14, 15, 16), which only the emulated GPU fed: under Renut it "
                    "read 0. A plain add a draw on the render thread. Read at the renderer's start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-11-21): off on the Switch (the user, after console c41: with it the render thread +1.7 % a draw, the GPU
// +1.65 % a draw, -2.3 % fps in Showdown Town; what it buys is input latency).
REXCVAR_DEFINE_BOOL(banjo_deko3d_kick_submit, BANJO_SWITCH_DEFAULT(false, true), "Banjo/Enhancements",
                    "deko3d renderer (2026-10-19, input latency): at the game's kicks (several a frame) the command "
                    "list recorded so far is ended and handed to the GPU at the next kick, instead of the whole frame "
                    "at the present: the GPU starts a frame's work while the render thread still records the rest, so "
                    "the frame (and the controller input in it) reaches the screen sooner. At most 3 more lists a "
                    "frame, each of at least 200 draws. Same commands in the same order");
REXCVAR_DEFINE_BOOL(banjo_deko3d_latency_trim, false, "Banjo/Enhancements",
                    "Input latency (2026-10-20, deko3d, no vsync): where the GPU is the limit a recorded frame waited in "
                    "the GPU's queue behind the one running (the GPU's frame time less the recording time: 30 ms and "
                    "more in the heaviest scenes) and the game had read its controller that much earlier than needed. "
                    "On: after each present the render thread waits until the GPU has finished all but the frame's last "
                    "part (a fence at each kick submission), so the next frame is recorded, and the game thread "
                    "released, just in time; if the GPU then runs dry it stops for 60 frames. The [latency] line's "
                    "\"input -> GPU done\" and the \"latency trim\" line say what it does. Same pixels");
REXCVAR_DEFINE_BOOL(banjo_late_input, true, "Banjo/Enhancements",
                    "Input latency (2026-10-19): when the render thread is the slower one, the game's frame waits at "
                    "its Swap for the frame before; its controller read is delayed by the least such wait of the last "
                    "16 frames, less 2 ms, so the frame starts later with newer input and still reaches the render "
                    "thread in time (backend/render_thread.cpp). No wait (the game thread or the frame cap the limit): "
                    "no delay. The [latency] line every 10 s gives input -> swap -> present");
REXCVAR_DEFINE_BOOL(banjo_deko3d_ring_cleaner, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-19, render-thread proposal 23): the upload ring's cache clean (what the "
                    "CPU wrote, written out for the GPU before each submit) done at each kick by a thread on the "
                    "background core instead of by the render thread at the submit; a range the thread has not "
                    "started when the submit needs it is cleaned by the render thread. Same memory for the GPU");
REXCVAR_DEFINE_BOOL(banjo_renut_store_cards, true, "Banjo/Enhancements",
                    "Renut's renderer (2026-10-19): cached vertex and index copies proven by the store cards (every "
                    "guest store outside the stack marks its 4 KB page, tools/store_cards.py) instead of hashing them "
                    "at their first use after every kick; a page written since is hashed as before. Only with "
                    "banjo_renut_exact_streams, and only when the generated code marks the cards. The same pixels");
REXCVAR_DEFINE_BOOL(banjo_renut_store_cards_verify, false, "Banjo/Diagnostics",
                    "PC test of banjo_renut_store_cards: every copy the cards prove is hashed as well, and a copy whose "
                    "bytes changed under clean cards is logged (a writer of guest memory that marks none) and hashed");
REXCVAR_DEFINE_BOOL(banjo_renut_cpu_memos, true, "Banjo/Enhancements",
                    "Renut's renderer (2026-10-19): the render thread's per-draw lookups memoised (render targets, "
                    "texture bindings, vertex streams, memexport checks), each keyed by everything its lookup reads and "
                    "an epoch bumped by every change of what it reads. The same results");
REXCVAR_DEFINE_BOOL(banjo_renut_pipeline_memo, true, "Banjo/Enhancements",
                    "Renut's renderer (2026-10-19): a 64-entry memo of the pipeline each key gave (built, or the generic "
                    "one a specialisation draws with while pending or after failing), before the key's XXH3 and the "
                    "map. The same pipelines");
REXCVAR_DEFINE_BOOL(banjo_renut_resolve_skip, true, "Banjo/Enhancements",
                    "Renut's renderer (2026-10-19): a resolve the same as the last one into its texture (same source, "
                    "rectangle and place) whose source nothing has written since (no draw that can write it, no clear) "
                    "is not done again: the texture already holds it. The count is in the 10 s depth resolve line. Same "
                    "pixels");
REXCVAR_DEFINE_INT32(banjo_deko3d_compile_priority, 0x3E, "Banjo/Enhancements",
                     "deko3d renderer (2026-10-18): the uam shader compile thread's priority (Horizon: higher is lower; "
                     "the game's threads are 0x3B, the render thread 0x2C), on banjo_background_compile_core; a thread "
                     "waiting for a compile lends its priority. 0: as created (any core). 2026-10-23: an application's "
                     "lowest is 0x3B, so 0x3E was refused (the thread ran at 0x3B); the lowest allowed is taken and the "
                     "log says which (banjo_deko3d_background_compile_share keeps it off the game's CPU)");
REXCVAR_DEFINE_INT32(banjo_renut_prebuild_release_s, 180, "Banjo/Enhancements",
                     "Renut's renderer (2026-10-28, the heap): pipelines the prebuild made from the list that no draw "
                     "has taken for this many seconds go back to the heap (the list holds every level's pipelines: "
                     "12,953 of 16,358 unused in the d4 city, the heap at 2.9 of 3.08 GB). Their jobs stay: a draw "
                     "that asks later has it built again (a specialised one draws with the generic pipeline "
                     "meanwhile: the same pixels). 0: they stay built")
    .range(0, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_deko3d_background_compile_share, 10, "Banjo/Enhancements",
                     "deko3d renderer (2026-10-23): the share of its core (percent, 1-100) the background shader "
                     "compiles may use. The uam thread cannot run below the game's threads (0x3B is an application's "
                     "lowest priority) and took about half of core 2 from them while a backlog compiled; after each "
                     "background compile it now rests in proportion (at most 30 s). A compile a draw waits for ends the "
                     "rest and is never held back. 100: no rests. Same pixels (the generic variant draws meanwhile). "
                     "2026-10-28: 10 (was 25): the c4 console runs compiled run-time variants without end (50 and 135 "
                     "a run, about 2.1 s each), a quarter of core 2 taken from saturated game cores");
REXCVAR_DEFINE_BOOL(banjo_deko3d_async_cache_reads, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-23, the console's stutters on entering an area: hundreds of new pipelines, "
                    "each variant read from deko3d_shaders.bin on the card by the render thread): a variant the cache "
                    "file holds is read on the uam thread, ahead of the compiles, while the draw uses the shader's "
                    "generic variant (as banjo_deko3d_async_variants does for one that compiles). Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_compile_wait_boost, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-23, the user's request): while a draw waits for a shader compile (the "
                    "game stopped: a blocking compile, not a background one), the console in boost mode "
                    "(appletSetCpuBoostMode FastLoad: CPU 1785 MHz, the GPU at 76.8 MHz, which has nothing new to do "
                    "while the frame waits), normal again the moment the compile is done. Background compiles and "
                    "those the pipeline prebuild waits for never boost. The deko3d report line counts the boosts");
REXCVAR_DEFINE_BOOL(banjo_deko3d_fast_first_compile, true, "Banjo/Enhancements",
                    "deko3d renderer (mk9-nx 2026-10-24; port 56): a shader compile a draw waits for (a generic variant "
                    "missing from the DKSH cache; the game stopped) is a single back-end pass, about a quarter of a "
                    "pixel shader's full compile, and is stored in the cache as it is. Background compiles stay full. "
                    "false: every compile full");
REXCVAR_DEFINE_BOOL(banjo_deko3d_barrier_merge, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-19, GPU): barriers recorded one after another with no GPU work between "
                    "them are emitted as one (the strongest wait, every invalidation) right before the next command "
                    "that does work: one pipeline drain instead of several. Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_async_variants, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-21, after a console freeze in a run-time shader compile that never ended): "
                    "a shader variant missing from the DKSH cache is compiled in the background while its draws use the "
                    "shader's generic variant (the same pixels: it reads at run time what the specialised one folds), "
                    "and the pipeline takes its own variant once it is done. No draw waits for a compile; the generic "
                    "variants of every game shader are in the cache (tools/deko3d_variant_cache.py --generic). Off: the "
                    "draw waits for the compile, as before. Read at start");
REXCVAR_DEFINE_BOOL(banjo_deko3d_texture_skip, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-27, render thread night, A/B 39): a draw whose pipeline, descriptors and "
                    "texture words (the shared constant lines its bindings read) are those of plume's last bindTextures "
                    "run binds nothing and reads no handle (each colour draw read every binding's words before). Same "
                    "bindings. Read at start");
REXCVAR_DEFINE_BOOL(banjo_deko3d_provisional_count, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-28, render-thread round, A/B 68): plume counts its provisional pipelines "
                    "(those still waiting for a background shader variant); while there are none, a draw does not read "
                    "its pipeline object to ask (0.9 % of the render thread in night_gpu5's profile). The same answer. "
                    "Read at start");
REXCVAR_DEFINE_BOOL(banjo_deko3d_vtx_dedupe, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-26, Unleashed-style step 2): a vertex buffer slot bound again with the "
                    "range it holds in the command list is not sent again (every draw bound each of its streams and the "
                    "zero stream). Same bindings. Read at start");
// Port 587 (ds2-nx 4a53af4, its 2026-11-22 fix; exact: a missing wait): see TransitionSurfaceLocked (render/surfaces.cpp).
REXCVAR_DEFINE_BOOL(ds2_depth_write_after_read_idle, true, "DS2/Renderer",
                    "Port 587 (ds2-nx 4a53af4, exact): deko3d renderer: a depth target that is written (cleared, drawn) "
                    "after a depth resolve or a draw read it from a read layout waits for the GPU's primitives first, "
                    "not for the fragments only; without it the clear overtook the read and rows of a shadow atlas came "
                    "out cleared (ds2-nx: a wall torch's light flickering). +0.07 ms GPU there. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_barrier_lean, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-19, GPU): a transition into a layout that is only written next keeps "
                    "the texture cache (only a read after a write needs it invalidated, and that read's transition "
                    "does it), and a texture going from one read layout to another needs no barrier at all. Same "
                    "pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_zcull, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-18): hierarchical depth culling (Zcull) on the queue: tiles a draw cannot "
                    "pass the depth test in are skipped before shading. Same pixels");
REXCVAR_DEFINE_BOOL(banjo_deko3d_msaa_positions, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-30, from sasrt-nx): a multisampled target's pipelines get the "
                    "standard sample positions for their sample count (dkMultisampleStateSetLocations, as nouveau). "
                    "Off: deko3d's default, every sample at the pixel's centre, so 2x/4x targets have no edge "
                    "antialiasing on the console (Ryujinx keeps the standard positions either way)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_a2c_dither, false, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-30, from sasrt-nx): the hardware's alpha-to-coverage dither (deko3d "
                    "turns it on by default). On: a fixed screen-space grid where alpha to coverage draws on a "
                    "multisampled target; off: the coverage from alpha alone, as the Vulkan and D3D12 back ends")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_strip_restart, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-30, from sasrt-nx): an indexed triangle or line strip starts again at "
                    "the all-ones index (0xFFFF for 16-bit indices), as the Vulkan back end and D3D. Off: deko3d's "
                    "default, no restart, so a cut joins the strips with stray triangles to vertex 65535")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_gpu_region, true, "Banjo/Enhancements",
                    "deko3d renderer (2026-10-28, h10, after the night_gpu2 console freeze): GPU memory blocks of 64 KB "
                    "and more from a region of their own at the heap's top, growing down as needed, not from the heap "
                    "among every small allocation (where freed blocks were cut up: 577 MB free and no 32 MB piece). "
                    "Same pixels");
REXCVAR_DEFINE_BOOL(banjo_renut_cache_save_quiet, true, "Banjo/Enhancements",
                    "Renut's renderer (package 28; as Unleashed saves its pipeline cache at loading screens): the "
                    "pipeline cache is saved once no pipeline was built for 15 s (and at most once a minute; after "
                    "5 minutes of steady compiling regardless), not every minute with new pipelines: the save holds "
                    "the driver's cache lock, which a compile on the render thread waits for. Same pipelines");

#if REX_PLATFORM_SWITCH
// The two contracts with the linked NVK (mesa-switch-main-nfsmw-source: nvk_cmd_buffer.h, struct nvk_switch_dibujo and
// struct nvk_switch_set4), field for field as banjo-nx's renderer declares them (masseffect_native_draws.cpp; the same
// definitions, so one type each across the program). Weak: an NVK without them leaves the addresses null.
extern "C" {
struct NvkSwitchSet4Counts {
  uint64_t bindings_difference;
  uint64_t complete_bindings;
  uint64_t writes_root;
  uint64_t dwords_root;
  uint64_t cbufs_dirty;
  uint64_t cbufs_saved;
  uint64_t draws;
  uint64_t checks;
  uint64_t differences;
};
struct NvkSwitchSet4 {
  int32_t version;
  int32_t request;
  int32_t environment;
  int32_t off;
  NvkSwitchSet4Counts total;
};
extern NvkSwitchSet4 nvk_switch_set4 __attribute__((weak));
struct NvkSwPart {
  uint64_t times;
  uint64_t ticks;  // CNTPCT_EL0, a ticks_per_second
};
struct NvkSwImprovement {
  int32_t request;  // written by the app: 1 yes, 0 no
  int32_t off;  // 1: its guard saw a MISMATCH
  uint64_t uses;
  uint64_t validated;
  uint64_t differences;
  uint64_t no_check;
};
struct NvkSwitchDraw {
  int32_t version;
  int32_t measure;
  int32_t measure_failures;
  int32_t environment;
  uint64_t ticks_per_second;
  NvkSwPart parts[16];   // enum nvk_sw_part
  uint64_t counts[13];    // enum nvk_sw_count
  NvkSwImprovement improvements[5];  // emission, cbufs, dynamic, set4_fast (not applied), prefetch
};
extern NvkSwitchDraw nvk_switch_draw __attribute__((weak));
extern NvkSwitchDraw nvk_switch_dibujo __attribute__((weak));
void vk_switch_preload_pipeline(VkPipeline pipeline) __attribute__((weak));
}
static_assert(sizeof(NvkSwitchSet4) == 16 + 9 * 8, "NvkSwitchSet4 must have the same size as in NVK");
static_assert(sizeof(NvkSwitchDraw) == 24 + 16 * 16 + 13 * 8 + 5 * 40, "NvkSwitchDraw: same size as in NVK");
#endif

REXCVAR_DEFINE_BOOL(banjo_renut_pipeline_cache, true, "Banjo/Enhancements",
                    "Renut's renderer (Vulkan): the driver's compiled pipelines persist in cache/renut_pipelines.bin "
                    "(plume's pipeline cache), so the next start builds the listed pipelines from the file. Saved "
                    "when new pipelines were compiled, at most once a minute, and at exit. Same pipelines");
REXCVAR_DEFINE_BOOL(banjo_renut_pmull_hash, true, "Banjo/Enhancements",
                    "Renut's renderer, ARM only: its per-frame content hashes of guest data (vertex streams, index "
                    "ranges, texture samples) use banjo-nx's PMULL-folded 64-bit CRC instead of XXH3, half the "
                    "instructions per byte on the A57. Checked against the bit-by-bit reference at start");
REXCVAR_DEFINE_BOOL(banjo_renut_upload_cached, true, "Banjo/Enhancements",
                    "Renut's renderer, the Switch only: its upload ring (every draw's constants, converted vertices "
                    "and indices, texture uploads) in CPU-cached memory, flushed before each submission, instead of "
                    "write-combined memory: the A57 wrote 5,251 MB/s there against 2,506 (sa2-nx, banjo-nx's "
                    "masseffect_native_upload_memory = 1). On the PC's discrete GPU cached memory is slower to read, "
                    "so the PC keeps write-combined. Same bytes");
// Port 1553 (memory round 3, 2026-12-27): the largest target a key takes (two of them and a half fit an int). The halves were kept in a table
// by the number, and a number past its end was left out of a run with a line in the log: at 32, 64, 128, 256, 512 and 1024.
constexpr int kAbLast = 999999;
REXCVAR_DEFINE_INT32(banjo_renut_ab_target, 0, "Banjo",
                     "Renut's renderer, in-run A/B: 0 none; 1 banjo_renut_precise_barriers; 2 the render thread's pin "
                     "to banjo_ring_core (the Switch); 3 banjo_renut_shared_dedupe; 4 banjo_renut_push_point_only; "
                     "5 banjo_renut_capture_pool; 6 banjo_renut_exact_streams (what the exact rule costs); 7 "
                     "banjo_gpu_bool_spec (the generic pipelines in the off half); 8 banjo_gpu_blend_skip; 9 "
                     "banjo_gpu_tess_grid; 10 none (was banjo_renut_check_worker, removed in package 28b); 11 banjo_gpu_depth_only; 12 banjo_gpu_output_trim; 13 "
                     "banjo_gpu_depth_words_view; 14 banjo_renut_record_worker; 15 banjo_deko3d_light_branch, 16 "
                     "banjo_deko3d_gpr32 and 17 banjo_deko3d_skin_once (2026-10-20: the key on; the off half's "
                     "pipelines are built without its constant); 18 banjo_deko3d_eager_kicks; 19 "
                     "banjo_renut_smaa (2026-10-21; was banjo_late_input_gpu until 36s); a port's own targets: from 100000 up (the base's are below). The part is "
                     "switched off and on every banjo_renut_ab_s seconds; the \"[renut A/B]\" line every 10 s gives "
                     "both halves' frame rate, render thread and GPU time")
    .range(0, kAbLast);  // banjo-nx (2026-10-27): was 19, which refused every target from 20 on; 2026-10-28: 127 (64, 65);
                      // pgr4-nx (2026-12-08): 1023 (its own targets passed 511); port 1553: no table goes by the number any more
                     // sasrt-nx (2026-11-08): 255 (the third GPU round's targets, 120 and up)
                     // renut-ultimate (2026-11-19, port 188; sasrt-nx's sync: its own 240 met the base's 240, Blur's
                     // #36): 511, with 256-511 for the ports' own. Since port 1553 the list goes to 999999 and the base
                     // has used numbers past 255 itself: a port's own are the ones from 100000 up
REXCVAR_DEFINE_INT32(banjo_renut_ab_s, 4, "Banjo", "Renut's renderer: the half-period of banjo_renut_ab_target, in seconds")
    .range(1, 60);
REXCVAR_DEFINE_STRING(banjo_renut_ab_targets, "", "Banjo",
                      "Renut's renderer, in-run A/B over several targets (2026-10-20): a list of banjo_renut_ab_target "
                      "numbers (\"15,16\"); each in turn is switched off and on for one banjo_renut_ab_s period each, "
                      "the next one after, and the 10 s report has a \"[renut A/B]\" line for each with its halves "
                      "so far. One console run measures them all. Empty: banjo_renut_ab_target alone");
// blur-nx (2026-11-10/11, port 76; its keys 211-221, 210 and 214 left out): the renderer fixes blur-nx sent to the base,
// each with blur-nx's name, A/B number and default.
REXCVAR_DEFINE_BOOL(blur_renut_expand_alias, true, "Banjo/Renut",
                    "From blur-nx (2026-11-10, port 76; A/B 211): a resolve destination written as 16_EXPAND / "
                    "16_16_EXPAND / 16_16_16_16_EXPAND and sampled through another header as 16_FLOAT / 16_16_FLOAT / "
                    "16_16_16_16_FLOAT (or the other way) is the same data: the reference's texture cache reads both as "
                    "half floats. Blur's 640x360 HDR downsample is resolved as one and read as the other (its bloom). Off: "
                    "such a texture is made from guest memory, which the resolve never wrote")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_resolve_keep_dest, true, "Banjo/Renut",
                    "From blur-nx (2026-11-10, port 76; A/B 212): a single-sampled resolve that covers part of an existing "
                    "destination made from another format keeps that destination and writes its part with a draw that "
                    "converts, as the console writes the resolve into the destination's own format. Blur resolves a 1x1 "
                    "2_10_10_10 target into the corner of its 640x360 half-float image each frame: without this the image "
                    "was made again (empty) and the post pass that reads last frame's image read nothing. Off: the "
                    "destination is made again in the source's format (Renut's rule)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_occlusion_queries, true, "Banjo/Renut",
                    "From blur-nx (2026-11-10/11, port 76; A/B 213): occlusion queries answered as the reference's GPU "
                    "answers them. D3DQuery_Issue(END) writes 0xFFFFFEED into the query's sample counts and a ZPASS event "
                    "the GPU replaces it with the counts at; Renut runs no GPU packets, so the counts never came and "
                    "D3DQuery_GetData said \"not ready\" for ever (Blur's light glows were never drawn). On: GetData of an "
                    "issued occlusion query finds its blocks where GetData reads them and writes what the emulated GPU "
                    "writes (the SDK's command_processor.cpp, EVENT_WRITE_ZPD: zeroed, 1000 samples passed). Only for a "
                    "game that registers its GetData (d3d/hooks/state.cpp, RENUT_D3DQUERY_GETDATA_HOOK); Beautiful "
                    "Katamari links none. Off: Renut as it was")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_stack_surface_headers, true, "Banjo/Renut",
                    "From blur-nx (2026-11-10, port 76; A/B 215): a render target or depth surface whose header is on the "
                    "stack (a temporary D3DSurface the game builds for one clear and resolve) keeps the header words as "
                    "they were when the game bound it, per queued or recorded operation: the render thread reads surface "
                    "headers later, when the stack has been reused (Blur's 640x360 motion-blur source read as an empty "
                    "1x1 surface: no motion blur, the frame darkened by the composite). Off: the header read at replay")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_sample_grid_resolve, true, "Banjo/Renut",
                    "From blur-nx (2026-11-10, port 76; A/B 216): a 4x multisampled surface over the EDRAM of a "
                    "single-sampled one of the same format and twice its pitch (the same sample grid: each 2x2 block of "
                    "the big surface's pixels is one pixel's four samples; 2x: 1x2) resolves as the console does, the box "
                    "of the big surface when that was drawn last. Blur makes its 640x360 half-size scene (the motion "
                    "blur's and the light trails' source) this way from its 1280x720 post target. Off: the view's own "
                    "target (black)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_surface_size_guard, true, "Banjo/Renut",
                    "From blur-nx (2026-11-10, port 76; A/B 217): a surface header that reads wider or taller than 8192 "
                    "(no Xbox 360 target is) makes no host target: the header is not one (Blur's temporary surfaces on "
                    "the stack, read after the stack was reused, came out as 12120x26733 and the like; in Ryujinx each "
                    "failed allocation set off a memory emergency). Off: Renut tries")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// renut-ultimate (2026-11-11, port 77; the user's rule: a key that breaks graphics in a specific game is off by
// default): vivapinata-nx's fade frames (a clear through another layout at the same EDRAM base, which covers every tile
// of the mask's target) came out 5-8 % white with this on, 0 % off as on the SDK's emulated GPU. blur-nx sets it true.
REXCVAR_DEFINE_BOOL(blur_renut_wipe_overwritten, false, "Banjo/Renut",
                    "From blur-nx (2026-11-10, port 76; A/B 218): vivapinata-nx's EDRAM wipe (a clear through another "
                    "layout, applied at the wiped target's next resolve when nothing wrote it since) is left out when "
                    "another target over the same EDRAM tiles was drawn or cleared after the wipe: on the console that "
                    "write is in the EDRAM the resolve reads; and a clear wipes a target only when it fills every one of "
                    "its tiles (exact tile spans). Blur clears its 640x360 view, draws the scene through the 1280x720 one "
                    "and resolves the 640x360 view: the wipe blackened the frame. Off: as vivapinata-nx wrote it")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// ssasr-nx (2026-11-25): render/draw.cpp ResolveStateLocked's depth resolve into a slice other than 0 of a stacked
// destination (drawn into a 2D scratch and copied into the slice). Sonic & SEGA All-Stars Racing's shadow cascades 1
// and 2 were never written without it ("Depth resolve into ... (level 0, slice 1) not done").
REXCVAR_DEFINE_BOOL(ssasr_renut_depth_slices, false, "Banjo/Renut",
                    "Depth resolves into a slice other than 0 of a stacked (array) texture, as the console does "
                    "(shadow cascades); off: only slice 0, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_resolve_exp_bias, true, "Banjo/Renut",
                    "From blur-nx (2026-11-10, port 76; A/B 219): a colour resolve's exponent bias, as the console "
                    "applies it: the Resolve flags' top six bits (D3DRESOLVE_EXPONENTBIAS, signed; D3D puts them in "
                    "RB_COPY_DEST_INFO's copy_dest_exp_bias, which the SDK's resolve applies) scale the colour by 2^bias. "
                    "Renut copied without it while sasrt_renut_texture_exp_adjust applies the fetch's exponent adjust "
                    "that undoes it: Blur resolves its light-glow chain with +11 and reads it with -11, so the glows were "
                    "2048 times too dim. Off: no bias")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_ms_slice_resolve, true, "Banjo/Renut",
                    "From blur-nx (2026-11-11, port 76; A/B 221): a multisampled resolve into a slice (a cube face, an "
                    "array layer) or a volume's depth other than 0 goes through a single-sampled staging image and a "
                    "copy into that slice. plume's region resolve has no slice: every face landed in face 0. Blur renders "
                    "its 256x256 environment cube 4x and resolves the six faces: five were black. Off: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// renut-ultimate (2026-11-11, port 86; the user's rule: a key that breaks graphics in a specific game is off by default):
// on the console (deko3d) it drew a band of garbage tiles over the top 960x48 pixels of vivapinata-nx's title screen
// (12x3 EDRAM tiles of 80x16, dark scrambled scene content), at first entry and after every attract fly-through; off
// (alone or with ports 75-76's other keys), no strip; the PC (D3D12) shows none either way, so it is the deko3d side
// (port 76 added the multisampled source's bind there, never run before). blur-nx sets it true.
REXCVAR_DEFINE_BOOL(blur_renut_edram_inherit, false, "Banjo/Renut",
                    "From blur-nx (2026-11-11, port 76; A/B 220): before a draw that keeps part of its target (a write "
                    "mask without every channel, or blending), the target takes what other views wrote over its EDRAM "
                    "tiles since its own last write, through the console's tile and sample layout "
                    "(edram_inherit_ps.hlsl). On the console every view of the same EDRAM sees one memory; here each view "
                    "is its own host target. Blur draws its environment panorama's RGB through a view of a target cleared "
                    "to alpha 1: without it the view's alpha was whatever its own host target last held (the ground and "
                    "car about half as bright, the rear window black). A copy of the target each time (Blur: about 1.4 "
                    "a frame). Off: each view keeps only what it drew")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_push_point_only, true, "Banjo/Enhancements",
                    "Renut's renderer (Vulkan): with the constants in uniform buffers, the push constant (the three "
                    "constant addresses) is read only by the point sprites' geometry shader, so only point-list draws "
                    "push it, not every draw (NVK: a root-table upload a draw less). Same output");
REXCVAR_DEFINE_BOOL(banjo_renut_capture_pool, true, "Banjo/Enhancements",
                    "Renut's renderer: a queued draw's capture (its 12.7 KB device snapshot and the closure the render "
                    "thread runs) comes from a pool and goes back to it, instead of three heap allocations per draw on "
                    "the game thread freed on the render thread (the Switch's malloc has one lock). Same data");
REXCVAR_DEFINE_BOOL(banjo_renut_neon_swap, true, "Banjo/Enhancements",
                    "Renut's renderer, ARM only: the vertex conversion's byte swaps (guest big-endian words to the "
                    "host's) 16 bytes per NEON byte reverse instead of a word at a time. Same bytes");
REXCVAR_DEFINE_BOOL(banjo_renut_shared_dedupe, true, "Banjo/Enhancements",
                    "Renut's renderer: a draw whose SharedConstants (texture and sampler slots, booleans, render "
                    "state; 1,344 bytes) equal the previous draw's on the same command list reuses that upload: no "
                    "copy into upload memory and no descriptor set bind (NVK: a root-table update). Exact compare");
REXCVAR_DEFINE_BOOL(banjo_renut_queue_notify_idle, true, "Banjo/Enhancements",
                    "Renut's renderer: work queued for the render thread (every draw) wakes it only while it waits, "
                    "instead of a condition-variable notify per item (a kernel call on the Switch, about 1,500 a frame "
                    "from the game threads). The render thread checks the queue under the same lock before it sleeps");
REXCVAR_DEFINE_BOOL(banjo_renut_linked_stages, true, "Banjo/Enhancements",
                    "Renut's renderer, the Switch: NVK compiles each pipeline's stages together (its default), not "
                    "with the per-stage keys of masseffect_nvk_cache_per_stage (disable_lto), so the vertex outputs the "
                    "pixel shader does not read are dropped: Renut's vertex shaders write every output, zeros for the "
                    "unused ones. More compiling, kept by banjo_renut_pipeline_cache. Same image");
REXCVAR_DEFINE_BOOL(banjo_renut_exact_streams, true, "Banjo",
                    "Renut's renderer: a cached copy of a vertex stream or index range is hashed whole on its first use "
                    "after each kick (where the game may learn the GPU is done with a buffer and rewrite it) and "
                    "converted again if its guest bytes changed, instead of Renut's check on a background thread once "
                    "every 4 frames, after which a rewritten range could draw from its old copy for about 5 frames. "
                    "The exact rule (banjo-nx's renderer proves its persistent vertex blocks the same way); not under "
                    "a master switch");
#if REX_PLATFORM_SWITCH
constexpr bool kMemoryPolicyDefault = true;
#else
constexpr bool kMemoryPolicyDefault = false;
#endif
REXCVAR_DEFINE_BOOL(banjo_renut_memory_policy, kMemoryPolicyDefault, "Banjo",
                    "Renut's renderer: its memory limits sized for the console (on by default on the Switch, where NVK "
                    "gives about 1,280 MB of GPU memory budget; Renut sized them for a PC): idle host textures released "
                    "below banjo_renut_textures_reserve_mb of budget left, the stream cache capped at "
                    "banjo_renut_stream_cache_mb and emptied of copies idle banjo_renut_stream_cache_idle_s, upload ring "
                    "chunks of a heavy frame released after banjo_renut_upload_trim_frames. The same picture: a released "
                    "texture or copy is made again from guest memory. Not under a master switch");
REXCVAR_DEFINE_INT32(banjo_renut_textures_reserve_mb, 192, "Banjo",
                     "banjo_renut_memory_policy: with less than this much of the GPU memory budget left, or the "
                     "bindless table three quarters full (checked every 32 frames), the host textures not bound for "
                     "120 frames are released (made again from guest memory when bound). Never a resolve destination "
                     "(banjo_renut_keep_gpu_written). 0: Renut's rule only (85 % of the budget, 600 frames idle, "
                     "checked every 120)")
    .range(0, 16384);
REXCVAR_DEFINE_BOOL(banjo_renut_keep_gpu_written, true, "Banjo",
                    "Renut's renderer: a host texture the GPU wrote (a resolve destination; Renut writes nothing back "
                    "to guest memory) is never released by an eviction rule, as it could not be made again from guest "
                    "memory (Renut's backstop released them after 3,600 idle frames). Replaced as before when the game "
                    "frees or reuses their memory. The exact rule: not under a master switch");
REXCVAR_DEFINE_BOOL(banjo_renut_diag_gpu_shaders, false, "Banjo/Diagnostics",
                    "Renut's renderer, a measurement (package 28b): renut_gpu_profile's passes split by pixel shader "
                    "and blending (a timestamp where the shader changes), with draws a frame, 60 lines: the main "
                    "1280x720 pass broken down in ms. The timestamps cost some GPU and render thread time");
REXCVAR_DEFINE_BOOL(banjo_renut_diag_trim_poison, false, "Banjo/Diagnostics",
                    "Renut's renderer, a test of banjo_gpu_output_trim (package 28): the channels it trims are 60000 "
                    "instead of 0, so a channel trimmed wrongly shows; the image must be the same as without the test");
REXCVAR_DEFINE_BOOL(banjo_renut_diag_resolve_trace, false, "Banjo/Diagnostics",
                    "Renut's renderer, a measurement (package 28): one frame every 30 s, every resolve (source and "
                    "destination), clear, change of render targets (with its draws) and first sample of a resolved "
                    "texture, as \"[trace]\" lines");
REXCVAR_DEFINE_INT32(banjo_renut_diag_build_delay_ms, 0, "Banjo/Diagnostics",
                     "Renut's renderer, a test (package 27c): every pipeline build waits this long first, on whichever "
                     "thread builds it, so the PC compiles as slowly as the console (the one-frame flashes seen there "
                     "around compiles)")
    .range(0, 2000);
REXCVAR_DEFINE_BOOL(banjo_renut_diag_poison_slots, false, "Banjo/Diagnostics",
                    "Renut's renderer, a test: descriptor slots given back point at a magenta texture instead of the "
                    "null one, so a draw still sampling a released texture shows magenta (sa2-nx's poison test). With "
                    "a large banjo_renut_textures_reserve_mb it checks the eviction rules");
REXCVAR_DEFINE_INT32(banjo_renut_stream_cache_mb, 128, "Banjo",
                     "banjo_renut_memory_policy: the converted-stream cache (vertex streams and index ranges kept "
                     "across frames) takes no more copies past this size (Renut: 768 MB)")
    .range(16, 768);
REXCVAR_DEFINE_BOOL(banjo_renut_stream_cache_pressure, true, "Banjo",
                    "banjo_renut_memory_policy (2026-10-23): when copies were refused at banjo_renut_stream_cache_mb, "
                    "the next 60-frame pass also drops the copies no draw read for 60 frames, so the scene being drawn "
                    "gets its converted streams kept instead of converted again every frame until the old scene's go "
                    "idle (a console run converted 15-40 MB of vertices a frame for over a minute after leaving the "
                    "city). Same pixels: a dropped copy is converted again from guest memory when drawn");
REXCVAR_DEFINE_INT32(banjo_renut_stream_cache_idle_s, 20, "Banjo",
                     "banjo_renut_memory_policy: a cached copy no draw read for this many seconds (at 30 frames a "
                     "second) goes (Renut: 120 s)")
    .range(2, 120);
REXCVAR_DEFINE_INT32(banjo_renut_upload_trim_frames, 900, "Banjo",
                     "banjo_renut_memory_policy: upload ring chunks beyond what the frames since the last trim used "
                     "(a loading frame's texture uploads grow the ring by 32 MB chunks) are released after this many "
                     "frames (Renut: 600). banjo-nx (2026-10-19, render-thread proposal 18): 900 (was 120): a chunk "
                     "released after 60 frames without a heavy frame was made again by the next one on the render "
                     "thread, mid-draw (a 32 MB heap allocation and its GPU mapping)")
    .range(8, 3600);
REXCVAR_DEFINE_BOOL(banjo_renut_precise_barriers, true, "Banjo/Enhancements",
                    "Renut's renderer (Vulkan): plume's barriers take their access masks from the layouts and the "
                    "declared accesses instead of MEMORY_READ | MEMORY_WRITE on both sides, which NVK turns into "
                    "cache flushes and invalidations at every barrier. Same ordering for every access that exists");

// Port 659: see banjo_renut_tuning.h's DrawRound3KeepsOn.
REXCVAR_DEFINE_BOOL(renut_draw_round3_keeps, true, "Renut",
                    "Renut's renderer: six small keeps of pgr4-nx's third render-thread round (the aliased-colour "
                    "call only with the depth restore, the fast-force and diagnostics tests only when configured, the "
                    "ring run's lines prefetched, the vertex shader's "
                    "texture sampling kept, the give-back's sizes read early). Exact. false: each as before; in-run "
                    "A/B 550, 553, 555, 556, 567 and 570 each")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 798 (2026-12-15): the prefetch rule group the in-run A/B has off this half (targets 630 to 639: groups 1 to 10 of
// app/src/cpu/hot/prefetch_ab.txt; 623 to 629: groups 11 to 17, single rules, port 1520), read by the rules of a RENUT_PREFETCH_AB build (tools/prefetch_ahead.py). 0: none.
extern "C" {
int rex_pf_ab_off_ = 0;
// 2026-12-17 (the redesign table's T14): 1 while the in-run A/B has target 660 off: the run-ahead helper (sdk/src/core/runahead.cpp)
// then reads the rings and asks for nothing.
int rex_runahead_ab_off_ = 0;
// Ports 1680 to 1689 (host code round 2, 2026-12-27): the part of the sound's new ways a half leaves out (rex/audio/downmix.h, SoundOff).
#if defined(__SWITCH__) // port 1680 (the PC's is inside rexruntime.dll, which has none of these ways)
extern int rex_sound_ab_off_;
#endif
}

namespace banjo::renut_gpu {

bool DrawRound3KeepsOn_slow_() {  // port 659
  return DrawSwitchFill(kDsRound3Keeps, REXCVAR_GET(renut_draw_round3_keeps));  // (kInitOnly)
}

// banjo_renut_shared_dedupe's counts (render thread), read by the [renut] report (game thread).
std::atomic<uint64_t> g_shared_reused{0}, g_shared_uploaded{0};
uint64_t g_ab_draws = 0;  // sasrt-nx (2026-11-09; port 54): every draw (CountSharedConstants), for the A/B halves
// banjo_renut_exact_streams' counts and banjo_renut_memory_policy's evictions, for the same report.
std::atomic<uint64_t> g_exact_checks{0}, g_exact_bytes{0}, g_exact_stale{0}, g_late_stale{0}, g_reserve_evicted{0};
std::atomic<uint64_t> g_cache_refused{0}, g_cache_pressure_bytes{0};
// Package 27c: how the checks spread over a frame (the design of cheaper ones): checks of a copy already checked in the
// same frame, the kicks that start the intervals, and the game's fence queries.
std::atomic<uint64_t> g_exact_repeat{0}, g_exact_repeat_bytes{0}, g_kicks{0}, g_fence_queries{0};
std::atomic<uint64_t> g_exact_memo{0}, g_exact_memo_bytes{0};
// banjo-nx (2026-10-19): banjo_renut_store_cards' checks.
std::atomic<uint64_t> g_cards_clean{0}, g_cards_clean_bytes{0}, g_cards_dirty{0}, g_cards_missed{0};
std::atomic<uint64_t> g_kick_reuse[3]{}, g_kick_reuse_bytes[2]{};  // banjo-nx (2026-10-23, batch 6)
std::atomic<uint64_t> g_tex_cards[4], g_tex_cards_bytes{0};  // proven, hashed, re-uploads saved, changed (verify)
std::atomic<uint64_t> g_kind_depth_only{0}, g_kind_depth_plain{0}, g_kind_nothing{0}, g_kind_partial{0};
// blur-nx (2026-11-13, #47's census): CountConstantUse.
std::atomic<uint64_t> g_const_vs_indexed{0}, g_const_ps_indexed{0}, g_const_draws{0}, g_const_registers{0};
std::atomic<uint64_t> g_depth_only_draws{0};  // banjo_gpu_depth_only (package 28)
std::atomic<uint64_t> g_resolves_drawn{0};  // banjo_deko3d_draw_resolves (2026-10-18)
std::atomic<uint64_t> g_smaa_runs{0};       // banjo_renut_smaa (2026-10-21)
std::atomic<uint64_t> g_ui_upscales[2]{};    // internal resolution (2026-10-21): composites scaled up, drawn at full size
std::atomic<uint64_t> g_ui_depth[2]{};       // internal resolution: UI depth targets filled, draws kept a smaller one
std::atomic<uint64_t> g_resolves_skipped[2];  // banjo_renut_resolve_skip (2026-10-19): colour, depth
std::atomic<uint64_t> g_words_lazy[3];  // banjo_renut_depth_words_lazy: not written, written late, read stale
std::atomic<uint64_t> g_handover[11];   // banjo_deko3d_depth_handover (CountHandOver; [10]: port 1179); [6] h4's binds that kept it,
std::atomic<uint64_t> g_color_handover[10];  // kameo-nx (2026-11-03): CountColorHandOver
std::atomic<uint64_t> g_color_not_left[5];   // kameo-nx (2026-11-03): CountColorNotLeft
                                        // [7-9] drawn after all by: a depth-writing draw's bind, a sample while bound, other
std::atomic<uint64_t> g_fetch_misaligned[2];  // 2026-10-20: draws checked, draws off 16 bytes (CountFetchAlignment)
std::atomic<uint64_t> g_device_swizzle[2];  // 2026-10-20: binds through the device's swizzle, frames with one
std::atomic<uint32_t> g_device_swizzle_frame{0};
std::atomic<uint64_t> g_fur_shells[2];  // 2026-10-20 banjo_renut_fur_shells: drawn, skipped
// banjo-nx (2026-10-23, render-thread round): banjo_renut_chain_reuse's answers per draw: [what][0] draws, [what][1]
// reused (what: targets, textures, viewport, pipeline key, pipeline).
std::atomic<uint64_t> g_chain_reuse[5][2];
std::atomic<uint64_t> g_skin_once[8];  // 2026-10-20 banjo_deko3d_skin_once: written, read, plain, no room; + 4 not fur
std::atomic<uint64_t> g_exp_adjust[3];  // 2026-10-20: binds with an exponent adjust: all, negative, positive
std::atomic<uint64_t> g_skin_miss[6];  // near misses by field: streams, fetch window, index, first vertex, shared, any
std::atomic<uint64_t> g_header_differ[7];  // 2026-10-20: binds whose header (same data) differs from the device, per dword
std::atomic<uint64_t> g_ring_published{0};  // render-thread proposal 23
std::atomic<uint64_t> g_kick_submit[4];      // lists submitted at a kick, ranges cleaned by the thread / by the render thread / at the hand-off
std::atomic<uint64_t> g_pushed[4];      // banjo_deko3d_push_constants: float bytes, shared bytes, draws, verify misses
std::atomic<uint64_t> g_depth_float_sampled{0};  // 2026-10-18 census
std::atomic<uint64_t> g_words_viewed{0}, g_words_copied{0};  // banjo_gpu_depth_words_view (package 28)
std::atomic<uint64_t> g_depth_resolve_skip[3]{};  // vivapinata-nx (2026-11-12, vivapinata_depth_resolve_skip_unread)
// banjo_gpu_bool_spec's: draws with specialised bools, of them drawn with the generic pipeline, specialised built.
std::atomic<uint64_t> g_bool_draws{0}, g_bool_generic{0}, g_bool_built{0};
// banjo_gpu_tess_grid's: the corners the per-corner form would shade, and the grid's vertices.
std::atomic<uint64_t> g_tess_corners{0}, g_tess_vertices{0};
// banjo_renut_cache_save_quiet (package 28): pipelines built (any thread) and when the last one was, steady-clock ms.
std::atomic<uint64_t> g_pipelines_built{0};
std::atomic<int64_t> g_last_build_ms{0};

int64_t SteadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::atomic<uint64_t> g_workload_pipelines{0};  // deadpool-nx (deadpool_switch_profiler_counters): a frame's

void NotePipelineBuilt() {
  g_pipelines_built.fetch_add(1, std::memory_order_relaxed);
  g_last_build_ms.store(SteadyMs(), std::memory_order_relaxed);
  if (g_workload_on)
    g_workload_pipelines.fetch_add(1, std::memory_order_relaxed);
}

// The A/B word (banjo_renut_ab); the header reads it inline.
#if !defined(SSASR_NO_AB)  // ssasr-nx (2026-11-26, batch 4 #41): the header's constants then
std::atomic<int> g_ab_off{0};
int g_ab_off_plain = 0;  // banjo-nx (2026-11-20, batch #3): see the header
#endif
// pgr4-nx (2026-12-09, renut_draw_switch_table, A/B 544): see the header.
REXCVAR_DEFINE_BOOL(renut_draw_switch_table, true, "Renut",
                    "Renut's renderer: the draw path's fixed switches answered from one 128-byte table (a byte each, "
                    "filled at their first call in an A/B half), not each from a static of its own. The same answers. "
                    "In-run A/B 544")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
DrawSwitchTable g_draw_switches;
bool DrawSwitchFill(unsigned id, bool value) {  // port 1420
  if (DrawSwitchAllowed(id))
    g_draw_switches.v[id] = value ? 2 : 1;
  return value;
}
void ResetDrawSwitches() {
  std::memset(g_draw_switches.v, 0, kDsCount);  // (kDsTableOn stays)
  std::memset(g_draw_switches.w, 0, sizeof(g_draw_switches.w));  // port 1421
  ::renut::gpu::g_draw_side.hand_over = 0;                       // port 1814
}

namespace {

constexpr int kRenderThreadPriority = 0x2C;   // above the game's threads (0x3B), as banjo-nx's ring decoder
// The lowest an application thread takes is 0x3B (package 27c: 0x3F was refused on the console, "NOT accepted",
// and the workers ran at the default; UnleashedRecomp-NX's pipeline compiler takes 0x3B).
constexpr int kBackgroundPriority = 0x3B;

bool PipelineCacheOn() {
  return ::renut::gpu::IsVulkan() && EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_renut_pipeline_cache));
}

// The saver: plume's save asks the driver for its whole cache under the driver's lock, which pipeline creation on the
// render thread also takes, so it runs on its own low-priority thread, only when something new was compiled.
struct Saver {
  std::mutex mutex;
  std::condition_variable cv;
  bool stop = false;
  std::thread thread;
  plume::RenderDevice *device = nullptr;
};
Saver g_saver;

void SaveNow(const char *why) {
  if (g_saver.device && g_saver.device->savePipelineCache())
    REXLOG_INFO("[renut] pipeline cache saved ({})", why);
}

// The PMULL fingerprint against its bit-by-bit reference over lengths 0-300 (every tail and fold path) of
// pseudo-random bytes, with and without a seed. Any difference keeps XXH3 for the session.
bool PmullSelfTest() {
#if BANJO_PMULL_FINGERPRINT
  uint8_t data[300];
  uint64_t x = 0x9E3779B97F4A7C15ull;
  for (uint8_t &b : data) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    b = uint8_t(x >> 24);
  }
  for (size_t n = 0; n <= sizeof(data); ++n) {
    for (const uint64_t seed : {uint64_t(0), uint64_t(0xC0FFEE1234567890ull)}) {
      if (pmull_fingerprint::Fingerprint(data, n, seed) != pmull_fingerprint::Reference(data, n, seed))
        return false;
    }
  }
  return true;
#else
  return false;
#endif
}

// The 10 s report and the A/B halves. Game frames come from the game thread, the rest from the render thread.
struct Stats {
  std::mutex mutex;
  std::chrono::steady_clock::time_point start{}, last_report{}, last_frame{};
  struct Half {
    uint64_t game_frames = 0, render_frames = 0, gpu_frames = 0;
    double render_ms = 0.0, gpu_ms = 0.0, seconds = 0.0;
    double cpu_ms = 0.0;  // banjo-nx (2026-10-28): every registered thread's CPU time in the half (Switch)
    double main_ms = 0.0;  // pgr4-nx (2026-12-10): the main game thread's CPU time in the half (Switch)
    double stage_ms = 0.0;  // pgr4-nx (2026-12-10): the deko3d command stage's CPU time in the half (core 3)
    uint64_t draws = 0;   // sasrt-nx (2026-11-09; port 54): the half's draws (g_ab_draws)
    double middle_ms = 0.0;      // port 1590: the render thread's middle frame of each pair, times the pair's frames
    double render_cpu_ms = 0.0;  // port 1590: the render thread's CPU time (Switch)
    double first_ms = 0.0;       // port 1593: "Main XThread"'s CPU time, where another thread swaps (Switch)
  };
  Half total, halves[2];   // halves[1]: the part on, [0]: off
  int half = 1;            // the half now running (the render thread applies it)
  bool flip = false;       // pgr4-nx (2026-12-09, renut_ab_balance): this pair runs its off half first
  int applied = -1;        // the half the render thread applied last (2026-10-20: target * 2 + half)
  // banjo-nx (2026-10-20, banjo_renut_ab_targets): the list's halves by target, and the place in it.
  // banjo-nx (2026-10-27): 64 (targets 32-40 exist; AbTargets dropped them at 32). 2026-10-28: 128 (target 64, A/B of the
  // night_gpu packages' renut_ab.toml, was dropped silently at 64: the same trap again; 65 the host packets).
  // pgr4-nx (2026-12-08): 1024 (its own targets passed 511: 512 and 513 were left out of a console run).
  // Port 1553: by the target's place in the list (AbHalvesLocked), so no number is too large.
  std::vector<std::array<Half, 2>> by_place;
  uint32_t cycle = 0;
  std::chrono::steady_clock::time_point half_start{};
  uint64_t cpu_mark = 0;  // banjo-nx (2026-10-28): TotalThreadTicks at the half's start
  uint64_t main_mark = 0;  // pgr4-nx (2026-12-10): the main game thread's ticks at the half's start
  uint64_t stage_mark = 0;  // pgr4-nx (2026-12-10): the stage thread's ticks at the half's start
  // Port 1590 (renut_ab_reports_apart): the frames after a change of halves and after a report belong to no half until settle_end.
  bool settling = false;
  std::chrono::steady_clock::time_point settle_end{};
  uint32_t half_frames = 0;  // tt_ab_frames: of the half that runs, or since the change that began the wait for it
  bool settle_long = false;  // behind a report: until settle_end with tt_ab_frames too
  uint64_t render_ticks = 0;  // the render thread's CPU ticks at its last frame
  uint64_t first_mark = 0;    // port 1593: Main XThread's ticks at the half's start
};
rex::MadeAtStart<Stats> g_stats;
// Port 1590: the running pair's render thread frames (ms), [1] on, [0] off: the middle one says what a frame costs without the few that
// waited for something. An A/B run only; frames past the array (over a minute a half) are left out. Under g_stats.mutex.
constexpr uint32_t kBusyFrames = 4096;
float g_busy_frames[2][kBusyFrames];
uint32_t g_busy_frames_n[2] = {};
double TakeMiddleBusyLocked(int half) {
  const uint32_t n = g_busy_frames_n[half];
  g_busy_frames_n[half] = 0;
  if (!n)
    return 0.0;
  float *const at = g_busy_frames[half];
  std::nth_element(at, at + n / 2, at + n);
  return at[n / 2];
}

// banjo-nx (2026-10-28, total CPU): every registered thread's CPU time so far (ms), for the A/B halves: with the three
// game cores saturated, a half's CPU a game frame is what an item saves, wherever it runs (0 off the Switch).
double ProcessCpuMs() {
#if REX_PLATFORM_SWITCH
  return double(os::switch_cpu_profiler::TotalThreadTicks()) / 19200.0;
#else
  return 0.0;
#endif
}
// pgr4-nx (2026-12-10, the game thread's host code): the game thread's CPU ticks so far, read at the Swap by the thread
// that swaps (StatsGameFrame: PGR4's Main XThread, which draws), so a game-thread change's gain is its CPU time a frame
// (0 off the Switch). (A lookup by the thread's name found none: e144's A/B lines had no main thread.)
uint64_t MainThreadTicks() {
#if REX_PLATFORM_SWITCH
  return os::switch_cpu_profiler::CurrentThreadTicks();
#else
  return 0;
#endif
}
// pgr4-nx (2026-12-10, core 3's host threads): the deko3d command stage's CPU ticks so far (0: no stage thread).
uint64_t StageThreadTicks() {
#if REX_PLATFORM_SWITCH
  return os::switch_cpu_profiler::ThreadTicksOfHandle(record::StageThreadHandle());
#else
  return 0;
#endif
}

// Port 1593 (memory round 3, 2026-12-27): "main thread" in the A/B's lines is the thread that calls Swap, which in Katamari is the one
// that draws; the game's first thread ("Main XThread", most of the game's own code) was in no column but "all threads". Its CPU ticks so
// far; 0 where it swaps itself (then it is the "main thread") or is not known. Called by the thread that swaps, once a half.
uint64_t FirstThreadTicks() {
#if REX_PLATFORM_SWITCH
  static uint32_t handle = 0;  // (the thread lives as long as the game)
  if (!handle) {
    os::switch_cpu_profiler::ThreadInfo threads[96];
    const size_t n = os::switch_cpu_profiler::CopyThreads(threads, std::size(threads));
    for (size_t i = 0; i < n && !handle; ++i)
      if (std::strncmp(threads[i].name, "Main XThread", 12) == 0)
        handle = threads[i].handle;
  }
  return handle == os::switch_cpu_profiler::CurrentThreadHandle() ? 0 : os::switch_cpu_profiler::ThreadTicksOfHandle(handle);
#else
  return 0;
#endif
}

[[gnu::cold]] const char *AbName(int target) {
  switch (target) {
  case 1: return "banjo_renut_precise_barriers";
  // renut-ultimate (2026-12-18): the host30 groups (host30_ab.h), for a steady scene.
  // (680 to 687: H30Split in host30_ab.h. All eight have a name here, so that the compiler sees a second use of a number: 28 December 2026, ports 1850 to 1852 had taken three of them.)
  case 680: return "host30 split: lines asked for ahead (720, 722, 731)";
  case 681: return "host30 split: the Begin*Vertices draw's looks (721, 723, 725)";
  case 682: return "host30 split: switches and bytes from lines (724, 726, 728, 730, 732, 733)";
  case 683: return "host30 split: the push, the big flag, the setters' base (727, 729, 734)";
  case 684: return "host30 split: the setters' other device lines (755, 756, 757, 759)";
  case 685: return "host30 split: list and index lines (753, 758)";
  case 686: return "host30 split: copies on the round line (751, 752, 754, 763, 764)";
  case 687: return "host30 split: fewer stores and first looks (750, 760, 761, 762)";
  case 695: return "host30 ideas 700-719 together (the first rounds)";
  case 696: return "host30 round 2's kept ideas together (724, 726, 728, 730, 732, 733)";
  case 697: return "host30 ideas 735-749 together (renut_host_round3)";
  case 698: return "host30 round 4's kept ideas together (753, 758)";
  case 699: return "every host30 idea together";
  // renut-ultimate (2026-12-18): Katamari's draw thread, its host code.
  case 700: return "the draw's four kept binding answers (renut_binding_cache4)";
  case 701: return "AddRef / Release ask for the next call's header (renut_refcount_prefetch_ahead)";
  case 702: return "the ready callbacks looked at without a lock (renut_callbacks_front_seq)";
  case 703: return "AddRef without a barrier (renut_refcount_relaxed)";
  case 704: return "Release without a barrier (renut_refcount_release_relaxed)";
  case 705: return "the binding table's probes as plain loads (renut_binding_probes_relaxed)";
  case 706: return "the chain's line asked for at a draw's start (renut_chain_line_ahead)";
  case 707: return "a capture's copied vertices' storage asked for first (renut_capture_copy_ahead)";
  case 708: return "the chain lock's kind kept in the lock (renut_chain_mutex_latched)";
  case 709: return "the push's 'started' from the push line (renut_push_started_line)";
  case 710: return "MarkUnmarkedGroups skipped from the chain line (renut_chain_line_switches)";
  case 711: return "StagingOn from the chain line (renut_chain_line_switches)";
  case 712: return "the retired layout guard skipped from the chain line (renut_chain_line_switches)";
  case 713: return "TakeTwinCapture skipped from the chain line (renut_chain_line_switches)";
  case 714: return "NoteDrawer's look on the draw line (renut_drawer_note_hot)";
  case 715: return "DeltasOn from the chain line (renut_chain_line_switches)";
  case 716: return "RunReadyCallbacks' first look in the draw (renut_chain_line_switches)";
  case 717: return "AddRef / Release through the hook's base (renut_refcount_hook_base)";
  case 718: return "AddRef / Release ask two calls ahead (renut_refcount_prefetch_two)";
  case 719: return "the setters' headers asked two calls ahead (renut_header_prefetch_two)";
  case 724: return "the binding lookup's switches from the draw (renut_host_round2)";
  case 726: return "the capture's marks slot from the setter line (renut_host_round2)";
  case 728: return "the narrowed state tags' switch skipped once off (renut_host_round2)";
  case 730: return "the capture's stack mode read only off its fast path (renut_host_round2)";
  case 732: return "the draw's device bytes from the setter line (renut_host_round2)";
  case 733: return "the backlog cap from the round line (renut_host_round2)";
  case 735: return "the blend controls as grouped compares (renut_host_round3)";
  case 736: return "SsFilter's memo for the drawing device (renut_host_round3)";
  case 737: return "the capture's device bytes from the setter line (renut_host_round3)";
  case 738: return "Measure's A/B 245 test from the round line (renut_host_round3)";
  case 739: return "Fresh's binding reset switch from the round line (renut_host_round3)";
  case 740: return "SetViewport's words as grouped compares (renut_host_round3)";
  case 741: return "SetScissorRect's words as grouped compares (renut_host_round3)";
  case 742: return "SetSurfaceInfo's scissor reset as one grouped compare (renut_host_round3)";
  case 743: return "SetPredication's words as grouped compares (renut_host_round3)";
  case 744: return "SetStreamSource's fetch words as one grouped compare (renut_host_round3)";
  case 745: return "the kernel fast paths' object table kept (renut_host_round3)";
  case 746: return "the kernel's block hook from the kernel fast line (renut_host_round3)";
  case 747: return "the draw's queue path switch from the round line (renut_host_round3)";
  case 748: return "delta storage sized to its capacity at once (renut_host_round3)";
  case 749: return "resolves' and clears' inline first looks (renut_host_round3)";
  case 753: return "Begin*Vertices index storage asked for before its copy (renut_host_round4)";
  case 758: return "the setter and refcount lists' lines asked for once a line (renut_host_round4)";
  // Ports 1170-1199 (mf2_nx, 2026-12-26).
  case 1000: return "kernel_poll_waits_object";
  case 1001: return "kernel_poll_no_yield";
  case 1002: return "renut_pcf_gather";  // port 1173
  case 1003: return "renut_resolve_cond_copy";  // port 1174
  case 1004: return "renut_handover_cover_proof";  // port 1175
  case 1005: return "renut_wake_once";  // port 1177
  case 1006: return "renut_depth_handover_stencil_ok";  // port 1179
  case 1007: return "renut_restore_exchange";  // port 1181
  case 1013: return "renut_clear_takes_handover";  // port 1305
  case 1014: return "renut_handover_edges_drawn";  // port 1307
  case 1015: return "renut_resolve_mips_direct";  // port 1309
  case 1016: return "the command stage at its key's priority, not 0x2E (banjo_deko3d_command_stage_priority)";  // port 1310
  case 1017: return "a 60 cap's releases steered to a margin before the refresh (display_sync_margin_ms)";  // port 1311
  // Ports 1670-1679 (host code round 2, 2026-12-27): the kernel's waits, events, semaphores and critical sections.
  case 1170: return "a semaphore's word straight from its handle (handle_words.h)";  // port 1670
  case 1171: return "an event's word straight from its handle or its header";  // port 1672
  case 1172: return "a wait that blocks, and a contended critical section, on the event's word alone";  // port 1674
  case 1173: return "a wait on several objects enters their lists under the locks of its look, and finds them in one go";  // port 1675
  case 1174: return "a wait for a semaphore, and a release that finds threads asleep, on the semaphore's word alone";  // port 1677
  // Ports 1690-1699 (host code round 2, 2026-12-27): what everything shares.
  case 1190: return "waits, notifies and waits for one event in one step (library_calls_switch.cpp)";  // ports 1698, 1699
  // pgr3-nx (2026-12-14): its per-draw batch's items on this base.
  case 413: return "pgr3_fills_off_thread";
  case 421: return "pgr3_fetch_copies_off_thread";
  case 428: return "pgr3_viewport_skip";
  case 430: return "pgr3_ring_prefetch_l2";
  case 432: return "pgr3_gpu_diag_nofill (off half: no pixels)";
  case 433: return "pgr3_post_handover";
  case 450: return "pgr3_gpu_raw_vertex_inputs";
  case 451: return "pgr3_gpu_view_cull";
  case 452: return "diagnostic: the scene's depth kept from the frame before (off half; parked only)";
  case 442: return "diagnostic: vertices and indices from one small buffer (off half)";
  case 443: return "diagnostic: indices from one small buffer (off half)";
  case 444: return "diagnostic: vertices from one small buffer (off half)";
  case 445: return "diagnostic: a trivial vertex shader (off half)";
  case 446: return "diagnostic: nothing rasterized (off half)";
  case 448: return "diagnostic: the vertex shader before kept (off half)";
  case 449: return "diagnostic: every indexed draw twice (off half)";
  case 447: return "diagnostic: two vertex inputs fetched, the others constants (off half)";
  case 434: return "diagnostic: no pixel constant updates (off half)";
  case 435: return "diagnostic: no texture handles (off half)";
  case 436: return "diagnostic: no vertex / index buffer binds (off half)";
  case 437: return "diagnostic: shader binds twice (off half)";
  case 438: return "diagnostic: no indexed draws (off half)";
  case 439: return "diagnostic: constant updates twice (off half)";
  case 440: return "diagnostic: no pixel shader binds (off half)";
  case 2: return "render thread pin (banjo_ring_core)";
  case 3: return "banjo_renut_shared_dedupe";
  case 4: return "banjo_renut_push_point_only";
  case 5: return "banjo_renut_capture_pool";
  case 6: return "banjo_renut_exact_streams";
  case 7: return "banjo_gpu_bool_spec";
  case 8: return "banjo_gpu_blend_skip";
  case 9: return "banjo_gpu_tess_grid";
  case 11: return "banjo_gpu_depth_only";
  case 12: return "banjo_gpu_output_trim";
  case 13: return "banjo_gpu_depth_words_view";
  case 14: return "banjo_renut_record_worker";
  case 15: return "banjo_deko3d_light_branch";
  case 16: return "banjo_deko3d_gpr32";
  case 17: return "banjo_deko3d_skin_once";
  case 18: return "banjo_deko3d_eager_kicks";
  case 19: return "banjo_renut_smaa";
  case 20: return "banjo_renut_chain_reuse (incremental draw state)";  // banjo-nx (2026-10-26)
  case 21: return "banjo_renut_tags (recording from the setters' marks)";  // banjo-nx (2026-10-26)
  case 22: return "banjo_renut_whole_buffers (whole-buffer copies, API-level stage 2)";  // banjo-nx (2026-10-26)
  case 23: return "banjo_renut_convert_reuse (memexport conversions used again)";  // banjo-nx (2026-10-26, GPU)
  case 24: return "banjo_renut_batched_readbacks (memexport readbacks at the list end)";  // banjo-nx (2026-10-26, GPU)
  case 25: return "banjo_renut_fast_draw (the lean executor, record-time draw path stage 1)";  // banjo-nx (2026-10-26)
  case 26: return "banjo_renut_touch_compare (setters mark only changed values)";  // banjo-nx (2026-10-26, setter rewrite)
  case 27: return "banjo_renut_tags_apart (setters' tags out of the recording devices)";  // banjo-nx (2026-10-26)
  case 28: return "render-state numbers by content (the fast path's pipeline cache)";  // banjo-nx (2026-10-27)
  case 29: return "the replay's look-ahead prefetches (banjo_renut_replay_lookahead; SLOWER ON THE CONSOLE, off by default: set it on to measure)";  // banjo-nx (2026-10-27)
  case 30: return "base-vertex draws for vertex shaders without gl_VertexID";  // banjo-nx (2026-10-27)
  case 31: return "draws sampling nothing / without a pixel shader skip the texture refill and pixel constants";
  case 32: return "texture memo entries of an earlier frame refreshed by the frame's check only";  // banjo-nx (2026-10-27)
  case 33: return "banjo_renut_merge_draws (a draw takes the unchanged draws of the next indices)";  // banjo-nx (2026-10-27)
  case 34: return "literal registers still holding a shader's values not pushed again (banjo_renut_literals_resident; neutral on the console, on)";  // banjo-nx (2026-10-27)
  case 35: return "texture memo validity by page and address epochs, not the global one";  // banjo-nx (2026-10-27)
  case 36: return "fetch data of the draw before kept (same shader, fetch constants, chunk and kick)";  // banjo-nx (2026-10-27)
  case 37: return "stream sources of the draw before kept (no guest buffer header read)";  // banjo-nx (2026-10-27)
  case 38: return "whole index copies bound by their pool chunk (the copy's place as the first index)";  // banjo-nx (2026-10-27)
  case 39: return "bound textures not read again for a draw whose pipeline, descriptors and texture words are the last run's";  // banjo-nx (2026-10-27)
  case 40: return "depth-only runs replayed sorted by shader (banjo_renut_shadow_sort; SLOWER ON THE CONSOLE, off by default: set it on to measure)";  // banjo-nx (2026-10-27)
  case 41: return "the fast path's pipeline kept across shader objects of the same contents";  // banjo-nx (2026-10-27)
  case 42: return "mesh objects (banjo_renut_mesh_objects)";  // banjo-nx (2026-10-27, #8)
  case 43: return "texture export checks from record-time extents (banjo_renut_record_extents)";  // banjo-nx (2026-10-27)
  case 44: return "shadow-caster culling (banjo_renut_shadow_cull_indices; set it to measure)";  // banjo-nx (2026-10-27)
  case 45: return "Phase A resource objects (banjo_renut_resource_objects)";  // banjo-nx (2026-10-27)
  case 46: return "the replay stream (banjo_renut_replay_stream: two-line ops, prefetched ahead)";  // banjo-nx (2026-10-27)
  case 47: return "the fetch cache (banjo_renut_fetch_cache: fetch data kept across frames)";  // banjo-nx (2026-10-27)
  case 48: return "geometry objects (banjo_renut_geometry_objects; off half: the mesh objects)";  // banjo-nx (2026-10-27)
  case 49: return "the replay stream's shader stages (banjo_renut_replay_stream_shaders)";  // banjo-nx (2026-10-27)
  case 50: return "the recording's batched object lookups and device memos (banjo_renut_record_lookups)";  // 2026-10-28
  case 51: return "a buffer's first op keeps only the constant groups set so far (banjo_renut_first_op_groups)";  // 2026-10-28
  case 52: return "a replay's constant groups read where the ops recorded them (banjo_renut_replay_group_pointers)";  // 2026-10-28
  case 53: return "texture slots kept when their object's answer holds (banjo_renut_texture_slot_skip; SLOWER ON THE CONSOLE, off by default: set it on to measure)";  // 2026-10-28
  case 54: return "replaced range copies dropped every 16 frames, not every frame (kWholeReplacePeriod)";  // 2026-10-28
  case 55: return "the replay's prefetch of the next op's state lines (off half: none)";  // 2026-10-28
  case 56: return "the replay's prefetch of the next op's resource objects (off half: none)";  // 2026-10-28
  case 57: return "the replay's prefetch of the next op's shader and declaration records (banjo_renut_replay_record_prefetch; no measurable effect, off by default: set it on to measure)";  // 2026-10-28
  case 59: return "a point-sprite draw leaves the fast path a state (banjo_renut_point_fast_state)";  // 2026-10-28
  case 60: return "erased range copies leave the geometry answers (off half: every erase voids them)";  // 2026-10-28
  case 61: return "a predication change kept on the fast path as a viewport input";  // 2026-10-28
  case 62: return "a queued whole-snapshot draw gets a chain number (the fast path may take it)";  // 2026-10-28
  case 63: return "the fast pipeline cache keeps final answers across prebuild epochs";  // 2026-10-28
  case 64: return "a handed-over depth resolve kept across binds for draws that write no depth (banjo_deko3d_depth_handover_readonly)";  // 2026-10-28
  case 65: return "host draw packets (banjo_renut_host_packets: made and taken)";  // 2026-10-28
  case 66: return "resolve host levels made at their first read (banjo_renut_lazy_resolve_mips, from sa2-nx)";  // 2026-10-28
  case 67: return "whole clears of a target holding that clear already not sent (banjo_renut_clear_repeat, from sa2-nx)";
  case 68: return "no pipeline read for the provisional check while none is provisional (banjo_deko3d_provisional_count)";
  // katamari-nx (2026-10-30): Beautiful Katamari's CPU items (cpu/hot/banjo_hand_natives.h, cpu/banjo_hot_guest.h).
  case 69: return "Katamari's hand-written matrix natives (katamari_hand_matrix_*; off half: the generated copies)";
  case 83: return "tessellated draws' patch kind and vertex fetch types as constants (banjo_gpu_fetch_spec; 69 in vivapinata-nx and banjo-nx)";
  case 70: return "the localized copies of the hot functions (localized.txt; off half: the generated originals)";
  // bangaio-nx (2026-10-29): the missile storm round.
  case 71: return "a vertex range's stream cache entry made at its second sighting (banjo_renut_stream_second_sighting)";
  case 72: return "non-indexed quad lists drawn with one index buffer made once (banjo_renut_quad_indices)";
  case 80: return "point sprites pushed and on the fast path on deko3d (banjo_renut_point_fast_draw; 69 in bangaio-nx)";
  case 81: return "a delta's changed chunks found a run at a time with NEON masks (banjo_renut_delta_masks; 73 in bangaio-nx)";
  case 82: return "deltas copied at their size into captures the pool keeps up to 8,192 (banjo_renut_small_captures; 70 in bangaio-nx)";
  // kameo-nx (2026-11-03): the GPU round (docs/kameo-notes.md).
  case 73: return "colour resolves left in the target's image (banjo_deko3d_color_handover)";
  case 74: return "the frame's last resolve scanned out from the target's image (banjo_deko3d_scanout_handover)";
  case 75: return "a depth resolve sampled from the depth target a draw only tests (banjo_deko3d_depth_handover_sampled)";
  case 76: return "a sampled depth target left in the read layout for draws that do not write it (banjo_deko3d_depth_read_layout)";
  case 77: return "a resolve that draws nothing leaves the targets bound (banjo_deko3d_resolve_keeps_target)";
  case 78: return "no pow in the scan-out at an output gamma of 1 (banjo_renut_present_no_pow)";
  case 79: return "the scan-out loads the texel at one to one (banjo_renut_present_texel_load)";
  case 84: return "a queued draw prefetches the delta's device and shadow lines (banjo_renut_delta_prefetch; 74 in bangaio-nx)";
  // vivapinata-nx (2026-11-11, port 87; its number, 85 being its own vivapinata_worker_idle_wait, not in the base).
  case 86: return "a tile's command buffer run and its twin replayed once for both tiles (vivapinata_tiles_once; off half: once per tile)";
  // vivapinata-nx (2026-11-12, port 88; its number).
  case 87: return "a resolve of an unchanged multisampled target copied from the destination it was resolved into (vivapinata_resolve_from_sibling; off half: resolved again)";
  // vivapinata-nx (2026-11-12, port 91; its number).
  case 89: return "the scan-out's gamma ramp read from a 256 x 256 table of its entries, two fetches a pixel (vivapinata_present_lut; off half: three)";
  // vivapinata-nx (2026-11-12, port 94; its number since its commit 7502c604: 90-145 are sasrt::gpu_round's items,
  // kAbBase + item, so 90's off half also switched sasrt_gpu_skip_inert_draws off).
  case 150: return "the shader round's GLSL passes in the pixel shaders, constant 975 (vivapinata_shader_round; off half: 975 = 0, the code as before them)";
  // vivapinata-nx (2026-11-12, port 115; its number).
  case 173: return "command memory CPU-cached, cleaned at each list's end (banjo_deko3d_cached_commands; banjo-nx 2026-11-21)";
  case 174: return "Replay: PrefetchShaderBehind at shader changes (prefetches only; banjo-nx 2026-11-21)";
  case 175: return "Replay: ApplyResources prefetches the geometry objects' copies and cards, not only their answers (banjo-nx 2026-11-21)";
  case 176: return "Replay: the next op's shader memo sets prefetched (PrefetchShaderLocked; banjo-nx 2026-11-21; off half: none)";
  case 177: return "fast path: the shader change's prefetches (device lines, declaration, literal runs, entries; banjo-nx 2026-11-21)";
  case 178: return "fast path: the texture slots' and the pipeline entry's prefetches (banjo-nx 2026-11-21; off half: none)";
  case 179: return "kick submits (banjo_deko3d_kick_submit): lists ended at the game's kicks (banjo-nx 2026-11-21; off half: the frame at the present)";
  case 181: return "Replay: the next draw's store cards prefetched from its record's header words (banjo-nx 2026-11-21; off half: none)";
  case 182: return "the deko3d command stage (banjo_deko3d_command_stage): lists recorded into a stream played on the system core (banjo-nx 2026-11-21; off half: recorded directly)";
  case 183: return "the command stage ends, submits and presents the frame (banjo_deko3d_stage_submit; banjo-nx 2026-11-21; off half: the render thread drains and submits)";
  case 184: return "float constants into the stage's stream as the guest has them, swapped by the stage (banjo_deko3d_stage_swap; banjo-nx 2026-11-21)";
  case 185: return "the cache-warming helper on the system core (banjo_renut_warm_helper; banjo-nx 2026-11-21; off half: given nothing)";
  case 186: return "the command stage looks for work every poll_us, never woken by the render thread (banjo-nx 2026-11-21; off half: woken)";
  case 189: return "the command stage and the warm helper float on cores 1-3 (banjo_deko3d_command_stage_float; banjo-nx 2026-11-22; off half: core 3 alone)";
  case 188: return "the command stage prefetches its stream's lines ahead (banjo_deko3d_command_stage_stream_ahead; banjo-nx 2026-11-21)";
  case 187: return "the command stage prefetches the objects of the commands ahead (banjo_deko3d_command_stage_peek; banjo-nx 2026-11-21)";
  case 172: return "the fast path's spec answers (fetch spec, plain fetches, clip bit, sasrt words) kept while their inputs hold (banjo-nx 2026-11-21)";
  case 156: return "depth resolves nothing has read left out until something does (vivapinata_depth_resolve_skip_unread; NOT exact in principle; off half: drawn)";
  case 152: return "the pixel shaders' alpha test moved up ahead of the colour arithmetic, constant 977 = 1 (vivapinata_shader_earlykill; off half: the test last)";
  case 151: return "the pixel shaders without Renut's early alpha test, constant 976 = 0 (vivapinata_shader_noearly; off half: the test as before)";
  // banjo-nx (2026-11-21, ports 246-247): its 300 and 301, numbered below 256 here (port 188).
  case 170: return "FillTextures' skips: an unasked call's slot compare and copy, a slot answer's epoch buckets while the bind generation holds (port 246; off half: both as before)";
  case 171: return "Replay's PrefetchShaderBehind skipped for a stage whose shader is the last op's (port 247; off half: both stages prefetched)";
  // banjo-nx (2026-11-24, ports 275-276): its 320 and 322, numbered below 256 here (port 188).
  case 204: return "a draw repeated for the next predicated tile drawn once over both tiles' rows (banjo_renut_tile_twin_merge, port 275; off half: each tile's own draw)";
  case 205: return "a 60 cap never holds a frame past its time to rejoin the refresh grid (banjo_display_sync_no_late_snap, port 276; off half: held to the grid)";
  // blur-nx (2026-11-10/11, port 76; its keys, the same numbers; 210 and 214 not ported).
  case 211: return "an EXPAND resolve sampled as its FLOAT twin through the resolve's texture (blur_renut_expand_alias)";
  case 212: return "a partial resolve keeps a destination of another format and converts (blur_renut_resolve_keep_dest)";
  case 213: return "occlusion queries answered as the reference's GPU does (blur_renut_occlusion_queries)";
  case 215: return "stack surface headers kept as bound (blur_renut_stack_surface_headers)";
  case 216: return "a 4x view of a 1x surface resolves as its 2x2 box (blur_renut_sample_grid_resolve)";
  case 217: return "no host target for a surface header over 8192 wide or tall (blur_renut_surface_size_guard)";
  case 218: return "an EDRAM wipe written over through another view is left out (blur_renut_wipe_overwritten)";
  case 219: return "a colour resolve's exponent bias applied (blur_renut_resolve_exp_bias)";
  case 220: return "a target kept in part takes what other views wrote over its EDRAM (blur_renut_edram_inherit)";
  case 221: return "a multisampled resolve into a slice other than 0 goes through staging (blur_renut_ms_slice_resolve)";
  // blur-nx (2026-11-18, the Renut host batch: gpu/host_batch.h, docs/renut-host-ideas-25-1118.md).
  case 230: return "NewOp builds no resource objects or slot extents while replays inherit (blur_renut_record_skip_unused, #1 #2)";
  case 231: return "an op's inherited words put back only in the chunks it applied (blur_renut_inherit_by_chunk, #3)";
  case 232: return "the draw before's whole-buffer answer for the same streams (blur_renut_whole_repeat, #4)";
  case 233: return "the ring cleaner above the game threads (blur_renut_ring_cleaner_priority, #11)";
  case 234: return "BuildInheritRuns a 32-bit word at a time (blur_renut_inherit_runs_words, #13)";
  case 235: return "the fast pipeline cache two-way (blur_renut_fast_pipeline_two_way, #16)";
  case 236: return "(removed: #17, the two-way texture memo)";
  case 237: return "a provisional pipeline answer looked up again with its kept key (blur_renut_provisional_key_kept, #18)";
  case 238: return "runs and resolves wake the render thread as draws do (blur_renut_wake_batch_all, #28)";
  case 239: return "eight viewports kept, not one (blur_renut_viewport_memo, #32)";
  case 240: return "the mesh objects' generation raised only by a whole copy's drop (blur_renut_mesh_gen_whole_only, #36)";
  // Ports 570-574 (pgr4-nx, 2026-12-05, its render-thread round): 244-254 (pgr4-nx's own numbers 460-473).
  case 244: return "constants pushed without the compare while it rarely pays (renut_push_constants_skip_compare)";
  case 245: return "captures' pool bytes measured on the game thread, kept on the draw's line (pgr4-nx CapturePool::Measure)";
  case 246: return "mesh reproofs' copies and cards prefetched (renut_mesh_reprove_prefetch)";
  case 247: return "fetch copies read inside a copy queued this kick (renut_fetch_copy_contained)";
  case 248: return "the index buffer header prefetched as the fast path starts (renut_ib_header_prefetch)";
  case 249: return "the render ring: the next-item test for its prefetch read relaxed, the slot after it prefetched (pgr4-nx)";
  case 250: return "State().mutex kept across published locked draws, 8 at most (renut_render_hold_state_lock)";
  case 251: return "the mesh objects in sets of two entries (renut_mesh_objects_2way)";
  case 252: return "the bound fetches' stream sources from their slot's last source (renut_stream_source_memo)";
  case 253: return "an eager kick's list ended and submitted by the command stage, no drain (banjo_deko3d_stage_kick_submit)";
  case 254: return "SMAA's blend-pass framebuffers kept for four target surfaces (renut_smaa_target_framebuffers)";
  // Ports 639-656 (pgr4-nx's second render-thread round, 2026-12-09): its own numbers, 478-547, free in the base and
  // kept (the keys renamed pgr4_* -> renut_*).
  case 478: return "host packets for the chain's immediate draws (renut_immediate_packet_keys; with banjo_renut_host_packets)";
  case 479: return "a whole range found written in its interval not read again in it (renut_whole_recheck_once)";
  case 480: return "a whole stream written at every look not read again for its wait (renut_whole_written_backoff)";
  case 481: return "a range marked changing drawn without looking for its entry (renut_range_changing_first)";
  case 482: return "draws of a buffer whose streams wait not tried whole (renut_whole_dynamic_buffers)";
  case 483: return "textures filled again only for a change in a sampled slot's chunks (renut_texture_slot_chunks)";
  case 484: return "the fast draw's targets taken again only when the target words changed (renut_fast_target_words)";
  case 485: return "the chain's changed fields from the changed words, not chunks (renut_chain_word_fields)";
  case 486: return "the pushed float constants modelled by groups, no compares (renut_constants_by_group)";
  case 487: return "a stream whose elements all swap their halves converted in one pass (renut_vertex_halves_one_pass)";
  case 488: return "the present's swap chain image taken on the CPU, the queue's wait at the stage's submit (renut_present_cpu_acquire)";
  case 489: return "the kept key's spec compares only after the spec answers were made again (renut_key_spec_kept)";
  case 491: return "the spec answers of the last 9 states, each in a keep of its own, taken again (renut_spec_keeps)";
  case 492: return "a texture fill's slots with the last fill's inputs kept, the others filled (renut_texture_slots_kept)";
  case 493: return "the page serials read by 16-page groups' newest where older than the proof (renut_page_serial_groups)";
  case 494: return "the texture slot memo with 8,192 entries, 4,096 sets of two (renut_texture_memo_8k)";
  case 495: return "only the fetch spec answers made again when only the bound fetch words moved (renut_spec_bound_only)";
  case 496: return "the texture slot memo as 2,048 sets of four (renut_texture_memo_4way)";
  case 497: return "(retired: renut_material_states, slower; docs/render-thread-emulation-plan.md)";
  case 498: return "the spec answers compared only in the lines written, fetch offsets not counted (renut_spec_lines_narrow)";
  case 499: return "a shader's literal groups made once with its runs (renut_literal_groups_kept)";
  case 500: return "the fetch data section skipped when nothing is fetched by address (renut_fetch_none_kept)";
  case 501: return "the texture memo sets prefetched only for slots their last answer does not hold";
  case 502: return "the sample mask recorded only when it changes on the list";
  case 503: return "the texel step words' size test at scale code 0 kept with the slots' sizes";
  case 504: return "the memexport buffer's binding recorded only when it changes on the list";
  case 505: return "the fetch cache not tried for a range inside a copy queued this kick (renut_fetch_pool_skip_contained)";
  case 506: return "FillTextures' first pass prefetches the memo sets instead of looking the entries up";
  case 507: return "the mesh objects linked to the next two mesh draws' and fetched ahead (renut_mesh_next_prefetch)";
  case 508: return "FillTextures' first pass prefetches the texture epoch buckets (renut_texture_epoch_prefetch)";
  case 509: return "a draw's rect noted only into tracked resolves not yet whole (renut_rr_covered_skip)";
  case 512: return "the lock ring scanned only for the locks since a texture's last check (renut_lock_scan_since)";
  case 513: return "the texture content checks' order kept, the next one's lines prefetched (renut_texture_check_ahead)";
  case 514: return "the user clip plane kept while its words are (renut_clip_plane_kept)";
  case 515: return "a fetch copy inside a queued one read there before the copies' table (renut_fetch_contained_first)";
  case 516: return "FillTextures' prefetch pass left out after the fast path's own (renut_fill_first_pass_skip)";
  case 517: return "a changed chunk's 16 words compared in vectors (renut_chunk_words_neon)";
  case 518: return "the game thread kept within 512 items of the render thread (renut_ring_backlog_cap)";
  case 519: return "the next draw's whole capture delta prefetched (renut_ring_prefetch_whole_delta)";
  case 520: return "the render thread's capture give-back writes nothing into it (renut_capture_give_readonly)";
  case 521: return "the published upload lines dropped from the caches (renut_upload_clean_evict)";
  case 522: return "fetch ranges over 512 KB not tried in the fetch cache (renut_fetch_cache_small_only)";
  case 523: return "the fetch data section skipped when its inputs are the draw before's (renut_fetch_same_kept)";
  case 524: return "a colour target's EDRAM stencil note by its kept map entry (renut_es_last_entry)";
  case 525: return "a big fetch range read in its family's widest kept copy (renut_fetch_pool_family)";
  case 526: return "a kick's fetch copies made by a helper on the stage's core (renut_kick_copies_off_thread)";
  case 527: return "a base-vertex draw's whole copies bound at their chunk, their place in the base vertex (renut_chunk_vertex_streams)";
  case 528: return "a range draw's stream sources from the slot's last source (renut_range_source_memo)";
  case 529: return "the shaders' tfetch3D mask kept from the draw before (renut_fetch3d_mask_kept)";
  case 530: return "the drawing thread's draws in runs of up to six a ring slot (renut_ring_draw_runs)";
  case 531: return "the ring's draw runs up to twelve draws, not six (renut_ring_draw_runs_12)";
  case 532: return "the store cards checked by their 64-card groups (renut_card_groups)";
  case 533: return "the kept targets' hand-over tests skipped while none is handed (renut_kept_targets_unhanded)";
  case 534: return "mesh objects proven again by their own interval (renut_mesh_reprove_by_object)";
  case 535: return "a float constants push with nothing to push returns at once (renut_const_push_empty_exit)";
  case 536: return "fetch data uploads reused from an earlier one of their interval (renut_fetch_upload_memo)";
  case 537: return "mesh parts' ranges proven this interval not proven again (renut_range_proof_memo)";
  case 538: return "mesh hits bound by their objects' kept spans (renut_mesh_bind_words)";
  case 540: return "the night's small exact skips together (533, 536, 537, 538)";
  case 541: return "the delta chain resumed after whole copies (renut_chain_resume)";
  case 543: return "Begin*Vertices draws as chain deltas (banjo_renut_deferred_chain)";
  case 544: return "the draw path's switches from one table (renut_draw_switch_table)";
  case 546: return "the switch table's second batch (59 more switches)";
  case 547: return "the switch table's third batch (the hot functions' local switches)";
  // Ports 658-662 (pgr4-nx's third render-thread round, 2026-12-09): its own numbers, 548-573, free in the base and
  // kept (the keys renamed pgr4_* -> renut_*).
  case 548: return "the switch table's fourth batch (latched structs' switches at the hot sites)";
  case 549: return "the spec keep held from the draw before (renut_spec_held)";
  case 550: return "the aliased-colour call only with the depth restore on";
  case 551: return "the texel step words kept by their inputs (renut_step_inputs_kept)";
  case 552: return "texture memo epochs by the binding generation (renut_memo_bind_gen)";
  case 553: return "FastForceFields asked only with a window given";
  case 554: return "the switch table's fifth batch (counts, Timed, repeat ring, three A/B switches)";
  case 555: return "the draw's last fixed reads (diagnostics gate, workload, RrNoteDraw, depth-restore order)";
  case 556: return "the ring run's later lines prefetched at its start";
  case 557: return "the capture pool's render-thread switches, the cards census flag";
  case 558: return "the spec answers kept per state in a table (renut_spec_table)";
  case 559: return "fast pipeline entries' spec part by a stamp (renut_spec_stamps)";
  case 560: return "the kept key's spec test by its keep (renut_key_spec_by_keep)";
  case 561: return "the fetch section's spec-line snapshot only when it runs (taken out: always so, FetchSectionLocked)";
  case 562: return "the six epochs by one combined epoch (taken out: +0.42 %)";
  case 563: return "the slots' dims epoch by the combined epoch (taken out with 562)";
  case 564: return "the hand-over's switches from the table (census struct, packet keys first)";
  case 565: return "the texture memo's match before its victim (renut_memo_match_first)";
  case 566: return "FillTextures' slot-skip array by its address (no g_skip_fx)";
  case 567: return "the vertex shader's texture sampling kept with the state";
  case 568: return "the page serials' 256-page newest read first (renut_page_serial_supers)";
  case 569: return "the texture memo set's second lines prefetched too (renut_memo_set_second_lines)";
  case 570: return "the give-back's sizes read with the capture's flags before the draw";
  case 571: return "the GPU profile's targets label marked without binding the targets again (renut_profile_mark_kept)";
  case 572: return "the render thread's given-back list on its own cache line";
  case 573: return "a delta chunk's one field from a 512-byte table (renut_chunk_field_one)";
  case 574: return "the fast path's early prefetches left to FillTextures (renut_fast_prefetches_late; 178's off half)";
  case 575: return "the mesh object's prefetch: the four lines a hit reads (renut_mesh_prefetch_hit_lines)";
  case 576: return "the targets' write counters not prefetched (renut_target_writes_prefetch_off)";
  case 577: return "the ring run's next-draw prefetches (off half: none)";
  case 578: return "WholeGeometryTry's index buffer header prefetch (off half: none; 465's stays)";
  case 579: return "the literal runs' arrays not prefetched at a shader change";
  case 580: return "the kept texture slots' headers prefetched at the fast path's start (renut_kept_headers_prefetch)";
  case 581: return "the texture memo as 4,096 sets of four (renut_texture_memo_16k)";
  case 582: return "the mesh objects as 8,192 sets of two (renut_mesh_objects_16k)";
  case 583: return "no chunk fields beside the words' (renut_chain_fields_skip)";
  case 584: return "a ring run's next delta prefetched whole (renut_ring_run_delta_lines)";
  case 585: return "the bound state reset in place (renut_reset_bound_in_place)";
  case 588: return "the draws' and binds' commands emitted inline (renut_record_ops_inline)";
  case 589: return "the upload model's replay fields cleared only after it ran (Bound::upload_replay_set)";
  case 590: return "the zero stream bound once a command list (renut_zero_stream_once)";
  case 592: return "the render thread's captures given back to the pool 128 at a time (renut_capture_give_batch_128)";
  case 593: return "the deltas from the setters' marks, PGR4's startup chunk compared (renut_marks_learn)";
  case 594: return "a marked delta's buffer not prefetched for writing (renut_delta_out_prefetch_off)";
  case 595: return "SetStreamSource asks for the previous buffer's header first (renut_stream_prev_prefetch)";
  case 596: return "the setters' marked chunks taken without a compare (renut_marks_blind_take, #45)";
  case 597: return "the dirty constant groups copied without a compare (renut_groups_uncompared, #5 off)";
  case 598: return "the next setter's guest header asked for from the last frame's sequence (renut_header_prefetch_ahead)";
  case 599: return "the deko3d stage's stream line ahead of the peek cursor asked for (renut_stage_peek_lead)";
  case 600: return "the next setter's previous resource's header asked for too (renut_header_prefetch_old)";
  case 601: return "the next draw's delta buffer asked for for writing at a draw's end (renut_next_delta_prefetch)";
  case 602: return "the stage's bindTextures asks for the newly bound textures' objects early (renut_stage_mark_prefetch)";
  case 603: return "the stage's peek cursor's second, further line asked for (renut_stage_peek_lead_far)";
  case 604: return "the game thread's captures taken 512 before the free list's end, not from it (renut_capture_reuse_older)";
  case 605: return "the game thread's captures taken 512 before the free list's end, not 128 (renut_capture_reuse_older)";
  case 606: return "the draw's switches from one cache line, set once a frame (renut_draw_hot_line)";
  case 607: return "SetTexture's six fetch words worked out first and written as a group (renut_set_texture_batch)";
  case 608: return "no chain shadow line asked for at each setter write (renut_setter_shadow_prefetch_off)";
  case 609: return "the stack header test with its switches from the draw's line (renut_stack_headers_fast)";
  case 610: return "the setters' switches and globals from one cache line (renut_setter_hot_line)";
  case 611: return "the draw push's switches from one line, the tile twin hook only when armed (renut_push_hot_line)";
  case 612: return "the drawing device's slot and bytes from the setter line in DeviceAt (renut_setter_device_cached)";
  case 614: return "the run-ahead helper's rules that step over whole objects (memory_runahead_strides, port 1510)";
  case 615: return "the run-ahead helper rests longer while no posts come (memory_runahead_quiet_us, port 1512)";
  case 613: return "the multisampled colour resolves drawn, not the 2D engine's (renut_ms_resolve_draw, port 752)";
  case 620: return "a resolve's clear held while the next resolves read other strips (renut_resolve_clears_held, port 796)";
  case 621: return "the held strips joined into one resolve (renut_resolve_joins, port 796)";
  case 622: return "the held strip clears joined into one clear (renut_resolve_clear_joins, port 797)";
  case 863: return "targets at the size the game uses (renut_surface_trim_width / _height, port 1063)";
  case 866: return "a resolve destination alternating between two scales parked, not made again (renut_resolve_alt_scale)";
  case 1028: return "TAA (renut_aa_handheld / _docked, port 1866); off: no anti-aliasing";
  case 1360: return "CMAA2 (renut_aa_handheld / _docked, port 2060); off: no anti-aliasing";
  case 1361: return "CMAA2: its edges by red, green and blue; off: without blue (renut_cmaa2_edges_without_blue, port 2063: not the same picture; with renut_cmaa2_compute = false)";
  case 1364: return "CMAA2: the corners' colours by a compute pass, a draw fewer (renut_cmaa2_corner_colours, port 2067); off: added up by a draw of their own";
  case 1365: return "CMAA2: its edges with each pixel read once a group of blocks (renut_cmaa2_edges_shared, port 2068); off: 24 gathers a block. The same bits";
  case 1362: return "CMAA2: compute passes, corners as points (renut_cmaa2_compute, port 2065); off: pixel passes, rectangles. The same bits";
  case 1027: return "a dynamic_cast gives the last one's answer for an object of the same class (renut_cast_sites, port 1863)";
  case 1022: return "loops that clear fields of every object of a list skip unwritten pages (renut_reset_guard)";
  case 668: return "FSR 3.1's motion vectors as one more target of the scene; off: a change of targets a draw (renut_fsr3_objects_wide)";
  case 667: return "FSR 3.1's motion vectors for draws that move by themselves (renut_fsr3_objects, port 1344)";
  case 666: return "FSR 3.1 in our passes; off: its original passes (renut_fsr3_original, ports 1340-1341)";
  case 646: return "what a Begin*Vertices draw looks up, and the pool's next capture, asked for together ahead (renut_draw_lookups_ahead)";
  case 648: return "the command stage asks for every line of its stream once, the next header first (renut_stage_stream_window)";
  case 647: return "a vertex shader's place in the table of binds asked for when the game sets the shader (renut_draw_lookups_ahead)";
  case 1230: return "renut_direct: a held draw's record is what its marks name, compared only as it is drawn (renut_direct_held_marks); the off half: against a copy the drawing side keeps";
  case 1231: return "renut_direct: the rings of records begin at their start again behind every row of held draws (renut_direct_ring_rows)";
  case 1232: return "renut_direct: a held draw lets the turn and the drawing side's lock go behind one barrier (renut_direct_one_release)";
  case 1290: return "an image lent for one resolve's draw leaves the kept surfaces alone (renut_lent_image_quiet)";
  case 1293: return "the code of a clear, a resolve, a kick and the tiles asked for in one burst as the game calls them (renut_direct_pass_code)";
  case 1292: return "the passes over every kept vertex and index copy every 240th frame while there is room (renut_cache_walk_rarely)";
  case 1291: return "renut_direct: a kick's flush and fence done where the game kicks; a kick that ends no list leaves a few hundred bytes to the next (renut_direct_kick_here)";
  case 1240: return "renut_direct: the Swap waits for the display before it takes the renderer's turn, and that wait is slack for late input (renut_direct_wait_outside)";
  case 1241: return "renut_direct: draws held and run in rows (renut_direct_batch); the off half: each at once, straight from the device";
  case 1242: return "renut_direct: rows of renut_direct_batch draws; the off half: of 12";
  case 1243: return "renut_direct: rows of renut_direct_batch draws; the off half: of 512, all until something else is queued";
  case 1245: return "spec answers' table with a second way (renut_spec_table_two_ways); the off half: one slot a state";
  case 1244: return "renut_direct: clears and resolves held with the draws (renut_direct_hold_passes); the off half: made at their calls";
  case 1150: return "the command stage sleeps until it is handed something after four looks in vain (renut_stage_idle_looks)";
  case 1151: return "the next draw run's lines asked for a run ahead (port 1651)";
  case 1159: return "the Swap's wait for its frame is not woken by every fence and item (port 1659)";
  case 1158: return "the draws' layout, tables and constant buffers bound in one command after a pass, not in nine (port 1659)";
  case 1157: return "the command stage sleeps at once where the last gaps were all long, without looks (port 1658)";
  case 1156: return "a kick's few KB of upload memory cleaned where they are written, the cleaner thread not woken (port 1657)";
  case 1155: return "the vertex streams a draw binds in the draw's own command, by their addresses (port 1656)";
  case 1154: return "the stage goes from one command that names an object to the next (port 1655)";
  case 1153: return "a draw counted into its run without waiting for the stores before it (port 1654)";
  case 1152: return "a draw's constants in one command a buffer, swapped on the stage's own memory (port 1653)";
  case 654: return "the reset guard's lists: the page in front asked for only where it can matter (renut_reset_guard_list_front)";
  case 655: return "the reset guard's objects asked for over all its pages, into the L2 (renut_reset_guard_ahead)";
  case 690: return "the reset guard's objects looked at by the memory helper before the game's thread comes (renut_reset_guard_helper)";
  case 691: return "the reset guard's own words asked for: its addresses, the next plan, the cards (renut_reset_guard_ask_own)";
  case 656: return "the reset guard watches pages written all the time at every eighth run (renut_reset_guard_patience)";
  case 657: return "the render thread asks for its code, switches and stack after a long wait (renut_cold_start_us)";
  case 658: return "the records of a frame's draws asked for ahead in the last frame's order (renut_frame_objects_ahead)";
  case 659: return "the command stage asks for its own lines after a long wait, and for a frame's targets ahead (renut_stage_cold_start, "
                   "renut_stage_objects_ahead)";
  case 665: return "tiled caching in passes with depth (renut_deko3d_tiled_passes)";
  case 664: return "a multisampled target's clears held until it is used, dropped when another covers them (renut_deko3d_sunk_clears)";
  // Host code speed round (2026-12-27), S1: the draw on the render thread (render/draw.cpp).
  case 1100: return "a draw that is the draw before's but for its geometry and constants takes a short way (renut_steady_draw, port 1600)";
  case 1101: return "FastDrawLocked made for the usual switches (port 1601)";
  case 1102: return "a steady draw does not ask whether the frame is long enough to be split (port 1602)";
  case 1103: return "a changed draw keeps its viewport, shaders' answers, bools and the targets' part of its state's number (port 1603)";
  case 1104: return "a composite, the shader before it and a final copy drawn the fast way (renut_fast_composite, port 1605)";
  case 1105: return "a draw that changed only its textures, geometry and constants takes the short way too (renut_steady_textures, port 1606)";
  case 1106: return "a draw with vertices of its own (Draw*UP, Begin*Vertices) takes the short way too (renut_steady_up, port 1607)";
  case 1108: return "the corners of a covering pass kept with what its position program read (port 1740)";
  case 1107: return "a draw with other shaders asks for its records, spec answers and pipeline at once (port 1609)";
  case 1109: return "a draw with other shaders asks for two lines of each record and none of its cache entries (port 1741)";
  case 1250: return "what a draw notes of its targets from the pipeline key's notes (port 1742)";
  case 1251: return "a draw with another pipeline does not ask for the pipeline's lines where the stage plays the list (port 1743)";
  case 1021: return "a multisampled target's depth resolve drawn at its first read, never when nothing reads it (renut_depth_resolve_late)";
  case 861: return "every tiled target's strips joined, not every second one's (renut_resolve_strips_whole, port 1061)";
  case 878: return "resolves into a texture's lower levels in textures of their own (renut_resolve_level_textures, port 1078)";
  case 1010: return "a repeated depth clear sent when it gives the target its Zcull data back (renut_clear_repeat_keeps_zcull)";
  case 1011: return "a cleared depth target cleared again when its pass binds it (renut_zcull_clear_at_bind, port 1256)";
  case 1012: return "the ring's look-ahead asks for the lines a narrowed capture holds (renut_ring_narrow_lines)";
  // Host code round 2, the drawing thread's half of a draw (ports 1630 to 1639).
  case 1130: return "the usual draws in one ring of bytes, not in pooled captures (renut_draw_stream)";
  case 1131: return "the Begin*Vertices draws' images in a ring, not in pooled captures (renut_image_stream)";
  case 1210: return "Begin*Vertices draws of one state, one after the other, as one draw (renut_merge_immediate_draws, port 1760)";
  case 1133: return "the draw stream's shadow noted by place, one look a draw (port 1633)";
  case 1134: return "BeginVertices from its words by one look; the next draw's lines made ready behind the push (port 1636)";
  case 1270: return "the drawing thread's switches read again at a frame's end only when one can have changed (renut_switches_kept, port 1840)";
  case 1271: return "a plain draw asks for the draw stream's line at its start (port 1841)";
  case 1284: return "renut_direct: rows of renut_direct_batch draws (128); the off half: of 32 (port 1875)";
  case 1283: return "renut_direct: a Begin*Vertices image is copied with its lines and the device's asked for ahead (renut_direct_image_lines, port 1874)";
  case 1282: return "renut_direct: a held draw's record lines asked for where it is begun and where it is run (renut_direct_held_lines, port 1872)";
  case 1281: return "renut_direct: a held plain draw takes the drawing side's lock and the turn in one exchange and goes into the list in line (renut_direct_one_word, port 1871)";
  case 1280: return "renut_direct: the lines of held draws' records and of images are not zeroed ahead, being this core's from the row before (renut_direct_warm_rows, port 1870)";
  case 1272: return "a plain draw asks for the shadow's lines of its constant groups as soon as it knows them (port 1841)";
  case 1138: return "a Begin*Vertices draw's image takes over its ring lines without reading them from memory (port 1639)";
  case 1139: return "a resolve's and a clear's record lines asked for at the call's start (port 1639)";
  case 1137: return "the draw stream's next lines made ready where a draw begins, not behind its push (port 1639)";
  // The Direct3D calls without a render thread (renut_direct, ports 1831 to 1839).
  case 1260: return "with renut_direct the setters ask for what the draw will look up, a draw for its mesh object (renut_direct_ask_ahead, port 1831)";
  case 1261: return "a mesh proven unwritten by two ranges of pages, its index buffer's apart (renut_mesh_two_pages, port 1832)";
  case 1350: return "the frame's own waits at a higher priority (renut_wake_priority; where that is 0, the default, this target does nothing; port 2045)";
  case 1351: return "vrsqrtefp with one Newton step, not two (RENUT_RSQRT_ONE_STEP, port 2044; needs a build with RENUT_RSQRT_AB, otherwise this target does nothing)";
  case 1318: return "TAA of a scene laid over another only in the tiles it has drawn in (renut_taa_over_tiles, port 1971)";
  case 1319: return "TAA: the motion vectors' target cleared for a scene laid over another only where that scene is (renut_own_motion_clear_part, port 1973)";
  case 1326: return "TAA: a draw over the game's counts in the stencil made beside them (renut_taa_marks_over, port 1998)";
  case 1330: return "FSR 3.1's sharpening in 16-bit numbers (renut_fsr3_sharpen_half, port 1989)";
  case 1331: return "FSR 3.1's change of light in 16-bit numbers, from logarithms its first pass writes (renut_fsr3_change_half, port 1990)";
  case 1332: return "FSR 3.1's state pass: the nine colours' range in 16-bit numbers (renut_fsr3_state_half, port 1991)";
  case 1333: return "FSR 3.1 in 16-bit numbers: ports 1989 to 1991 together (renut_fsr3_sharpen_half, _change_half, _state_half)";
  case 1325: return "TAA: no marks of 0 before the first thing that moves (renut_taa_marks_from, port 1995)";
  case 1324: return "TAA: one mark for the things that move together (renut_taa_marks_together, port 1978)";
  case 1323: return "TAA: the things' marks beside the game's own counts in the stencil (renut_taa_marks_shadows, port 1978)";
  case 1322: return "TAA: the scene's picture drawn beside the history, not copied out of it (renut_taa_no_copy, port 1977)";
  case 1321: return "TAA: things that move by themselves marked in the stencil by their own draws, not drawn once more for their motion (renut_taa_marks, port 1976)";
  case 1320: return "state objects for draws with a user clip plane and shaders that sample volume textures (renut_state_clip_volume, port 1930)";
  case 1295: return "Begin*Vertices draws join by the marks before a frame's first plain draw too, with the device's own declaration, while a callback waits (renut_join_marks_kept, port 1891)";
  case 1297: return "the draw behind one of the full path asks for its viewport's number again, so that those behind it have state objects (renut_viewport_number_again, port 1893; at a height below the display's)";
  case 1298: return "the draw behind an upscale, SMAA or FXAA, or a final copy behind them, takes the fast path (renut_fast_after_hook, port 1894; at the display's height without SMAA or FXAA it does nothing)";
  case 1294: return "the passes of a game's effects whose shader mixes or blurs textures by their state's object too, and the composites in front of an upscale's, SMAA's or FXAA's passes (renut_state_pass_shaders, port 1896: best a level; renut_state_before_hook, port 1897: below the display's height)";
  case 1299: return "a state whose slot of spec answers is another state's keeps its own beside it, and the state objects with them (renut_spec_places, port 1895; shows only in runs where two states share a slot)";
  case 1296: return "the first draw behind a pass (tiles, a clear, a resolve, a composite, a new list, other targets) by its state's object too (renut_state_passes, port 1892)";
  case 1136: return "the draws' and the images' rings begin a new lap as soon as the last one is read, not when they are full (port 1633)";
  case 1135: return "Begin*Vertices draws join the one that waits by the marks since its image, not by a whole compare (renut_join_by_marks, port 1638)";
  // LSFG GPU round (2026-12-17; backend/lsfg_present.cpp, whose "[lsfg A/B]" lines carry LSFG's own GPU time).
  case 640: return "LSFG's dispatches in waves (renut_lsfg_waves)";
  case 641: return "LSFG's last pass straight into the display image (renut_lsfg_direct_out)";
  case 642: return "LSFG's real frame shown from the history image (renut_lsfg_real_from_history)";
  case 649: return "LSFG's generated frame scaled by the present thread's blit (renut_lsfg_scale_at_present)";
  case 650: return "LSFG's picture drawn straight into the history image (renut_lsfg_draw_into_history)";
  case 652: return "LSFG's picture drawn into a kept target the real frame is shown from (renut_lsfg_draw_into_slot)";
  case 653: return "LSFG's same-format copies through the 2D engine's blit (renut_lsfg_blit_copies)";
  // The sound's (host code round 2, 2026-12-27; rex_sound_ab_off_): 1180 to 1189.
  case 1180: return "the sound output: a frame's lines asked for ahead (port 1680)";
  case 1181: return "the sound output: one client's frames folded straight to 16-bit samples (port 1680)";
  case 1182: return "the sound output: silent channel pairs seen when the frame comes in, not stored, not read (port 1680)";
  case 1183: return "the sound output: its own wait on the service's event, all played buffers in one request (audio_switch_short_output)";
  case 1184: return "the sound's Opus packets decoded by celt_short.cpp in place of the library (audio_opus_short_decode)";
  case 660: return "the run-ahead helper's asks (memory_runahead, T14)";
  case 661: return "the SDK library natives ported from PGR4 (katamari_sdk_natives_off)";
  case 662: return "the hand natives' 16-byte moves through NEON (T4; the off half: the memcpy form)";
  case 643: return "the draw after a composite whose hook had nothing to do on the fast path (renut_fast_after_composite)";
  case 1023: return "a frame's shaders found in the order of the frame before, not in the large memo (renut_shader_order)";
  case 1026: return "Katamari's transform chain in one straight line a path (port 1861)";
  case 1140: return "a shader's record, its last bind and its constants' entry asked of the record itself (renut_shader_record_look)";
  case 1144: return "the setters' header list: a jump is believed when the next call follows it (port 1725; still frames show nothing)";
  case 1143: return "AddRef and Release count before they look at their list (port 1724)";
  case 1142: return "the code of the drawing thread's seldom calls asked for some calls ahead (renut_code_ahead, port 1720)";
  case 1141: return "the header lists' place stays at a call the frame before did not have, and is looked for further on (port 1643)";
  case 645: return "the index buffer's header asked for when the draw's delta brings another one (renut_index_header_early)";
  case 663: return "the usual draws' short way from the hook to the render thread's draw (ports 1412, 1416, 1419; in force since 1568)";
  case 669: return "the state setters' short way for the drawing device (ports 1401 to 1405, 1409; in force since 1569)";
  case 630: return "the stencil half of a depth target's clear held until a draw tests the stencil (renut_deko3d_sunk_stencil; in a "
                   "RENUT_PREFETCH_AB build a group of the prefetch rules)";
  case 631: return "a multisampled depth resolve into the float target alone (renut_depth_resolve_ms_one_target; in a "
                   "RENUT_PREFETCH_AB build a group of the prefetch rules)";
  case 632: return "diagnostic, other pixels: depth-writing draws without their alpha blending (renut_diag_opaque_blend_off; the off half: "
                   "blended as the game asks)";
  case 633: return "textures resolved from the same picture share its image (renut_handover_share; in a RENUT_PREFETCH_AB build a "
                   "group of the prefetch rules)";
  case 634: return "a full-screen copy that would change no texel exchanges the images instead (renut_copy_shared_image; in a "
                   "RENUT_PREFETCH_AB build a group of the prefetch rules)";
  case 635: return "a pass of several quads, or with a stencil test that always passes, proven to cover its target (renut_handover_cover_quads; "
                   "in a RENUT_PREFETCH_AB build a group of the prefetch rules)";
  case 636: return "a depth of field's blurs drawn only where its mix looks at them (renut_unseen_passes; in a RENUT_PREFETCH_AB build "
                   "a group of the prefetch rules)";
  case 671: return "the pass whose picture is presented drawn straight into the display's image (renut_draw_into_swap_image)";
  case 672: return "an alpha test proven to drop nothing left out of the pipeline (renut_alpha_proof)";
  case 673: return "a pass's textures its colour cannot depend on not bound (renut_unread_textures)";
  case 676: return "the memory helpers asleep while every game thread that posts is in a wait (memory_helpers_rest_us)";
  case 677: return "the memory helpers standing still while the game has time to spare (memory_helpers_busy_pct; 0: this target does nothing)";
  case 678: return "the trail helper following and asking in turns, no branch on which entry asks (memory_trail_step)";
  case 679: return "the trail helper back sooner after a look that found visits (memory_trail_quick_us; 0: this target does nothing)";
  case 688: return "the trail loads on trial asked for, those with a `trail 1` rule (none: this target does nothing)";
  case 689: return "the trail asks further ahead on a faster core (memory_trail_ahead_by_clock; at 1020 MHz and below this target does nothing)";
  case 1300: return "above its limit the trail's helper leaves the threads alone it asks nothing for (memory_trail_held_rest; where the limit is not reached this target does nothing)";
  case 1301: return "the trail asks at another place only once its thread has been there for a while, and once for each piece (memory_trail_once)";
  case 670: return "a single-sampled colour target's whole clear left out when the next draw covers it (renut_covered_clears)";
  // Host code round 2 (2026-12-27), a draw's data on the render thread (render/draw.cpp; the off halves: the code before).
  case 1110: return "a page range's cards by its groups' bytes first, in a short way (port 1610)";
  case 1111: return "a whole-buffer draw's geometry from its mesh object in a short way, its parts' pages proven together (port 1611)";
  case 1112: return "a fast draw's textures from the memo in a short way (port 1612)";
  case 1113: return "a texture answer's epoch by the buckets raised lately, before their counts (port 1613; with target 1112's way)";
  case 1114: return "a fast draw's float constants, both stages in a short way (port 1614)";
  case 1115: return "a mesh object's streams bound in a short way (port 1615)";
  case 1116: return "the shared constants' marked lines pushed in a short way (port 1616)";
  case 1117: return "the replaced ranges looked for with the idle ones, every 60th frame, while the stream cache is half empty (port 1618)";
  case 1118: return "an immediate draw's vertex stream in a short way (port 1619)";
  case 1119: return "all of ports 1610 to 1619 together (targets 1110 to 1118)";
  case 1120: return "a kept surface stays when a target's image is exchanged or the redirect to the UI target ends (port 1620)";
  case 1121: return "a clear goes its usual way, what it meets beside its target kept (port 1621)";
  case 1122: return "a hand-over before a bind for the one texture that waits goes a short way (port 1622)";
  case 1123: return "the kept surfaces outlast a change of the tiles' extent (port 1620, second part)";
  case 1124: return "a resolve's destination is the one the same resolve found last (port 1624)";
  case 1126: return "a resolve without rare keys goes its usual instance (port 1626)";
  case 1129: return "a usual resolve is left in its target's image at once (port 1629)";
  case 1127: return "a bind's framebuffer from its own line (port 1627)";
  case 1220: return "a draw whose state was met before takes the state's object (renut_state_objects)";
  case 1289: return "the next draw's state object asked for a draw ahead, its parts before its name is compared (renut_state_ask_ahead, port 1881)";
  case 1288: return "the constants of draws without a chain, behind another's or of a recording the short way (renut_floats_any_draw, port 1880)";
  case 1287: return "a texture slot without a kept answer bound from the short way (renut_fill_binds_short, port 1879)";
  case 1286: return "the kept spec answers compared by the scalars' number and the sizes' bits (renut_spec_short_compare, port 1878)";
  case 1285: return "the kept spec answers outlive another size of a texture slot (renut_spec_sizes_kept, port 1877)";
  case 1221: return "with renut_direct a mesh object found asks for the one that came behind it the last time (renut_direct_ask_next, port 1804)";
  case 1222: return "with renut_direct a setter that brings a texture asks for the record of the one two before it (renut_direct_ask_next, port 1804)";
  case 1160: return "the textures the draws sampled noted on a list of image ids, not in the textures (renut_stage_sample_list)";
  case 1161: return "the command words of draws, buffers, textures, constants and scissors written in place (renut_stage_own_words)";
  case 1162: return "a pipeline bound by copying the command words kept for its shaders and states (renut_stage_state_words)";
  case 1163: return "a draw like the one before it not prepared again (renut_stage_settled_draws)";
  case 1164: return "the cache lines that constants fill in command memory not read from memory first (renut_stage_empty_lines)";
  case 637: case 638: case 639:
    return "a group of the prefetch rules (app/src/cpu/hot/prefetch_ab.txt, a RENUT_PREFETCH_AB build; port 798)";
  case 623: case 624: case 625: case 626: case 627: case 628: case 629:
    return "new prefetch rules against the ones they take the place of (app/src/cpu/hot/prefetch_ab.txt, groups 11 to 17, a RENUT_PREFETCH_AB build; port 1520)";
  default: {
    // sasrt-nx (2026-11-08): the GPU round's items (sasrt_gpu_round.h: 90 and up).
    const char *name = sasrt::gpu_round::AbName(target);
    return name ? name : "none";
  }
  }
}

// The A/B target whose part is in its "off" half now (0: none). The per-draw keys (3-5) read it on every use.

bool g_precise_barriers_on = false;  // banjo_renut_precise_barriers as configured (BeforeDeviceCreated)

}  // namespace

namespace {

// banjo-nx (2026-10-20, banjo_renut_ab_targets): the list, read once (numbers 1-31).
// banjo-nx (2026-11-20): filled under std::call_once, so this file can be built with -fno-threadsafe-statics (its
// other function statics are plain values from keys); the list and the flag are constant-initialised.
// Port 1446 (host code round, 2026-12-27): every caller holds g_stats.mutex, so a plain flag says the list is made (libstdc++'s
// call_once goes through pthread_once at every call, twice a frame here); the reading of the key out of line.
[[gnu::cold, gnu::noinline]] void ReadAbTargets(std::vector<int> &list) {
  {
    std::vector<int> v;
    const std::string s = REXCVAR_GET(banjo_renut_ab_targets);
    int n = 0;
    bool digit = false;
    for (const char c : s + ",") {
      if (c >= '0' && c <= '9') {
        n = n > kAbLast ? n : n * 10 + (c - '0');  // (port 1553: past the last one it stays there)
        digit = true;
      } else {
        if (digit && n > 0 && n <= kAbLast)
          v.push_back(n);
        else if (digit && n > kAbLast)
          REXLOG_WARN("[renut] banjo_renut_ab_targets: a target past the last one ({}) is left out", kAbLast);
        n = 0;
        digit = false;
      }
    }
    list = std::move(v);
  }
}
const std::vector<int> &AbTargets() {
  static constinit std::vector<int> list;
  static constinit bool made = false;
  if (!made) [[unlikely]] {
    ReadAbTargets(list);
    made = true;
  }
  return list;
}
// Port 1553: a listed target's halves so far (requires g_stats.mutex; good until the next call).
[[gnu::cold, gnu::noinline]] std::array<Stats::Half, 2> &AbHalvesLocked(int target) {
  const std::vector<int> &list = AbTargets();
  const size_t place = size_t(std::find(list.begin(), list.end(), target) - list.begin());  // (one listed twice: its first place)
  if (g_stats.by_place.size() <= place)
    g_stats.by_place.resize(place + 1);
  return g_stats.by_place[place];
}
// The target the A/B switches now (requires g_stats.mutex).
REXCVAR_DEFINE_BOOL(renut_ab_balance, true, "Renut/Diagnostics",
                    "The in-run A/B: every other pair runs its off half first, and the targets' order turns by one "
                    "each round, so no place in the cycle favours a target or a half. false: on then off, the same "
                    "order every round, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1590 (memory round 3, 2026-12-27; Katamari's hub, HC15, run C57_AB7): the 10 s report was written wherever it fell due, in the
// middle of a half: 150 to 200 ms of the game thread under this file's mutex with the log on the SD card (log_file_writer off), which the
// render thread waited for and which counted as its work: +0.8 ms a frame in that half, eight frames lost.
REXCVAR_DEFINE_BOOL(renut_ab_reports_apart, true, "Renut/Diagnostics",
                    "The in-run A/B: the 10 s report is written between two pairs only (the first pair's end after it is due), and the "
                    "quarter of a second after it and after each change of halves counts to no half. false: the report wherever it falls due, "
                    "every frame counted, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr std::chrono::milliseconds kAbSettle{250};
bool AbReportsApart() {
  static const bool on = REXCVAR_GET(renut_ab_reports_apart);
  return on;
}
// tabletennis-nx (2026-12-29): halves of some frames. In seconds the scene changes between two halves: the renderer's time a draw differs by 4 % from
// one 10 s to the next here, and a cut of 0.3 % is not seen in a run. Halves some frames long draw nearly the same.
REXCVAR_DEFINE_INT32(tt_ab_frames, 0, "Tabletennis",
                     "The in-run A/B (banjo_renut_ab_target, _targets): a half is this many frames, and two after each change count to none (with renut_ab_reports_apart). "
                     "For keys that change nothing a later frame depends on. 0: banjo_renut_ab_s seconds")
    .range(0, 600)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr uint32_t kAbSettleFrames = 2;
uint32_t AbFrames() {
  static const uint32_t frames = uint32_t(REXCVAR_GET(tt_ab_frames));
  return frames;
}
bool AbBalanceOn() {
  static const bool on = REXCVAR_GET(renut_ab_balance);
  return on;
}
int AbTargetLocked() {
  const std::vector<int> &list = AbTargets();
  if (list.empty())
    return REXCVAR_GET(banjo_renut_ab_target);
  const size_t n = list.size();
  return list[(g_stats.cycle + (AbBalanceOn() ? g_stats.cycle / n : 0u)) % n];  // pgr4-nx: turned each round
}
// pgr4-nx (2026-12-09, renut_ab_balance): 1 while the part is on (the half running, and the pair's order).
inline int OnHalfLocked() { return (g_stats.half == 1) != g_stats.flip ? 1 : 0; }
// Port 1696 (host code round, 2026-12-27): the frame's three calls below (the game's, the render thread's, the GPU's) add up what the 10 s
// report and the in-run A/B alone read, each under the lock. With neither they are one test: no part of g_stats is touched, and the
// first frame after one of the two begins starts the sums afresh (g_stats.start). Any thread.
static constinit std::atomic<bool> g_stats_idle{false};
[[gnu::cold, gnu::noinline]] static bool StatsNotReadSlow() {
  std::lock_guard lock(g_stats.mutex);  // (AbTargets asks for it)
  if (!AbTargets().empty() || REXCVAR_GET(banjo_renut_ab_target) != 0) {
    g_stats_idle.store(false, std::memory_order_relaxed);
    return false;
  }
  if (!g_stats_idle.exchange(true, std::memory_order_relaxed)) {
    g_stats.start = {};
    g_stats.total = {};
    g_stats.halves[0] = g_stats.halves[1] = {};
  }
  return true;
}
static inline bool StatsNotRead() {
  if (rex::syscount::ReportIsWritten()) [[likely]]
    return false;
  if (g_stats_idle.load(std::memory_order_relaxed) && REXCVAR_GET(banjo_renut_ab_target) == 0) [[likely]]
    return true;
  return StatsNotReadSlow();
}

// Render thread: the part as the half says. (Port 1446: a half's change, not a frame's work: out of StatsRenderThreadFrame.)
[[gnu::cold, gnu::noinline]] void AbApply(int target, bool on) {
#if !defined(SSASR_NO_AB)
  g_ab_off.store(on ? 0 : target, std::memory_order_relaxed);
  g_ab_off_plain = on ? 0 : target;  // banjo-nx (2026-11-20, batch #3)
  rex_pf_ab_off_ = on ? 0 : target >= 630 && target <= 639 ? target - 629 : target >= 623 && target <= 629 ? target - 612 : 0;  // ports 798 and 1520: a prefetch rule group
#if defined(__SWITCH__)
  rex_sound_ab_off_ = !on && target >= 1180 && target <= 1189 ? target - 1179 : 0;  // ports 1680 to 1689
#endif
  rex_runahead_ab_off_ = on ? 0 : target == 660 ? 1 : target == 614 ? 2 : target == 615 ? 3 : target == 676 ? 4 : target == 677 ? 5 : target == 678 ? 6 : target == 679 ? 7 : target == 688 ? 8 : target == 689 ? 9 : target >= 1300 && target <= 1304 ? target - 1290 : 0;  // T14: the run-ahead helper's asks (614: port 1510, the stride rules alone; 676: port 1733; 677: port 1846; 678: port 1847; 679: port 1849; 688: port 1850; 689: port 1851; 1300 to 1304: ports 1900 to 1909)
#else
  (void)target;
  (void)on;
#endif
  // banjo-nx (2026-11-20): the GPU round's On answers follow the half (before ApplyPlume, which asks them)
  if (sasrt::gpu_round::g_latched_ready.load(std::memory_order_acquire))
    sasrt::gpu_round::RefreshEffective();
  sasrt::gpu_round::ApplyPlume();  // sasrt-nx (2026-11-08): the GPU round's plume items follow the half
  ResetDrawSwitches();  // pgr4-nx (A/B 544): every switch asked again in this half
#if REX_PLATFORM_SWITCH
  if (target == 1190 && RexLibraryCallsWaits)  // port 1699 (null in a build without REXGLUE_SWITCH_LIBRARY_CALLS)
    RexLibraryCallsWaits(on);
#endif
  if (target == 1027)  // port 1863
    renut::cast_sites::Apply(on);
  if (target == 26)  // banjo-nx (2026-10-26): read by every setter, so a plain flag (d3d_native.h)
    renut::gpu::native::g_touch_compare = on && REXCVAR_GET(banjo_renut_touch_compare);
  if (target == 27)
    renut::gpu::native::g_tags_apart = on && REXCVAR_GET(banjo_renut_tags_apart);
  renut::gpu::native::SyncSetterHot();  // pgr4-nx (2026-12-11, A/B 610): the setter line's copies
  renut::gpu::SyncShaderLook();  // port 1640 (A/B 1140)
#if defined(PLUME_DEKO3D)
  {  // Port 1169 (da2-nx through clos2-nx, jetstrike94, 2026-12-26): plume's ablation bits (measurements: A/B 434-449, 452,
     // pgr3_diag_ablate and pgr3_gpu_diag_nofill 2 / 3 while an A/B runs) at every half. draw.cpp sets the same bits, but only
     // in the post hand-over, which a game whose passes it does not prove never enters: there they did nothing.
    static const int nofill = REXCVAR_QUERY(int32_t, pgr3_gpu_diag_nofill);  // by name: draw.cpp's, in its unnamed namespace
    static const uint32_t always = uint32_t(REXCVAR_QUERY(int32_t, pgr3_diag_ablate));
    const int off = on ? 0 : target;
    uint32_t bits = always;
    if ((off >= 434 && off <= 440) || (off >= 442 && off <= 449))
      bits |= 1u << (off - 434);
    if (off == 452)
      bits |= 0x20000u;
    if (nofill == 3 || (nofill == 2 && off == 432))
      bits |= 0x10000u;  // one triangle a draw
    if (bits != plume::g_deko3dAblate)
      plume::g_deko3dAblate = bits;
  }
  if (target == 39)  // banjo-nx (2026-10-27): plume's flag
    plume::Deko3DSetTextureSkip(on && REXCVAR_GET(banjo_deko3d_texture_skip));
  if (target == 68)  // banjo-nx (2026-10-28): plume's flag
    plume::Deko3DSetProvisionalCount(on && REXCVAR_GET(banjo_deko3d_provisional_count));
#endif
  if (target == 1) {
    plume::SetVulkanPreciseBarriers(on && g_precise_barriers_on);
  } else if (target == 2) {
#if REX_PLATFORM_SWITCH
    const int32_t core = REXCVAR_GET(banjo_ring_core);
    if (core >= 0)
      (void)(on ? RexSwitchPinCurrentThreadToCore(int(core)) : RexSwitchUnpinCurrentThread(-1));
#endif
  }
}

}  // namespace
// 2026-10-20: CountReplayedDraws' count (the render thread's). pgr4-nx (2026-12-09): out of the anonymous namespace, for that one
// inline (banjo_renut_tuning.h).
std::atomic<uint64_t> g_draws_replayed;

std::atomic<uint64_t> g_last_report_us{0};  // blur-nx (2026-11-17, audit #31): StatsGameFrame's report, its last time

}  // namespace banjo::renut_gpu
// blur-nx (2026-11-17, the Renut audit's #17-#22 and #30): gpu/stage_census.h.
REXCVAR_DEFINE_BOOL(blur_renut_diag_stage_census, false, "Banjo/Diagnostics",
                    "blur-nx (the Renut audit's census): the time the renderer spends in its stages (FastDrawLocked, "
                    "DrawStateLocked, FillTextures, the constants, targets, pipeline, streams, uploads, resolves' "
                    "setup, render-thread items, NewOp, BeginCommandBuffer's fence) in the 10 s report. Two clock reads "
                    "and two atomics a stage when on")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace renut::gpu::census {
Acc g_acc[kStageCount];
std::atomic<int> g_on{-1};
bool OnSlow() {
  const bool on = REXCVAR_GET(blur_renut_diag_stage_census);
  g_on.store(on ? 1 : 0, std::memory_order_relaxed);
  return on;
}
[[gnu::cold]] std::string Report(double seconds) {
  if (!On() || seconds <= 0.0)
    return {};
  static constexpr const char *kNames[kStageCount] = {
      "FastDrawLocked", "DrawStateLocked", "FillTextures", "constants", "BindTargets", "setPipeline", "BindStreams",
      "WholeGeometryTry", "host draw", "CardsProve", "Upload", "RefreshBindingLocked", "ResolveTargetsLocked",
      "render items", "NewOp", "BeginCommandBuffer fence"};
#if defined(__SWITCH__)
  const double tick_ms = 1000.0 / double(armGetSystemTickFreq());
#else
  const double tick_ms = 1000.0 * double(std::chrono::steady_clock::period::num) /
                         double(std::chrono::steady_clock::period::den);
#endif
  std::string line = "stages (blur_renut_diag_stage_census), ms a second and calls a second:";
  for (uint32_t i = 0; i < kStageCount; ++i) {
    const uint64_t ticks = g_acc[i].ticks.exchange(0, std::memory_order_relaxed);
    const uint64_t n = g_acc[i].n.exchange(0, std::memory_order_relaxed);
    if (!n)
      continue;
    line += fmt::format(" {} {:.2f} ms/s ({:.0f}/s, {:.2f} us each);", kNames[i], double(ticks) * tick_ms / seconds,
                        double(n) / seconds, double(ticks) * tick_ms * 1000.0 / double(n));
  }
  return line;
}
}  // namespace renut::gpu::census
namespace renut::gpu {
bool S4CaptureFrameBoundaryLocked();  // S4ep2-XBLA-nx (s4ep2_frame_capture): render/draw.cpp
}  // namespace renut::gpu
namespace banjo::renut_gpu {

static void WriteStatsReportLocked(std::chrono::steady_clock::time_point now, double since, int target);
// Port 1590: a half begins now: what the threads have used so far is not its.
[[gnu::cold, gnu::noinline]] static void BeginHalfLocked(std::chrono::steady_clock::time_point now) {
  g_stats.settling = g_stats.settle_long = false;
  g_stats.half_start = now;
  g_stats.half_frames = 0;
  g_stats.cpu_mark = uint64_t(ProcessCpuMs() * 19200.0);
  g_stats.main_mark = MainThreadTicks();
  g_stats.stage_mark = StageThreadTicks();
  g_stats.first_mark = FirstThreadTicks();
}
void StatsGameFrame(std::chrono::steady_clock::time_point now) {
  if (StatsNotRead())  // port 1696
    return;
  std::lock_guard lock(g_stats.mutex);
  if (g_stats.start == std::chrono::steady_clock::time_point{}) {
    g_stats.start = g_stats.last_report = g_stats.half_start = g_stats.last_frame = now;
    g_stats.settling = AbTargetLocked() && AbReportsApart();  // port 1590: the first half has its marks too
    g_stats.settle_end = now + kAbSettle;
    return;
  }
  ++g_stats.total.game_frames;
  if (g_stats.settling) [[unlikely]] {  // port 1590: an A/B run, after a change of halves
    g_stats.last_frame = now;
    if (AbFrames() && !g_stats.settle_long ? ++g_stats.half_frames >= kAbSettleFrames : now >= g_stats.settle_end)
      BeginHalfLocked(now);
    return;
  }
  ++g_stats.halves[OnHalfLocked()].game_frames;
  // Each frame's time goes to the half it ran in, so a half still running at a report counts what it has so far.
  g_stats.halves[OnHalfLocked()].seconds += std::chrono::duration<double>(now - g_stats.last_frame).count();
  g_stats.last_frame = now;
  int target = AbTargetLocked();
  const bool apart = target && AbReportsApart();  // port 1590
  bool pair_ended = false;
  ++g_stats.half_frames;
  if (target && (AbFrames() ? g_stats.half_frames >= AbFrames()
                            : std::chrono::duration<double>(now - g_stats.half_start).count() >= double(REXCVAR_GET(banjo_renut_ab_s)))) {
    // banjo-nx (2026-10-28): the ending half's CPU time (the first half's mark is taken at its first switch: none).
    const double cpu = ProcessCpuMs();
    if (g_stats.cpu_mark && cpu * 19200.0 > double(g_stats.cpu_mark))
      g_stats.halves[OnHalfLocked()].cpu_ms += cpu - double(g_stats.cpu_mark) / 19200.0;
    g_stats.cpu_mark = uint64_t(cpu * 19200.0);
    const uint64_t main = MainThreadTicks();  // pgr4-nx (2026-12-10)
    if (g_stats.main_mark && main > g_stats.main_mark)
      g_stats.halves[OnHalfLocked()].main_ms += double(main - g_stats.main_mark) / 19200.0;
    g_stats.main_mark = main;
    const uint64_t stage = StageThreadTicks();  // pgr4-nx (2026-12-10)
    if (g_stats.stage_mark && stage > g_stats.stage_mark)
      g_stats.halves[OnHalfLocked()].stage_ms += double(stage - g_stats.stage_mark) / 19200.0;
    g_stats.stage_mark = stage;
    const uint64_t first = FirstThreadTicks();  // port 1593
    if (g_stats.first_mark && first > g_stats.first_mark)
      g_stats.halves[OnHalfLocked()].first_ms += double(first - g_stats.first_mark) / 19200.0;
    g_stats.first_mark = first;
    g_stats.half ^= 1;
    g_stats.half_start = now;
    g_stats.half_frames = 0;
    pair_ended = g_stats.half == 1;
    if (apart) {
      g_stats.settling = true;
      g_stats.settle_end = now + kAbSettle;
    }
    // banjo-nx (2026-10-20, banjo_renut_ab_targets): after a target's off half (on, then off), the next target, on.
    if (!AbTargets().empty() && g_stats.half == 1) {
      for (int h = 0; h < 2; ++h) {
        Stats::Half &to = AbHalvesLocked(target)[size_t(h)];
        const Stats::Half &from = g_stats.halves[h];
        to.game_frames += from.game_frames;
        to.render_frames += from.render_frames;
        to.gpu_frames += from.gpu_frames;
        to.render_ms += from.render_ms;
        to.gpu_ms += from.gpu_ms;
        to.seconds += from.seconds;
        to.cpu_ms += from.cpu_ms;
        to.main_ms += from.main_ms;  // pgr4-nx (2026-12-10)
        to.stage_ms += from.stage_ms;
        to.draws += from.draws;  // sasrt-nx (2026-11-09; port 54)
        to.middle_ms += TakeMiddleBusyLocked(h) * double(from.render_frames);  // port 1590
        to.render_cpu_ms += from.render_cpu_ms;
        to.first_ms += from.first_ms;  // port 1593
        g_stats.halves[h] = {};
      }
      ++g_stats.cycle;
      g_stats.flip = AbBalanceOn() && (g_stats.cycle & 1u);  // pgr4-nx: every other pair off first
      target = AbTargetLocked();
    }
  }
  const double since = std::chrono::duration<double>(now - g_stats.last_report).count();
  static const double report_seconds = [] {  // port 681; port 744: 0, none
    const int s = REXCVAR_GET(prototype_report_seconds);
    return s <= 0 ? 0.0 : double(std::clamp(s, 10, 600));
  }();
  if (report_seconds <= 0.0 || since < report_seconds) [[likely]]
    return;
  if (apart && !pair_ended)  // port 1590: at the pair's end
    return;
  WriteStatsReportLocked(now, since, target);
  if (apart) {
    g_stats.settle_end = std::chrono::steady_clock::now() + kAbSettle;
    g_stats.settle_long = true;
  }
}

// One half as the "[renut A/B]" lines say it. (Port 1590: three decimals, a change of 0.005 ms was lost in two; the middle frame and the
// CPU time of the render thread. The places the tools read, tools/ab_halves.py and others, are as before.)
[[gnu::cold, gnu::noinline]] static std::string HalfLine(const Stats::Half &h) {
  std::string out = fmt::format("{:.2f} fps, render thread {:.3f} ms a frame, GPU {:.3f} ms a frame ({:.0f} s)",
                                h.seconds > 0.0 ? double(h.game_frames) / h.seconds : 0.0,
                                h.render_frames ? h.render_ms / double(h.render_frames) : 0.0,
                                h.gpu_frames ? h.gpu_ms / double(h.gpu_frames) : 0.0, h.seconds);
  if (h.cpu_ms > 0.0 && h.game_frames)
    out += fmt::format(", CPU {:.3f} ms a frame (all threads)", h.cpu_ms / double(h.game_frames));
  if (h.main_ms > 0.0 && h.game_frames)  // pgr4-nx (2026-12-10)
    out += fmt::format(", main thread {:.3f} ms a frame (the thread that calls Swap)", h.main_ms / double(h.game_frames));
  if (h.stage_ms > 0.0 && h.game_frames)  // pgr4-nx (2026-12-10): core 3's deko3d stage
    out += fmt::format(", stage thread {:.3f} ms a frame", h.stage_ms / double(h.game_frames));
  // sasrt-nx (2026-11-09; port 54): the half's load, so halves that caught different scenes can be compared per draw
  if (h.render_frames && h.draws)
    out += fmt::format(", {:.0f} draws a frame, render thread {:.2f} us a draw", double(h.draws) / double(h.render_frames),
                       1000.0 * h.render_ms / double(h.draws));
  if (h.render_frames && h.middle_ms > 0.0)
    out += fmt::format(", render's middle frame {:.3f} ms", h.middle_ms / double(h.render_frames));
  if (h.render_frames && h.render_cpu_ms > 0.0)
    out += fmt::format(", render's own CPU {:.3f} ms a frame", h.render_cpu_ms / double(h.render_frames));
  if (h.first_ms > 0.0 && h.game_frames)  // port 1593
    out += fmt::format(", Main XThread {:.3f} ms a frame (the game's first thread)", h.first_ms / double(h.game_frames));
  return out;
}

// Port 1447 (host code round, 2026-12-27): the 10 s report, 18 KB that stood in the frame's function. Under g_stats.mutex.
[[gnu::cold, gnu::noinline]] static void WriteStatsReportLocked(std::chrono::steady_clock::time_point now, double since,
                                                                int target) {
  // blur-nx (2026-11-17, the Renut audit's #31, a census): this report is built on the game thread at its Swap (the
  // Game Master in Blur), under g_stats.mutex; how long it takes is logged at its end (the next report says the last).
  struct ReportClock {
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ~ReportClock() {
      g_last_report_us.store(uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                                          std::chrono::steady_clock::now() - start).count()),
                             std::memory_order_relaxed);
    }
  } report_clock;
  // Port 954: only the pacing lines, at warning level (renut_report_pacing_only).
  static const bool pacing_only = REXCVAR_GET(renut_report_pacing_only);
  if (pacing_only) {
    REXLOG_WARN("[renut] {}", renut::frame_stats::PacingReport());
    if (const std::string display = banjo::display_sync::Report(); !display.empty())
      REXLOG_WARN("[display] {}", display);
    g_stats.last_report = now;
    return;
  }
  if (const uint64_t us = g_last_report_us.load(std::memory_order_relaxed))
    REXLOG_INFO("[renut] the last 10 s report took {:.2f} ms on the game thread (blur-nx audit #31)", double(us) / 1000.0);
  BanjoTlbTestTick();
  // banjo-nx (2026-10-22): the native copies' report (app/src/cpu/banjo_hot_guest.cpp) comes with this one: without
  // a guard (direct dispatch) no hook calls it any more.
  banjo::hot::Report();
  const Stats::Half &t = g_stats.total;
  const uint64_t reused = g_shared_reused.exchange(0, std::memory_order_relaxed);
  const uint64_t uploaded = g_shared_uploaded.exchange(0, std::memory_order_relaxed);
  const uint64_t exact_checks = g_exact_checks.exchange(0, std::memory_order_relaxed);
  const uint64_t exact_bytes = g_exact_bytes.exchange(0, std::memory_order_relaxed);
  const uint64_t exact_stale = g_exact_stale.exchange(0, std::memory_order_relaxed);
  const uint64_t late_stale = g_late_stale.exchange(0, std::memory_order_relaxed);
  const uint64_t exact_repeat = g_exact_repeat.exchange(0, std::memory_order_relaxed);
  const uint64_t exact_repeat_bytes = g_exact_repeat_bytes.exchange(0, std::memory_order_relaxed);
  const uint64_t kicks = g_kicks.exchange(0, std::memory_order_relaxed);
  const uint64_t fence_queries = g_fence_queries.exchange(0, std::memory_order_relaxed);
  const uint64_t exact_memo = g_exact_memo.exchange(0, std::memory_order_relaxed);
  const uint64_t exact_memo_bytes = g_exact_memo_bytes.exchange(0, std::memory_order_relaxed);
  const uint64_t evicted = g_reserve_evicted.exchange(0, std::memory_order_relaxed);
  const uint64_t cache_refused = g_cache_refused.exchange(0, std::memory_order_relaxed);
  const uint64_t cache_pressure = g_cache_pressure_bytes.exchange(0, std::memory_order_relaxed);
  const uint64_t bool_draws = g_bool_draws.exchange(0, std::memory_order_relaxed);
  const uint64_t bool_generic = g_bool_generic.exchange(0, std::memory_order_relaxed);
  const uint64_t bool_built = g_bool_built.exchange(0, std::memory_order_relaxed);
  const uint64_t tess_corners = g_tess_corners.exchange(0, std::memory_order_relaxed);
  const uint64_t tess_vertices = g_tess_vertices.exchange(0, std::memory_order_relaxed);
  REXLOG_INFO("[renut] {:.1f} s: {} game frames ({:.2f} fps), render thread busy {:.2f} ms a frame ({} frames), "
              "GPU {:.2f} ms a frame ({} frames); {} draws, SharedConstants reused by {} (banjo_renut_shared_dedupe); "
              "cached streams: {} checks of {:.1f} MB ({} of them, {:.1f} MB, of a copy already checked in the frame; {} "
              "answered by the interval memo, {:.1f} MB not read again; {} kicks, {} fence queries), {} stale caught (banjo_renut_exact_streams), {} found stale late, {} copies refused at the cap, {:.1f} MB dropped for room (banjo_renut_stream_cache_pressure); {} textures released under the reserve (banjo_renut_memory_policy); specialised bools: {} "
              "draws, {} of them on the generic pipeline while theirs was built, {} pipelines built "
              "(banjo_gpu_bool_spec); tessellation: {} grid vertices for {} corners (banjo_gpu_tess_grid)",
              since, t.game_frames, double(t.game_frames) / since,
              t.render_frames ? t.render_ms / double(t.render_frames) : 0.0, t.render_frames,
              t.gpu_frames ? t.gpu_ms / double(t.gpu_frames) : 0.0, t.gpu_frames, reused + uploaded, reused,
              exact_checks, double(exact_bytes) / double(1u << 20), exact_repeat,
              double(exact_repeat_bytes) / double(1u << 20), exact_memo, double(exact_memo_bytes) / double(1u << 20),
              kicks, fence_queries, exact_stale, late_stale, cache_refused, double(cache_pressure) / double(1u << 20),
              evicted,
              bool_draws,
              bool_generic, bool_built, tess_vertices, tess_corners);
  {
    const uint64_t immediate = ::renut::gpu::g_draw_side.draws.exchange(0, std::memory_order_relaxed);
    const uint64_t replayed = g_draws_replayed.exchange(0, std::memory_order_relaxed);
    REXLOG_INFO("[renut] draw sources: {} immediate (a whole device copy each, {:.1f} MB), {} replayed from recorded "
                "command buffers (device deltas)", immediate,
                double(immediate) * double(renut::gpu::d3d::kDeviceSnapshotSize) / double(1u << 20), replayed);
  }
  // 2026-10-20 (from sa2-nx): what the immediate draws keep of the device (backend/queued.cpp, banjo_renut_snapshot_deltas).
  if (const std::string deltas = ::renut::gpu::SnapshotDeltaReport(); !deltas.empty())
    REXLOG_INFO("[renut] {}", deltas);
  if (const std::string census = ::renut::gpu::RepeatCensusReport(); !census.empty())  // banjo-nx (2026-10-23, 6b)
    REXLOG_INFO("[renut] {}", census);
  if (const std::string tags = ::renut::gpu::TagsReport(); !tags.empty())  // banjo-nx (2026-10-26, banjo_renut_tags)
    REXLOG_INFO("[renut] {}", tags);
  if (const std::string ss = ::renut::gpu::ShadowSortReport(); !ss.empty())  // banjo-nx (2026-10-27)
    REXLOG_INFO("[renut] {}", ss);
  if (const std::string fd = ::renut::gpu::FastDrawReport(); !fd.empty())  // banjo-nx (2026-10-26)
    REXLOG_INFO("[renut] {}", fd);
  if (const std::string ta = ::renut::gpu::TextureAnswersReport(); !ta.empty())  // banjo-nx (2026-10-27)
    REXLOG_INFO("[renut] {}", ta);
  REXLOG_INFO("[renut] {}", ::renut::gpu::CheckAheadReport());  // pgr4-nx (2026-12-08, A/B 513)
  if (const std::string cs = ::renut::gpu::cold_start::Report(); !cs.empty())  // port 1562
    REXLOG_INFO("[renut] {}", cs);
  if (const std::string fo = ::renut::gpu::frame_objects::Report(); !fo.empty())  // port 1563
    REXLOG_INFO("[renut] {}", fo);
  if (const std::string sa = ::renut::gpu::stage_ahead::Report(); !sa.empty())  // port 1564
    REXLOG_INFO("[renut] {}", sa);
  if (const std::string dd = ::renut::gpu::DroppedDrawsReport(); !dd.empty())  // halo3-nx (2026-11-03)
    REXLOG_WARN("[renut] {}", dd);
  if (const std::string dk = ::renut::gpu::DrawKindsReport(); !dk.empty())  // banjo-nx (2026-10-27)
    REXLOG_INFO("[renut] {}", dk);
  if (const std::string ss = ::renut::gpu::StateSourceReport(); !ss.empty())  // banjo-nx (2026-10-26)
    REXLOG_INFO("[renut] {}", ss);
  if (const std::string rl = ::renut::gpu::RecordLockReport(); !rl.empty())  // blur-nx (2026-11-17)
    REXLOG_INFO("[renut] {}", rl);
  if (const std::string rr = ::renut::gpu::ResolveRemakeReport(); !rr.empty())  // blur-nx (2026-11-17, audit #4/#5)
    REXLOG_INFO("[renut] {}", rr);
  if (const std::string st = ::renut::gpu::census::Report(since); !st.empty())  // blur-nx (2026-11-17, audit #17)
    REXLOG_INFO("[renut] {}", st);
  if (const std::string sc = ::renut::gpu::state_census::Report(since); !sc.empty())  // port 1640
    REXLOG_INFO("[renut state calls] {}", sc);
  if (const std::string hb = ::renut::gpu::host_batch::Report(since); !hb.empty())  // blur-nx (2026-11-18)
    REXLOG_INFO("[renut] {}", hb);
  if (const std::string h50 = ::ssasr::host50::Report(since); !h50.empty())  // ssasr-nx (2026-11-26, batch 4)
    REXLOG_INFO("[renut] {}", h50);
  if (const std::string rc = ::renut::gpu::ReplayRepeatCensusReport(); !rc.empty())  // banjo-nx (2026-10-26)
    REXLOG_INFO("[renut] {}", rc);
  if (const std::string pc = ::renut::gpu::PacketCensusReport(); !pc.empty())  // banjo-nx (2026-10-28)
    REXLOG_INFO("[renut] {}", pc);
  if (const std::string fc = ::renut::gpu::FastCensusReport(); !fc.empty())  // banjo-nx (2026-10-26)
    REXLOG_INFO("[renut] {}", fc);
  if (const std::string uc = ::renut::gpu::UnleashedCensusReport(); !uc.empty())  // banjo-nx (2026-10-26)
    REXLOG_INFO("[renut] {}", uc);
  if (const std::string cr = ::renut::gpu::ConvertReuseReport(); !cr.empty())  // banjo-nx (2026-10-26, GPU)
    REXLOG_INFO("[renut] {}", cr);
  if (const std::string wb = ::renut::gpu::WholeBuffersReport(); !wb.empty())  // banjo-nx (2026-10-26, stage 2)
    REXLOG_INFO("[renut] {}", wb);
  if (const uint64_t copies = g_kick_reuse[0].exchange(0, std::memory_order_relaxed),
      streams = g_kick_reuse[1].exchange(0, std::memory_order_relaxed),
      stale = g_kick_reuse[2].exchange(0, std::memory_order_relaxed);
      copies || streams || stale) {
    REXLOG_INFO("[renut] kept across kicks (banjo_renut_kick_reuse): {} fetch copies ({:.1f} MB) and {} converted streams "
                "({:.1f} MB) of an earlier kick drawn again, not made again{}",
                copies, double(g_kick_reuse_bytes[0].exchange(0, std::memory_order_relaxed)) / double(1u << 20), streams,
                double(g_kick_reuse_bytes[1].exchange(0, std::memory_order_relaxed)) / double(1u << 20),
                stale ? fmt::format("; verify: {} stale under clean cards (made again)", stale) : std::string());
  }
  if (g_latched_ready.load(std::memory_order_acquire) && g_latched.store_cards) {
    const uint64_t clean = g_cards_clean.exchange(0, std::memory_order_relaxed);
    const uint64_t clean_bytes = g_cards_clean_bytes.exchange(0, std::memory_order_relaxed);
    const uint64_t dirty = g_cards_dirty.exchange(0, std::memory_order_relaxed);
    const uint64_t missed = g_cards_missed.exchange(0, std::memory_order_relaxed);
    REXLOG_INFO("[renut] store cards: {} copies proven by their cards ({:.1f} MB not hashed), {} with a page written "
                "(hashed){} (banjo_renut_store_cards); textures: {} checks proven, {} hashed, {} dynamic re-uploads "
                "not made ({:.1f} MB not read){}",
                clean, double(clean_bytes) / double(1u << 20), dirty,
                g_latched.store_cards_verify ? fmt::format("; verify: {} changed under clean cards", missed)
                                             : std::string(),
                g_tex_cards[0].exchange(0, std::memory_order_relaxed),
                g_tex_cards[1].exchange(0, std::memory_order_relaxed),
                g_tex_cards[2].exchange(0, std::memory_order_relaxed),
                double(g_tex_cards_bytes.exchange(0, std::memory_order_relaxed)) / double(1u << 20),
                g_latched.store_cards_verify
                    ? fmt::format("; verify: {} textures changed under clean cards",
                                  g_tex_cards[3].exchange(0, std::memory_order_relaxed))
                    : std::string());
  }
  if (target && !AbTargets().empty()) {
    // banjo-nx (2026-10-20, banjo_renut_ab_targets): each listed target's whole periods so far.
    for (const int listed : AbTargets()) {
      std::array<Stats::Half, 2> &halves = AbHalvesLocked(listed);
      const Stats::Half &on = halves[1], &off = halves[0];
      if (on.seconds > 0.0 || off.seconds > 0.0)
        REXLOG_INFO("[renut A/B] {} (target {}, banjo_renut_ab_targets): on {}; off {}", AbName(listed), listed,
                    HalfLine(on), HalfLine(off));
      halves = {};
    }
  } else if (target) {
    for (int h = 0; h < 2; ++h)  // port 1590
      g_stats.halves[h].middle_ms = TakeMiddleBusyLocked(h) * double(g_stats.halves[h].render_frames);
    const Stats::Half &on = g_stats.halves[1], &off = g_stats.halves[0];
    REXLOG_INFO("[renut A/B] {} (target {}): on {}; off {}", AbName(target), target, HalfLine(on), HalfLine(off));
    g_stats.halves[0] = g_stats.halves[1] = {};
  }
  ReportNvk();
  record::Report(static_cast<int>(since + 0.5));  // banjo_renut_record_worker (package 28b)
#if defined(PLUME_DEKO3D)
  if (::renut::gpu::IsDeko3D())  // banjo-nx (2026-10-17): the deko3d back end
    REXLOG_INFO("[renut] {}", deko3d::Report());
#endif
  REXLOG_INFO("[renut] {}", renut::frame_stats::WaitReport());  // blur-nx (2026-11-13, #37's census)
  REXLOG_INFO("[renut] {}", renut::frame_stats::PacingReport());  // blur-nx (2026-11-18, for 1 % lows)
  {  // blur-nx (2026-11-13, #47's census; banjo_renut_lean_diagnostics' draws)
    const uint64_t draws = g_const_draws.exchange(0, std::memory_order_relaxed);
    const uint64_t regs = g_const_registers.exchange(0, std::memory_order_relaxed);
    REXLOG_INFO("[renut] float constants (#47's census): {} draws, {} with a vertex shader and {} with a pixel shader "
                "that index the register file (every register uploaded); the others read {:.1f} registers a draw",
                draws, g_const_vs_indexed.exchange(0, std::memory_order_relaxed),
                g_const_ps_indexed.exchange(0, std::memory_order_relaxed), draws ? double(regs) / double(draws) : 0.0);
  }
  REXLOG_INFO("[renut] draw kinds: {} depth-only ({} of them without alpha test or alpha to coverage, with a pixel "
              "shader; {} drawn without it, banjo_gpu_depth_only), {} writing nothing, {} writing part of a target's "
              "channels",
              g_kind_depth_only.exchange(0, std::memory_order_relaxed),
              g_kind_depth_plain.exchange(0, std::memory_order_relaxed),
              g_depth_only_draws.exchange(0, std::memory_order_relaxed),
              g_kind_nothing.exchange(0, std::memory_order_relaxed), g_kind_partial.exchange(0, std::memory_order_relaxed));
  REXLOG_INFO("{}", sasrt::gpu_round::Report());  // sasrt-nx (2026-11-08): the GPU round's counts
  // sasrt-nx (2026-11-11, port 82; its GPU list's rows 1, 2 and 4; UNTESTED): whether this game hits them at all.
  REXLOG_INFO("{}", sasrt::gpu_round::UntestedReport());
  // Port 611 (pgr4-nx, 2026-12-08): the features that cost every draw, their totals (tools/acted_census.py).
  if (const std::string ac = ::renut::gpu::ActedCensusReport(); !ac.empty())
    REXLOG_INFO("{}", ac);
  REXLOG_INFO("[renut] depth resolve words: {} binds through the resolve's own texture (banjo_gpu_depth_words_view), "
              "{} with the copy (made only when resolved since); {} binds of a depth resolve's float target; {} colour "
              "resolves drawn (banjo_deko3d_draw_resolves); resolves of an unchanged source not done again "
              "(banjo_renut_resolve_skip): {} colour, {} depth; depth resolves without their words "
              "(banjo_renut_depth_words_lazy): {}, words written late {}, read stale {}",
              g_words_viewed.exchange(0, std::memory_order_relaxed), g_words_copied.exchange(0, std::memory_order_relaxed),
              g_depth_float_sampled.exchange(0, std::memory_order_relaxed),
              g_resolves_drawn.exchange(0, std::memory_order_relaxed),
              g_resolves_skipped[0].exchange(0, std::memory_order_relaxed),
              g_resolves_skipped[1].exchange(0, std::memory_order_relaxed),
              g_words_lazy[0].exchange(0, std::memory_order_relaxed),
              g_words_lazy[1].exchange(0, std::memory_order_relaxed),
              g_words_lazy[2].exchange(0, std::memory_order_relaxed));
  // renut-ultimate (2026-11-13, sasrt-nx's resolve project R1): while sasrt_gpu_diag_depth_words is on.
  if (const std::string words = ::renut::gpu::DepthWordsCensusReport(); !words.empty())
    REXLOG_INFO("{}", words);
  // vivapinata-nx (2026-11-12, port 115): while vivapinata_depth_resolve_skip_unread is on.
  if (REXCVAR_GET(vivapinata_depth_resolve_skip_unread) || DepthResolveSkipUnread1xOn())  // port 1075
    REXLOG_INFO("[renut] depth resolves nothing had read (vivapinata_depth_resolve_skip_unread): {} left out; read "
                "later: {} drawn then from an unchanged source, {} from newer content or not at all",
                g_depth_resolve_skip[0].exchange(0, std::memory_order_relaxed),
                g_depth_resolve_skip[1].exchange(0, std::memory_order_relaxed),
                g_depth_resolve_skip[2].exchange(0, std::memory_order_relaxed));
  // banjo-nx (2026-10-21): how many frames had SMAA (banjo_renut_smaa), against the game frames of the line above.
  // Port 540: per mode when the per-mode keys rule (the line then names both modes' values and the mode now).
  if (SmaaPerMode() ? (REXCVAR_GET(banjo_renut_smaa_handheld) || REXCVAR_GET(banjo_renut_smaa_docked))
                    : REXCVAR_GET(banjo_renut_smaa))
    REXLOG_INFO("[renut] SMAA (banjo_renut_smaa{}, handheld {}, docked {}, now {}; quality {}, threshold {:.3f}): {} frames",
                SmaaPerMode() ? "_handheld / _docked" : "", SmaaPerMode() ? REXCVAR_GET(banjo_renut_smaa_handheld) : REXCVAR_GET(banjo_renut_smaa),
                SmaaPerMode() ? REXCVAR_GET(banjo_renut_smaa_docked) : REXCVAR_GET(banjo_renut_smaa),
                ConsoleModeDocked() ? "docked" : "handheld", SmaaQuality(), SmaaThreshold(),
                g_smaa_runs.exchange(0, std::memory_order_relaxed));
  if (MsaaPerMode())
    REXLOG_INFO("[renut] MSAA (msaa_level_handheld {}, msaa_level_docked {}; now {}x)", REXCVAR_GET(msaa_level_handheld),
                REXCVAR_GET(msaa_level_docked), MsaaLevel());
  // banjo-nx (2026-10-21): the internal resolution's frames.
  {
    const uint64_t scaled = g_ui_upscales[0].exchange(0, std::memory_order_relaxed);
    const uint64_t full = g_ui_upscales[1].exchange(0, std::memory_order_relaxed);
    const uint64_t depth = g_ui_depth[0].exchange(0, std::memory_order_relaxed);
    const uint64_t kept = g_ui_depth[1].exchange(0, std::memory_order_relaxed);
    // banjo-nx (2026-10-28): with dynamic resolution on, its ranges (the fixed-height keys are not used then).
    // rr6-nx (2026-11-22): each mode's own (banjo_renut_dynamic_resolution_handheld / _docked).
    const auto mode_heights = [](bool docked) {
      return ::renut::gpu::DynamicModeOn(docked)
                 ? fmt::format("{} dynamic {}-{}", docked ? "docked" : "handheld",
                               ::renut::gpu::DynamicHeight(docked, false), ::renut::gpu::DynamicHeight(docked, true))
                 : fmt::format("{} fixed {}", docked ? "docked" : "handheld",
                               docked ? RenderHeightDocked() : RenderHeightHandheld());
    };
    const std::string heights = mode_heights(false) + ", " + mode_heights(true) +
                                fmt::format(", {} steps between", ::renut::gpu::DynamicSteps());
    if (scaled || RenderHeightHandheld() != 720 || RenderHeightDocked() != 720)
      REXLOG_INFO("[renut] internal resolution ({}, display docked {}, "
                  "{} upscale, not exact): {} composites scaled up for the HUD, {} drawn at the display's resolution, "
                  "{} depth targets scaled up for 3D drawn after the composite, {} draws testing a smaller depth "
                  "target", heights, DisplayHeightDocked(),
                  // the base (hand-off 6): every filter by name (2 and 5 were reported as "bicubic")
                  [] {
                    switch (UpscaleFilter()) {
                      case 1: return "bicubic";
                      case 2: return "FSR 1 Full";
                      case 3: return "nearest";
                      case 4: return "2D engine";
                      case 5: return "FSR 1 Lite";
                      case 6: return "MAKO";
                      case 7: return "FSR 3.1";
                      default: return "bilinear";
                    }
                  }(), scaled, full, depth, kept);
  }
  if (PushConstantsOn()) {
    REXLOG_INFO("[renut] pushed constants (banjo_deko3d_push_constants): {} draws, {:.1f} KB of float constants and "
                "{:.1f} KB of shared constants pushed{}",
                g_pushed[2].exchange(0, std::memory_order_relaxed),
                double(g_pushed[0].exchange(0, std::memory_order_relaxed)) / 1024.0,
                double(g_pushed[1].exchange(0, std::memory_order_relaxed)) / 1024.0,
                PushConstantsVerifyOn() ? fmt::format("; verify: {} draws with a register the model got wrong",
                                                      g_pushed[3].exchange(0, std::memory_order_relaxed))
                                        : std::string());
  }
  {
    // banjo-nx (2026-10-19, input latency): the probe and the late input delay.
    const std::string probe = rex::latency::Report();
    REXLOG_INFO("[latency] {}; {}", probe.empty() ? std::string("no frame presented") : probe,
                ::renut::gpu::render_thread::LateInputReport());
    if (const std::string trim = ::renut::gpu::Video::LatencyTrimReport(); !trim.empty())
      REXLOG_INFO("[latency] {}", trim);  // banjo-nx (2026-10-20, banjo_deko3d_latency_trim)
    if (const std::string waits = ::renut::gpu::Video::PresentWaitReport(); !waits.empty())
      REXLOG_INFO("[latency] {}", waits);  // pgr4-nx (2026-12-07, renut_present_cpu_acquire)
    // banjo-nx (2026-10-19, latency batch 3): the display's refresh, the phase and input -> display.
    if (const std::string display = banjo::display_sync::Report(); !display.empty())
      REXLOG_INFO("[display] {}", display);
    if (const std::string cadence = banjo::display_sync::CadenceReport(); !cadence.empty())  // port 697
      REXLOG_INFO("[display] {}", cadence);
  }
  REXLOG_INFO("[renut] upload ring: {:.1f} MB cleaned (render-thread proposal 23); ranges cleaned by the cleaner "
              "thread {}, by the render thread {}, at their hand-off {} (A/B 1156); command lists submitted at a kick {} (banjo_deko3d_kick_submit)",
              double(g_ring_published.exchange(0, std::memory_order_relaxed)) / double(1u << 20),
              g_kick_submit[1].exchange(0, std::memory_order_relaxed),
              g_kick_submit[2].exchange(0, std::memory_order_relaxed), g_kick_submit[3].exchange(0, std::memory_order_relaxed),
              g_kick_submit[0].exchange(0, std::memory_order_relaxed));
  // banjo-nx (2026-10-20): tools/deko3d_glsl_opt.py's aw4 pass reads bone rows as 16-byte loads; the fetch data's
  // offset, slots and size must stay multiples of 16 (render/draw.cpp UploadVertexFetchData). Expected: 0 off.
  if (const uint64_t checked = g_fetch_misaligned[0].exchange(0, std::memory_order_relaxed)) {
    const uint64_t off = g_fetch_misaligned[1].exchange(0, std::memory_order_relaxed);
    if (off)
      REXLOG_WARN("[renut] fetch data: {} of {} draws with an offset, slot or size off 16 bytes (the aw4 loads read "
                  "the wrong words there)", off, checked);
  }
  if (const uint64_t n = g_exp_adjust[0].exchange(0, std::memory_order_relaxed)) {
    const uint64_t neg = g_exp_adjust[1].exchange(0, std::memory_order_relaxed);
    const uint64_t pos = g_exp_adjust[2].exchange(0, std::memory_order_relaxed);
    REXLOG_WARN("[renut] exponent adjust: {} texture binds with a fetch exponent adjust ({} negative, {} positive), "
                "which Renut does not apply (the sampled values are 2^adjust too large or small)", n, neg, pos);
  }
  if (REXCVAR_GET(banjo_deko3d_skin_once)) {
    uint64_t k[8];
    for (int i = 0; i < 8; ++i)
      k[i] = g_skin_once[i].exchange(0, std::memory_order_relaxed);
    uint64_t m[6];
    for (int i = 0; i < 6; ++i)
      m[i] = g_skin_miss[i].exchange(0, std::memory_order_relaxed);
    REXLOG_INFO("[renut] skin once (banjo_deko3d_skin_once): {} fur draws skinned and wrote their rows, {} read them, "
                "{} skinned as before (not the part's first draw with the same inputs: none to read), {} without room; "
                "writes that missed a same-size entry {}: vertex data {}, bone data {}, indices {}, first vertex {}, "
                "shared constants {}; other skinned draws (shadow maps, depth only): {} wrote, {} read, {} as before, {} "
                "without room",
                k[0], k[1], k[2], k[3], m[5], m[0], m[1], m[2], m[3], m[4], k[4], k[5], k[6], k[7]);
  }
  if (REXCVAR_GET(banjo_renut_fur_shells) > 1 || REXCVAR_GET(banjo_renut_portrait_fur_shells) > 1 ||
      REXCVAR_GET(banjo_renut_fur_shells_percent) < 100 || REXCVAR_GET(banjo_renut_portrait_fur_shells_percent) < 100) {
    const uint64_t drawn = g_fur_shells[0].exchange(0, std::memory_order_relaxed);
    const uint64_t skipped = g_fur_shells[1].exchange(0, std::memory_order_relaxed);
    REXLOG_INFO("[renut] fur shells (banjo_renut_fur_shells {}, portrait {}, percent {}, portrait percent {}, not "
                "exact): {} drawn, {} not drawn", REXCVAR_GET(banjo_renut_fur_shells),
                REXCVAR_GET(banjo_renut_portrait_fur_shells), REXCVAR_GET(banjo_renut_fur_shells_percent),
                REXCVAR_GET(banjo_renut_portrait_fur_shells_percent), drawn, skipped);
  }
  if (const uint64_t draws = g_chain_reuse[0][0].exchange(0, std::memory_order_relaxed)) {
    uint64_t r[5][2];
    for (int i = 0; i < 5; ++i) {
      r[i][0] = i ? g_chain_reuse[i][0].exchange(0, std::memory_order_relaxed) : draws;
      r[i][1] = g_chain_reuse[i][1].exchange(0, std::memory_order_relaxed);
    }
    REXLOG_INFO("[renut] chain reuse (banjo_renut_chain_reuse; reused of draws): targets {} of {}, textures {} of {}, "
                "viewport {} of {}, pipeline key {} of {}, pipeline {} of {}",
                r[0][1], r[0][0], r[1][1], r[1][0], r[2][1], r[2][0], r[3][1], r[3][0], r[4][1], r[4][0]);
  }
  if (const uint64_t binds = g_header_differ[6].exchange(0, std::memory_order_relaxed)) {
    uint64_t d[6];
    for (int i = 0; i < 6; ++i)
      d[i] = g_header_differ[i].exchange(0, std::memory_order_relaxed);
    REXLOG_INFO("[flash] header vs device (same data): {} binds with other fields; by dword: 0 (signs, pitch, tiling) "
                "{}, 3 (swizzle, number format, exponent) {}, 4 (mip levels) {}, 5 (mips) {}, 1/2 {}", binds, d[0], d[3],
                d[4], d[5], d[1] + d[2]);
  }
  if (const uint64_t binds = g_device_swizzle[0].exchange(0, std::memory_order_relaxed)) {
    const uint64_t frames = g_device_swizzle[1].exchange(0, std::memory_order_relaxed);
    REXLOG_INFO("[flash] device swizzle: {} binds in {} frames whose texture header's swizzle differed from the "
                "device's; sampled through the {}'s (banjo_renut_device_swizzle)", binds, frames,
                DeviceSwizzleOn() ? "device" : "header");
  }
  if (DepthHandOverOn()) {
    REXLOG_INFO("[renut] depth hand-over (banjo_deko3d_depth_handover): {} resolves not drawn, {} binds of a target's "
                "image, {} images taken at a whole clear; {} drawn after all ({} from a taken image); {} lost; {} binds "
                "for draws writing no depth or stencil that kept it (banjo_deko3d_depth_handover_readonly); drawn "
                "after all for: a draw writing depth or stencil {}, a draw sampling it with its target bound {}, "
                "other {}; {} looks before stencil-only work that left it (renut_depth_handover_stencil_ok, A/B 1006)",
                g_handover[0].exchange(0, std::memory_order_relaxed), g_handover[1].exchange(0, std::memory_order_relaxed),
                g_handover[2].exchange(0, std::memory_order_relaxed), g_handover[3].exchange(0, std::memory_order_relaxed),
                g_handover[4].exchange(0, std::memory_order_relaxed), g_handover[5].exchange(0, std::memory_order_relaxed),
                g_handover[6].exchange(0, std::memory_order_relaxed), g_handover[7].exchange(0, std::memory_order_relaxed),
                g_handover[8].exchange(0, std::memory_order_relaxed), g_handover[9].exchange(0, std::memory_order_relaxed),
                g_handover[10].exchange(0, std::memory_order_relaxed));
  }
  // kameo-nx (2026-11-03): the colour hand-over's own line.
  if (ColorHandOverOn()) {
    REXLOG_INFO("[renut] colour hand-over (banjo_deko3d_color_handover): {} resolves not drawn, {} binds of a target's "
                "image, {} images taken at a whole clear; {} drawn after all ({} from a taken image); {} lost; drawn after "
                "all for: a draw writing the target {}, a draw sampling it with the target bound {}, other {}; drawn "
                "at once: part of the target into another size {}, part into its size {}, whole into another size {}, "
                "a texture with levels {}, format or kind {}",
                g_color_handover[0].exchange(0, std::memory_order_relaxed), g_color_handover[1].exchange(0, std::memory_order_relaxed),
                g_color_handover[2].exchange(0, std::memory_order_relaxed), g_color_handover[3].exchange(0, std::memory_order_relaxed),
                g_color_handover[4].exchange(0, std::memory_order_relaxed), g_color_handover[5].exchange(0, std::memory_order_relaxed),
                g_color_handover[7].exchange(0, std::memory_order_relaxed), g_color_handover[8].exchange(0, std::memory_order_relaxed),
                g_color_handover[9].exchange(0, std::memory_order_relaxed),
                g_color_not_left[0].exchange(0, std::memory_order_relaxed), g_color_not_left[1].exchange(0, std::memory_order_relaxed),
                g_color_not_left[2].exchange(0, std::memory_order_relaxed), g_color_not_left[3].exchange(0, std::memory_order_relaxed),
                g_color_not_left[4].exchange(0, std::memory_order_relaxed));
  }
  REXLOG_INFO("[renut] passes: {} surfaces looked up whole (port 1620); {} clears the usual way, {} whole (port 1621); {} hand-overs the "
              "short way, {} whole (port 1622); {} destinations looked up whole (port 1624); {} resolves the usual way, {} "
              "whole (port 1626), {} of them left in the target's image at once (port 1629); {} binds looked up whole (port 1627)",
              ::renut::gpu::TakePassCount(::renut::gpu::kPassLookups), ::renut::gpu::TakePassCount(::renut::gpu::kPassClears),
              ::renut::gpu::TakePassCount(::renut::gpu::kPassClearsWhole), ::renut::gpu::TakePassCount(::renut::gpu::kPassHandOvers),
              ::renut::gpu::TakePassCount(::renut::gpu::kPassHandOversWhole), ::renut::gpu::TakePassCount(::renut::gpu::kPassDestsWhole),
              ::renut::gpu::TakePassCount(::renut::gpu::kPassResolves), ::renut::gpu::TakePassCount(::renut::gpu::kPassResolvesWhole),
              ::renut::gpu::TakePassCount(::renut::gpu::kPassLeavesUsual), ::renut::gpu::TakePassCount(::renut::gpu::kPassBindsWhole));
  if (const std::string up = ::renut::gpu::UnseenPassesReport(); !up.empty())  // port 1544
    REXLOG_INFO("[renut] {}", up);
  // The generated code's self-checks (their "[verify]" line and any DIFFERENCE): banjo-nx's renderer reports them
  // in its own 10 s report; with Renut's renderer nobody did (package 27).
  banjo::CodegenChecksReport(static_cast<int>(since + 0.5));
  g_stats.total = {};
  g_stats.last_report = now;
}

// deadpool-nx (2026-11-17, its checkpoint 8c90b5ca and v1.0.0): the Switch profiler's per-frame line ("per frame: N
// draws | N submits | N resolves | N textures loaded | N MB of shared memory uploaded | pipelines created", counters 5,
// 7, 9, 14, 15, 16) was fed by the emulated GPU only: under Renut's renderer it read 0.
WorkloadFrame g_workload_frame{};
bool g_workload_on = false;

// Port 1446: set by ControlNvkLocked at the first frame where no NVK contract is linked in (deko3d's builds have none, nor has
// any but the Switch's): nothing to ask or watch in the frames after it, which read six keys to do nothing.
#if REX_PLATFORM_SWITCH
static constinit bool g_no_nvk = false;
#else
static constexpr bool g_no_nvk = true;
#endif

// Port 1446: the profiler's per-frame counts (off unless its counters are asked for), apart from the frame's way.
[[gnu::cold, gnu::noinline]] static void HandWorkloadFrame() {
  {  // deadpool-nx (deadpool_switch_profiler_counters)
    const WorkloadFrame wf = g_workload_frame;
    g_workload_frame = {};
    const uint64_t pipelines = g_workload_pipelines.exchange(0, std::memory_order_relaxed);
#if REX_PLATFORM_SWITCH
    if (wf.draws)
      RexSwitchPerfAdd(5, wf.draws);
    if (wf.submits)
      RexSwitchPerfAdd(7, wf.submits);
    if (wf.resolves)
      RexSwitchPerfAdd(9, wf.resolves);
    if (wf.tex_uploads)
      RexSwitchPerfAdd(14, wf.tex_uploads);
    if (wf.upload_bytes)
      RexSwitchPerfAdd(15, wf.upload_bytes);
    if (pipelines)
      RexSwitchPerfAdd(16, pipelines);
#else
    (void)wf;
    (void)pipelines;
#endif
  }
}

// Port 1590: an A/B run's frame of the render thread: into the pair's frames, and what this thread has used of the CPU since the last one.
[[gnu::cold, gnu::noinline]] static void NoteAbFrameLocked(Stats::Half &of_half, int half, double busy_ms) {
  const uint64_t ticks = MainThreadTicks();  // (the calling thread's)
  if (!g_stats.settling) {
    if (g_busy_frames_n[half] < kBusyFrames)
      g_busy_frames[half][g_busy_frames_n[half]++] = float(busy_ms);
    if (g_stats.render_ticks && ticks > g_stats.render_ticks)
      of_half.render_cpu_ms += double(ticks - g_stats.render_ticks) / 19200.0;
  }
  g_stats.render_ticks = ticks;
}

void StatsRenderThreadFrame(double busy_ms) {
  ::renut::gpu::SteadyFoldLocked();  // port 1600: before the draws and the report's counters are read
  if (g_workload_on) [[unlikely]]
    HandWorkloadFrame();
  if (!g_no_nvk) [[unlikely]]
    ControlNvkLocked();  // banjo_gpu_nvk_draw_contract (the Switch): requests and guards, once a frame
  static constinit uint64_t last_draws = 0;
  if (StatsNotRead()) {  // port 1696
    last_draws = g_ab_draws;
    return;
  }
  int half, target;
  bool apply;
  {
    std::lock_guard lock(g_stats.mutex);
    half = OnHalfLocked();  // pgr4-nx (renut_ab_balance): 1 on, 0 off (nothing below changes it)
    Stats::Half &of_half = g_stats.halves[half];
    ++g_stats.total.render_frames;
    g_stats.total.render_ms += busy_ms;
    target = AbTargetLocked();
    if (!g_stats.settling) [[likely]] {  // (port 1590: a frame between two halves is no half's)
      ++of_half.render_frames;
      of_half.render_ms += busy_ms;
      // sasrt-nx (2026-11-09; port 54): the frame's draws to its half (this runs on the render thread, which counts them)
      of_half.draws += g_ab_draws - last_draws;
    }
    last_draws = g_ab_draws;
    if (target) [[unlikely]]
      NoteAbFrameLocked(of_half, half, busy_ms);
    // banjo-nx (2026-10-20, banjo_renut_ab_targets): a new target applies too (its half may be the last one's).
    apply = target && g_stats.applied != target * 2 + half;
    g_stats.applied = target * 2 + half;
  }
  if (apply)
    AbApply(target, half == 1);
}

void StatsGpuFrame(double ms) {
  if (StatsNotRead())  // port 1696
    return;
  std::lock_guard lock(g_stats.mutex);
  Stats::Half &of_half = g_stats.halves[OnHalfLocked()];
  ++g_stats.total.gpu_frames;
  g_stats.total.gpu_ms += ms;
  if (g_stats.settling) [[unlikely]]  // port 1590
    return;
  ++of_half.gpu_frames;
  of_half.gpu_ms += ms;
}

bool g_pmull_hash = false;



// banjo-nx (2026-10-19, CPU proposal 5): a counter only the render thread adds to: a load and a store, not an exclusive
// read-modify-write loop (the A57 has no LSE atomics). The 10 s report's exchange may rarely lose one count.
inline void Bump(std::atomic<uint64_t> &c, uint64_t v) {
  c.store(c.load(std::memory_order_relaxed) + v, std::memory_order_relaxed);
}

void CountTessGridNow(uint64_t corners, uint64_t vertices) {
  if (!Latch().counts)
    return;
  Bump(g_tess_corners, corners);
  Bump(g_tess_vertices, vertices);
}



bool RecordWorkerAbOn() {
  return g_ab_off.load(std::memory_order_relaxed) != 14;
}


bool Deko3DDepthCompressionOn() { return REXCVAR_GET(banjo_deko3d_depth_compression); }
bool Deko3DZcullOn() { return REXCVAR_GET(banjo_deko3d_zcull); }
bool Deko3DMsaaPositionsOn() { return REXCVAR_GET(banjo_deko3d_msaa_positions); }  // 2026-10-30, from sasrt-nx
bool Deko3DA2cDitherOn() { return REXCVAR_GET(banjo_deko3d_a2c_dither); }
bool Deko3DStripRestartOn() { return REXCVAR_GET(banjo_deko3d_strip_restart); }
bool Deko3DGpuRegionOn() { return REXCVAR_GET(banjo_deko3d_gpu_region); }
bool Deko3DBarrierMergeOn() { return REXCVAR_GET(banjo_deko3d_barrier_merge); }
bool DepthWriteAfterReadIdleOn() { return REXCVAR_GET(ds2_depth_write_after_read_idle); }  // port 587
bool Deko3DVtxDedupeOn() { return REXCVAR_GET(banjo_deko3d_vtx_dedupe); }
bool Deko3DTextureSkipOn() { return REXCVAR_GET(banjo_deko3d_texture_skip); }  // banjo-nx (2026-10-27)
bool Deko3DProvisionalCountOn() { return REXCVAR_GET(banjo_deko3d_provisional_count); }  // banjo-nx (2026-10-28)
bool Deko3DAsyncVariantsOn() { return REXCVAR_GET(banjo_deko3d_async_variants); }
bool Deko3DVsOutputsOn() { return REXCVAR_GET(banjo_deko3d_vs_outputs); }
bool Deko3DUamPrmtOn() { return REXCVAR_GET(banjo_deko3d_uam_prmt); }
bool EarlyHoistOn() { return REXCVAR_GET(banjo_deko3d_early_hoist); }
bool StallPresentOn() { return REXCVAR_GET(banjo_renut_stall_present); }
bool EarlyZOn() { return REXCVAR_GET(banjo_deko3d_early_z); }
bool Gpr32On() { return REXCVAR_GET(banjo_deko3d_gpr32); }
bool LightBranchOn() { return REXCVAR_GET(banjo_deko3d_light_branch); }
bool SkinOnceOn() { return REXCVAR_GET(banjo_deko3d_skin_once); }
// Port 540: whether the per-mode keys rule (see msaa_level_handheld). Decided once: the menu changes the per-mode keys'
// values (and so their sources) while the game runs, which must not flip it. With renut_msaa_smaa_per_mode off, never.
[[gnu::cold, gnu::noinline]] static bool SplitKeys(const char *handheld, const char *docked, const char *single) {
  if (!REXCVAR_GET(renut_msaa_smaa_per_mode))
    return false;
  using rex::cvar::Source;
  return ::renut::gpu::SplitModeKeys(rex::cvar::GetFlagSource(single) != Source::kDefault,
                                     rex::cvar::GetFlagSource(handheld) != Source::kDefault,
                                     rex::cvar::GetFlagSource(docked) != Source::kDefault);
}
// (Port 1446: the first answer to be stored is the one kept, as the guarded statics' was: another thread's may differ.)
[[gnu::cold, gnu::noinline]] static int8_t SplitLate(std::atomic<int8_t> &split, const char *handheld, const char *docked,
                                                    const char *single) {
  int8_t was = 0;
  const int8_t now = SplitKeys(handheld, docked, single) ? 1 : -1;
  return split.compare_exchange_strong(was, now, std::memory_order_relaxed) ? now : was;
}
bool MsaaPerMode() {
  static constinit std::atomic<int8_t> split{0};
  int8_t v = split.load(std::memory_order_relaxed);
  if (!v) [[unlikely]]
    v = SplitLate(split, "msaa_level_handheld", "msaa_level_docked", "msaa_level");
  return v > 0;
}
bool SmaaPerMode() {
  static constinit std::atomic<int8_t> split{0};
  int8_t v = split.load(std::memory_order_relaxed);
  if (!v) [[unlikely]]
    v = SplitLate(split, "banjo_renut_smaa_handheld", "banjo_renut_smaa_docked", "banjo_renut_smaa");
  return v > 0;
}
// Port 540: the console's mode, read once a frame (surfaces.cpp's latch, which asks ConsoleDocked for the resolution
// anyway) so the per-draw SmaaOn stays an atomic load: -1 before the first latch (then asked directly), 0 handheld,
// 1 docked.
static std::atomic<int32_t> g_mode_docked{-1};
// pgr4-nx (2026-12-11): the anti-aliasing in use (renut_aa_handheld / _docked, or SMAA's keys where those are unset),
// worked out once a frame with the console's mode (its keys are strings, and SmaaOn is asked at every draw): -1 before.
std::atomic<int32_t> g_aa_mode{-1};  // (port 1446: AaMode reads it in line)
static bool SmaaKeyFor(bool docked) {
  return ::renut::gpu::PickByMode<bool>(SmaaPerMode(), SmaaPerMode() && docked, REXCVAR_GET(banjo_renut_smaa),
                                        REXCVAR_GET(banjo_renut_smaa_handheld), REXCVAR_GET(banjo_renut_smaa_docked));
}
// Port 1699 (host code round, 2026-12-27): 'a' is the word of four letters 'b', in capitals or not: one load and one compare where every letter
// was two calls of tolower, once a frame. (Bit 5 is all that a letter's two forms differ in, and no other character turns into one with it.)
[[gnu::always_inline]] static inline bool SameWord(const std::string &a, const char (&b)[5]) {
  if (a.size() != 4)
    return false;
  uint32_t x, y;
  std::memcpy(&x, a.data(), 4);
  std::memcpy(&y, b, 4);
  return (x | 0x20202020u) == (y | 0x20202020u);
}
static int32_t AaModeNow(bool docked) {
  const std::string &v = docked ? REXCVAR_GET(renut_aa_docked) : REXCVAR_GET(renut_aa_handheld);  // port 1446: not a copy a frame
  if (v.empty())
    return SmaaKeyFor(docked) ? kAaSmaa : kAaOff;
  if (v.size() == 3 && (v[0] | 0x20) == 't' && (v[1] | 0x20) == 'a' && (v[2] | 0x20) == 'a') [[unlikely]]
    return ::renut::gpu::TaaPossible() ? kAaTaa : kAaSmaa;  // port 1866 (with FSR 3.1, or on the PC's back ends: SMAA)
  if (v.size() == 5 && (v[0] | 0x20) == 'c' && (v[1] | 0x20) == 'm' && (v[2] | 0x20) == 'a' && (v[3] | 0x20) == 'a' && v[4] == '2') [[unlikely]]
    return ::renut::gpu::Cmaa2Possible() ? kAaCmaa2 : kAaSmaa;  // port 2060 (on the PC's back ends, or off: SMAA)
  return SameWord(v, "SMAA") ? kAaSmaa : SameWord(v, "FXAA") ? kAaFxaa : kAaOff;
}
void NoteConsoleMode(bool docked) {
  g_mode_docked.store(docked ? 1 : 0, std::memory_order_relaxed);
  g_aa_mode.store(AaModeNow(docked), std::memory_order_relaxed);
}
std::atomic<int32_t> g_bench_aa{-1};  // renut_diag_bench_cycle "aa:N" (port 1446: AaMode reads it in line)
namespace {
// renut_diag_bench_cycle: its phases (kind 0 aa, 1 up, 2 msaa, 3 fu, 4 su, 5 fc, 6 fm; value), the current phase's overrides (-1 none).
// Port 1446: the kinds by their place in this list (7 "mf", 2026-12-18: MAKO's form, MakoFastOn and MakoFlat).
constexpr std::string_view kBenchKeys[8] = {"aa", "up", "msaa", "fu", "su", "fc", "fm", "mf"};
struct BenchPhase {
  int kind, value;
  std::string name;
  std::string cvar = {}, set = {};  // kind kBenchSet
};
constexpr int kBenchSet = 8, kBenchBase = 9;  // port 2012: "set:NAME=VALUE", "base"
[[gnu::cold, gnu::noinline]] std::vector<BenchPhase> ReadBenchPhases() {
  std::vector<BenchPhase> out;
  const std::string spec = REXCVAR_GET(renut_diag_bench_cycle);
  size_t at = 0;
  while (at < spec.size()) {
    size_t end = spec.find(',', at);
    if (end == std::string::npos)
      end = spec.size();
    std::string item = spec.substr(at, end - at);
    at = end + 1;
    item.erase(std::remove(item.begin(), item.end(), ' '), item.end());
    // Port 2012 (splatterhouse-nx, 2026-12-25): "base", and any setting. One that a running game does not read again is said and left out:
    // its phase would be another "base" under its name.
    if (item == "base") {
      out.push_back({kBenchBase, 0, item});
      continue;
    }
    if (item.rfind("set:", 0) == 0) {
      const size_t eq = item.find('=');
      const std::string name = eq == std::string::npos ? std::string() : item.substr(4, eq - 4);
      const rex::cvar::FlagEntry *info = name.empty() ? nullptr : rex::cvar::GetFlagInfo(name);
      if (info && info->lifecycle == rex::cvar::Lifecycle::kHotReload)
        out.push_back({kBenchSet, 0, item, name, item.substr(eq + 1)});
      else
        REXLOG_WARN("renut_diag_bench_cycle: \"{}\" left out: {}", item, info ? "that setting is read at the start only" : "no such setting");
      continue;
    }
    const size_t colon = item.find(':');
    if (colon == std::string::npos)
      continue;
    const std::string val = item.substr(colon + 1);
    for (int kind = 0; kind < 8; ++kind)
      if (std::string_view(item).substr(0, colon) == kBenchKeys[kind])
        out.push_back({kind, kind != 0 ? std::atoi(val.c_str())
                             : SameWord(val, "SMAA") ? kAaSmaa : SameWord(val, "FXAA") ? kAaFxaa : val == "taa" ? kAaTaa : val == "cmaa2" ? kAaCmaa2 : kAaOff, item});
  }
  return out;
}
std::vector<BenchPhase> &BenchPhases() {
  static std::vector<BenchPhase> phases = ReadBenchPhases();
  return phases;
}
std::atomic<int32_t> g_bench_up{-1}, g_bench_msaa{-1}, g_bench_fused{-1};
std::atomic<int32_t> g_bench_mako{-1};  //  // (kind 3 "fu")
std::atomic<int32_t> g_bench_smaa_fused{-1};  // (kind 4 "su")
std::atomic<int32_t> g_bench_fxaa_copy{-1}, g_bench_fsr_masked{-1};  // (kind 5 "fc", 6 "fm")
std::atomic<int32_t> g_bench_phase{-1};
// Port 2012: a "set:" phase's setting, and the one before it put back as it was when the bench first touched it. On a thread of its own, as the
// settings menu's changes are: a report comes with the renderer's lock held, and a setting's callback may take that lock. One thread for all of
// them, so they are set in order (the peer's threads each set their own and could overtake one another), started with the first and never detached:
// the Switch has no pthread_detach, and std::thread::detach ended the game there at the first "set:" phase (run C214, 2026-12-28; port 1770).
struct BenchSets {
  std::mutex list;
  std::condition_variable more;                                            // 'todo' has something
  std::thread *thread = nullptr;                                           // the caller's: ends with the process
  std::vector<std::pair<std::string, std::string>> todo;                   // under 'list'
  std::vector<std::pair<std::string, std::string>> before;                 // the caller's thread only: each setting's own value
  std::string now;                                                         // the caller's: the setting that is changed
};
[[gnu::cold, gnu::noinline]] void SetBenchPhase(const BenchPhase &p) {
  static BenchSets &s = *new BenchSets;  // (never freed: a thread may outlive main)
  std::vector<std::pair<std::string, std::string>> sets;
  const auto own = [&](const std::string &name) {
    for (const auto &[n, v] : s.before)
      if (n == name)
        return v;
    return s.before.emplace_back(name, rex::cvar::GetFlagByName(name)).second;
  };
  if (!s.now.empty() && !(p.kind == kBenchSet && p.cvar == s.now))
    sets.emplace_back(s.now, own(s.now));
  s.now.clear();
  if (p.kind == kBenchSet) {
    own(p.cvar);  // (before it changes)
    s.now = p.cvar;
    sets.emplace_back(p.cvar, p.set);
  }
  if (sets.empty())
    return;
  {
    std::lock_guard lock(s.list);
    s.todo.insert(s.todo.end(), sets.begin(), sets.end());
  }
  s.more.notify_one();
  if (s.thread)
    return;
  s.thread = new std::thread([] {
    for (;;) {
      std::vector<std::pair<std::string, std::string>> mine;
      {
        std::unique_lock lock(s.list);
        s.more.wait(lock, [] { return !s.todo.empty(); });
        mine.swap(s.todo);
      }
      for (const auto &[name, value] : mine)
        if (!rex::cvar::SetFlagByName(name, value))
          REXLOG_WARN("renut_diag_bench_cycle: {} does not take \"{}\": this phase is a \"base\"", name, value);
    }
  });
}
void ApplyBenchPhase(int32_t index) {
  const std::vector<BenchPhase> &phases = BenchPhases();
  if (phases.empty())
    return;
  const BenchPhase &p = phases[size_t(index) % phases.size()];
  std::atomic<int32_t> *const slots[8] = {&g_bench_aa, &g_bench_up, &g_bench_msaa, &g_bench_fused, &g_bench_smaa_fused,
                                          &g_bench_fxaa_copy, &g_bench_fsr_masked, &g_bench_mako};
  for (int kind = 0; kind < 8; ++kind)
    slots[kind]->store(p.kind == kind ? p.value : -1, std::memory_order_relaxed);
  if (const int32_t now = int32_t(size_t(index) % phases.size()); g_bench_phase.exchange(now, std::memory_order_relaxed) != now)
    SetBenchPhase(p);  // port 2012
}
}  // namespace

[[gnu::cold]] void BenchCycleOnReport() {
  static uint64_t reports = 0;
  if (BenchPhases().empty())
    return;
  ++reports;
  const uint64_t per = uint64_t(REXCVAR_GET(renut_diag_bench_cycle_reports));
  ApplyBenchPhase(int32_t((reports / per) % BenchPhases().size()));
}
std::string BenchCyclePhase() {
  const int32_t p = g_bench_phase.load(std::memory_order_relaxed);
  if (BenchPhases().empty())
    return {};
  return BenchPhases()[size_t(p < 0 ? 0 : p)].name;
}

int32_t AaModeAsked() { return AaModeNow(ConsoleModeDocked()); }
bool FxaaFusedOn() {
  if (UpscaleFilter() != 0)
    return false;  // (the bilinear upscale only)
  const int32_t b = g_bench_fused.load(std::memory_order_relaxed);  // renut_diag_bench_cycle "fu:N"
  return b >= 0 ? b != 0 : REXCVAR_GET(renut_fxaa_fused);
}
int32_t BenchFxaaCopy() { return g_bench_fxaa_copy.load(std::memory_order_relaxed); }
bool FsrMaskedOn() {
  const int32_t b = g_bench_fsr_masked.load(std::memory_order_relaxed);  // renut_diag_bench_cycle "fm:N"
  return b >= 0 ? b != 0 : REXCVAR_GET(renut_fsr_masked);
}
int32_t BenchFsrMasked() { return g_bench_fsr_masked.load(std::memory_order_relaxed); }
bool SmaaFusedOn() {
  if (UpscaleFilter() != 0)
    return false;  // (the bilinear upscale only)
  const int32_t b = g_bench_smaa_fused.load(std::memory_order_relaxed);  // renut_diag_bench_cycle "su:N"
  return b >= 0 ? b != 0 : REXCVAR_GET(renut_smaa_fused);
}
float FsrSharpnessLinear() { return float(std::exp2(-REXCVAR_GET(renut_fsr_sharpness))); }
float FsrFlat() { return float(REXCVAR_GET(renut_fsr_flat)); }
// 2026-12-18: MAKO Scaler's sharpness (renut_mako_sharpness), 0 to 1, as its shader takes it (param0).
// 2026-12-18: MAKO's fast form, its FP16 sum and its flat threshold (renut_diag_bench_cycle "mf:N": 0 the plain port,
// 1 the FP32 fast form, 2 the FP32 fast form with no flat test, 3 the FP16 fast form; g_bench_mako).
bool MakoFastOn() {
  const int32_t b = g_bench_mako.load(std::memory_order_relaxed);
  return b >= 0 ? b != 0 : REXCVAR_GET(renut_mako_fast);
}
bool MakoFp16On() {
  const int32_t b = g_bench_mako.load(std::memory_order_relaxed);
  return b >= 0 ? b == 3 : REXCVAR_GET(renut_mako_fp16);
}
float MakoFlat() {
  if (g_bench_mako.load(std::memory_order_relaxed) == 2)
    return 0.0f;
  const double v = REXCVAR_GET(renut_mako_flat);
  return v >= 0.0 && v <= 0.25 ? float(v) : 0.0f;  // (a NaN or a value the range did not hold: every pixel filtered)
}
float MakoSharpness() {
  const double v = REXCVAR_GET(renut_mako_sharpness);
  return v >= 0.0 && v <= 1.0 ? float(v) : 0.8f;  // (a NaN or a value the range did not hold: MAKO's default)
}
float FxaaThreshold() { return float(REXCVAR_GET(renut_fxaa_threshold)); }
float FxaaThresholdMin() { return float(REXCVAR_GET(renut_fxaa_threshold_min)); }
// Unset renut_aa_* keys take SMAA's answer for their mode, so the game menu's rows show the mode in use.
static void LatchAaKeys() {
  for (const bool docked : {false, true}) {
    const char *key = docked ? "renut_aa_docked" : "renut_aa_handheld";
    if (rex::cvar::GetFlagByName(key).empty())
      rex::cvar::SetFlagByName(key, SmaaKeyFor(docked) ? "SMAA" : "Off");
  }
}
bool ConsoleModeDocked() {
  const int32_t m = g_mode_docked.load(std::memory_order_relaxed);
  return m >= 0 ? m != 0 : ::renut::gpu::ConsoleDocked();
}
int SmaaQuality() { return REXCVAR_GET(banjo_renut_smaa_quality); }
double SmaaThreshold() { return REXCVAR_GET(banjo_renut_smaa_threshold); }
std::string SmaaAfterPsList() { return REXCVAR_GET(banjo_renut_smaa_after_ps); }
std::string CompositeAfterPsList() { return REXCVAR_GET(banjo_renut_composite_after_ps); }  // 2026-12-18
std::string UiFollowPsList() { return REXCVAR_GET(banjo_renut_ui_follow_ps); }              // 2026-12-18
std::string SmaaAlsoAfterPsList() { return REXCVAR_GET(banjo_renut_smaa_also_after_ps); }  // ssasr-nx (2026-12-01)
int32_t SmaaCompareSeconds() { return REXCVAR_GET(banjo_renut_diag_smaa_compare_s); }
void CountExpAdjustNow(int adjust) {
  if (!Latch().counts)
    return;
  Bump(g_exp_adjust[0], 1);
  Bump(g_exp_adjust[adjust < 0 ? 1 : 2], 1);
}
void CountSkinOnce(uint32_t kind) { Bump(g_skin_once[kind & 7], 1); }
void CountSkinMiss(uint32_t fields) {
  for (int i = 0; i < 5; ++i)
    if (fields & (1u << i))
      g_skin_miss[i].fetch_add(1, std::memory_order_relaxed);
  g_skin_miss[5].fetch_add(1, std::memory_order_relaxed);
}
bool NullPsOn() { return REXCVAR_GET(banjo_renut_diag_null_ps); }
bool DeviceSwizzleOn() { return REXCVAR_GET(banjo_renut_device_swizzle); }
uint32_t PortraitMsaaSamples() { return uint32_t(REXCVAR_GET(banjo_renut_portrait_msaa_samples)); }
// Port 1343 (FSR 3.1, 2026-12-27): it is the anti-aliasing, and reads the scene's one sample a pixel.
REXCVAR_DEFINE_BOOL(renut_fsr3_msaa_off, true, "Renut",
                    "Port 1343: with FSR 3.1 chosen (banjo_renut_upscale_filter 7, where it can run) the game's targets have one sample "
                    "a pixel whatever msaa_level says, as in mf2_nx, where FSR 3.1 is a choice of the anti-aliasing row. Off: "
                    "msaa_level holds, and above 1 the upscale is renut_fsr3_fallback's");
bool TaaSmaaElse() { return TaaOn() && REXCVAR_GET(renut_taa_smaa_else); }
// Port 1866 (TAA, 2026-12-28): the same: it is the anti-aliasing, and reads the scene's one sample a pixel.
REXCVAR_DEFINE_BOOL(renut_taa_msaa_off, true, "Renut",
                    "Port 1866: with TAA chosen (renut_aa_handheld / _docked) the game's targets have one sample a pixel whatever msaa_level says. "
                    "Off: msaa_level holds, and above 1 TAA does not run (renut_taa_smaa_else)");
uint32_t MsaaLevel() {
  if (TaaChosen() && REXCVAR_GET(renut_taa_msaa_off)) [[unlikely]]
    return 1;
  if (UpscaleFilter() == 7 && renut::gpu::Fsr3Chosen() && REXCVAR_GET(renut_fsr3_msaa_off)) [[unlikely]]
    return 1;
  if (const int32_t b = g_bench_msaa.load(std::memory_order_relaxed); b > 0) [[unlikely]]
    return ::renut::gpu::MsaaSamples(b);  // renut_diag_bench_cycle
  const bool split = MsaaPerMode();
  return ::renut::gpu::MsaaSamples(::renut::gpu::PickByMode<int32_t>(
      split, split && ConsoleModeDocked(), REXCVAR_GET(msaa_level), REXCVAR_GET(msaa_level_handheld),
      REXCVAR_GET(msaa_level_docked)));
}
void CountFurShellNow(bool drawn) {
  if (!Latch().counts)
    return;
  Bump(g_fur_shells[drawn ? 0 : 1], 1);
}
void CountChainReuseNNow(const uint64_t counts[5][2]) {
  if (!Latch().counts)
    return;
  for (int i = 0; i < 5; ++i) {
    Bump(g_chain_reuse[i][0], counts[i][0]);
    Bump(g_chain_reuse[i][1], counts[i][1]);
  }
}
void CountChainReuse(int what, bool reused) {
  Bump(g_chain_reuse[what][0], 1);
  if (reused)
    Bump(g_chain_reuse[what][1], 1);
}
uint32_t TxqMode() {
  return REXCVAR_GET(banjo_deko3d_txq_verify) ? 2u : REXCVAR_GET(banjo_deko3d_txq_constants) ? 1u : 0u;
}
// Port 539 (pgr3-nx, 2026-12-03, its shader round; uam's nv50_ir_peephole.cpp): three exact uam passes, on by default
// (the default flags stay 1471 and the cache file deko3d_shaders.bin), each turned off by a banjo flag of its own; off
// changes the flags and so the DKSH cache's file name. PGR3: select arms -1.8 % pixel and -0.5 % vertex instructions,
// constant selects -0.75 % / -0.65 %, early discards nothing in its hot shaders; checked exact on its console variants
// (tools/nvir_equiv.py) and here on Katamari's 195 test shaders.
REXCVAR_DEFINE_BOOL(banjo_deko3d_uam_select_arms, true, "Banjo/Enhancements",
                    "From pgr3-nx (uam; off: flag 33554432): a select of selects, or a value used only under a select's "
                    "own condition, takes the arm directly. The same results. false: as before (another DKSH cache)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_uam_const_selects, true, "Banjo/Enhancements",
                    "From pgr3-nx (uam; off: flag 67108864): a select whose condition is a constant becomes the operand "
                    "it picks. The same results. false: as before (another DKSH cache)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_uam_early_discards, true, "Banjo/Enhancements",
                    "From pgr3-nx (uam; off: flag 134217728): the alpha test's discard moved up to just after its "
                    "predicate is known. The same pixels. false: as before (another DKSH cache)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_uam_dual_issue_pass, true, "Banjo/Enhancements",
                    "Port 567 (fnv-nx; uam, false: flag 268435456): uam's dual-issue pairing pass runs on Maxwell. Its "
                    "pairs are never dual-issued here (only reordered); false skips it, which cuts very large shaders' "
                    "compile time and changes their instruction order (another DKSH cache). true: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 612 (f3-nx's shader multiply, uam patch 14): uam compiles every float multiply in the Xenos' rule (0 times
// anything is 0, infinity and NaN too) with Maxwell's FMZ mode, at no cost, and XenosRecomp writes plain products for
// deko3d (RENUT_RECOMP_XENOS_MUL). false (flag 536870912): IEEE products, its own DKSH cache file; a package made with
// RENUT_RECOMP_XENOS_MUL=select keeps the rule in its text either way.
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_mul_zero_wins, true, "Renut",
                    "Port 612 (uam patch 14; false: flag 536870912): the GPU's multiplies follow the Xenos' rule, 0 "
                    "times anything is 0 (FMUL.FMZ / FFMA.FMZ, no cost). false: IEEE products (another DKSH cache)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr3-nx (2026-12-15, uam patch 16): the same bits with fewer instructions, in the vertex shaders that fetch their elements
// from memory (PGR3's crowd: 305 to 234 instructions).
REXCVAR_DEFINE_BOOL(pgr3_deko3d_uam_fetch_folds, true, "PGR3/GPU",
                    "The words of one vertex element share their address (GlobalOffsetFold through the fetch's sums and mask), and the "
                    "conversions choose their half and sign themselves (ConversionFold). Same bits. Off: a DKSH cache of its own")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(pgr3_deko3d_uam_schedule, true, "PGR3/GPU",
                    "uam puts each shader's instructions in an order that keeps the GPU's units fed (PostRASchedule; the "
                    "latencies measured on the Switch). The same instructions and results. Off: a DKSH cache of its own")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 794 (uam patch 17, pgr3-nx's): dFdy as the GPU takes it. Mesa multiplied the operand by a state uam never backs (word 0 of
// constant buffer 0, deko3d's gl_BaseVertex, 0), so every vertical derivative was 0 (base port 519's warning). Closer to the 360's:
// on. false (uam's second word, bit 1): as before, with a DKSH cache of its own (deko3d_shaders_f<flags>_x1.bin); SMAA's three-sample
// edges (pgr3_gpu_smaa_quad_rows) need it on.
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_dfdy_exact, true, "Renut",
                    "Port 794 (uam patch 17): dFdy / HLSL's ddy as the GPU takes it, the row below minus the row above. false: "
                    "Mesa's form, always 0 on deko3d (another DKSH cache; SMAA's three-sample edges off)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// renut-ultimate (2026-12-18, 's report of a colour output overwritten in pixel shaders above 56 registers): after
// uam's register allocation, no register write after a colour output's final move may land on its register. With the
// pressure passes on (banjo_deko3d_uam_pressure) such a compile is dropped and the shader compiled without them
// (uam nv50_ir.cpp / compiler_iface.cpp). Exact: no shader that was right changes (PGR4 636, PGR3 207, Katamari 57
// pixel shaders byte for byte). false (uam's second word, bit 4): not checked, with a DKSH cache of its own.
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_final_check, true, "Renut",
                    "uam: a pixel shader whose colour output a later register write would overwrite (only the pressure "
                    "passes, banjo_deko3d_uam_pressure, have made one) is compiled again without those passes. false: not "
                    "checked (another DKSH cache)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Ports 1203 and 1204 (fh1-nx, KazekiKitten, 2026-12-26; uam patches 20 to 26, app/thirdparty/uam/PATCHES.md): the same bits with
// fewer instructions, proved on random inputs with tools/nvir_equiv.py and tools/uam_hazards.py
// (tools/tests/uam_exact_forms_test.py). Exact, so on, and DKSH caches made before stay valid (they gain nothing until they
// are made again: the cache tag is unchanged). Each false sets a bit of uam's second word: a DKSH cache of its own.
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_once_loops, true, "Renut",
                    "uam patch 20 (fh1-nx): a switch or do-while(false) whose breaks only skip code is compiled without a loop: "
                    "constants go through it and its PBK / BRK are gone. false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_select_tests, true, "Renut",
                    "uam patch 21 (fh1-nx): a select on an integer equality tests the difference itself (ICMP) instead of a mask "
                    "made before. false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_shared_negative, true, "Renut",
                    "uam patch 22 (fh1-nx): of two constants x and -x in a block one register is loaded. false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_clamp_top, true, "Renut",
                    "uam patch 23 (fh1-nx): the upper FLT_MAX clamp of a reciprocal goes where only a saturated product reads it. "
                    "false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_size_round_trip, true, "Renut",
                    "uam patch 24 (fh1-nx): a texture's size made a float and an integer again is the size. false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_never_true, true, "Renut",
                    "uam patch 25 (fh1-nx): -|x| > 0 is false, NaN included, and its selects fold. false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_aligned_masks, true, "Renut",
                    "uam patch 26 (fh1-nx): (a << 2) + (b & ~3) is not masked with ~3 again (a fetch's address). false: another DKSH "
                    "cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1205 (fh1-nx, its V48): not exact in cost, only in results. Its author measured no gain for it alone, and port 1206's figures
// show a pass that got FASTER with more registers: off.
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_step_rescue, false, "Renut",
                    "uam (fh1-nx): a pixel shader of 33 to 48 registers takes its other compile when that crosses a step of 8 "
                    "registers (more warps in flight) for at most a sixth more code. Same results; off: no gain was measured. "
                    "true: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Ports 1208 and 1209 (2026-12-26): two faults of Mesa in every uam so far, found with the tools above. A shader they touch
// was wrong in an older DKSH cache and stays wrong until that is made again (docs: rows of ports 1208, 1209).
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_empty_block_wait, true, "Renut",
                    "uam: a predicate set before a block without instructions is waited for (13 clocks, Mesa waited 6: the next test "
                    "could read the predicate from before). false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_once_is_once, true, "Renut",
                    "uam: the body of a do-while(false) that begins with an if runs once (Mesa ran it twice). false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Ports 2009 to 2011 (splatterhouse-nx, youlaX, 2026-12-26, its uam patches 22 to 31; the range folds are scconv-nx's): passes for
// translated Xbox 360 shaders, app/thirdparty/uam/PATCHES.md patches 38 to 43. Proved as ports 1203 and 1204 were
// (tools/tests/uam_light_passes_test.py). As there, DKSH caches made before stay valid and gain nothing until they are made again.
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_range_folds, true, "Renut",
                    "uam patch 38 (scconv-nx, splatterhouse-nx): the clamps and tests round a value that is known to lie "
                    "inside them go. The same bits. false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_same_phis, true, "Renut",
                    "uam patch 39 (splatterhouse-nx): where both sides of an if give the same value, that value is used. The "
                    "same bits. false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_const_pairs, true, "Renut",
                    "uam patch 41 (splatterhouse-nx): two neighbouring words of a constant array, a bone's matrix, are one "
                    "load. The same bits. false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_mask_to_weight, true, "Renut",
                    "uam patch 40 (splatterhouse-nx): the mask of a bone's row that is out of range goes on the weight, once, "
                    "and not on each of its four words. Only the sign of a zero can differ, for such an index. false: another "
                    "DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_shared_exports, true, "Renut",
                    "uam patch 41 (splatterhouse-nx): outputs of the same words, a vertex shader's unused interpolators, are "
                    "written from the same registers. The same bits. false: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_kill_first, false, "Renut",
                    "uam patch 42 (splatterhouse-nx): a pixel's discard and what it needs go to the top of the shader when 16 "
                    "or more instructions stand before it. The same picture; off: some shaders then need 8 registers more, and "
                    "vivapinata_shader_earlykill does most of it. true: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_zero_skip, false, "Renut",
                    "uam patch 43 (splatterhouse-nx): work whose result is multiplied by zero, a light out of reach, is "
                    "skipped by a branch. The same picture but for a zero's sign; off: its speed was never measured on the "
                    "console. true: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_zero_skip_fetches, false, "Renut",
                    "With renut_deko3d_uam_zero_skip: a shadow map's fetches are skipped too, and read level 0. Right only for "
                    "a game whose shadow maps have one level. true: another DKSH cache")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
unsigned Deko3DUamFlags2() {
  unsigned flags = (REXCVAR_GET(renut_deko3d_uam_dfdy_exact) ? 0u : 1u) | (REXCVAR_GET(renut_deko3d_uam_final_check) ? 0u : 4u);
  if (!REXCVAR_GET(renut_deko3d_uam_once_loops))
    flags |= 8u;
  if (!REXCVAR_GET(renut_deko3d_uam_select_tests))
    flags |= 16u;
  if (!REXCVAR_GET(renut_deko3d_uam_shared_negative))
    flags |= 32u;
  if (!REXCVAR_GET(renut_deko3d_uam_clamp_top))
    flags |= 64u;
  if (!REXCVAR_GET(renut_deko3d_uam_size_round_trip))
    flags |= 128u;
  if (!REXCVAR_GET(renut_deko3d_uam_never_true))
    flags |= 256u;
  if (!REXCVAR_GET(renut_deko3d_uam_aligned_masks))
    flags |= 512u;
  if (REXCVAR_GET(renut_deko3d_uam_step_rescue))
    flags |= 1024u;
  if (!REXCVAR_GET(renut_deko3d_uam_empty_block_wait))
    flags |= 2048u;
  if (!REXCVAR_GET(renut_deko3d_uam_once_is_once))
    flags |= 4096u;
  // Ports 2009 to 2011
  if (!REXCVAR_GET(renut_deko3d_uam_range_folds))
    flags |= 65536u;
  if (!REXCVAR_GET(renut_deko3d_uam_same_phis))
    flags |= 131072u;
  if (!REXCVAR_GET(renut_deko3d_uam_const_pairs))
    flags |= 262144u;
  if (!REXCVAR_GET(renut_deko3d_uam_mask_to_weight))
    flags |= 524288u;
  if (!REXCVAR_GET(renut_deko3d_uam_shared_exports))
    flags |= 1048576u;
  if (REXCVAR_GET(renut_deko3d_uam_kill_first))
    flags |= 2097152u;
  if (REXCVAR_GET(renut_deko3d_uam_zero_skip))
    flags |= 4194304u | (REXCVAR_GET(renut_deko3d_uam_zero_skip_fetches) ? 8388608u : 0u);
  return flags;
}
[[gnu::cold]] unsigned Deko3DUamFlags() {
  // PRMT (1), offsets in the load (2), the shift distribution (4), the input interpolation cache (8), the choice
  // per pixel shader (16), value numbering (32) keeping the interpolations (128), no reconvergence around uniform
  // branches (256), bone rows as 128-bit loads (1024, 2026-10-20): docs/deko3d-shader-optimisations.md
  unsigned flags = 1471u;
  if (!REXCVAR_GET(banjo_deko3d_uam_wide_rows))
    flags &= ~1024u;
  if (!REXCVAR_GET(banjo_deko3d_uam_prmt))
    flags &= ~1u;
  if (!REXCVAR_GET(banjo_deko3d_uam_gvn))
    flags &= ~32u;
  if (!REXCVAR_GET(banjo_deko3d_uam_uniform_branches))
    flags &= ~256u;
  // Port 163 (from fnxf_xiii): the register pressure passes (2048 the sink, 8192 its neutral moves, 65536 the global
  // sink; a shader still above 56 registers compiled again with the costlier ones: DekoCompiler::TryRescue).
  if (REXCVAR_GET(banjo_deko3d_uam_pressure))
    flags |= 2048u | 8192u | 65536u;
  // dmc_devil-nx (all off): each bit only where it acts, so a flag that changes no code changes no cache file.
  if (REXCVAR_GET(dmc_deko3d_uam_shared_barrier))
    flags |= 1048576u;
  if (REXCVAR_GET(dmc_deko3d_uam_prmt_latency))
    flags |= 2097152u;
  if (REXCVAR_GET(dmc_deko3d_uam_uniform_phi) && (flags & 256u))
    flags |= 4194304u;
  if (REXCVAR_GET(dmc_deko3d_uam_rescue_40) && (flags & 2048u))
    flags |= 8388608u;
  // Port 539 (pgr3-nx): its three passes, on unless their flag is set.
  if (!REXCVAR_GET(banjo_deko3d_uam_select_arms))
    flags |= 33554432u;
  if (!REXCVAR_GET(banjo_deko3d_uam_const_selects))
    flags |= 67108864u;
  if (!REXCVAR_GET(banjo_deko3d_uam_early_discards))
    flags |= 134217728u;
  // Port 567 (fnv-nx): the dual-issue pairing pass skipped (off unless the key is false).
  if (!REXCVAR_GET(banjo_deko3d_uam_dual_issue_pass))
    flags |= 268435456u;
  // Port 612 (uam patch 14): IEEE products only when the key is false.
  if (!REXCVAR_GET(renut_deko3d_uam_mul_zero_wins))
    flags |= 536870912u;
  // pgr3-nx (2026-12-15, uam patch 16): the vertex fetch's two passes, on unless the key is false.
  if (!REXCVAR_GET(pgr3_deko3d_uam_fetch_folds))
    flags |= 1073741824u | 2147483648u;
  // pgr3-nx (2026-12-15, uam patch 18): the instruction scheduler, on unless the key is false.
  if (!REXCVAR_GET(pgr3_deko3d_uam_schedule))
    flags |= 16777216u;
  return flags;
}
// banjo-nx (2026-10-27): the background threads' core: the system core when the process has it
// (banjo_system_core_compiles), else banjo_background_compile_core.
static int32_t BackgroundCore() {
  if (REXCVAR_GET(banjo_system_core_compiles)) {
    const int system_core = RexSwitchSystemCore();
    if (system_core >= 0) return system_core;
  }
  return REXCVAR_GET(banjo_background_compile_core);
}
#if REX_PLATFORM_SWITCH
// sasrt-nx (2026-11-22, sasrt_compile_threads_core -1): the calling thread on every core of the process (the system
// core kept in the mask: RexSwitchSetCurrentThreadCoresWithSystem), no preferred core.
static bool FloatCurrentThread() {
  return RexSwitchSetCurrentThreadCoresWithSystem(-1, RexSwitchProcessCoreMask());
}
static void FloatCompileThread() {
  const bool ok = FloatCurrentThread();
  REXLOG_INFO("[renut] uam thread floats: every core of the process (mask 0x{:X}){} (sasrt_compile_threads_core -1)",
              RexSwitchProcessCoreMask(), ok ? "" : " (NOT accepted)");
}
// The compile threads' place by sasrt_compile_threads_core (>= 0 pinned, -1 floating); false for -2 (the old keys).
static bool PlaceCompileThreadByKey() {
  const int32_t core = REXCVAR_GET(sasrt_compile_threads_core);
  if (core == -1)
    return FloatCurrentThread();
  if (core >= 0)
    return RexSwitchPinCurrentThreadToCore(int(core));
  return false;
}
#endif
void (*Deko3DCompileThreadPlacer())() {
#if REX_PLATFORM_SWITCH
  if (REXCVAR_GET(sasrt_compile_threads_core) == -1)  // floating; a pinned core goes through compileCore
    return &FloatCompileThread;
#endif
  return nullptr;
}
int Deko3DCompileCore() {
  // sasrt-nx (2026-11-22): sasrt_compile_threads_core (-1: placed by Deko3DCompileThreadPlacer; -2: the keys below)
  if (REXCVAR_GET(sasrt_compile_threads_core) != -2)
    return REXCVAR_GET(sasrt_compile_threads_core);
  // banjo-nx (2026-10-28): the uam thread on the system core when there is one (banjo_system_core_uam).
  if (REXCVAR_GET(banjo_system_core_uam)) {
    const int system_core = RexSwitchSystemCore();
    if (system_core >= 0)
      return system_core;
  }
  return BackgroundCore();
}
int Deko3DCompilePriority() { return REXCVAR_GET(banjo_deko3d_compile_priority); }
bool Deko3DCompileWaitBoostOn() { return REXCVAR_GET(banjo_deko3d_compile_wait_boost); }
bool Deko3DFastFirstCompileOn() { return REXCVAR_GET(banjo_deko3d_fast_first_compile); }  // port 56
bool Deko3DAsyncCacheReadsOn() { return REXCVAR_GET(banjo_deko3d_async_cache_reads); }
int Deko3DBackgroundCompileShare() {
  return std::clamp<int32_t>(REXCVAR_GET(banjo_deko3d_background_compile_share), 1, 100);
}


// (CountDepthFloatSampled: inline in the header since 2026-11-20)


void CountDrawnResolve() {
  Bump(g_resolves_drawn, 1);
  NoteWorkloadResolve();  // deadpool-nx (deadpool_switch_profiler_counters)
}
void CountSmaa() {
  Bump(g_smaa_runs, 1);
}
int32_t RenderHeightHandheld() { return REXCVAR_GET(banjo_renut_render_height_handheld); }
int32_t RenderHeightDocked() { return REXCVAR_GET(banjo_renut_render_height_docked); }
int32_t DisplayHeightDocked() { return REXCVAR_GET(banjo_renut_display_height_docked); }
// Port 1997: a 3D image drawn with more lines than the display has (port 1981's 900 and 1080 in handheld) is made smaller, not larger.
REXCVAR_DEFINE_BOOL(renut_shrink_plain, true, "Renut",
                    "Port 1997: where the 3D image has more lines than the display (900 or 1080 in handheld), no upscaler runs on it: FSR 3.1 cannot, and gives "
                    "MSAA back; FSR 1 and MAKO sharpen what the extra lines are to smooth. The linear pass instead. Off: as before")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
bool ShrinksPlain(int32_t lines, int32_t display) { return lines > display && REXCVAR_GET(renut_shrink_plain); }
bool PictureShrinksPlain() {
  const bool docked = ConsoleModeDocked();
  return ShrinksPlain(docked ? RenderHeightDocked() : RenderHeightHandheld(), docked ? DisplayHeightDocked() : 720) && !::renut::gpu::DynamicModeOn(docked);
}
int UpscaleFilter() {
  if (const int32_t b = g_bench_up.load(std::memory_order_relaxed); b >= 0) [[unlikely]]
    return b;  // renut_diag_bench_cycle
  return REXCVAR_GET(banjo_renut_upscale_filter);
}
bool HostMipsOn() {
  static constinit std::atomic<int8_t> on{0};
  return ::renut::gpu::LatchedSwitch(on, [] { return REXCVAR_GET(banjo_renut_host_mips); });
}
void CountUiUpscale(bool scaled) { Bump(g_ui_upscales[scaled ? 0 : 1], 1); }
void CountUiDepth(bool filled) { Bump(g_ui_depth[filled ? 0 : 1], 1); }



void CountKickSubmitNow(int what) {
  if (!Latch().counts)
    return;
  g_kick_submit[what].store(g_kick_submit[what].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

void CountRingPublishedNow(uint64_t bytes) {
  if (!Latch().counts)
    return;
  g_ring_published.store(g_ring_published.load(std::memory_order_relaxed) + bytes, std::memory_order_relaxed);
}

// CountPushedConstants is inline in banjo_renut_tuning.h since port 54 (sasrt-nx's RT4).

void CountFetchAlignmentNow(bool aligned) {
  if (!Latch().counts)
    return;
  Bump(g_fetch_misaligned[0], 1);
  if (!aligned)
    Bump(g_fetch_misaligned[1], 1);
}

void CountHeaderDescDifferNow(uint32_t dwords) {
  if (!Latch().counts)
    return;
  Bump(g_header_differ[6], 1);
  for (int i = 0; i < 6; ++i)
    if (dwords & (1u << i))
      Bump(g_header_differ[i], 1);
}

void CountDeviceSwizzleNow(uint32_t frame) {
  if (!Latch().counts)
    return;
  Bump(g_device_swizzle[0], 1);
  if (g_device_swizzle_frame.exchange(frame, std::memory_order_relaxed) != frame)
    Bump(g_device_swizzle[1], 1);
}

namespace {
template <int kTarget>
[[maybe_unused, gnu::always_inline]] inline bool KeyOn(bool key) {
  return key && g_ab_off.load(std::memory_order_relaxed) != kTarget;
}
}  // namespace
void CountColorNotLeftNow(int why) {
  if (!Latch().counts)
    return;
  g_color_not_left[why].store(g_color_not_left[why].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
void CountColorHandOverNow(int what) {
  if (!Latch().counts)
    return;
  g_color_handover[what].store(g_color_handover[what].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

void CountHandOverNow(int what) {
  if (!Latch().counts)
    return;
  g_handover[what].store(g_handover[what].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

void CountLazyWordsNow(int what) {
  if (!Latch().counts)
    return;
  Bump(g_words_lazy[what], 1);
}

void CountSkippedResolveNow(bool depth) {
  if (!Latch().counts)
    return;
  Bump(g_resolves_skipped[depth ? 1 : 0], 1);
}

// (CountDepthWords: inline in the header since 2026-11-20)

void CountDepthResolveSkipNow(int what) {
  if (!Latch().counts)
    return;
  Bump(g_depth_resolve_skip[what], 1);
}

void CountDepthOnlyNow() {
  if (!Latch().counts)
    return;
  Bump(g_depth_only_draws, 1);
}






void CountBoolSpecNow(BoolSpecEvent event) {
  if (!Latch().counts)
    return;
  Bump(event == BoolSpecEvent::kDraw      ? g_bool_draws
       : event == BoolSpecEvent::kGeneric ? g_bool_generic
                                          : g_bool_built,
       1);
}


void CountExactCheckNow(uint64_t bytes, bool stale, bool repeat_in_frame) {
  if (!Latch().counts)
    return;
  Bump(g_exact_checks, 1);
  Bump(g_exact_bytes, bytes);
  if (stale)
    Bump(g_exact_stale, 1);
  if (repeat_in_frame) {
    Bump(g_exact_repeat, 1);
    Bump(g_exact_repeat_bytes, bytes);
  }
}

// (CountCards: inline in the header since 2026-12-09)

void CountCardsMissed(uint64_t) { Bump(g_cards_missed, 1); }

void CountKickReuseNow(int kind, uint64_t bytes) {
  if (!Latch().counts)
    return;
  Bump(g_kick_reuse[kind], 1);
  if (kind < 2)
    Bump(g_kick_reuse_bytes[kind], bytes);
}

void CountTextureCardsNow(uint64_t bytes, int what) {
  if (!Latch().counts)
    return;
  Bump(g_tex_cards[what], 1);
  if (what == 0 || what == 2)
    Bump(g_tex_cards_bytes, bytes);
}

void CountTextureCardsCleanNow(uint64_t textures, uint64_t bytes) {  // port 1613
  if (!Latch().counts)
    return;
  Bump(g_tex_cards[0], textures);
  Bump(g_tex_cards_bytes, bytes);
}

void CountExactMemoHitNow(uint64_t bytes) {
  if (!Latch().counts)
    return;
  Bump(g_exact_memo, 1);
  Bump(g_exact_memo_bytes, bytes);
}

void CountConstantUseNow(bool vs_indexed, bool ps_indexed, uint32_t registers) {  // blur-nx (2026-11-13, #47)
  if (!Latch().counts)
    return;
  Bump(g_const_draws, 1);
  if (vs_indexed)
    Bump(g_const_vs_indexed, 1);
  if (ps_indexed)
    Bump(g_const_ps_indexed, 1);
  Bump(g_const_registers, registers);
}

void CountDrawKindNow(bool depth_only, bool depth_only_plain, bool writes_nothing, bool partial_mask) {
  if (!Latch().counts)
    return;
  if (depth_only)
    Bump(g_kind_depth_only, 1);
  if (depth_only_plain)
    Bump(g_kind_depth_plain, 1);
  if (writes_nothing)
    Bump(g_kind_nothing, 1);
  if (partial_mask)
    Bump(g_kind_partial, 1);
}

void CountKickNow() {
  if (!Latch().counts)
    return;
  Bump(g_kicks, 1);
}

void CountFenceQueryNow() {
  if (!Latch().counts)
    return;
  g_fence_queries.fetch_add(1, std::memory_order_relaxed);
}

bool StreamCachePressureOn() { return REXCVAR_GET(banjo_renut_stream_cache_pressure); }
void CountStreamCachePressure(uint64_t refused, uint64_t dropped_bytes) {
  if (refused)
    g_cache_refused.fetch_add(refused, std::memory_order_relaxed);
  if (dropped_bytes)
    g_cache_pressure_bytes.fetch_add(dropped_bytes, std::memory_order_relaxed);
}

void CountLateStale(uint64_t copies) {
  g_late_stale.fetch_add(copies, std::memory_order_relaxed);
}

uint64_t TextureReserveBytes() {
  return REXCVAR_GET(banjo_renut_memory_policy) ? uint64_t(REXCVAR_GET(banjo_renut_textures_reserve_mb)) << 20 : 0;
}

// sasrt-nx (2026-11-09; port 58; SASRT: "improve our memory management ... 4 player mode will probably be memory
// intensive"; its docked race at max clocks: the 3D at 1080 lines, the race's load took the stream cache to 239 MB in its
// 240 MB pool and the upload rings to 160 MB, two buffers found no room with 97 and 72 MB of the heap free, and the game
// went on at one frame in 12 s until the system closed it). A look at the heap's and the GPU region's free memory every
// 10 frames (surfaces.cpp, the Switch), and what it does: below the low mark dynamic resolution takes no step up,
// render targets of other scales go sooner, the stream cache is capped at 96 MB, the upload rings' heavy-frame chunks
// go at the next reset, unused prebuilt pipelines after 10 s, the thread stacks kept for the next threads, the I/O range
// cache and the image heap's empty chunks go back; below the critical mark dynamic resolution steps down and the cache
// is capped at 48 MB. Copies, targets and pipelines are made again when needed: the same pixels.
REXCVAR_DEFINE_BOOL(sasrt_memory_governor, true, "SASRT/Graphics",
                    "When the heap's free memory (with the GPU region's) is under sasrt_memory_low_mb: no dynamic "
                    "resolution step up, the stream cache capped at 96 MB, idle render targets, caches and kept stacks "
                    "given back sooner; under sasrt_memory_critical_mb: a step down and the cache at 48 MB. The same "
                    "pixels (copies made again)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_memory_low_mb, 256, "SASRT/Graphics", "sasrt_memory_governor: the low mark (MB free)")
    .range(16, 2048)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_memory_critical_mb, 128, "SASRT/Graphics", "sasrt_memory_governor: the critical mark (MB free)")
    .range(8, 2048)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx 1.0.1 (2026-11-24, SASRT's docked bad_alloc): the figure above adds the GPU region's free space to the heap's
// room (what a GPU block can use), and in docked mode it read 782 MB while newlib, the CPU side, had 215: the region's
// 567 MB were free in 48 ranges inside it, which newlib cannot use (its heap ends at the region's bottom). The region
// then grew into the rest and the game's own allocation failed with 0.6 MB left; the governor saw its critical mark 3 s
// before. So the CPU side's room is a figure of its own: the heap's room and the region's free bottom
// (Deko3DRegionGiveBack can return it), against marks of its own; either side under its mark makes memory low /
// critical.
REXCVAR_DEFINE_BOOL(sasrt_memory_cpu_governor, true, "SASRT/Graphics",
                    "sasrt_memory_governor also watches the CPU side's room on its own (the heap's room and the GPU "
                    "region's free bottom, not the region's free space inside it): under sasrt_memory_cpu_low_mb memory "
                    "is low, under sasrt_memory_cpu_critical_mb critical, and the region's free bottom goes back")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_memory_cpu_low_mb, 160, "SASRT/Graphics",
                     "sasrt_memory_cpu_governor: the CPU side's low mark (MB of heap room and region free bottom)")
    .range(16, 2048)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(sasrt_memory_cpu_critical_mb, 96, "SASRT/Graphics",
                     "sasrt_memory_cpu_governor: the CPU side's critical mark (MB of heap room and region free bottom)")
    .range(8, 2048)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// sasrt-nx 1.0.1 (2026-11-24): the room the GPU region leaves newlib (plume's Deko3DSetRegionCpuReserve; 32 MB before):
// the region's growth and a GPU block's fallback to newlib stop there and fail as the memory emergency (textures
// released, the resolution a step down) where the CPU side's failure was the game's crash. 0: the old 32 MB.
REXCVAR_DEFINE_INT32(sasrt_region_cpu_reserve_mb, 160, "SASRT/Graphics",
                     "The MB of heap the GPU region always leaves the CPU side (its growth and GPU blocks' fallback to the "
                     "heap stop there: a GPU block fails, which the memory emergency answers, instead of the game's own "
                     "allocation); 0: 32 MB as before")
    .range(0, 1024)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
std::atomic<uint32_t> g_heap_free_mb{UINT32_MAX};
std::atomic<uint32_t> g_cpu_free_mb{UINT32_MAX};  // sasrt-nx 1.0.1
std::atomic<uint32_t> g_memory_emergency_looks{0};
// Port 1446: a level's two marks in one word, read once (they were three guarded statics each, three acquire loads a question, and
// StreamCacheMaxBytes asks both levels at every stream): the heap's in bits 0-30, the CPU side's in bits 32-62, bit 31 set with
// the governor on (else both marks are 0: nothing is under them), bit 63 once read.
static std::atomic<uint64_t> g_low_marks{0}, g_critical_marks{0};
[[gnu::cold, gnu::noinline]] static uint64_t ReadMemoryMarks(std::atomic<uint64_t> &marks) {
  uint64_t v = uint64_t(1) << 63;
  if (REXCVAR_GET(sasrt_memory_governor)) {
    const bool low = &marks == &g_low_marks;
    const uint32_t heap = uint32_t(low ? REXCVAR_GET(sasrt_memory_low_mb) : REXCVAR_GET(sasrt_memory_critical_mb));
    const uint32_t cpu = !REXCVAR_GET(sasrt_memory_cpu_governor) ? 0u
                         : uint32_t(low ? REXCVAR_GET(sasrt_memory_cpu_low_mb) : REXCVAR_GET(sasrt_memory_cpu_critical_mb));
    v |= uint64_t(heap & 0x7FFFFFFFu) | uint64_t(1) << 31 | uint64_t(cpu & 0x7FFFFFFFu) << 32;  // (the keys' ranges end at 2048)
  }
  marks.store(v, std::memory_order_relaxed);
  return v;
}
[[gnu::always_inline]] static inline bool UnderMarks(std::atomic<uint64_t> &marks) {
  uint64_t v = marks.load(std::memory_order_relaxed);
  if (!v) [[unlikely]]
    v = ReadMemoryMarks(marks);
  return g_heap_free_mb.load(std::memory_order_relaxed) < (uint32_t(v) & 0x7FFFFFFFu) ||
         g_cpu_free_mb.load(std::memory_order_relaxed) < (uint32_t(v >> 32) & 0x7FFFFFFFu) ||
         (g_memory_emergency_looks.load(std::memory_order_relaxed) != 0 && (v >> 31 & 1));
}
bool MemoryLow() { return UnderMarks(g_low_marks); }
bool MemoryCritical() { return UnderMarks(g_critical_marks); }
bool CpuGovernorOn() {  // sasrt-nx 1.0.1
  static const bool on = REXCVAR_GET(sasrt_memory_governor) && REXCVAR_GET(sasrt_memory_cpu_governor);
  return on;
}
uint32_t CpuLowMarkMb() {  // sasrt-nx 1.0.1
  return uint32_t(REXCVAR_GET(sasrt_memory_cpu_low_mb));  // (kInitOnly: port 1446, read as it is)
}
uint64_t RegionCpuReserveBytes() {  // sasrt-nx 1.0.1: 0 keeps plume's 32 MB
  return uint64_t(REXCVAR_GET(sasrt_region_cpu_reserve_mb)) << 20;
}
uint32_t MemoryLowMarkMb() {
  return uint32_t(REXCVAR_GET(sasrt_memory_low_mb));  // (kInitOnly: port 1446)
}

uint64_t StreamCacheMaxBytes(uint64_t renut_max) {
  uint64_t cap = REXCVAR_GET(banjo_renut_memory_policy) ? uint64_t(REXCVAR_GET(banjo_renut_stream_cache_mb)) << 20 : renut_max;
  if (MemoryCritical()) [[unlikely]]  // sasrt-nx (2026-11-09, sasrt_memory_governor; port 58)
    cap = std::min<uint64_t>(cap, uint64_t(48) << 20);
  else if (MemoryLow()) [[unlikely]]
    cap = std::min<uint64_t>(cap, uint64_t(96) << 20);
  return cap;
}

uint64_t StreamCacheIdleFrames(uint64_t renut_frames) {
  return REXCVAR_GET(banjo_renut_memory_policy) ? uint64_t(REXCVAR_GET(banjo_renut_stream_cache_idle_s)) * 30
                                                : renut_frames;
}

uint32_t UploadTrimResets(uint32_t renut_resets, uint32_t frames_in_flight) {
  if (!REXCVAR_GET(banjo_renut_memory_policy))
    return renut_resets;
  if (MemoryLow())  // sasrt-nx (2026-11-09, sasrt_memory_governor; port 58): a heavy frame's chunks go at the next reset
    return 1;
  return std::max<uint32_t>(1, uint32_t(REXCVAR_GET(banjo_renut_upload_trim_frames)) / std::max<uint32_t>(frames_in_flight, 1));
}

void CountReserveEviction(uint64_t textures) {
  g_reserve_evicted.fetch_add(textures, std::memory_order_relaxed);
}

#if REX_PLATFORM_SWITCH
namespace {

// The per-draw contract under either name (banjo_gpu_nvk_draw_contract: the linked Mesa exports nfsmw-nx's).
NvkSwitchDraw *NvkDrawContract() {
  if (&nvk_switch_draw != nullptr)
    return &nvk_switch_draw;
  static const bool also_dibujo =
      EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_nvk_draw_contract));
  return also_dibujo ? &nvk_switch_dibujo : nullptr;
}

struct NvkState {
  bool logged = false, preload = false;
  bool off_warned[5] = {}, set4_off_warned = false;
  uint64_t parts[16][2] = {}, counts[13] = {}, improvements[5][4] = {}, set4[4] = {};
  bool reported = false;
};
NvkState g_nvk;

}  // namespace
#endif

#if REX_PLATFORM_SWITCH
bool g_nvk_preload = false;
#endif
[[gnu::cold, gnu::noinline]] void ControlNvkLocked() {
#if REX_PLATFORM_SWITCH
  NvkSwitchDraw *const nvk = NvkDrawContract();
  NvkSwitchSet4 *const set4 = &nvk_switch_set4;
  const bool draw_ok = nvk != nullptr && nvk->version == 1;
  const bool set4_ok = set4 != nullptr && set4->version == 1;
  const bool set4_request = REXCVAR_GET(masseffect_native_set4_differences);
  const int32_t requests[5] = {REXCVAR_GET(masseffect_native_nvk_emission) ? 1 : 0,
                               REXCVAR_GET(masseffect_native_nvk_cbufs) ? 1 : 0,
                               REXCVAR_GET(masseffect_native_nvk_dynamic) ? 1 : 0,
                               0,  // the fast set 4 path is not applied (as banjo-nx's renderer)
                               REXCVAR_GET(masseffect_native_nvk_preload) ? 1 : 0};
  if (draw_ok) {
    int32_t measure = std::max<int32_t>(0, REXCVAR_GET(masseffect_native_nvk_measure));
    if (measure > 0)
      measure = int32_t(std::bit_floor(uint32_t(measure)));  // NVK wants a power of 2
    __atomic_store_n(&nvk->measure, measure, __ATOMIC_RELAXED);
    for (size_t m = 0; m < 5; ++m)
      __atomic_store_n(&nvk->improvements[m].request, requests[m], __ATOMIC_RELAXED);
    static constexpr const char *kNames[5] = {"emission", "cbufs", "dynamic", "fast set 4", "prefetch"};
    for (size_t m = 0; m < 5; ++m) {
      if (!g_nvk.off_warned[m] && __atomic_load_n(&nvk->improvements[m].off, __ATOMIC_RELAXED) != 0) {
        g_nvk.off_warned[m] = true;
        REXLOG_ERROR("[renut] NVK per draw: MISMATCH seen by the guard of '{}' ({} differing checks; details in "
                     "rex_stderr.log). Switched off by NVK for the rest of the session: done as usual",
                     kNames[m], __atomic_load_n(&nvk->improvements[m].differences, __ATOMIC_RELAXED));
      }
    }
  }
  g_no_nvk = !draw_ok && !set4_ok;
  g_nvk_preload = draw_ok && requests[4] != 0;
  if (set4_ok) {
    __atomic_store_n(&set4->request, set4_request ? 1 : 0, __ATOMIC_RELAXED);
    if (!g_nvk.set4_off_warned && __atomic_load_n(&set4->off, __ATOMIC_RELAXED) != 0) {
      g_nvk.set4_off_warned = true;
      REXLOG_ERROR("[renut] NVK dynamic descriptors by differences: MISMATCH seen by its guard ({} cbufs wrongly "
                   "bound, each fixed in its own draw). Switched off for the rest of the session",
                   __atomic_load_n(&set4->total.differences, __ATOMIC_RELAXED));
    }
  }
  if (!g_nvk.logged) {
    g_nvk.logged = true;
    if (draw_ok) {
      REXLOG_INFO("[renut] NVK per draw (banjo_gpu_nvk_draw_contract): improvements requested (emission {}, cbufs {}, "
                  "dynamic {}, prefetch {}), measuring 1 in {} calls; dynamic descriptors by differences {}",
                  requests[0], requests[1], requests[2], requests[4], REXCVAR_GET(masseffect_native_nvk_measure),
                  set4_ok ? (set4_request ? "requested" : "not requested") : "not in this NVK");
    } else {
      REXLOG_INFO("[renut] NVK per draw: this NVK lacks the contract (or banjo_gpu_nvk_draw_contract is off): no "
                  "measurement and no improvements; dynamic descriptors by differences {}",
                  set4_ok ? (set4_request ? "requested" : "not requested") : "not in this NVK");
    }
  }
#endif
}

#if REX_PLATFORM_SWITCH
void PreloadPipeline(plume::RenderPipeline *pipeline) {
  // PRFM only: it reads and writes nothing and cannot fail (banjo-nx's renderer does the same before its binds).
  if (pipeline && vk_switch_preload_pipeline && ::renut::gpu::IsVulkan())
    vk_switch_preload_pipeline(static_cast<plume::VulkanGraphicsPipeline *>(pipeline)->vk);
}
#endif

[[gnu::cold]] void ReportNvk() {
#if REX_PLATFORM_SWITCH
  NvkSwitchDraw *const nvk = NvkDrawContract();
  if (nvk == nullptr || nvk->version != 1)
    return;
  uint64_t times[16], ticks[16], counts[13], improvements[5][4];
  for (size_t i = 0; i < 16; ++i) {
    const uint64_t v = __atomic_load_n(&nvk->parts[i].times, __ATOMIC_RELAXED);
    const uint64_t t = __atomic_load_n(&nvk->parts[i].ticks, __ATOMIC_RELAXED);
    times[i] = v - g_nvk.parts[i][0];
    ticks[i] = t - g_nvk.parts[i][1];
    g_nvk.parts[i][0] = v;
    g_nvk.parts[i][1] = t;
  }
  for (size_t i = 0; i < 13; ++i) {
    const uint64_t c = __atomic_load_n(&nvk->counts[i], __ATOMIC_RELAXED);
    counts[i] = c - g_nvk.counts[i];
    g_nvk.counts[i] = c;
  }
  for (size_t m = 0; m < 5; ++m) {
    const uint64_t c[4] = {__atomic_load_n(&nvk->improvements[m].uses, __ATOMIC_RELAXED),
                           __atomic_load_n(&nvk->improvements[m].validated, __ATOMIC_RELAXED),
                           __atomic_load_n(&nvk->improvements[m].differences, __ATOMIC_RELAXED),
                           __atomic_load_n(&nvk->improvements[m].no_check, __ATOMIC_RELAXED)};
    for (size_t k = 0; k < 4; ++k) {
      improvements[m][k] = c[k] - g_nvk.improvements[m][k];
      g_nvk.improvements[m][k] = c[k];
    }
  }
  if (!g_nvk.reported) {  // the first call takes the starting point
    g_nvk.reported = true;
    return;
  }
  const uint64_t tps = __atomic_load_n(&nvk->ticks_per_second, __ATOMIC_RELAXED);
  const double us_tick = tps ? 1e6 / double(tps) : 0.0;
  const uint64_t draws = counts[0];
  auto part = [&](size_t i) {
    return fmt::format("{:.2f} [{:.2f}]", times[i] ? double(ticks[i]) * us_tick / double(times[i]) : 0.0,
                       draws ? double(ticks[i]) * us_tick / double(draws) : 0.0);
  };
  if (draws) {
    REXLOG_INFO("[renut] NVK parts (us per measured call [us per measured draw]; {} measured draws): whole draw {} | "
                "push desc {} | dynamic {} | shaders {} | cbufs {} | emit {} | BindPipeline: shaders {} state copy {} "
                "| sets {} (root {} dirty {}) | root table {} | new chunk {} | BindVertexBuffers {}",
                draws, part(0), part(1), part(2), part(4), part(5), part(6), part(7), part(9), part(10), part(11),
                part(12), part(13), part(14), part(15));
  }
  static constexpr size_t kShown[4] = {0, 1, 2, 4};
  static constexpr const char *kNames[5] = {"emission", "cbufs", "dynamic", "fast set 4", "prefetch"};
  std::string text;
  for (const size_t m : kShown) {
    const char *state = __atomic_load_n(&nvk->improvements[m].off, __ATOMIC_RELAXED) != 0 ? "SWITCHED OFF by the guard"
                        : __atomic_load_n(&nvk->improvements[m].request, __ATOMIC_RELAXED) == 0 ? "not requested"
                                                                                           : "on";
    text += fmt::format(" | {} ({}): {} uses, {} checked equal, {} differing, {} unchecked", kNames[m], state,
                        improvements[m][0], improvements[m][1], improvements[m][2], improvements[m][3]);
  }
  if (NvkSwitchSet4 *const set4 = &nvk_switch_set4; set4 != nullptr && set4->version == 1) {
    const uint64_t c[4] = {__atomic_load_n(&set4->total.bindings_difference, __ATOMIC_RELAXED),
                           __atomic_load_n(&set4->total.cbufs_saved, __ATOMIC_RELAXED),
                           __atomic_load_n(&set4->total.checks, __ATOMIC_RELAXED),
                           __atomic_load_n(&set4->total.differences, __ATOMIC_RELAXED)};
    text += fmt::format(" | dynamic descriptors by differences ({}): {} binds, {} cbuf rebinds saved, {} checked, {} "
                        "differing",
                        __atomic_load_n(&set4->off, __ATOMIC_RELAXED) ? "SWITCHED OFF by the guard"
                        : __atomic_load_n(&set4->request, __ATOMIC_RELAXED) > 0 ? "on" : "not requested",
                        c[0] - g_nvk.set4[0], c[1] - g_nvk.set4[1], c[2] - g_nvk.set4[2], c[3] - g_nvk.set4[3]);
    for (size_t k = 0; k < 4; ++k)
      g_nvk.set4[k] = c[k];
  }
  REXLOG_INFO("[renut] NVK improvements (last 10 s){}", text);
#endif
}


std::atomic<bool> g_trace_frame{false};  // banjo-nx (2026-10-19): read inline by ResolveTraceOn
namespace {
std::chrono::steady_clock::time_point g_trace_last{};
}  // namespace

void ResolveTraceFrameStart() {
  // S4ep2-XBLA-nx (s4ep2_frame_capture; render/draw.cpp): a capture frame is a traced frame (the full draw path, the
  // [trace] lines). Nothing with the key off (the call returns at once).
  if (::renut::gpu::S4CaptureFrameBoundaryLocked()) [[unlikely]] {
    g_trace_frame.store(true, std::memory_order_relaxed);
    REXLOG_INFO("[trace] frame start (capture)");
    return;
  }
  if (!REXCVAR_GET(banjo_renut_diag_resolve_trace)) {
    g_trace_frame.store(false, std::memory_order_relaxed);
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (g_trace_frame.load(std::memory_order_relaxed)) {
    g_trace_frame.store(false, std::memory_order_relaxed);
    REXLOG_INFO("[trace] frame end");
  } else if (g_trace_last == std::chrono::steady_clock::time_point{} ||
             now - g_trace_last >= std::chrono::seconds(30)) {
    g_trace_last = now;
    g_trace_frame.store(true, std::memory_order_relaxed);
    REXLOG_INFO("[trace] frame start");
  }
}


int DiagBuildDelayMs() {
  return REXCVAR_GET(banjo_renut_diag_build_delay_ms);
}


uint64_t PmullHash(const void *data, size_t size, uint64_t seed) {
#if BANJO_PMULL_FINGERPRINT
  return pmull_fingerprint::Fingerprint(static_cast<const uint8_t *>(data), size, seed);
#else
  return XXH3_64bits_withSeed(data, size, seed);
#endif
}

// Port 431 (renut_name_host_threads): after the thread's own priority and core, so a named entry of
// switch_thread_priorities / switch_thread_cores (none in the base's tomls) is applied over them, as for the guest's.
void NameHostThread(const char *name) {
#if REX_PLATFORM_SWITCH
  if (REXCVAR_GET(renut_name_host_threads) && name)  // (kInitOnly: port 1446)
    RexSwitchPerfSetThreadName(threadGetCurHandle(), name);
#else
  (void)name;
#endif
}

void OnRenderThreadStart() {
  LatchTuning();  // banjo-nx (2026-10-27): before any draw reads the switches (Latch's plain load)
#if REX_PLATFORM_SWITCH
  const bool priority_ok = RexSwitchSetCurrentThreadPriorityOk(kRenderThreadPriority);
  const int32_t core = REXCVAR_GET(banjo_ring_core);
  const bool core_ok = core < 0 || RexSwitchPinCurrentThreadToCore(int(core));
  NameHostThread("renut render");  // port 431
  REXLOG_INFO("[renut] render thread at priority 0x{:X}{}, {} (banjo_ring_core), now on core {}",
              kRenderThreadPriority, priority_ok ? "" : " (NOT accepted)",
              core < 0 ? std::string("not pinned")
                       : fmt::format("pinned to core {}{}", core, core_ok ? "" : " (NOT accepted)"),
              RexSwitchCurrentCore());
  // banjo-nx (2026-10-27): the four-core mode's state (sdk/src/core/threading_switch.h).
  {
    char cores[384];
    RexSwitchSystemCoreDescribe(cores, sizeof(cores));
    REXLOG_INFO("[banjo] system core: {}", cores);
  }
#endif
}

// Port 1800 (renut_direct): on the thread that queues the first work, in place of the above: its core and priority stay as they are.
[[gnu::cold]] void OnDirectStart() {
  LatchTuning();
#if REX_PLATFORM_SWITCH
  char cores[384];
  RexSwitchSystemCoreDescribe(cores, sizeof(cores));
  REXLOG_INFO("[banjo] system core: {}", cores);
#endif
}

// ssasr-nx (2026-11-27, the thread batch T1): the submit worker (backend/render_thread.cpp SubmitRun).
[[gnu::cold]] void OnSubmitWorkerStart(int32_t core) {
#if REX_PLATFORM_SWITCH
  const bool priority_ok = RexSwitchSetCurrentThreadPriorityOk(kRenderThreadPriority);
  const bool core_ok = core < 0 || RexSwitchPinCurrentThreadToCore(int(core));
  NameHostThread("renut submit");  // port 431
  REXLOG_INFO("[renut] submit worker at priority 0x{:X}{}, {} (ssasr_submit_worker_core), now on core {}",
              kRenderThreadPriority, priority_ok ? "" : " (NOT accepted)",
              core < 0 ? std::string("not pinned")
                       : fmt::format("pinned to core {}{}", core, core_ok ? "" : " (NOT accepted)"),
              RexSwitchCurrentCore());
#else
  (void)core;
#endif
}

int BackgroundThreadPriority() { return kBackgroundPriority; }  // blur-nx (2026-11-18, #11)
#if REX_PLATFORM_SWITCH
namespace {
// Port 431: "rnbg <what>" (Theft4-NX's names; 31 characters at most, the profiler's slot).
[[gnu::cold]] void NameBackgroundThread(const char *what) {
  NameHostThread(fmt::format("rnbg {}", what ? what : "").substr(0, 31).c_str());
}
}  // namespace
#endif
[[gnu::cold]] void OnBackgroundThreadStart(const char *what) {
#if REX_PLATFORM_SWITCH
  const bool priority_ok = RexSwitchSetCurrentThreadPriorityOk(kBackgroundPriority);
  // sasrt-nx (2026-11-22): the compile threads by sasrt_compile_threads_core; the ring cleaner (not a compile) stays
  // where banjo_system_core_compiles places it
  if (REXCVAR_GET(sasrt_compile_threads_core) != -2 && std::string_view(what) != "ring cleaner") {
    const int32_t key_core = REXCVAR_GET(sasrt_compile_threads_core);
    const bool place_ok = PlaceCompileThreadByKey();
    NameBackgroundThread(what);  // port 431
    REXLOG_INFO("[renut] {} at priority 0x{:X}{}, {}{} (sasrt_compile_threads_core)", what, kBackgroundPriority,
                priority_ok ? "" : " (NOT accepted)",
                key_core < 0 ? fmt::format("floating on every core of the process (mask 0x{:X})", RexSwitchProcessCoreMask())
                             : fmt::format("pinned to core {}", key_core),
                place_ok ? "" : " (NOT accepted)");
    return;
  }
  const int32_t core = BackgroundCore();  // banjo-nx (2026-10-27): the system core when there is one
  const bool core_ok = core < 0 || RexSwitchPinCurrentThreadToCore(int(core));
  NameBackgroundThread(what);  // port 431
  REXLOG_INFO("[renut] {} at priority 0x{:X}{}, {} (banjo_background_compile_core / banjo_system_core_compiles)",
              what, kBackgroundPriority,
              priority_ok ? "" : " (NOT accepted)",
              core < 0 ? std::string("not pinned")
                       : fmt::format("pinned to core {}{}", core, core_ok ? "" : " (NOT accepted)"));
#else
  (void)what;
#endif
}

void OnPrebuildWorkerStart() {
  OnBackgroundThreadStart("pipeline prebuild worker");
}

// Port 171 (from fnxf_xiii, its note of 2026-11-05): render/textures.cpp's untile helpers, at the render thread's
// priority on cores 0 and 2 (fnxf_xiii tried the main thread's 0x3B on core 0: no gain, and a helper that lost core 0
// to main held the run's end).
[[gnu::cold]] void OnCopyHelperStart(uint32_t index) {
#if REX_PLATFORM_SWITCH
  const int core = index == 0 ? 0 : 2;
  const int priority = int(kRenderThreadPriority);
  const bool priority_ok = RexSwitchSetCurrentThreadPriorityOk(priority);
  const bool core_ok = RexSwitchPinCurrentThreadToCore(core);
  NameHostThread(fmt::format("renut untile {}", index).c_str());  // port 431
  REXLOG_INFO("[renut] untile helper {} at priority 0x{:X}{}, core {}{}", index, priority,
              priority_ok ? "" : " (NOT accepted)", core, core_ok ? "" : " (NOT accepted)");
#else
  (void)index;
#endif
}

uint32_t PrebuildReleaseSeconds() {
  static const uint32_t s = uint32_t(std::max(0, int(REXCVAR_GET(banjo_renut_prebuild_release_s))));
  // sasrt-nx (2026-11-09, sasrt_memory_governor; port 58): prebuilt pipelines no draw took for 10 s go while memory is low
  // (3,080 of 3,617 were held unused in SASRT's docked race's load; a draw that asks for one builds it again)
  return s && MemoryLow() ? std::min<uint32_t>(s, 10) : s;
}

uint32_t PrebuildWorkers(uint32_t renut_count) {
#if REX_PLATFORM_SWITCH
  (void)renut_count;
  return uint32_t(std::clamp<int32_t>(REXCVAR_GET(banjo_prewarm_threads), 1, 3));
#else
  return renut_count;
#endif
}

// Port 680 (prototype-nx, 2026-12-07; the Switch): the fallback was a std::thread, whose creation fails the same way on
// the Switch and throws std::system_error, which nothing catches: the process ended (pthread_create's ENOMEM for 64 KB
// stacks). With the key: pthread_create tried again a few times (a failure seen once, transient), then libnx's
// threadCreate at the caller's priority, then (audit) the old std::thread for an essential thread, nothing for one the
// caller calls optional. false: pthread_create once, then a std::thread, as before.
REXCVAR_DEFINE_BOOL(renut_thread_start_fallback, true, "Renut",
                    "Port 680 (prototype-nx; Switch): a helper thread that pthread_create cannot make is retried "
                    "(5 times, 20 ms apart), then made with libnx's threadCreate, then a std::thread as before (an optional "
                    "thread: given up and logged). false: a std::thread after one failure, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

[[gnu::cold]] bool StartLongLivedThread(void (*fn)(), size_t stack_bytes, bool optional) {
#if REX_PLATFORM_SWITCH
  const bool retry = REXCVAR_GET(renut_thread_start_fallback);
  int error = 0;
  for (int attempt = 0; attempt < (retry ? 5 : 1); ++attempt) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack_bytes);
    pthread_t thread;
    error = pthread_create(
        &thread, &attr, [](void *arg) -> void * {
          reinterpret_cast<void (*)()>(arg)();
          return nullptr;
        },
        reinterpret_cast<void *>(fn));
    pthread_attr_destroy(&attr);
    if (!error) {
      if (attempt)
        REXLOG_WARN("[renut] thread creation took {} attempts ({} KB stack)", attempt + 1, stack_bytes >> 10);
      return true;
    }
    if (!retry)
      break;
    svcSleepThread(20'000'000ull);
  }
  if (!retry) {
    REXLOG_ERROR("[renut] thread creation failed ({}), {} KB stack: running it as a std::thread", error,
                 stack_bytes >> 10);
    new std::thread(fn);
    return true;
  }
  s32 priority = 0x2C;
  svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
  auto *thread = new ::Thread{};
  const size_t stack = (std::max<size_t>(stack_bytes, 64u << 10) + 0xFFF) & ~size_t(0xFFF);
  Result rc = threadCreate(thread, [](void *arg) { reinterpret_cast<void (*)()>(arg)(); },
                           reinterpret_cast<void *>(fn), nullptr, stack, priority, -2);
  if (R_SUCCEEDED(rc)) {
    rc = threadStart(thread);
    if (R_FAILED(rc))
      threadClose(thread);  // port 1261 (MPayne3-nx): was deleted with its stack still allocated and mapped
  }
  if (R_SUCCEEDED(rc)) {
    REXLOG_WARN("[renut] thread creation: pthread_create failed ({}) 5 times, started through threadCreate", error);
    return true;
  }
  delete thread;
  // Independent audit: an essential thread (the render thread, the submit worker: every caller but the pipeline list's
  // writer, port 1261) that is simply missing leaves the game hanging with nothing in the log but this line, where the old
  // path ended the process at the throw. Only a caller that says its thread is optional goes on without it.
  REXLOG_ERROR("[renut] thread creation failed (pthread {}, threadCreate 0x{:X}), {} KB stack: {}", error, u32(rc),
               stack_bytes >> 10, optional ? "going on without it" : "running it as a std::thread, as before");
  if (!optional) {
    new std::thread(fn);
    return true;
  }
  return false;
#else
  (void)stack_bytes;
  (void)optional;
  new std::thread(fn);  // never joined or destroyed (a joinable std::thread destroyed at exit would terminate)
  return true;
#endif
}

[[gnu::cold]] std::filesystem::path NextToExecutable(const std::string &path) {
  return rex::filesystem::PathFrom(rex::filesystem::GetExecutableFolder(), path);  // port 2072
}


// CountSharedConstants is inline in banjo_renut_tuning.h since port 54 (sasrt-nx's RT4).





bool UploadCached() {
#if REX_PLATFORM_SWITCH
  static constinit std::atomic<int8_t> on{0};
  return ::renut::gpu::LatchedSwitch(on, [] { return EnhancementActive(EnhancementGroup::kCpu, REXCVAR_GET(banjo_renut_upload_cached)); });
#else
  return false;
#endif
}

// ssasr-nx (941eac99, N18; port 388): the map is read for the census too (queued.cpp N18Report), narrowing only with
// ssasr_tags_narrow on and a map that parsed whole.
[[gnu::cold]] static void LoadTagsNarrowMap() {
  namespace native = renut::gpu::native;
  native::g_tags_narrow = false;
  native::g_narrow_tags = 0;
  std::fill(std::begin(native::g_narrow_chunks), std::end(native::g_narrow_chunks), 0);
  const std::string text = REXCVAR_GET(ssasr_tags_narrow_map);
  native::TagsNarrowMap map;
  std::string error;
  if (!native::ParseTagsNarrowMap(
          text, [](u32 offset, u32 size) { return native::TouchBits(offset, size); }, native::kTouchLines * 64, &map,
          &error)) {
    REXLOG_ERROR("[renut] ssasr_tags_narrow_map rejected ({}): every state tag stands for all 17 chunks", error);
    return;
  }
  native::g_narrow_tags = map.tags;
  std::copy(std::begin(map.chunks), std::end(map.chunks), std::begin(native::g_narrow_chunks));
  if (!REXCVAR_GET(ssasr_tags_narrow)) return;
  if (map.tags == 0) {
    REXLOG_WARN("[renut] ssasr_tags_narrow on without ssasr_tags_narrow_map: off (the map is the game's)");
    return;
  }
  native::g_tags_narrow = true;
  std::string tags;
  for (uint64_t bits = map.tags; bits; bits &= bits - 1) {
    const int t = std::countr_zero(bits);
    const int outside = std::popcount(map.chunks[t] & ~native::kStateTagChunks);
    tags += fmt::format("{}2.{} ({} chunks{})", tags.empty() ? "" : ", ", t, std::popcount(map.chunks[t]),
                        outside ? fmt::format(", {} outside the state chunks", outside) : std::string());
  }
  REXLOG_INFO("[renut] ssasr_tags_narrow: {} stand for their chunks alone (of {})", tags,
              std::popcount(native::kStateTagChunks));
}

[[gnu::cold]] void BeforeDeviceCreated() {
  g_workload_on = REXCVAR_GET(deadpool_switch_profiler_counters);  // deadpool-nx: latched once, read at every draw
  g_draw_switches.v[kDsWorkload] = 0;  // pgr4-nx (A/B 555): its table answer asked again from the latched flag
  g_draw_switches.w[kDwFastDrawTail] = 0;  // port 1421: and the fast draw's word it is a bit of
  renut::gpu::native::g_touch_compare = REXCVAR_GET(banjo_renut_touch_compare);  // banjo-nx (2026-10-26)
  renut::gpu::native::g_tags_apart = REXCVAR_GET(banjo_renut_tags_apart);
  renut::gpu::native::SyncSetterHot();  // pgr4-nx (2026-12-11, A/B 610): the setter line's copies
  LatchAaKeys();  // pgr4-nx (2026-12-11): renut_aa_* shown as SMAA's keys say where unset
  LoadTagsNarrowMap();  // ssasr-nx (941eac99, N18; port 388)
  // The two rules outside the enhancement table (no master switch), stated once.
  REXLOG_INFO("[renut] banjo_renut_exact_streams {}; banjo_renut_keep_gpu_written {}{}; banjo_renut_memory_policy {}{}",
              REXCVAR_GET(banjo_renut_exact_streams), REXCVAR_GET(banjo_renut_keep_gpu_written),
              REXCVAR_GET(banjo_renut_diag_poison_slots) ? " (TEST: banjo_renut_diag_poison_slots)" : "",
              REXCVAR_GET(banjo_renut_memory_policy),
              REXCVAR_GET(banjo_renut_memory_policy)
                  ? fmt::format(" (textures reserve {} MB, stream cache {} MB and {} s idle, upload trim {} frames)",
                                REXCVAR_GET(banjo_renut_textures_reserve_mb), REXCVAR_GET(banjo_renut_stream_cache_mb),
                                REXCVAR_GET(banjo_renut_stream_cache_idle_s), REXCVAR_GET(banjo_renut_upload_trim_frames))
                  : std::string());
  if (pmull_fingerprint::kAvailable && EnhancementActive(EnhancementGroup::kCpu, REXCVAR_GET(banjo_renut_pmull_hash))) {
    g_pmull_hash = PmullSelfTest();
    REXLOG_INFO("[renut] content hashes: {}", g_pmull_hash ? "PMULL CRC-64 (banjo_renut_pmull_hash)"
                                                           : "XXH3 (the PMULL self-test FAILED)");
  }
  if (!::renut::gpu::IsVulkan())
    return;
  g_precise_barriers_on = EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_renut_precise_barriers));
  plume::SetVulkanPreciseBarriers(g_precise_barriers_on);
  // banjo_gpu_robustness_off (package 27, from banjo-nx's renderer): Renut's pipelines without buffer and image
  // robustness, so NVK drops its two descriptor index clamps from every texture handle. Renut's indices are in range by
  // construction: bindless slots below the 8,192 of the table (unused ones point at the null texture), constant
  // registers inside the 4,096 bytes of their uniform buffer (Maxwell's constant banks return 0 past a bank's size in
  // any case), the rest raw buffer-address loads, which robustness does not cover.
  plume::SetVulkanPipelineRobustnessOff(EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_robustness_off)));
  if (!PipelineCacheOn())
    return;
  std::error_code ec;
  const std::filesystem::path folder = rex::filesystem::GetExecutableFolder() / "cache";
  std::filesystem::create_directories(folder, ec);
  const std::filesystem::path path = folder / "renut_pipelines.bin";
  // The shader package in the tag: a new one starts the file over, so entries of shaders no build has any more do not
  // pile up (banjo-nx's own cache once reached 258 MB that way). The driver checks its own version and cache UUID.
  const std::string tag = fmt::format("renut|layout {}|spirv {} {}|entries {}", g_shaderCacheLayout,
                                      g_spirvCacheCompressedSize, g_spirvCacheDecompressedSize,
                                      g_shaderCacheEntryCount);
  plume::ConfigureVulkanPipelineCache(path.string(), tag);
#if defined(__SWITCH__)
  // A save writes nothing, without asking the driver for its data, when every creation since the last one hit.
  plume::SetSwitchPipelineCacheSaveOnMiss(true);
#endif
  REXLOG_INFO("[renut] pipeline cache {} (banjo_renut_pipeline_cache), key \"{}\"", path.string(), tag);
}

[[gnu::cold]] void OnDeviceCreated(plume::RenderDevice *device) {
  if (device && ::renut::gpu::IsVulkan()) {
    const bool wanted = EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_robustness_off));
    REXLOG_INFO("[renut] pipeline robustness (banjo_gpu_robustness_off): {}",
                !wanted ? "as the device has it (key off)"
                : plume::VulkanPipelineRobustnessAvailable(device) ? "off for the game's pipelines (VK_EXT_pipeline_robustness)"
                                                                   : "as the device has it (no VK_EXT_pipeline_robustness)");
  }
  if (!device || !PipelineCacheOn())
    return;
  g_saver.device = device;
  g_saver.stop = false;
  g_saver.thread = std::thread([] {
#if REX_PLATFORM_SWITCH
    (void)RexSwitchSetCurrentThreadPriorityOk(kBackgroundPriority);
    const int32_t core = REXCVAR_GET(banjo_background_compile_core);
    if (REXCVAR_GET(sasrt_compile_threads_core) != -2)  // sasrt-nx (2026-11-22)
      (void)PlaceCompileThreadByKey();
    else if (core >= 0)
      (void)RexSwitchPinCurrentThreadToCore(int(core));
#endif
    std::unique_lock lock(g_saver.mutex);
    // banjo_renut_cache_save_quiet (package 28): a save once the compiling has stopped for 15 s (a level loaded, a
    // scene shown), at most once a minute, or after 5 minutes of compiling without such a pause.
    const bool quiet = EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_renut_cache_save_quiet));
    uint64_t saved_builds = g_pipelines_built.load(std::memory_order_relaxed);
    int64_t last_save = SteadyMs();
    for (;;) {
      if (g_saver.cv.wait_for(lock, std::chrono::seconds(quiet ? 5 : 60), [] { return g_saver.stop; }))
        return;
      lock.unlock();
      if (!quiet) {
        SaveNow("new pipelines in the last minute");
      } else {
        const uint64_t builds = g_pipelines_built.load(std::memory_order_relaxed);
        const int64_t now = SteadyMs();
        const int64_t since_build = now - g_last_build_ms.load(std::memory_order_relaxed);
        if (builds != saved_builds && now - last_save >= 60000 && (since_build >= 15000 || now - last_save >= 300000)) {
          SaveNow(since_build >= 15000 ? "no pipeline built for 15 s" : "5 minutes of compiling");
          saved_builds = builds;
          last_save = now;
        }
      }
      lock.lock();
    }
  });
}

void BeforeDeviceDestroyed() {
  record::Shutdown();  // banjo-nx (package 28b): the record worker has played everything and stopped
  if (!g_saver.thread.joinable())
    return;
  {
    std::lock_guard lock(g_saver.mutex);
    g_saver.stop = true;
  }
  g_saver.cv.notify_all();
  g_saver.thread.join();
  SaveNow("exit");
}

// banjo-nx (2026-10-19, CPU proposal 5): the per-draw switches, latched once (the cvars are final by the first draw,
// as the function-local statics they replace assumed); the A/B word stays a live relaxed load (a plain load on
// ARM).
constinit Latched g_latched;
std::atomic<bool> g_latched_ready{false};

void LatchTuning() {
  static std::once_flag once;
  std::call_once(once, [] {
  g_latched.bool_spec = ::renut::gpu::UsesVulkanBindings() && EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_bool_spec));
  g_latched.tess_grid = EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_tess_grid));
  g_latched.depth_only = EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_depth_only));
  g_latched.fetch_spec = ::renut::gpu::UsesVulkanBindings() && EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_fetch_spec));
  g_latched.output_trim = ::renut::gpu::UsesVulkanBindings() && EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_output_trim));
  g_latched.depth_words_view = EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_depth_words_view));
  g_latched.tess_spec = REXCVAR_GET(banjo_deko3d_tess_spec);
  g_latched.alpha_spec = REXCVAR_GET(banjo_deko3d_alpha_spec);
  g_latched.draw_resolves = REXCVAR_GET(banjo_deko3d_draw_resolves);
  g_latched.resolve_skip = REXCVAR_GET(banjo_renut_resolve_skip);
  g_latched.depth_words_lazy = REXCVAR_GET(banjo_renut_depth_words_lazy);
  g_latched.depth_handover = REXCVAR_GET(banjo_deko3d_depth_handover);
  g_latched.depth24 = REXCVAR_GET(banjo_deko3d_depth24);
  g_latched.push_constants = REXCVAR_GET(banjo_deko3d_push_constants);
  g_latched.kick_submit = REXCVAR_GET(banjo_deko3d_kick_submit);
  g_latched.late_input = REXCVAR_GET(banjo_late_input);
  g_latched.ring_cleaner = REXCVAR_GET(banjo_deko3d_ring_cleaner);
  g_latched.push_constants_verify = REXCVAR_GET(banjo_deko3d_push_constants_verify);
  g_latched.diag_gpu_shaders = REXCVAR_GET(banjo_renut_diag_gpu_shaders);
  g_latched.diag_trim_poison = REXCVAR_GET(banjo_renut_diag_trim_poison);
  g_latched.half_pixel_offset = REXCVAR_GET(banjo_renut_half_pixel_offset);
  g_latched.point_minmax_radius = REXCVAR_GET(banjo_renut_point_minmax_radius);
  g_latched.depth_words_stencil = REXCVAR_GET(banjo_renut_depth_words_stencil);
  g_latched.alpha_to_mask_test = REXCVAR_GET(banjo_renut_alpha_to_mask_test);
  g_latched.blend_skip = ::renut::gpu::UsesVulkanBindings() && REXCVAR_GET(banjo_renut_blend_skip) && EnhancementActive(EnhancementGroup::kNonCpu, REXCVAR_GET(banjo_gpu_blend_skip));
  g_latched.exact_streams = REXCVAR_GET(banjo_renut_exact_streams);
  g_latched.keep_gpu_written = REXCVAR_GET(banjo_renut_keep_gpu_written);
  g_latched.poison_slots = REXCVAR_GET(banjo_renut_diag_poison_slots);
  g_latched.shared_dedupe = EnhancementActive(EnhancementGroup::kCpu, REXCVAR_GET(banjo_renut_shared_dedupe));
  g_latched.queue_notify_idle = EnhancementActive(EnhancementGroup::kCpu, REXCVAR_GET(banjo_renut_queue_notify_idle));
  g_latched.neon_swap = EnhancementActive(EnhancementGroup::kCpu, REXCVAR_GET(banjo_renut_neon_swap));
  g_latched.capture_pool = EnhancementActive(EnhancementGroup::kCpu, REXCVAR_GET(banjo_renut_capture_pool));
  g_latched.push_point_only = EnhancementActive(EnhancementGroup::kCpu, REXCVAR_GET(banjo_renut_push_point_only));
  g_latched.pipeline_memo = REXCVAR_GET(banjo_renut_pipeline_memo);
  g_latched.cpu_memos = REXCVAR_GET(banjo_renut_cpu_memos);
  g_latched.store_cards = REXCVAR_GET(banjo_renut_store_cards) && g_banjo_store_cards;
  g_latched.store_cards_verify = g_latched.store_cards && REXCVAR_GET(banjo_renut_store_cards_verify);
  // bangaio-nx (2026-10-29): the delta chain's (backend/queued.cpp); verify only with the deltas, as before.
  g_latched.deltas_narrow = REXCVAR_GET(banjo_renut_snapshot_deltas_narrow);
  g_latched.deltas_verify = REXCVAR_GET(banjo_renut_snapshot_deltas) && REXCVAR_GET(banjo_renut_snapshot_deltas_verify);
  g_latched.neon_compare = REXCVAR_GET(banjo_renut_neon_compare);
  g_latched.capture_batches = REXCVAR_GET(banjo_renut_capture_batches);
  g_latched.small_captures = REXCVAR_GET(banjo_renut_small_captures);
  g_latched.delta_masks = REXCVAR_GET(banjo_renut_delta_masks);
  g_latched.delta_prefetch = REXCVAR_GET(banjo_renut_delta_prefetch);
  g_latched.color_handover = REXCVAR_GET(banjo_deko3d_color_handover);
  g_latched.expand_alias = REXCVAR_GET(blur_renut_expand_alias);
  g_latched.resolve_keep_dest = REXCVAR_GET(blur_renut_resolve_keep_dest);
  g_latched.occlusion_queries = REXCVAR_GET(blur_renut_occlusion_queries);
  g_latched.stack_surface_headers = REXCVAR_GET(blur_renut_stack_surface_headers);
  g_latched.sample_grid_resolve = REXCVAR_GET(blur_renut_sample_grid_resolve);
  g_latched.surface_size_guard = REXCVAR_GET(blur_renut_surface_size_guard);
  g_latched.wipe_overwritten = REXCVAR_GET(blur_renut_wipe_overwritten);
  g_latched.resolve_exp_bias = REXCVAR_GET(blur_renut_resolve_exp_bias);
  g_latched.depth_slices = REXCVAR_GET(ssasr_renut_depth_slices);
  g_latched.ms_slice_resolve = REXCVAR_GET(blur_renut_ms_slice_resolve);
  g_latched.edram_inherit = REXCVAR_GET(blur_renut_edram_inherit);
  g_latched.scanout_handover = REXCVAR_GET(banjo_deko3d_scanout_handover);
  g_latched.depth_handover_sampled = REXCVAR_GET(banjo_deko3d_depth_handover_sampled);
  g_latched.depth_read_layout = REXCVAR_GET(banjo_deko3d_depth_read_layout);
  g_latched.resolve_keeps_target = REXCVAR_GET(banjo_deko3d_resolve_keeps_target);
  g_latched.present_no_pow = REXCVAR_GET(banjo_renut_present_no_pow);
  g_latched.present_texel_load = REXCVAR_GET(banjo_renut_present_texel_load);
  g_latched.gamma_upload_once = REXCVAR_GET(banjo_renut_gamma_upload_once);
  g_latched.depth_handover_readonly = REXCVAR_GET(banjo_deko3d_depth_handover_readonly);
  g_latched.depth_resolve_skip_unread = REXCVAR_GET(vivapinata_depth_resolve_skip_unread);
  // banjo-nx (2026-11-20, batch #4). Port 432 (2026-11-30; Theft4-NX's U26, renut_draw_counts_by_level): only where
  // the 10 s report's lines that read them are logged (the core logger at info or below: the global level and a
  // per-category one alike); "warn" or "error" counted for lines never written. Key off: off at "off" only, as before.
  {
    static const bool by_level = REXCVAR_GET(renut_draw_counts_by_level);
    bool logged = REXCVAR_GET(log_level) != "off";
    if (by_level) {
      if (spdlog::logger *core = rex::GetLoggerRaw(rex::log::core()))
        logged = core->should_log(spdlog::level::info);
    }
    g_latched.counts = logged && REXCVAR_GET(banjo_renut_draw_counts);
  }
  g_draw_switches.v[kDsTableOn] = REXCVAR_GET(renut_draw_switch_table) ? 1 : 0;  // pgr4-nx (A/B 544)
  g_latched_ready.store(true, std::memory_order_release);
  });
}

}  // namespace banjo::renut_gpu

// kameo-nx (2026-11-05): at the end of the file, so that the other functions keep their PGO profile.
// renut-ultimate (2026-12-14): Ryujinx ends the program at that read (it gives the guest no exception), so an emulator run of a
// build with prefetch rules needs this false (port 1155: the test skips itself there; a look-ahead that cannot be read still
// ends the program), and a build with -DRENUT_PREFETCH_AHEAD=OFF is the surer way there.
REXCVAR_DEFINE_BOOL(renut_prefetch_selftest, true, "Banjo/Enhancements",
                    "Switch: one look-ahead's read where nothing is, on purpose, at the first frame (the log says whether the "
                    "exception handler took it). Never in an emulator, which ends the program there, nor in a program "
                    "without look-aheads (port 1155). false: not tried at all");
REXCVAR_DEFINE_BOOL(renut_prefetch_selftest_rules_only, true, "Banjo/Enhancements",
                    "Switch (port 1485): renut_prefetch_selftest's \"program without look-aheads\" is one whose game code has "
                    "none; the run-ahead helper's own read, which every program holds, does not count. false: it counts, as "
                    "before, and the read is tried in every game")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_tlb_test_s, 0, "Banjo/Diagnostics",
                     "Once, this many seconds after the first report: the TLB's cost in game memory and the NRO's code, "
                     "in the log (a few hundred ms on the render thread). Only the console's numbers mean anything. 0: never");

// Port 1540 (the memory round): sdk/src/core/mem_where_switch.cpp.
REXCVAR_DEFINE_INT32(renut_mem_where, 0, "Banjo/Diagnostics",
                     "Switch, a measurement: about every this many ms (250 is meant, 100 to 5000) a thread of its own times trips to the "
                     "memory for a frame and a half. The [where] lines: what a trip costs in each half of the DRAM and while the GPU "
                     "does each of its passes (with renut_gpu_profile on), what several at once cost, what uncached memory and barriers "
                     "cost, in which of those passes the main and the draw thread run, and where in the DRAM the game's memory and the "
                     "GPU's lie. About 1 % of one core. -1: only where they lie, in two reports, no thread (the kernel lays the "
                     "heap out anew at every launch: it says whether two launches had the same). 0: off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if REX_PLATFORM_SWITCH
extern "C" unsigned RexSwitchPerfBusiest(const char* prefix);  // sdk/src/ui/switch_perf.cpp
extern "C" void RexGmLatencyTest(void (*emit)(const char*));
extern "C" uint32_t RexSpecLoadSelfTest(uint32_t count_own);  // sdk/src/core/exception_handler_switch.cpp
#endif

void BanjoTlbTestTick() {
#if REX_PLATFORM_SWITCH
  // Game-code ideas 174 to 177: the look-aheads of the prefetch rules read through guesses; one that cannot be read has to
  // give 0 and nothing else. Tried once, on purpose, at the first frame.
  static bool guessed = false;
  if (!guessed && REXCVAR_GET(renut_prefetch_selftest)) {
    guessed = true;
    const uint32_t v = RexSpecLoadSelfTest(!REXCVAR_GET(renut_prefetch_selftest_rules_only));
    if (v == 0) REXLOG_INFO("[prefetch] a look-ahead's read where nothing is: 0, and the program goes on (as it should)");
    else if (v == 0xFFFFFFFEu)  // port 1155
      REXLOG_INFO("[prefetch] the look-aheads' self-test was not tried: no look-ahead in this program, or an emulator");
    else REXLOG_ERROR("[prefetch] a look-ahead's read where nothing is gave {:08X}: the exception handler did not take it", v);
  }
  static int where_ticks = 0;
  if (const int32_t period = REXCVAR_GET(renut_mem_where); period != 0 && where_ticks < 13) {  // port 1540
    const RexMemWhereSetup setup = {period, [] { return banjo::renut_gpu::g_ab_off_plain; },
                                    [](const char* line) { REXLOG_INFO("{}", line); }, RexSwitchPerfBusiest,
#if defined(PLUME_DEKO3D)
                                    [](void* to, void (*one)(void*, uint64_t, uint64_t)) {
                                      for (const auto& [at, size] : plume::Deko3DRegionBlocks()) one(to, at, size);
                                    }
#else
                                    nullptr
#endif
    };
    ++where_ticks;
    if (period > 0 && where_ticks == 1) RexMemWhereStart(&setup);
    else if (period < 0 && (where_ticks == 1 || where_ticks == 13)) RexMemWhereMap(&setup, where_ticks == 1);
  }
  const int32_t seconds = REXCVAR_GET(banjo_tlb_test_s);
  if (seconds <= 0) return;
  static const auto first = std::chrono::steady_clock::now();
  static bool done = false;
  if (done || std::chrono::steady_clock::now() - first < std::chrono::seconds(seconds)) return;
  done = true;
  RexGmLatencyTest([](const char* line) { REXLOG_INFO("{}", line); });
#endif
}

// blur-nx (2026-11-18, the Renut host batch: gpu/host_batch.h; docs/renut-host-ideas-25-1118.md). Each switch is exact
// (the same pixels) and an in-run A/B target (host_batch::kAbBase + its item); the census is a diagnostic.
REXCVAR_DEFINE_BOOL(blur_renut_record_skip_unused, true, "Banjo/Enhancements",
                    "blur-nx (#1, #2; A/B 230): while banjo_renut_replay_inherits is on, NewOp builds no resource "
                    "objects (banjo_renut_resource_objects) and no slot extents (banjo_renut_record_extents): a replay "
                    "with inherited words uses neither (Blur: every replay)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_inherit_by_chunk, true, "Banjo/Enhancements",
                    "blur-nx (#3; A/B 231): a replayed op's inherited words are put back from the running device only "
                    "in the chunks the op applied (ApplyState writes no other), not every inherited run at every op")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_whole_repeat, true, "Banjo/Enhancements",
                    "blur-nx (#4; A/B 232): a draw whose streams, index buffer, shader and layout are the draw before's, "
                    "in the same kick and frame and with no export pending, takes that draw's whole-buffer copies "
                    "without WholeGeometryTry's probes and lookups (their proofs and uses were made by that draw)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(blur_renut_ring_cleaner_priority, 0x2D, "Banjo/Enhancements",
                     "blur-nx (#11; A/B 233): the upload ring cleaner's priority on the background core (0x2D: above "
                     "the game threads' 0x3B, below the render thread and audio), so that it cleans the ranges before "
                     "the submit needs them instead of the render thread taking them over. 0: the background priority")
    .range(0, 0x3F)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_inherit_runs_words, true, "Banjo/Enhancements",
                    "blur-nx (#13; A/B 234): BuildInheritRuns works on the set-word bitmap a 32-bit word at a time")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_fast_pipeline_two_way, true, "Banjo/Enhancements",
                    "blur-nx (#16; A/B 235): the fast path's pipeline cache looks in two neighbouring entries (the "
                    "older one replaced on a miss), not one: its conflicts each made the key and looked it up again")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_provisional_key_kept, true, "Banjo/Enhancements",
                    "blur-nx (#18; A/B 237): a pipeline cache entry with this draw's inputs from an earlier prebuild "
                    "epoch is looked up again with the key it holds (made from the same inputs), not a new MakeKey")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_wake_batch_all, false, "Banjo/Enhancements",
                    "blur-nx (#28; A/B 238): command buffer runs and resolves wake a sleeping render thread as draws do "
                    "(once banjo_renut_wake_batch items wait; it looks every 2 ms anyway), not at once. The same "
                    "commands; the Game Master makes fewer wake calls, the render thread may start an item up to 2 ms "
                    "later")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_viewport_memo, true, "Banjo/Enhancements",
                    "blur-nx (#32; A/B 239): ComputeViewport keeps its last eight answers by their inputs, not one")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_mesh_gen_whole_only, true, "Banjo/Enhancements",
                    "blur-nx (#36, found on the way; A/B 240): a cached copy's drop raises the mesh objects' generation "
                    "(voiding every one of them) only when the copy is a whole buffer's, which alone mesh objects, "
                    "geometry objects and the whole-repeat answer hold; range copies' drops left them all to miss")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_host_batch_verify, false, "Banjo/Debug",
                    "blur-nx (2026-11-18, the Renut host batch): #3's restored image checked to hold every inherited "
                    "run of the running device after each op, #13's runs made both ways and compared, #32's kept "
                    "viewports computed again and compared; differences counted and logged (the first 16)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(blur_renut_diag_batch_census, false, "Banjo/Diagnostics",
                    "blur-nx (2026-11-18, the Renut host batch's census): one 10 s line of counts for the batch's "
                    "questions (inherited bytes, repeated geometry and texture sets, resolves, uploads, fence waits, "
                    "conversions by kind, draws without field changes, op growth, stack headers, wakes, the record "
                    "lock, immediate draws, setter calls). A load and a store a count when on")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu::host_batch {
constinit Switches g_switches;
std::atomic<uint64_t> g_count[kCountCount];
void LatchSwitches() {
  Switches &s = g_switches;  // port 1441: a byte is written once, whole; one not written yet reads as not latched
  s.on[kSkipUnused] = REXCVAR_GET(blur_renut_record_skip_unused);
  s.on[kInheritByChunk] = REXCVAR_GET(blur_renut_inherit_by_chunk);
  s.on[kWholeRepeat] = REXCVAR_GET(blur_renut_whole_repeat);
  s.on[kCleanerPriority] = REXCVAR_GET(blur_renut_ring_cleaner_priority) > 0;
  s.on[kInheritWords] = REXCVAR_GET(blur_renut_inherit_runs_words);
  s.on[kPipelineTwoWay] = REXCVAR_GET(blur_renut_fast_pipeline_two_way);
  s.on[kProvisionalKey] = REXCVAR_GET(blur_renut_provisional_key_kept);
  s.on[kWakeBatchAll] = REXCVAR_GET(blur_renut_wake_batch_all);
  s.on[kViewportMemo] = REXCVAR_GET(blur_renut_viewport_memo);
  s.on[kMeshGenWhole] = REXCVAR_GET(blur_renut_mesh_gen_whole_only);
  s.on[kRemoved17] = false;
  s.verify = REXCVAR_GET(blur_renut_host_batch_verify);
}
void SetThisThreadPriority(int priority) {
#if REX_PLATFORM_SWITCH
  (void)RexSwitchSetCurrentThreadPriorityOk(priority);
#else
  (void)priority;
#endif
}
int BackgroundPriority() { return banjo::renut_gpu::BackgroundThreadPriority(); }
int CleanerPriority() {
  static const int p = REXCVAR_GET(blur_renut_ring_cleaner_priority);
  return p;
}
#if !defined(RENUT_DIAG_CENSUS_OFF)
bool CensusOn() {
  static const bool on = REXCVAR_GET(blur_renut_diag_batch_census);
  return on;
}
#endif
[[gnu::cold]] void VerifyDiffer(const char *what) {
  static std::atomic<uint32_t> logged{0};
  static std::atomic<uint64_t> total{0};
  const uint64_t n = total.fetch_add(1, std::memory_order_relaxed) + 1;
  if (logged.fetch_add(1, std::memory_order_relaxed) < 16 || (n & 1023) == 0)
    REXLOG_WARN("[renut] blur_renut_host_batch_verify: {} ({} differences so far)", what, n);
}
uint64_t Ticks() {
#if defined(__SWITCH__)
  return armGetSystemTick();
#else
  return uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
#endif
}
namespace {
struct UploadNote {
  uint32_t va = 0, width = 0, height = 0, format = 0;
  uint64_t count = 0, bytes = 0;
};
std::mutex g_upload_mutex;
UploadNote g_uploads[32];
double TickMs() {
#if defined(__SWITCH__)
  return 1000.0 / double(armGetSystemTickFreq());
#else
  return 1000.0 * double(std::chrono::steady_clock::period::num) / double(std::chrono::steady_clock::period::den);
#endif
}
}  // namespace
void NoteUpload(uint32_t guest_va, uint32_t width, uint32_t height, uint32_t format, uint64_t bytes) {
  if (!CensusOn())
    return;
  std::lock_guard lock(g_upload_mutex);
  UploadNote *free_slot = nullptr, *least = &g_uploads[0];
  for (UploadNote &n : g_uploads) {
    if (n.count && n.va == guest_va && n.width == width && n.height == height && n.format == format) {
      ++n.count;
      n.bytes += bytes;
      return;
    }
    if (!n.count && !free_slot)
      free_slot = &n;
    if (n.count < least->count)
      least = &n;
  }
  UploadNote &n = free_slot ? *free_slot : *least;  // (full: the least uploaded one goes)
  n = {guest_va, width, height, format, 1, bytes};
}
[[gnu::cold]] std::string Report(double seconds) {
  if (!CensusOn() || seconds <= 0.0)
    return {};
  uint64_t c[kCountCount];
  for (uint32_t i = 0; i < kCountCount; ++i)
    c[i] = g_count[i].exchange(0, std::memory_order_relaxed);
  const double ms = TickMs();
  const auto per_s = [seconds](uint64_t v) { return double(v) / seconds; };
  const auto pct = [](uint64_t part, uint64_t whole) { return whole ? 100.0 * double(part) / double(whole) : 0.0; };
  std::string line = fmt::format(
      "host batch census (blur_renut_diag_batch_census), a second: #3 inherited words {:.0f} ops, {:.1f} KB as "
      "before, {:.1f} KB by chunk; #4 whole geometry {:.0f} tries, {:.1f} % the draw before's; #5 texture fills "
      "{:.0f}, {:.1f} % as the call before, {:.1f} % as one of the 16 before; #6 resolves {:.0f}, {:.2f} ms finding "
      "the destination, {:.2f} ms their work; #7 texture uploads {:.0f} ({:.1f} MB); #8 fence waits {:.0f} ({:.2f} "
      "ms), {:.0f} of them kicked their own work; #12 conversions: whole {:.1f} KB, range {:.1f} KB, up {:.1f} KB; "
      "#19 fast draws {:.0f}, {:.1f} % without a field changed; #20 ops {:.0f}, {:.0f} grew their vector; #21 {:.0f} "
      "captured stack headers; #28 wakes {:.0f} by draws, {:.0f} by others ({:.2f} ms), record lock waits {:.0f} "
      "({:.2f} ms); #29 immediate draws {:.0f} ({:.2f} ms queueing); #35 setter calls {:.0f}",
      per_s(c[kRestoreOps]), per_s(c[kRestoreBytesAll]) / 1024.0, per_s(c[kRestoreBytesChunk]) / 1024.0,
      per_s(c[kWholeTries]), pct(c[kWholeRepeats], c[kWholeTries]), per_s(c[kTextureSetCalls]),
      pct(c[kTextureSetSame], c[kTextureSetCalls]), pct(c[kTextureSetSeen], c[kTextureSetCalls]),
      per_s(c[kResolveCalls]), double(c[kResolveTicksDest]) * ms / seconds, double(c[kResolveTicksWork]) * ms / seconds,
      per_s(c[kUploadCalls]), per_s(c[kUploadBytes]) / 1048576.0, per_s(c[kFenceWaits]),
      double(c[kFenceWaitTicks]) * ms / seconds, per_s(c[kFenceWaitsKicked]), per_s(c[kConvertWholeBytes]) / 1024.0,
      per_s(c[kConvertRangeBytes]) / 1024.0, per_s(c[kConvertUpBytes]) / 1024.0, per_s(c[kFastDraws]),
      pct(c[kFastDrawsNoFields], c[kFastDraws]), per_s(c[kOps]), per_s(c[kOpGrowths]), per_s(c[kOpsStackHeaders]),
      per_s(c[kWakesDraw]), per_s(c[kWakesOther]), double(c[kWakeTicks]) * ms / seconds, per_s(c[kRecordLockWaits]),
      double(c[kRecordLockTicks]) * ms / seconds, per_s(c[kImmediateDraws]), double(c[kImmediateTicks]) * ms / seconds,
      per_s(c[kSetterCalls]));
  {
    std::lock_guard lock(g_upload_mutex);
    UploadNote sorted[32];
    std::copy(std::begin(g_uploads), std::end(g_uploads), sorted);
    std::sort(std::begin(sorted), std::end(sorted),
              [](const UploadNote &a, const UploadNote &b) { return a.count > b.count; });
    std::string top;
    for (int i = 0; i < 8 && sorted[i].count; ++i)
      top += fmt::format(" {:08X} {}x{} format {} x{} ({:.1f} KB each);", sorted[i].va, sorted[i].width,
                         sorted[i].height, sorted[i].format, sorted[i].count,
                         double(sorted[i].bytes) / double(sorted[i].count) / 1024.0);
    if (!top.empty())
      line += "; #7 the most uploaded since the start:" + top;
  }
  return line;
}
}  // namespace renut::gpu::host_batch

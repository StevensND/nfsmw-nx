// banjo-nx (2026-10-17): Renut's renderer on plume's deko3d back end (banjo_renut_deko3d.h, docs/deko3d-renderer.md).
#include "renut_engine/gpu/backend/stage_round.h"  // port 1660
#include "renut_engine/gpu/banjo_renut_deko3d.h"

#include <algorithm>
#include <atomic>  // port 473
#include <chrono>  // S4ep2-XBLA-nx: PrepareListedVariants
#include <cinttypes>
#include <cstdio>
#include <cstdlib>  // S4ep2-XBLA-nx: PrepareListedVariants
#include <cstring>
#include <condition_variable>
#include <fstream>  // S4ep2-XBLA-nx: PrepareListedVariants
#include <mutex>
#include <thread>  // S4ep2-XBLA-nx: PrepareListedVariants
#include <string_view>
#include <unordered_map>
#include <unordered_set>  // port 525
#include <vector>

#include <unistd.h>  // ftruncate (LoadCache)

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/latched_switch.h>  // port 473
#include <rex/logging.h>
#include <zstd.h>

#include "renut_engine/gpu/backend/gpu_profile.h"
#include "renut_engine/gpu/backend/latched_switch.h"  // port 1447
#include "renut_engine/gpu/backend/video.h"  // S4ep2-XBLA-nx: PrepareListedVariants (Video::Device)
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/dksh_write_queue.h"  // port 1147
#include "renut_engine/gpu/ultimate.h"
#include "renut_engine/gpu/sasrt_gpu_round.h"  // sasrt-nx (2026-11-08)
#include "renut_engine/gpu/guest/command_buffers.h"  // banjo-nx (2026-10-28): ReleaseSpareBuffersNow
#include "renut_engine/gpu/shaders/shader_cache.h"  // banjo-nx (2026-10-22): the installed package's shader table
#if defined(__SWITCH__)
extern "C" uint32_t __nx_nv_transfermem_size;  // libnx, weak: read at nvInitialize (port 1241)
#endif

// asura-nx (v1.0.0): Deko3DOptions::vtxSlotBound. Off until checked: the attributes it makes constant read 0, where
// the zero stream's defaults (keflings_renut_missing_input_w1: w = 1) were meant (they never reach deko3d either way).
// Port 558 (watchdogs-nx, itsv1eds/watchdogs-nx at 8b9573a9, 2026-12-03): plume's Deko3DOptions::discardClears,
// warpScratchKB and uamMaxGlslKB (plume_deko3d.h says what each does).
// Port 591 (Theft4-NX U45, ffaa3ac; plume's Deko3DOptions::compileLendDrawOnly says why).
REXCVAR_DEFINE_BOOL(banjo_deko3d_compile_lend_draw_only, true, "Banjo/Renut",
                    "deko3d: a blocking shader compile raises the uam thread to the waiting thread's priority only when "
                    "that thread draws (the game stops for it); a background waiter (the pipeline prebuild worker) "
                    "lends nothing (Theft4-NX: its 0x3B lent to 13 s compiles starved a game thread on the same core, "
                    "freezes of 1-8 s). false: every blocking compile lends, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_discard_clears, true, "Banjo/Renut",
                    "deko3d: a render target renut has just made is cleared (colour 0, depth 1) instead of keeping what "
                    "its memory held: a reused target's old tiles showed through Watch Dogs' and Far Cry 4's menus as "
                    "stripes on the console. false: left as it was, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_deko3d_warp_scratch_kb, 128, "Banjo/Renut",
                     "deko3d: each GPU warp's scratch memory, KiB (32-1024), fixed at start; a shader that needs more is "
                     "not loaded and the log says so. 128 (about 16 MB in all); a port with bigger shaders raises it "
                     "(Watch Dogs: 256)")
    .range(32, 1024)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_deko3d_uam_max_glsl_kb, 0, "Banjo/Renut",
                     "deko3d: a run-time shader compile of more than this many KiB of GLSL is refused (its draws get no "
                     "pipeline, as for a failed compile) instead of risking the memory uam needs for it (Watch Dogs' "
                     "600 KiB vertex shader ran the process out of memory). 0: no limit (the default)")
    .range(0, 1 << 20)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_compile_recheck, true, "Banjo/Renut",
                    "deko3d (port 564, fnv-nx): a shader compile a thread waits for is stored in the DKSH cache as the "
                    "compiler finishes it, and the compiler looks there before each such compile, so the same cache "
                    "miss asked twice at once (a draw and the prebuild) compiles once. The same code. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Ports 1941 and 1942 (host code round, 2026-12-28). Not in Deko3DUamFlags2(), which names the DKSH cache: the shaders are the same.
REXCVAR_DEFINE_BOOL(renut_deko3d_uam_skip_repeats, true, "Renut",
                    "uam makes a pixel shader up to five ways and keeps the best; a way that can only give a program it has already "
                    "is left out, and so is a pass over the GLSL that has just found nothing to do (the same DKSH in less time). false: all "
                    "of them, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1133 (clos2-nx, jetstrike94, 2026-12-26; plume's Deko3DOptions::rawInputsNoWait).
REXCVAR_DEFINE_BOOL(renut_deko3d_raw_inputs_no_wait, true, "Renut",
                    "deko3d: a pipeline whose vertex shader has no compiled variant with the raw vertex inputs "
                    "(pgr3_gpu_raw_vertex_inputs) draws with the variant that reads the plain ones until it is made in the "
                    "background, instead of stopping the draw for the compile (clos2-nx's console session: 64 waits, "
                    "15.7 s, one of 4.6 s). The same bits. Needs banjo_deko3d_async_variants. false: the draw waits")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1132 (BAO-NX, 2026-12-26; plume's Deko3DOptions::drawCompilesTurn).
REXCVAR_DEFINE_BOOL(renut_deko3d_draw_compiles_turn, true, "Renut",
                    "deko3d: shader compiles for pipelines whose draws use a slower generic stand-in meanwhile take turns "
                    "with the urgent ones and wait out a short rest only (a quarter of the last compile), not "
                    "banjo_deko3d_background_compile_share's. Before, the urgent ones always went first and each made the "
                    "others wait longer: after entering a new area the stand-ins stayed for a minute, the GPU slow. Same "
                    "pixels; replaces ssasr_gpu_round_urgent while on. Needs banjo_deko3d_async_variants. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(asura_deko3d_vtx_slot_bound, false, "Banjo/Enhancements",
                    "deko3d (from asura-nx): a vertex element on slot 16 or above (the zero stream) is made a constant "
                    "attribute instead of pointing at buffer 16, which deko3d never sets up. false: as before. Read at "
                    "start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// ssasr-nx (2026-12-01, the present work): the swapchain's images without hardware compression (plume::Deko3DOptions::
// swapchainCompression): no decompression at each present; the same pixels.
REXCVAR_DEFINE_BOOL(ssasr_present_uncompressed, true, "SSASR/GPU",
                    "deko3d renderer: the swapchain's images made without hardware compression, so the present needs no "
                    "decompression pass (same pixels). false: compressed, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1093 (tw2de_nx 0.3.0 and mf2_nx, 2026-12-26): plume::Deko3DOptions::queryPoolUncached.
REXCVAR_DEFINE_BOOL(renut_deko3d_query_uncached, true, "Renut",
                    "deko3d renderer: the memory the GPU writes its query reports to (occlusion counts, the GPU profile's "
                    "times) is not cached by the GPU, so a report is seen as soon as it is written (mf2_nx: up to 19 s "
                    "late before). false: cached, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool SsasrPresentUncompressedOn() { return REXCVAR_GET(ssasr_present_uncompressed); }
// Port 750 (blacklight_reswitch, lemasterxar5, GPL-3.0; its plume of 2026-12-05, "run91 hung the console at its first
// generated frames"): LSFG records 100 compute dispatches a generated frame, next to Renut's own, and the GPU works on
// more than one frame at a time, where deko3d's queue keeps room for 128 compute jobs: past that the descriptions of
// jobs the GPU has not run yet are written over. 512, as celosia-nx's and Cemu-nx's queues. The swapchain's images
// without hardware compression, its other half, are ssasr_present_uncompressed here (lsfg_present.cpp asks for it).
REXCVAR_DEFINE_INT32(renut_lsfg_compute_jobs, 512, "Renut",
                     "deko3d: the compute jobs the GPU queue keeps room for (LSFG runs 100 a generated frame; too few "
                     "can hang the console). 128: deko3d's own default, as before. Read at start")
    .range(128, 4096)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// ssasr-nx (2026-12-01, the present work): the scan-out through the game's gamma table by the compute
// engine (backend/present.cpp, present_lut_cs.hlsl: the table in shared memory, one texture fetch a pixel instead of
// three; A/B 337), into swapchain images made for it (RGBA8, load / store). Same pixels. ssasr_present_compute_check
// (off): every 10 s the frame drawn both ways and compared byte for byte (a [ssasr] line).
// Off by default (2026-12-01, the console): the same bytes in every check (out/console_runs/b10_check, 14 of 14), but
// slower: A/B 337 on Shibuya (b10_337) put the scan-out at 0.558 ms on against 0.513 off. Both are near the memory's
// bandwidth for a 1280x720 read and write; the table's fetches were not what the pixel shader waited for.
REXCVAR_DEFINE_BOOL(ssasr_present_compute, false, "SSASR/GPU",
                    "deko3d renderer: the scan-out through the game's gamma table by the compute engine, the table in "
                    "shared memory (same pixels, A/B 337; measured 0.045 ms slower on the console, so off). false: the "
                    "pixel shader's fetches, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(ssasr_present_compute_check, false, "SSASR/GPU",
                    "Diagnostic: every 10 s the compute scan-out compared with the pixel shader's, byte for byte")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool SsasrPresentComputeOn() { return REXCVAR_GET(ssasr_present_compute); }
bool SsasrPresentComputeCheckOn() { return REXCVAR_GET(ssasr_present_compute_check); }

// sasrt-nx (2026-11-08, the GPU round after the move to the ultimate base): defined on every platform so the tomls read
// the same; only the deko3d back end counts.
// Port 165 (from fnxf_xiii, its notes of 2026-10-25 and 10-29): plume_deko3d.h Deko3DOptions::swapInterval.
REXCVAR_DEFINE_INT32(banjo_deko3d_swap_interval, 1, "Banjo/Enhancements",
                     "deko3d: the display refreshes each image is held for with vsync on, 1-4 (fnxf_xiii's frame "
                     "interval: 2 shows a 30 fps game evenly at 60 Hz, paced by the display itself). 1: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// asura-nx (v1.0.0): Deko3DOptions::vtxStateChecked. Not measured: the base has measured render-thread trims of this
// kind slower on the console (docs/off-by-default.md 3a), so off until an A/B.
// Ports 774, 776 and 777 (2026-12-14, from edge_of_time_nx 1.0.0, github.com/boraeskicioglu/edge_of_time_nx,
// GPL-3.0-or-later): Deko3DOptions::commandSlack, bindlessTracked and emptiedSlotSize (plume_deko3d.h).
REXCVAR_DEFINE_BOOL(eot_deko3d_command_slack, true, "Banjo/Enhancements",
                    "deko3d is told 256 bytes less than each block of command memory holds: its vertex buffer bind "
                    "writes up to 60 bytes more than it reserves. false: the whole block, as before (port 774)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 2026 (2026-12-28, juiced2-nx, EN07Z): Deko3DOptions::commandSpares (plume_deko3d.h).
REXCVAR_DEFINE_BOOL(renut_deko3d_command_spares, true, "Renut",
                    "deko3d renderer: where no memory is left for the next megabyte of a command list, a smaller block, then a spare one "
                    "kept from the start (256 KB, and as much for the draws' own data). false: the game ends there, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1229 (2026-12-26, from fh1-nx, KazekiKitten): Deko3DOptions::tiledPasses. Off: Maxwell's tiled caching over whole lists
// (sasrt_gpu_tiled_cache) made one game faster and two slower, and nobody has a number for this form alone.
REXCVAR_DEFINE_INT32(renut_deko3d_tiled_passes, 0, "Renut/Enhancements",
                     "deko3d renderer: Maxwell's tiled caching (binning) only in passes with a depth target of 512x320 and more, "
                     "from this draw of the pass on, in tiles whose colour and depth fit in 64 KB; off again before a barrier, a "
                     "clear, a copy or other targets. fh1-nx runs with 8. 0 (the default): none. The same pixels by the hardware's "
                     "design; whether it is faster is for the console to say, game by game. Not together with sasrt_gpu_tiled_cache, "
                     "which has the whole list. Read at start")
    .range(0, 1000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1285 (2026-12-27): Deko3DOptions::earlyProgramsMarked, app/thirdparty/plume/plume_deko3d_program_mark.h.
REXCVAR_DEFINE_BOOL(renut_early_programs_marked, true, "Renut/Fixes",
                    "A pixel shader that tests depth before it runs gets code of its own (one instruction waits a cycle more), "
                    "so an emulator does not take it for the same shader without that: Beautiful Katamari's leaves hid the ball "
                    "behind them. The console never mixed them up. false: as before (port 1285)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1200 (2026-12-26, from fh1-nx, github.com/KazekiKitten/fh1-nx, found by santiagax99): Deko3DOptions::ctrlChunksKept.
REXCVAR_DEFINE_BOOL(renut_deko3d_ctrl_chunks_kept, true, "Renut/Fixes",
                    "A command buffer's control memory is kept when the buffer is cleared: deko3d 0.5.0 loses all but the "
                    "newest KB of it each time (22 MB a minute with frame generation on). The 10 s deko3d line shows what "
                    "deko3d holds from the heap. false: lost, as before (port 1200)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(eot_deko3d_bindless_tracked, true, "Banjo/Enhancements",
                    "The skipped waits and texture cache drops (sasrt_gpu_texture_drop_tracked, _target_wait_tracked, "
                    "_read_wait_tracked) know the images that the renderer's own passes sample. false: only the game's "
                    "draws' textures, as before (port 776)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(eot_deko3d_emptied_slot_size, true, "Banjo/Enhancements",
                    "An emptied texture slot has the size 0, as a query of it gives. false: the size of the texture that "
                    "was there, as before (port 777)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(asura_deko3d_vtx_state_dedupe, false, "Banjo/Enhancements",
                    "deko3d (from asura-nx): vertex attribute and buffer state sent only when it differs from what the "
                    "list bound, with the strides each draw binds. false: as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// dmc_devil-nx (e3cbf45e, its audited "pixel-identical" #15 / #60): plume_deko3d.h Deko3DOptions::blendWordsNeeded and
// ::srgbRegisterKept. The same registers in the GPU either way: fewer command words a pipeline or framebuffer change. The
// port's other dedupes (viewports, scissors, depth bias, stencil reference by hash) are left out: Renut keeps its
// viewports already (blur_renut_viewport_memo) and plume's clears write scissors directly.
REXCVAR_DEFINE_BOOL(dmc_deko3d_blend_words_needed, true, "Banjo/Enhancements",
                    "deko3d (from dmc_devil-nx): a blend state's per-target registers written again only for targets "
                    "whose alpha destination factor differs from the colour one (deko3d 0.5.0's FuncAlphaDst fault). "
                    "The same state. false: every target's again, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 986 (spacemarine-nx's pull request 4, BanhMi93P; reworked): plume's wider generic variant (Deko3DOptions::
// genericDropsWide). Same pixels: each constant it drops reads the value at run time at its default. A DKSH cache made by
// tools/deko3d_variant_cache.py --generic since port 986 holds the wide generic variants; an older one the classic ones,
// which plume falls back to before it compiles.
REXCVAR_DEFINE_BOOL(renut_deko3d_swapchain_one_block, true, "Banjo/Enhancements",
                    "Switch, port 1248 (from nfsmw-nx): the display's images in one memory block with nothing beside it, so Switch Frame Tap "
                    "(the game on a computer) finds them. The same picture; 128 KB more. false: a block for each image")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(switch_nv_transfer_mb, 0, "Kernel",
                     "Port 1241 (nfsmw-nx, StevensND): the memory libnx lends nvservices for its book-keeping of GPU memory, in MB (a "
                     "multiple of 1, up to 64). libnx's 8 MB are full at about 4,000 GPU allocations: the next one fails with 0x235C, "
                     "which looks like out of memory and is not. 0: libnx's own size. It takes heap for the whole run")
    .range(0, 64)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_deko3d_generic_drops_wide, true, "Banjo/Enhancements",
                    "deko3d: a variant that differs from the generic one only in the run-time constants of the GPU rounds "
                    "(926, 932-944, 950-973, 1300-1355, 1403) is compiled in the background and drawn with a generic one "
                    "meanwhile, not compiled on the drawing thread. Same pixels. false: the classic list, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(dmc_deko3d_srgb_register_kept, true, "Banjo/Enhancements",
                    "deko3d (from dmc_devil-nx): the framebuffer sRGB register written at a framebuffer bind only when "
                    "it changes within the command list. The same state. false: at every bind, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 473 (2026-12-01): see DkshReader.
REXCVAR_DEFINE_BOOL(nfsmw_shaders_en_ram, true, "NFSMW/Rendimiento",
                    "deko3d renderer (2026-12-20, issue 18 and the 6 s freeze of 2.0.0): the shader cache and the "
                    "installer's GLSL package are read whole into memory at the start, and the shaders compiled while "
                    "playing are written by a thread of their own: no drawing thread ever waits for the SD card. "
                    "false: each shader is read from the card when it is made, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_prueba_sd_parada_ms, 0, "NFSMW/Diagnostico",
                     "Test only: every write of the shader cache takes this much longer, as a card that stalls")
    .range(0, 20000);
REXCVAR_DEFINE_BOOL(renut_dksh_unlocked_reads, true, "Banjo/Enhancements",
                    "deko3d (the idea from VibePorter's Dunwall, its backport 45): a DKSH cache record is read through "
                    "the thread's own read-only handle of the cache file, with the cache's lock held only to find the "
                    "record, so the render thread and the pipeline workers stop waiting on each other's SD reads. "
                    "The same bytes. false: read under the lock through the one handle, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 525 (lp3-nx, 2026-11-26): see DkshCache.
REXCVAR_DEFINE_BOOL(lp3_dksh_store_unlocked, true, "Banjo/Enhancements",
                    "deko3d (lp3-nx, its test 20's 4-6 s stalls): a new DKSH cache record is written with the cache's "
                    "index lock free (the write and flush under a lock of the file's own) and synced to the SD card "
                    "once a second by a thread, instead of every record written and synced under the one lock that "
                    "every cache lookup takes (the render thread waited for the card). The same records. false: as "
                    "before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1147 (the idea from tekken6-nx, 2026-12-26): see dksh_write_queue.h and DkshImage.
REXCVAR_DEFINE_BOOL(renut_dksh_write_behind, true, "Renut",
                    "deko3d (the idea from tekken6-nx): a new DKSH cache record waits in memory, where every lookup finds it, "
                    "and the cache's own thread writes it within a second. Before, the thread that had compiled the shader wrote "
                    "it to the SD card first, and the draw waiting for that shader waited for the card too. The same records in "
                    "the file. Needs lp3_dksh_store_unlocked. false: as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_dksh_in_memory_mb, 0, "Renut",
                     "deko3d (from tekken6-nx, clairesilvy): a DKSH cache file of up to this many MB is read whole into memory by "
                     "a background thread at the start, and its shaders are taken from there: a card that stalls while the game "
                     "streams from it stops no draw. The same bytes. 0 (default): each shader is read from the card when it is "
                     "needed; off because the memory is held while the game runs (Tekken 6: 115 MB). Not done with under 1 GB of "
                     "heap left over, and given back when the memory governor reports memory low. Read at start")
    .range(0, 512)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 161 (from fnxf_xiii, its note of 2026-11-05): see DiagLogWriter.
REXCVAR_DEFINE_BOOL(banjo_deko3d_log_writer, true, "Banjo/Enhancements",
                    "deko3d.log's progress lines (memory blocks, compile threads, swapchain) written and flushed by a "
                    "thread of their own instead of the thread that said them (failures still at once). false: every "
                    "line written and flushed where it is said, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 161 (from fnxf_xiii, its note of 2026-10-30): plume_deko3d.h beforeBufferCopy. Off by default since port 250
// (2026-11-21, blur-nx's console bisect: with it on, Blur's races drew rainbow colour fringes, its release NRO too;
// docs/off-by-default.md section 1).
// banjo-nx (2026-11-20, the rebase's console runs: 20,000 stages on the generic variant): plume's logMisses.
// renut-nx (2026-11-22, the user: the slow boot): the DKSH cache's start took 101-105 s on the console with 195,826
// variants (one small read a record on the SD card). NAME.idx beside it lists the records (LoadCache).
REXCVAR_DEFINE_BOOL(banjo_deko3d_cache_index, true, "Banjo/Enhancements",
                    "The DKSH cache's index file (deko3d_shaders.bin.idx): the start reads the records' keys, offsets "
                    "and sizes from it in one read and walks only the records added since (false: the whole cache is "
                    "walked at every start, in 4 MB pieces)");
// Port 1165 (kanelynch-nx and spongebob-nx, iqbalriz, after transformers-nx, 2026-12-26): see DekoFile.
REXCVAR_DEFINE_STRING(renut_deko3d_files_folder, "", "Renut",
                      "deko3d: the folder of the DKSH cache (deko3d_shaders*.bin), deko3d.log and deko3d_targets.txt, made if "
                      "it is not there; the shader package deko3d_glsl.bin is read from it when it has one. Relative to the "
                      "NRO's folder, or absolute. For a test build whose shaders differ from the player's: the player's "
                      "files stay as they are. Empty (default): beside the NRO. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_log_misses, false, "Banjo/Diagnostics",
                    "deko3d renderer: every shader variant a draw got the generic one for (neither loaded nor in "
                    "deko3d_shaders.bin) is logged once to deko3d.log as a \"run-time variant\" line, for "
                    "tools/deko3d_variant_cache.py --runtime-log: the variants a cache made from the pipeline lists lacks")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// S4ep2-XBLA-nx (github.com/FurryLilManChild/S4ep2-XBLA-nx, GPL-3.0, 0.5.1; its 4d08d3da): plume_deko3d.h
// Deko3DOptions::logEveryCompile.
REXCVAR_DEFINE_BOOL(s4ep2_deko3d_log_every_compile, false, "Banjo/Diagnostics",
                    "deko3d renderer: every shader compile's \"uam: compile\" line with the heap's and the process's free "
                    "memory, not the first 4 (a console crash inside malloc during a compile, S4ep2-XBLA-nx). A line "
                    "per compile. false: the first 4, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_copy_run_barriers, false, "Banjo/Enhancements",
                    "deko3d: no barrier between back-to-back buffer copies once a full one has run (the copy engine "
                    "was taken to run them one at a time; each full barrier is 2 GPU submission entries). Off by "
                    "default: with it on, Blur's console races drew rainbow colour fringes (port 250). "
                    "false: a barrier before every copy, as before port 161")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(sasrt_deko3d_diag_trace, false, "SASRT/Diagnostics",
                    "deko3d renderer, a measurement (the second GPU round of 2026-11-08): every 600th frame's command "
                    "stream logged as tokens ([deko3d trace] lines: barriers with their causes, draws, dispatches, target "
                    "binds, clears, depth decompressions, copies), to find work that changes nothing");
REXCVAR_DEFINE_BOOL(sasrt_deko3d_diag_barriers, false, "SASRT/Diagnostics",
                    "deko3d renderer, a measurement: the barriers emitted counted by what they wait for and why (the "
                    "layouts and stages of every call merged into them); the 10 s deko3d line then lists the commonest "
                    "causes since the start");
// renut-ultimate (2026-11-10, port 59, from LostOdysseyRecomp ff013164): descriptor writes. LostOdysseyRecomp writes a
// descriptor set for every draw, and these two were about 3 % of its command thread; Renut writes a texture slot when a
// texture, view or surface is made (a bindless table), so far fewer writes go through here.
REXCVAR_DEFINE_BOOL(lo_deko3d_descriptor_cache, true, "Banjo/Enhancements",
                    "deko3d renderer (from LostOdysseyRecomp): a sampled image descriptor is made once per texture view "
                    "and copied at later writes of that view, instead of being made again every time. Same descriptors")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(lo_deko3d_relaxed_descriptor_counters, true, "Banjo/Enhancements",
                    "deko3d renderer (from LostOdysseyRecomp): a descriptor write's count and epoch use relaxed atomic "
                    "increments, so the write does not wait for its store into the uncached descriptor memory to drain. "
                    "false: the ordered increments as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// S4ep2-XBLA-nx (github.com/FurryLilManChild/S4ep2-XBLA-nx, GPL-3.0, 0.5.0; its ca03ac30 "Shaders prepared before the game:
// listed variants made ready behind a progress screen"; the tester's console: "prepared before the game: 1639 variants of
// 572 shaders in 1.6 s; 0 compiled on the console"): PrepareListedVariants below. A file name next to the NRO, empty for
// none. Not deko3d_variants.txt by default: banjo_deko3d_variant_log appends its own lines to that name.
REXCVAR_DEFINE_STRING(s4ep2_prepare_shaders_list, "", "Banjo/Renut",
                      "deko3d renderer: a file next to the NRO (tools/deko3d_variant_cache.py --export-variants) whose "
                      "every shader variant is read from deko3d_shaders.bin or compiled before the game draws, behind a "
                      "progress screen; the rest still compile when first drawn. Empty: none, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#include <plume_deko3d_program_end.h>
#endif

// The GLSL package (tools/deko3d_shader_package.py: deko3d_glsl_switch.cpp embeds it); absent from builds made without
// one, hence weak.
extern const uint8_t g_deko3dGlslPackage[] __attribute__((weak));
extern const size_t g_deko3dGlslPackageSize __attribute__((weak));

REXCVAR_DECLARE(std::string, log_level);  // sdk/src/core/logging.cpp

namespace banjo::renut_gpu::deko3d {

namespace {

#pragma pack(push, 1)
struct PackageHeader {
  char magic[4];
  uint32_t version, count, dictSize, tableOffset, dataOffset, reserved[2];
};
struct PackageEntry {
  uint64_t hash;
  uint32_t offset, compressedSize, size, stage;
  uint32_t boolMask[8];
};
#pragma pack(pop)
static_assert(sizeof(PackageEntry) == 56, "tools/deko3d_shader_package.py's entry");

struct Package {
  std::once_flag once;
  bool ok = false;
  const PackageHeader *header = nullptr;
  const PackageEntry *entries = nullptr;
  const uint8_t *data = nullptr;
  ZSTD_DDict *dict = nullptr;
  std::mutex mutex;  // the decompression context
  ZSTD_DCtx *dctx = nullptr;
};
Package g_package;

// renut-ultimate (port 62): whether the installer's package (version 2, OpenInstalled below) has the game shaders.
bool InstalledPackageOk();

// Port 1165 (renut_deko3d_files_folder): where a file of this back end is: in that folder, or beside the NRO (no folder
// set, or one that cannot be made). `read_only`: a file the folder does not have is read beside the NRO.
std::filesystem::path DekoFile(const std::string &name, bool read_only = false) {
  static const std::filesystem::path folder = [] {
    const std::string set = REXCVAR_GET(renut_deko3d_files_folder);
    if (set.empty())
      return std::filesystem::path();
    const std::filesystem::path p = NextToExecutable(set);
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    if (!std::filesystem::is_directory(p, ec)) {
      REXLOG_ERROR("renut_deko3d_files_folder: no folder {}: the files beside the NRO are used", p.string());
      return std::filesystem::path();
    }
    REXLOG_INFO("renut_deko3d_files_folder: the shader files are in {}", p.string());
    return p;
  }();
  if (folder.empty())
    return NextToExecutable(name);
  std::error_code ec;
  if (read_only && !std::filesystem::exists(folder / name, ec))
    return NextToExecutable(name);
  return folder / name;
}

Package &Open() {
  std::call_once(g_package.once, [] {
    Package &p = g_package;
    // katamari-nx (2026-11-02, futari-nx's design): deko3d_glsl.bin beside the NRO first, read whole: a release NRO
    // carries no game shader (BANJO_RENUT_RELEASE_SHADERS) and its shader table is built in, so this file is version 1,
    // which the web installer makes from the player's game files. Held in memory: no card access while the game runs.
    static std::vector<uint8_t> beside;
    const uint8_t *base = nullptr;
    size_t size = 0;
    if (FILE *f = std::fopen(DekoFile("deko3d_glsl.bin", true).string().c_str(), "rb")) {
      PackageHeader h{};
      std::fseek(f, 0, SEEK_END);
      const long length = std::ftell(f);
      std::fseek(f, 0, SEEK_SET);
      if (length >= long(sizeof(h)) && std::fread(&h, sizeof(h), 1, f) == 1 && h.version == 1) {
        beside.resize(size_t(length));
        std::fseek(f, 0, SEEK_SET);
        if (std::fread(beside.data(), 1, beside.size(), f) == beside.size()) {
          base = beside.data();
          size = beside.size();
        }
      }
      std::fclose(f);
    }
    if (!base && &g_deko3dGlslPackageSize != nullptr && g_deko3dGlslPackageSize >= sizeof(PackageHeader)) {
      base = g_deko3dGlslPackage;
      size = g_deko3dGlslPackageSize;
    }
    if (!base) {
      // renut-ultimate (port 62, 2026-11-10): a release NRO (BANJO_RENUT_RELEASE_SHADERS) with the web installer's
      // package beside it (version 2, read by OpenInstalled) has every game shader there: no version 1 package is
      // then expected. Only a build with neither has no game shaders.
      if (InstalledPackageOk())
        REXLOG_INFO("[deko3d] no version 1 GLSL package: the installed package (version 2) has the game shaders");
      else
        REXLOG_ERROR("[deko3d] no GLSL package (deko3d_glsl.bin beside the NRO, or built in): no game shaders");
      return;
    }
    p.header = reinterpret_cast<const PackageHeader *>(base);
    if (std::memcmp(p.header->magic, "BDKG", 4) != 0 || p.header->version != 1) {
      REXLOG_ERROR("[deko3d] the GLSL package is not one this build reads");
      return;
    }
    p.entries = reinterpret_cast<const PackageEntry *>(base + p.header->tableOffset);
    p.data = base + p.header->dataOffset;
    // banjo-nx (2026-10-22): no dictionary in a distribution build's package (deko3d_shader_package.py --raw): its
    // frames are raw blocks, which the installer's page reads out of the NRO.
    p.dict = p.header->dictSize ? ZSTD_createDDict(base + sizeof(PackageHeader), p.header->dictSize) : nullptr;
    p.dctx = ZSTD_createDCtx();
    p.ok = (p.dict || !p.header->dictSize) && p.dctx;
    REXLOG_INFO("[deko3d] GLSL package: {} shaders, {} KB", p.header->count, size >> 10);
  });
  return g_package;
}

const PackageEntry *FindIn(const PackageEntry *begin, const PackageEntry *end, uint64_t hash) {
  const PackageEntry *it = std::lower_bound(begin, end, hash, [](const PackageEntry &e, uint64_t h) { return e.hash < h; });
  return (it != end && it->hash == hash) ? it : nullptr;
}

const PackageEntry *Find(Package &p, uint64_t hash) {
  if (!p.ok)
    return nullptr;
  return FindIn(p.entries, p.entries + p.header->count, hash);
}

// ---- banjo-nx (2026-10-22): the installer's package (banjo-nx-installer, its lib/package.js), deko3d_glsl.bin next
// to the NRO. A distribution NRO carries no game shaders but the few the game makes at runtime: the installer makes
// the rest from the player's game files. Version 2: version 1 without a dictionary, each shader's GLSL one zstd frame
// (raw blocks), plus the numbers of the shader table (shader_cache.h) for the shaders it holds:
//   header: "BDKG", 2, count, 0, table offset, data offset, info offset, info size
//   info: tag (16 bytes, kInstalledTag), u32 vertex input count, u32 literal count, then per table entry (same order)
//         24 u32: specConstantsMask, vertexFetchMemoryMask, textureFetchMask, memExportConstants[8],
//         floatConstants[8], vertexInputOffset, vertexInputCount, literalOffset, literalCount, shaderFlags; then the
//         vertex inputs (ShaderVertexInput, 8 bytes each), then the literals (ShaderLiteral, 20 bytes each)
// The table and the numbers are read at start; a shader's GLSL from the card when the shader is made (the GLSL of every
// shader is 175 MB).
// banjo-nx (2026-10-23, the console's stutters: the render thread waited on this file's fseek / fread for each new
// shader, and on the pipeline prebuild's reads under the same lock): version 2 with a dictionary (dictionary size not 0,
// the dictionary at offset 32; tools/deko3d_glsl_compress.py makes it from the installer's package, about 13 MB) is
// read whole into memory at start, and a shader's GLSL is unpacked from there: no card access while the game runs.
// The translator and GLSL chain the installer must have run for this NRO: a change to either changes the tag (and the
// installer's release with it), and a package with another tag is not read.
// nfsmw-nx (2026-12-29): 2.0.4's translator and passes (nfsmw_actualizacion.cpp, kShaders 2): an earlier installer's file is refused.
constexpr char kInstalledTag[16] = "renut7-nfsmwgl2";

struct InstalledInfo {
  uint32_t specConstantsMask, vertexFetchMemoryMask, textureFetchMask;
  uint32_t memExportConstants[8], floatConstants[8];
  uint32_t vertexInputOffset, vertexInputCount, literalOffset, literalCount, shaderFlags;
};
static_assert(sizeof(InstalledInfo) == 96, "banjo-nx-installer's lib/package.js");
static_assert(sizeof(ShaderVertexInput) == 8 && sizeof(ShaderLiteral) == 20, "banjo-nx-installer's lib/package.js");

struct InstalledPackage {
  std::once_flag once;
  bool ok = false;
  FILE *file = nullptr;
  uint32_t data_offset = 0;
  std::vector<PackageEntry> entries;
  std::vector<InstalledInfo> info;
  std::vector<ShaderVertexInput> inputs;
  std::vector<ShaderLiteral> literals;
  std::mutex mutex;  // the file and the decompression context
  ZSTD_DCtx *dctx = nullptr;
  // banjo-nx (2026-10-23): a package with a dictionary, held in memory (its data section and the dictionary).
  std::vector<uint8_t> data;
  ZSTD_DDict *ddict = nullptr;
};
InstalledPackage g_installed;

template <typename T>
bool ReadAt(FILE *f, long at, std::vector<T> &out, size_t count) {
  out.resize(count);
  return std::fseek(f, at, SEEK_SET) == 0 && (count == 0 || std::fread(out.data(), sizeof(T), count, f) == count);
}

[[gnu::cold]] InstalledPackage &OpenInstalled() {
  std::call_once(g_installed.once, [] {
    InstalledPackage &p = g_installed;
    const std::string path = DekoFile("deko3d_glsl.bin", true).string();
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) {
      REXLOG_INFO("[deko3d] no installed GLSL package ({}): the NRO's own shaders only", path);
      return;
    }
    std::fseek(f, 0, SEEK_END);
    const long length = std::ftell(f);
    PackageHeader h{};
    char tag[16] = {};
    uint32_t counts[2] = {};
    const auto fail = [&](const char *why) {
      REXLOG_ERROR("[deko3d] installed GLSL package {}: {}; not used (run the installer of this release again)", path, why);
      std::fclose(f);
      p.entries.clear();
      p.info.clear();
      p.inputs.clear();
      p.literals.clear();
    };
    if (std::fseek(f, 0, SEEK_SET) != 0 || std::fread(&h, sizeof(h), 1, f) != 1 || std::memcmp(h.magic, "BDKG", 4) != 0)
      return fail("not a package");
    if (h.version == 1) {  // katamari-nx (2026-11-02): the shaders alone, the table in the NRO: Open reads it
      std::fclose(f);
      return;
    }
    if (h.version != 2)
      return fail("not a version 2 package");
    if (h.dictSize && (32ull + h.dictSize > h.tableOffset || h.dictSize > (4u << 20)))
      return fail("its dictionary is not sound");
    const uint64_t info_offset = h.reserved[0], info_size = h.reserved[1];
    if (uint64_t(h.tableOffset) + 56ull * h.count > uint64_t(length) || h.dataOffset > uint64_t(length) ||
        info_offset + info_size > uint64_t(length) || info_size < 24 + 96ull * h.count)
      return fail("cut short");
    if (std::fseek(f, long(info_offset), SEEK_SET) != 0 || std::fread(tag, 1, sizeof(tag), f) != sizeof(tag) ||
        std::fread(counts, sizeof(uint32_t), 2, f) != 2)
      return fail("unreadable");
    if (std::memcmp(tag, kInstalledTag, sizeof(tag)) != 0)
      return fail(fmt::format("made for another build (\"{}\", this NRO reads \"{}\")",
                              std::string_view(tag, strnlen(tag, sizeof(tag))), kInstalledTag).c_str());
    if (24 + 96ull * h.count + 8ull * counts[0] + 20ull * counts[1] != info_size)
      return fail("its sizes disagree");
    const long info_at = long(info_offset) + 24;
    if (!ReadAt(f, long(h.tableOffset), p.entries, h.count) || !ReadAt(f, info_at, p.info, h.count) ||
        !ReadAt(f, info_at + long(96 * h.count), p.inputs, counts[0]) ||
        !ReadAt(f, info_at + long(96 * h.count + 8ull * counts[0]), p.literals, counts[1]))
      return fail("unreadable");
    for (size_t i = 0; i < p.entries.size(); ++i) {
      const PackageEntry &e = p.entries[i];
      const InstalledInfo &n = p.info[i];
      if ((i && p.entries[i - 1].hash >= e.hash) || uint64_t(h.dataOffset) + e.offset + e.compressedSize > uint64_t(length) ||
          e.size > (16u << 20) || uint64_t(n.vertexInputOffset) + n.vertexInputCount > counts[0] ||
          uint64_t(n.literalOffset) + n.literalCount > counts[1])
        return fail(fmt::format("entry {} is not sound", i).c_str());
    }
    p.data_offset = h.dataOffset;
    p.dctx = ZSTD_createDCtx();
    if (h.dictSize) {
      // banjo-nx (2026-10-23): the dictionary and the whole data section into memory; the file is closed.
      std::vector<uint8_t> dictionary;
      if (!ReadAt(f, 32, dictionary, h.dictSize) || !ReadAt(f, long(h.dataOffset), p.data, size_t(length - h.dataOffset)))
        return fail("unreadable");
      p.ddict = ZSTD_createDDict(dictionary.data(), dictionary.size());
      std::fclose(f);
      p.ok = p.dctx != nullptr && p.ddict != nullptr;
      REXLOG_INFO("[deko3d] installed GLSL package {}: {} shaders, {} MB in memory (compressed with a dictionary: no "
                  "card reads while the game runs)", path, h.count, p.data.size() >> 20);
      return;
    }
    // nfsmw_shaders_en_ram: the same raw frames, from memory (3 MB for this game).
    if (REXCVAR_GET(nfsmw_shaders_en_ram) && length - long(h.dataOffset) <= (64l << 20) &&
        ReadAt(f, long(h.dataOffset), p.data, size_t(length - h.dataOffset))) {
      std::fclose(f);
      p.ok = p.dctx != nullptr;
      REXLOG_INFO("[deko3d] installed GLSL package {}: {} shaders, {} KB in memory (nfsmw_shaders_en_ram: no card reads "
                  "while the game runs)", path, h.count, p.data.size() >> 10);
      return;
    }
    std::vector<uint8_t>().swap(p.data);
    p.file = f;
    p.ok = p.dctx != nullptr;
    REXLOG_INFO("[deko3d] installed GLSL package {}: {} shaders, {} MB (raw frames: each shader read from the card when "
                "it is made; tools/deko3d_glsl_compress.py makes the in-memory form)", path, h.count, length >> 20);
  });
  return g_installed;
}

bool InstalledPackageOk() { return OpenInstalled().ok; }

const PackageEntry *Find(InstalledPackage &p, uint64_t hash) {
  if (!p.ok)
    return nullptr;
  return FindIn(p.entries.data(), p.entries.data() + p.entries.size(), hash);
}

// ---- the DKSH cache next to the NRO: "BDKC", version, the compiler's tag, then records (u64 key, u32 size, DKSH)
// uam 1.1.0 with SwitchWakerHD's 8 patches and banjo-nx's passes (bnx3, 2026-10-18: with the value numbering).
// banjo-nx (2026-10-20): bnx4 with uam banjo flag 1024 (the 128-bit bone rows) in the default flags: a cache
// compiled before is another compiler's.
// Port 521 (lp3-nx, 2026-11-27): bnx5 with uam patch 9 (the chained-MUL post-factor, PATCHES.md): binaries compiled
// before may have lost a power of two (tools/tests/uam_chained_mul_test.py), so a cache tagged bnx4 is compiled again.
// tools/deko3d_cache_index.py and tools/deko3d_variant_cache.py carry the same tag, and so must the web installer's
// lib/variants.js and its wasm uam (rebuilt from this tree: docs/building.md).
// Port 535 (wwe2k14-nx, 2026-11-06): bnx6 with uam patch 10 (a zero test of a SET_AND / SET_OR folded by inverting only
// its compare, PATCHES.md): binaries compiled before may test the wrong condition (tools/tests/uam_set_and_fold_test.py).
// Port 612 (2026-12-09): bnx7 with uam patch 14 (every float multiply in the Xenos' rule, FMZ, by default): binaries
// compiled before have IEEE products, and the deko3d GLSL is the same text, so a cache tagged bnx6 is compiled again.
constexpr char kCacheTag[16] = "uam110-sw8-bnx7";

constexpr uint32_t kDkshMagic = 0x48534B44u;  // "DKSH", the first word of every record's data
// ssasr-nx (2026-12-02): a version 2 cache has a zstd dictionary
// after its 24-byte head (u32 size, then the dictionary; the records follow it), and a record's data may be one zstd
// frame made against it (the installer's page and tools/deko3d_variant_cache.py --dksh-dict compress every variant they
// compile: about 6x smaller on the SD card). A frame is unpacked when its pipeline is built (ZSTD_decompress_usingDDict,
// under the cache's lock). The console's own records (a run's compiles) are written raw, in either version: its CPU
// never compresses; version 1 caches read as before.
constexpr uint32_t kZstdMagic = 0xFD2FB528u;  // a zstd frame's first word
constexpr uint32_t kCacheMaxDict = 4u << 20;

bool RecordMagicOk(uint32_t magic, uint32_t size) {
  return (magic == kDkshMagic && size >= 64) || (magic == kZstdMagic && size >= 16);
}

// Port 525 (lp3-nx, 2026-11-26, its test 20's 4-6 s stalls; lp3_dksh_store_unlocked): a store held 'mutex' through
// fwrite, fflush and fsync, and while the compile worker synced a record to the card (seconds, the file system's sessions
// busy) every Contains and lookup (the render thread's pipeline builds, the prebuild workers) waited for the SD card.
// Now 'mutex' (the index, 'storing', 'read_only', the counts) is never held across I/O by a store: the record's key is
// claimed under it, written and flushed under 'file_mutex' (every FILE* operation and 'end'), and published under it
// again. A lookup that reads through 'file' takes 'file_mutex' inside 'mutex' (that order only: a store never holds
// 'file_mutex' while it takes 'mutex'). The fsync per record is one a second at most, by CacheSyncMain, with no lock.
struct DkshCache {
  std::mutex mutex;
  std::mutex file_mutex;  // port 525
  std::unordered_set<uint64_t> storing;  // port 525: keys a store is writing now (under 'mutex'): written once
  std::atomic<bool> dirty{false};  // port 525: records flushed to the file system, not yet synced to the card
  std::atomic<bool> sync_started{false};
  std::atomic<uint64_t> syncs{0}, sync_max_ns{0}, sync_total_ns{0};  // port 525: the sync thread's, for the report
  FILE *file = nullptr;
  std::unordered_map<uint64_t, std::pair<long, uint32_t>> index;  // key -> offset of the DKSH (or its frame), size
  long end = 0;  // the end of the last whole record: where the next one is written
  long records_at = 24;  // where the records start: after the head, and in version 2 the dictionary
  bool read_only = false;  // a write failed: no more records
  uint64_t added = 0, hits = 0, misses = 0;
  uint64_t unpacked = 0, unpacked_bytes = 0, unpack_ns = 0;  // version 2: frames unpacked, their DKSH bytes, the time
  ZSTD_DDict *dict = nullptr;
  ZSTD_DCtx *dctx = nullptr;
  std::vector<uint8_t> frame;  // a frame read from the card (the lookup's, under the lock)
  std::string path;
  // nfsmw_shaders_en_ram: the file as it was at the start (offsets as the file's; never changed after LoadCache, so it
  // is read with no lock), the records made since (under 'mutex') and those the writer thread has not written yet.
  // 'file' and 'file_mutex' are then the writer's alone: a card that stalls for seconds stops no other thread.
  using Record = std::shared_ptr<const std::vector<uint8_t>>;
  bool in_memory = false;
  std::vector<uint8_t> whole;
  std::unordered_map<uint64_t, Record> made;
  std::vector<std::pair<uint64_t, Record>> to_write;
  std::mutex write_turn;   // port 1147: dksh_write_queue.h (the order of the three locks)
  DkshWriteQueue waiting;  // port 1147: records made and not yet written (under 'mutex')
  // Port 1147 (renut_dksh_in_memory_mb): the file's first bytes as they were at the start, once a thread has read them (under
  // 'mutex': a lookup takes a share of it and reads with no lock; the records there never change).
  std::shared_ptr<const std::vector<uint8_t>> image;
  long image_wanted = 0;  // how much of the file to read (set before the thread starts), 0: none
  uint64_t image_hits = 0;
};
DkshCache g_cache;

// The test of a stalled card (nfsmw_prueba_sd_parada_ms); called where the card is written.
void TestCardStall() {
  if (const int ms = REXCVAR_GET(nfsmw_prueba_sd_parada_ms); ms > 0)
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// nfsmw_shaders_en_ram: the records made since the last call, to the file (the writer thread, and the exit).
void WriteMadeRecords(DkshCache &c) {
  std::lock_guard<std::mutex> file_lock(c.file_mutex);
  std::vector<std::pair<uint64_t, DkshCache::Record>> batch;
  {
    std::lock_guard<std::mutex> lock(c.mutex);  // (no other thread takes 'file_mutex' in this mode but this function)
    if (c.read_only || !c.file)
      c.to_write.clear();
    batch.swap(c.to_write);
  }
  if (batch.empty())
    return;
  std::vector<uint8_t> bytes;
  for (const auto &[key, dksh] : batch) {
    const uint32_t size = uint32_t(dksh->size());
    const size_t at = bytes.size();
    bytes.resize(at + 12 + dksh->size());
    std::memcpy(bytes.data() + at, &key, sizeof(key));
    std::memcpy(bytes.data() + at + 8, &size, sizeof(size));
    std::memcpy(bytes.data() + at + 12, dksh->data(), dksh->size());
  }
  TestCardStall();
  if (std::fseek(c.file, c.end, SEEK_SET) == 0 && std::fwrite(bytes.data(), 1, bytes.size(), c.file) == bytes.size() &&
      std::fflush(c.file) == 0) {
    c.end += long(bytes.size());
    return;
  }
  REXLOG_WARN("[deko3d] DKSH cache {}: {} records could not be written; no more are", c.path, batch.size());
  std::lock_guard<std::mutex> lock(c.mutex);
  c.read_only = true;
}

// Port 473 (2026-12-01; the idea from VibePorter's Dunwall, docs/lazarus-backports.md item 45, measured on the console:
// Dishonored's render thread and pipeline workers spent 5 s of every 10 waiting on this lock): a record was read with
// fseek + fread on the cache's one handle under g_cache.mutex, so every thread that wanted a shader waited for every
// other thread's SD read. Now the lock finds the record (its offset and size) and each thread reads it through a
// read-only handle of its own, unbuffered (no stale stdio buffer past the end the writer moves). A record is in the
// index only once it was written whole and flushed to the card (fsync; since port 525, flushed to the file system
// service, the fsync a second later), so a reader never sees a part of one. A
// handle that cannot be opened (the file system refusing a second one), or a record whose bytes do not start with
// DKSH, falls back to the read under the lock as before, which also drops a bad record from the index.
// Port 638 (the audit of 2026-12-09): a version 2 cache's records (zstd frames, ports 509-510, a day after this one) are
// unpacked here too, with this thread's own decompression context and the cache's dictionary (made once at the cache's
// open, before this callback is installed, never freed: shared read-only, as zstd allows). Before, such a record's
// first word (the zstd magic, not DKSH) failed the read here, and the lookup read it a second time under the lock and
// unpacked it there: two reads of every record from the card, and the unpacking under the lock every other thread waits
// on. The same bytes.
struct DkshReader {
  FILE *file = nullptr;
  bool refused = false;  // the open failed: this thread reads under the lock
  ZSTD_DCtx *dctx = nullptr;  // port 638: this thread's, for version 2 frames
  std::vector<uint8_t> frame;  // port 638: a frame read from the card
  ~DkshReader() {
    if (file)
      std::fclose(file);
    if (dctx)
      ZSTD_freeDCtx(dctx);
  }
};
thread_local DkshReader t_dksh_reader;
std::atomic<uint64_t> g_dksh_unlocked_reads{0}, g_dksh_locked_reads{0};
// Port 638: what an unlocked read unpacked, for the cache's counts (added under its lock by the caller).
struct DkshUnpacked {
  uint64_t bytes = 0, ns = 0;
};

bool DkshUnlockedReadsOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(renut_dksh_unlocked_reads)); });
}

// Port 525 (lp3-nx): see DkshCache.
bool DkshStoreUnlockedOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(lp3_dksh_store_unlocked)); });
}

// The records flushed since the last sync, to the card in one fsync, with no lock held: the descriptor is read under
// file_mutex ('file' is opened only by LoadCache, before any store, and never closed while the game runs), and every
// record was flushed to the file system service by its store before it marked the cache dirty.
void SyncDkshCacheFile(DkshCache &c) {
  int fd = -1;
  {
    std::lock_guard<std::mutex> lock(c.file_mutex);
    if (!c.file)
      return;
    fd = fileno(c.file);
  }
  if (fd < 0)
    return;
  const auto t0 = std::chrono::steady_clock::now();
  fsync(fd);  // banjo-nx (2026-10-20): to the card, not only to the file system service
  const uint64_t took =
      uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
  c.syncs.fetch_add(1, std::memory_order_relaxed);
  c.sync_total_ns.fetch_add(took, std::memory_order_relaxed);
  uint64_t cur = c.sync_max_ns.load(std::memory_order_relaxed);
  while (took > cur && !c.sync_max_ns.compare_exchange_weak(cur, took, std::memory_order_relaxed)) {
  }
}

// Port 1147 (renut_dksh_write_behind): the waiting records to the file (the cache's thread, and a save).
[[gnu::cold]] void WriteWaitingDksh(DkshCache &c) {
  const auto t0 = std::chrono::steady_clock::now();
  bool before = false;
  size_t count = 0;
  {
    std::lock_guard<std::mutex> lock(c.mutex);
    before = c.read_only;
    count = c.waiting.Count();
  }
  if (!count)
    return;
  const size_t written = WriteWaitingRecords(c);
  if (written) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
      REXLOG_INFO("[deko3d] DKSH cache: new records written by its own thread, the first {} in {} ms (renut_dksh_write_behind)",
                  written,
                  std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
    return;
  }
  std::lock_guard<std::mutex> lock(c.mutex);
  if (c.read_only && !before)
    REXLOG_WARN("[deko3d] DKSH cache {}: {} records could not be written; no more are", c.path, count);
}

// Port 1147 (renut_dksh_in_memory_mb): the file's records of the start into memory, 1 MB at a time through a handle of its own.
void ReadDkshImage(DkshCache &c) {
  if (c.image_wanted <= 0)
    return;
  const auto t0 = std::chrono::steady_clock::now();
  const size_t size = size_t(c.image_wanted);
  std::shared_ptr<std::vector<uint8_t>> image;
  try {
    image = std::make_shared<std::vector<uint8_t>>(size);
  } catch (const std::bad_alloc &) {
  }
  FILE *f = image ? std::fopen(c.path.c_str(), "rb") : nullptr;
  bool ok = f != nullptr;
  if (f) {
    std::setvbuf(f, nullptr, _IONBF, 0);
    for (size_t at = 0; ok && at < size;) {
      const size_t n = std::min<size_t>(1u << 20, size - at);
      ok = std::fread(image->data() + at, 1, n, f) == n && !::banjo::renut_gpu::MemoryLow();
      at += n;
    }
    std::fclose(f);
  }
  if (!ok) {
    c.image_wanted = 0;
    REXLOG_WARN("[deko3d] DKSH cache {}: not taken into memory (memory or the card); read from the card as before", c.path);
    return;
  }
  {
    std::lock_guard<std::mutex> lock(c.mutex);
    c.image = std::move(image);
  }
  REXLOG_INFO("[deko3d] DKSH cache {}: {} MB in memory after {} ms (renut_dksh_in_memory_mb)", c.path, size >> 20,
              std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
}

// The store's fsync, coalesced: banjo-nx (2026-10-20, Peggle 2's report) synced each record as it was written (a
// process closed with HOME lost the records only flushed); now at most a second after the write, so only the last
// second's records can still be lost that way (as the pipeline list's, render/pipeline.cpp). Started by the first store.
[[gnu::cold]] void DkshCacheSyncMain(DkshCache *c) {
  ::banjo::renut_gpu::OnBackgroundThreadStart("DKSH cache sync");
  ReadDkshImage(*c);  // port 1147 (renut_dksh_in_memory_mb, 0: nothing)
  for (;;) {
    // In memory mode (nfsmw_shaders_en_ram) every 5 s: fewer writes to the card while a race streams from it.
    std::this_thread::sleep_for(std::chrono::seconds(c->in_memory ? 5 : 1));
    if (c->dirty.exchange(false, std::memory_order_acq_rel)) {
      if (c->in_memory)
        WriteMadeRecords(*c);
      else
        WriteWaitingDksh(*c);  // port 1147: before the sync, which then covers them
      SyncDkshCacheFile(*c);
    }
    if (c->image_wanted && ::banjo::renut_gpu::MemoryLow()) {  // port 1147: the memory back; the card from now on
      std::shared_ptr<const std::vector<uint8_t>> gone;
      {
        std::lock_guard<std::mutex> lock(c->mutex);
        gone.swap(c->image);
      }
      c->image_wanted = 0;
      if (gone)
        REXLOG_INFO("[deko3d] DKSH cache: its {} MB in memory given back, memory is low (renut_dksh_in_memory_mb)",
                    gone->size() >> 20);
    }
  }
}

// nfsmw_shaders_en_ram: a record from memory; the lock only finds it. False: not in the cache, or it did not unpack
// (dropped: the caller compiles it again).
bool LookupInMemory(DkshCache &c, uint64_t key, std::vector<uint8_t> &dksh) {
  DkshCache::Record made;
  const uint8_t *data = nullptr;
  size_t size = 0;
  {
    std::lock_guard<std::mutex> lock(c.mutex);
    if (auto m = c.made.find(key); m != c.made.end()) {
      made = m->second;
      data = made->data();
      size = made->size();
    } else if (auto it = c.index.find(key); it != c.index.end() && it->second.first >= 0 &&
                                            size_t(it->second.first) + it->second.second <= c.whole.size()) {
      data = c.whole.data() + it->second.first;
      size = it->second.second;
    } else {
      c.misses++;
      return false;
    }
  }
  uint32_t magic = 0;
  if (size >= sizeof(magic))
    std::memcpy(&magic, data, sizeof(magic));
  uint64_t unpack_ns = 0;
  bool ok = magic == kDkshMagic;
  const bool packed = magic == kZstdMagic;
  if (ok) {
    dksh.assign(data, data + size);
  } else if (packed && c.dict) {
    const auto t0 = std::chrono::steady_clock::now();
    DkshReader &r = t_dksh_reader;
    if (!r.dctx)
      r.dctx = ZSTD_createDCtx();
    const unsigned long long n = ZSTD_getFrameContentSize(data, size);
    if (r.dctx && n != ZSTD_CONTENTSIZE_UNKNOWN && n != ZSTD_CONTENTSIZE_ERROR && n >= 64 && n <= (16u << 20)) {
      dksh.resize(size_t(n));
      const size_t got = ZSTD_decompress_usingDDict(r.dctx, dksh.data(), dksh.size(), data, size, c.dict);
      ok = !ZSTD_isError(got) && got == n && (std::memcpy(&magic, dksh.data(), sizeof(magic)), magic == kDkshMagic);
    }
    unpack_ns = uint64_t(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
  }
  std::lock_guard<std::mutex> lock(c.mutex);
  if (!ok) {
    REXLOG_WARN("[deko3d] DKSH cache {}: record {:016X} is not sound; compiled again", c.path, key);
    c.misses++;
    c.index.erase(key);
    c.made.erase(key);
    dksh.clear();
    return false;
  }
  c.hits++;
  if (packed) {
    c.unpacked++;
    c.unpacked_bytes += dksh.size();
    c.unpack_ns += unpack_ns;
  }
  return true;
}

void StartDkshCacheSync(DkshCache &c) {
  if (!c.sync_started.exchange(true, std::memory_order_acq_rel))
    // Port 537 (pgr3-nx, 2026-12-03, con94: the game closed at its first stored compile): not detached. This libnx
    // has no pthread_detach, so std::thread::detach threw std::system_error ("Function not implemented")
    // and std::terminate ended the game. The thread runs for the process's life (as StartLongLivedThread's
    // fallback in banjo_renut_tuning.cpp: its std::thread is never joined nor destroyed).
    new std::thread(DkshCacheSyncMain, &c);
}

bool DkshOfRecord(std::vector<uint8_t> &dksh, ZSTD_DDict *dict, DkshUnpacked &unpacked);
// The record at 'offset' (dksh holds its size) through this thread's handle; false: read it under the lock instead.
// Port 638: a version 2 record's frame unpacked with 'dict' (null: not a version 2 cache) into dksh; 'unpacked' says
// how much (0: it was a plain DKSH).
bool ReadDkshUnlocked(const std::string &path, long offset, std::vector<uint8_t> &dksh, ZSTD_DDict *dict,
                      DkshUnpacked &unpacked) {
  DkshReader &r = t_dksh_reader;
  if (r.refused || path.empty())
    return false;
  if (!r.file) {
    r.file = std::fopen(path.c_str(), "rb");
    if (!r.file) {
      r.refused = true;
      static std::atomic<bool> logged{false};
      if (!logged.exchange(true))
        REXLOG_WARN("[deko3d] DKSH cache {}: a second read handle could not be opened; reads stay under the cache's "
                    "lock (renut_dksh_unlocked_reads)",
                    path);
      return false;
    }
    std::setvbuf(r.file, nullptr, _IONBF, 0);
  }
  if (dksh.size() < sizeof(uint32_t) || std::fseek(r.file, offset, SEEK_SET) != 0 ||
      std::fread(dksh.data(), 1, dksh.size(), r.file) != dksh.size())
    return false;
  return DkshOfRecord(dksh, dict, unpacked);
}

// A record's bytes, from the card or (port 1147) from memory, as its DKSH; false: neither a DKSH nor a sound frame.
bool DkshOfRecord(std::vector<uint8_t> &dksh, ZSTD_DDict *dict, DkshUnpacked &unpacked) {
  DkshReader &r = t_dksh_reader;
  uint32_t magic = 0;
  if (dksh.size() < sizeof(magic))
    return false;
  std::memcpy(&magic, dksh.data(), sizeof(magic));
  if (magic == kDkshMagic)
    return true;
  // Port 638: a version 2 record's zstd frame, unpacked here (its checks as the locked path's); anything else, or a
  // frame that does not unpack, goes to the locked path, which drops the record.
  if (magic != kZstdMagic || !dict)
    return false;
  if (!r.dctx && !(r.dctx = ZSTD_createDCtx()))
    return false;
  const auto t0 = std::chrono::steady_clock::now();
  r.frame.swap(dksh);
  const unsigned long long n = ZSTD_getFrameContentSize(r.frame.data(), r.frame.size());
  if (n == ZSTD_CONTENTSIZE_UNKNOWN || n == ZSTD_CONTENTSIZE_ERROR || n < 64 || n > (16u << 20)) {
    r.frame.swap(dksh);
    return false;
  }
  dksh.resize(size_t(n));
  const size_t got = ZSTD_decompress_usingDDict(r.dctx, dksh.data(), dksh.size(), r.frame.data(), r.frame.size(), dict);
  if (ZSTD_isError(got) || got != n || (std::memcpy(&magic, dksh.data(), sizeof(magic)), magic != kDkshMagic)) {
    dksh.resize(r.frame.size());
    std::memcpy(dksh.data(), r.frame.data(), r.frame.size());  // the frame back, for the locked path's size
    return false;
  }
  unpacked.bytes = n;
  unpacked.ns = uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
  return true;
}

// Port 1147: a record that waits to be written, or one the file's image in memory holds. False: from the card as before (a record
// that is not sound too: the read under the lock drops it).
bool LookupDkshInMemory(DkshCache &c, uint64_t key, std::vector<uint8_t> &dksh) {
  DkshWriteQueue::Bytes waiting;
  std::shared_ptr<const std::vector<uint8_t>> image;
  size_t at = 0, size = 0;
  {
    std::lock_guard<std::mutex> lock(c.mutex);
    waiting = c.waiting.Find(key);
    if (waiting) {
      c.hits++;
    } else if (c.image) {
      const auto it = c.index.find(key);
      if (it == c.index.end() || it->second.first < 0 ||
          uint64_t(it->second.first) + it->second.second > c.image->size())
        return false;
      image = c.image;
      at = size_t(it->second.first);
      size = it->second.second;
    }
  }
  if (waiting) {
    dksh = *waiting;
    return true;
  }
  if (!image)
    return false;
  dksh.assign(image->data() + at, image->data() + at + size);
  DkshUnpacked unpacked;
  if (!DkshOfRecord(dksh, c.dict, unpacked))
    return false;
  std::lock_guard<std::mutex> lock(c.mutex);
  c.hits++;
  c.image_hits++;
  if (unpacked.bytes) {
    c.unpacked++;
    c.unpacked_bytes += unpacked.bytes;
    c.unpack_ns += unpacked.ns;
  }
  return true;
}

// renut-nx (2026-11-22, the user: the slow boot): the cache's start was 101-105 s on the console at every start since
// at least c40 (195,826 variants). The walk sought to each record and read its 16-byte head: a seek drops stdio's
// buffer, so each record was a small read at a new place on the SD card. Now (1) NAME.idx beside the cache lists its
// records' keys, offsets and sizes (16 bytes each, ~3 MB), read in one go; it holds the cache's length when written
// and the first and last records' heads, checked against the cache; records appended after it (a run's compiles) are
// walked from its end, and a cache it does not match is walked whole. (2) The walk reads the cache in 4 MB pieces and
// finds the heads inside them. The index is written again (NAME.idx.new, then renamed) when the walk found records.
// Credit: the cache format and the walk are banjo-nx's (2026-10-18, its record cut of 2026-10-20).
struct CacheIndexHead {
  char magic[4];     // "BDKI"
  uint32_t version;  // 1
  char tag[16];      // kCacheTag
  uint64_t length;   // the cache's end of whole records when the index was written
  uint64_t count;    // records listed
  uint64_t first_key, last_key;
  uint64_t first_at, last_at;  // the first and the last listed record's DKSH offsets
  uint32_t first_size, last_size;
};
struct CacheIndexRecord {
  uint64_t key;
  uint64_t at_size;  // the DKSH's offset (low 40 bits) and its size (high 24 bits)
};
static_assert(sizeof(CacheIndexRecord) == 16, "16-byte index records");
constexpr uint64_t kIndexAtMask = 0xFFFFFFFFFFull;

// One record head (key, size, the DKSH magic) at `at`: false when there is not one.
bool ReadCacheHead(FILE *f, long at, long length, uint64_t &key, uint32_t &size) {
  uint32_t magic = 0;
  return at >= 0 && at + 16 <= length && std::fseek(f, at, SEEK_SET) == 0 && std::fread(&key, 8, 1, f) == 1 &&
         std::fread(&size, 4, 1, f) == 1 && std::fread(&magic, 4, 1, f) == 1 && size <= (16u << 20) &&
         at + 12 + long(size) <= length && RecordMagicOk(magic, size);
}

// The index, when it matches the cache: c.index filled, the end of its records returned; else -1 (nothing kept).
long ReadCacheIndex(DkshCache &c, long length) {
  FILE *f = std::fopen((c.path + ".idx").c_str(), "rb");
  if (!f)
    return -1;
  CacheIndexHead h{};
  bool ok = std::fread(&h, sizeof(h), 1, f) == 1 && std::memcmp(h.magic, "BDKI", 4) == 0 && h.version == 1 &&
            std::memcmp(h.tag, kCacheTag, sizeof(kCacheTag)) == 0 && long(h.length) <= length && h.count > 0 &&
            h.count < (16u << 20);
  std::vector<CacheIndexRecord> records;
  if (ok) {
    records.resize(size_t(h.count));
    ok = std::fread(records.data(), sizeof(CacheIndexRecord), records.size(), f) == records.size();
  }
  std::fclose(f);
  uint64_t key = 0;
  uint32_t size = 0;
  if (!ok || !ReadCacheHead(c.file, long(h.first_at) - 12, length, key, size) || key != h.first_key ||
      size != h.first_size || !ReadCacheHead(c.file, long(h.last_at) - 12, length, key, size) || key != h.last_key ||
      size != h.last_size || long(h.last_at) + long(size) != long(h.length))
    return -1;
  c.index.reserve(records.size() + 4096);
  for (const CacheIndexRecord &r : records)
    c.index[r.key] = {long(r.at_size & kIndexAtMask), uint32_t(r.at_size >> 40)};
  return long(h.length);
}

// The cache's records from `at` on, read in 4 MB pieces: the end of the last whole record.
long WalkCacheRecords(DkshCache &c, long at, long length) {
  constexpr size_t kPiece = 4u << 20;
  std::vector<uint8_t> buf(kPiece);
  long buf_at = -1;  // the file offset of buf[0]
  size_t buf_len = 0;
  while (at + 16 <= length) {
    if (buf_at < 0 || at < buf_at || at + 16 > buf_at + long(buf_len)) {
      if (std::fseek(c.file, at, SEEK_SET) != 0)
        break;
      buf_at = at;
      buf_len = std::fread(buf.data(), 1, std::min<size_t>(kPiece, size_t(length - at)), c.file);
      if (buf_len < 16)
        break;
    }
    const uint8_t *p = buf.data() + (at - buf_at);
    uint64_t key;
    uint32_t size, magic;
    std::memcpy(&key, p, 8);
    std::memcpy(&size, p + 8, 4);
    std::memcpy(&magic, p + 12, 4);
    if (size > (16u << 20) || at + 12 + long(size) > length || !RecordMagicOk(magic, size))
      break;
    c.index[key] = {at + 12, size};
    at += 12 + long(size);
  }
  return at;
}

void WriteCacheIndex(const DkshCache &c) {
  if (c.index.empty())
    return;
  std::vector<CacheIndexRecord> records;
  records.reserve(c.index.size());
  for (const auto &[key, v] : c.index)
    records.push_back({key, uint64_t(v.first) | (uint64_t(v.second) << 40)});
  std::sort(records.begin(), records.end(), [](const CacheIndexRecord &a, const CacheIndexRecord &b) {
    return (a.at_size & kIndexAtMask) < (b.at_size & kIndexAtMask);
  });
  CacheIndexHead h{};
  std::memcpy(h.magic, "BDKI", 4);
  h.version = 1;
  std::memcpy(h.tag, kCacheTag, sizeof(kCacheTag));
  h.length = uint64_t(c.end);
  h.count = records.size();
  h.first_key = records.front().key;
  h.first_at = records.front().at_size & kIndexAtMask;
  h.first_size = uint32_t(records.front().at_size >> 40);
  h.last_key = records.back().key;
  h.last_at = records.back().at_size & kIndexAtMask;
  h.last_size = uint32_t(records.back().at_size >> 40);
  const std::string path = c.path + ".idx", tmp = path + ".new";
  FILE *f = std::fopen(tmp.c_str(), "wb");
  if (!f)
    return;
  const bool ok = std::fwrite(&h, sizeof(h), 1, f) == 1 &&
                  std::fwrite(records.data(), sizeof(CacheIndexRecord), records.size(), f) == records.size();
  if (std::fclose(f) == 0 && ok) {
    std::remove(path.c_str());
    if (std::rename(tmp.c_str(), path.c_str()) == 0)
      return;
  }
  std::remove(tmp.c_str());
}

[[gnu::cold]] void LoadCache() {
  DkshCache &c = g_cache;
  // banjo-nx (2026-10-18): the code uam makes with other flags (banjo_deko3d_uam_prmt, banjo_deko3d_uam_gvn off) has a
  // cache of its own.
  const unsigned flags = Deko3DUamFlags(), flags2 = Deko3DUamFlags2();  // port 794: the second word, _x<it> when not 0
  c.path = DekoFile(flags == 1471u && !flags2
                                ? std::string("deko3d_shaders.bin")
                                : "deko3d_shaders_f" + std::to_string(flags) +
                                      (flags2 ? "_x" + std::to_string(flags2) : std::string()) + ".bin").string();
  c.file = std::fopen(c.path.c_str(), "r+b");
  bool fresh = c.file == nullptr;
  if (c.file) {
    char head[24] = {};
    uint32_t version = 0, dict_size = 0;
    bool head_ok = std::fread(head, 1, sizeof(head), c.file) == sizeof(head) && std::memcmp(head, "BDKC", 4) == 0 &&
                   std::memcmp(head + 8, kCacheTag, sizeof(kCacheTag)) == 0;
    if (head_ok) {
      std::memcpy(&version, head + 4, 4);
      head_ok = version == 1 || version == 2;
    }
    // ssasr-nx (2026-12-02): version 2's dictionary (see kZstdMagic)
    if (head_ok && version == 2) {
      std::vector<uint8_t> dict;
      head_ok = std::fread(&dict_size, 4, 1, c.file) == 1 && dict_size >= 8 && dict_size <= kCacheMaxDict;
      if (head_ok) {
        dict.resize(dict_size);
        head_ok = std::fread(dict.data(), 1, dict.size(), c.file) == dict.size();
      }
      if (head_ok) {
        c.dict = ZSTD_createDDict(dict.data(), dict.size());
        c.dctx = ZSTD_createDCtx();
        head_ok = c.dict && c.dctx;
        c.records_at = long(sizeof(head)) + 4 + long(dict_size);
      }
    }
    if (!head_ok) {
      REXLOG_INFO("[deko3d] DKSH cache {}: another compiler's or unreadable; starting it over", c.path);
      std::fclose(c.file);
      c.file = nullptr;
      fresh = true;
    }
    else {
      std::fseek(c.file, 0, SEEK_END);
      const long length = std::ftell(c.file);
      // Records up to the first that is not whole: its size runs past the end, or its data is not a DKSH (an append
      // the process did not finish). The file is cut there and new records follow the good ones. Before, appends
      // went after such a record, where the next start's walk never found them: Ryujinx runs 20-22 compiled the same
      // ~30 shaders on every start.
      // renut-nx (2026-11-22): the index's records, then the walk from where they end (WalkCacheRecords: 4 MB pieces).
      const auto t0 = std::chrono::steady_clock::now();
      const bool use_index = REXCVAR_GET(banjo_deko3d_cache_index);
      const long indexed = use_index ? ReadCacheIndex(c, length) : -1;
      const size_t from_index = c.index.size();
      long at = indexed > 0 ? indexed : c.records_at;
      at = WalkCacheRecords(c, at, length);
      c.end = at;
      const bool walked = at != (indexed > 0 ? indexed : c.records_at);
      if (at != length) {
        REXLOG_WARN("[deko3d] DKSH cache {}: {} bytes after the last whole record ({} of them) dropped", c.path,
                    length - at, c.index.size());
        std::fflush(c.file);
        if (ftruncate(fileno(c.file), at) != 0)
          REXLOG_WARN("[deko3d] DKSH cache {}: could not be cut; new records overwrite the rest", c.path);
      }
      if (use_index && (walked || indexed < 0))
        WriteCacheIndex(c);
      REXLOG_INFO("[deko3d] DKSH cache {}: read in {} ms ({} records from its index{}, {} walked{})", c.path,
                  std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(),
                  from_index, use_index ? (indexed < 0 ? ": none or not this cache's" : "") : ": off",
                  c.index.size() - from_index, use_index && (walked || indexed < 0) ? "; the index written" : "");
    }
  }
  if (fresh) {
    c.file = std::fopen(c.path.c_str(), "w+b");
    if (c.file) {
      char head[24] = {'B', 'D', 'K', 'C', 1, 0, 0, 0};
      std::memcpy(head + 8, kCacheTag, sizeof(kCacheTag));
      std::fwrite(head, 1, sizeof(head), c.file);
      std::fflush(c.file);
      c.end = sizeof(head);
    }
  }
  // nfsmw_shaders_en_ram (about 8 MB for this game; a cache past 64 MB is another game's or broken: read as before).
  if (c.file && REXCVAR_GET(nfsmw_shaders_en_ram) && c.end > 0 && c.end <= (64l << 20)) {
    c.whole.resize(size_t(c.end));
    c.in_memory = std::fseek(c.file, 0, SEEK_SET) == 0 &&
                  std::fread(c.whole.data(), 1, c.whole.size(), c.file) == c.whole.size();
    if (!c.in_memory)
      std::vector<uint8_t>().swap(c.whole);
    REXLOG_INFO("[deko3d] DKSH cache {}: {}", c.path,
                c.in_memory ? fmt::format("{} KB in memory: no thread waits for the card while the game runs",
                                          c.whole.size() >> 10)
                            : std::string("could not be read whole; each shader is read from the card"));
  }
  REXLOG_INFO("[deko3d] DKSH cache {}: {} variants{}{}", c.path, c.index.size(), c.file ? "" : " (cannot write it)",
              c.dict ? fmt::format(" (version 2: a {}-byte dictionary; its frames are unpacked as they are read)",
                                   c.records_at - 28)
                     : std::string());
  // Port 1147 (renut_dksh_in_memory_mb, 0: nothing).
  const uint64_t most = uint64_t(std::clamp<int32_t>(REXCVAR_GET(renut_dksh_in_memory_mb), 0, 512)) << 20;
  if (most && c.file && c.end > c.records_at) {
    const uint64_t room = plume::Deko3DHeapRoomBytes();
    if (uint64_t(c.end) <= most && room >= uint64_t(c.end) + (1ull << 30)) {
      c.image_wanted = c.end;
      StartDkshCacheSync(c);
    } else {
      REXLOG_INFO("[deko3d] DKSH cache {}: {} MB, {} MB of heap left: not taken into memory (renut_dksh_in_memory_mb {})",
                  c.path, c.end >> 20, room >> 20, most >> 20);
    }
  }
}

}  // namespace

bool PackageAvailable() { return OpenInstalled().ok || Open().ok; }

bool InstalledShaderTable(std::vector<ShaderCacheEntry> &entries, std::vector<ShaderVertexInput> &inputs,
                          std::vector<ShaderLiteral> &literals) {
  InstalledPackage &p = OpenInstalled();
  if (!p.ok)
    return false;
  entries.resize(p.entries.size());
  for (size_t i = 0; i < p.entries.size(); ++i) {
    const InstalledInfo &n = p.info[i];
    ShaderCacheEntry &e = entries[i];
    e = {};
    e.hash = p.entries[i].hash;
    e.specConstantsMask = n.specConstantsMask;
    e.vertexFetchMemoryMask = n.vertexFetchMemoryMask;
    e.textureFetchMask = n.textureFetchMask;
    std::memcpy(e.memExportConstants, n.memExportConstants, sizeof(e.memExportConstants));
    std::memcpy(e.floatConstants, n.floatConstants, sizeof(e.floatConstants));
    e.vertexInputOffset = n.vertexInputOffset;
    e.vertexInputCount = n.vertexInputCount;
    e.literalOffset = n.literalOffset;
    e.literalCount = n.literalCount;
    e.shaderFlags = n.shaderFlags;
  }
  inputs = p.inputs;
  literals = p.literals;
  return true;
}

#if defined(PLUME_DEKO3D)

// Port 699 (Street12-NX v0.91.0, 2026-12-05, the user there: "Address the shader-cache loading stutter through preloading,
// without introducing excessive startup times or memory usage"; its console logs: ~30 render target blocks made in a match's
// first frames, 20-80 ms each and 3.6 and 15.5 s once, on the render thread; GPL-3.0): the largest set of render target
// blocks alive at once is kept in deko3d_targets.txt (sizes in bytes, one a line; written when a session's set passes the
// file's), and those blocks are made at the next start on a background thread, into the target block cache
// (sasrt_target_block_cache_mb), so the first match takes them as the later ones take its own. The same memory a match holds
// anyway, held from the start; given back with the cache at the memory governor's low mark. OFF here (0): memory held from
// the start, and a file on the SD card, for a game that has the stutter and the room (FIFA Street: 128).
REXCVAR_DEFINE_INT32(street12_target_preload_mb, 0, "Street12/Performance",
                     "MB of render target blocks made ahead at the start from deko3d_targets.txt (the largest set a "
                     "session had alive at once), for the first match's start; needs sasrt_target_block_cache_mb. 0: none "
                     "(and the file not written, nothing noted)")
    .range(0, 512)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

static uint64_t g_target_preload_known = 0;     // the bytes deko3d_targets.txt lists (or this session wrote)
static std::vector<uint32_t> g_target_preload;  // read at the start; handed over once the device is made (Report)

static void PreloadTargetBlocks() {
  const int mb = REXCVAR_GET(street12_target_preload_mb);
  if (mb <= 0)
    return;
  plume::Deko3DTrackTargetPeak(true);
  const std::string path = DekoFile("deko3d_targets.txt").string();
  std::vector<uint32_t> sizes;
  uint64_t bytes = 0;
  if (FILE *f = std::fopen(path.c_str(), "r")) {
    unsigned long v = 0;
    while (sizes.size() < 256 && std::fscanf(f, "%lu", &v) == 1)
      if (v >= (1ul << 20) && v <= (64ul << 20)) {
        sizes.push_back(uint32_t(v));
        bytes += v;
      }
    std::fclose(f);
  }
  g_target_preload_known = bytes;
  if (sizes.empty()) {
    REXLOG_INFO("[deko3d] no render target sizes in {}: the first match makes its blocks as it starts", path);
    return;
  }
  REXLOG_INFO("[deko3d] {} render target blocks ({} MB) listed in {}; up to {} MB made ahead once the device is made",
              sizes.size(), bytes >> 20, path, mb);
  g_target_preload = std::move(sizes);
}

static void SaveTargetPeak() {
  if (REXCVAR_GET(street12_target_preload_mb) <= 0)
    return;
  // The list read at the start, made ahead now (the device is made after LoadCache, before the first report).
  if (!g_target_preload.empty() &&
      plume::Deko3DPreloadTargetBlocks(g_target_preload, uint64_t(REXCVAR_GET(street12_target_preload_mb)) << 20))
    std::vector<uint32_t>().swap(g_target_preload);
  std::vector<uint32_t> sizes;
  uint64_t bytes = 0;
  if (!plume::Deko3DTargetPeakSizes(sizes, bytes) || bytes <= g_target_preload_known)
    return;
  g_target_preload_known = bytes;
  const std::string path = DekoFile("deko3d_targets.txt").string();
  if (FILE *f = std::fopen(path.c_str(), "w")) {
    for (uint32_t s : sizes)
      std::fprintf(f, "%u\n", s);
    std::fclose(f);
    REXLOG_INFO("[deko3d] {}: {} render target blocks ({} MB), the most alive at once so far", path, sizes.size(),
                bytes >> 20);
  }
}

// banjo-nx (2026-11-01): a shader's GLSL from the package that has it, the installer's first (empty: in neither, or it did
// not unpack). in_memory: that package is in memory (unpacking it again later reads no card).
static std::string UnpackGlsl(uint64_t hash, uint32_t &stage, bool &in_memory) {
  InstalledPackage &f = OpenInstalled();
  Package &p = Open();
  const PackageEntry *installed = Find(f, hash);
  const PackageEntry *e = installed ? installed : Find(p, hash);
  in_memory = false;
  if (!e) {
    static int logged = 0;
    if ((f.ok || p.ok) && logged++ < 16)
      REXLOG_ERROR("[deko3d] shader {:016X} is in no GLSL package", hash);
    return {};
  }
  stage = e->stage;
  std::string text(e->size, '\0');
  if (installed && f.ddict) {
    // banjo-nx (2026-10-23): from memory (a package with a dictionary).
    std::lock_guard<std::mutex> lock(f.mutex);
    const size_t n = ZSTD_decompress_usingDDict(f.dctx, text.data(), e->size, f.data.data() + e->offset,
                                                e->compressedSize, f.ddict);
    if (ZSTD_isError(n) || n != e->size) {
      REXLOG_ERROR("[deko3d] shader {:016X}: the installed GLSL did not unpack ({})", hash,
                   ZSTD_isError(n) ? ZSTD_getErrorName(n) : "short");
      return {};
    }
    in_memory = true;
  } else if (installed) {
    std::lock_guard<std::mutex> lock(f.mutex);
    const bool memory = !f.data.empty();  // nfsmw_shaders_en_ram (entries checked against the length at the open)
    std::vector<uint8_t> frame(memory ? 0 : e->compressedSize);
    const bool read = memory || std::fseek(f.file, long(f.data_offset + e->offset), SEEK_SET) == 0 &&
                      std::fread(frame.data(), 1, frame.size(), f.file) == frame.size();
    const size_t n = read ? ZSTD_decompressDCtx(f.dctx, text.data(), e->size,
                                                memory ? f.data.data() + e->offset : frame.data(), e->compressedSize)
                          : 0;
    if (!read || ZSTD_isError(n) || n != e->size) {
      REXLOG_ERROR("[deko3d] shader {:016X}: the installed GLSL did not read ({})", hash,
                   !read ? "card" : ZSTD_isError(n) ? ZSTD_getErrorName(n) : "short");
      return {};
    }
  } else {
    std::lock_guard<std::mutex> lock(p.mutex);
    const size_t n = p.dict ? ZSTD_decompress_usingDDict(p.dctx, text.data(), e->size, p.data + e->offset,
                                                         e->compressedSize, p.dict)
                            : ZSTD_decompressDCtx(p.dctx, text.data(), e->size, p.data + e->offset, e->compressedSize);
    if (ZSTD_isError(n) || n != e->size) {
      REXLOG_ERROR("[deko3d] shader {:016X}: the GLSL did not unpack ({})", hash,
                   ZSTD_isError(n) ? ZSTD_getErrorName(n) : "short");
      return {};
    }
    in_memory = true;
  }
  return text;
}

std::unique_ptr<plume::RenderShader> CreateGameShader(plume::RenderDevice *device, uint64_t hash) {
  // The installer's package first (made from the player's files), then the NRO's own.
  if (!device)
    return nullptr;
  uint32_t stage = 0;
  bool in_memory = false;
  const std::string glsl = UnpackGlsl(hash, stage, in_memory);
  if (glsl.empty())
    return nullptr;
  std::vector<uint8_t> blob(sizeof(plume::Deko3DShaderBlob) + glsl.size());
  plume::Deko3DShaderBlob header;
  header.stage = stage;
  header.glslSize = uint32_t(glsl.size());
  header.dkshSize = 0;
  std::memcpy(blob.data(), &header, sizeof(header));
  std::memcpy(blob.data() + sizeof(header), glsl.data(), glsl.size());
  auto shader = device->createShader(blob.data(), blob.size(), "main", plume::RenderShaderFormat::DEKO3D);
  if (shader) {
    shader->setName(fmt::format("{}_{:016X}", stage == 4 ? "ps" : "vs", hash));
    // banjo-nx (2026-11-01, the console's out-of-memory crash): the text is not kept with the shader; plume unpacks it
    // again when a new variant needs it (plume::Deko3DGlslSource). A package read from the card keeps it, as before.
    if (in_memory) {
      plume::Deko3DShaderSetGlslLoader(shader.get(), [hash] {
        uint32_t st = 0;
        bool mem = false;
        return UnpackGlsl(hash, st, mem);
      });
    }
  }
  return shader;
}

// Port 161 (from fnxf_xiii, its note of 2026-11-05; banjo_deko3d_log_writer): deko3d.log's writer. The back end's
// progress lines (its memory blocks, the compile threads, the swapchain, the first presents) are queued and written and
// flushed by a thread of their own: each line was a write and a flush of the card on the thread that said it, the
// render thread's for the "memory block" lines of an area's new buffers (fnxf_xiii: 16 ms of such writes in one
// frame). Any other line (a failure, a guard, a fence that does not signal) is written and flushed at once on its own
// thread, after the queued ones, so a crash right after it still has it in the file.
class DiagLogWriter {
 public:
  static DiagLogWriter &Instance() {
    static DiagLogWriter w;
    return w;
  }
  void Open(FILE *file) { file_ = file; }
  void Queue(const char *line) {
    bool start = false;
    {
      std::lock_guard lock(queue_mutex_);
      queue_.emplace_back(line);
      start = !started_;
      started_ = true;
    }
    if (start)
      banjo::renut_gpu::StartLongLivedThread([] { Instance().Loop(); }, 32 * 1024);
    cv_.notify_one();
  }
  void WriteNow(const char *line) {
    std::vector<std::string> lines;
    {
      std::lock_guard lock(queue_mutex_);
      lines.swap(queue_);
    }
    std::lock_guard lock(file_mutex_);
    if (!file_)
      return;
    for (const std::string &l : lines)
      std::fprintf(file_, "%s\n", l.c_str());
    std::fprintf(file_, "%s\n", line);
    std::fflush(file_);
  }

 private:
  void Loop() {
    for (;;) {
      std::vector<std::string> lines;
      {
        std::unique_lock lock(queue_mutex_);
        cv_.wait(lock, [this] { return !queue_.empty(); });
        lines.swap(queue_);
      }
      std::lock_guard lock(file_mutex_);
      if (!file_)
        continue;
      for (const std::string &l : lines)
        std::fprintf(file_, "%s\n", l.c_str());
      std::fflush(file_);
    }
  }
  std::mutex queue_mutex_, file_mutex_;
  std::condition_variable cv_;
  std::vector<std::string> queue_;
  bool started_ = false;
  FILE *file_ = nullptr;
};

bool Deko3DProgressLine(const char *message) {
  static constexpr const char *kProgress[] = {
      "device: creating", "image heap:", "buffer arena:", "device ready:", "memory block:", "blocks:", "uam thread:",
      "uam: compile", "uam: run-time variant", "uam background thread:", "uam queue:", "shader code: block",
      "trace ", "self-test", "swapchain:", "present ", "nvservices: a GPU submission",
      // 2026-12-20 (issue 18): said by the render thread while a race streams (new memory), and the compiles' names
      "GPU region: grown", "uam: background", "uam: blocking", "uam: BLOCKING", "boost mode",
  };
  for (const char *prefix : kProgress)
    if (std::strncmp(message, prefix, std::strlen(prefix)) == 0)
      return true;
  return false;
}

// Behind port 1759 (28 December 2026): what a lookup found, unless its code never ends (plume_deko3d_program_end.h). A cache made with an
// older uam can hold such a program, and the cache's tag did not change with the mend (every port's cache would be compiled again
// for a few shaders, or none). The record is dropped as one that does not unpack: the shader is compiled again and stored
// behind it, and the later record is the one the next start finds.
bool CachedProgramEnds(DkshCache &c, uint64_t key, std::vector<uint8_t> &dksh) {
  if (plume::Deko3DProgramEnds(dksh.data(), dksh.size())) [[likely]]
    return true;
  dksh.clear();
  {
    std::lock_guard<std::mutex> lock(c.mutex);
    c.index.erase(key);
  }
  REXLOG_WARN("[deko3d] DKSH cache {}: the code of record {:016X} never ends (made by an older uam, port 1759); compiled again", c.path, key);
  return false;
}
template <typename Lookup>
auto OnlyWhatEnds(Lookup lookup) {
  return [lookup](uint64_t key, std::vector<uint8_t> &dksh) { return lookup(key, dksh) && CachedProgramEnds(g_cache, key, dksh); };
}

[[gnu::cold]] void InstallShaderCache() {
  // The back end's messages into this log (plume writes them to stderr otherwise), and into deko3d.log next to the NRO,
  // flushed at each line: the log's buffer is lost when the process dies. katamari-nx (2026-11-02): not with
  // log_level "off" (the user's PGO build: only the crash logs).
  static FILE *diag = REXCVAR_GET(log_level) == "off"
                          ? nullptr
                          : std::fopen(DekoFile("deko3d.log").string().c_str(), "w");
  static std::mutex diag_mutex;
  static const bool writer = REXCVAR_GET(banjo_deko3d_log_writer);  // port 161
  DiagLogWriter::Instance().Open(diag);
  plume::SetDeko3DLogCallback([](const char *message) {
    REXLOG_INFO("[deko3d] {}", message);
    if (writer) {  // port 161: see DiagLogWriter
      if (Deko3DProgressLine(message))
        DiagLogWriter::Instance().Queue(message);
      else
        DiagLogWriter::Instance().WriteNow(message);
      return;
    }
    std::lock_guard<std::mutex> lock(diag_mutex);
    if (diag) {
      std::fprintf(diag, "%s\n", message);
      std::fflush(diag);
    }
  });
  // banjo-nx (2026-10-18, GPU bandwidth): depth compression and Zcull, which the device and its textures take.
  plume::Deko3DOptions options;
  options.swapchainCompression = !SsasrPresentUncompressedOn();  // ssasr-nx (2026-12-01)
  options.swapchainOneBlock = REXCVAR_GET(renut_deko3d_swapchain_one_block);  // port 1248
  options.queryPoolUncached = REXCVAR_GET(renut_deko3d_query_uncached);  // port 1093
  options.maxComputeJobs = uint32_t(std::clamp(int(REXCVAR_GET(renut_lsfg_compute_jobs)), 128, 4096));  // port 750
  options.swapchainOpaque = DrawIntoSwapImageOn() && !SsasrPresentComputeOn();  // port 1546 (video.cpp gives the swap chain its format)
  options.swapchainLoadStore = SsasrPresentComputeOn();           // ssasr-nx (2026-12-01): present_lut_cs's target
  options.depthCompression = Deko3DDepthCompressionOn();
  options.zcull = Deko3DZcullOn();
  options.msaaPositions = Deko3DMsaaPositionsOn();  // 2026-10-30, from sasrt-nx
  options.alphaToCoverageDither = Deko3DA2cDitherOn();
  options.stripRestart = Deko3DStripRestartOn();
  options.vsOutputs = Deko3DVsOutputsOn();
  options.uamFlags = Deko3DUamFlags();
  options.uamFlags2 = Deko3DUamFlags2() | (REXCVAR_GET(renut_deko3d_uam_skip_repeats) ? 0u : 49152u);  // ports 794, 1941, 1942
  options.logMisses = REXCVAR_GET(banjo_deko3d_log_misses);  // banjo-nx (2026-11-20)
  options.logEveryCompile = REXCVAR_GET(s4ep2_deko3d_log_every_compile);  // S4ep2-XBLA-nx
  options.mergeBarriers = Deko3DBarrierMergeOn();  // banjo-nx (2026-10-19, GPU)
  options.leanBarriers = Deko3DBarrierLeanOn();
  options.copyRunBarriers = REXCVAR_GET(banjo_deko3d_copy_run_barriers);  // port 161 (from fnxf_xiii)
  options.swapInterval = uint32_t(std::clamp<int32_t>(REXCVAR_GET(banjo_deko3d_swap_interval), 1, 4));  // port 165
  options.asyncVariants = Deko3DAsyncVariantsOn();  // banjo-nx (2026-10-21)
  // The uam thread on the background compile core, below the game's threads (2026-10-18).
  options.compileCore = Deko3DCompileCore();
  options.placeCompileThread = Deko3DCompileThreadPlacer();  // sasrt-nx (2026-11-22): sasrt_compile_threads_core -1
  options.compilePriority = Deko3DCompilePriority();
  options.compileLendDrawOnly = REXCVAR_GET(banjo_deko3d_compile_lend_draw_only);  // port 591 (Theft4-NX U45)
  options.backgroundCompileShare = Deko3DBackgroundCompileShare();  // 2026-10-23
  options.compileWaitBoost = Deko3DCompileWaitBoostOn();  // 2026-10-23
  options.fastFirstCompile = Deko3DFastFirstCompileOn();  // port 56 (mk9-nx)
  options.discardClears = REXCVAR_GET(banjo_deko3d_discard_clears);  // port 558 (watchdogs-nx)
  options.compileRecheck = REXCVAR_GET(banjo_deko3d_compile_recheck);  // port 564 (fnv-nx)
  options.rawInputsNoWait = REXCVAR_GET(renut_deko3d_raw_inputs_no_wait);  // port 1133 (clos2-nx)
  options.drawCompilesTurn = options.asyncVariants && REXCVAR_GET(renut_deko3d_draw_compiles_turn);  // port 1132 (BAO-NX)
  options.warpScratchKB = uint32_t(std::clamp<int32_t>(REXCVAR_GET(banjo_deko3d_warp_scratch_kb), 32, 1024));
  options.uamMaxGlslKB = uint32_t(std::max<int32_t>(REXCVAR_GET(banjo_deko3d_uam_max_glsl_kb), 0));
  options.asyncCacheReads = Deko3DAsyncCacheReadsOn();     // 2026-10-23
  options.vtxSlotBound = REXCVAR_GET(asura_deko3d_vtx_slot_bound);  // asura-nx
  options.userClipEnable = Deko3DUserClipEnable();  // renut-ultimate, from rr6-nx (2026-11-05)
  options.depthResolve = Deko3DDepthResolveOn();  // sasrt-nx (2026-10-21)
  options.depthResolveLazy = Deko3DDepthResolveLazyOn();  // renut-ultimate (2026-11-08)
  options.diagBarriers = REXCVAR_GET(sasrt_deko3d_diag_barriers);  // sasrt-nx (2026-11-08)
  options.descriptorCache = REXCVAR_GET(lo_deko3d_descriptor_cache);                       // port 59
  options.relaxedDescriptorCounters = REXCVAR_GET(lo_deko3d_relaxed_descriptor_counters);  // port 59
  options.vtxStateChecked = REXCVAR_GET(asura_deko3d_vtx_state_dedupe);  // asura-nx
  options.commandSlack = REXCVAR_GET(eot_deko3d_command_slack);          // port 774 (edge_of_time_nx)
  options.commandSpares = REXCVAR_GET(renut_deko3d_command_spares);      // port 2026
  options.ctrlChunksKept = REXCVAR_GET(renut_deko3d_ctrl_chunks_kept);   // port 1200 (fh1-nx)
  options.tiledPasses = uint32_t(std::max(0, REXCVAR_GET(renut_deko3d_tiled_passes)));  // port 1229 (fh1-nx)
  options.bindlessTracked = REXCVAR_GET(eot_deko3d_bindless_tracked);    // port 776
  options.emptiedSlotSize = REXCVAR_GET(eot_deko3d_emptied_slot_size);   // port 777
  options.blendWordsNeeded = REXCVAR_GET(dmc_deko3d_blend_words_needed);  // dmc_devil-nx
  options.srgbRegisterKept = REXCVAR_GET(dmc_deko3d_srgb_register_kept);  // dmc_devil-nx
  options.earlyProgramsMarked = REXCVAR_GET(renut_early_programs_marked);  // port 1285
  options.genericDropsWide = REXCVAR_GET(renut_deko3d_generic_drops_wide);  // port 986 (spacemarine-nx's PR 4)
  options.nameThread = &banjo::renut_gpu::NameHostThread;  // port 431 (it reads renut_name_host_threads)
  plume::Deko3DSetOptions(options);
#if defined(__SWITCH__)
  // Port 1241: read by libnx at nvInitialize, which dkDeviceCreate calls after this (nothing here opens nv before). The device's
  // first log line says the size in use.
  if (const int32_t mb = REXCVAR_GET(switch_nv_transfer_mb); mb > 0)
    __nx_nv_transfermem_size = uint32_t(std::min<int32_t>(mb, 64)) << 20;
#endif
  // Port 433 (2026-11-30; Theft4-NX's U30: a launch set banjo_deko3d_copy_run_barriers and no line could confirm it).
  REXLOG_INFO("[deko3d] barriers: merge {}, lean {}, copy runs without barriers {}, diagnostic {}", options.mergeBarriers,
              options.leanBarriers, options.copyRunBarriers, options.diagBarriers);
  sasrt::gpu_round::ApplyPlume();  // sasrt-nx (2026-11-08): the GPU round's items in plume (preciseDepthResolve)
  // banjo-nx (2026-10-28, the console's OOM): a block that finds no room in the heap gets the spare command buffers'.
  plume::Deko3DSetMemoryPressureCallback(+[] { ::renut::gpu::ReleaseSpareBuffersNow(); });
  plume::Deko3DSetGpuRegion(Deko3DGpuRegionOn());  // banjo-nx (2026-10-28, h10)
  plume::Deko3DSetVertexBufferDedupe(Deko3DVtxDedupeOn());  // banjo-nx (2026-10-26, Unleashed-style step 2)
  plume::Deko3DSetTextureSkip(Deko3DTextureSkipOn());       // banjo-nx (2026-10-27, render thread night)
  plume::Deko3DSetProvisionalCount(Deko3DProvisionalCountOn());  // banjo-nx (2026-10-28, render-thread round)
  LoadCache();
  PreloadTargetBlocks();  // port 699 (street12_target_preload_mb, 0: nothing)
  // banjo-nx (2026-10-23): the index only (asyncCacheReads).
  plume::SetDeko3DShaderCacheContains([](uint64_t key) {
    DkshCache &c = g_cache;
    std::lock_guard<std::mutex> lock(c.mutex);
    return c.file != nullptr && (c.index.count(key) != 0 || c.waiting.Has(key));  // port 1147: or made and not yet written
  });
  plume::SetDeko3DShaderCache(
      OnlyWhatEnds([](uint64_t key, std::vector<uint8_t> &dksh) {
        DkshCache &c = g_cache;
        if (c.in_memory)
          return LookupInMemory(c, key, dksh);
        if (LookupDkshInMemory(c, key, dksh))  // port 1147
          return true;
        if (DkshUnlockedReadsOn()) {  // port 473: the lock only to find the record
          long offset = 0;
          {
            std::lock_guard<std::mutex> lock(c.mutex);
            auto it = c.index.find(key);
            if (it == c.index.end() || !c.file) {
              c.misses++;
              return false;
            }
            offset = it->second.first;
            dksh.resize(it->second.second);
          }
          DkshUnpacked unpacked;  // port 638: a version 2 frame unpacked here
          if (ReadDkshUnlocked(c.path, offset, dksh, c.dict, unpacked)) {
            const uint64_t n = g_dksh_unlocked_reads.fetch_add(1, std::memory_order_relaxed) + 1;
            std::lock_guard<std::mutex> lock(c.mutex);
            c.hits++;
            if (unpacked.bytes) {
              c.unpacked++;
              c.unpacked_bytes += unpacked.bytes;
              c.unpack_ns += unpacked.ns;
            }
            if (n == 1 || ((n & (n - 1)) == 0 && n >= 1024))  // the first, then powers of two
              REXLOG_INFO("[deko3d] DKSH cache reads without its lock (renut_dksh_unlocked_reads): {}, {} under it",
                          n, g_dksh_locked_reads.load(std::memory_order_relaxed));
            return true;
          }
          g_dksh_locked_reads.fetch_add(1, std::memory_order_relaxed);
          // As before, below: a handle refused, or the record's bytes wrong (it is dropped there).
        }
        std::lock_guard<std::mutex> lock(c.mutex);
        auto it = c.index.find(key);
        if (it == c.index.end() || !c.file) {
          c.misses++;
          return false;
        }
        dksh.resize(it->second.second);
        uint32_t magic = 0;
        bool read = false;
        {  // port 525: the one handle's position is the stores' too (file_mutex inside mutex, never the other way)
          std::lock_guard<std::mutex> file_lock(c.file_mutex);
          read = std::fseek(c.file, it->second.first, SEEK_SET) == 0 &&
                 std::fread(dksh.data(), 1, dksh.size(), c.file) == dksh.size();
        }
        if (!read ||
            (std::memcpy(&magic, dksh.data(), sizeof(magic)), magic != kDkshMagic && magic != kZstdMagic)) {
          c.misses++;
          c.index.erase(it);
          return false;
        }
        if (magic == kZstdMagic) {  // ssasr-nx (2026-12-02): a version 2 record's frame, unpacked with the dictionary
          const auto t0 = std::chrono::steady_clock::now();
          c.frame.swap(dksh);
          const unsigned long long n = ZSTD_getFrameContentSize(c.frame.data(), c.frame.size());
          bool ok = c.dict && c.dctx && n != ZSTD_CONTENTSIZE_UNKNOWN && n != ZSTD_CONTENTSIZE_ERROR && n >= 64 &&
                    n <= (16u << 20);
          if (ok) {
            dksh.resize(size_t(n));
            const size_t got = ZSTD_decompress_usingDDict(c.dctx, dksh.data(), dksh.size(), c.frame.data(),
                                                          c.frame.size(), c.dict);
            ok = !ZSTD_isError(got) && got == n && (std::memcpy(&magic, dksh.data(), sizeof(magic)), magic == kDkshMagic);
          }
          if (!ok) {
            REXLOG_WARN("[deko3d] DKSH cache {}: record {:016X} did not unpack; compiled again", c.path, key);
            c.misses++;
            c.index.erase(it);
            return false;
          }
          c.unpacked++;
          c.unpacked_bytes += n;
          c.unpack_ns += uint64_t(
              std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        }
        c.hits++;
        return true;
      }),
      [](uint64_t key, const std::vector<uint8_t> &dksh) {
        DkshCache &c = g_cache;
        if (c.in_memory) {
          {
            std::lock_guard<std::mutex> lock(c.mutex);
            if (!c.file || c.read_only || c.index.count(key) || dksh.size() < 64)
              return;
            auto record = std::make_shared<const std::vector<uint8_t>>(dksh);
            c.made.emplace(key, record);
            c.index[key] = {-1, uint32_t(dksh.size())};  // found in 'made'
            c.to_write.emplace_back(key, std::move(record));
            c.added++;
          }
          StartDkshCacheSync(c);
          return;
        }
        if (DkshStoreUnlockedOn()) {  // port 525 (lp3-nx): the index lock free while the record is written
          static const bool behind = REXCVAR_GET(renut_dksh_write_behind);
          bool queued = false;  // port 1147: the cache's thread writes it; every lookup finds it from here on
          {
            std::lock_guard<std::mutex> lock(c.mutex);
            if (!c.file || c.read_only || c.index.count(key) || dksh.size() < 64 || c.waiting.Has(key) ||
                c.storing.count(key))
              return;
            queued = behind && c.waiting.Add(key, dksh);
            if (!queued)
              c.storing.insert(key);
          }
          if (queued) {
            c.dirty.store(true, std::memory_order_release);
            StartDkshCacheSync(c);
            return;
          }
          const uint32_t size = uint32_t(dksh.size());
          std::vector<uint8_t> record(12 + dksh.size());
          std::memcpy(record.data(), &key, sizeof(key));
          std::memcpy(record.data() + 8, &size, sizeof(size));
          std::memcpy(record.data() + 12, dksh.data(), dksh.size());
          long at = 0;
          bool written = false;
          {
            std::lock_guard<std::mutex> file_lock(c.file_mutex);
            at = c.end;
            TestCardStall();
            written = std::fseek(c.file, at, SEEK_SET) == 0 &&
                      std::fwrite(record.data(), 1, record.size(), c.file) == record.size() && std::fflush(c.file) == 0;
            if (written)
              c.end += long(record.size());
          }
          {
            std::lock_guard<std::mutex> lock(c.mutex);
            c.storing.erase(key);
            if (written) {
              c.index[key] = {at + 12, size};  // published once whole and flushed (a reader's own handle that does not
              c.added++;                       // see it yet reads it again under the lock: DkshReader)
            } else if (!c.read_only) {
              REXLOG_WARN("[deko3d] DKSH cache {}: a record could not be written; no more are", c.path);
              c.read_only = true;
            }
          }
          if (written) {
            c.dirty.store(true, std::memory_order_release);
            StartDkshCacheSync(c);
          }
          return;
        }
        std::lock_guard<std::mutex> lock(c.mutex);
        if (!c.file || c.read_only || c.index.count(key) || dksh.size() < 64)
          return;
        // One write of the whole record at the end of the last whole one, then flushed: a record cut short (the game
        // closed while writing) is the last one, and the next start drops it (LoadCache).
        const uint32_t size = uint32_t(dksh.size());
        std::vector<uint8_t> record(12 + dksh.size());
        std::memcpy(record.data(), &key, sizeof(key));
        std::memcpy(record.data() + 8, &size, sizeof(size));
        std::memcpy(record.data() + 12, dksh.data(), dksh.size());
        std::lock_guard<std::mutex> file_lock(c.file_mutex);  // port 525: the lookups' reads of 'file' take it too
        if (std::fseek(c.file, c.end, SEEK_SET) == 0 &&
            std::fwrite(record.data(), 1, record.size(), c.file) == record.size() && std::fflush(c.file) == 0) {
          c.index[key] = {c.end + 12, size};
          c.end += long(record.size());
          c.added++;
          // banjo-nx (2026-10-20, Peggle 2's report): fflush only hands the record to the file system service, which
          // may keep it buffered; a process closed with HOME (or stopped in the emulator) lost the last records and
          // compiled them again at every start. fsync writes it to the card (libnx: fsFileFlush), once per compile.
          fsync(fileno(c.file));
        }
        else {
          // The SD card full or failing: the records so far keep being read; no more are written (a part of this
          // one may be in the file, after c.end, and the next start drops it).
          REXLOG_WARN("[deko3d] DKSH cache {}: a record could not be written; no more are", c.path);
          c.read_only = true;
        }
      });
}

// sasrt-nx (2026-11-08, sasrt_deko3d_diag_trace): one frame's command stream every 600 frames.
static void TraceNextFrame();
void TraceFrameBoundary() {
  if (::renut::gpu::gpu_profile::FrameDiagActive())
    return;
  static constinit std::atomic<int8_t> on{0};
  if (!::renut::gpu::LatchedSwitch(on, [] { return REXCVAR_GET(sasrt_deko3d_diag_trace); })) [[likely]]
    return;
  TraceNextFrame();
}
[[gnu::cold, gnu::noinline]] static void TraceNextFrame() {  // port 1447: out of the call at every scan-out
  static uint64_t frame = 0;
  ++frame;
  if (plume::g_deko3dTrace) {
    plume::g_deko3dTrace = false;
    const std::string text = plume::Deko3DTraceTake();
    REXLOG_INFO("[deko3d trace] frame {} ({} characters; B barrier P/F/X + causes r read c copy C colour d depth o other "
                "b buffer k compute m merged + i texture cache, D draw, X dispatch, T colour:depth bind, Cc/Cd clear, Z "
                "depth decompression, K copy engine, I descriptor invalidation, E list end):",
                frame - 1, text.size());
    for (size_t at = 0; at < text.size(); at += 3000)
      REXLOG_INFO("[deko3d trace] {}", text.substr(at, 3000));
  } else if (frame % 600 == 0) {
    plume::Deko3DTraceTake();  // (empty)
    plume::g_deko3dTrace = true;
  }
}

// sasrt-nx (2026-11-08, sasrt_deko3d_diag_barriers): the commonest barrier causes so far.
[[gnu::cold]] std::string BarrierCauses() {
  if (!REXCVAR_GET(sasrt_deko3d_diag_barriers))
    return {};
  const plume::Deko3DStats &st = plume::GetDeko3DStats();
  std::vector<std::pair<uint64_t, uint32_t>> all;
  for (uint32_t m = 0; m < 3; ++m)
    for (uint32_t w = 0; w < 256; ++w)
      if (const uint64_t n = st.barrierWhy[m][w].load(std::memory_order_relaxed))
        all.emplace_back(n, (m << 8) | w);
  std::sort(all.rbegin(), all.rend());
  static const char *const kModes[3] = {"primitives", "fragments", "full"};
  static const char *const kWhy[8] = {"read", "copy", "colour", "depth", "other", "buffer", "compute", "merged"};
  std::string text = "; barrier causes (sasrt_deko3d_diag_barriers):";
  for (size_t i = 0; i < all.size() && i < 16; ++i) {
    text += fmt::format(" {} {}", all[i].first, kModes[all[i].second >> 8]);
    const uint32_t w = all[i].second & 255;
    if (!w)
      text += " (none)";
    for (uint32_t b = 0; b < 8; ++b)
      if ((w >> b) & 1)
        text += fmt::format("{}{}", (w & ((1u << b) - 1)) ? "+" : " ", kWhy[b]);
    text += ',';
  }
  // sasrt-nx (2026-11-08, the second GPU round's census).
  auto n = [](const std::atomic<uint64_t> &c) { return c.load(std::memory_order_relaxed); };
  text += fmt::format(" census: {} descriptor invalidations, {} code invalidations, {} framebuffer binds ({} depth "
                      "target changes), {} lists, {} dispatches, {} clears",
                      n(st.diagDescInvalidates), n(st.diagCodeInvalidates), n(st.diagFramebufferBinds),
                      n(st.diagDepthChanges), n(st.diagListEnds), n(st.diagDispatches), n(st.diagClears));
  return text;
}

std::string ReportBody(const plume::Deko3DStats &st, uint64_t compiles);

}  // namespace banjo::renut_gpu::deko3d
namespace renut::gpu {
uint64_t SsasrRoundUrgentBuilds();  // render/pipeline.cpp (ssasr-nx, 2026-11-25: ssasr_gpu_round_urgent)
}
namespace banjo::renut_gpu::deko3d {

[[gnu::cold]] std::string Report() {
  SaveTargetPeak();  // port 699: the preload's start; every 10 s, a write only when the set grew
  const plume::Deko3DStats &st = plume::GetDeko3DStats();
  return ReportBody(st, st.shaderCompiles) +
         fmt::format("; specialised pipelines a draw asked for, their variants compiled at once "
                     "(ssasr_gpu_round_urgent): {}",
                     renut::gpu::SsasrRoundUrgentBuilds()) +
         BarrierCauses() + renut::gpu::stage_round::Report();  // port 1660
}

[[gnu::cold]] std::string ReportBody(const plume::Deko3DStats &st, uint64_t compiles) {
  std::string r = fmt::format("deko3d: {} draws ({} through the address window), {} pipeline binds ({} state binds), bound "
                     "textures {} read, {} skipped (A/B 39); uam {} compiles (avg {:.0f} ms, {} failed; "
                     "{} stages given the generic variant meanwhile, {} compiled and {} read from the cache in the background, {} "
                     "swapped in; blocking: {} a draw "
                     "waited for ({:.0f} ms in all, boost mode {} times for {:.0f} ms), {} the prebuild waited for; "
                     "background rests {:.1f} s), "
                     "DKSH cache {} hits, {} added, {} unpacked ({} MB in {:.0f} ms), {} syncs (max {:.0f} ms); memory: images {} MB, buffers {} MB, code {} KB, commands {} KB; "
                     "barriers: {} primitives, {} fragments, {} full ({} invalidating textures); copy and 2D engines: {} "
                     "buffer copies, {} texture uploads, {} readbacks, {} image copies, {} resolves, {} blits; multisampled pipelines {} ({} with alpha to coverage, {} given the standard sample positions: banjo_deko3d_msaa_positions); indexed strips drawn with primitive restart {} (banjo_deko3d_strip_restart); compiles a draw waited for made in one pass {} (banjo_deko3d_fast_first_compile)",
                     st.draws.load(), st.windowDraws.load(), st.pipelineBinds.load(), st.stateBinds.load(),
                     st.textureRuns.load(), st.textureSkips.load(), compiles,
                     compiles ? double(st.shaderCompileNs.load()) / 1e6 / double(compiles) : 0.0,
                     st.shaderCompileFailures.load(), st.variantFallbacks.load(), st.variantBackground.load() - st.variantCacheReadsBackground.load(),
                     st.variantCacheReadsBackground.load(),
                     st.variantUpgrades.load(), st.compileWaits.load(), double(st.compileWaitNs.load()) / 1e6,
                     st.compileBoosts.load(), double(st.compileBoostNs.load()) / 1e6, st.compileBackgroundWaits.load(),
                     double(st.backgroundRestNs.load()) / 1e9, g_cache.hits, g_cache.added, g_cache.unpacked, g_cache.unpacked_bytes >> 20,
                     double(g_cache.unpack_ns) / 1e6, g_cache.syncs.load(), double(g_cache.sync_max_ns.load()) / 1e6,  // port 525
                     st.imageBytes.load() >> 20,
                     st.bufferBytes.load() >> 20, st.codeBytes.load() >> 10, st.commandBytes.load() >> 10,
                     st.barriersPrimitives.load(), st.barriersFragments.load(), st.barriersFull.load(),
                     st.barriersImageInvalidate.load(), st.copyBuffer.load(), st.copyUpload.load(), st.copyReadback.load(),
                     st.copyImage.load(), st.copyResolve.load(), st.copyBlit.load(), st.msaaPipelines.load(),
                     st.msaaAlphaToCoverage.load(), st.msaaPositioned.load(), st.stripRestartDraws.load(),
                     st.fastCompiles.load());
  // renut-ultimate (2026-11-08): the depth decompresses (sasrt_deko3d_depth_resolve, ultimate_deko3d_depth_resolve_lazy).
  if (Deko3DDepthResolveOn())
    r += fmt::format("; depth decompresses (sasrt_deko3d_depth_resolve): {} where the target was bound, {} left for "
                     "later, {} done later for a read", st.depthResolvesBound.load(), st.depthResolvesDeferred.load(),
                     st.depthResolvesLater.load());
  if (const uint64_t held = st.clearsHeld.load())  // port 1289
    r += fmt::format("; clears of multisampled targets (renut_deko3d_sunk_clears): {} held, {} never sent, {} sent ({} with their "
                     "target bound for it); their stencil halves (renut_deko3d_sunk_stencil): {} times left at a draw or a read, "
                     "{} sent", held, st.clearsDropped.load(), st.clearsSent.load(), st.clearsSentAlone.load(),
                     st.clearsStencilLeft.load(), st.clearsStencilSent.load());
  if (const uint64_t held = st.clearsColourHeld.load())  // port 1545
    r += fmt::format("; clears of colour targets without multisampling (renut_covered_clears, A/B 670): {} held, {} covered by a draw and "
                     "never sent", held, st.clearsCovered.load());
  // renut-ultimate (2026-11-10, port 59): descriptor writes and the ones lo_deko3d_descriptor_cache served.
  r += fmt::format("; descriptor writes {} ({} from the cache: lo_deko3d_descriptor_cache)", st.descriptorWrites.load(),
                   st.descriptorCacheHits.load());
  // sasrt-nx (2026-12-03): draws that bound a provisional pipeline, and those drawn with a generic variant still.
  r += fmt::format("; provisional pipeline binds {} ({} drawn with a generic variant still)", st.provisionalBinds.load(),
                   st.provisionalWaiting.load());
  // Port 1200 (fh1-nx): a figure that only grows from line to line is a loss in deko3d; the kept chunks are 1 KB each.
  r += fmt::format("; deko3d's own heap {} KB in {} blocks, control chunks kept at clears {}",
                   st.dkHeapBytes.load(std::memory_order_relaxed) >> 10, st.dkHeapBlocks.load(std::memory_order_relaxed),
                   st.ctrlChunksKept.load(std::memory_order_relaxed));
  // Port 564 (fnv-nx): compiles another job had made meanwhile, read from the cache instead.
  if (const uint64_t rechecks = st.compileRecheckHits.load())
    r += fmt::format("; compiles read from the cache, another job's (banjo_deko3d_compile_recheck): {}", rechecks);
  if (const uint64_t plain = st.rawInputsPlain.load())  // port 1133 (clos2-nx)
    r += fmt::format("; stages given the plain vertex inputs meanwhile (renut_deko3d_raw_inputs_no_wait): {}", plain);
  // Port 1132 (BAO-NX): how long a new area's stand-ins last shows here (waiting back at 0).
  if (const uint64_t peak = st.drawCompilesPeak.load())
    r += fmt::format("; compiles for draws on a stand-in: {} waiting, {} at most, {} done (renut_deko3d_draw_compiles_turn)",
                     st.drawCompilesWaiting.load(), peak, st.drawCompilesDone.load());
  if (g_cache.image_hits)  // port 1147
    r += fmt::format("; DKSH cache hits taken from memory (renut_dksh_in_memory_mb): {}", g_cache.image_hits);
  return r;
}

// S4ep2-XBLA-nx (s4ep2_prepare_shaders_list; banjo_renut_deko3d.h).
[[gnu::cold]] void PrepareListedVariants() {
  static std::atomic<bool> ran{false};
  if (ran.exchange(true))
    return;  // once: a game may make a second device (D3D's no-hardware one)
  const std::string name = REXCVAR_GET(s4ep2_prepare_shaders_list);
  if (name.empty())
    return;
  ShaderPrepProgress &prog = ShaderPrep();
  const std::string path = NextToExecutable(name).string();
  std::ifstream in(path);
  if (!in) {
    REXLOG_INFO("[shader prep] no {}: no shaders prepared before the game (they compile as they are first drawn)", path);
    return;
  }
  struct Line {
    uint64_t hash = 0;
    std::vector<plume::RenderSpecConstant> constants;
  };
  std::vector<Line> lines;
  std::string text;
  while (std::getline(in, text)) {
    // "<vs|ps>_<16 hex> <id>=<value>,<id>=<value>" (the constants may be absent: the default variant)
    if (text.size() < 19 || (text.compare(0, 3, "vs_") != 0 && text.compare(0, 3, "ps_") != 0))
      continue;
    Line l;
    l.hash = std::strtoull(text.substr(3, 16).c_str(), nullptr, 16);
    size_t at = text.find(' ', 19);
    while (at != std::string::npos && at + 1 < text.size()) {
      const size_t eq = text.find('=', at + 1);
      if (eq == std::string::npos)
        break;
      const size_t end = text.find(',', eq + 1);
      const uint32_t id = uint32_t(std::strtoul(text.substr(at + 1, eq - at - 1).c_str(), nullptr, 10));
      const uint32_t value = uint32_t(
          std::strtoul(text.substr(eq + 1, end == std::string::npos ? std::string::npos : end - eq - 1).c_str(), nullptr,
                       10));
      l.constants.emplace_back(id, value);
      at = end;
    }
    lines.push_back(std::move(l));
  }
  // The host device is made at the app's start (overlay/app_integration.cpp), before the game's CreateDevice; waited
  // for a little in case it is not yet.
  plume::RenderDevice *device = nullptr;
  for (int i = 0; i < 100 && !(device = ::renut::gpu::Video::Device()); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  if (!device || lines.empty()) {
    REXLOG_WARN("[shader prep] {} lines in {}, device {}: nothing prepared", lines.size(), path,
                device ? "ready" : "missing");
    return;
  }
  prog.total.store(uint32_t(lines.size()));
  prog.active.store(true);
  const auto start = std::chrono::steady_clock::now();
  std::unordered_map<uint64_t, std::unique_ptr<plume::RenderShader>> shaders;
  for (const Line &l : lines) {
    auto it = shaders.find(l.hash);
    if (it == shaders.end())
      it = shaders.emplace(l.hash, CreateGameShader(device, l.hash)).first;
    bool compiled = false;
    const bool ok = it->second && plume::Deko3DPrepareVariant(device, it->second.get(), l.constants.data(),
                                                              uint32_t(l.constants.size()), &compiled);
    if (!ok)
      prog.failed.fetch_add(1);
    if (compiled)
      prog.compiled.fetch_add(1);
    prog.done.fetch_add(1);
  }
  SaveShaderCache();
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  REXLOG_INFO("[shader prep] prepared before the game: {} variants of {} shaders in {:.1f} s; {} compiled on the "
              "console (the rest from deko3d_shaders.bin), {} failed (s4ep2_prepare_shaders_list {})",
              lines.size(), shaders.size(), seconds, prog.compiled.load(), prog.failed.load(), name);
  prog.active.store(false);
}

#else

void PrepareListedVariants() {}
std::unique_ptr<plume::RenderShader> CreateGameShader(plume::RenderDevice *, uint64_t) { return nullptr; }
void InstallShaderCache() {}
std::string Report() { return {}; }

#endif

ShaderPrepProgress &ShaderPrep() {  // S4ep2-XBLA-nx
  static ShaderPrepProgress p;
  return p;
}

bool BoolSpecMask(uint64_t hash, uint32_t mask[8]) {
  const PackageEntry *e = Find(OpenInstalled(), hash);
  if (!e)
    e = Find(Open(), hash);
  if (!e)
    return false;
  std::memcpy(mask, e->boolMask, sizeof(e->boolMask));
  return true;
}

void SaveShaderCache() {
  if (g_cache.in_memory)
    WriteMadeRecords(g_cache);
  WriteWaitingDksh(g_cache);  // port 1147: with none of the cache's locks held (it takes them one after the other)
  std::lock_guard<std::mutex> lock(g_cache.mutex);
  std::lock_guard<std::mutex> file_lock(g_cache.file_mutex);  // port 525 (the order of the lookups')
  if (g_cache.file) {
    std::fflush(g_cache.file);
    fsync(fileno(g_cache.file));  // banjo-nx (2026-10-20): to the card, not only to the file system service
  }
}

}  // namespace banjo::renut_gpu::deko3d

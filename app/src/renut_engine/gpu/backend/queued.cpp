/**
 * @file    gpu/backend/queued.cpp
 */
#include "renut_engine/gpu/backend/queued.h"
#if defined(NFSMW_MOTOR_BASE)
#include "tapados.h"  // nfsmw-nx (2026-12-09, nfsmw_tapados): src/nfsmw_motor
#endif
#include <rex/latched_switch.h>  // port 459
#include "renut_engine/gpu/host_batch.h"  // blur-nx (2026-11-18, the Renut host batch)
#include "renut_engine/gpu/banjo_renut_checks.h"  // port 1091: QueueKickFlush
#include "renut_engine/gpu/ssasr_host50.h"  // ssasr-nx (2026-11-26, batch 4)
#include "renut_engine/gpu/backend/cold_start.h"      // port 1889
#include "renut_engine/gpu/backend/latched_switch.h"  // ssasr-nx (2026-11-27, loads batch L107)
#include "renut_engine/gpu/backend/delta_layout_guard.h"  // port 391 (2026-11-28)
#include "renut_engine/gpu/backend/delta_write.h"         // port 1411
#include "renut_engine/gpu/backend/direct_turn.h"         // port 1818
#include "renut_engine/gpu/backend/held_push.h"           // port 1871
#include "renut_engine/gpu/backend/held_record_rule.h"    // tt_begin_held
#include "renut_engine/gpu/backend/immediate_run_rule.h"  // port 1760
#include "renut_engine/gpu/backend/draw_stream.h"         // port 1630
#include "renut_engine/gpu/backend/load_word.h"           // port 1412
#include "renut_engine/gpu/backend/unmarked_groups.h"  // port 834 (pes13-nx)
#include "renut_engine/gpu/backend/marked_compare_rule.h"  // port 594
#include "renut_engine/gpu/backend/capture_pool_rule.h"  // port 1440
#include "renut_engine/gpu/render/draw.h"  // port 601 (kanelynch-nx): kDeviceOwnDeclarationBegin / End
#include "renut_engine/gpu/render/ask_ahead.h"  // port 1831

#include <algorithm>
#include <array>
#if defined(__aarch64__)
#include <arm_neon.h>  // pgr4-nx (2026-12-08, A/B 517)
#endif
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <chrono>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>

#include "renut_engine/gpu/guest/callbacks.h"
#include <rex/kernel/guest_block_hook.h>  // renut-ultimate (2026-12-18, A/B 745 / 746): g_kernel_fast
#include "renut_engine/gpu/guest/guest_records.h"  // blur-nx (2026-11-13, #13): records::Lookup
#include "renut_engine/gpu/guest/resources.h"      // blur-nx (2026-11-13, #13): ShaderRecord
#include "renut_engine/gpu/shaders/shader_cache.h"  // blur-nx (2026-11-13, #13): ShaderCacheEntry::floatConstants
#include "renut_engine/gpu/guest/command_buffers.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "renut_engine/gpu/d3d/d3d_native.h"  // banjo-nx (2026-11-23): TileCount, Flags (banjo_renut_tile_twin_merge)
#include "renut_engine/gpu/d3d/code_ahead.h"  // port 1720
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/resolve_readback_rule.h"  // port 1721
#include "renut_engine/gpu/render/surfaces.h"  // blur-nx (2026-11-10, port 76; its key 215): StackHeaderSet
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/line_compare.h"
#include "renut_engine/gpu/host30_ab.h"  // renut-ultimate (2026-12-18): group A/B targets 695-699

REXCVAR_DECLARE(bool, blur_renut_flush_fast_local);  // blur-nx (2026-11-17): defined in guest/command_buffers.cpp
REXCVAR_DECLARE(bool, banjo_renut_host_packets);     // pgr4-nx (2026-12-07): defined in render/draw.cpp
REXCVAR_DECLARE(bool, renut_binding_probes_relaxed);  // renut-ultimate (2026-12-18, A/B 705): d3d/hooks/shader.cpp
REXCVAR_DECLARE(bool, renut_index_copy_at_draw);      // port 1097: d3d/hooks/draw.cpp

// banjo-nx (2026-10-20, from sa2-nx): see SnapshotKind below.
REXCVAR_DEFINE_BOOL(banjo_renut_snapshot_deltas, true, "Banjo/Enhancements",
                    "Renut's renderer: a draw keeps what changed in the device since the device's previous draw (its "
                    "64-byte chunks that differ, and the float constant groups the game marked dirty) instead of a "
                    "copy of the device's first 12,712 bytes (N&B's; SA2 13,088); the render thread rebuilds the device from them. Off: "
                    "the whole copy for every draw")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_snapshot_deltas_constants, true, "Banjo/Enhancements",
                    "Renut's renderer (banjo_renut_snapshot_deltas): the chain's draws tell the constant uploads which "
                    "float constant groups changed since the previous draw, so only those are compared with what the "
                    "GPU holds (as a recorded command buffer's replayed draws do); a frame's first draw compares them "
                    "all. Off: every draw compares every group its shaders read")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_capture_batches, true, "Banjo/Enhancements",
                    "Renut's renderer (with banjo_renut_capture_pool): the game thread takes its draws' captures from "
                    "the pool, and the render thread gives them back, 32 at a time instead of one lock of the pool's "
                    "per draw on each thread. Off: one at a time")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// deadpool-nx (2026-11-17, its checkpoint 8c90b5ca): CapturePool::Give below.
REXCVAR_DEFINE_BOOL(deadpool_capture_binding_reset, true, "Banjo/Enhancements",
                    "deadpool-nx (a fix): a capture given back to the pool forgets its shader binding (halo3-nx's "
                    "banjo_renut_recorded_binds), so one given back without being drawn (a deferred draw replaced before "
                    "its flush, a tile twin's) cannot apply that binding at the next draw, clear or resolve made from it. "
                    "A drawn capture's binding is 0 already. false: kept, the base's")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// bangaio-nx (2026-10-29): see CapturePool::Keeps.
REXCVAR_DEFINE_BOOL(banjo_renut_small_captures, true, "Banjo/Enhancements",
                    "Renut's renderer (banjo_renut_capture_pool): a delta is written into the chain's own scratch and "
                    "copied into its capture at its size (about 250 bytes), instead of into the capture's 12.9 KB "
                    "storage (zero-filled when the capture was made), and the pool keeps up to 8,192 captures or 32 MB "
                    "instead of 2,048. Bangai-O's missile storms queue ~4,250 draws a frame: past 2,048 the pool deleted "
                    "and made again ~2,200 captures a frame. Same data. In-run A/B target 82 (70 in bangaio-nx)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// bangaio-nx (2026-10-29): see DeltaRuns.
REXCVAR_DEFINE_BOOL(banjo_renut_delta_masks, true, "Banjo/Enhancements",
                    "Renut's renderer on the Switch (banjo_renut_snapshot_deltas): the game thread finds a draw's "
                    "changed device chunks with one NEON reduction per four chunks of a run (the 40 compared chunks are "
                    "three runs), then visits only those (1.1 a draw), instead of a reduction, a move to a register and "
                    "a branch per chunk (65 % of CaptureDelta, 18 % of the game thread in the v4 console storm). The "
                    "same chunks. In-run A/B target 81 (73 in bangaio-nx)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// deadpool-nx (2026-11-17, its checkpoint 8c90b5ca): CopyDeltaChunk, CaptureDelta, DeviceForDraw, PrefetchDeltaLines.
REXCVAR_DEFINE_BOOL(deadpool_delta_copies, true, "Banjo/Enhancements",
                    "deadpool-nx (exact): a delta's short chunk is copied as fixed-size overlapping copies and its "
                    "constant groups 64 bytes at a time (inline, not a call of the run's size), on the game thread and "
                    "the render thread; PrefetchDeltaLines (banjo_renut_delta_prefetch) primes one line in four of the "
                    "guest device's compared runs and none of the shadow, and only when the chain is on this device. "
                    "The same bytes. false: the base's copies and prefetches")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 391 (2026-11-28; backend/delta_layout_guard.h): a Gears of War port's float
// constants lay where d3d.h's Device does not put them, and every delta path drew with the wrong bytes (a grey picture)
// while every verify passed. The guard looks every Nth capture of the chain's device: a constant group that changed with
// no dirty mark trips it (an error line; the marked deltas and the group copies off for the run).
REXCVAR_DEFINE_INT32(renut_delta_layout_guard, 256, "Banjo/Enhancements",
                     "The delta chain's float constant layout guard: every Nth capture (1-65536) checks that each "
                     "constant group whose bytes changed was marked dirty (an 8 KB compare and copy a look); one that was "
                     "not means the constants are not where d3d.h's Device puts them for this game's XDK: logged, and "
                     "the marked deltas and group copies turned off. 0: off (once a port's layout is known right)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_delta_layout_guard_looks, 1024, "Banjo/Enhancements",
                     "With renut_delta_layout_guard: the clean looks (with changed groups seen) after which it stops "
                     "looking for the rest of the run (1024 at 256: about 262,000 captures). 0: it looks all run")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 834 (pes13-nx f44d36ae, 2026-12-11, GPL-3.0; the lineups' blue veil and the match's missing HUD): PES 2013 writes
// the vertex shader's float constants c0-c3 (its 2D draws' pixel-to-clip scale and offset: c1, c2) with no dirty mark (the
// layout guard tripped on vertex group 0). The delta chain sends only marked groups, so those draws took another pass's
// c0-c3 (positions in pixels, w 1/32: off screen). The groups named here are compared at each of the chain's captures with
// what the last one saw (64 bytes a group) and marked when they changed. Hex masks, bit 63 - group (as m_Pending). Off (0)
// by default: it costs a 64-byte compare a named group a capture, and a game turns it on after its guard trips (PES 2013's
// toml: vs "8000000000000000").
REXCVAR_DEFINE_STRING(pes13_renut_unmarked_vs_groups, "0", "Banjo/Enhancements",
                      "The vertex shader float constant groups (hex, bit 63 - group of four registers) a game writes "
                      "with no dirty mark: compared at each capture of the delta chain and marked when they changed "
                      "(PES 2013: 8000000000000000, group 0). A text that is no hex number of up to 16 digits turns it "
                      "off. 0: off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(pes13_renut_unmarked_ps_groups, "0", "Banjo/Enhancements",
                      "As pes13_renut_unmarked_vs_groups, for the pixel shader's float constants. 0: off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// bangaio-nx (2026-10-29, v6): see PrefetchDeltaLines.
REXCVAR_DEFINE_BOOL(banjo_renut_delta_prefetch, true, "Banjo/Enhancements",
                    "Renut's renderer (banjo_renut_snapshot_deltas): a queued draw first asks for the device and shadow "
                    "lines its delta compares (80 lines), so that their cache misses overlap each other and the draw's "
                    "other work instead of stalling the compare (CaptureDelta's samples were its loads in the v5 console "
                    "storm). A hint only: the same data. In-run A/B target 84 (74 in bangaio-nx)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr4-nx (2026-12-07, the emulation plan's part 1, docs/render-thread-emulation-plan.md): the host packets' key for the
// delta chain's immediate draws. See ImmediatePacketKey below.
// Port 656 (the base): off. pgr4-nx measured it +7.5 % a draw with host packets on (A/B 478; host packets themselves
// off and neutral), so a game that turns host packets on does not take it by default.
REXCVAR_DEFINE_BOOL(renut_immediate_packet_keys, false, "Renut",
                    "Renut's renderer (with banjo_renut_host_packets on): the immediate draws of the delta chain get a "
                    "host-packet key too, made on the render thread as it applies each draw's delta (only the changed "
                    "chunks that hold a packet word are hashed), so a draw whose shaders, declaration, targets, packets, "
                    "bools and predication words were seen before takes their derived answers instead of deriving them "
                    "again. The recorded command buffers' keys were the only ones before, so a game drawing immediately "
                    "(PGR4: every draw) never used a packet. Exact: the same words as those keys. In-run A/B target 478")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// blur-nx (2026-11-13, #13 of Blur's docs/cpu-near-exact-50-1113.md, found exact): a Begin*Vertices draw's capture (a
// whole device, queued later than made) copies of the float constants only the registers its two shaders read. The
// render thread reads a whole capture's state for that draw alone (DeviceForDraw), and of the 8 KB of float constants
// only the registers in the bound shaders' cache entries (ShaderCacheEntry::floatConstants: UploadFloatConstants'
// vs_used / ps_used, all of them when the shader indexes the register file); every other byte is copied. A shader
// missing from the cache, or neither a renderer record nor an in-place XGRegister shader: the whole device as before.
// (The first census found none narrowed: every shader of Blur's is an in-place one, which only the render thread's map
// held; the game threads now keep their own, InPlaceShaderEntry.) Blur's console races: ~3,000 such draws a second at 12.9 KB each on the Game Master.
REXCVAR_DEFINE_BOOL(banjo_renut_deferred_narrow, true, "Banjo/Enhancements",
                    "Renut's renderer: a Begin*Vertices draw's device capture copies of the float constants only the "
                    "registers its vertex and pixel shaders read (their cache entries' masks; the whole device when a "
                    "shader has none). Exact: the render thread reads no other register of that capture. Off: the "
                    "whole device, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_deferred_narrow_groups, true, "Banjo/Enhancements",
                    "banjo_renut_deferred_narrow (blur-nx #53): the float constants copied by the 64-byte groups "
                    "(four registers) the shaders read, not up to their highest register. Exact either way")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_deferred_narrow_poison, false, "Banjo/Debug",
                    "banjo_renut_deferred_narrow's check: the float constant registers a narrowed capture leaves out "
                    "are filled with NaNs (a render path that read them would draw visibly wrong)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_snapshot_deltas_narrow, true, "Banjo/Enhancements",
                    "Renut's renderer (banjo_renut_snapshot_deltas): the game thread compares only the device chunks the "
                    "render thread reads (39 of 71 in N&B, 40 of 77 in SA2: not the dirty masks, ring pointers and call tables before the fetch "
                    "constants, nor the private words, 10880-11775 in N&B (SA2 11008-12223), which only the hooks use on the live "
                    "device). SA2's second console run: comparing all of them was 9 % of its game thread. Off: all")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_neon_compare, true, "Banjo/Enhancements",
                    "Renut's renderer on the Switch: the device chunks of the delta chain and the pushed shared "
                    "constants' lines are compared 64 bytes at a time with NEON (four 128-bit loads a side) instead of "
                    "eight 64-bit words, which GCC left scalar. Off: the 64-bit words")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// ssasr-nx (7c0cd28b, the capture pool's churn; renut-ultimate's key): the bytes the capture pool keeps for reuse. At
// its cap it deletes captures, and new ones grow their buffers again on the game thread (a malloc and a free each).
// ssasr-nx's PC census: at 32 MB thousands made and deleted every 10 s; at 96 MB none after warm-up. Mind the heap.
// The user (2026-11-27): 64 MB by default (Beautiful Katamari: 30.5 MB held at 32 with none made, 47.8 MB with the
// submit worker on).
REXCVAR_DEFINE_INT32(renut_capture_pool_count, 8192, "Renut",
                     "Renut's renderer, without banjo_renut_small_captures: how many queued draws' captures the pool keeps for "
                     "later (2,048 before: a game that draws more a frame had the rest deleted by the render thread and made "
                     "again by its own, every frame). Past 2,048 only while ssasr_capture_pool_mb has room")
    .range(2048, 16384)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(ssasr_capture_pool_mb, 64, "Banjo/Enhancements",
                     "The capture pool's byte cap in MB (8-512): 64 (the user's default, 2026-11-27; 32 before); ssasr-nx "
                     "uses 96 (its census: the pool's churn gone). Check the game's heap headroom first (ssasr_renut_host50_census's capture pool line)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_renut_snapshot_deltas_verify, false, "Banjo/Enhancements",
                    "Tests (banjo_renut_snapshot_deltas): every draw also keeps the whole copy, and the render thread "
                    "counts the draws whose rebuilt device differs from it in any byte (the 10 s \"[renut] device "
                    "snapshots\" line)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 594 (Theft4-NX U45): see ReadAlwaysCompareBits.
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-11, 2026-12-29): the chunks Most Wanted's own code writes with no mark (recompiled code and its D3D's own
// stores: nothing hooked marks them), as runs with renut_marks_learn found them. 0x3280 has the pixel shader's word and,
// behind it, the vertex shader's copy (d3d_nfsmw.h).
#define NFSMW_ALWAYS_COMPARE "0x2880,0x28C0,0x2C80,0x2E80,0x2EC0,0x2F40,0x30C0,0x3100,0x3180,0x3200,0x3280"
#else
#define NFSMW_ALWAYS_COMPARE ""
#endif
REXCVAR_DEFINE_STRING(ssasr_renut_host50_always_compare, NFSMW_ALWAYS_COMPARE, "Banjo/Enhancements",
                      "ssasr_renut_host50 #2 (the marked deltas): device chunk offsets compared at every delta, as "
                      "\"0x3140,0x3180\" (Theft4-NX's GTA IV): the chunks a game changes with no mark, which the sparse "
                      "check would otherwise find and turn the marked compare off for the run. Empty: none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 594 (BigTheftNX-4 beta 1, Theft4-NX's U45 session 1: its PGO training run lost the marked compare to a third
// unmarked chunk, 0x3100, the texture words): see MarkMissed.
REXCVAR_DEFINE_INT32(ssasr_renut_host50_learn_chunks, 0, "Banjo/Enhancements",
                     "ssasr_renut_host50 #2 (the marked deltas): a chunk the sparse check finds changed with no mark "
                     "joins the chunks compared at every delta, up to this many, instead of turning the marked compare "
                     "off for the run (past that many: off, as before). Each new such chunk can be a delta behind for up "
                     "to ssasr_renut_host50_mark_check deltas before it is found, so 0 (off) by default: a port that loses "
                     "its marked compare to a few chunks (the warning names them) lists them in "
                     "ssasr_renut_host50_always_compare first")
    .range(0, 16)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-10-20, from futari-nx's futari_renut_deferred_chain): see QueueDeferredDraw.
REXCVAR_DEFINE_BOOL(banjo_renut_deferred_chain, false, "Banjo/Enhancements",
                    "Renut's renderer (banjo_renut_snapshot_deltas): a Begin*Vertices draw joins the delta chain too "
                    "instead of a whole device copy (made under the chain's lock and queued under it by the next hook's "
                    "FlushDeferredVertices, before any other draw of the device). OFF by default since package 36q: the "
                    "chain is one for every device, and N&B draws on two (from two threads): a draw of the other device "
                    "made and queued between a Begin*Vertices delta and its queueing puts that delta on the wrong device "
                    "(emulator hangs in 4 of 8 runs with it on, 0 before). Off: a whole copy, as sa2-nx has it. blur-nx (2026-11-13, "
                    "#51): while a Begin*Vertices delta waits for its vertices, a draw of any other device is a whole "
                    "capture outside the chain, so two devices keep the chain's order (Blur draws on one)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu {

namespace {

// renut-ultimate (2026-12-18): the draw thread host-code rounds' line (set once a frame by RefreshDrawHot).
struct alignas(64) HostRoundFlags {  // renut-ultimate (2026-12-18): the round's switches and copies, once a frame
  bool chain_ahead = false, copy_ahead = false, probes_relaxed = false;  // A/B 706, 707, 705
  // the second round's kept ones (renut_host_round2; the split's 682)
  int8_t binding_known = -1;     // A/B 724: bit 0 recorded binds on, bit 1 lock-free (-1: ask)
  bool marks_slot = false;       // A/B 726
  bool tags_off = false;         // A/B 728: g_tags_narrow found off
  bool dev_from_line = false;    // A/B 732
  bool cap_line = false;         // A/B 733
  u32 kick_draws = ~0u;          // port 1091: renut_kick_draws, latched by the first draw (~0: not yet)
  uint64_t cap = ~uint64_t(0);   // (A/B 733) renut_ring_backlog_cap, latched by the first draw (~0: not yet)
  // the third round (renut_host_round3, 735-749)
  bool dev_capture = false;      // A/B 737
  bool measure_line = false;     // A/B 738 (with measure_skip: A/B 245's off half)
  bool measure_skip = false;
  bool fresh_line = false;       // A/B 739 (with binding_reset: BindingResetOn)
  bool binding_reset = false;
  bool n15_line = false;         // A/B 747 (with n15: host50 N15)
  bool n15 = false;
  bool lazy_resize = false;      // A/B 748
  bool inline_rc = false;        // A/B 749
  // the fourth round's kept one (renut_host_round4; the split's 685, with 758 on the setter line)
  bool index_ahead = false;      // A/B 753
  bool next_ahead = false;       // port 1591, A/B 646: CapturePool::TakeOne
  bool begins_usual = false;     // port 1635: BeginImage's way (RefreshDrawHot)
};
static_assert(sizeof(HostRoundFlags) == 64, "the round's line stays one line");
HostRoundFlags g_host_round;
// (A/B 707) the lines of [p, p + n) asked for writing, the first 2 KB of them (a hint: prfm never faults; past that the
// core's stream prefetch follows the copy, and more prfm cost more than they save).
// (2026-12-19, rr6-nx's sync: not named PrefetchForWrite, a Windows SDK macro (winnt.h) that stopped the PC build)
[[gnu::always_inline]] inline void PrefetchLinesForWrite(const void *p, size_t n) {
  const char *c = static_cast<const char *>(p);
  n = std::min<size_t>(n, 2048);
  for (size_t k = 0; k < n; k += 64)
    __builtin_prefetch(c + k, 1);
}

// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_snapshot_deltas): how a queued draw holds its device.
//   Whole:  DrawCapture::state is the device's first kDeviceSnapshotSize bytes (every draw before; the Begin*Vertices
//           draws, which are queued later than they are captured, still).
//   Rebase: the same, and the render thread takes it as its device (the chain's first draw, and each frame's).
//   Delta:  DrawCapture::state is a DeltaHeader and the bytes it names: the render thread applies them to its device.
// banjo-nx: N&B records most of its draws in command buffers, which keep deltas the same way (command_buffers.cpp);
// this is for its immediate draws. SA2 records no command buffers, so every draw was a whole copy: 13 KB a draw, 15-18 MB a frame of City Escape's
// 1,100-1,400 draws written on the game thread, into pooled captures last touched by the render thread on another
// core, then read back by the render thread. A draw changes a few bindings, render states and constants: the deltas are
// those. The chain's order is the queue's: deltas are made and queued under g_delta.mutex, and the render thread runs
// the queue in order.
// Port 1416 (host code round, 2026-12-27): DeltaAlone is a delta whose capture holds nothing else a draw reads (no
// vertices, indices or stack headers of its own, not narrowed, not staged): the usual draw, told by this one byte.
enum class SnapshotKind : u8 { Whole, Rebase, Delta, DeltaAlone };
inline bool IsDelta(SnapshotKind kind) { return kind >= SnapshotKind::Delta; }

// What a queued draw reads besides guest memory the game keeps until a fence.
// ssasr-nx (2026-11-27, loads batch L122): what every draw writes on the game thread and reads on the render thread first,
// on the record's first three cache lines (the state, the call, the bind, the kind, the narrowed flag, the vertex and
// index storage, the stack headers' count); the clears' and resolves' arguments, the verify copy, the pool's byte count
// and the narrowed device after them. A draw touched five lines of it before (0, 1, 2, the stack headers' at 4, the
// narrowed flag's at 7). The render thread's give-back now writes only the cold line of 'held' (L93: CapturePool).
// Port 1417 (host code round, 2026-12-27): on a line's start, so that all the usual draw's item reads of it (RunCaptureItem:
// the state's address, the call, the bind, the kind, the sizes) is on its first two lines (static_assert below).
struct alignas(64) DrawCapture {
  std::vector<u8> state;  // the device, kDeviceSnapshotSize bytes (or a delta: SnapshotKind)
  DrawCall call;
  u32 binding = 0;  // halo3-nx (2026-11-03, banjo_renut_recorded_binds): the shader's bind at the draw (LastBindingOf)
  SnapshotKind snapshot = SnapshotKind::Whole;  // banjo-nx (2026-10-20, from sa2-nx)
  // blur-nx (2026-11-13, #13, banjo_renut_deferred_narrow): 'narrowed' says the draw reads 'narrow' (below) instead of
  // 'state' (cleared when the capture is taken from the pool again: L93).
  bool narrowed = false;
  // ssasr-nx (2026-11-27, the thread batch T1, ssasr_submit_worker): 'state' is staged (the marked chunks raw, or a
  // rebase's device whose shadow copy is still to be made): the submit worker finishes it (FinishStagedCapture) before
  // the render thread sees it, and clears it. In the padding after 'narrowed', on the line the draw writes anyway.
  bool staged = false;
  // pgr4-nx (2026-12-05, the user's 24 h render-thread task): 'held' and 'big' measured on the game thread when the
  // capture is queued (CapturePool::Measure), its vectors' lines there still in that core's cache; the render thread's
  // Give then reads these two instead of the four vectors' capacities (37 % of Give's console samples on that read,
  // again in KeepLocked's IsBig 32 captures later). A capture queued another way is measured in Give as before.
  // Here, on the line RunCaptureItem reads first ('binding', 'snapshot', 'narrowed'), not after the clear's and
  // resolve's arguments: there the game thread's write in Measure left Give a line from the other core to wait for
  // ('measured' was the render thread's most sampled line, 1.3 % of it, in the batch 5 console profile).
  bool big = false;
  bool measured = false;
  u32 held = 0;  // bangaio-nx (2026-10-29): the bytes it holds, set when it goes back to the pool (CapturePool::Give)
  u32 delta_bytes = 0;  // pgr4-nx (2026-12-08, A/B 519): a delta's length as made (the ring item's prefetch), else 0
  std::vector<u8> vertices, indices;
  // blur-nx (2026-11-13, #13, banjo_renut_deferred_narrow): a narrowed whole capture's device (allocated once per
  // pooled capture, not initialised: a narrowed capture writes every byte the render thread reads).
  // pgr4-nx (2026-12-10, the game thread's host code): here, beside 'indices' (the line the pool's take reads in Fresh),
  // not after the clear's and resolve's arguments: CapturePool::Measure reads it at every queued draw, and that line was
  // otherwise cold (Measure's load of it was QueueDraw's most sampled instruction, 1.4 % of the main game thread).
  std::unique_ptr<u8[]> narrow;
  // blur-nx (2026-11-13, #13's fix): the cache entries whose registers a narrowed capture holds (NarrowCheckLocked).
  // Port 1583 (memory round 3, 2026-12-27): here, on the record's third line, the last one the ring asks for ahead
  // (render_thread.cpp PrefetchNarrowed), not behind the clear's and resolve's arguments on its eighth: the check of every
  // Begin*Vertices draw waited for the memory there (console: 0.25 % of the render thread's samples), and the drawing thread wrote to it.
  const ShaderCacheEntry *narrow_vs = nullptr;
  const ShaderCacheEntry *narrow_ps = nullptr;
  // blur-nx (2026-11-10, port 76; its key 215: blur_renut_stack_surface_headers): the headers of the stack surfaces bound
  // as targets when this draw, clear or resolve was captured (render/surfaces.h); count 0 nearly always.
  StackHeaderSet stack_headers;
  std::vector<u8> verify;  // banjo-nx (from sa2-nx): the whole device as well (banjo_renut_snapshot_deltas_verify)
  // ssasr-nx (2026-11-27, the thread batch T1): a staged rebase's device (the shadow's place: FinishStagedCapture).
  u32 staged_va = 0;
};
static_assert(offsetof(DrawCapture, delta_bytes) + 4 <= 128 && offsetof(DrawCapture, call) + sizeof(DrawCall) <= 128);
// (port 1583: all a Begin*Vertices draw's item reads of it, on the three lines asked for ahead; the count is a StackHeaderSet's first word)
static_assert(offsetof(DrawCapture, narrow_ps) + 8 <= 192 && offsetof(DrawCapture, stack_headers) + 4 <= 192 &&
              offsetof(StackHeaderSet, count) == 0);

// banjo-nx (banjo_renut_capture_pool): a draw's capture comes from a pool and goes back to it once the render thread
// has drawn it. Each draw made three heap allocations on the game thread (the capture, its 12.7 KB device snapshot,
// the queued closure) and freed them on the render thread: about 2,000 a frame through the Switch's one malloc lock.
// A pooled capture keeps its snapshot's storage, and the closure holds a plain pointer, which std::function stores
// without allocating. Off: every capture is deleted after use, as before (a new one per draw).
// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_capture_batches): the pool's lock was taken twice a draw, by the game thread (Take) and
// by the render thread (Give), on two cores: its cache line went back and forth about 1,800 times a City Escape frame.
// Each thread now keeps a few captures of its own and goes to the pool kBatch at a time.
bool CaptureBatchesOn();
bool GiveBatchBigOn();  // pgr4-nx (A/B 592): see CapturePool::Give
bool SmallCapturesOn();
// ssasr-nx (2026-11-27, loads batch M7): banjo_renut_snapshot_deltas_verify, latched at the start (init-only): with it
// off no capture's 'verify' is ever assigned, so it is empty for the whole run and nothing reads, clears or counts it.
// Batch A's L122 put 'verify' on the record's fifth line, which no prefetch fetches: CaptureDelta's verify.clear on
// every delta capture then missed (22 samples, 0.4 % of the game thread in loadsA, the function's most sampled
// instruction), as did the render thread's empty test and the give-back's capacity.
bool DeltasVerifyOn();

// ssasr-nx (2026-11-27, the malloc census): captures made new (none in the pool) and deleted at a give (the pool full).
std::atomic<uint64_t> g_pool_new{0}, g_pool_deleted{0};
// deadpool-nx (deadpool_capture_binding_reset): a capture's binding cleared before its next use.
// pgr4-nx (A/B 548): through the switch table (a key: fixed, whichever thread fills it)
RENUT_SWITCH_HOT(BindingResetOn, ::banjo::renut_gpu::kDsBindingReset)  // port 1440: its fill out of line, not in the pool's Take
bool BindingResetOn_slow_() {
  static std::atomic<int8_t> latch{0};  // port 459: latched without a guard
  return ::banjo::renut_gpu::DrawSwitchFill(
      ::banjo::renut_gpu::kDsBindingReset,
      ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(deadpool_capture_binding_reset)); }));
}
// pgr4-nx (2026-12-09, A/B 557): the render thread's give-back (every draw) reads the pool's switches from the
// switch table, filled only there (CapturePoolOn takes the A/B half: a game thread's fill could land after a clear).
// Port 1440 (host code round, 2026-12-27): their fills (once an A/B half) out of line.
RENUT_SWITCH_HOT(RenderPoolOn, ::banjo::renut_gpu::kDsCapturePoolRt)
bool RenderPoolOn_slow_() {
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsCapturePoolRt, banjo::renut_gpu::CapturePoolOn());
}
RENUT_SWITCH_HOT(RenderBatchesOn, ::banjo::renut_gpu::kDsCaptureBatchesRt)
bool RenderBatchesOn_slow_() {
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsCaptureBatchesRt, CaptureBatchesOn());
}
RENUT_SWITCH_HOT(RenderBatchBigOn, ::banjo::renut_gpu::kDsGiveBatchBig)
bool RenderBatchBigOn_slow_() {
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsGiveBatchBig, GiveBatchBigOn());
}
// pgr4-nx (2026-12-08): see CapturePool::Give.
// Console e48 +1.0 % a draw (73 cycles, about one standard error, the old A/B's fixed order); measured again with the
// balanced A/B (e129, 2026-12-10): -0.67 % (se 0.13 %): on by default.
REXCVAR_DEFINE_BOOL(renut_capture_give_readonly, true, "Renut",
                    "Renut's renderer: the render thread writes nothing into a capture it gives back to the pool (the "
                    "game thread clears its binding and measured flag when it takes it again). The same values. "
                    "In-run A/B 520")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
RENUT_SWITCH_HOT(GiveReadonlyOn, ::banjo::renut_gpu::kDsGiveReadonly)  // pgr4-nx (2026-12-09, the inlining pass)
bool GiveReadonlyOn_slow_() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_capture_give_readonly)); });
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsGiveReadonly, on && banjo::renut_gpu::g_ab_off_plain != 520);
}
// pgr4-nx (2026-12-09, A/B 570): a capture's 'measured', 'held' and 'big' as RunCaptureItem read them before the draw
// (on the line of its flags, which it reads anyway), for Give: after the draw that line was out of the cache again.
struct GiveHint {
  u32 held;
  bool measured, big;
};
// pgr4-nx (2026-12-11, the main game thread's host code; renut_capture_reuse_older, A/B 604/605): the chain's batch of
// captures came off the end of the free list, the ones the render thread gave back last (128 at a time, A/B 592): their
// lines, and their delta buffers', were the most recently read on its core, so the game thread's stores to them waited
// for those lines (the ring push's compare-and-swap, 1.3 % of e153's main thread, and the chain lock's release, ~0.5 %,
// wait for the draw's stores; CaptureDelta's first look at the capture's buffer, 0.4 %; Take's Fresh, 0.4 %). Now the
// batch is taken this many captures before the list's end (or from its start when it holds fewer): captures given back
// that long ago, gone from the render thread's L1. 0: from the end, as before. Which capture a draw gets changes nothing
// it draws. e154's balanced A/B (05:58-06:13, 28-29 pairs): 512 against the end, main thread +0.328 ms (se 0.012), render
// thread +0.129 ms (se 0.027); 512 against 128, main +0.181 ms: the older the capture, the slower (the newest are still
// in the shared L2, the older ones in memory). Off by default (0).
REXCVAR_DEFINE_INT32(renut_capture_reuse_older, 0, "Renut",
                     "Renut's renderer: the game thread's captures are taken this many captures before the end of the "
                     "pool's free list (not the ones the render thread gave back last, still in its core's cache). 0: "
                     "from the end, as before. In-run A/B 604 (its off half: 0) and 605 (128)")
    .range(0, 4096)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
size_t CaptureReuseOlder() {
  static const size_t v = size_t(REXCVAR_GET(renut_capture_reuse_older));
  const int ab = banjo::renut_gpu::g_ab_off_plain;
  return ab == 604 ? 0 : ab == 605 ? std::min<size_t>(v, 128) : v;
}
class CapturePool {
public:
  // pgr4-nx (2026-12-05): see DrawCapture::measured.
  static void Measure(DrawCapture &c) {
    // renut-ultimate (A/B 738): A/B 245's half from the round line, not the A/B word's line at every draw.
    if (g_host_round.measure_line ? g_host_round.measure_skip : banjo::renut_gpu::g_ab_off_plain == 245) [[unlikely]]
      return;  // A/B 245: measured in Give, as before
    c.held = HeldBytes(c);
    c.big = IsBig(c);
    c.measured = true;
  }
  // bangaio-nx (2026-10-29): room for the most the pool keeps, so that no push under the lock reallocates.
  CapturePool() {
    free_.reserve(kMaxFreeSmall);
    free_held_.reserve(kMaxFreeSmall);
    big_.reserve(kMaxFreeSmall);
    big_held_.reserve(kMaxFreeSmall);
  }

  // ssasr-nx (2026-11-27, batch 5 N23): a capture for a whole device, a narrowed one or a Begin*Vertices draw's vertices
  // ('big'), from the captures that already hold buffers that size. The console's census (H27): about 200 system
  // allocations a second on the game thread, nearly all of them a pooled capture growing: a whole snapshot (12,888
  // bytes), a narrowed device's, or the deferred vertices (9-12 KB) into a capture that had held a delta of a few hundred
  // bytes (the pool handed out its captures in any order), each a malloc walking newlib's bins (_malloc_r 0.16-0.19 ms
  // a frame) and the old buffer's free on the render thread. The pool now keeps such captures apart and gives them to the
  // draws that need them; the rest as before. Only where buffers live: the captures' contents are the same.
  // ssasr-nx (2026-11-27, the malloc follow-up's second fix; the PC census: a rebase still grew one in three of its
  // captures): the big ones are two kinds, a whole device's state and a Begin*Vertices draw's vertices, and the last
  // one was often the other kind. 'need' picks one of the right kind from the last eight when there is one.
  enum class BigNeed { kAny, kState, kVertices };
  // Port 1568: 'chain_locked' as Take's: without N23 (off by default) a draw of the chain takes from the chain's list.
  DrawCapture *TakeBig(BigNeed need = BigNeed::kAny, bool chain_locked = false) {
    if (::ssasr::host50::On(::ssasr::host50::N(23))) {
      std::lock_guard lock(mutex_);
      if (!big_.empty()) {
        if (need != BigNeed::kAny) {
          const size_t last = big_.size() - 1;
          for (size_t k = 0, i = big_.size(); k < 8 && i > 0; ++k) {
            --i;
            const DrawCapture &c = *big_[i];
            if (need == BigNeed::kState ? c.state.capacity() >= d3d::kDeviceSnapshotSize
                                        : c.vertices.capacity() >= 4096) {
              if (i != last) {
                std::swap(big_[i], big_[last]);
                std::swap(big_held_[i], big_held_[last]);
              }
              break;
            }
          }
        }
        DrawCapture *capture = big_.back();
        big_.pop_back();
        DropHeldLocked(big_held_, 1);
        Fresh(*capture);  // L93
        return capture;
      }
    }
    return Take(chain_locked);
  }

  // banjo-nx (2026-10-20, from sa2-nx): 'chain_locked' when the caller holds g_delta.mutex (the chain's draws): its batch is a plain
  // list that lock guards. Thread-local lists cost a call a use here (this toolchain's TLS goes through
  // __aarch64_read_tp: 0.8 % of the render thread in the second console run).
  // ssasr-nx (2026-11-28, the heavy scenes' host top 10): the capture the chain's next draw will take (the batch's
  // last, its struct lines asked for when this draw took its own), its state buffer fetched for writing now, a whole
  // draw of game code before StageChunks writes it. The console's samples: StageChunks' stores, and the push's first
  // load after its store-release (which waits for them to drain: 35 % of QueuePrefetchedPlainPre), wait on these lines,
  // last written by the submit worker and read by the render thread on other cores. Only a hint (prfm). Caller holds
  // g_delta.mutex (chain_taken_ is under it).
  void PrefetchNextStateForWrite(size_t bytes) {
    if (chain_taken_.empty())
      return;
    const DrawCapture *next = chain_taken_.back();
    const u8 *data = next->state.data();
    const size_t n = std::min(bytes, next->state.capacity());
    for (size_t off = 0; off < n; off += 64)
      __builtin_prefetch(data + off, 1, 3);
  }
  // Port 1440 (host code round, 2026-12-27): the batch's refill (once in kBatch draws: the pool's lock, the lists'
  // copies) and a new capture are functions of their own, not in the way every draw takes. The same steps in order.
  [[gnu::noinline]] void RefillChainTaken() {
    const size_t older = CaptureReuseOlder();  // pgr4-nx (A/B 604/605): outside the pool's lock
    std::lock_guard lock(mutex_);
    const size_t n = std::min(kBatch, free_.size());
    if (older == 0 || free_.size() == n) [[likely]]
      TakeLastLocked(free_, free_held_, n);
    else
      TakeOlderLocked(older, n);
    if (n == 0 && !big_.empty()) [[unlikely]]  // ssasr-nx (batch 5 N23): the big ones rather than new captures
      TakeLastLocked(big_, big_held_, std::min(kBatch, big_.size()));
  }
  // (Under mutex_, the chain's list empty.) A list's last n captures into chain_taken_, in their order.
  void TakeLastLocked(std::vector<DrawCapture *> &list, std::vector<u32> &held, size_t n) {
    chain_taken_.assign(list.end() - std::ptrdiff_t(n), list.end());
    list.erase(list.end() - std::ptrdiff_t(n), list.end());
    DropHeldLocked(held, n);
  }
  // pgr4-nx (A/B 604/605): 'older' captures before the end, or the list's first n when it is shorter
  // (port 1440: renut_capture_reuse_older's way, 0 by default, out of the refill)
  [[gnu::noinline, gnu::cold]] void TakeOlderLocked(size_t older, size_t n) {
    const size_t start = free_.size() - n - std::min(older, free_.size() - n);
    const auto at = free_.begin() + std::ptrdiff_t(start);
    chain_taken_.assign(at, at + std::ptrdiff_t(n));
    free_.erase(at, at + std::ptrdiff_t(n));
    DropHeldRangeLocked(free_held_, start, n);
  }
  [[gnu::noinline, gnu::cold]] static DrawCapture *NewCapture() {  // (port 1440: the pool had none)
    g_pool_new.fetch_add(1, std::memory_order_relaxed);  // ssasr-nx (the malloc census)
    return new DrawCapture();
  }
  // Port 1440: the chain's draws (every draw) and the others (a clear, a resolve: the pool's lock) as two functions.
  [[gnu::always_inline]] inline DrawCapture *Take(bool chain_locked = false) {
    return chain_locked ? TakeChain() : TakeOne();
  }
  [[gnu::noinline]] DrawCapture *TakeChain() {
    if (CaptureBatchesOn()) [[likely]] {
      std::vector<DrawCapture *> &taken = chain_taken_;
      if (taken.empty()) [[unlikely]]
        RefillChainTaken();
      if (!taken.empty()) {
        DrawCapture *capture = taken.back();
        taken.pop_back();
        Fresh(*capture);  // L93
        // bangaio-nx (2026-10-29, ARM): the next draw's capture, last written by the render thread on another core, is
        // fetched for writing while the game runs to that draw (its first lines read in CaptureDelta were a miss each
        // draw in the v4 console profile).
        // (sasrt-nx's C8 fetched +256 too, the stack headers' count: it is on the third line now, L122)
        if (!taken.empty())
          AskCapture(taken.back());
        return capture;
      }
      return NewCapture();
    }
    return TakeOne();
  }
  // Port 1591 (memory round 3, 2026-12-27; renut_draw_lookups_ahead, A/B 646): TakeChain asks for the capture after the one it gives; here
  // nobody did, and every Begin*Vertices draw waited for the memory at the first look into its own, under the pool's lock (console,
  // Katamari's hub, HC14 and HC15: 23 of the drawing thread's 4,700 samples, ~10 us a frame). The next one of the list is asked for the
  // same way (another thread may take it first: a hint), and the taken one is emptied behind the lock: it is this thread's alone by then.
  [[gnu::noinline]] DrawCapture *TakeOne() {
    DrawCapture *capture = nullptr;
    const DrawCapture *next = nullptr;
    {
      std::lock_guard lock(mutex_);
      if (!free_.empty()) {
        capture = free_.back();
        free_.pop_back();
        DropHeldLocked(free_held_, 1);
        if (g_host_round.next_ahead && !free_.empty())
          next = free_.back();
      }
    }
    if (!capture) [[unlikely]]
      return NewCapture();
    if (next)
      AskCapture(next);
    Fresh(*capture);  // L93
    return capture;
  }
  // banjo-nx (2026-10-20, from sa2-nx): 'render_thread' from the render thread's items (only that thread then touches its batch; a
  // queue run inline at shutdown has the render thread gone).
  // bangaio-nx (2026-10-29): the captures the pool does not keep are deleted after its lock is let go (the frees take
  // the malloc lock, which the game thread's allocations wait on).
  // Port 1440 (host code round, 2026-12-27): the give-back every draw makes (the render thread's, its size read before the
  // draw, nothing written into the capture) is only a push into the list below; the batch's way into the pool
  // (GiveBatch, once in 128) and every other give-back (GiveOther: Give as it was) are functions of their own.
  // The function was 5,460 bytes with the pool's lock, its lists and the deletes between the push's instructions.
  [[gnu::always_inline]] inline void Give(DrawCapture *capture, bool render_thread = false, const GiveHint *hint = nullptr) {
    if (render_thread && hint && hint->measured) [[likely]] {
      GiveDrawn(capture, *hint);
      return;
    }
    GiveOther(capture, render_thread, hint);
  }
  size_t HeldBytesNow() const { return held_; }  // ssasr-nx (the malloc census; read without the lock)

private:
  // The three lines of a capture a draw writes and Fresh reads, asked for writing.
  [[gnu::always_inline]] static void AskCapture(const DrawCapture *capture) {
    const char *at = reinterpret_cast<const char *>(capture);
    __builtin_prefetch(at, 1);
    __builtin_prefetch(at + 64, 1);
    __builtin_prefetch(at + 128, 1);
  }
  struct Given {  // pgr4-nx (2026-12-05): a given-back capture with its measured size and kind (Give)
    DrawCapture *capture;
    u32 held;
    bool big;
  };
  // pgr4-nx (2026-12-10, renut_capture_give_batch_128, A/B 592): the render thread's give-back 128 at a time:
  // the pool's lock (its line last the game thread's, which takes captures under it) was Give's hottest line in
  // e138 (~0.5 % of the render thread at ~88 locks a frame); a quarter as many.
  static constexpr size_t kGiveBatchBig = 128;  // pgr4-nx (A/B 592): the render thread's give-back (Give)
  // Port 1440: the render thread's list, an array of the biggest batch's size with its count (a vector's growth, its
  // three words and their reload after every push are gone; emptied at the latest when it is full).
  struct GivenList {
    u32 count = 0;
    Given item[kGiveBatchBig];
  };
  [[gnu::always_inline]] inline void PushGiven(DrawCapture *capture, u32 held, bool big) {
    // pgr4-nx (2026-12-09, A/B 572): the list on its own line (render_given_own_), not the one beside the game
    // thread's chain_taken_ (the off half's).
    GivenList &given = banjo::renut_gpu::g_ab_off_plain != 572 ? render_given_own_ : render_given_;
    const u32 n = given.count;
    Given &to = given.item[n];
    to.capture = capture;
    to.held = held;
    to.big = big;
    given.count = n + 1;
    if (n + 1 >= (RenderBatchBigOn() ? u32(kGiveBatchBig) : u32(kBatch))) [[unlikely]] {
      GiveBatch(given.item, n + 1);
      given.count = 0;
    }
  }
  [[gnu::noinline]] void GiveDrawn(DrawCapture *capture, const GiveHint &hint) {
    if (capture && RenderPoolOn() && GiveReadonlyOn() && RenderBatchesOn()) [[likely]] {
      PushGiven(capture, hint.held, hint.big);  // pgr4-nx (A/B 570): as read before the draw (nothing writes them in between)
      return;
    }
    GiveOther(capture, true, &hint);
  }
  // n captures into the pool; those it does not keep are deleted after its lock is let go.
  [[gnu::noinline, gnu::noclone]] void GiveBatch(Given *given, u32 n) {
    const KeepRule rule = KeepRule::Now();  // read once, not under the lock a capture
    {
      std::lock_guard lock(mutex_);
      for (u32 i = 0; i < n; ++i) {
        Given &g = given[i];
        if (KeepLocked(g.capture, g.held, g.big, rule))
          g.capture = nullptr;
      }
    }
    for (u32 i = 0; i < n; ++i) {
      if (DrawCapture *const capture = given[i].capture) [[unlikely]]
        Delete(capture);
    }
  }
  [[gnu::noinline, gnu::cold]] static void Delete(DrawCapture *capture) {
    g_pool_deleted.fetch_add(1, std::memory_order_relaxed);  // ssasr-nx (the malloc census)
    delete capture;
  }
  [[gnu::noinline]] void GiveOther(DrawCapture *capture, bool render_thread, const GiveHint *hint) {
    if (!capture)
      return;
    if (render_thread ? RenderPoolOn() : banjo::renut_gpu::CapturePoolOn()) {
      if (!render_thread) {  // ssasr-nx (loads batch L93): the render thread's are emptied when taken again (Fresh)
        capture->vertices.clear();
        capture->indices.clear();
        capture->narrowed = false;  // blur-nx (2026-11-13, #13)
      }
      // pgr4-nx (2026-12-08, the 16.5 ms goal; renut_capture_give_readonly, A/B 520): the render thread's give-back
      // writes nothing into the capture (its binding reset and measured flag are Fresh's, on the game thread, which
      // writes the capture's lines next anyway): each such store took the line back from the game thread's core for a
      // field read again only after the capture is taken again. The same values when it is taken.
      const bool give_readonly = render_thread && GiveReadonlyOn();
      if (!give_readonly && BindingResetOn())
        capture->binding = 0;  // deadpool-nx: an undrawn capture's LastBindingOf answer
      const bool measured = hint ? hint->measured : capture->measured;  // pgr4-nx (A/B 570)
      if (!measured) {  // pgr4-nx (2026-12-05): measured when queued, else here as before
        capture->held = HeldBytes(*capture);  // its lines are this thread's now: not read again under the lock
        capture->big = IsBig(*capture);
      }
      if (!give_readonly)
        capture->measured = false;  // measured again when it is next queued
      if (render_thread && RenderBatchesOn()) {
        // pgr4-nx (2026-12-05): its size and kind kept beside it, read here on the line the draw read: KeepLocked, 32
        // draws later, read them from each capture again (a line long gone from the cache by then).
        const bool hinted = hint && measured;  // pgr4-nx (A/B 570): as read before the draw (nothing writes them in between)
        PushGiven(capture, hinted ? hint->held : capture->held, hinted ? hint->big : capture->big);
        return;
      }
      Given one{capture, capture->held, capture->big};
      GiveBatch(&one, 1);
      return;
    }
    Delete(capture);
  }

  // bangaio-nx (2026-10-29, banjo_renut_small_captures, A/B 82 here): the console's missile storm queued ~4,250 draws a frame.
  // At 2,048 the pool deleted the rest when the render thread gave them back, and the game thread made ~2,200 again a
  // frame: each a malloc, and a 12.9 KB zero-fill of its delta storage, under the one malloc lock that the render
  // thread's frees took too. CaptureDelta now copies a delta into its capture at its size, so a capture keeps a few
  // hundred bytes, and the pool keeps up to kMaxFreeSmall. Whole copies (rebases, clears, resolves, deltas off) keep
  // 12.9 KB each: the byte cap holds them to about as many as before (32 MB: 2,048 of those were 26 MB).
  static constexpr size_t kMaxFree = 2048;        // more than a frame's draws in flight (banjo-nx: ~2,000 a frame)
  static constexpr size_t kMaxFreeSmall = 8192;   // bangaio-nx: twice the storm's
  // pgr3-nx (2026-12-14, renut_capture_pool_count): without banjo_renut_small_captures the pool kept 2,048. PGR3's eight cars draw
  // 3,000 to 4,600 times a frame, so the render thread deleted a thousand captures and more every frame (each a free under the
  // malloc lock: _free_r and its mutex 5 % of its samples on the console) and the game thread made them again, 12.9 KB zeroed
  // each. Past 2,048 the byte cap holds (ssasr_capture_pool_mb).
  static size_t MaxFree() {
    static const size_t v = size_t(std::clamp(int(REXCVAR_GET(renut_capture_pool_count)), 2048, 16384));
    return v;
  }
  // ssasr-nx (2026-11-27, the malloc follow-up's third fix): 96 MB, was 32. The PC census: the pool at 28-31 MB of the
  // 32 in five reports of six, making and deleting 3,700-4,700 captures a report (each new one empty, grown again on the
  // game thread). The console's heap at its race peak: 1,244 MB in use of 3,030 (14 MB of it free in 83,568 pieces:
  // why each malloc there walks so long).
  // renut-ultimate: the cap from ssasr_capture_pool_mb (64 by default; 32 before; ssasr-nx 96).
  static size_t MaxHeldBytes() {
    static const size_t v = size_t(std::clamp(int(REXCVAR_GET(ssasr_capture_pool_mb)), 8, 512)) << 20;
    return v;
  }
  static constexpr size_t kBatch = 32;      // banjo-nx (from sa2-nx): captures a thread takes or gives back at once

  static u32 HeldBytes(const DrawCapture &c) {
    return u32(sizeof(DrawCapture) + c.state.capacity() + c.vertices.capacity() + c.indices.capacity() +
               (DeltasVerifyOn() ? c.verify.capacity() : 0) + (c.narrow ? d3d::kDeviceSnapshotSize : 0));  // M7
  }
  // Port 1440 (host code round, 2026-12-27): what KeepLocked decides by, read before the pool's lock: two static guards
  // and the host50 table were read under it for each of a batch's 128 captures. With small captures (SmallCapturesOn)
  // the count's cap is kMaxFreeSmall and the bytes' cap holds from the first; without, MaxFree() and from kMaxFree on.
  struct KeepRule {
    bool by_kind;
    PoolKeepRule pool;
    static KeepRule Now() {
      return {::ssasr::host50::On(::ssasr::host50::N(23)),
              PoolKeepRule::Make(SmallCapturesOn(), kMaxFreeSmall, MaxFree(), kMaxFree, MaxHeldBytes())};
    }
  };
  // Under mutex_.
  // pgr4-nx (2026-12-05): 'c_held' and 'c_big', its measured size and kind (Give), passed in, not read from it.
  [[gnu::always_inline]] inline bool KeepLocked(DrawCapture *c, u32 c_held, bool c_big, const KeepRule &rule) {
    // ssasr-nx (2026-11-27, batch 5 N23): a capture holding a big buffer to big_ (its bytes count toward the same cap).
    const bool big = rule.by_kind && c_big;  // pgr4-nx: measured (Give)
    std::vector<DrawCapture *> &list = big ? big_ : free_;
    std::vector<u32> &held = big ? big_held_ : free_held_;
    const size_t count = free_.size() + big_.size();
    if (!rule.pool.Keeps(count, held_, c_held))  // pgr3-nx (2026-12-14)
      return false;
    list.push_back(c);
    held.push_back(c_held);
    held_ += c_held;
    return true;
  }
  // ssasr-nx (2026-11-27, loads batch L93): a capture leaving the pool emptied of the last draw's vertices and narrowed
  // flag (on the game thread, which writes these lines next anyway; the render thread's give-back left them as it read
  // them). Each written only when not already so.
  static void Fresh(DrawCapture &c) {
    if (!c.vertices.empty())
      c.vertices.clear();
    if (!c.indices.empty())
      c.indices.clear();
    if (c.narrowed)
      c.narrowed = false;
    // pgr4-nx (2026-12-08, A/B 520): what the render thread's give-back no longer writes (both halves: a capture given
    // back in either is taken in either).
    if (c.measured)
      c.measured = false;
    if (c.binding && (g_host_round.fresh_line ? g_host_round.binding_reset : BindingResetOn()))  // (A/B 739)
      c.binding = 0;
  }
  // N23: a capture that holds a whole device's state, a narrowed device or a Begin*Vertices draw's vertices.
  static bool IsBig(const DrawCapture &c) {
    return c.state.capacity() >= d3d::kDeviceSnapshotSize || c.narrow || c.vertices.capacity() >= 4096;
  }
  // Under mutex_: the last n captures' bytes, which left their list, from its byte list (contiguous, so no capture is
  // read).
  void DropHeldLocked(std::vector<u32> &held, size_t n) {
    const size_t end = held.size();
    size_t bytes = 0;
    for (size_t i = end - n; i < end; ++i)
      bytes += held[i];
    held.erase(held.end() - std::ptrdiff_t(n), held.end());  // (port 1440: not resize, which brings its way to grow)
    held_ -= bytes;
  }
  // pgr4-nx (A/B 604/605): DropHeldLocked for the n captures from 'start'.
  void DropHeldRangeLocked(std::vector<u32> &held, size_t start, size_t n) {
    size_t bytes = 0;
    for (size_t i = start; i < start + n; ++i)
      bytes += held[i];
    held.erase(held.begin() + std::ptrdiff_t(start), held.begin() + std::ptrdiff_t(start + n));
    held_ -= bytes;
  }

  std::mutex mutex_;
  std::vector<DrawCapture *> free_;
  std::vector<u32> free_held_;  // bangaio-nx (2026-10-29): free_'s captures' bytes, in the same order
  std::vector<DrawCapture *> big_;  // ssasr-nx (batch 5 N23): the captures that hold big buffers
  std::vector<u32> big_held_;       // their bytes, in the same order
  size_t held_ = 0;             // their sum
  std::vector<DrawCapture *> chain_taken_;   // banjo-nx (from sa2-nx): under g_delta.mutex
  GivenList render_given_;  // banjo-nx (from sa2-nx): the render thread's
  // pgr4-nx (2026-12-09, A/B 572): the render thread's list on a line of its own (the class's last member, so the
  // object's size rounds the line out): render_given_ shared its line with chain_taken_'s tail, the game thread's.
  alignas(64) GivenList render_given_own_;
};
CapturePool g_capture_pool;

// ssasr-nx (2026-11-27, the malloc follow-up: _malloc_r 0.26 ms a frame of the game thread with the submit worker on,
// 0.20 before it): at each place the game thread writes a capture's buffer, how often the buffer had to grow (a malloc,
// and the old buffer's free), in the census's snapshot line (ssasr_renut_host50_census).
enum GrowSite : u32 {
  kGrowWhole,
  kGrowRebase,
  kGrowMarked,
  kGrowStaged,
  kGrowDelta,
  kGrowUpVertices,
  kGrowUpIndices,
  kGrowDeferred,
  kGrowDeferredIndices,  // (port 1418)
  kGrowSites
};
std::atomic<uint64_t> g_grow_uses[kGrowSites], g_grow_count[kGrowSites], g_grow_bytes[kGrowSites];
[[gnu::always_inline]] inline void NoteGrow(GrowSite site, size_t capacity, size_t need) {
  if (::ssasr::host50::CensusOn()) [[unlikely]] {
    g_grow_uses[site].fetch_add(1, std::memory_order_relaxed);
    if (need > capacity) {
      g_grow_count[site].fetch_add(1, std::memory_order_relaxed);
      g_grow_bytes[site].fetch_add(need, std::memory_order_relaxed);
    }
  }
}
// ssasr-nx (2026-11-27, the malloc follow-up's fix; the PC census: thousands of growths in ten seconds, a vector grown
// by resize / assign gets exactly the size asked for, so the next draw a little bigger on the same pooled capture grew
// it again, each a malloc walking newlib's bins and a free): a buffer that must grow grows to the size rounded up to
// 'step', so a capture that grew once seldom grows again. Only capacity: the bytes written are the same.
[[gnu::always_inline]] inline void GrowWithRoom(std::vector<u8> &v, size_t need, size_t step) {
  if (need > v.capacity()) [[unlikely]]
    v.reserve((need + step - 1) / step * step);
}
// ssasr-nx (2026-11-27, N18's census again, after T1; port 388, with the port's map in place of ssasr-nx's two sets):
// the game thread's staged copies: raw chunks a staged draw, the draws a state tag made compare the 17 render-state
// chunks, the draws whose state tags were word 2's alone (the only ones a map can narrow) and how often each of word
// 2's tags came in them (the candidates for a map), and of those the draws whose tags are all in
// ssasr_tags_narrow_map, with the chunks the narrowed sets would have copied instead.
std::atomic<uint64_t> g_n18_draws{0}, g_n18_raw_chunks{0}, g_n18_state_tagged{0}, g_n18_states_alone{0},
    g_n18_in_map{0}, g_n18_chunks_now{0}, g_n18_chunks_narrow{0};
std::atomic<uint64_t> g_n18_tag_draws[64];
std::string N18Report() {
  const uint64_t draws = g_n18_draws.exchange(0, std::memory_order_relaxed);
  const uint64_t raw = g_n18_raw_chunks.exchange(0, std::memory_order_relaxed);
  const uint64_t tagged = g_n18_state_tagged.exchange(0, std::memory_order_relaxed);
  const uint64_t alone = g_n18_states_alone.exchange(0, std::memory_order_relaxed);
  const uint64_t in_map = g_n18_in_map.exchange(0, std::memory_order_relaxed);
  const uint64_t now = g_n18_chunks_now.exchange(0, std::memory_order_relaxed);
  const uint64_t narrow = g_n18_chunks_narrow.exchange(0, std::memory_order_relaxed);
  uint64_t per_tag[64];
  for (int t = 0; t < 64; ++t) per_tag[t] = g_n18_tag_draws[t].exchange(0, std::memory_order_relaxed);
  std::string top;  // the four most frequent of word 2's tags in those draws
  for (int k = 0; k < 4; ++k) {
    int best = -1;
    for (int t = 0; t < 64; ++t)
      if (per_tag[t] && (best < 0 || per_tag[t] > per_tag[best])) best = t;
    if (best < 0) break;
    top += fmt::format("{}2.{} {:.0f} %", top.empty() ? "" : ", ", best,
                       alone ? 100.0 * double(per_tag[best]) / double(alone) : 0.0);
    per_tag[best] = 0;
  }
  return fmt::format("; N18 census: {} staged draws, {:.1f} raw chunks each; {} with a state tag ({:.0f} %), {} of them "
                     "word 2's alone (tags: {}); {} with the map's tags alone ({:.0f} % of the tagged): their compare "
                     "sets {:.1f} chunks, narrowed {:.1f}",
                     draws, draws ? double(raw) / double(draws) : 0.0, tagged,
                     draws ? 100.0 * double(tagged) / double(draws) : 0.0, alone, top.empty() ? "none" : top, in_map,
                     tagged ? 100.0 * double(in_map) / double(tagged) : 0.0, in_map ? double(now) / double(in_map) : 0.0,
                     in_map ? double(narrow) / double(in_map) : 0.0);
}
std::string GrowReport() {
  static const char *const kNames[kGrowSites] = {"whole", "rebase", "marked", "staged", "delta", "UP vertices",
                                                 "UP indices", "deferred vertices", "deferred indices"};
  std::string out = fmt::format("; capture pool (census): {} made, {} deleted, {:.1f} MB held",
                                g_pool_new.exchange(0, std::memory_order_relaxed),
                                g_pool_deleted.exchange(0, std::memory_order_relaxed),
                                double(g_capture_pool.HeldBytesNow()) / 1048576.0);
  out += "; capture buffers grown on the game thread (census):";
  for (u32 i = 0; i < kGrowSites; ++i) {
    const uint64_t uses = g_grow_uses[i].exchange(0, std::memory_order_relaxed);
    const uint64_t n = g_grow_count[i].exchange(0, std::memory_order_relaxed);
    const uint64_t bytes = g_grow_bytes[i].exchange(0, std::memory_order_relaxed);
    if (uses)
      out += fmt::format(" {} {} of {} ({:.0f} bytes each)", kNames[i], n, uses, n ? double(bytes) / double(n) : 0.0);
  }
  return out;
}
// ssasr-nx (2026-11-27, batch 5 N23): QueueDeferredDraw's CaptureDelta takes a big capture (under the chain's lock).
bool g_capture_big_next = false;
// pgr4-nx (2026-12-09, A/B 543): QueueDeferredDraw's CaptureDelta compares every read chunk with the shadow (the marks'
// check, MarkedDelta / MarkedStage), not only the marked ones: Ryujinx run e78v (banjo_renut_deferred_chain on) had 15
// Begin*Vertices deltas at boot without a write to the device's own declaration (+12191) that no mark named, which the
// whole copy always took. Under the chain's lock, as the flag above.
bool g_capture_full_check = false;

// A Begin*Vertices draw waiting for its vertices, per device.
// ssasr-nx (2026-11-26, batch 4 #13, ssasr_renut_host50): the chain's lock as one atomic word. std::mutex was
// pthread_mutex_lock -> newlib -> libnx mutexLock and back again at every draw (the lock functions had 0.17 ms a frame
// of the game thread on the console, rc10b). Uncontended: an exchange (acquire) and a store (release). Contended (a
// second thread drawing, a command buffer thread forgetting the chain): spins, then sleeps 50 us at a time, so a
// holder of lower priority on the same core gets to run (a yield would not let it). Item 13 off: the std::mutex.
// Port 1871 (2026-12-28): the word beside another one, the renderer's turn with renut_direct (direct_turn.h Door): the draws' lock alone uses that.
// The std::mutex apart (one for each of the three locks, 'fallback'), for the room.
std::mutex g_lock_fallbacks[3];
// Port 1876 (2026-12-28): 'take' tried for as long as a draw's push has a lock, some microseconds, and no longer: TryHoldDrawLocks.
template <typename Take>
bool TakeSoon(Take &&take) {
  for (u32 n = 0; n < 1024; ++n)
    if (take())
      return true;
  return false;
}
class ChainMutex {
public:
  explicit constexpr ChainMutex(uint8_t fallback) : fallback_(fallback) {}
  direct::Door door;
  // renut-ultimate (2026-12-18, renut_chain_mutex_latched, A/B 708): host50 #13 (the one-word lock, else the fallback
  // mutex) read at every lock and unlock from ssasr_host50's switch line, which the game's code between two draws
  // pushes out; RefreshDrawHot copies it here once a frame (the item is fixed: only where it is read from changes).
  std::atomic<bool> fast_{false};
  void lock() {
    if (!fast_.load(std::memory_order_relaxed) && !::ssasr::host50::On(13)) [[unlikely]] {
      g_lock_fallbacks[fallback_].lock();
      return;
    }
    if (!door.flag.exchange(true, std::memory_order_acquire)) [[likely]]
      return;
    LockSlow();
  }
  void unlock() {
    if (!fast_.load(std::memory_order_relaxed) && !::ssasr::host50::On(13)) [[unlikely]] {
      g_lock_fallbacks[fallback_].unlock();
      return;
    }
    door.flag.store(false, std::memory_order_release);
  }
  // Port 1876: lock(), but false if it does not get free within TakeSoon's looks.
  bool TryLock() {
    if (!fast_.load(std::memory_order_relaxed) && !::ssasr::host50::On(13)) [[unlikely]]
      return TakeSoon([this] { return g_lock_fallbacks[fallback_].try_lock(); });
    return TakeSoon([this] { return !door.flag.load(std::memory_order_relaxed) && !door.flag.exchange(true, std::memory_order_acquire); });
  }

  // Port 1412: the lock when host50 #13 is known to be on (fast_, or a way that needs it: KeepUsualWay), inline.
  class FastHold {
  public:
    [[gnu::always_inline]] inline explicit FastHold(ChainMutex &m) : m_(m) {
      if (m_.door.flag.exchange(true, std::memory_order_acquire)) [[unlikely]]
        m_.LockSlow();
    }
    [[gnu::always_inline]] inline ~FastHold() { m_.door.flag.store(false, std::memory_order_release); }
    FastHold(const FastHold &) = delete;
    FastHold &operator=(const FastHold &) = delete;

  private:
    ChainMutex &m_;
  };

  // Port 1818: FastHold, and the renderer's turn let go with it if a held draw's push has left it taken ('turn', render_thread.h HoldPlain).
  class HeldHold {
  public:
    [[gnu::always_inline]] inline explicit HeldHold(ChainMutex &m) : m_(m) {
      if (m_.door.flag.exchange(true, std::memory_order_acquire)) [[unlikely]]
        m_.LockSlow();
    }
    [[gnu::always_inline]] inline ~HeldHold() {
      if (turn) [[likely]] {
        direct::BeforeRelease();
        turn->store(0, std::memory_order_relaxed);
        m_.door.flag.store(false, std::memory_order_relaxed);
      } else {
        m_.door.flag.store(false, std::memory_order_release);
      }
    }
    HeldHold(const HeldHold &) = delete;
    HeldHold &operator=(const HeldHold &) = delete;
    std::atomic<direct::Key> *turn = nullptr;

  private:
    ChainMutex &m_;
  };

  // Port 1871: this lock and the turn, taken with one exchange (Door::TryBoth), until the end of the scope.
  class BothHold {
  public:
    [[gnu::always_inline]] inline explicit BothHold(ChainMutex &m) : m_(m) {}
    [[gnu::always_inline]] inline ~BothHold() {
      if (turn_gone) [[unlikely]]
        m_.door.flag.store(false, std::memory_order_release);
      else
        m_.door.LetBothGo();
    }
    BothHold(const BothHold &) = delete;
    BothHold &operator=(const BothHold &) = delete;
    bool turn_gone = false;  // somebody else gives the turn back, or has

  private:
    ChainMutex &m_;
  };

  // Port 1418: lock and unlock in line where fast_ says how (the ways taken at every Begin*Vertices draw).
  class Hold {
  public:
    // Port 1887 ('barriers', known where it is compiled): let go as port 1818 does it, for a hold with a record's lines written under it: what is
    // read next does not wait for those stores.
    [[gnu::always_inline]] inline explicit Hold(ChainMutex &m, bool barriers = false)
        : m_(m), fast_(m.fast_.load(std::memory_order_relaxed)), barriers_(barriers) {
      if (!fast_) [[unlikely]]
        m_.lock();
      else if (m_.door.flag.exchange(true, std::memory_order_acquire)) [[unlikely]]
        m_.LockSlow();
    }
    [[gnu::always_inline]] inline ~Hold() {
      if (!fast_) [[unlikely]] {
        m_.unlock();
      } else if (barriers_) {
        direct::BeforeRelease();
        m_.door.flag.store(false, std::memory_order_relaxed);
      } else {
        m_.door.flag.store(false, std::memory_order_release);
      }
    }
    Hold(const Hold &) = delete;
    Hold &operator=(const Hold &) = delete;

  private:
    ChainMutex &m_;
    const bool fast_;  // (host50 #13 is fixed for the run: fast_ says it is on, or nothing)
    const bool barriers_;
  };

private:
  [[gnu::noinline, gnu::cold]] void LockSlow() {
    for (u32 n = 0;; ++n) {
      while (door.flag.load(std::memory_order_relaxed)) {
        if (++n > 64)
          std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
      if (!door.flag.exchange(true, std::memory_order_acquire))
        return;
    }
  }
  const uint8_t fallback_;  // (its std::mutex)
};

struct DeferredDraw {
  DrawCapture *capture = nullptr;  // owned (g_capture_pool)
  const u8 *scratch = nullptr;
  u32 bytes = 0;
  const u8 *index_scratch = nullptr;
  u32 index_bytes = 0;
};
// The held clears and resolves, and the ring their records go through (port 1634, below). Port 1637 (host code round 2, 2026-12-27): the lock, the
// counts of what is held and the ring's place, all of which every resolve and clear uses, are on one line (they were on four).
struct HeldWords {
  ChainMutex mutex{1};
  u32 device_va = 0;  // these three: HeldClears below
  u32 count = 0, copies = 0;
  u32 records = 0;    // the records queued so far (DrawStreamOf::Done's numbers)
};
using ResolveStream = renut::gpu::DrawStreamOf<1024, 0, HeldWords>;
constinit ResolveStream g_resolve_stream;  // under its lock; its reader is the render thread
constexpr ChainMutex &g_held_clears_mutex = g_resolve_stream.owner.mutex;
constinit ChainMutex g_deferred_mutex{2};  // ssasr-nx (2026-11-27, batch 5 H81): one word, as the chain's (H13)
// ssasr-nx (2026-11-26, batch 4 #31, ssasr_renut_host50): the waiting draws by device as a short vector (a device or two
// wait at once), not an unordered_map, which made and freed a node at every Begin*Vertices draw (the hash table's
// functions and the allocator on the game thread's profile). The same entries either way.
// Port 1418: the two things done with it, each one search, with the counts every hook reads (below); the map out of line.
class DeferredMap {
public:
  DeferredMap() { entries_.reserve(16); }
  // Both under g_deferred_mutex. Take: the device's waiting draw out of it (false: none waits). Put: the device's draw into
  // it; true: it replaced one that waited ('old', with its capture). (A draw in the image ring waits in its record: WaitingImage.)
  bool Take(u32 key, DeferredDraw &out);
  bool Put(u32 key, const DeferredDraw &draw, DeferredDraw &old);

private:
  struct Entry {
    u32 first = 0;
    DeferredDraw second;
  };
  bool MapTake(u32 key, DeferredDraw &out);
  bool MapPut(u32 key, const DeferredDraw &draw, DeferredDraw &old);
  std::vector<Entry> entries_;
  std::unordered_map<u32, DeferredDraw> map_;  // item 31 off: as before
};
DeferredMap g_deferred;
// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_callbacks_fast): g_deferred.size, kept under g_deferred_mutex and read without it
// (FlushDeferredVertices: every hook calls it first). A Begin*Vertices draw is flushed by the next hook of its device,
// on the thread that made it, which sees the count in program order.
std::atomic<size_t> g_deferred_count{0};
// blur-nx (2026-11-17, the 24-hour run; blur_renut_flush_fast_local): the same count per device, hashed (a collision
// only sends a hook through the locks), so one device's hooks are not sent through the chain's lock and the deferred
// map's by another device's Begin*Vertices draw. Changed under g_deferred_mutex with the map; read without it by the
// thread that flushes its own device, as the count above.
// Port 1412 (host code round, 2026-12-27): beside the recorded vertices' count of the same hash (command_buffers.h
// g_vertices_waiting), which every hook looks at with it.
inline std::atomic<u16> &DeferredOf(u32 device_va) { return g_vertices_waiting[VerticesWaitingSlot(device_va)].deferred; }
// Port 1418: every change of the counts is made under g_deferred_mutex and nobody reads one with acquire (a count other than
// zero leads to the lock): plain loads and stores, where the count of a device was an exclusive pair with both orders.
[[gnu::always_inline]] inline void DeferredCounted(u32 key, u32 by, size_t size) {
  std::atomic<u16> &of = DeferredOf(key);
  of.store(u16(of.load(std::memory_order_relaxed) + by), std::memory_order_relaxed);
  g_deferred_count.store(size, std::memory_order_relaxed);
}
[[gnu::cold, gnu::noinline]] bool DeferredMap::MapTake(u32 key, DeferredDraw &out) {
  const auto it = map_.find(key);
  if (it == map_.end())
    return false;
  out = it->second;
  map_.erase(it);
  DeferredCounted(key, ~0u, map_.size());
  return true;
}
[[gnu::cold, gnu::noinline]] bool DeferredMap::MapPut(u32 key, const DeferredDraw &draw, DeferredDraw &old) {
  const auto [it, added] = map_.try_emplace(key);
  old = it->second;
  it->second = draw;
  DeferredCounted(key, added ? 1u : 0u, map_.size());
  return !added;
}
inline bool DeferredMap::Take(u32 key, DeferredDraw &out) {
  if (!::ssasr::host50::On(31)) [[unlikely]]
    return MapTake(key, out);
  for (Entry &e : entries_) {
    if (e.first != key)
      continue;
    out = e.second;
    e = entries_.back();
    entries_.pop_back();
    DeferredCounted(key, ~0u, entries_.size());
    return true;
  }
  return false;
}
inline bool DeferredMap::Put(u32 key, const DeferredDraw &draw, DeferredDraw &old) {
  if (!::ssasr::host50::On(31)) [[unlikely]]
    return MapPut(key, draw, old);
  for (Entry &e : entries_) {
    if (e.first != key)
      continue;
    old = e.second;
    e.second = draw;
    return true;
  }
  entries_.push_back({key, draw});
  DeferredCounted(key, 1, entries_.size());
  return false;
}
// blur-nx (2026-11-13, #52's census): FlushDeferredVertices' copies, for the snapshot report.
std::atomic<uint64_t> g_deferred_vertex_bytes{0}, g_deferred_vertex_draws{0};
std::atomic<bool> g_join_marks_failed{false};  // port 1638: a whole compare found what the marks had missed
std::atomic<uint64_t> g_joined_by_marks{0}, g_joins_checked{0};  // port 1638: of the next one's, and those compared whole besides
std::atomic<uint64_t> g_immediate_joined{0};  // port 1760: written by the waiting image's owner, read by the report
// Port 1891: of those joined by the marks, those whose image was made between the Swap and the frame's first plain draw; and why the others that
// found one waiting were not told by them (JoinRefused).
std::atomic<uint64_t> g_joined_early{0};
enum JoinRefusal : u32 { kJoinNoMarks, kJoinOwnDeclaration, kJoinCallbacks, kJoinOtherWait, kJoinImageUnmarked, kJoinRefusals };
std::atomic<u32> g_joins_refused[kJoinRefusals] = {};

// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_snapshot_deltas): the delta chain's layout. Of the device's first kDeviceSnapshotSize
// bytes, the float constants (VertexShaderF, PixelShaderF: 8 KB, two thirds) go by the groups m_Pending marks dirty
// (one bit per four registers, bit 63 - group, as the recorded command buffers keep them: command_buffers.cpp); the
// rest goes by 64-byte chunks (30 before the constants, 47 after them, the last one 32 bytes), those that differ from
// the chain's previous draw (compared on the game thread with its shadow).
constexpr u32 kDeltaVertexF = u32(offsetof(d3d::Device, m_Constants) + offsetof(d3d::Constants, VertexShaderF));
constexpr u32 kDeltaPixelF = u32(offsetof(d3d::Device, m_Constants) + offsetof(d3d::Constants, PixelShaderF));
constexpr u32 kDeltaTailBegin = kDeltaPixelF + 256 * 16;
constexpr u32 kDeltaUnitBytes = 64;  // a chunk, and a constant group
constexpr u32 kDeltaHeadChunks = kDeltaVertexF / kDeltaUnitBytes;
constexpr u32 kDeltaTailBytes = d3d::kDeviceSnapshotSize - kDeltaTailBegin;
constexpr u32 kDeltaChunks = kDeltaHeadChunks + (kDeltaTailBytes + kDeltaUnitBytes - 1) / kDeltaUnitBytes;
static_assert(kDeltaVertexF % kDeltaUnitBytes == 0 && kDeltaPixelF == kDeltaVertexF + 256 * 16);
static_assert(kDeltaTailBegin == u32(offsetof(d3d::Device, m_Constants) + offsetof(d3d::Constants, VertexShaderB)));
static_assert(kDeltaChunks <= 128);
static_assert(kDeltaHeadChunks == kChainHeadChunks && kDeltaTailBegin == kChainTailBegin);  // draw.h's ChainHint

constexpr u32 DeltaChunkOffset(u32 i) {
  return i < kDeltaHeadChunks ? i * kDeltaUnitBytes : kDeltaTailBegin + (i - kDeltaHeadChunks) * kDeltaUnitBytes;
}
constexpr u32 DeltaChunkSize(u32 i) {
  return i < kDeltaHeadChunks ? kDeltaUnitBytes
                              : std::min(kDeltaUnitBytes, kDeltaTailBytes - (i - kDeltaHeadChunks) * kDeltaUnitBytes);
}

// pgr4-nx (2026-12-07, the emulation plan's part 2; renut_chain_word_fields, A/B 485): the chain's changed fields from
// the words that changed, not from their chunks. ChainFields gives a chunk's every field when any of its 16 words
// changed, and several chunks mix a field that rarely changes with words that change at nearly every draw: the index
// buffer word with the target words (0x3080-0x30BF), the stream words with texture slots 0-1's words (0x30C0-0x30FF),
// the first vertex fetch constants with texture slots 24-25 (0x6C0-0x6FF). The fast draw then made again what those
// fields feed (the targets and what hangs on them, the textures). Here each changed chunk's new bytes are compared with
// the device copy's before they are copied over it (both at hand), and only the fields of the words that differ are
// marked. Exact: a field is its device bytes (draw.h FieldOfOffset), and the fields are what changed since the chain's
// previous draw, which the device copy is. The changed chunks (ChainHint::changed) stay as they were.
REXCVAR_DEFINE_BOOL(renut_chain_word_fields, true, "Renut",
                    "Renut's renderer (banjo_renut_snapshot_deltas): a delta's changed device fields found from the "
                    "words that changed, not from every field of a changed 64-byte chunk. Exact. false: by chunk")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr u32 kChunkFieldParts = 6;
struct ChunkFieldParts {
  u32 n = 0;
  uint16_t mask[kChunkFieldParts] = {};  // the chunk's words of each field
  u32 field[kChunkFieldParts] = {};
};
struct ChunkFieldTable {
  ChunkFieldParts c[kDeltaChunks];
  bool fits = true;
};
constexpr ChunkFieldTable MakeChunkFieldTable() {
  ChunkFieldTable t{};
  for (u32 c = 0; c < kDeltaChunks; ++c) {
    const u32 at = DeltaChunkOffset(c), words = DeltaChunkSize(c) / 4;
    ChunkFieldParts &p = t.c[c];
    for (u32 w = 0; w < words; ++w) {
      const u32 f = FieldOfOffset(at + 4 * w);
      if (!f)
        continue;
      u32 k = 0;
      while (k < p.n && p.field[k] != f)
        ++k;
      if (k == p.n) {
        if (p.n == kChunkFieldParts) {
          t.fits = false;
          continue;
        }
        p.field[p.n++] = f;
      }
      p.mask[k] |= uint16_t(1u << w);
    }
  }
  return t;
}
constexpr ChunkFieldTable kChunkFieldTable = MakeChunkFieldTable();
static_assert(kChunkFieldTable.fits, "a chain chunk holds more fields than kChunkFieldParts");
// pgr4-nx (2026-12-09, renut_chunk_field_one, A/B 573): a word a chunk: 0, none of its words is in a field; else, when
// they are all of one field (a single bit), that field's bit number << 16 | their mask; else kChunkFieldMulti (the
// parts' table). 512 bytes, kept in L1, where the parts' table is 40 bytes a chunk (5 KB).
constexpr u32 kChunkFieldMulti = 1u << 31;
struct ChunkFieldOneTable {
  u32 e[kDeltaChunks];
};
// (Port 1872: kChunkFieldMixedTable's, below.)
constexpr u32 ChunkFieldTurn(u32 fields) {  // the least turn that brings all of them into the low sixteen bits (32: none does)
  u32 turn = 0;
  while (turn < 32 && (std::rotl(fields, int(turn)) >> 16) != 0)
    ++turn;
  return turn;
}
constexpr u32 ChunkFieldsOf(const ChunkFieldParts &p) {
  u32 fields = 0;
  for (u32 k = 0; k < p.n; ++k)
    fields |= p.field[k];
  return fields;
}
constexpr ChunkFieldOneTable MakeChunkFieldOneTable() {
  ChunkFieldOneTable t{};
  for (u32 c = 0, mixed = 0; c < kDeltaChunks; ++c) {
    const ChunkFieldParts &p = kChunkFieldTable.c[c];
    if (p.n == 1 && p.field[0] && (p.field[0] & (p.field[0] - 1)) == 0) {
      u32 bit = 0;
      while (!((p.field[0] >> bit) & 1u))
        ++bit;
      t.e[c] = u32(p.mask[0]) | bit << 16;
    } else if (p.n != 0) {
      t.e[c] = kChunkFieldMulti | (ChunkFieldTurn(ChunkFieldsOf(p)) & 31u) << 16 | mixed++;  // (port 1872)
    }
  }
  return t;
}
alignas(64) constexpr ChunkFieldOneTable kChunkFieldOneTable = MakeChunkFieldOneTable();
// Port 1872 (host code round, 2026-12-28): a chunk of several fields (kChunkFieldMulti: the declaration's, which every draw names, the shaders', the
// streams' and targets') had a loop over its parts with a jump for each: one in five of RunHeldDraw's samples stood behind those jumps (console,
// 46 of 221). Here every field bit has a lane: the words it stands for and the bit itself, moved into sixteen bits ('turn'), so all are
// looked at together. The word of kChunkFieldOneTable says which entry: kChunkFieldMulti | turn << 16 | entry.
constexpr u32 kChunkFieldMixed = 16;  // the chunks of several fields, at most
struct ChunkFieldMixed {
  uint16_t mask[8] = {};   // the chunk's words of each field bit (0: a lane with none)
  uint16_t field[8] = {};  // that bit, 'turn' places up, round the word's end
};
struct ChunkFieldMixedTable {
  ChunkFieldMixed c[kChunkFieldMixed];
  u32 n = 0;
  bool fits = true;
};
constexpr ChunkFieldMixedTable MakeChunkFieldMixedTable() {
  ChunkFieldMixedTable t{};
  for (u32 c = 0; c < kDeltaChunks; ++c) {
    if (!(kChunkFieldOneTable.e[c] & kChunkFieldMulti))
      continue;
    const ChunkFieldParts &p = kChunkFieldTable.c[c];
    const u32 fields = ChunkFieldsOf(p), turn = ChunkFieldTurn(fields);
    if (t.n == kChunkFieldMixed || (kChunkFieldOneTable.e[c] & 0xFFFFu) != t.n || ((kChunkFieldOneTable.e[c] >> 16) & 31u) != turn || turn > 31 ||
        std::popcount(fields) > 8) {
      t.fits = false;
      break;
    }
    ChunkFieldMixed &to = t.c[t.n++];
    u32 lane = 0;
    for (u32 bits = fields; bits; bits &= bits - 1, ++lane) {
      const u32 bit = bits & (0u - bits);
      to.field[lane] = uint16_t(std::rotl(bit, int(turn)));
      for (u32 k = 0; k < p.n; ++k)
        if (p.field[k] & bit)
          to.mask[lane] |= p.mask[k];
    }
  }
  return t;
}
alignas(64) constexpr ChunkFieldMixedTable kChunkFieldMixedTable = MakeChunkFieldMixedTable();
static_assert(kChunkFieldMixedTable.fits, "more chunks of several fields than kChunkFieldMixed, or one whose fields lie too far apart");
REXCVAR_DEFINE_BOOL(renut_chunk_field_one, true, "Renut",
                    "Renut's renderer, with renut_chain_word_fields: a delta chunk whose words are of one field "
                    "answers from a 512-byte table, not the 5 KB parts table. Exact. In-run A/B 573")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
RENUT_SWITCH_HOT(ChunkFieldOneOn, ::banjo::renut_gpu::kDsChunkFieldOne)  // pgr4-nx (A/B 573)
bool ChunkFieldOneOn_slow_() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_chunk_field_one)); });
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsChunkFieldOne,
                                            on && banjo::renut_gpu::g_ab_off_plain != 573);
}
// The words of a chunk's 'words' that differ between 'old' and 'now', a bit each (word w: bit w).
[[gnu::always_inline]] inline u32 ChunkWordsDiffer(u32 words, const u8 *old, const u8 *now) {
  u32 diff = 0;
  for (u32 w = 0; w < words; ++w) {
    u32 a, b;
    std::memcpy(&a, old + 4 * w, 4);
    std::memcpy(&b, now + 4 * w, 4);
    diff |= u32(a != b) << w;
  }
  return diff;
}
// pgr4-nx (2026-12-08, the 16.5 ms goal; renut_chunk_words_neon, A/B 517): a whole chunk's 16 words compared as four
// vectors, their equal lanes narrowed to bytes and weighted into the mask (ChunkChangedFields' scalar loop was ~1.8 %
// of the render thread in e37: 16 loads, compares and shifts a changed chunk). The same mask.
REXCVAR_DEFINE_BOOL(renut_chunk_words_neon, true, "Renut",
                    "Renut's renderer (renut_chain_word_fields): a whole changed chunk's 16 words compared in vectors. "
                    "The same mask. In-run A/B 517")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
RENUT_SWITCH_HOT(ChunkWordsNeonOn, ::banjo::renut_gpu::kDsChunkWordsNeon)  // pgr4-nx (2026-12-09, the inlining pass)
bool ChunkWordsNeonOn_slow_() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_chunk_words_neon)); });
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsChunkWordsNeon, on && banjo::renut_gpu::g_ab_off_plain != 517);
}
#if defined(__aarch64__)
// Port 1814 (2026-12-27): one constant for both masks below (four, on two lines, before): a draw between two pieces of game code finds
// none of them in the L1.
alignas(16) constexpr uint16_t kWordBits[8] = {1, 2, 4, 8, 16, 32, 64, 128};
// Port 1416 (host code round, 2026-12-27): the mask of sixteen words' equal lanes (all ones where equal): a set bit where
// a word differs. Each lane as 16 bits with a bit of its own, so that one sum across gives the mask (it was narrowed to
// bytes by six instructions and summed in two halves). The same mask.
[[gnu::always_inline]] inline u32 WordsMask16(uint32x4_t e0, uint32x4_t e1, uint32x4_t e2, uint32x4_t e3) {
  const uint16x8_t low = vld1q_u16(kWordBits);
  const uint16x8_t a = vuzp1q_u16(vreinterpretq_u16_u32(e0), vreinterpretq_u16_u32(e1));
  const uint16x8_t b = vuzp1q_u16(vreinterpretq_u16_u32(e2), vreinterpretq_u16_u32(e3));
  return vaddvq_u16(vorrq_u16(vbicq_u16(low, a), vbicq_u16(vshlq_n_u16(low, 8), b)));
}
[[gnu::always_inline]] inline u32 ChunkWordsDiffer16(const u8 *old, const u8 *now) {
  const auto *o = reinterpret_cast<const uint32_t *>(old);
  const auto *n = reinterpret_cast<const uint32_t *>(now);
  const uint32x4_t e0 = vceqq_u32(vld1q_u32(o), vld1q_u32(n));
  const uint32x4_t e1 = vceqq_u32(vld1q_u32(o + 4), vld1q_u32(n + 4));
  const uint32x4_t e2 = vceqq_u32(vld1q_u32(o + 8), vld1q_u32(n + 8));
  const uint32x4_t e3 = vceqq_u32(vld1q_u32(o + 12), vld1q_u32(n + 12));
  return WordsMask16(e0, e1, e2, e3);
}
// Port 1416: and the new bytes put in the old ones' place, each read once.
[[gnu::always_inline]] inline u32 ChunkWordsDiffer16Copy(u8 *old, const u8 *now) {
  auto *o = reinterpret_cast<uint32_t *>(old);
  const auto *n = reinterpret_cast<const uint32_t *>(now);
  const uint32x4_t n0 = vld1q_u32(n), n1 = vld1q_u32(n + 4), n2 = vld1q_u32(n + 8), n3 = vld1q_u32(n + 12);
  const uint32x4_t e0 = vceqq_u32(vld1q_u32(o), n0), e1 = vceqq_u32(vld1q_u32(o + 4), n1);
  const uint32x4_t e2 = vceqq_u32(vld1q_u32(o + 8), n2), e3 = vceqq_u32(vld1q_u32(o + 12), n3);
  vst1q_u32(o, n0);
  vst1q_u32(o + 4, n1);
  vst1q_u32(o + 8, n2);
  vst1q_u32(o + 12, n3);
  return WordsMask16(e0, e1, e2, e3);
}
// Port 1814: the same for eight words (the device's last read chunk).
[[gnu::always_inline]] inline u32 ChunkWordsDiffer8Copy(u8 *old, const u8 *now) {
  auto *o = reinterpret_cast<uint32_t *>(old);
  const auto *n = reinterpret_cast<const uint32_t *>(now);
  const uint32x4_t n0 = vld1q_u32(n), n1 = vld1q_u32(n + 4);
  const uint32x4_t e0 = vceqq_u32(vld1q_u32(o), n0), e1 = vceqq_u32(vld1q_u32(o + 4), n1);
  vst1q_u32(o, n0);
  vst1q_u32(o + 4, n1);
  return vaddvq_u16(vbicq_u16(vld1q_u16(kWordBits), vuzp1q_u16(vreinterpretq_u16_u32(e0), vreinterpretq_u16_u32(e1))));
}
#endif
// Port 1416: the scalar compare's mask, under the deltas' verify. Out of line with 'diff' by value: the log line took its
// address, and so every changed chunk's mask went through the stack.
[[gnu::cold, gnu::noinline]] void ChunkMaskVerify(u32 c, const u8 *old, const u8 *now, u32 diff) {
  static uint32_t logged = 0;
  const u32 scalar = ChunkWordsDiffer(DeltaChunkSize(c) / 4, old, now);
  if (diff != scalar && logged++ < 8)
    RGPU_WARN("[renut] renut_chunk_words_neon: chunk {} mask {:04X}, the scalar compare's {:04X}", c, diff, scalar);
}
// The fields of chunk 'c' whose words differ, by their mask (port 1416: a function of its own).
[[gnu::always_inline]] inline u32 ChunkMaskFieldsParts(u32 c, u32 diff) {
  const ChunkFieldParts &p = kChunkFieldTable.c[c];
  u32 fields = 0;
  for (u32 k = 0; k < p.n; ++k)
    if (diff & p.mask[k])
      fields |= p.field[k];
  return fields;
}
// Port 1872: the same for a chunk of several fields, 'e' its word of kChunkFieldOneTable, without a jump.
[[gnu::always_inline]] inline u32 ChunkMixedFields([[maybe_unused]] u32 c, [[maybe_unused]] u32 e, u32 diff) {
#if defined(__aarch64__) || defined(RENUT_DELTA_WRITE_NEON)
  const ChunkFieldMixed &m = kChunkFieldMixedTable.c[e & (kChunkFieldMixed - 1)];
  const uint16x8_t differ = vtstq_u16(vdupq_n_u16(uint16_t(diff)), vld1q_u16(m.mask));
  return std::rotr(u32(vaddvq_u16(vandq_u16(differ, vld1q_u16(m.field)))), int((e >> 16) & 31u));  // (each lane another bit: the sum is their union)
#else
  return ChunkMaskFieldsParts(c, diff);
#endif
}
// The fields of chunk 'c' whose words differ between 'old' and 'now' (its DeltaChunkSize bytes).
[[gnu::always_inline]] inline u32 ChunkChangedFields(u32 c, const u8 *old, const u8 *now) {
  const u32 words = DeltaChunkSize(c) / 4;
#if defined(__aarch64__)
  const u32 diff = words == 16 && ChunkWordsNeonOn() ? ChunkWordsDiffer16(old, now) : ChunkWordsDiffer(words, old, now);
  if (words == 16 && DeltasVerifyOn()) [[unlikely]]
    ChunkMaskVerify(c, old, now, diff);
#else
  const u32 diff = ChunkWordsDiffer(words, old, now);
#endif
  if (ChunkFieldOneOn()) {  // pgr4-nx (A/B 573): a chunk of one field (or none) from the small table
    const u32 e = kChunkFieldOneTable.e[c];
    if (!(e & kChunkFieldMulti))
      return (diff & e & 0xFFFFu) ? 1u << (e >> 16) : 0u;
    return ChunkMixedFields(c, e, diff);
  }
  return ChunkMaskFieldsParts(c, diff);
}
std::atomic<uint64_t> g_word_fields_deltas{0}, g_word_fields_narrowed{0};  // the 10 s line's
// pgr4-nx (2026-12-07, renut_word_census, off): how often each device word outside the float constants changed from a
// chain draw to the next (a changed chunk's words compared as renut_chain_word_fields does), the 10 s line's most changed
// ones with their offset and field bits: what still marks fields at most draws. Diagnostics only.
REXCVAR_DEFINE_BOOL(renut_word_census, false, "Renut/Diagnostics",
                    "Renut's renderer (banjo_renut_snapshot_deltas): a 10 s census of the device words that changed from "
                    "one chain draw to the next (outside the float constants), the most changed with their offset and "
                    "field. Diagnostics")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool WordCensusOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_word_census)); });
  return on;
}
std::mutex g_word_census_mutex;  // the render thread counts, the 10 s line reads
uint32_t g_word_census[kDeltaChunks][16] = {};
uint64_t g_word_census_deltas = 0;
[[gnu::noinline, gnu::cold]] void WordCensusChunk(u32 c, const u8 *old, const u8 *now) {
  std::lock_guard lock(g_word_census_mutex);
  const u32 words = DeltaChunkSize(c) / 4;
  for (u32 w = 0; w < words; ++w)
    if (std::memcmp(old + 4 * w, now + 4 * w, 4) != 0)
      ++g_word_census[c][w];
}
std::string WordCensusReport() {
  if (!WordCensusOn())
    return {};
  std::lock_guard lock(g_word_census_mutex);
  if (!g_word_census_deltas)
    return {};
  std::vector<std::pair<uint32_t, u32>> top;  // count, chunk * 16 + word
  for (u32 c = 0; c < kDeltaChunks; ++c)
    for (u32 w = 0; w < 16; ++w)
      if (g_word_census[c][w])
        top.emplace_back(g_word_census[c][w], c * 16 + w);
  std::sort(top.begin(), top.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
  std::string out = fmt::format("; word census (renut_word_census), {} deltas, most changed words:", g_word_census_deltas);
  for (size_t i = 0; i < top.size() && i < 24; ++i) {
    const u32 c = top[i].second / 16, w = top[i].second % 16, at = DeltaChunkOffset(c) + 4 * w;
    out += fmt::format(" +{:04X} (fields {:X}) {:.1f} %{}", at, FieldOfOffset(at),
                       100.0 * double(top[i].first) / double(g_word_census_deltas), i + 1 < top.size() && i < 23 ? "," : "");
  }
  std::memset(g_word_census, 0, sizeof(g_word_census));
  g_word_census_deltas = 0;
  return out;
}
RENUT_SWITCH_HOT(ChainWordFieldsOn, ::banjo::renut_gpu::kDsChainWordFields)  // pgr4-nx (2026-12-09, the inlining pass)
bool ChainWordFieldsOn_slow_() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_chain_word_fields)); });
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsChainWordFields, on && banjo::renut_gpu::g_ab_off_plain != 485);  // A/B 485
}
// pgr4-nx (2026-12-09, renut_chain_fields_skip, A/B 583): see DeviceForDraw.
REXCVAR_DEFINE_BOOL(renut_chain_fields_skip, true, "Renut",
                    "Renut's renderer, with renut_chain_word_fields: a delta's chunks' fields not worked out beside "
                    "its words' (they fed only the 10 s line's narrowed count, which then reads 0). Exact. In-run "
                    "A/B 583")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
RENUT_SWITCH_HOT(ChainFieldsSkipOn, ::banjo::renut_gpu::kDsChainFieldsSkip)  // pgr4-nx (A/B 583)
bool ChainFieldsSkipOn_slow_() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_chain_fields_skip)); });
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsChainFieldsSkip,
                                            on && banjo::renut_gpu::g_ab_off_plain != 583);
}

// pgr4-nx (2026-12-07, the emulation plan's part 1; renut_immediate_packet_keys): the host packets' key for the delta
// chain's draws. A packet (render/draw.cpp HostPacket) keeps a draw's derived answers (the shaders' records, host shaders
// and cache entries, the declaration and strides, the targets, the depth-only answer and texture mask, the bools and
// alpha test, the viewport, the render-state words) by the device words they are derived from: the recorded command
// buffers' kPacketFields (guest/command_buffers.cpp), word by word. Their recording threads key each op as they record
// it; the chain's draws had no key, so a game that draws immediately never took a packet. Here the render thread keys
// them as it applies each delta: the key is the XOR of each packet chunk's part (its packet words' hash with the chunk's
// number, through a finaliser, as ChunkKeyPartAt), and a delta re-hashes only the chunks it changed that hold a packet
// word (mostly none or one). The chunks are the chain's (draw.h ChainChunkOf); the packet words are all in its tail.
constexpr u32 kImmediatePacketFields = kFieldShaders | kFieldDecl | kFieldTargets | kFieldViewPackets | kFieldBools |
                                       kFieldDest | kField29C0 | kFieldPredication;
struct ImmediatePacketWords {
  uint16_t words[kDeltaChunks] = {};  // bit w: word w of the chunk is a packet word
  uint64_t chunks[2] = {};            // the chunks with any
  bool whole[kDeltaChunks] = {};      // every word of the chunk is one
};
constexpr ImmediatePacketWords MakeImmediatePacketWords() {
  ImmediatePacketWords t{};
  for (u32 c = 0; c < kDeltaChunks; ++c) {
    const u32 at = DeltaChunkOffset(c), words = DeltaChunkSize(c) / 4;
    for (u32 w = 0; w < words; ++w)
      if (FieldOfOffset(at + 4 * w) & kImmediatePacketFields)
        t.words[c] |= uint16_t(1u << w);
    if (t.words[c]) {
      t.chunks[c / 64] |= uint64_t(1) << (c % 64);
      t.whole[c] = t.words[c] == uint16_t((1u << words) - 1u);
    }
  }
  return t;
}
constexpr ImmediatePacketWords kImmediatePacketWords = MakeImmediatePacketWords();
static_assert((kImmediatePacketWords.chunks[0] & ((uint64_t(1) << kDeltaHeadChunks) - 1)) == 0,
              "the packet words are all after the float constants (the chain's tail)");

// A chunk's part of the key: its packet words (the others as zeros), hashed with its number.
inline uint64_t ImmediatePacketPart(const u8 *device, u32 c) {
  const u32 size = DeltaChunkSize(c);
  const u8 *src = device + DeltaChunkOffset(c);
  alignas(16) u8 kept[kDeltaUnitBytes] = {};
  if (!kImmediatePacketWords.whole[c]) {
    for (u32 m = kImmediatePacketWords.words[c]; m; m &= m - 1) {
      const u32 w = u32(std::countr_zero(m));
      std::memcpy(kept + 4 * w, src + 4 * w, 4);
    }
    src = kept;
  }
  uint64_t h = banjo::renut_gpu::ContentHash64(src, size) ^ (uint64_t(c + 1) * 0x9E3779B97F4A7C15ull);
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  h *= 0xC4CEB9FE1A85EC53ull;
  h ^= h >> 33;
  return h;
}

// The chain's key and each packet chunk's part, on the render thread (DeviceForDraw keeps them with g_delta_device).
struct alignas(64) ImmediatePacketKey {
  uint64_t state = 0;  // the XOR of the parts; 0 while not made (before the first rebase)
  bool valid = false;
  uint64_t part[kDeltaChunks] = {};
};
ImmediatePacketKey g_immediate_key;
std::atomic<uint64_t> g_immediate_key_checked{0}, g_immediate_key_differ{0};  // with banjo_renut_snapshot_deltas_verify (read by the 10 s line)

bool ImmediatePacketKeysOn() {
  static std::atomic<int8_t> on{0};
  return LatchedSwitch(on, [] {
    return bool(REXCVAR_GET(renut_immediate_packet_keys)) && bool(REXCVAR_GET(banjo_renut_host_packets));
  });
}
// pgr4-nx (2026-12-09, A/B 564): the same answer (fixed at start) from the switch table, asked before the key's own
// global (g_immediate_key.valid: a line of its own read at every draw, though PGR4 runs without host packets).
// A/B 564's off half reads the key's flag first and the switch as before.
[[gnu::always_inline]] inline bool ImmediateKeysFirst() {
  if (banjo::renut_gpu::g_ab_off_plain == 564)
    return true;  // (the off half: the tests below as they were)
  return ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsImmediateKeys, [] { return ImmediatePacketKeysOn(); });
}

// Every packet chunk's part again (a rebase: the chain's device copied whole).
void RebuildImmediatePacketKey(const u8 *device) {
  ImmediatePacketKey &k = g_immediate_key;
  k.state = 0;
  for (u32 w = 0; w < 2; ++w) {
    for (uint64_t bits = kImmediatePacketWords.chunks[w]; bits; bits &= bits - 1) {
      const u32 c = w * 64 + u32(std::countr_zero(bits));
      k.part[c] = ImmediatePacketPart(device, c);
      k.state ^= k.part[c];
    }
  }
  k.valid = true;
}

// A delta's changed chunks (the chain's numbering) into the key.
void UpdateImmediatePacketKey(const u8 *device, const uint64_t changed[2]) {
  ImmediatePacketKey &k = g_immediate_key;
  for (u32 w = 0; w < 2; ++w) {
    for (uint64_t bits = changed[w] & kImmediatePacketWords.chunks[w]; bits; bits &= bits - 1) {
      const u32 c = w * 64 + u32(std::countr_zero(bits));
      const uint64_t part = ImmediatePacketPart(device, c);
      k.state ^= k.part[c] ^ part;
      k.part[c] = part;
    }
  }
}

// pgr4-nx (2026-12-07, renut_material_states / renut_material_census; the user's 20 ms goal): the material key, the
// device words a draw's derived state reads besides its geometry and float constants (every field but the vertex
// fetch constants, the streams, the index buffer and the unread words), kept a delta at a time as the packet key is:
// the XOR of each such chunk's part (its material words hashed with the chunk's number). Equal keys: the same shaders,
// declaration, targets, texture fetch constants and words, bools, packets, scissor and private state.
constexpr u32 kMaterialFields = kFieldsAll & ~(kFieldVertexFetch | kFieldStreams | kFieldIndex | kFieldUnread);
constexpr ImmediatePacketWords MakeMaterialWords() {
  ImmediatePacketWords t{};
  for (u32 c = 0; c < kDeltaChunks; ++c) {
    const u32 at = DeltaChunkOffset(c), words = DeltaChunkSize(c) / 4;
    for (u32 w = 0; w < words; ++w)
      if (FieldOfOffset(at + 4 * w) & kMaterialFields)
        t.words[c] |= uint16_t(1u << w);
    if (t.words[c]) {
      t.chunks[c / 64] |= uint64_t(1) << (c % 64);
      t.whole[c] = t.words[c] == uint16_t((1u << words) - 1u);
    }
  }
  return t;
}
constexpr ImmediatePacketWords kMaterialWords = MakeMaterialWords();
inline uint64_t MaterialPart(const u8 *device, u32 c) {
  const u32 size = DeltaChunkSize(c);
  const u8 *src = device + DeltaChunkOffset(c);
  alignas(16) u8 kept[kDeltaUnitBytes] = {};
  if (!kMaterialWords.whole[c]) {
    for (u32 m = kMaterialWords.words[c]; m; m &= m - 1) {
      const u32 w = u32(std::countr_zero(m));
      std::memcpy(kept + 4 * w, src + 4 * w, 4);
    }
    src = kept;
  }
  uint64_t h = banjo::renut_gpu::ContentHash64(src, size) ^ (uint64_t(c + 1) * 0x9E3779B97F4A7C15ull);
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  h *= 0xC4CEB9FE1A85EC53ull;
  h ^= h >> 33;
  return h;
}
struct alignas(64) MaterialKey {
  uint64_t state = 0;
  bool valid = false;
  uint64_t part[kDeltaChunks] = {};
};
MaterialKey g_material_key;
REXCVAR_DEFINE_BOOL(renut_material_census, false, "Renut/Diagnostics",
                    "Renut's renderer: a 10 s census of the material key (the device words a draw's derived state "
                    "reads besides its geometry and float constants): how often it changes from a draw to the next, and "
                    "how 2-way pools of 64, 128 and 256 materials would hold the materials met again. Diagnostics")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool MaterialKeyOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_material_census)); });
  return on;
}
void RebuildMaterialKey(const u8 *device) {
  MaterialKey &k = g_material_key;
  k.state = 0;
  for (u32 w = 0; w < 2; ++w) {
    for (uint64_t bits = kMaterialWords.chunks[w]; bits; bits &= bits - 1) {
      const u32 c = w * 64 + u32(std::countr_zero(bits));
      k.part[c] = MaterialPart(device, c);
      k.state ^= k.part[c];
    }
  }
  k.valid = true;
}
void UpdateMaterialKey(const u8 *device, const uint64_t changed[2]) {
  MaterialKey &k = g_material_key;
  for (u32 w = 0; w < 2; ++w) {
    for (uint64_t bits = changed[w] & kMaterialWords.chunks[w]; bits; bits &= bits - 1) {
      const u32 c = w * 64 + u32(std::countr_zero(bits));
      const uint64_t part = MaterialPart(device, c);
      k.state ^= k.part[c] ^ part;
      k.part[c] = part;
    }
  }
}
// The census: at each material change, whether 2-way pools of 64, 128 and 256 entries (least recently met way out)
// would hold the new material. One writer (the render thread); the 10 s line reads its counters.
struct MaterialCensus {
  uint64_t keys[3][256][2] = {};
  uint64_t stamp[3][256][2] = {};
  uint64_t tick = 0;
  uint64_t last = 0;
  std::atomic<uint64_t> deltas{0}, changes{0}, hits[3] = {};
};
MaterialCensus g_material_census;
void MaterialCensusNote(uint64_t key) {
  MaterialCensus &c = g_material_census;
  c.deltas.store(c.deltas.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  if (key == c.last)
    return;
  c.last = key;
  c.changes.store(c.changes.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  ++c.tick;
  static constexpr u32 kSets[3] = {32, 64, 128};
  for (u32 p = 0; p < 3; ++p) {
    const u32 set = u32((key * 0x9E3779B97F4A7C15ull) >> 40) & (kSets[p] - 1);
    uint64_t *k = c.keys[p][set], *s = c.stamp[p][set];
    if (k[0] == key || k[1] == key) {
      s[k[0] == key ? 0 : 1] = c.tick;
      c.hits[p].store(c.hits[p].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    } else {
      const u32 way = s[0] <= s[1] ? 0 : 1;
      k[way] = key;
      s[way] = c.tick;
    }
  }
}
// pgr4-nx (2026-12-07, renut_material_classes; the user's 16.5 ms goal): which device fields keep a material from being
// met again. The material key split by field (each material word in the field of its lowest DrawField bit): a key a
// field, kept a delta at a time as the material key is, and variants of the whole (the whole; the whole but one field;
// the whole but both texture fields; the shaders and declaration alone). At each change of a variant's key, a table of
// the keys met this frame and the frame before (a frame: from one Rebase to the next) says whether it was met again
// there. A field whose leaving out lifts the rate is what makes materials new frame to frame. Diagnostics, off.
// Run sp1 (Ryujinx): with every field no material came back a frame later, and without the bools field 23-28 % did:
// the bools field in its three parts here (classes 18-20: the bool constants, the integer constants, the clip planes),
// and the variants leave one field out of the key without the clip planes.
constexpr u32 kClassFields = 21;
constexpr u32 kClassBoolsB = 1u << 18, kClassInts = 1u << 19, kClassClip = 1u << 20;
constexpr u32 ClassOfOffset(u32 at) {
  const u32 f = FieldOfOffset(at) & kMaterialFields;
  if (!f)
    return kClassFields;
  if (f & kFieldBools)
    return at < 0x27A0 ? 18u : at < 0x2820 ? 19u : 20u;  // d3d::Device: B +0x2780, I +0x27A0, m_ClipPlanes +0x2820
  return u32(std::countr_zero(f));
}
struct MaterialClassWords {
  uint16_t words[kDeltaChunks][kClassFields] = {};
};
constexpr MaterialClassWords MakeMaterialClassWords() {
  MaterialClassWords t{};
  for (u32 c = 0; c < kDeltaChunks; ++c) {
    const u32 at = DeltaChunkOffset(c), words = DeltaChunkSize(c) / 4;
    for (u32 w = 0; w < words; ++w) {
      const u32 k = ClassOfOffset(at + 4 * w);
      if (k < kClassFields)
        t.words[c][k] |= uint16_t(1u << w);
    }
  }
  return t;
}
constexpr MaterialClassWords kMaterialClassWords = MakeMaterialClassWords();
constexpr u32 kClassAll = (kMaterialFields & ~kFieldBools) | kClassBoolsB | kClassInts | kClassClip;
constexpr u32 kClassBase = kClassAll & ~kClassClip;
constexpr u32 kClassVariants[] = {
    kClassAll,
    kClassBase,
    kClassAll & ~kClassInts,
    kClassAll & ~kClassBoolsB,
    kClassBase & ~kFieldFetch,
    kClassBase & ~kClassInts,
    kClassBase & ~kClassBoolsB,
    kClassBase & ~kFieldDest,
    kClassBase & ~kFieldViewPackets,
    kClassBase & ~kFieldMisc,
    kClassBase & ~kField29C0,
    kClassBase & ~kFieldPrivate,
    kClassBase & ~kFieldDecl,
    kClassBase & ~kFieldTail,
    kClassBase & ~kFieldTargets,
    kClassBase & ~kFieldTexWords,
    kClassBase & ~kFieldScissor,
    kClassBase & ~kFieldShaders,
    kClassBase & ~kFieldPredication,
    kClassBase & ~(kFieldFetch | kFieldTexWords),
    kClassBase & ~(kFieldFetch | kFieldTexWords | kClassInts),
    kClassBase & ~(kFieldFetch | kFieldTexWords | kFieldTargets),
    kFieldShaders | kFieldDecl,
};
constexpr const char *kClassVariantNames[] = {
    "all", "-clip", "-ints", "-boolsB", "-clip-fetch", "-clip-ints", "-clip-boolsB", "-clip-dest", "-clip-viewpk",
    "-clip-misc", "-clip-29C0", "-clip-private", "-clip-decl", "-clip-tail", "-clip-targets", "-clip-texwords",
    "-clip-scissor", "-clip-shaders", "-clip-predication", "-clip-textures", "-clip-textures-ints",
    "-clip-textures-targets", "shaders+decl only",
};
constexpr u32 kClassVariantCount = sizeof(kClassVariants) / sizeof(kClassVariants[0]);
static_assert(sizeof(kClassVariantNames) / sizeof(kClassVariantNames[0]) == kClassVariantCount);
// e12 (the console, v1): without the targets 13.7 % came back from the frame before (targets that alternate frame to
// frame?): a key met up to three frames back, by age.
constexpr u32 kClassTable = 8192, kClassProbe = 16, kClassAges = 4;
struct MaterialClasses {
  uint64_t part[kDeltaChunks][kClassFields] = {};
  uint64_t field_key[kClassFields] = {};
  bool valid = false;
  u32 frame = 2;
  uint64_t last[kClassVariantCount] = {};
  struct Entry {
    uint64_t key;
    u32 frame;
  };
  Entry table[kClassVariantCount][kClassTable] = {};
  // The 10 s line's (one writer, the render thread; plain loads and stores).
  std::atomic<uint64_t> changes[kClassVariantCount] = {}, met[kClassVariantCount][kClassAges] = {}, frames{0};
};
MaterialClasses *g_material_classes = nullptr;
REXCVAR_DEFINE_BOOL(renut_material_classes, false, "Renut/Diagnostics",
                    "Renut's renderer: a 10 s census of which device fields keep a material from being met again "
                    "(the material key split by field; at each change of the whole key, of the key without one field, "
                    "and of the shaders' alone: whether it was met this frame or the frame before). Diagnostics")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool MaterialClassesOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_material_classes)); });
  return on;
}
inline uint64_t MaterialClassPart(const u8 *chunk, u32 c, u32 f, u16 words) {
  alignas(16) u8 kept[kDeltaUnitBytes] = {};
  for (u32 m = words; m; m &= m - 1) {
    const u32 w = u32(std::countr_zero(m));
    std::memcpy(kept + 4 * w, chunk + 4 * w, 4);
  }
  uint64_t h = banjo::renut_gpu::ContentHash64(kept, kDeltaUnitBytes) ^
               (uint64_t(c * kClassFields + f + 1) * 0x9E3779B97F4A7C15ull);
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  h *= 0xC4CEB9FE1A85EC53ull;
  h ^= h >> 33;
  return h;
}
void MaterialClassChunk(MaterialClasses &m, const u8 *device, u32 c) {
  const u8 *chunk = device + DeltaChunkOffset(c);
  for (u32 f = 0; f < kClassFields; ++f) {
    const u16 words = kMaterialClassWords.words[c][f];
    if (!words)
      continue;
    const uint64_t part = MaterialClassPart(chunk, c, f, words);
    m.field_key[f] ^= m.part[c][f] ^ part;
    m.part[c][f] = part;
  }
}
// After the device copy took a delta (changed: its chunks; null: every chunk, a Rebase, which also starts a frame).
void MaterialClassesNote(const u8 *device, const uint64_t *changed) {
  if (!g_material_classes)
    g_material_classes = new MaterialClasses();
  MaterialClasses &m = *g_material_classes;
  if (!changed || !m.valid) {
    std::memset(m.part, 0, sizeof(m.part));
    std::memset(m.field_key, 0, sizeof(m.field_key));
    for (u32 c = 0; c < kDeltaChunks; ++c)
      MaterialClassChunk(m, device, c);
    m.valid = true;
  } else {
    for (u32 w = 0; w < 2; ++w)
      for (uint64_t bits = changed[w]; bits; bits &= bits - 1)
        MaterialClassChunk(m, device, w * 64 + u32(std::countr_zero(bits)));
  }
  if (!changed) {
    ++m.frame;
    m.frames.store(m.frames.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }
  for (u32 v = 0; v < kClassVariantCount; ++v) {
    uint64_t key = 0;
    for (u32 f = 0; f < kClassFields; ++f)
      if (kClassVariants[v] & (1u << f))
        key ^= m.field_key[f];
    constexpr u32 kPoolVariant = 14;  // "-clip-targets": a per-material pool's key
    static_assert(kClassVariants[kPoolVariant] == (kClassBase & ~kFieldTargets));
    if (v == kPoolVariant)
      g_chain_hint.census_material_changed = g_chain_hint.census_material_met = false;
    if (key == m.last[v])
      continue;
    m.last[v] = key;
    if (v == kPoolVariant)
      g_chain_hint.census_material_changed = true;
    m.changes[v].store(m.changes[v].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    MaterialClasses::Entry *t = m.table[v];
    const u32 home = u32((key * 0x9E3779B97F4A7C15ull) >> 52) & (kClassTable - 1);
    MaterialClasses::Entry *free_slot = nullptr, *hit = nullptr;
    for (u32 p = 0; p < kClassProbe; ++p) {
      MaterialClasses::Entry &e = t[(home + p) & (kClassTable - 1)];
      const bool live = e.frame + (kClassAges - 1) >= m.frame;
      if (live && e.key == key) {
        hit = &e;
        break;
      }
      if (!live && !free_slot)
        free_slot = &e;
    }
    if (hit) {
      if (v == kPoolVariant)
        g_chain_hint.census_material_met = true;
      auto &count = m.met[v][std::min<u32>(m.frame - hit->frame, kClassAges - 1)];
      count.store(count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
      hit->frame = m.frame;
    } else {
      MaterialClasses::Entry &e = free_slot ? *free_slot : t[home];
      e.key = key;
      e.frame = m.frame;
    }
  }
}
std::string MaterialClassesReport() {
  if (!g_material_classes)
    return {};
  MaterialClasses &m = *g_material_classes;
  const uint64_t frames = m.frames.exchange(0, std::memory_order_relaxed);
  std::string line = fmt::format("; material classes (renut_material_classes), {} frames, changes a frame and met again "
                                 "this frame / 1 / 2 / 3 frames before:", frames);
  for (u32 v = 0; v < kClassVariantCount; ++v) {
    const uint64_t changes = m.changes[v].exchange(0, std::memory_order_relaxed);
    uint64_t met[kClassAges];
    for (u32 a = 0; a < kClassAges; ++a)
      met[a] = m.met[v][a].exchange(0, std::memory_order_relaxed);
    const double pct = changes ? 100.0 / double(changes) : 0.0;
    line += fmt::format(" {} {:.0f} {:.1f}/{:.1f}/{:.1f}/{:.1f} %;", kClassVariantNames[v],
                        frames ? double(changes) / double(frames) : 0.0, double(met[0]) * pct, double(met[1]) * pct,
                        double(met[2]) * pct, double(met[3]) * pct);
  }
  return line;
}

std::string MaterialCensusReport() {
  MaterialCensus &c = g_material_census;
  const std::string classes = MaterialClassesOn() ? MaterialClassesReport() : std::string();  // pgr4-nx (2026-12-07)
  const uint64_t deltas = c.deltas.exchange(0, std::memory_order_relaxed);
  if (!deltas)
    return classes;
  const uint64_t changes = c.changes.exchange(0, std::memory_order_relaxed);
  uint64_t hits[3];
  for (u32 p = 0; p < 3; ++p)
    hits[p] = c.hits[p].exchange(0, std::memory_order_relaxed);
  const auto pct = [](uint64_t a, uint64_t b) { return b ? 100.0 * double(a) / double(b) : 0.0; };
  return fmt::format("; material census (renut_material_census): {} deltas, the material changed at {} ({:.1f} %); met "
                     "again in a pool of 64 {:.1f} %, 128 {:.1f} %, 256 {:.1f} %",
                     deltas, changes, pct(changes, deltas), pct(hits[0], changes), pct(hits[1], changes),
                     pct(hits[2], changes)) +
         classes;
}

// The key a draw's packet is found by: the state's with what of the call the answers read (the primitive, indexed or
// not, tessellation), as command_buffers.cpp's PacketKeyOf. Never 0.
inline uint64_t ImmediatePacketKeyOf(uint64_t state, const DrawCall &call) {
  const uint64_t k = state ^ ((uint64_t(call.primitive) | uint64_t(call.indexed) << 8 |
                               uint64_t(call.tessellation) << 9) * 0xD6E8FEB86659FD93ull);
  return k ? k : 1;
}

// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_snapshot_deltas_narrow): the device bytes the render thread never reads from a draw's
// device (DrawStateLocked and what it calls: the accessors of render/draw.cpp, textures.cpp, surfaces.cpp, the pipeline
// key): before the fetch constants (the dirty masks, ring pointers and Set/Get*State call tables, which a recorded
// command buffer's replay leaves zero too), and the private words 11008-12223 (the creation thread, the fences, the
// swap flags: the hooks read and write them on the live device). Their chunks are not compared; the render thread's
// device keeps them as the frame's whole copy had them.
constexpr u32 kDeltaUnreadEnd = kDeltaVertexF - 0x300;  // 0x480: the fetch constants' start
// banjo-nx (2026-10-20): N&B's private block lies 128 bytes earlier than SA2's (d3d.h: the creation thread at
// 10888, the fence tags at 10908/10928, the swap flags at 10941), and its vertex declaration at 11820 (SA2 12240).
// The render thread's last packet read is m_MiscPacket (d3d_native_state.cpp, up to 0x2A50); nothing it reads lies
// between 0x2A50 and the vertex declaration. So 10880 (0x2A80, the first chunk past m_MiscPacket) to 11776 (the
// chunk before the one holding the vertex declaration). SA2: 11008-12224.
// katamari-nx: a 64-byte chunk boundary, not a field: 11776 is still the last boundary before Beautiful Katamari's
// vertex declaration (+11812), and the words between are private ones the render thread does not read.
// Port 1099: d3d.h's kDeviceUnreadBegin / End (10880 and 11776 here).
constexpr u32 kDeltaPrivateUnreadBegin = d3d::kDeviceUnreadBegin, kDeltaPrivateUnreadEnd = d3d::kDeviceUnreadEnd;
constexpr bool DeltaChunkRead(u32 i) {
  const u32 at = DeltaChunkOffset(i);
  return !(at < kDeltaUnreadEnd || (at >= kDeltaPrivateUnreadBegin && at + 64 <= kDeltaPrivateUnreadEnd));
}
static_assert(kDeltaUnreadEnd == 0x480 && kDeltaUnreadEnd % kDeltaUnitBytes == 0);
static_assert((kDeltaPrivateUnreadBegin - kDeltaTailBegin) % kDeltaUnitBytes == 0 &&
              (kDeltaPrivateUnreadEnd - kDeltaTailBegin) % kDeltaUnitBytes == 0);
static_assert(d3d::kDeviceOffsetVertexDeclaration >= kDeltaPrivateUnreadEnd);
// The chunks compared: all, or the read ones.
struct DeltaChunkList {
  u32 count = 0;
  u8 index[128] = {};
};
constexpr DeltaChunkList MakeDeltaChunkList(bool narrow) {
  DeltaChunkList l{};
  for (u32 i = 0; i < kDeltaChunks; ++i)
    if (!narrow || DeltaChunkRead(i))
      l.index[l.count++] = u8(i);
  return l;
}
constexpr DeltaChunkList kDeltaAllChunks = MakeDeltaChunkList(false);
constexpr DeltaChunkList kDeltaReadChunks = MakeDeltaChunkList(true);
#if defined(NFSMW_MOTOR_BASE)
static_assert(kDeltaReadChunks.count == 43);  // nfsmw-nx: 12 fetch chunks and 31 of the tail's 45
#else
static_assert(kDeltaReadChunks.count == 39);  // N&B (SA2 40; bangaio-nx's XDK 20209: 40)
#endif

// bangaio-nx (2026-10-29, banjo_renut_delta_masks, A/B 81 here, 73 in bangaio-nx): a chunk list as runs of whole chunks at consecutive
// offsets, and each short chunk (the tail's last, 24 bytes in XDK 20209) as a run of its own. CaptureDelta asks
// Lines64DifferMask which chunks of a run differ (line_compare.h: one NEON reduction per four chunks and no branch per
// chunk), then visits the set bits in order: the chunks the per-chunk loop found, in its order. The narrow list is
// three runs (12, 12 and 15 chunks) and the short chunk.
struct DeltaRun {
  u8 first = 0;  // chunk index
  u8 count = 0;  // chunks (at most 32: Lines64DifferMask's)
  bool short_chunk = false;
};
struct DeltaRuns {
  u32 count = 0;
  DeltaRun run[16] = {};
};
constexpr DeltaRuns MakeDeltaRuns(const DeltaChunkList &l) {
  DeltaRuns r{};
  for (u32 k = 0; k < l.count; ++k) {
    const u32 i = l.index[k];
    const bool whole = DeltaChunkSize(i) == kDeltaUnitBytes;
    if (whole && r.count) {
      DeltaRun &last = r.run[r.count - 1];
      if (!last.short_chunk && last.count < 32 && last.first + last.count == i &&
          DeltaChunkOffset(i) == DeltaChunkOffset(last.first) + last.count * kDeltaUnitBytes) {
        ++last.count;
        continue;
      }
    }
    r.run[r.count++] = DeltaRun{u8(i), u8(1), !whole};
  }
  return r;
}
// A short chunk (fewer than 64 bytes): 8 bytes at a time, inline (memcmp with a size known only at run time was a call).
inline bool ShortChunkDiffers(const u8 *a, const u8 *b, u32 size) {
  uint64_t diff = 0;
  u32 k = 0;
  for (; k + 8 <= size; k += 8) {
    uint64_t x, y;
    std::memcpy(&x, a + k, 8);
    std::memcpy(&y, b + k, 8);
    diff |= x ^ y;
  }
  for (; k < size; ++k)
    diff |= u8(a[k] ^ b[k]);
  return diff != 0;
}
// deadpool-nx (deadpool_delta_copies): a short chunk (under 64 bytes) as fixed-size copies, the last overlapping the one
// before it, which the compiler keeps inline (a variable-size memcpy is a call).
inline void ShortChunkCopy(u8 *dst, const u8 *src, u32 size) {
  if (size >= 16) {
    u32 k = 0;
    for (; k + 16 <= size; k += 16)
      std::memcpy(dst + k, src + k, 16);
    if (k < size)
      std::memcpy(dst + size - 16, src + size - 16, 16);
    return;
  }
  if (size >= 8) {
    std::memcpy(dst, src, 8);
    std::memcpy(dst + size - 8, src + size - 8, 8);
    return;
  }
  if (size >= 4) {
    std::memcpy(dst, src, 4);
    std::memcpy(dst + size - 4, src + size - 4, 4);
    return;
  }
  for (u32 k = 0; k < size; ++k)
    dst[k] = src[k];
}
// Port 391: set once when the layout guard trips (LayoutGuardReport); read by the paths it turns off. The guard itself
// (backend/delta_layout_guard.h) is touched only under the chain's serialisation (CaptureDelta, ClearPending and
// ForgetSnapshotDeltas: g_delta.mutex while the deltas are on).
std::atomic<bool> g_layout_mismatch{false};
layout_guard::Guard g_layout_guard;
inline bool DeltaCopiesOn() {
  static std::atomic<int8_t> on_latch{0};  // port 459: latched without a guard
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(REXCVAR_GET(deadpool_delta_copies)); });
  return on && !g_layout_mismatch.load(std::memory_order_relaxed);  // port 391: off at a layout trip
}
constexpr DeltaRuns kDeltaAllRuns = MakeDeltaRuns(kDeltaAllChunks);
constexpr DeltaRuns kDeltaReadRuns = MakeDeltaRuns(kDeltaReadChunks);
// renut-ultimate: bangaio-nx asserted its XDK's layout (4 runs, the last the short chunk); the runs are made from whatever the
// chunk lists are, so only their number is bounded here.
static_assert(kDeltaReadRuns.count <= 16 && kDeltaAllRuns.count <= 16);
// Whether device byte 'at' is one the render thread reads (the verify mode compares those).
constexpr bool DeltaByteRead(u32 at) {
  return !(at < kDeltaUnreadEnd || (at >= kDeltaPrivateUnreadBegin && at < kDeltaPrivateUnreadEnd));
}

struct DeltaHeader {
  uint64_t chunks[2];  // chunk i follows: bit i % 64 of word i / 64
  uint64_t vs, ps;     // the float constant groups that follow (bit 63 - group), the vertex shader's first
};
// The most a delta holds: every chunk and every group.
constexpr size_t kDeltaMaxBytes = sizeof(DeltaHeader) + d3d::kDeviceSnapshotSize;

// Calls f(first, count) for each run of consecutive groups in an m_Pending mask (bit 63 - group).
template <typename F>
void ForEachGroupRun(uint64_t mask, F f) {
  while (mask) {
    const u32 first = u32(std::countl_zero(mask));
    const u32 count = u32(std::countl_one(mask << first));
    f(first, count);
    mask = first + count >= 64 ? 0 : mask & (~uint64_t(0) >> (first + count));
  }
}

// Whether two whole chunks differ: fixed-size loads the compiler keeps inline and vectorises.
bool DeltaChunkDiffers(const u8 *a, const u8 *b) {
  uint64_t diff = 0;
  for (u32 k = 0; k < kDeltaUnitBytes; k += 8) {
    uint64_t x, y;
    std::memcpy(&x, a + k, 8);
    std::memcpy(&y, b + k, 8);
    diff |= x ^ y;
  }
  return diff != 0;
}

// The game threads' side of the chain.
constexpr u32 kNoUsualDevice = ~0u;  // port 1412: DeltaChain::usual_va with no device (never one's address)
// Port 1637 (host code round 2, 2026-12-27): the chain's lock and the groups that follow, on the line of the draw stream's place: a usual draw
// reads the four of them and nothing else of the chain's first line, so that line is not touched by it any more.
struct ChainWords {
  ChainMutex mutex{0};      // the chain's draws are made and queued in one order
  uint64_t vs = 0, ps = 0;  // groups whole captures consumed since the chain's last draw: they follow
};
DrawStreamWith<ChainWords> g_draw_stream;  // written under the chain's lock (port 1630, below)
#if defined(__SWITCH__)
static_assert(sizeof(ChainWords) == 32 && sizeof(HeldWords) == 32);  // (what the ring's line has free)
static_assert(sizeof(g_draw_stream) == 192);  // (port 1639: the writer's words are one line)
#endif
struct DeltaChain {
  static constexpr ChainMutex &mutex = g_draw_stream.owner.mutex;
  // The device it follows; none: the next draw rebases. banjo-nx (2026-10-26): atomic so ForgetSnapshotDeltas can
  // tell without the lock that a recorded op's device is not the chain's; written under the lock only.
  std::atomic<const d3d::Device *> device{nullptr};
  static constexpr uint64_t &vs = g_draw_stream.owner.vs, &ps = g_draw_stream.owner.ps;
  // pgr4-nx (2026-12-10, renut_marks_learn): the chunks compared at every marked delta though nothing marked them, and
  // whether a missed one joins them (the key's answer), both set at the rebase: on this line, which every delta reads
  // anyway (e144's MarksLearnOn static guard was 0.45 % of the main game thread, on a line of its own).
  uint64_t learned = 0;
  bool learn = false;
  // pgr4-nx (2026-12-10, A/B 593): the chain's deltas from the marks (MarkedDelta), decided at its rebase and kept until
  // the next: a chain begun with every chunk compared keeps no shadow of the constant groups (the marked path's #5
  // compares them with it), so the A/B's halves change the path only where the shadow is the whole device again.
  bool marked = false;
  bool out_prefetch = false;  // pgr4-nx (2026-12-10, A/B 594): MarkedDelta's N16 (decided at the rebase)
  bool guard_ready = false;   // pgr4-nx (2026-12-10): LayoutGuardInit has run (CaptureDelta's first)
  bool verify = false;        // pgr4-nx (2026-12-10): DeltasVerifyOn (latched: init-only), set at the rebase
  bool blind = false;            // pgr4-nx (2026-12-10, A/B 596): MarkedDelta's #45, set at the rebase
  bool groups_compared = true;   // pgr4-nx (2026-12-10, A/B 597): MarkedDelta's #5, set at the rebase
  bool fallback_groups = false;  // port 759: the same in the compare without marks, set at the rebase
  bool kick_notes = false;       // pgr4-nx (2026-12-10): SasrtKickNotesOn (latched: init-only), set at the rebase
  bool next_delta_prefetch = false;  // pgr4-nx (2026-12-10, A/B 601): QueueDraw's end, set at the rebase
  // renut-ultimate (2026-12-18, Katamari's draw thread): switches each draw read from lines of their own, here on the
  // chain's first line (which every draw reads for its lock), set once a frame by RefreshDrawHot. Each 1: its fast form.
  std::atomic<int8_t> skip_unmarked{0};  // A/B 710: no unmarked groups configured (MarkUnmarkedGroups only returns)
  std::atomic<int8_t> staging{-1};       // A/B 711: StagingOn's answer (-1: ask it)
  std::atomic<int8_t> skip_guard{0};     // A/B 712: the layout guard retired (Restart clears it)
  std::atomic<int8_t> skip_twin{0};      // A/B 713: tile twins off (TakeTwinCapture only returns)
  std::atomic<int8_t> deltas_on{-1};     // A/B 715: DeltasOn's answer (-1: ask it)
  std::atomic<int8_t> ready_inline{0};   // A/B 716: QueueDraw looks at the waiting callbacks' count itself
  // Port 1412 (host code round, 2026-12-27): the chain's second line, all a usual draw reads or counts of the chain
  // besides its lock, its device and its groups: the 10 s report's counts, the shadow's place (it had a line of its
  // own), and the usual way's word. 'usual_va' is the device whose draws need none of the switches above looked at: set
  // at the rebase when every one of them has the value the defaults give it (KeepUsualWay), for the frame at most, and
  // taken back wherever one of them changes (DropUsualWay). Written under the chain's lock (and by the Swap's
  // RefreshDrawHot); a draw looks at it before the lock and again under it.
  // Port 1633 (host code round 2, 2026-12-27): a draw by the stream (port 1630) counts two things, not six: itself, and its sizes in one
  // word: from the low half on its bytes, from the high half on those before its constant groups, both in units of 32 (every
  // part of a delta is a multiple). The 10 s report works the four figures out of them (TakeStreamSizes).
  // Port 1811: without a render thread there is no stream: the word is the constant groups (both stages' in one mask) that g_delta_device has
  // and the shadow has not (with any, 'stale' is not 0): StaleGroups. (Port 1814: a union with an aligned member is as long as its alignment:
  // it had put everything below on another line than this word, in both modes. All of it lies on one: OneDrawLine.)
  alignas(64) uint64_t stream_sizes = 0;
  [[gnu::always_inline]] uint64_t &StaleGroups() { return stream_sizes; }
  u32 stream_draws = 0;         // (never set back: the report keeps what it has told)
  u32 check_at = 0;             // the count at which the sparse check of the marks is due
  // Port 1633: the chunks whose last bytes sent are not in the shadow but noted there ('sent': where in the stream they lie). Whoever
  // reads or rewrites the shadow fetches them first (SettleShadow), and so does whoever lets the stream go on over its older bytes.
  uint64_t stale = 0;
  u8 *shadow = shadow_storage;  // (see shadow_storage)
  uint64_t always = 0;          // the touch bits every usual delta compares (KeepAlwaysBits)
  // Port 1419: 'usual_va' again, for the draws whose hook has nothing to look at either (QueuePlainDraw): none while the
  // game keeps vertex declarations of its own, copies indices at the draw, or is shutting down (NoPlainDraws).
  // Port 1633: with the slot of the device's waiting vertices in the high half (PlainWord): one load gives both, always a pair.
  std::atomic<uint64_t> plain{kNoUsualDevice};
  std::atomic<u32> usual_va{kNoUsualDevice};
  u32 own_word = 0;             // the declaration word (guest order) that KeepAlwaysBits still waits for
  // What keeps a draw out of QueuePlainDraw's own way, read as one word (PlainLooks), set at the rebase.
  bool guard_look = false;      // the layout guard has not retired: a look at each usual draw
  bool stream_verify = false;   // port 1630: renut_draw_stream_verify
  bool shadow_copied = false;   // port 1633: A/B 1133's off half (the shadow written at every draw)
  bool direct_verify = false;   // port 1800: renut_direct_verify, with 'direct'
  // Port 1638: a Begin*Vertices draw may join the one that waits by the marks (JoinByMarks), set at the rebase. Port 1891: kJoinMarks and kJoinKept
  std::atomic<u8> joins{0};
  bool direct = false;          // port 1800: no render thread: 'stale' names what g_delta_device has and the shadow has not
  // Port 1800, 1811: 'plain' without a render thread: whether the draws of 'usual_va' have nothing to look at in their hook either.
  std::atomic<bool> direct_plain{false};
  bool holds = false;           // port 1815: 'direct', and the draws are held as records (HeldMarksOn): g_delta_device has them once those are run
  alignas(64) uint64_t deltas = 0;  // these four: the 10 s report's, with 'rebases' (port 1633: a line of their own, the pool's draws')
  uint64_t bytes = 0, chunks = 0, groups = 0;
  uint64_t rebases = 0;
  // Port 1568, the 10 s report's: the rebases that kept the usual way, the marked deltas that went the general one, and
  // what the last rebase without it was missing (bit i: kUsualNames[i]).
  uint64_t usual_kept = 0, general = 0, usual_missing = 0;
  uint64_t setters_kept = 0;  // port 1569: the same of the setters' short way (SetterHot::plain)
  u32 setters_missing = 0;
  uint64_t whole = 0;  // banjo-nx (from sa2-nx): whole captures outside the chain (Begin*Vertices draws), under the lock too
  uint64_t narrowed = 0, narrowed_bytes = 0;  // blur-nx (2026-11-13, #13): of those, narrowed, and the bytes they copied
  uint64_t narrowed_prefix_bytes = 0;         // ... what #13's prefixes alone would have copied (#53 / #54's census)
  // blur-nx (2026-11-13, #51, banjo_renut_deferred_chain): the device whose Begin*Vertices delta of the chain waits for
  // its vertices (0: none). While one waits, a draw of any other device is a whole capture outside the chain: queued
  // before that delta, it would have been applied ahead of it on the render thread (N&B's hangs with the chain on and
  // two devices drawing from two threads), so the chain's order stays its queue order however many devices draw.
  // 'cross': the draws made whole that way (the 10 s report's).
  u32 deferred_device = 0;
  uint64_t cross = 0;
  uint64_t direct_later = 0;  // port 1800, the 10 s report's (the draws themselves: 'stream_draws')
  uint64_t held_from = 0;     // port 1815: where in the stream the records of 'holds' begin that the report has not counted
  u32 stream_told = 0, stream_shorts = 0;  // port 1633: 'stream_draws' at the last report; the short chunks sent since
  alignas(64) u32 sent[64] = {};           // port 1633: for each touch bit in 'stale' the place of its last bytes (DrawStream::Written)
  // The device at its last draw (the chunks). ssasr-nx (2026-11-27, batch 5 H32): a pointer into a buffer 16 KB
  // longer, placed at each rebase (PlaceDeltaShadow) so that its line of each offset falls in another L1 set than the
  // device's own (the A57's L1 data cache: 32 KB, two ways of 16 KB): the compare loads both lines of an offset.
  alignas(64) u8 shadow_storage[d3d::kDeviceSnapshotSize + 16384];
  // bangaio-nx (2026-10-29, banjo_renut_small_captures): each delta is written here, then copied into its capture at its
  // size. The same lines every draw: they stay in the game thread's cache.
  alignas(64) u8 scratch[kDeltaMaxBytes];
};
DeltaChain g_delta;
// Port 1814: what a usual draw reads and counts of the chain, 'stream_sizes' to 'direct_plain', is on one line.
constexpr bool OneDrawLine() {
#if defined(__GNUC__)
  return __builtin_offsetof(DeltaChain, stream_sizes) % 64 == 0 &&
         __builtin_offsetof(DeltaChain, holds) / 64 == __builtin_offsetof(DeltaChain, stream_sizes) / 64;
#else
  return true;
#endif
}
static_assert(OneDrawLine());
// Port 1891 (2026-12-28, DeltaChain::joins): the usual way holds and the joins' keys are on: the marks of the drawing device (SetterHot::dev_va) say
// what has changed since an image of it. And: they go on saying so behind the Swap (renut_join_marks_kept).
constexpr u8 kJoinMarks = 1, kJoinKept = 2;
// Port 1412: the draws look at every switch again, until the chain's next rebase.
inline void DropUsualDraws() {  // (port 1891: the plain draws' part alone: a frame's end)
  g_delta.usual_va.store(kNoUsualDevice, std::memory_order_relaxed);
  g_delta.plain.store(kNoUsualDevice, std::memory_order_relaxed);
  g_delta.direct_plain.store(false, std::memory_order_relaxed);  // port 1800
}
inline void DropUsualWay() {
  DropUsualDraws();
  g_delta.joins.store(0, std::memory_order_relaxed);
}
// Port 1633: DeltaChain::plain for a device; and the four looks behind 'guard_look' at once (0: none asks for the other way).
constexpr uint64_t PlainWord(u32 device_va, u32 waiting_slot) { return device_va | uint64_t(waiting_slot) << 32; }
[[gnu::always_inline]] inline u32 PlainLooks(const DeltaChain &c) {
  u32 word;
  static_assert(offsetof(DeltaChain, direct_verify) == offsetof(DeltaChain, guard_look) + 3 && sizeof(bool) == 1);
  std::memcpy(&word, &c.guard_look, sizeof(word));
  return word;
}
// Port 1871: all of a held plain draw's looks at that line in one load: 'holds' and 'direct_plain' set, none of PlainLooks.
[[gnu::always_inline]] inline bool HeldLooks(const DeltaChain &c) {
  static_assert(offsetof(DeltaChain, guard_look) % 8 == 0 && offsetof(DeltaChain, direct_plain) == offsetof(DeltaChain, guard_look) + 6 &&
                offsetof(DeltaChain, holds) == offsetof(DeltaChain, guard_look) + 7 && sizeof(c.direct_plain) == 1);
#if defined(__GNUC__) || defined(__clang__)
  typedef uint64_t __attribute__((may_alias)) Eight;
  return (*reinterpret_cast<const volatile Eight *>(&c.guard_look) & 0xFFFF0000'FFFFFFFFull) == 0x01010000'00000000ull;
#else
  return c.holds && LoadWord(c.direct_plain) && !PlainLooks(c);
#endif
}
std::atomic<bool> g_no_plain_draws{false};  // port 1419: NoPlainDraws
[[gnu::always_inline]] inline bool RecordsNow(const u8 *bytes) {  // (IsRecordingCommandBuffer, the device's bytes from the setters' line)
  u32 word;
  std::memcpy(&word, bytes + d3d::kDeviceOffsetCommandBuffer, 4);
  return d3d::kDeviceOffsetCommandBuffer != 0 && word != 0;
}
// Port 1800 (render_thread.cpp has renut_direct itself)
REXCVAR_DEFINE_BOOL(renut_direct_verify, false, "Renut/Diagnostics",
                    "With renut_direct: after each draw's one pass the renderer's copy of the device is compared with the device, and the "
                    "chunks and fields it named with those that differ from the draw's before. A difference is counted and logged. Off by "
                    "default: a check")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1831 (render/ask_ahead.h)
REXCVAR_DEFINE_BOOL(renut_direct_ask_ahead, true, "Renut",
                    "With renut_direct: the setters that bring another shader, vertex declaration, texture or index buffer ask for the memory "
                    "the next draw looks them up in, and a draw for its mesh object before it starts (the render thread's look at the next "
                    "draw in its ring does that otherwise). Prefetches only. In-run A/B 1260")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool DirectVerifyOn() {
  static std::atomic<int8_t> on_slot{0};
  return ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_direct_verify)); });
}
bool DirectAskAheadOn() {
  static std::atomic<int8_t> on_slot{0};
  return ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_direct_ask_ahead)); });
}
std::atomic<uint64_t> g_direct_checked{0}, g_direct_differ{0};
// Port 1815 (2026-12-27)
REXCVAR_DEFINE_BOOL(renut_direct_held_marks, true, "Renut",
                    "With renut_direct and renut_direct_batch: a held draw's record has what the game's calls have marked as it is, and only the "
                    "renderer's copy of the device is compared with it, when the draw is made. The drawing side keeps no copy of its own then, and a "
                    "frame's first draw is made from the device. The same draws. In-run A/B 1230. false: the records a render thread gets")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// A capture (seldom: a target on the guest's stack, a tessellated draw) needs the drawing side's copy, for which all that is held has to be run first
// and the copy fetched. A game with many of those among its held draws goes the other way for a while: more than kHeldSettlesMost in a frame.
constexpr u32 kHeldSettlesMost = 8, kHeldRestFrames = 600;
u32 g_held_settles = 0, g_held_rest = 0;  // under the chain's lock: this frame's, and the frames for which the other way is taken
uint64_t g_held_settled = 0;              // the 10 s report's
// The chain has no device: its next draw rebases. Under the chain's lock.
inline void ForgetChainDevice() {
  DropUsualWay();
  g_delta.device.store(nullptr, std::memory_order_relaxed);
}

// Port 1630 (host code round 2, 2026-12-27; draw_stream.h): a usual draw as a record of the stream: its call, its bind and,
// behind them, its delta (DeltaHeader, the chunks, the groups), byte for byte what a pooled capture's 'state' holds.
// Port 1632: and behind the delta, each on a line's start, the vertices and indices a Draw*UP draw brings (call.up_vertices and
// up_indices are their addresses in the record).
REXCVAR_DEFINE_BOOL(renut_draw_stream, true, "Renut",
                    "Port 1630: the usual draws go from the drawing thread to the render thread in one ring of bytes, one behind "
                    "the other, not in captures from a pool with a buffer each. The same draws in the same order. In-run A/B 1130. "
                    "false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_draw_stream_kb, 2048, "Renut",
                     "With renut_draw_stream: the ring's size in KB (a power of two; about 0.5 KB a draw that waits for the render "
                     "thread). A draw that finds it full takes a capture from the pool as before")
    .range(128, 65536)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_draw_stream_verify, false, "Renut/Diagnostics",
                    "With renut_draw_stream: each record carries a hash of its bytes, looked at by the render thread before it "
                    "reads the record and again after the draw; a difference is counted and logged. Off by default: a check")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1817 (2026-12-27, renut_direct; draw_stream.h): with no render thread the held draws' records are read a row at a time, by the thread that
// writes them. Behind a row each ring goes on at its first byte. In-run A/B 1231. Exact: a new lap only where every record has been read.
REXCVAR_DEFINE_BOOL(renut_direct_ring_rows, true, "Renut",
                    "Port 1817, with renut_direct and renut_direct_batch: the rings that hold the records of draws, Begin*Vertices images, clears and "
                    "resolves begin at their start again behind every row that has been run, so that the records stay in a few KB which the caches "
                    "have. Exact. In-run A/B 1231. false: a new lap about every 110 KB (the images: 50 KB and more), as with a render thread")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1870 (host code round, 2026-12-28; draw_stream.h, StreamReadyWhen::kNone): "dc zva" of 1 KB in front of each held draw's record and of each
// line of an image spared the trip to memory of a line that another core or nobody had. Rows that begin at the ring's start again have the lines of
// the row before, in this core's caches and its own: there it was sixteen store slots' work a line's worth ahead of the stores themselves, and the
// loads behind the loop waited for it (24 of a level's 168 samples in QueuePlainHeld). Exact: the bytes of a record are all written, whatever was there.
REXCVAR_DEFINE_BOOL(renut_direct_warm_rows, true, "Renut",
                    "Port 1870, with renut_direct_ring_rows: the lines of a held draw's record and of a Begin*Vertices image are written as they are, "
                    "not zeroed ahead first: they are this core's from the row before. Exact. In-run A/B 1280. false: zeroed ahead, as with a render thread")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1872 (host code round, 2026-12-28): with nothing made ready ahead (port 1870) a held draw's lines are asked for at the two places that use them: for
// writing as its record begins (draw_stream.h AskLines), and the record's bytes behind the first half KB, which the draw before asks for
// (render_thread.cpp AskHeld), as it is run. Hints: no value depends on them.
REXCVAR_DEFINE_BOOL(renut_direct_held_lines, true, "Renut",
                    "Port 1872, with renut_direct_warm_rows: the lines of a held draw's record are asked for where the record is begun and where it is "
                    "run, before they are used. Exact. In-run A/B 1282. false: each line when its first byte is written or read")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool HeldLinesOn() {
  static const bool on = REXCVAR_GET(renut_direct_held_lines);
  return on && banjo::renut_gpu::g_ab_off_plain != 1282;
}
// Port 1874 (host code round, 2026-12-28): see CopyImageAsked.
REXCVAR_DEFINE_BOOL(renut_direct_image_lines, true, "Renut",
                    "Port 1874, with renut_direct_warm_rows: a Begin*Vertices draw's image is copied with the lines to come, the device's and the "
                    "image's own, asked for four ahead. Exact. In-run A/B 1283. false: each line when it is read or written")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool ImageLinesOn() {
  static const bool on = REXCVAR_GET(renut_direct_image_lines);
  return on && banjo::renut_gpu::g_ab_off_plain != 1283;
}
// tabletennis-nx (2026-12-29): see QueueBeginHeld.
REXCVAR_DEFINE_BOOL(tt_begin_held, true, "Tabletennis",
                    "With renut_direct and held draws: a Begin*Vertices draw is written down as the other draws are, by what the game's calls have "
                    "marked as changed, not with a copy of the whole device. The same draws in the same order. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(tt_begin_held_verify, false, "Tabletennis",
                    "With tt_begin_held: the whole device is kept at each such Begin and compared when the draw is made, and when another draw "
                    "joins it. A difference is counted and logged (renut_direct_verify's line). Off by default: a check")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool BeginHeldVerifyOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(tt_begin_held_verify)); });
}
struct {  // the 10 s report's, under the chain's lock
  u32 draws = 0, joined = 0;
  uint64_t bytes = 0;
} g_begun_told;  // (QueueBeginHeld)
std::atomic<bool> g_ring_rows{false};  // this frame's (KeepDrawStream, under the chain's lock; read by whoever runs a row)
bool RingRowsOn() {
  static const bool on = REXCVAR_GET(renut_direct_ring_rows);
  return on && render_thread::DirectOn() && render_thread::HoldsDraws() && banjo::renut_gpu::g_ab_off_plain != 1231;
}
bool WarmRowsOn() {  // (with RingRowsOn)
  static const bool on = REXCVAR_GET(renut_direct_warm_rows);
  return on && banjo::renut_gpu::g_ab_off_plain != 1280;
}
bool HeldMarksOn() {
  static const bool on = REXCVAR_GET(renut_direct_held_marks) && REXCVAR_GET(renut_draw_stream);
  return on && !g_held_rest && g_held_settles <= kHeldSettlesMost && banjo::renut_gpu::g_ab_off_plain != 1230 &&
         banjo::renut_gpu::g_ab_off_plain != 1130;
}
struct StreamDraw {
  DrawCall call;
  uint64_t end;  // the stream's position behind the record; bit 0 (kHashed) with renut_draw_stream_verify
  u32 binding;   // DrawCapture::binding
  u32 number;    // port 1633: DeltaChain::stream_draws, this one counted (DrawStream::Done)
};
static_assert(sizeof(StreamDraw) == 80 && sizeof(StreamDraw) % 16 == 0);
static_assert(sizeof(StreamDraw) + kDeltaMaxBytes + 16 <= DrawStream::kMost, "a record holds the largest delta and its hash");
// Port 1632: the most bytes of vertices and indices together that fit behind the largest delta (two starts on a line, the hash).
constexpr u32 kStreamOwnMost = u32(DrawStream::kMost - sizeof(StreamDraw) - kDeltaMaxBytes - 2 * DrawStream::kLine - 16);
static_assert(kStreamOwnMost >= 16 * 1024);
std::atomic<uint64_t> g_stream_checked{0}, g_stream_differ{0};
// The ring's item is a pooled capture's or, with this bit, a record's address: one function for both, so that a ring run of
// draws (render_thread.cpp) goes on over either.
constexpr uintptr_t kStreamTag = 1;
static_assert(alignof(DrawCapture) > kStreamTag && DrawStream::kLine > kStreamTag);
constexpr uint64_t kHashed = 1;  // (StreamDraw::end, ImageDraw::end: a position is a line's)
// Port 1815 (renut_direct_verify): a held draw's device as it was at its call, by the record's number (more than are ever held), to be looked at when the
// draw is made; the bit in StreamDraw::end says that it is there.
constexpr uint64_t kHeldVerified = 2;
constexpr u32 kHeldDevices = 1024;
std::vector<u8> g_held_devices;  // made at a frame's rebase, before its first record
inline u8 *HeldDeviceOf(u32 number) { return &g_held_devices[size_t(number % kHeldDevices) * d3d::kDeviceSnapshotSize]; }
// (renut_draw_stream_verify) A record's hash and the bytes it is of, by the record's number: as many as the ring holds records.
struct StreamHashed {
  uint64_t hash;
  u32 bytes;
};
std::vector<StreamHashed> g_stream_hashed;  // made with the ring, before its first record
[[gnu::cold, gnu::noinline]] uint64_t StreamHash(const StreamDraw &draw, u32 bytes) { return banjo::renut_gpu::ContentHash64(&draw, bytes); }

// Port 1631 (host code round 2, 2026-12-27; draw_stream.h): a Begin*Vertices draw's narrowed device image (CaptureDeferred) in a ring
// of its own, at the device's own offsets as before, not in a pooled capture's buffer. Its head lies in the bytes before the fetch
// constants, which no such image holds and no draw reads (kDeltaUnreadEnd), its vertices and indices behind the image. The image is
// made at the game's Begin, the rest of the record at the flush: one is in the making at a time (g_waiting_image, from the image to
// behind its push), so the ring's order is the pushes' order; a Begin that meets another device's takes a capture from the pool.
REXCVAR_DEFINE_BOOL(renut_image_stream, true, "Renut",
                    "Port 1631: a Begin*Vertices draw's device image and its vertices go to the render thread in one ring of bytes, "
                    "not in a pooled capture with three buffers. The same image, the same order. In-run A/B 1131. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(renut_image_stream_kb, 2048, "Renut",
                     "With renut_image_stream: the ring's size in KB (a power of two; about 13 KB a draw that waits for the render "
                     "thread, 3 KB of them touched). A draw that finds it full takes a capture from the pool as before")
    .range(128, 65536)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// The bytes of the device that every image holds (the rest: the constants its shaders read).
constexpr size_t kImageAlways = (kDeltaVertexF - kDeltaUnreadEnd) + (kDeltaPrivateUnreadBegin - kDeltaTailBegin) +
                                (d3d::kDeviceSnapshotSize - kDeltaPrivateUnreadEnd);
struct ImageDraw {
  DrawCall call;
  uint64_t end;                      // the ring's position behind the record; bit 0: 'hash' is set
  const ShaderCacheEntry *vs, *ps;   // DrawCapture::narrow_vs, narrow_ps
  uint64_t vs_groups, ps_groups;     // the constant groups the image holds (bit g: registers 4g to 4g + 3)
  uint64_t hash;                     // with renut_draw_stream_verify: of the image's read bytes and what is behind it; until the flush: kByMarks
  u32 up_bytes;                      // the bytes behind the image; port 1635: until its flush the vertices' alone, 'call' has where they are,
  u32 number;                        // and here are the indices' (then as StreamDraw::number: WaitingImage::number)
};
static_assert(sizeof(ImageDraw) <= 128 && offsetof(ImageDraw, ps) + 8 <= 128, "the two lines the ring asks for ahead");
static_assert(sizeof(ImageDraw) <= kDeltaUnreadEnd, "the head lies where no draw reads");
constexpr u32 kImageUpAt = (d3d::kDeviceSnapshotSize + 63u) & ~63u;  // where the vertices begin, the indices behind them
static_assert(kImageUpAt + 8192 <= ImageStream::kMost);
constexpr u32 kImageUpMost = u32(ImageStream::kMost) - kImageUpAt - 64;  // the most of both together (64: the indices' own start)
// Port 1635 (host code round 2, 2026-12-27): the draw whose image is in the making waits in its record, and this line says for which device:
// not in the map of waiting draws, behind a lock of its own. That lock, taken right behind the image's 2.6 KB of stores and the chain's
// unlock, had to wait until all of them were done (a load-acquire waits for the store-release before it): most of QueueDeferredDraw's time
// on the console. 'device' is 0 (none in the making), the device's address (it waits; stored with a release when the record is whole), or
// kImageQueued (whoever changed the address to this one queues it, and then stores the 0, with a release).
constexpr u32 kImageQueued = ~0u;  // (never a device's address)
// Port 1638: ImageDraw::hash of a draw that waits: the device's marks since its image are in its touch slot (TouchSlot::before), and in the low
// half how many draws have joined it by them.
constexpr uint64_t kByMarks = uint64_t(1) << 32;
constexpr uint64_t kEarlyImage = uint64_t(1) << 33;  // port 1891, for the 10 s report: and it was made before the frame's first plain draw
// Port 1637 (host code round 2, 2026-12-27): on the line of the ring's place, which the same draw reads and writes; the record that waits is the one
// begun last (ImageStream::Begun), the report's counts are half as wide, 'verify' is the ring's 'marked'.
struct WaitingImage {
  std::atomic<u32> device{0};
  u32 number = 0;  // the images queued (the queueing thread's, as 'bytes' and the ring's end)
  // Port 1636 (host code round 2, 2026-12-27): the device whose BeginVertices go from their words alone (low half) and its scratch memory, 0: none
  // (KeepBeginWay). The hook asked for the size of the scratch, its address, a step without its picture, the renderer being ready, the
  // game ending, a declaration of its own and every switch of BeginImage's, a line each; now for one word on the line of the draw itself.
  std::atomic<uint64_t> way{0};
  std::atomic<u32> scratch_bytes{0};  // the most vertices such a draw may have (stored once, before the first 'way')
  u32 bytes = 0;                      // the images' vertices' and indices' (the 10 s report's, as the two below; never set back)
  u32 constants = 0, registers = 0;   // under the chain's lock: the constants in the images, in groups; the registers up to each shader's last one
};
static_assert(sizeof(WaitingImage) == 32);
constinit ImageStreamWith<WaitingImage> g_image_stream;  // begun under the chain's lock while no image is busy, committed by the thread that queues it
constexpr WaitingImage &g_waiting_image = g_image_stream.owner;
struct {  // the 10 s report's: 'number' and 'bytes' as it last told them (port 1636: on no line that a draw reads)
  u32 number = 0, bytes = 0;
  u32 reads_made = 0;  // port 1639, under the chain's lock: how often a shader's registers were worked out (KeptReadsOf) since the last report
  u32 asked = 0;  // port 1842, the same: the images made by the general way (BeginImage<false>)
} g_images_told;
constexpr uintptr_t kImageTag = 2;  // (as kStreamTag, for an image record's address)
static_assert(alignof(DrawCapture) > kImageTag && ImageStream::kLine > (kImageTag | kStreamTag));
[[gnu::cold, gnu::noinline]] uint64_t ImageHash(const ImageDraw &draw) {
  const u8 *const image = reinterpret_cast<const u8 *>(&draw);
  const auto part = [image](u32 from, u32 to) { return banjo::renut_gpu::ContentHash64(image + from, to - from); };
  uint64_t h = part(0, offsetof(ImageDraw, hash));  // ('end' with its bit)
  h = h * 31 + part(kDeltaUnreadEnd, kDeltaVertexF);
  h = h * 31 + part(kDeltaTailBegin, kDeltaPrivateUnreadBegin);
  h = h * 31 + part(kDeltaPrivateUnreadEnd, d3d::kDeviceSnapshotSize);
  for (u32 stage = 0; stage < 2; ++stage)
    for (uint64_t left = stage ? draw.ps_groups : draw.vs_groups; left; left &= left - 1) {
      const u32 at = (stage ? kDeltaPixelF : kDeltaVertexF) + u32(std::countr_zero(left)) * kDeltaUnitBytes;
      h = h * 31 + part(at, at + kDeltaUnitBytes);
    }
  return draw.up_bytes ? h * 31 + part(kImageUpAt, kImageUpAt + draw.up_bytes) : h;
}

// The render thread's side: the device the chain's draws rebuild.
alignas(64) u8 g_delta_device[d3d::kDeviceSnapshotSize];
std::atomic<uint64_t> g_delta_verified{0}, g_delta_differ{0};

// blur-nx (2026-11-13, M-31 of docs/cpu-moonshots-50-1113.md and its audit: the census first). The devices that draw and
// the threads they draw from, since the start (at most four of each; more counted apart): banjo_renut_deferred_chain is
// off by default because one chain serves every device and N&B drew on two devices from two threads. A thread notes
// itself and a device only when its device changes, so a draw pays one thread-local compare.
std::atomic<uint64_t> g_census_devices[4]{}, g_census_threads[4]{};
std::atomic<uint32_t> g_census_more_devices{0}, g_census_more_threads{0};
void CensusNote(std::atomic<uint64_t> (&set)[4], std::atomic<uint32_t> &more, uint64_t value) {
  for (auto &slot : set) {
    uint64_t seen = slot.load(std::memory_order_relaxed);
    if (seen == value)
      return;
    if (seen == 0 && (slot.compare_exchange_strong(seen, value, std::memory_order_relaxed) || seen == value))
      return;
  }
  more.fetch_add(1, std::memory_order_relaxed);
}
// ssasr-nx (2026-11-26, batch 4 #22): the last drawer a plain global (a thread_local is a call on the Switch:
// __aarch64_read_tp, at every draw). A census: two threads drawing in turn only note more often.
u32 g_note_last_device = 0;
void NoteDrawerSlow(u32 device_va);
void NoteDrawerHot(u32 device_va);  // (A/B 714, after DrawHot)
// ssasr-nx (2026-11-27, batch 5 H17): the census's same-device test inline at the draw (a call at every draw before:
// 0.03-0.04 ms a frame), the rest out of line.
[[gnu::always_inline]] inline void NoteDrawer(u32 device_va);  // (after DrawHot: A/B 714)
void NoteDrawerSlow(u32 device_va) {
  if (::ssasr::host50::On(22)) {
    if (g_note_last_device == device_va)
      return;
    g_note_last_device = device_va;
    NoteDrawerHot(device_va);  // renut-ultimate (A/B 714): the draw line's copy
    static thread_local char tag;  // (its address: one per thread; read only when the device changes)
    CensusNote(g_census_threads, g_census_more_threads, uint64_t(reinterpret_cast<uintptr_t>(&tag)));
    CensusNote(g_census_devices, g_census_more_devices, device_va);
    return;
  }
  thread_local u32 last_device = 0;
  if (last_device == device_va)
    return;
  if (last_device == 0) {
    static thread_local char tag;  // (its address: one per thread)
    CensusNote(g_census_threads, g_census_more_threads, uint64_t(reinterpret_cast<uintptr_t>(&tag)));
  }
  last_device = device_va;
  CensusNote(g_census_devices, g_census_more_devices, device_va);
}
std::string DrawerCensus() {
  std::string devices;
  uint32_t n_devices = 0, n_threads = 0;
  for (auto &slot : g_census_devices)
    if (const uint64_t v = slot.load(std::memory_order_relaxed)) {
      devices += fmt::format("{}{:08X}", n_devices ? " " : "", uint32_t(v));
      ++n_devices;
    }
  for (auto &slot : g_census_threads)
    n_threads += slot.load(std::memory_order_relaxed) != 0;
  return fmt::format("; drawing since the start: {} devices ({}{}), {} threads{}", n_devices, devices,
                     g_census_more_devices.load(std::memory_order_relaxed) ? " and more" : "", n_threads,
                     g_census_more_threads.load(std::memory_order_relaxed) ? " and more" : "");
}
// banjo_renut_snapshot_deltas_constants: the chain as a replay of the constant uploads' tracking (draw.h,
// ReplayConstants): its id (a new one at each whole copy; the top bit keeps it apart from the command buffers'
// replays, numbered from 1) and the float constant groups written since the upload last consumed them.
// banjo_renut_chain_reuse: the number of the chain's last draw (draw.h ChainHint::seq). banjo-nx (2026-10-20): from the
// shared NextChainSeq, since the command buffers' replays give hints too: when a draw of theirs came between two of
// the chain's (the number is not this one + 1), the chain's next draw marks every chunk changed.
// ssasr-nx (2026-11-27, batch 5 N9/N10): the render thread's (DeviceForDraw and the replays write them at every delta)
// on cache lines of their own. The linker had put the dirty masks on the line of d3d_native.h's g_chain_tags_apart_slot
// and g_chain_prefetch_slot (read at every setter's mark on the game thread), and the id, count and number on the line
// of g_note_last_device (read at every draw): the console's 5B profile, 5 and 4 samples on those loads.
struct alignas(64) RenderChainState {
  uint64_t id = 0, count = 0;
  uint64_t vs_dirty = ~uint64_t(0), ps_dirty = ~uint64_t(0);
  // Port 1416 (host code round, 2026-12-27): what the chain's draws are drawn with (every constant is the rebuilt device's:
  // no running device), kept here: it was built on the stack at each of them, seven words of which only the chain's
  // number ever changes (at a rebase, SetChainId).
  alignas(64) ReplayConstants constants;
};
RenderChainState g_render_chain{
    .constants = {nullptr, ~uint64_t(0), ~uint64_t(0), &g_render_chain.vs_dirty, &g_render_chain.ps_dirty, 0}};
uint64_t &g_chain_id = g_render_chain.id, &g_chain_count = g_render_chain.count;
uint64_t &g_chain_vs_dirty = g_render_chain.vs_dirty, &g_chain_ps_dirty = g_render_chain.ps_dirty;
constexpr uint64_t &g_chain_seq = g_draw_side.chain_seq;  // port 1814
inline void SetChainId(uint64_t id) { g_chain_id = g_render_chain.constants.replay = id; }
// Port 1416: g_chain_hint as a new ChainHint is (only for the draw itself), field by field. As an assignment it was made on
// the stack in 8-byte pieces and copied from there in 16-byte ones, which wait until the pieces have left the store queue.
[[gnu::always_inline]] inline void ClearChainHint() {
  g_chain_hint.seq = 0;
  g_chain_hint.changed[0] = g_chain_hint.changed[1] = 0;
  g_chain_hint.fields = kFieldsAll;
  g_chain_hint.packet_key = 0;
  g_chain_hint.census_material_changed = g_chain_hint.census_material_met = false;
}

// ssasr-nx (2026-11-27, loads batch L107): latched without a guarded static (latched_switch.h), as bangaio-nx did for
// the others below
bool DeltasOn() {
  static std::atomic<int8_t> on{0};
  return LatchedSwitch(on, [] { return bool(REXCVAR_GET(banjo_renut_snapshot_deltas)); });
}
bool ChainConstantsOn() {
  static std::atomic<int8_t> on{0};
  // pgr4-nx (A/B 548): through the switch table (keys: fixed)
  return ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsChainConstants, [] {
    return LatchedSwitch(on, [] { return DeltasOn() && REXCVAR_GET(banjo_renut_snapshot_deltas_constants); });
  });
}
// bangaio-nx (2026-10-29, ARM): these read the latched switches (banjo_renut_tuning.h, plain loads), not function
// statics: each static's guard was a load-acquire at every draw on the game thread (the v4 console profile).
bool CaptureBatchesOn() {
  return banjo::renut_gpu::Latch().capture_batches;
}
// pgr4-nx (2026-12-10): see CapturePool::Give.
REXCVAR_DEFINE_BOOL(renut_capture_give_batch_128, true, "Renut",
                    "Renut's renderer: the render thread gives its drawn captures back to the pool 128 at a time, not "
                    "32 (a quarter of the pool lock's trips between the game thread's core and its own). In-run A/B 592")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool GiveBatchBigOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_capture_give_batch_128)); });
  return on && banjo::renut_gpu::g_ab_off_plain != 592;
}
bool SmallCapturesOn() {
  return banjo::renut_gpu::Latch().small_captures && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 82;  // 70 in bangaio-nx
}
bool NeonCompareOn() {
  return banjo::renut_gpu::Latch().neon_compare;
}
[[gnu::always_inline]] inline bool DeltasNarrowOn() {  // ssasr-nx (batch 5 H6): inline, as MarkedDeltasOn
  return banjo::renut_gpu::Latch().deltas_narrow;
}
bool DeltaMasksOn() {  // bangaio-nx (2026-10-29, A/B 81 here)
  return banjo::renut_gpu::Latch().delta_masks && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 81;  // 73 in bangaio-nx
}
bool DeltaPrefetchOn() {  // bangaio-nx (2026-10-29, v6, A/B 74)
  return banjo::renut_gpu::Latch().delta_prefetch && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 84;  // 74 in bangaio-nx
}
// banjo-nx (2026-10-20, from futari-nx): banjo_renut_deferred_chain.
bool DeferredChainOn() {
  static std::atomic<int8_t> on{0};  // ssasr-nx (loads batch L107)
  return LatchedSwitch(on, [] { return bool(REXCVAR_GET(banjo_renut_deferred_chain)); });
}
bool DeltasVerifyOn() {
  // pgr4-nx (A/B 548): through the switch table (DeviceForDraw asks twice a draw)
  return ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsDeltasVerify, [] {
    return banjo::renut_gpu::Latch().deltas_verify;  // bangaio-nx (2026-10-29): latched (with the deltas on)
  });
}

// Port 834 (pes13-nx): see pes13_renut_unmarked_vs_groups. Under g_delta.mutex (CaptureDelta's callers, and ClearPending's
// with the deltas on). One device, the last seen; another starts again with all its groups marked.
struct UnmarkedGroups {
  uint64_t vs = 0, ps = 0;
  const void *device = nullptr;
  uint64_t caught = 0;
  alignas(64) u8 seen[renut::gpu::unmarked::kSeenBytes];
};
UnmarkedGroups g_unmarked;
bool UnmarkedInitOnce() {  // renut-ultimate (A/B 710): MarkUnmarkedGroups' masks read once, as it read them
  static const bool init = [] {
    renut::gpu::unmarked::ParseMask(REXCVAR_GET(pes13_renut_unmarked_vs_groups).c_str(), g_unmarked.vs);
    renut::gpu::unmarked::ParseMask(REXCVAR_GET(pes13_renut_unmarked_ps_groups).c_str(), g_unmarked.ps);
    if (g_unmarked.vs | g_unmarked.ps)
      RGPU_INFO("[renut] unmarked float constant groups compared at each capture: vertex {:016X}, pixel {:016X} "
                "(pes13_renut_unmarked_vs_groups / _ps_groups)", g_unmarked.vs, g_unmarked.ps);
    return true;
  }();
  return init;
}
bool UnmarkedAnyLatched() { return UnmarkedInitOnce() && (g_unmarked.vs | g_unmarked.ps) != 0; }
void MarkUnmarkedGroups(d3d::Device *device) {
  (void)UnmarkedInitOnce();
  if (!(g_unmarked.vs | g_unmarked.ps)) [[likely]]
    return;
  const u8 *region = reinterpret_cast<const u8 *>(device) + kDeltaVertexF;
  if (g_unmarked.device != device) {
    g_unmarked.device = device;
    std::memcpy(g_unmarked.seen, region, sizeof(g_unmarked.seen));
    device->m_Pending[0] = u64(device->m_Pending[0]) | g_unmarked.vs;
    device->m_Pending[1] = u64(device->m_Pending[1]) | g_unmarked.ps;
    return;
  }
  for (u32 stage = 0; stage < 2; ++stage) {
    const uint64_t changed = renut::gpu::unmarked::CompareGroups(
        stage ? g_unmarked.ps : g_unmarked.vs, g_unmarked.seen + stage * renut::gpu::unmarked::kStageBytes,
        region + stage * renut::gpu::unmarked::kStageBytes);
    if (changed) {
      const uint64_t was = uint64_t(device->m_Pending[stage]);
      device->m_Pending[stage] = u64(was | changed);
      if ((changed & ~was) && g_unmarked.caught++ < 4) [[unlikely]]
        RGPU_INFO("[renut] unmarked float constant groups changed with no dirty mark: {} {:016X}, marked "
                  "(pes13_renut_unmarked_vs_groups)", stage ? "pixel" : "vertex", changed & ~was);
    }
  }
}

// The original draw calls consume the device's dirty masks as they write
// their packets; a snapshot taken after this has them clear, as the command
// buffer ops' do.
void ClearPending(d3d::Device *device, u32 device_va) {
  // banjo-nx (from sa2-nx) (banjo_renut_snapshot_deltas): the dirty constant groups a whole capture consumes go with the chain's next
  // delta (its callers hold g_delta.mutex when the deltas are on).
  if (device == g_delta.device.load(std::memory_order_relaxed)) {
    MarkUnmarkedGroups(device);  // port 834 (pes13-nx)
    g_delta.vs |= d3d::PendingVertexGroups(device);
    g_delta.ps |= d3d::PendingPixelGroups(device);
  }
  // ssasr-nx (2026-11-26, batch 4 #2, the PC verify race's 4 misses of chunk +0x4C0): the dirty tags it clears stay
  // marked in the device's slot, so the chain's next delta (MarkedDelta) still compares what they stood for: the
  // Begin*Vertices draws' whole captures (a fifth of the race's draws on the PC) came between two of the chain's.
  // ssasr-nx (2026-11-27, the thread batch F1's fix: the PC guard race's chunk +0x5C0): the chunks those tags stand for
  // were written by the game's own code, which the setter log never sees: copied raw at the chain's next delta.
  if (::ssasr::host50::On(2) && device_va) {
    const u32 slot = native::TouchSlotOf(device_va);
    const uint64_t bits =
        native::TagChunks(d3d::PendingMask(device, 2), d3d::PendingMask(device, 3), d3d::PendingMask(device, 4));
    native::g_touch[slot].chunks |= bits;
    if (slot == native::g_log_slot) [[unlikely]]
      native::g_log_raw |= bits;
  }
  // Port 391: the marks this whole capture consumes still count for the layout guard's window on this device.
  g_layout_guard.Fold(device, d3d::PendingVertexGroups(device), d3d::PendingPixelGroups(device));
  native::ClearDeviceMasks(device);
}

// pgr4-nx (2026-12-09, the 20 ms goal; renut_chain_resume, A/B 541): a whole copy between two of the chain's draws (a
// Begin*Vertices draw, 60-100 a frame in PGR4's race, captured narrowed at its End: CaptureDeferred) took a number of
// its own with every chunk and field marked changed, and the chain's next draw, whose number then did not follow the
// chain's, every chunk and field again: two draws in which the fast path made everything again. Here the whole copy's
// device is compared with the render thread's copy of the chain's device (the 39 chunks a draw reads; the narrowed copy
// holds exactly those), whose draw is the fast path's last when the numbers follow (nothing else took one between):
// the copy's chunks and fields that differ are the whole draw's changes (and, after another whole copy, that one's
// too: the fast path's last draw was it, and it differed from the chain's device by its own set). The chain's next
// draw, whose delta is against the chain's device, then has its own chunks and fields and the whole copy's: what
// differs between the whole copy's device and its own lies in one or the other. Exact (a field is its device bytes;
// a set marked changed is a superset of what changed). The float constants are not in it: a whole copy's draw pushes
// with no replay, and the next chain draw's replay is another, so its push compares every group its shaders read.
// Off: the line bench's A/B (e77, 2026-12-09, 39 pairs on the start line) +0.84 % (se 0.08 %): the Begin*Vertices
// draws come in runs (~8,900 whole copies a 10 s half, ~790 chain draws resumed), each copy differs from the chain's
// device in most fields (little narrowed), and the compare read 39 lines the game thread had just written (~4.5 us a
// copy). banjo_renut_deferred_chain (A/B 543) makes those draws chain deltas instead.
REXCVAR_DEFINE_BOOL(renut_chain_resume, false, "Renut",
                    "Renut's renderer (banjo_renut_snapshot_deltas): a whole copy between two of the delta chain's draws "
                    "(Begin*Vertices) marks only the chunks and fields where its device differs from the chain's, and the "
                    "chain's next draw its own and those, not every one. Exact. In-run A/B 541")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
RENUT_SWITCH_HOT(ChainResumeOn, ::banjo::renut_gpu::kDsChainResume)  // pgr4-nx (2026-12-09, the inlining pass)
bool ChainResumeOn_slow_() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_chain_resume)); });
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsChainResume, on && banjo::renut_gpu::g_ab_off_plain != 541);
}
struct ChainResume {
  uint64_t last_seq = 0;   // the number of the last hint DeviceForDraw gave (0: none yet)
  uint64_t chunks[2] = {};  // the last whole copy's chunks that differ from the chain's device
  u32 fields = 0;           // and their fields (by word)
  bool valid = false;       // the last hint was a whole copy's, measured
};
ChainResume g_chain_resume;
std::atomic<uint64_t> g_resume_wholes{0}, g_resume_chains{0};  // the 10 s line's (written by the render thread alone)
// Under banjo_renut_snapshot_deltas_verify: the last measured whole copy's device kept, and each draw that follows it
// (a whole copy measured, or the chain draw resumed) checked: what truly differs between the two devices (the read
// chunks, and their fields by word) must lie inside the chunks and fields the hint marked.
u8 g_resume_verify_copy[d3d::kDeviceSnapshotSize];
bool g_resume_verify_have = false;
std::atomic<uint64_t> g_resume_verified{0}, g_resume_differ{0};
void WholeAgainstChain(const u8 *whole, const u8 *chain, uint64_t chunks[2], u32 &fields);
void ResumeVerify(const u8 *before, const u8 *now, const char *what) {
  uint64_t chunks[2];
  u32 fields;
  WholeAgainstChain(now, before, chunks, fields);
  g_resume_verified.fetch_add(1, std::memory_order_relaxed);
  if ((chunks[0] & ~g_chain_hint.changed[0]) || (chunks[1] & ~g_chain_hint.changed[1]) || (fields & ~g_chain_hint.fields)) {
    g_resume_differ.fetch_add(1, std::memory_order_relaxed);
    static uint32_t logged = 0;
    if (logged++ < 16)
      RGPU_WARN("[renut] renut_chain_resume: {} changed chunks {:016X}{:016X} fields {:05X}, marked {:016X}{:016X} {:05X}", what,
                chunks[1], chunks[0], fields, g_chain_hint.changed[1], g_chain_hint.changed[0], g_chain_hint.fields);
  }
}
// The read chunks where 'whole' differs from the chain's device copy, and their fields by the words that differ.
void WholeAgainstChain(const u8 *whole, const u8 *chain, uint64_t chunks[2], u32 &fields) {
  chunks[0] = chunks[1] = 0;
  fields = 0;
  for (u32 r = 0; r < kDeltaReadRuns.count; ++r) {
    const DeltaRun &run = kDeltaReadRuns.run[r];
    const u32 at = DeltaChunkOffset(run.first);
    uint32_t mask = run.short_chunk ? uint32_t(ShortChunkDiffers(whole + at, chain + at, DeltaChunkSize(run.first)))
                                    : banjo::renut_gpu::Lines64DifferMask(whole + at, chain + at, run.count);
    for (; mask; mask &= mask - 1) {
      const u32 i = run.first + u32(std::countr_zero(mask));
      chunks[i / 64] |= uint64_t(1) << (i % 64);
      fields |= ChunkChangedFields(i, chain + DeltaChunkOffset(i), whole + DeltaChunkOffset(i));
    }
  }
}

[[gnu::cold, gnu::noinline]] void ResumeVerifyWhole(const u8 *whole, bool after_whole) {
  // Against the draw before's device: the last whole copy's when this follows one, else the chain's.
  ResumeVerify(after_whole && g_resume_verify_have ? g_resume_verify_copy : g_delta_device, whole,
               after_whole ? "a whole copy after a whole copy:" : "a whole copy after the chain's draw:");
  std::memcpy(g_resume_verify_copy, whole, d3d::kDeviceSnapshotSize);
  g_resume_verify_have = true;
}

REXCVAR_DEFINE_BOOL(renut_index_header_early, true, "Renut",
                    "Renut's renderer (port 1589): the game's index buffer header is asked for as soon as a queued draw brings another "
                    "one, not right before it is read. A hint. In-run A/B 645. Off: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr4-nx (2026-12-08): the diagnostics' switches (fixed at start) read once a call, not one call each (in the chunks'
// loop, the word census's) at every draw. pgr4-nx (2026-12-09, A/B 564): the three from one byte of the switch table, the
// static only when this half has none.
// Port 1416 (host code round, 2026-12-27): and with them whether every switch a chain draw asks on the render thread has
// the value the usual way (RunCaptureItem) is written for: its delta's, the packet key's, the give-back's and the
// verify's were a load and a branch each at every draw. All of them are fixed within an A/B half, and the half's change
// clears the byte with theirs (ResetDrawSwitches); in 564's off half no byte is kept, and the draws go the general way.
// (deadpool_delta_copies by its key alone: the layout guard's trip turns it off too, but the copies are the same bytes.)
enum HandOverBits : u8 {
  kHandOverKnown = 1,
  kHandOverWordCensus = 2,
  kHandOverMaterialKey = 4,
  kHandOverMaterialClasses = 8,
  kHandOverUsual = 16,
  kHandOverAskIndex = 32,  // port 1589
  kHandOverHeldLines = 64,  // port 1872
};
[[gnu::cold, gnu::noinline]] u8 HandOverSwitchesAsk() {
  static const u8 census = u8((WordCensusOn() ? kHandOverWordCensus : 0) | (MaterialKeyOn() ? kHandOverMaterialKey : 0) |
                              (MaterialClassesOn() ? kHandOverMaterialClasses : 0));
  u8 b = u8(kHandOverKnown | census);
  if (!::banjo::renut_gpu::DrawSwitchAllowed(::banjo::renut_gpu::kDsHandOverCensus) ||
      banjo::renut_gpu::g_ab_off_plain == 564)
    return b;
  if (!census && ChainWordFieldsOn() && ChainFieldsSkipOn() && ChunkWordsNeonOn() && ChunkFieldOneOn() &&
      REXCVAR_GET(deadpool_delta_copies) && ChainConstantsOn() && GiveReadonlyOn() && BindingResetOn() &&
      ::banjo::renut_gpu::DrawRound3KeepsOn() && banjo::renut_gpu::g_ab_off_plain != 570 && !DeltasVerifyOn() &&
      !ChainResumeOn() && !ImmediatePacketKeysOn())
    b |= kHandOverUsual;
  if (REXCVAR_GET(renut_index_header_early) && banjo::renut_gpu::g_ab_off_plain != 645)
    b |= kHandOverAskIndex;
  if (HeldLinesOn())
    b |= kHandOverHeldLines;
  g_draw_side.hand_over = b;
  return b;
}
[[gnu::always_inline]] inline u8 HandOverSwitches() {
  const u8 b = g_draw_side.hand_over;  // (port 1814: not in the table of switches)
  return b ? b : HandOverSwitchesAsk();
}
[[gnu::cold, gnu::noinline]] void DeltaDeviceVerify(const DrawCapture &capture);
[[gnu::noinline]] void RebaseForDraw(const u8 *whole);  // (once a frame)
[[gnu::noinline]] void DeltaForDraw(const u8 *delta);

// (port 1631: a whole copy's half of DeviceForDraw, for an image of the ring too)
[[gnu::noinline]] void WholeForDraw(const u8 *whole) {
  {
    // banjo-nx (2026-10-28, per-draw night, A/B 62): a number of its own, every chunk and field changed (as a replay's
    // first draw): the fast path may take it after the draw before it. The chain's own number stays (its next delta
    // draw is not consecutive with it: every chunk then too). Off half: not a chain draw, as before.
    if (banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 62) {
      ClearChainHint();  // not a chain draw (banjo_renut_chain_reuse)
      g_chain_resume.valid = false;
      g_chain_resume.last_seq = 0;
      g_resume_verify_have = false;
    } else {
      const uint64_t seq = NextChainSeq();
      g_chain_hint.seq = seq;
      // pgr4-nx (A/B 541): against the chain's device when the last hint was this one's number - 1.
      if (g_chain_resume.last_seq && seq == g_chain_resume.last_seq + 1 && ChainResumeOn()) {
        uint64_t chunks[2];
        u32 fields;
        WholeAgainstChain(whole, g_delta_device, chunks, fields);
        const bool after_whole = g_chain_resume.valid;  // the fast path's last draw was a whole copy's, not the chain's
        g_chain_hint.changed[0] = chunks[0] | (after_whole ? g_chain_resume.chunks[0] : 0);
        g_chain_hint.changed[1] = chunks[1] | (after_whole ? g_chain_resume.chunks[1] : 0);
        g_chain_hint.fields = fields | (after_whole ? g_chain_resume.fields : 0u);
        g_chain_resume.chunks[0] = chunks[0];
        g_chain_resume.chunks[1] = chunks[1];
        g_chain_resume.fields = fields;
        g_chain_resume.valid = true;
        g_resume_wholes.store(g_resume_wholes.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        if (DeltasVerifyOn()) [[unlikely]]
          ResumeVerifyWhole(whole, after_whole);
      } else {
        g_chain_hint.changed[0] = g_chain_hint.changed[1] = ~uint64_t(0);
        g_chain_hint.fields = kFieldsAll;
        g_chain_resume.valid = false;
        g_resume_verify_have = false;
      }
      g_chain_resume.last_seq = seq;
    }
  }
}
// banjo-nx (from sa2-nx) (banjo_renut_snapshot_deltas), on the render thread: the device a queued draw reads.
const u8 *DeviceForDraw(const DrawCapture &capture) {
  // Port 1416: the whole copies here; a rebase and the deltas RunCaptureItem does not take itself, each a function.
  if (capture.snapshot == SnapshotKind::Whole) {
    const u8 *whole = capture.narrowed ? capture.narrow.get() : capture.state.data();  // blur-nx (2026-11-13, #13)
    WholeForDraw(whole);
    return whole;
  }
  if (capture.snapshot == SnapshotKind::Rebase)
    RebaseForDraw(capture.state.data());
  else
    DeltaForDraw(capture.state.data());
  if (DeltasVerifyOn()) [[unlikely]]
    DeltaDeviceVerify(capture);
  return g_delta_device;
}
struct HandOverCensus {
  bool word_census, material_key, material_classes;
  static HandOverCensus Now() {
    const u8 b = HandOverSwitches();
    return {(b & kHandOverWordCensus) != 0, (b & kHandOverMaterialKey) != 0, (b & kHandOverMaterialClasses) != 0};
  }
};
void RebaseForDraw(const u8 *whole) {  // (port 1812: a capture's, or the game's own device)
  {
    const HandOverCensus sw = HandOverCensus::Now();
    std::memcpy(g_delta_device, whole, d3d::kDeviceSnapshotSize);
    SetChainId((uint64_t(1) << 63) | ++g_chain_count);  // its first draw compares every group
    g_chain_vs_dirty = g_chain_ps_dirty = ~uint64_t(0);
    g_chain_hint.seq = g_chain_seq = NextChainSeq();
    g_chain_hint.changed[0] = g_chain_hint.changed[1] = ~uint64_t(0);  // a whole copy: every chunk
    g_chain_hint.fields = kFieldsAll;
    g_chain_resume.last_seq = g_chain_seq;  // pgr4-nx (A/B 541): the chain's draw, the device copy its
    g_chain_resume.valid = false;
    g_resume_verify_have = false;
    if (ImmediatePacketKeysOn())  // pgr4-nx (2026-12-07): every packet chunk again
      RebuildImmediatePacketKey(g_delta_device);
    if (sw.material_key) {  // pgr4-nx (2026-12-07, renut_material_census): every material chunk again
      RebuildMaterialKey(g_delta_device);
      MaterialCensusNote(g_material_key.state);
    }
    if (sw.material_classes) [[unlikely]]  // pgr4-nx (2026-12-07, renut_material_classes): a frame's first draw
      MaterialClassesNote(g_delta_device, nullptr);
  }
}
void DeltaForDraw(const u8 *delta) {  // (port 1630: a capture's or a stream record's)
  {
    const HandOverCensus sw = HandOverCensus::Now();
    const u8 *from = delta;
    DeltaHeader h;
    std::memcpy(&h, from, sizeof(h));
    from += sizeof(h);
    const uint64_t seq = NextChainSeq();
    // pgr4-nx (A/B 541): after whole copies only (the last hint's number is this one's - 1, and it was measured), the
    // chain resumes: its own chunks and fields and the last whole copy's. The device copy is still the chain's previous
    // draw's (a whole copy does not change it), so the words compared below are this delta's own.
    const bool resumed = seq != g_chain_seq + 1 && g_chain_resume.valid && seq == g_chain_resume.last_seq + 1 &&
                         ChainResumeOn();
    const bool consecutive = seq == g_chain_seq + 1 || resumed;  // banjo-nx: no replayed draw in between
    const uint64_t resume0 = resumed ? g_chain_resume.chunks[0] : 0, resume1 = resumed ? g_chain_resume.chunks[1] : 0;
    const u32 resume_fields = resumed ? g_chain_resume.fields : 0u;
    g_chain_resume.valid = false;
    g_chain_resume.last_seq = seq;
    if (resumed)
      g_resume_chains.store(g_resume_chains.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    g_chain_hint.seq = g_chain_seq = seq;
    g_chain_hint.changed[0] = consecutive ? h.chunks[0] | resume0 : ~uint64_t(0);
    g_chain_hint.changed[1] = consecutive ? h.chunks[1] | resume1 : ~uint64_t(0);
    // pgr4-nx (2026-12-07, renut_chain_word_fields, A/B 485): the fields of the words that changed, before each chunk is
    // copied over the device copy (which is the chain's previous draw's device when consecutive).
    const bool word_fields = consecutive && ChainWordFieldsOn();
    // pgr4-nx (2026-12-09, renut_chain_fields_skip, A/B 583): with the words' fields, the chunks' fields (a table load a
    // changed chunk) fed only the 10 s line's narrowed count: worked out in 583's off half only.
    const bool chunk_fields = !word_fields || !ChainFieldsSkipOn();
    g_chain_hint.fields =
        consecutive ? (chunk_fields ? ChainFields(h.chunks) : 0u) | resume_fields : kFieldsAll;  // banjo-nx (2026-10-26)
    g_chain_vs_dirty |= h.vs;
    g_chain_ps_dirty |= h.ps;
    const bool word_census = consecutive && sw.word_census;
    u32 changed_fields = 0;
    for (u32 word = 0; word < 2; ++word) {
      for (uint64_t bits = h.chunks[word]; bits; bits &= bits - 1) {
        const u32 i = word * 64 + u32(std::countr_zero(bits));
        const u32 size = DeltaChunkSize(i);
        if (word_fields)
          changed_fields |= ChunkChangedFields(i, g_delta_device + DeltaChunkOffset(i), from);
        if (word_census) [[unlikely]]
          WordCensusChunk(i, g_delta_device + DeltaChunkOffset(i), from);  // pgr4-nx (diagnostics)
        // Whole chunks as a fixed-size copy, which stays inline.
        if (size == kDeltaUnitBytes)
          std::memcpy(g_delta_device + DeltaChunkOffset(i), from, kDeltaUnitBytes);
        else if (DeltaCopiesOn())
          ShortChunkCopy(g_delta_device + DeltaChunkOffset(i), from, size);  // deadpool-nx
        else
          std::memcpy(g_delta_device + DeltaChunkOffset(i), from, size);
        from += size;
      }
    }
    if (consecutive && sw.word_census) [[unlikely]] {
      std::lock_guard lock(g_word_census_mutex);
      ++g_word_census_deltas;
    }
    if (word_fields) {
      // (One writer: plain loads and stores, no read-modify-write a draw; the 10 s line may lose a count to a reset.)
      g_word_fields_deltas.store(g_word_fields_deltas.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
      changed_fields |= resume_fields;  // pgr4-nx (A/B 541): and the whole copy's, when resumed
      if (chunk_fields && changed_fields != g_chain_hint.fields)  // (A/B 583: counted in its off half only)
        g_word_fields_narrowed.store(g_word_fields_narrowed.load(std::memory_order_relaxed) + 1,
                                     std::memory_order_relaxed);
      g_chain_hint.fields = changed_fields;
    }
    // pgr4-nx (2026-12-07, renut_immediate_packet_keys): the chunks this delta changed (its own list: the device copy's,
    // consecutive or not) into the packet key. Not in the A/B off half's test: the key stays the device's either way.
    if (ImmediateKeysFirst() && g_immediate_key.valid && ImmediatePacketKeysOn())  // (A/B 564)
      UpdateImmediatePacketKey(g_delta_device, h.chunks);
    if (sw.material_key) {  // pgr4-nx (2026-12-07, renut_material_census)
      if (g_material_key.valid)
        UpdateMaterialKey(g_delta_device, h.chunks);
      else
        RebuildMaterialKey(g_delta_device);
      MaterialCensusNote(g_material_key.state);
    }
    if (sw.material_classes) [[unlikely]]  // pgr4-nx (2026-12-07, renut_material_classes)
      MaterialClassesNote(g_delta_device, h.chunks);
    for (const auto [dirty, base] : {std::pair{h.vs, kDeltaVertexF}, std::pair{h.ps, kDeltaPixelF}}) {
      ForEachGroupRun(dirty, [&](u32 first, u32 count) {
        if (DeltaCopiesOn()) {  // deadpool-nx: a fixed-size copy a group
          u8 *dst = g_delta_device + base + first * kDeltaUnitBytes;
          for (u32 k = 0; k < count; ++k, dst += kDeltaUnitBytes, from += kDeltaUnitBytes)
            std::memcpy(dst, from, kDeltaUnitBytes);
          return;
        }
        const u32 bytes = count * kDeltaUnitBytes;
        std::memcpy(g_delta_device + base + first * kDeltaUnitBytes, from, bytes);
        from += bytes;
      });
    }
    // pgr4-nx (A/B 541): a resumed draw against the whole copy's device before it (the fast path's last draw).
    if (resumed && g_resume_verify_have && DeltasVerifyOn()) [[unlikely]]
      ResumeVerify(g_resume_verify_copy, g_delta_device, "the chain's draw after a whole copy:");
    g_resume_verify_have = false;
  }
}
// Port 1416: DeviceForDraw's two checks under banjo_renut_snapshot_deltas_verify, out of line.
void DeltaDeviceVerify(const DrawCapture &capture) {
  if (ImmediateKeysFirst() && g_immediate_key.valid && ImmediatePacketKeysOn()) {
    // pgr4-nx (2026-12-07): the key kept a delta at a time against every packet chunk hashed again.
    uint64_t whole = 0;
    for (u32 w = 0; w < 2; ++w)
      for (uint64_t bits = kImmediatePacketWords.chunks[w]; bits; bits &= bits - 1)
        whole ^= ImmediatePacketPart(g_delta_device, w * 64 + u32(std::countr_zero(bits)));
    g_immediate_key_checked.fetch_add(1, std::memory_order_relaxed);
    if (whole != g_immediate_key.state) {
      g_immediate_key_differ.fetch_add(1, std::memory_order_relaxed);
      static uint32_t logged = 0;
      if (logged < 8) {
        ++logged;
        RGPU_WARN("[packets] the chain's packet key kept a delta at a time ({:016X}) differs from the device's "
                  "({:016X}) after {} checked (renut_immediate_packet_keys)",
                  g_immediate_key.state, whole, g_immediate_key_checked.load(std::memory_order_relaxed));
      }
    }
  }
  if (!capture.verify.empty()) {
    g_delta_verified.fetch_add(1, std::memory_order_relaxed);
    // banjo-nx (from sa2-nx) (banjo_renut_snapshot_deltas_narrow): the bytes the render thread reads; with the narrow compare off, all.
    bool same;
    if (DeltasNarrowOn()) {
      same = std::memcmp(g_delta_device + kDeltaUnreadEnd, capture.verify.data() + kDeltaUnreadEnd,
                         kDeltaPrivateUnreadBegin - kDeltaUnreadEnd) == 0 &&
             std::memcmp(g_delta_device + kDeltaPrivateUnreadEnd, capture.verify.data() + kDeltaPrivateUnreadEnd,
                         d3d::kDeviceSnapshotSize - kDeltaPrivateUnreadEnd) == 0;
    } else {
      same = std::memcmp(g_delta_device, capture.verify.data(), d3d::kDeviceSnapshotSize) == 0;
    }
    if (!same) {
      g_delta_differ.fetch_add(1, std::memory_order_relaxed);
      static uint32_t logged = 0;
      if (logged < 8) {
        ++logged;
        u32 at = 0;
        while (at < d3d::kDeviceSnapshotSize &&
               (g_delta_device[at] == capture.verify[at] || (DeltasNarrowOn() && !DeltaByteRead(at))))
          ++at;
        RGPU_WARN("Device snapshot delta: the rebuilt device differs from the device at +{} ({} draw): {:02X}, the "
                  "device {:02X} (banjo_renut_snapshot_deltas_verify)",
                  at, capture.snapshot == SnapshotKind::Rebase ? "a whole" : "a delta", g_delta_device[at],
                  capture.verify[at]);
      }
    }
  }
}

// blur-nx (2026-11-13, #13's fix): a narrowed capture's shaders as the render thread finds them for its draw. One whose
// cache entry is not the one the capture was narrowed for (the guest re-registering a shader in the memory of one a
// queued draw uses) reads registers the capture may have left out: counted, and reported every 10 s.
std::atomic<uint64_t> g_narrow_checked{0}, g_narrow_differ{0};

// Port 1603 (host code speed round, 2026-12-27): behind the draw, whose own look-ups they are (LastDrawShadersLocked); it looked both up
// again, right before the draw did.
void NarrowCheckLocked(const ShaderCacheEntry *narrow_vs, const ShaderCacheEntry *narrow_ps, const u8 *device) {
  auto word = [device](u32 offset) {
    u32 v;
    std::memcpy(&v, device + offset, 4);
    return __builtin_bswap32(v);
  };
  const ShaderRecord *vs = nullptr, *ps = nullptr;
  if (!LastDrawShadersLocked(vs, ps)) [[unlikely]] {
    vs = FindShaderLocked(word(d3d::kDeviceOffsetVertexShader), RecordKind::VertexShader);
    ps = FindShaderLocked(word(d3d::kDeviceOffsetPixelShader), RecordKind::PixelShader);
  }
  // A shader the draw cannot use (none found, or no cache entry: GetHostShader gives none) reads no register.
  const bool vs_differs = vs && vs->entry && vs->entry != narrow_vs;
  const bool ps_differs = ps && ps->entry && ps->entry != narrow_ps;
  // Port 1418: (one writer, the render thread under its state's lock: a load and a store, as H38's; a report's reset may miss one)
  g_narrow_checked.store(g_narrow_checked.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  if (vs_differs || ps_differs) [[unlikely]]
    g_narrow_differ.fetch_add(1, std::memory_order_relaxed);
}

// Port 1416 (host code round, 2026-12-27): a whole chunk of a delta: its bytes put into the chain's device, and the fields of
// the words that differ from the ones it takes the place of (ChunkChangedFields and the copy, each byte read once).
[[gnu::always_inline]] inline u32 TakeWholeChunk(u32 c, u8 *device_chunk, const u8 *from) {
#if defined(__aarch64__)
  const u32 diff = ChunkWordsDiffer16Copy(device_chunk, from);
#else
  const u32 diff = ChunkWordsDiffer(16, device_chunk, from);
  std::memcpy(device_chunk, from, kDeltaUnitBytes);
#endif
  const u32 e = kChunkFieldOneTable.e[c];
  if (e & kChunkFieldMulti)
    return ChunkMixedFields(c, e, diff);
  return u32((diff & e) != 0) << (e >> 16);  // ('diff' has the words' 16 bits alone)
}
// The groups of 'mask' (bit 63 - group), each 64 bytes, from the delta into the device's constants. Returns behind them.
[[gnu::always_inline]] inline const u8 *TakeGroups(uint64_t mask, u8 *constants, const u8 *from) {
  while (mask) {
    const u32 group = u32(std::countl_zero(mask));
    std::memcpy(constants + group * kDeltaUnitBytes, from, kDeltaUnitBytes);
    from += kDeltaUnitBytes;
    mask &= ~((uint64_t(1) << 63) >> group);
  }
  return from;
}
// Port 1416: a delta into the chain's device: DeviceForDraw's steps with the switches HandOverSwitchesAsk looked at
// (kHandOverUsual), in its order. 'kNext': nothing was drawn since the chain's draw before it ('seq' is that one's + 1, so no
// whole copy has taken a number since: g_chain_resume.valid is false already). Else a whole copy or a replay was: every
// chunk and field is marked, and no word is compared.
template <bool kNext>
[[gnu::always_inline]] inline void TakeDelta(const u8 *from, uint64_t seq) {
  constexpr u32 kLast = kDeltaChunks - 1, kLastBytes = DeltaChunkSize(kLast);
  constexpr bool kLastShort = kLastBytes != kDeltaUnitBytes;  // (the last chunk: every other one is whole)
  constexpr uint64_t kLastBit = uint64_t(1) << (kLast % 64);
  static_assert(kLast >= 64 && kDeltaHeadChunks < 64);
  // (Its four words into registers one by one: the whole header went by way of the stack.)
  static_assert(sizeof(DeltaHeader) == 32 && offsetof(DeltaHeader, chunks) == 0 && offsetof(DeltaHeader, vs) == 16 &&
                offsetof(DeltaHeader, ps) == 24);
  const auto word = [from](size_t i) {
    uint64_t v;
    std::memcpy(&v, from + i * 8, 8);
    return v;
  };
  const uint64_t chunks0 = word(0), chunks1 = word(1), vs = word(2), ps = word(3);
  from += sizeof(DeltaHeader);
  if constexpr (!kNext)
    g_chain_resume.valid = false;
  g_chain_resume.last_seq = seq;
  g_chain_hint.seq = g_chain_seq = seq;
  g_chain_hint.changed[0] = kNext ? chunks0 : ~uint64_t(0);
  g_chain_hint.changed[1] = kNext ? chunks1 : ~uint64_t(0);
  g_chain_vs_dirty |= vs;
  g_chain_ps_dirty |= ps;
  u32 fields = 0;
  uint64_t bits = chunks0;
  for (u32 base = 0;; base = 64, bits = kLastShort ? chunks1 & ~kLastBit : chunks1) {
    for (; bits; bits &= bits - 1) {
      const u32 c = base + u32(std::countr_zero(bits));
      u8 *const at = g_delta_device + DeltaChunkOffset(c);
      if constexpr (kNext)
        fields |= TakeWholeChunk(c, at, from);
      else
        std::memcpy(at, from, kDeltaUnitBytes);
      from += kDeltaUnitBytes;
    }
    if (base)
      break;
  }
  if constexpr (kLastShort) {
    if (chunks1 & kLastBit) {
      u8 *const at = g_delta_device + DeltaChunkOffset(kLast);
      if constexpr (kNext)
        fields |= ChunkMaskFieldsParts(kLast, ChunkWordsDiffer(kLastBytes / 4, at, from));
      ShortChunkCopy(at, from, kLastBytes);
      from += kLastBytes;
    }
  }
  if constexpr (kNext)  // (one writer: a plain load and store; the 10 s line may lose a count to a reset)
    g_word_fields_deltas.store(g_word_fields_deltas.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  g_chain_hint.fields = kNext ? fields : u32(kFieldsAll);
  from = TakeGroups(vs, g_delta_device + kDeltaVertexF, from);
  TakeGroups(ps, g_delta_device + kDeltaPixelF, from);
}
[[gnu::noinline]] void TakeLaterDelta(const u8 *from, uint64_t seq) { TakeDelta<false>(from, seq); }

// Port 1589 (memory round 3, 2026-12-27; renut_index_header_early, A/B 645): the guest's index buffer header, both its ends, asked for as
// soon as the chain's device has another one. WholeGeometryTry reads three of its words, and asked two instructions before it did (A/B 578):
// the whole trip was waited for there (console, Katamari's hub, HC14 and HC15: 17 of 2,569 samples at the first load, 7.7 us a frame). From here
// the shaders, the targets and the textures come first. The same header as the draw's before: its line is still near.
[[gnu::always_inline]] inline void AskIndexHeader(const u8 *device, u32 fields) {
  if (!(fields & kFieldIndex))
    return;
  u32 word;
  std::memcpy(&word, device + d3d::kDeviceOffsetIndexBuffer, 4);
  if (const auto *ib = GuestPtr<const char>(__builtin_bswap32(word))) {
    __builtin_prefetch(ib);
    __builtin_prefetch(ib + sizeof(d3d::IndexBuffer) - 1);
  }
}

void RunAnyCapture(void *arg);
// Port 1630: the draw itself, for a capture's delta and a stream record's.
[[gnu::always_inline]] inline void DrawUsualDelta(const u8 *delta, const DrawCall &call, u32 binding, u32 switches) {
  const uint64_t seq = NextChainSeq();
  if (seq == g_chain_seq + 1) [[likely]]
    TakeDelta<true>(delta, seq);
  else
    TakeLaterDelta(delta, seq);
  if ((switches & kHandOverAskIndex) && call.indexed)
    AskIndexHeader(g_delta_device, g_chain_hint.fields);
  CountImmediateDraw();
  // (Port 1814: no SetReplayStackHeaders(nullptr), a store to a line of its own: whoever sets it to anything else sets it back behind its draw.)
  if (binding)  // (left for Fresh to clear)
    ApplyBindingLocked(binding);
  DrawStateLocked(g_delta_device, call, &g_render_chain.constants);
  ClearChainHint();
}
[[gnu::hot, gnu::noinline]] void RunStreamDraw(const StreamDraw &draw);
[[gnu::noinline]] void RunImageDraw(const ImageDraw &draw);  // port 1631

// ssasr-nx (2026-11-26, batch 4 #1): the render thread's item for a queued draw, a plain function (QueuePrefetchedPlain).
// Port 1416 (host code round, 2026-12-27): here the usual draw's alone: a delta with nothing else in its capture (its kind
// says so: the capture's third line, with its vectors and the stack headers' count, stays with the game thread) with every
// switch as usual. Its call is read where it lies: the copy on the stack was there for the pointers to a capture's own
// vertices. Any other draw: RunAnyCapture, from the start.
[[gnu::hot]] void RunCaptureItem(void *arg) {
  if (reinterpret_cast<uintptr_t>(arg) & kStreamTag) [[likely]]
    return RunStreamDraw(*reinterpret_cast<const StreamDraw *>(reinterpret_cast<uintptr_t>(arg) & ~kStreamTag));
  if (reinterpret_cast<uintptr_t>(arg) & kImageTag)
    return RunImageDraw(*reinterpret_cast<const ImageDraw *>(reinterpret_cast<uintptr_t>(arg) & ~kImageTag));
  DrawCapture *const capture = static_cast<DrawCapture *>(arg);
  const u32 switches = g_draw_side.hand_over;
  if (capture->snapshot != SnapshotKind::DeltaAlone || !(switches & kHandOverUsual)) [[unlikely]]
    return RunAnyCapture(arg);
  const GiveHint give_hint{capture->held, capture->measured, capture->big};  // pgr4-nx (A/B 570): see GiveHint
  DrawUsualDelta(capture->state.data(), capture->call, capture->binding, switches);
  g_capture_pool.Give(capture, true, &give_hint);
}

// Port 1630: a stream record's draw with a switch not as usual: RunAnyCapture's steps for a delta with nothing of its own.
// (port 1812: its second half by itself, for a frame's first draw without a capture)
[[gnu::noinline]] void DrawChainOther(const DrawCall &call, u32 binding) {
  if (ImmediateKeysFirst() && g_chain_hint.seq && g_immediate_key.valid && ImmediatePacketKeysOn() &&
      banjo::renut_gpu::g_ab_off_plain != 478) {
    g_chain_hint.packet_key = ImmediatePacketKeyOf(g_immediate_key.state, call);
    PrefetchHostPacket(g_chain_hint.packet_key);
  }
  CountImmediateDraw();
  SetReplayStackHeaders(nullptr);
  if (binding)
    ApplyBindingLocked(binding);
  DrawStateLocked(g_delta_device, call, ChainConstantsOn() ? &g_render_chain.constants : nullptr);
  ClearChainHint();
}
[[gnu::noinline]] void RunStreamOther(const StreamDraw &draw) {
  DeltaForDraw(reinterpret_cast<const u8 *>(&draw + 1));
  DrawChainOther(draw.call, draw.binding);
}
[[gnu::cold, gnu::noinline]] void StreamVerify(const StreamDraw &draw, const char *when) {
  g_stream_checked.fetch_add(1, std::memory_order_relaxed);
  const StreamHashed &kept = g_stream_hashed[draw.number % g_stream_hashed.size()];
  if (kept.bytes <= DrawStream::kMost && StreamHash(draw, kept.bytes) == kept.hash)
    return;
  if (g_stream_differ.fetch_add(1, std::memory_order_relaxed) < 16)
    RGPU_WARN("[renut] renut_draw_stream_verify: a draw's record is not what the drawing thread wrote ({} the draw, {} bytes, "
              "ending at {:X})", when, kept.bytes, draw.end);
}
void RunStreamDraw(const StreamDraw &draw) {
  const bool verify = (draw.end & kHashed) != 0;
  if (verify) [[unlikely]]
    StreamVerify(draw, "before");
  const u32 switches = g_draw_side.hand_over;
  if (switches & kHandOverUsual) [[likely]]
    DrawUsualDelta(reinterpret_cast<const u8 *>(&draw + 1), draw.call, draw.binding, switches);
  else
    RunStreamOther(draw);
  if (verify) [[unlikely]]
    StreamVerify(draw, "after");
  g_draw_stream.Done(draw.number, draw.end & ~kHashed);  // (its bytes are the drawing thread's again)
}
[[gnu::cold, gnu::noinline]] void ImageVerify(const ImageDraw &draw, const char *when) {
  g_stream_checked.fetch_add(1, std::memory_order_relaxed);
  if (draw.up_bytes <= kImageUpMost + 64 && ImageHash(draw) == draw.hash)
    return;
  if (g_stream_differ.fetch_add(1, std::memory_order_relaxed) < 16)
    RGPU_WARN("[renut] renut_draw_stream_verify: a Begin*Vertices draw's image is not what the drawing thread wrote ({} the draw, "
              "ending at {:X})", when, draw.end);
}
// Port 1631: RunAnyCapture's steps for a narrowed whole image without stack headers and without a bind of its own, in their order.
void RunImageDraw(const ImageDraw &draw) {
  if (draw.end & kHashed) [[unlikely]]
    ImageVerify(draw, "before");
  if (draw.call.up_vertices && render_thread::RingNarrowLinesOn()) {
    __builtin_prefetch(draw.call.up_vertices, 0, 2);
    __builtin_prefetch(draw.call.up_vertices + 64, 0, 2);
  }
  const u8 *const device = reinterpret_cast<const u8 *>(&draw);
  WholeForDraw(device);
  CountImmediateDraw();
  SetReplayStackHeaders(nullptr);
  DrawStateLocked(device, draw.call, nullptr);
  NarrowCheckLocked(draw.vs, draw.ps, device);  // (port 1603: behind the draw, with its look-ups; the image is given back below)
  ClearChainHint();
  if (draw.end & kHashed) [[unlikely]]
    ImageVerify(draw, "after");
  g_image_stream.Done(draw.number, draw.end & ~kHashed);
}

// Every other queued draw, and the usual one when a switch is not as usual.
[[gnu::noinline]] void RunAnyCapture(void *arg) {
  DrawCapture *capture = static_cast<DrawCapture *>(arg);
  DrawCall call = capture->call;
  if (!capture->vertices.empty())
    call.up_vertices = capture->vertices.data();
  if (!capture->indices.empty())
    call.up_indices = capture->indices.data();
  // Port 1283 (renut_ring_narrow_lines): a Begin*Vertices draw's vertices, written a frame ago too, are read ~5,000 cycles on.
  if (capture->narrowed && call.up_vertices && render_thread::RingNarrowLinesOn()) {
    __builtin_prefetch(call.up_vertices, 0, 2);
    __builtin_prefetch(static_cast<const u8 *>(call.up_vertices) + 64, 0, 2);
  }
  const u8 *device = DeviceForDraw(*capture);
  // pgr4-nx (2026-12-07, renut_immediate_packet_keys / A/B 478): a chain draw's packet key (its device is the chain's,
  // whose key DeviceForDraw kept), and its packet's lines asked for while the draw's other lines come.
  if (capture->snapshot != SnapshotKind::Whole && ImmediateKeysFirst() && g_chain_hint.seq &&  // (A/B 564)
      g_immediate_key.valid && ImmediatePacketKeysOn() && banjo::renut_gpu::g_ab_off_plain != 478) {
    g_chain_hint.packet_key = ImmediatePacketKeyOf(g_immediate_key.state, call);
    PrefetchHostPacket(g_chain_hint.packet_key);
  }
  const GiveHint give_hint{capture->held, capture->measured, capture->big};  // pgr4-nx (A/B 570): see GiveHint
  CountImmediateDraw();
  // blur-nx (2026-11-10, port 76; its key 215)
  SetReplayStackHeaders(capture->stack_headers.count ? &capture->stack_headers : nullptr);
  if (capture->binding) {  // halo3-nx (2026-11-03): after a replay's, this draw's own
    ApplyBindingLocked(capture->binding);
    // pgr4-nx (A/B 520): left for Fresh to clear when the capture is taken again (the item reads it no more), not a
    // store into the game thread's line at every draw.
    if (!(GiveReadonlyOn() && BindingResetOn()))
      capture->binding = 0;
  }
  // banjo-nx (from sa2-nx) (banjo_renut_snapshot_deltas_constants): every constant is the rebuilt device's (no running device).
  DrawStateLocked(device, call,
                  capture->snapshot != SnapshotKind::Whole && ChainConstantsOn() ? &g_render_chain.constants : nullptr);
  if (capture->narrowed)  // blur-nx (2026-11-13, #13's fix)
    NarrowCheckLocked(capture->narrow_vs, capture->narrow_ps, device);
  ClearChainHint();  // banjo-nx (from sa2-nx): only for the draw itself
  SetReplayStackHeaders(nullptr);  // blur-nx (2026-11-10, port 76; its key 215)
  g_capture_pool.Give(capture, true,  // (port 659: renut_draw_round3_keeps)
                      banjo::renut_gpu::g_ab_off_plain != 570 && ::banjo::renut_gpu::DrawRound3KeepsOn() ? &give_hint : nullptr);
}

void FinishStagedCapture(void *arg);  // ssasr-nx (2026-11-27, the thread batch T1): below, with CaptureDelta
bool StagingOn();                    // (the same)

static_assert(d3d::kDeviceSnapshotSize < size_t(render_thread::kNarrowedImageLines - 1) * 64, "kNarrowedImageLines is no delta's length");
[[gnu::hot]] void QueueCapture(DrawCapture *capture) {
  // ssasr-nx (2026-11-27, the thread batch T1): a staged capture is finished on the submit worker first.
  if (capture->staged) {
    render_thread::QueuePrefetchedPlainPre(capture, capture->state.data(), &RunCaptureItem, capture,
                                           &FinishStagedCapture);
    return;
  }
  CapturePool::Measure(*capture);  // pgr4-nx (2026-12-05): its lines are this thread's now
  // banjo-nx (2026-10-20, from sa2-nx, banjo_renut_prefetch_next): the capture and its device bytes, written on the game thread's core,
  // are fetched into the render thread's cache while it does the item before this one.
  render_thread::QueuePrefetchedPlain(capture, capture->narrowed ? capture->narrow.get() : capture->state.data(),
                                      &RunCaptureItem, capture,
                                      capture->narrowed ? render_thread::kNarrowedImageBytes  // renut_ring_narrow_lines
                                      : IsDelta(capture->snapshot)
                                          ? capture->delta_bytes
                                          : 0u);  // pgr4-nx (A/B 519)
}
// ssasr-nx (2026-11-27, batch 5 N15): QueueDraw's captures (CaptureDelta's and Capture's) are never narrowed (only
// CaptureDeferred narrows, and the pool's Give clears the flag), so their device is 'state': the flag's line, last
// written by the render thread in Give, is not read (the console's 4d and 5B profiles: 28 and 32 samples on that load,
// 0.66 % of the game thread).
[[gnu::hot]] void QueueWholeOrDelta(DrawCapture *capture) {
  if (capture->staged) {  // ssasr-nx (2026-11-27, the thread batch T1)
    render_thread::QueuePrefetchedPlainPre(capture, capture->state.data(), &RunCaptureItem, capture,
                                           &FinishStagedCapture);
    return;
  }
  CapturePool::Measure(*capture);  // pgr4-nx (2026-12-05)
  // pgr4-nx (A/B 519): a delta's length with it, for the render thread's prefetch of the whole delta.
  render_thread::QueuePrefetchedPlain(capture, capture->state.data(), &RunCaptureItem, capture,
                                      IsDelta(capture->snapshot) ? capture->delta_bytes : 0u);
}

// ---------------------------------------------------------------------------
// banjo-nx (2026-11-23, the Nutty Acres GPU work): banjo_renut_tile_twin_merge (render/draw.cpp says what is drawn)
// ---------------------------------------------------------------------------
// On the game thread: a tessellated draw predicated to one tile that is not the last (N&B's sea, sub_82386BF8: the
// upper tile's draw) is held back instead of queued. The next draw, when it is the same call for another single tile
// of the same device, goes with it as one item; anything else first queues the held one alone: another draw (here,
// under the chain's lock, before it is queued), any other queue or wait (render_thread's before-push hook), so the
// render thread gets the draws and everything else in the order the game made them. The pair's item rebuilds both
// devices from the chain, draws the first for both tiles when DrawStateLocked can, and else draws the two as before.
struct HeldTwin {
  DrawCapture *capture = nullptr;
  u32 device_va = 0;
  int tile = -1;
};
std::mutex g_twin_mutex;
HeldTwin g_twin_held;                    // under g_twin_mutex
// a capture is held (the hook's check without the lock; port 1413: in the word every push looks at)
std::atomic<bool> &g_twin_holding = render_thread::g_push_look.twin_held;
thread_local bool t_twin_queueing = false;  // this thread queues under g_twin_mutex: its hook call has nothing to do
std::atomic<uint64_t> g_twin_pairs_queued{0};
// banjo-nx (2026-11-23, the first console run): the holds and how each ended (the 10 s twin line, TwinQueueCensus).
std::atomic<uint64_t> g_twin_holds{0}, g_twin_flush_hook{0}, g_twin_flush_draw{0}, g_twin_flush_draw_tess{0};

// The one tile the device's draws are predicated to while tiling (vivapinata_tiles_once's test), or -1.
int TwinTileOf(u32 device_va, u32 &tiles) {
  const u8 *device = GuestPtr<const u8>(device_va);
  if (!device)
    return -1;
  tiles = *reinterpret_cast<const be_u32 *>(device + native::off::TileCount);
  if (!(device[native::off::Flags] & native::kFlagsTiling) || tiles < 2 || tiles > 16)
    return -1;
  const u32 mask = *reinterpret_cast<const be_u32 *>(device + d3d::kDeviceOffsetPredication);
  if (!mask)
    return -1;
  int tile = -1;
  for (u32 i = 0; i < tiles; ++i) {
    if (!(mask & (3u << (2 * i))))
      continue;
    if (tile >= 0)
      return -1;
    tile = int(i);
  }
  return tile;
}

// The render thread's item for a held draw and its twin.
void QueueTwinPair(DrawCapture *a, DrawCapture *b) {
  g_twin_pairs_queued.fetch_add(1, std::memory_order_relaxed);
  render_thread::QueuePrefetched(a, a->narrowed ? a->narrow.get() : a->state.data(), [a, b] {
    // The first's device kept: the chain's device moves on to the second's.
    static std::array<u8, d3d::kDeviceSnapshotSize> image;  // render thread
    const u8 *device_a = DeviceForDraw(*a);
    if (a->narrowed)
      NarrowCheckLocked(a->narrow_vs, a->narrow_ps, device_a);
    std::memcpy(image.data(), device_a, image.size());
    const u8 *device_b = DeviceForDraw(*b);
    if (b->narrowed)
      NarrowCheckLocked(b->narrow_vs, b->narrow_ps, device_b);
    CountImmediateDraw();
    CountImmediateDraw();
    const auto draw = [](DrawCapture *c, const u8 *device) {
      // No chain hint: the second's delta is in the chain's device already, so the first is not the next of the chain's
      // draws, and the second's draw follows a draw of another device image (the reuses then make everything again).
      ClearChainHint();
      SetReplayStackHeaders(c->stack_headers.count ? &c->stack_headers : nullptr);
      if (c->binding) {
        ApplyBindingLocked(c->binding);
        c->binding = 0;
      }
      DrawStateLocked(device, c->call,
                      c->snapshot != SnapshotKind::Whole && ChainConstantsOn() ? &g_render_chain.constants : nullptr);
      // The constant uploads compare every group at the next draw: the first's draw took the groups the second's delta
      // wrote with the first's values.
      g_chain_vs_dirty = g_chain_ps_dirty = ~uint64_t(0);
      ClearChainHint();
      SetReplayStackHeaders(nullptr);
    };
    g_tile_twin.device_b = device_b;
    g_tile_twin.call_b = b->call;
    g_tile_twin.active = true;
    g_tile_twin.merged = false;
    draw(a, image.data());
    const bool merged = g_tile_twin.merged;
    g_tile_twin = {};
    if (!merged)
      draw(b, device_b);
    g_capture_pool.Give(a, true);
    g_capture_pool.Give(b, true);
  });
}

// The held draw queued alone (render_thread's before-push hook: before anything else is queued or waited for).
void FlushHeldTwin() {
  // ssasr-nx (2026-11-27, batch 5 H13): the held flag first (a load), the thread's flag (a call on the Switch,
  // __aarch64_read_tp) only when a draw is held: this hook runs before every push of the race.
  // pgr4-nx (2026-12-10, the game thread's host code): relaxed, was acquire (an acquire load holds every later load back
  // until it completes, at every push): a set flag goes on to g_twin_mutex, whose lock orders what is read under it.
  if (!g_twin_holding.load(std::memory_order_relaxed) || t_twin_queueing)
    return;
  std::lock_guard lock(g_twin_mutex);
  if (!g_twin_held.capture)
    return;
  DrawCapture *held = g_twin_held.capture;
  g_twin_held = {};
  g_twin_holding.store(false, std::memory_order_release);
  g_twin_flush_hook.fetch_add(1, std::memory_order_relaxed);
  t_twin_queueing = true;
  QueueCapture(held);
  t_twin_queueing = false;
}

// QueueDraw's capture (made under the chain's lock): true when it was taken (held, or queued with the held one).
bool TwinOnLatched() {  // renut-ultimate (A/B 713): TakeTwinCapture's switch, latched as it latched it
  static std::atomic<int8_t> on_latched{0};  // ssasr-nx (loads batch L107): its guard was 6 samples in loadsA
  const bool on = LatchedSwitch(on_latched, [] {
    // ssasr-nx (2026-11-27, the thread batch T9): with staging no capture is held (below), so the hook is not set
    // (FlushHeldTwin ran before every push of the race: 0.02 ms a frame on the game thread).
    const bool v = TileTwinMergeOn() && DeltasOn() && !StagingOn();
    if (v)
      render_thread::SetBeforePushHook2(&FlushHeldTwin, &g_twin_holding);  // (A/B 611: armed while a draw is held)
    return v;
  });
  return on;
}
bool TakeTwinCapture(u32 device_va, const DrawCall &call, DrawCapture *capture) {
  if (!TwinOnLatched())
    return false;
  // ssasr-nx (2026-11-27, the thread batch T1): a staged capture is not held (the pair's item has no finish on the
  // submit worker); it goes as an unpaired draw, the way a draw no twin follows goes. (No draw of this race is ever
  // held: batch 5's H44; with staging on, none is.)
  if (capture->staged)
    return false;
  u32 tiles = 0;
  // A/B 204 (banjo-nx's 320, numbered below 256 here: port 188; banjo_renut_ab_target): the off half holds nothing (a draw held when it starts goes alone).
  const int tile = call.tessellation && !call.up_vertices && !call.up_indices && capture->vertices.empty() &&
                           capture->indices.empty() && banjo::renut_gpu::g_ab_off_plain != 204
                       ? TwinTileOf(device_va, tiles)
                       : -1;
  if (tile < 0 && !g_twin_holding.load(std::memory_order_relaxed))  // pgr4-nx (2026-12-10): relaxed, as FlushHeldTwin's
    return false;
  // A tile run vivapinata_tiles_once holds (queued before this draw) goes first: at most one thing held at a time.
  if (tile >= 0) {
    t_twin_queueing = true;
    render_thread::RunBeforePushHook(1);
    t_twin_queueing = false;
  }
  std::lock_guard lock(g_twin_mutex);
  t_twin_queueing = true;
  if (DrawCapture *held = g_twin_held.capture) {
    const HeldTwin h = g_twin_held;
    g_twin_held = {};
    g_twin_holding.store(false, std::memory_order_release);
    const DrawCall &c = held->call;
    if (tile >= 0 && h.device_va == device_va && h.tile != tile && c.primitive == call.primitive &&
        c.indexed == call.indexed && c.start_vertex == call.start_vertex && c.count == call.count &&
        c.base_vertex == call.base_vertex && c.start_index == call.start_index && c.tessellation &&
        c.own_declaration == call.own_declaration) {  // (port 1183)
      QueueTwinPair(held, capture);
      t_twin_queueing = false;
      return true;
    }
    g_twin_flush_draw.fetch_add(1, std::memory_order_relaxed);
    if (call.tessellation)
      g_twin_flush_draw_tess.fetch_add(1, std::memory_order_relaxed);
    QueueCapture(held);
  }
  if (tile >= 0 && u32(tile) + 1 < tiles) {
    g_twin_holds.fetch_add(1, std::memory_order_relaxed);
    g_twin_held = {capture, device_va, tile};
    g_twin_holding.store(true, std::memory_order_release);
    t_twin_queueing = false;
    return true;
  }
  t_twin_queueing = false;
  return false;
}

// ssasr-nx (2026-11-26, batch 4 #35): the per-draw functions are [[gnu::hot]] (GCC keeps them together in .text.hot);
// the whole capture, outside the chain, is rare in a race.
[[gnu::cold]] DrawCapture *Capture(u32 device_va, const DrawCall &call) {
  auto *device = GuestPtr<d3d::Device>(device_va);
  if (!device)
    return nullptr;
  ClearPending(device, device_va);
  DrawCapture *capture = g_capture_pool.TakeBig(CapturePool::BigNeed::kState);  // ssasr-nx (batch 5 N23): a capture holding a whole device
  // assign keeps a pooled capture's storage (Snapshot made a new vector each time).
  const auto *bytes = reinterpret_cast<const u8 *>(device);
  NoteGrow(kGrowWhole, capture->state.capacity(), d3d::kDeviceSnapshotSize);  // ssasr-nx (the malloc census)
  capture->state.assign(bytes, bytes + d3d::kDeviceSnapshotSize);
  capture->snapshot = SnapshotKind::Whole;  // banjo-nx (from sa2-nx)
  CaptureStackHeaders(bytes, capture->stack_headers);  // blur-nx (2026-11-10, port 76; its key 215)
  if (DeltasVerifyOn())  // M7: off, never assigned this run
    capture->verify.clear();
  capture->call = call;
  SasrtNoteKickStreams(bytes);  // sasrt-nx (2026-12-02, sasrt_renut_kick_stream_copies; nothing when off)
  capture->call.up_vertices = nullptr;
  capture->call.up_indices = nullptr;
  return capture;
}

// banjo-nx (2026-10-20, from sa2-nx, banjo_renut_snapshot_deltas): a draw of the chain. Requires g_delta.mutex, held until the capture
// is queued.
// ssasr-nx (2026-11-26, batch 4; gpu/ssasr_host50.h): the delta from
// the marks. Every device write the native setters make marks its chunk (d3d_native.h Touch: a new value only, the
// compare-on-set), in the device's touch slot: for the drawing device (no slot of its own) a sink nobody else reads.
// Every write the game's own inline code makes sets the field's dirty tag (m_Pending words 2-4), which TagChunks turns
// into the chunks the tag may stand for. CaptureDelta compared all 40 read chunks with its shadow at every draw (0.89
// ms a frame on the console, rc10b; ~3.9 of them changed). Now:
//  #2:  only the tagged chunks are compared; the marked ones
//  #45: are taken without a compare (a setter marked them for a new value; taking one changed back is harmless);
//  #3:  a draw with nothing marked, tagged or dirty is a header alone;
//  #5:  (row 12) a dirty float constant group the same as the shadow's is left out (72 % of the groups the game wrote
//       in the race were the same as the ones last pushed); the shadow now follows the groups too;
//  #6:  the delta written into the capture at its size (no scratch, no second copy), its groups 64 bytes at a time
//       (constant-size copies: no C library memcpy call, which had 0.6 ms of the game thread);
//  #43: one path with no per-chunk switch (the old one stays for every other case).
// The marks' completeness: ssasr_renut_host50_verify compares every chunk as well at every delta and counts what the
// marks missed (taking it, so the picture stays right); without it, every ssasr_renut_host50_mark_check deltas (64)
// one is checked so, and a miss turns this path off for the rest of the run (logged), as banjo_renut_tags_check does
// for the recording devices. banjo_renut_snapshot_deltas_verify checks the rebuilt device as before.
constexpr u32 kTouchFetchBits = (native::kTouchFetchEnd - native::kTouchFetchBegin) / kDeltaUnitBytes;  // 12
static_assert(native::kTouchFetchBegin == kDeltaUnreadEnd && native::kTouchFetchEnd == kDeltaVertexF &&
              native::kTouchTailBegin == kDeltaTailBegin);
// A touch bit's delta chunk (d3d_native.h MakeTouchTable: the fetch constants' 12 chunks, then the tail's).
constexpr u32 TouchBitChunk(u32 b) {
  return b < kTouchFetchBits ? kDeltaUnreadEnd / kDeltaUnitBytes + b : kDeltaHeadChunks + (b - kTouchFetchBits);
}
constexpr uint64_t MakeReadTouchBits() {
  uint64_t m = 0;
  for (u32 b = 0; b < 64; ++b) {
    const u32 i = TouchBitChunk(b);
    if (i < kDeltaChunks && DeltaChunkRead(i))
      m |= uint64_t(1) << b;
  }
  return m;
}
constexpr uint64_t kReadTouchBits = MakeReadTouchBits();
static_assert(std::popcount(kReadTouchBits) == kDeltaReadChunks.count);  // every read chunk has its bit
u32 g_marked_deltas = 0;  // under the chain's lock: the sparse check's count

inline native::TouchSlot &DeltaMarksOf(u32 device_va) { return native::g_touch[native::TouchSlotOf(device_va)]; }
// A device of the chain whose marks are a sink (no slot of its own: NewOp takes a slot's).
inline bool DeltaMarksSink(u32 device_va) {
  return native::TouchSlotOf(device_va) >= native::kTouchSlots;
}
// ssasr-nx (2026-11-27, batch 5 H6): inline (a call twice a draw: 0.05-0.09 ms a frame in the console tables).
[[gnu::always_inline]] inline bool MarkedDeltasOn(u32 device_va) {
  return ::ssasr::host50::On(2) && DeltasNarrowOn() &&
         !::ssasr::host50::g_marks_failed.load(std::memory_order_relaxed) &&
         !g_layout_mismatch.load(std::memory_order_relaxed) && DeltaMarksSink(device_va);  // port 391
}
void TakeDeltaMarks(u32 device_va) {
  if (::ssasr::host50::On(2) && DeltaMarksSink(device_va))
    (void)native::TakeMarks(DeltaMarksOf(device_va));  // (port 1638: with those from before the last image)
}
// pgr4-nx (2026-12-11, the main game thread's host code; renut_draw_hot_line, A/B 606): the switches every draw read
// were each a load from a line of their own, mostly gone from the L1 by the next draw (the game's ~5.5 us of code
// between two draws): e153's main thread waited on ssasr_host50's latch and items (#2, #15, H9; the mark check's
// period, 0.27 % of the thread), HookFastPathsOn's flag (0.15 %, beside the callbacks' counts), DeltaPrefetchOn's latch
// and A/B word (0.28 %, read before the marked chain's early out), g_marks_failed (0.16 %) and the binding generation
// (0.24 %). Now one line: the switches set at each frame's start (SnapshotDeltasNewFrame, the Swap) and on first use;
// where a marks' failure flag is set, 'marked' is cleared too; the binding generation is raised beside
// g_last_binding_gen (NoteDrawBindingsChanged), H9's kept answer beside it. The drawing thread's line (another
// thread's draw reads the same values). Off: as before.
REXCVAR_DEFINE_BOOL(renut_draw_hot_line, true, "Renut",
                    "Renut's renderer: the switches each draw reads (the marked compare's, the hooks' fast paths', the "
                    "delta prefetch's, the vertex shader binding's kept answer) read from one cache line, set once a "
                    "frame. Off: each from its own place, as before. In-run A/B 606")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
struct alignas(64) DrawHot {
  bool ready = false;           // set (RefreshDrawHot)
  bool on = false;              // renut_draw_hot_line, less A/B 606's off half
  bool fast15 = false;          // ssasr_host50 #15 and HookFastPathsOn
  bool marked = false;          // MarkedDeltasOn's switches: #2, DeltasNarrowOn, neither failure flag
  bool delta_prefetch = false;  // DeltaPrefetchOn
  bool h9 = false;              // ssasr_host50 H9
  bool verify = false;          // ssasr_renut_host50_verify
  bool inline_ok = false;       // renut-ultimate (2026-12-18): on && fast15, for the inline first looks (716, 749)
  int32_t mark_check = 0;       // MarkCheckEvery
  u32 marked_deltas = 0;        // the sparse check's count (g_marked_deltas, on the line)
  std::atomic<u32> binding_gen{0};  // NoteDrawBindingsChanged (with g_last_binding_gen)
  // H9's kept answers (QueueDraw): entry 0 alone as before, or all four with renut_binding_cache4 (A/B 700). Every
  // entry is the answer for cached_gen: a new generation empties them all first (vs 0 answers 0, as LastBindingOf).
  u32 cached_vs[4] = {}, cached_id[4] = {};
  u32 cached_gen = ~0u;
  bool stack_fast = false;      // renut_stack_headers_fast (A/B 609): #17, the stack's mode, not 215's off half
  bool bind4 = false;           // renut_binding_cache4, less A/B 700's off half
  uint8_t bind_next = 0;        // bits 0-1: the entry the next answer replaces; bits 2-3: the last one found (bind4)
  bool note_fast = false;       // renut_drawer_note_hot (A/B 714) and host50 #22: NoteDrawer's look here
  u32 note_last = 0;            // (A/B 714) NoteDrawer's last device, kept beside g_note_last_device
};
static_assert(sizeof(DrawHot) == 64, "the draw's switches stay on one line");
DrawHot g_draw_hot;
// renut-ultimate (2026-12-18, A/B 714): NoteDrawer's look from the draw line (host50 #22 and the last device there,
// kept beside g_note_last_device), else as before.
void NoteDrawerHot(u32 device_va) { std::atomic_ref<u32>(g_draw_hot.note_last).store(device_va, std::memory_order_relaxed); }
[[gnu::always_inline]] inline void NoteDrawer(u32 device_va) {
  if (g_draw_hot.note_fast) {
    if (std::atomic_ref<u32>(g_draw_hot.note_last).load(std::memory_order_relaxed) == device_va)
      return;
  } else if (::ssasr::host50::On(22) && g_note_last_device == device_va) {
    return;
  }
  NoteDrawerSlow(device_va);
}
// renut-ultimate (2026-12-18, Katamari's draw thread: LastBindingOf 0.068 ms a frame of 2.47 of host code on
// gameplay, half of it on its table's acquire loads; H9 kept one answer, and Katamari's draws alternate between a few
// vertex shaders): four answers kept, each for the bindings' generation they were found in. The same answer as a
// lookup (a lookup's answer changes only with a generation, which empties them). Off: one, as before. In-run A/B 700.
REXCVAR_DEFINE_BOOL(renut_binding_cache4, true, "Renut",
                    "Renut's renderer: the draw keeps the binding answers of its last four vertex shaders (one before) "
                    "until the bindings change. Exact. In-run A/B 700")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr4-nx (2026-12-11, the main game thread's host code; renut_stack_headers_fast, A/B 609): CaptureStackHeaders at
// every draw read ssasr_host50's #17 (its latch and item lines), the stack mode's latch and the A/B word (215's half),
// each a line of its own (0.56 % of e153's main thread, most of it those three loads), to find that none of the five
// bound surfaces is on the stack (the usual draw: the set left empty). Those three from the draw's line (DrawHot, once
// a frame), the five words tested here; a surface on the stack goes to CaptureStackHeaders as before. Off: as before.
REXCVAR_DEFINE_BOOL(renut_stack_headers_fast, true, "Renut",
                    "Renut's renderer: a draw with none of its bound surfaces on the guest stack leaves its stack "
                    "header set empty with its switches read once a frame. Off: CaptureStackHeaders at every draw, as "
                    "before. In-run A/B 609")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool StackHeadersFastKey() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_stack_headers_fast)); });
  return on;
}
// renut-ultimate (2026-12-18, Katamari's draw thread, its host code; each exact, each its in-run A/B):
// 706 the chain's first line asked for writing at QueueDraw's start, so the lock's exclusive fetch overlaps the hooks'
//     looks before it (a hint); 707 a capture's vertex and index storage asked for writing before their copies (a hint);
// 708 the chain lock's host50 #13 from the lock (ChainMutex::fast_); 710-713, 715, 716 the switches named on the
// chain's line (DeltaChain); 714 NoteDrawer's look on the draw line. All set here, once a frame.
REXCVAR_DEFINE_BOOL(renut_chain_line_ahead, true, "Renut",
                    "Renut's renderer: a draw asks for the delta chain's line for writing as it starts. A hint. In-run "
                    "A/B 706")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_capture_copy_ahead, true, "Renut",
                    "Renut's renderer: a draw's copied vertices and indices: the capture's storage asked for writing "
                    "before the copy. A hint. In-run A/B 707")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_chain_mutex_latched, true, "Renut",
                    "Renut's renderer: the delta chain's lock keeps its kind (host50 #13) itself. Exact. In-run A/B 708")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_chain_line_switches, true, "Renut",
                    "Renut's renderer: the draw's unmarked-groups, staging, layout guard, tile twin, deltas and ready "
                    "callbacks switches read from the delta chain's line. Exact. In-run A/B 710-713, 715, 716")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_host_round2, true, "Renut",
                    "Renut's renderer: the draw thread's second round of host-code changes, the ones kept after the hub "
                    "split (724, 726, 728, 730, 732, 733; each exact, each its in-run A/B): switches and bytes from lines "
                    "a draw reads anyway. Off: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_host_round3, true, "Renut",
                    "Renut's renderer: the draw thread's third round of host-code changes (each exact, each its own "
                    "in-run A/B 735-749): grouped setter writes, switches from lines a draw reads anyway, the kernel "
                    "fast paths' table. Off: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_host_round4, true, "Renut",
                    "Renut's renderer: the draw thread's fourth round of host-code changes, the ones kept after the hub "
                    "split (753, 758; each its in-run A/B): a Begin*Vertices draw's index storage asked for before its "
                    "copy, the setter and refcount lists' lines asked for once a line. Hints. Off: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_drawer_note_hot, true, "Renut",
                    "Renut's renderer: the drawer census's last device kept on the draw line. Exact. In-run A/B 714")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_draw_lookups_ahead, true, "Renut",
                    "Renut's renderer (port 1591): what the drawing thread looks up for a draw is asked for ahead: a Begin*Vertices draw's "
                    "shaders and capture at its start (in-run A/B 646), a vertex shader's bind when the game sets it (647). Hints. Off: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// CaptureDeferred's switches, fixed for the run, in one byte (port 1418; 0: not asked yet).
enum : u8 { kNarrowKnown = 1, kNarrowOn = 2, kNarrowPoison = 4, kNarrowGroups = 8, kNarrowKept = 16 };
constinit std::atomic<u8> g_narrow_how{0};
[[gnu::cold, gnu::noinline]] u8 NarrowHowAsk() {
  const u8 how = u8(kNarrowKnown | (REXCVAR_GET(banjo_renut_deferred_narrow) ? kNarrowOn : 0) |
                    (REXCVAR_GET(banjo_renut_deferred_narrow_poison) ? kNarrowPoison : 0) |
                    (REXCVAR_GET(banjo_renut_deferred_narrow_groups) ? kNarrowGroups : 0) |
                    (::ssasr::host50::On(::ssasr::host50::H(10)) ? kNarrowKept : 0));
  g_narrow_how.store(how, std::memory_order_relaxed);
  return how;
}
// Port 1635 (host code round 2, 2026-12-27): whether every switch a Begin*Vertices draw asks has the value BeginImage is written for: once a frame
// (RefreshDrawHot, whose own answers these are), not at every such draw, about 20 loads from as many as nine lines.
bool BeginsUsual() {
  namespace h50 = ::ssasr::host50;
  const DrawHot &h = g_draw_hot;
  const HostRoundFlags &r = g_host_round;
  const DeltaChain &c = g_delta;
  const auto set = [](const auto &flag) { return flag.load(std::memory_order_relaxed) > 0; };
  u8 how = g_narrow_how.load(std::memory_order_relaxed);
  if (!how)
    how = NarrowHowAsk();
  return h.inline_ok && h.note_fast && h.stack_fast && r.inline_rc && set(c.ready_inline) && set(c.mutex.fast_) && set(c.skip_unmarked) &&
         c.staging.load(std::memory_order_relaxed) == 0 && r.tags_off && h50::On(2) && DeltasOn() && !DeferredChainOn() &&
         !SasrtKickNotesOn() && how == (kNarrowKnown | kNarrowOn | kNarrowGroups | kNarrowKept);
}
[[gnu::always_inline]] inline void DropUnusualBeginWay() {  // port 1636
  if (!g_host_round.begins_usual || banjo::renut_gpu::g_ab_off_plain == 1134) [[unlikely]] {
    std::atomic_thread_fence(std::memory_order_seq_cst);  // (KeepBeginWay)
    g_waiting_image.way.store(0, std::memory_order_relaxed);
  }
}
[[gnu::cold, gnu::noinline]] void RefreshDrawHot() {
  namespace h50 = ::ssasr::host50;
  static std::atomic<int8_t> key_slot{0};  // port 1178
  const bool key = ::rex::LatchedFlag(key_slot, [] { return bool(REXCVAR_GET(renut_draw_hot_line)); });
  DrawHot &h = g_draw_hot;
  DropUsualWay();  // port 1412: the switches are read again here, the usual way decided from them at the next rebase
  h.on = key && banjo::renut_gpu::g_ab_off_plain != 606;
  h.fast15 = h50::On(15) && HookFastPathsOn();
  h.marked = h50::On(2) && DeltasNarrowOn() && !h50::g_marks_failed.load(std::memory_order_relaxed) &&
             !g_layout_mismatch.load(std::memory_order_relaxed);
  h.delta_prefetch = DeltaPrefetchOn();
  h.h9 = h50::On(h50::H(9));
  h.verify = h50::VerifyOn();
  h.mark_check = h50::MarkCheckEvery();
  h.inline_ok = h.on && h.fast15;
  static std::atomic<int8_t> bind4_key_slot{0};  // port 1178
  const bool bind4_key = ::rex::LatchedFlag(bind4_key_slot, [] { return bool(REXCVAR_GET(renut_binding_cache4)); });
  h.bind4 = bind4_key && !banjo::renut_gpu::H30AbOff(banjo::renut_gpu::g_ab_off_plain, 700);
  {  // renut-ultimate (2026-12-18): 706-716
    const int ab = banjo::renut_gpu::g_ab_off_plain;
    static const bool ahead_key = REXCVAR_GET(renut_chain_line_ahead), copy_key = REXCVAR_GET(renut_capture_copy_ahead),
                      mutex_key = REXCVAR_GET(renut_chain_mutex_latched), line_key = REXCVAR_GET(renut_chain_line_switches),
                      note_key = REXCVAR_GET(renut_drawer_note_hot);
    g_host_round.chain_ahead = ahead_key && !::banjo::renut_gpu::H30AbOff(ab, 706);
    g_host_round.copy_ahead = copy_key && !::banjo::renut_gpu::H30AbOff(ab, 707);
    static std::atomic<int8_t> probes_key_slot{0};  // port 1178
    const bool probes_key =
        ::rex::LatchedFlag(probes_key_slot, [] { return bool(REXCVAR_GET(renut_binding_probes_relaxed)); });
    g_host_round.probes_relaxed = probes_key && !::banjo::renut_gpu::H30AbOff(ab, 705);
    const bool fast13 = mutex_key && !::banjo::renut_gpu::H30AbOff(ab, 708) && h50::On(13);
    g_delta.mutex.fast_.store(fast13, std::memory_order_relaxed);
    g_deferred_mutex.fast_.store(fast13, std::memory_order_relaxed);
    g_held_clears_mutex.fast_.store(fast13, std::memory_order_relaxed);  // port 1634
    DeltaChain &c = g_delta;
    c.skip_unmarked.store(line_key && !::banjo::renut_gpu::H30AbOff(ab, 710) && !UnmarkedAnyLatched() ? 1 : 0, std::memory_order_relaxed);
    c.staging.store(line_key && !::banjo::renut_gpu::H30AbOff(ab, 711) ? int8_t(StagingOn() ? 1 : 0) : int8_t(-1), std::memory_order_relaxed);
    // (the guard set up and then retired: a guard not set up yet starts at the first capture)
    c.skip_guard.store(line_key && !::banjo::renut_gpu::H30AbOff(ab, 712) && c.guard_ready && g_layout_guard.period == 0 ? 1 : 0,
                       std::memory_order_relaxed);
    c.skip_twin.store(line_key && !::banjo::renut_gpu::H30AbOff(ab, 713) && !TwinOnLatched() ? 1 : 0, std::memory_order_relaxed);
    c.deltas_on.store(line_key && !::banjo::renut_gpu::H30AbOff(ab, 715) ? int8_t(DeltasOn() ? 1 : 0) : int8_t(-1), std::memory_order_relaxed);
    c.ready_inline.store(line_key && !::banjo::renut_gpu::H30AbOff(ab, 716) && h.on && h.fast15 ? 1 : 0, std::memory_order_relaxed);
    h.note_fast = note_key && !::banjo::renut_gpu::H30AbOff(ab, 714) && h50::On(22);
    // renut-ultimate (2026-12-18): the second round, 720-734 (one key, an A/B number each)
    static std::atomic<int8_t> r2_slot{0};  // port 1178
    const bool r2 = ::rex::LatchedFlag(r2_slot, [] { return bool(REXCVAR_GET(renut_host_round2)); });
    HostRoundFlags &r = g_host_round;
    r.binding_known = r2 && !::banjo::renut_gpu::H30AbOff(ab, 724) ? BindingSwitchesNow() : int8_t(-1);
    r.marks_slot = r2 && !::banjo::renut_gpu::H30AbOff(ab, 726);
    r.tags_off = r2 && !::banjo::renut_gpu::H30AbOff(ab, 728) && !native::g_tags_narrow;
    r.dev_from_line = r2 && !::banjo::renut_gpu::H30AbOff(ab, 732);
    r.cap_line = r2 && !::banjo::renut_gpu::H30AbOff(ab, 733);
    // renut-ultimate (2026-12-18): the third round, 735-749
    static std::atomic<int8_t> r3_slot{0};  // port 1178
    const bool r3 = ::rex::LatchedFlag(r3_slot, [] { return bool(REXCVAR_GET(renut_host_round3)); });
    r.dev_capture = r3 && !::banjo::renut_gpu::H30AbOff(ab, 737);
    r.measure_line = r3 && !::banjo::renut_gpu::H30AbOff(ab, 738);
    r.measure_skip = ab == 245;
    r.fresh_line = r3 && !::banjo::renut_gpu::H30AbOff(ab, 739);
    r.binding_reset = BindingResetOn();
    r.n15_line = r3 && !::banjo::renut_gpu::H30AbOff(ab, 747);
    r.n15 = h50::On(h50::N(15));
    r.lazy_resize = r3 && !::banjo::renut_gpu::H30AbOff(ab, 748);
    r.inline_rc = r3 && !::banjo::renut_gpu::H30AbOff(ab, 749);
    native::g_setter_hot.round3 = uint8_t((r3 && !::banjo::renut_gpu::H30AbOff(ab, 735) ? native::kRound3Blend : 0) |
                                          (r3 && !::banjo::renut_gpu::H30AbOff(ab, 736) ? native::kRound3SsFilter : 0) |
                                          (r3 && !::banjo::renut_gpu::H30AbOff(ab, 740) ? native::kRound3Viewport : 0) |
                                          (r3 && !::banjo::renut_gpu::H30AbOff(ab, 741) ? native::kRound3Scissor : 0) |
                                          (r3 && !::banjo::renut_gpu::H30AbOff(ab, 742) ? native::kRound3SurfaceInfo : 0) |
                                          (r3 && !::banjo::renut_gpu::H30AbOff(ab, 743) ? native::kRound3Predication : 0) |
                                          (r3 && !::banjo::renut_gpu::H30AbOff(ab, 744) ? native::kRound3StreamWords : 0));
    rex::kernel::SetKernelFastOff((r3 ? 0u : 3u) | (::banjo::renut_gpu::H30AbOff(ab, 745) ? 1u : 0u) | (::banjo::renut_gpu::H30AbOff(ab, 746) ? 2u : 0u) |
                                  (ab == 1000 ? 4u : 0u) | (ab == 1001 ? 8u : 0u) |  // port 1171
                                  (ab == 1170   ? uint32_t(rex::kernel::kKernelOffHandleWords)
                                   : ab == 1171 ? uint32_t(rex::kernel::kKernelOffEventWords)
                                   : ab == 1172 ? uint32_t(rex::kernel::kKernelOffWordWaits)
                                   : ab == 1173 ? uint32_t(rex::kernel::kKernelOffWaitLists)
                                   : ab == 1174 ? uint32_t(rex::kernel::kKernelOffSemaphoreSleeps)
                                                : 0u));  // ports 1670, 1672, 1674, 1675, 1677
    // renut-ultimate (2026-12-18): the fourth round, 750-764
    static std::atomic<int8_t> r4_slot{0};  // port 1178
    const bool r4 = ::rex::LatchedFlag(r4_slot, [] { return bool(REXCVAR_GET(renut_host_round4)); });
    r.index_ahead = r4 && !::banjo::renut_gpu::H30AbOff(ab, 753);
    static std::atomic<int8_t> ahead_slot{0};  // port 1591
    const bool ahead = ::rex::LatchedFlag(ahead_slot, [] { return bool(REXCVAR_GET(renut_draw_lookups_ahead)); });
    r.next_ahead = ahead && ab != 646;
    native::g_setter_hot.round4 = uint8_t((r4 && !::banjo::renut_gpu::H30AbOff(ab, 758) ? native::kRound4ListLines : 0) |
                                          (ahead && ab != 646 ? native::kRound4AskDraw : 0) | (ahead && ab != 647 ? native::kRound4AskBinding : 0) |
                                          (render_thread::DirectOn() && ab != 1260 && DirectAskAheadOn() ? native::kRound4AskRecords : 0) |
                                          (ab != 1271 ? native::kRound4AskStream : 0) | (ab != 1272 ? native::kRound4AskGroups : 0));  // port 1841
  }
  render_thread::RefreshPushHot();  // pgr4-nx (2026-12-11, A/B 611): the push's line, at the same time
  h.stack_fast = StackHeadersFastKey() && banjo::renut_gpu::g_ab_off_plain != 609 && h50::On(17) &&
                 StackHeaderModeNow() == 2 && banjo::renut_gpu::g_ab_off_plain != 215;
  h.ready = true;
  g_host_round.begins_usual = BeginsUsual();
  DropUnusualBeginWay();
}

// Port 1840 (host code round 2, 2026-12-27; in-run A/B 1270): RefreshDrawHot at the Swap only when something it reads has changed. It is some 1200
// instructions, run once a frame, so none of them is in the first cache by then, and it asks some forty switches on as many lines, each for the
// answer it gave the frame before: they are latched. What can change while a game runs is the in-run A/B's two words, the two failure flags,
// the layout guard's set-up and period, and the narrow tags' switch (RefreshSees). Of what it sets, two are also changed elsewhere, and are looked
// at here as well: 'marked' (a failure) and 'skip_guard' (ForgetSnapshotDeltas: the guard is to look again). What is done in every frame whatever
// the switches say stays so: the usual way dropped, the push's line made, the Begin way dropped where it is not the usual one. Every 64th frame it
// is all read again. tools/tests/switches_kept_test.py holds the list: a name new to RefreshDrawHot fails there until it is said what it is.
REXCVAR_DEFINE_BOOL(renut_switches_kept, true, "Renut",
                    "Port 1840: the drawing thread's switches are read again at a frame's end only when one of the few that can change while a game "
                    "runs has changed, and at every 64th frame. Off: all of them at every frame, as before. With renut_draw_stream_verify they are "
                    "read at every frame and compared. In-run A/B 1270")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr u32 kSwitchesKeptFor = 63;  // frames
struct SwitchesKept {
  int ab = 0, ab_off = 0;
  u32 sees = 0;
  u32 left = 0;         // for so many frames more (0: read them)
  bool failed = false;  // (the verify found a difference: never kept again)
};
constinit std::atomic<u32> g_switches_read{0};  // port 1842: the frames' ends that read them all, for the 10 s report (the Swap's thread alone adds)
constinit SwitchesKept g_switches_kept;  // the Swap's thread's
[[gnu::always_inline]] inline u32 RefreshSees() {
  const DeltaChain &c = g_delta;
  return u32(::ssasr::host50::g_marks_failed.load(std::memory_order_relaxed)) | u32(g_layout_mismatch.load(std::memory_order_relaxed)) << 1 |
         u32(c.guard_ready) << 2 | u32(g_layout_guard.period == 0) << 3 | u32(native::g_tags_narrow) << 4;
}
[[gnu::always_inline]] inline u32 RefreshLeft() {
  return u32(g_draw_hot.marked) << 5 | u32(uint8_t(g_delta.skip_guard.load(std::memory_order_relaxed))) << 8;
}
struct SwitchesSet {  // all that RefreshDrawHot sets, for the verify
  uint8_t bytes[sizeof(HostRoundFlags) + 32];
};
[[gnu::cold, gnu::noinline]] SwitchesSet SwitchesNow() {
  SwitchesSet to{};
  const DrawHot &h = g_draw_hot;
  const DeltaChain &c = g_delta;
  HostRoundFlags r = g_host_round;
  r.kick_draws = 0, r.cap = 0;  // (the first draw's)
  std::memcpy(to.bytes, &r, sizeof(r));
  const auto now = [](const auto &flag) { return uint8_t(flag.load(std::memory_order_relaxed)); };
  const uint8_t rest[] = {h.ready,     h.on,         h.fast15,     h.marked,         h.delta_prefetch,      h.h9,           h.verify,
                          h.inline_ok, h.stack_fast, h.bind4,      h.note_fast,      now(c.mutex.fast_),    now(g_deferred_mutex.fast_),
                          now(g_held_clears_mutex.fast_),          now(c.skip_unmarked), now(c.staging),    now(c.skip_guard),
                          now(c.skip_twin), now(c.deltas_on),      now(c.ready_inline), native::g_setter_hot.round3, native::g_setter_hot.round4};
  const uint32_t words[] = {uint32_t(h.mark_check), rex::kernel::g_kernel_fast.off.load(std::memory_order_relaxed)};
  static_assert(sizeof(rest) <= 24 && sizeof(words) == 8);
  std::memcpy(to.bytes + sizeof(r), rest, sizeof(rest));
  std::memcpy(to.bytes + sizeof(r) + 24, words, sizeof(words));
  return to;
}
[[gnu::cold, gnu::noinline]] void CheckKeptSwitches(u32 sees) {  // (renut_draw_stream_verify)
  const SwitchesSet was = SwitchesNow();
  RefreshDrawHot();
  const SwitchesSet now = SwitchesNow();
  g_stream_checked.fetch_add(1, std::memory_order_relaxed);
  if (!std::memcmp(&was, &now, sizeof(was)) || sees != RefreshSees())
    return;
  g_switches_kept.failed = true;
  g_switches_kept.left = 0;
  g_stream_differ.fetch_add(1, std::memory_order_relaxed);
  size_t at = 0;
  while (was.bytes[at] == now.bytes[at])
    ++at;
  RGPU_WARN("[renut] renut_draw_stream_verify: a switch kept over a frame (renut_switches_kept) has changed: byte {}, {} then {}; read at every "
            "frame from now on", at, was.bytes[at], now.bytes[at]);
}
[[gnu::always_inline]] inline void RefreshAtSwap() {
  SwitchesKept &k = g_switches_kept;
  // (read before the refresh: what changes in the middle of it is another word at the next frame, and all is read again)
  const int ab = banjo::renut_gpu::g_ab_off_plain, ab_off = banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed);
  const u32 sees = RefreshSees();
  if (k.left && k.ab == ab && k.ab_off == ab_off && k.sees == (sees | RefreshLeft())) [[likely]] {
    --k.left;
    static const bool verify = REXCVAR_GET(renut_draw_stream_verify);
    // Port 1891: nothing that the joins by the marks go by has changed: they stay (the chain's device is forgotten, not what is marked).
    const u8 joins = LoadWord(g_delta.joins);
    if (verify) [[unlikely]] {
      CheckKeptSwitches(sees);  // (drops them with the rest)
      if ((joins & kJoinKept) && !k.failed && sees == RefreshSees())
        g_delta.joins.store(joins, std::memory_order_relaxed);
      return;
    }
    if (joins & kJoinKept) [[likely]]
      DropUsualDraws();
    else
      DropUsualWay();
    render_thread::RefreshPushHot();
    DropUnusualBeginWay();
    return;
  }
  RefreshDrawHot();
  g_switches_read.store(g_switches_read.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  static const bool key = REXCVAR_GET(renut_switches_kept);
  k.ab = ab, k.ab_off = ab_off, k.sees = sees | RefreshLeft();
  k.left = key && !k.failed && ab != 1270 ? kSwitchesKeptFor : 0;
}
[[gnu::always_inline]] inline const DrawHot &DrawHotNow() {
  if (!g_draw_hot.ready) [[unlikely]]
    RefreshDrawHot();
  return g_draw_hot;
}
// MarkedDeltasOn from the line (A/B 606), or as before.
[[gnu::always_inline]] inline bool MarkedDeltasHot(const DrawHot &hot, u32 device_va) {
  return hot.on ? hot.marked && DeltaMarksSink(device_va) : MarkedDeltasOn(device_va);
}
// A marks' failure flag was set: MarkedDeltasOn is false from now on, and so is the line's copy.
[[gnu::always_inline]] inline void DrawHotMarksFailed() {
  if (::ssasr::host50::g_marks_failed.load(std::memory_order_relaxed)) {
    g_draw_hot.marked = false;
    DropUsualWay();  // port 1412
  }
}
// pgr4-nx (2026-12-10, the game thread's host code; renut_marks_learn, A/B 593): PGR4 changes device chunk +0x2F80 at
// its first frame with no mark (D3D's device set-up, which nothing hooked marks), so the first sparse check turned the
// marked compare off for the whole run, and every delta compared all 40 read chunks (Lines64DifferMask was 7 % of the
// main game thread on the line, CaptureDelta 4.8 % more; the deltas kept 1,821 bytes a draw, 4.3 chunks and 12.7
// constant groups). A console run with ssasr_renut_host50_verify (every delta checked whole: title, menus, the attract
// race; 518,953 draws) found that one change and no other: 262 bytes a draw, 2.0 chunks and 1.5 groups. That chunk is
// now compared at every marked delta (one line), and a chunk a later sparse check finds changed with no mark joins it
// (logged) instead of turning the marks off: past kMarksLearnedMost learned chunks they go off as before. Off: as before.
// The base (port 710, 2026-12-11): OFF by default, as port 594's own learning (ssasr_renut_host50_learn_chunks, 0):
// a chunk changed with no mark is found only at the next sparse check, so each newly learned one may be a few deltas
// behind first. A chunk a game is known to write unmarked is listed instead in ssasr_renut_host50_always_compare
// (compared at every delta from the start: PGR4's "0x2F80"); pgr4-nx's 0x2F80 is not built in here.
// (nfsmw-nx, 2026-12-11: on in Most Wanted; its known unmarked chunks are NFSMW_ALWAYS_COMPARE's.)
REXCVAR_DEFINE_BOOL(renut_marks_learn, false,
                    "Renut",
                    "Renut's renderer: a chunk the marks' sparse check finds changed with no mark is compared at every "
                    "delta from then on, so the marked compare (ssasr_renut_host50 #2) stays on (past "
                    "renut_marks_learn_most such chunks it goes off as before). Off: one change with no mark turns the marked compare off for the run, as "
                    "before; a game's known unmarked chunks go in ssasr_renut_host50_always_compare. In-run A/B 593")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#if defined(NFSMW_MOTOR_BASE)
REXCVAR_DEFINE_BOOL(nfsmw_marks_learn, false, "NFSMW", "renut_marks_learn, for finding more of the game's unmarked device chunks (the log names them)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#endif
bool MarksLearnOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] {
#if defined(NFSMW_MOTOR_BASE)  // nfsmw-nx (2026-12-29): older nfsmw.toml files have renut_marks_learn on, which keeps every draw off the
                               // usual way (port 1412); all the chunks it found are named, so it takes a key of its own to look for more
    return bool(REXCVAR_GET(nfsmw_marks_learn));
#else
    return bool(REXCVAR_GET(renut_marks_learn));
#endif
  });
  return on;
}
// pgr4-nx (2026-12-10, the game thread's host code; A/B 594): MarkedDelta's first act (ssasr's N16) fetched the
// capture's delta buffer for writing, up to 512 bytes (8 lines) at once, so its stores would not miss: with the marks
// on (593) the deltas average ~280 bytes, and that loop's prefetches were the main thread's most sampled line of
// CaptureDelta in e144 (2.2 % of the thread: the 8 write misses filling the A57's miss queue ahead of the compares'
// own loads). On: not asked for (the stores take their misses where they are). Off: as before.
REXCVAR_DEFINE_BOOL(renut_delta_out_prefetch_off, true, "Renut",
                    "Renut's renderer: a marked delta's buffer is not prefetched for writing before its chunks are "
                    "compared (ssasr_renut_host50 N16's 512 bytes). In-run A/B 594")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool DeltaOutPrefetchOffKey() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_delta_out_prefetch_off)); });
  return on;
}
// pgr4-nx (2026-12-10, the game thread's host code; the census of e147c on the line, a second: 86,042 deltas, 2.50
// chunks marked, 3.50 compared, 2.37 taken; 2.70 constant groups dirty, 31.4 % the same as the shadow). A compare is a
// device line and a shadow line, both out of the L1 by the next draw (the game's ~5.5 us of code between two draws):
// ~42 ns each, the compares 2.9 % of the main thread. Two of ssasr's choices, measured here, each decided at the
// chain's rebase (DeltaChain::blind, groups_compared: a chain keeps its choice, so the shadow stays whole):
// 596 (renut_marks_blind_take, ssasr_renut_host50 #45): the chunks a setter marked are taken without a compare (a setter
// marks only a new value; one changed back is taken again, which draws the same).
// 597 (renut_groups_uncompared, #5 off): the dirty float constant groups are copied without a compare (and the shadow's
// groups not kept): ~0.85 more groups a delta for the render thread to apply, 2.7 compares fewer here.
REXCVAR_DEFINE_BOOL(renut_marks_blind_take, true, "Renut",
                    "Renut's renderer: the device chunks a setter marked go into the delta without a compare with the "
                    "shadow (ssasr_renut_host50 #45). The same pixels. In-run A/B 596")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// (2026-12-10, e148's balanced A/B, 39 pairs: main thread -0.319 ms (se 0.007), render thread +0.269 ms (se 0.021,
// +1.1 %: it applies the ~0.85 groups a delta the compare left out): off by default, the render thread being the
// frame's.)
REXCVAR_DEFINE_BOOL(renut_groups_uncompared, false, "Renut",
                    "Renut's renderer: a delta's dirty float constant groups are copied without a compare with the "
                    "shadow (ssasr_renut_host50 #5 off for the chain). The same pixels. In-run A/B 597")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool MarksBlindTakeKey() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_marks_blind_take)); });
  return on;
}
bool GroupsUncomparedKey() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_groups_uncompared)); });
  return on;
}
// pgr4-nx (2026-12-10, A/B 601): see QueueDraw's end.
// (e152's balanced A/B, 40 pairs: main thread +0.001 ms (se 0.008): no gain; off by default.)
REXCVAR_DEFINE_BOOL(renut_next_delta_prefetch, false, "Renut",
                    "Renut's renderer: at a draw's end the next draw's delta buffer (four lines) is asked for for "
                    "writing. A hint only. In-run A/B 601")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool NextDeltaPrefetchKey() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_next_delta_prefetch)); });
  return on;
}
// (pgr4-nx pre-learns PGR4's +0x2F80 here; the base learns nothing ahead: ssasr_renut_host50_always_compare names such
// chunks per game.)
uint64_t g_marks_learned = 0;  // under the chain's lock: touch bits compared at every marked delta
// Port 759 (NFSMW-Renut, StevensND, 2026-12-11): it was 8, and the game that writes a ninth lost the marked compare for the
// whole run without a word anyone would see: NFSMW writes 10 (Heritage's start 28.1 fps; 29.0 with all of them
// compared). Each learned chunk is one more line compared a draw, all of them fewer than the 40-odd of the compare without
// marks. The warning has the list to put in the game's toml, where they are compared from the first draw.
REXCVAR_DEFINE_INT32(renut_marks_learn_most, 16, "Renut",
                     "Renut's renderer: with renut_marks_learn, the most device chunks learned before the marked compare "
                     "goes off for the run. The log's list goes in ssasr_renut_host50_always_compare")
    .range(1, 40)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 759 (the same, ff59b489): the compare without marks (the marks off, failed, or a game whose own D3D sets none) took
// every dirty constant group whole. NFSMW's D3D marks far more than it changes: 76 groups a delta, 2.1 of them new;
// compared, 5,064 -> 340 bytes a draw and its render thread 46 -> 36 ms a frame. MarkedDelta has compared them since
// ssasr's #5; now this path does too, under the same choice (DeltaChain::groups_compared), and keeps the shadow's groups.
// A value set and set back around a draw outside the chain needs nothing here: after one the render thread compares every
// group with what it pushed last (draw.cpp, 'tracked').
REXCVAR_DEFINE_BOOL(renut_fallback_groups_compared, true, "Renut",
                    "Renut's renderer: a delta made without the marks takes the dirty float constant groups that differ "
                    "from the last delta's only, as the marked one does (ssasr_renut_host50 #5). The same pixels. false: "
                    "every dirty group, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool FallbackGroupsKey() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_fallback_groups_compared)); });
  return on;
}
// ssasr-nx (2026-11-27, batch 5): at a rebase (the shadow is about to be the whole device again): H32 the shadow's
// place (see DeltaChain::shadow; the device's L1 set of each line known from its host address), and the drawing
// device's slot for H2/H3 (the setters' tags kept out of it) and H31 (a new mark asks for its shadow line).
// ssasr-nx (2026-11-27, the thread batch F1): a rebuilt chunk that differed from the device at a sparse check (a setter
// write the log missed): the log is off for the rest of the run (as a missed mark turns the marks off).
std::atomic<bool> g_setter_log_failed{false};
std::atomic<uint64_t> g_log_chunks{0}, g_log_entries{0}, g_log_overflows{0};

// ssasr-nx (2026-11-27, the thread batch T1): the shadow's place alone (the submit worker's part when it owns the
// shadow: FinishStagedCapture's rebase).
void PlaceShadowBuffer(const u8 *bytes) {
  namespace h50 = ::ssasr::host50;
  DeltaChain &c = g_delta;
  if (h50::On(h50::H(32))) {
    const uintptr_t dev = reinterpret_cast<uintptr_t>(bytes), st = reinterpret_cast<uintptr_t>(c.shadow_storage);
    uintptr_t at = (st & ~uintptr_t(16383)) + ((dev + 8192) & 16383);
    if (at < st)
      at += 16384;
    if (u8 *const placed = reinterpret_cast<u8 *>(at); placed != c.shadow) {
      static bool logged = false;
      if (!logged) {
        logged = true;
        RGPU_INFO("[renut] ssasr batch 5 H32: the delta shadow at L1 offset {:#x} of 16 KB (the device's {:#x}; it "
                  "was {:#x})",
                  at & 16383, dev & 16383, reinterpret_cast<uintptr_t>(c.shadow) & 16383);
      }
      c.shadow = placed;
    }
  }
}
// pgr4-nx (2026-12-11, the main game thread's host code; renut_setter_shadow_prefetch_off, A/B 608): H31 has every
// setter write that changes the drawing device ask for the chain shadow's line of the same offset (the setters' most
// sampled line in e153 after the compare-on-set itself: 0.68 % of the main thread on that prefetch and its pointer).
// With the marks' blind take (596) a setter's chunk is taken without a compare: the shadow line is only written, by
// MarkedDelta's copy, at the draw. On: no such prefetch (the slot left unset). A hint either way.
REXCVAR_DEFINE_BOOL(renut_setter_shadow_prefetch_off, true, "Renut",
                    "Renut's renderer: the setters do not ask for the delta chain shadow's line at each write that "
                    "changes the drawing device (ssasr_renut_host50 H31). A hint only. In-run A/B 608")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool SetterShadowPrefetchOffNow() {
  static std::atomic<int8_t> key_slot{0};  // port 1178
  const bool key = ::rex::LatchedFlag(key_slot, [] { return bool(REXCVAR_GET(renut_setter_shadow_prefetch_off)); });
  return key && banjo::renut_gpu::g_ab_off_plain != 608;
}
// 'staged' (the thread batch T1: the submit worker owns the shadow): the setters' slots only; no setter asks for a
// shadow line (H31's prefetch: the worker's lines, on another core), and the place is the worker's to set.
void PlaceDeltaShadow(u32 device_va, const u8 *bytes, bool staged = false) {
  namespace h50 = ::ssasr::host50;
  DeltaChain &c = g_delta;
  if (!staged)
    PlaceShadowBuffer(bytes);
  const bool marked = MarkedDeltasOn(device_va);
  const u32 slot = native::TouchSlotOf(device_va);
  native::g_chain_tags_apart_slot = marked && h50::On(h50::H(3)) ? slot : ~0u;
  native::g_chain_shadow = staged ? nullptr : c.shadow;
  native::g_chain_prefetch_slot =
      !staged && marked && h50::On(h50::H(31)) && !SetterShadowPrefetchOffNow() ? slot : ~0u;  // (A/B 608)
  // ssasr-nx (2026-11-27, the thread batch F1): the setter log follows the drawing device from its rebase (the shadow
  // is the whole device again: nothing before matters).
  native::g_log_slot = staged && marked && render_thread::SetterLogOn() &&
                               !g_setter_log_failed.load(std::memory_order_relaxed)
                           ? slot
                           : ~0u;
  native::g_setter_log.count = 0;
  native::g_setter_log.overflow = false;
  native::g_log_raw = 0;
  native::SetDrawingDevice(device_va, slot, const_cast<u8 *>(bytes));  // port 1648: the setter line (A/B 610, 612, port 1401)
}
// ssasr-nx (2026-11-26, batch 4, after the console race of 22:50): each touch bit's chunk at compile time (its device
// offset, its delta index, and which one is the short tail chunk). The first form decided fetch-or-tail and short-or-
// whole with branches at every chunk, and compared each before the next one's lines were asked for: CaptureDelta
// took 1.07 ms a frame against the old 40-chunk compare's 0.89. Now the lines of every chunk to compare are asked for
// first, then the compares run with no branch but the loop's own, each result a bit.
struct TouchBitTable {
  u16 at[64] = {};
  u8 chunk[64] = {};
  uint64_t short_bits = 0;
};
constexpr TouchBitTable MakeTouchBitTable() {
  TouchBitTable t{};
  for (u32 b = 0; b < 64; ++b) {
    const u32 i = TouchBitChunk(b);
    if (i >= kDeltaChunks)
      continue;
    t.at[b] = u16(DeltaChunkOffset(i));
    t.chunk[b] = u8(i);
    if (DeltaChunkSize(i) != kDeltaUnitBytes)
      t.short_bits |= uint64_t(1) << b;
  }
  return t;
}
constexpr TouchBitTable kTouchBit = MakeTouchBitTable();
static_assert(std::popcount(kTouchBit.short_bits & kReadTouchBits) <= 1);
// Port 1411 (host code round, 2026-12-27): what the marked delta takes as given of the table above, each checked here for
// this device layout: touch bit b is chunk kTouchFirstChunk + b (the header's bits are the touch bits moved up); a
// chunk's offset is 64 bytes a bit in two rows; the one short chunk is the device's last, behind every other bit, its
// size a constant (its copies are inline, not two memcpy calls with every register saved around them).
constexpr u32 kTouchFirstChunk = TouchBitChunk(0);
constexpr u32 TouchBitOffset(u32 b) {
  return b * kDeltaUnitBytes + (b < kTouchFetchBits ? kDeltaUnreadEnd : kDeltaTailBegin - kTouchFetchBits * kDeltaUnitBytes);
}
constexpr uint64_t kShortTouchBit = kTouchBit.short_bits & kReadTouchBits;
constexpr u32 kShortTouchAt = kShortTouchBit ? kTouchBit.at[std::countr_zero(kShortTouchBit)] : 0;
constexpr u32 kShortTouchBytes = kShortTouchBit ? DeltaChunkSize(kTouchBit.chunk[std::countr_zero(kShortTouchBit)]) : 0;
constexpr bool TouchBitsInRows() {
  for (u32 b = 0; b < 64; ++b) {
    if (!((kReadTouchBits >> b) & 1))
      continue;
    if (kTouchBit.chunk[b] != kTouchFirstChunk + b || kTouchBit.at[b] != TouchBitOffset(b))
      return false;
  }
  return kTouchFirstChunk > 0 && kTouchFirstChunk < 64 &&
         (!kShortTouchBit || (kReadTouchBits & ~kShortTouchBit) < kShortTouchBit);
}
static_assert(TouchBitsInRows(), "a marked delta's header and copies count on it (MarkedDelta)");

// Port 594 (Theft4-NX U45, ffaa3ac, its t4_marked_tail_compare; made general): the device chunks a port's game changes
// with no setter mark or dirty tag, compared at every marked delta. Theft4's GTA IV writes its viewport chunk (0x3140)
// inline and changes 0x3180 (scissor, shaders, predication) unmarked: every console run lost the marked deltas within
// a minute to the sparse check's miss on one of the two, and compared the whole device at every draw after
// (Lines64DifferMask 8.9 % of its game render thread). The check's warning ("device chunk +N (0xN) changed with no
// mark") names the offsets to list here. Only read chunks are taken (another offset: a warning, left out).
static_assert(kReadTouchBits != ~uint64_t(0), "UINT64_MAX marks the always-compare bits as not read yet");
uint64_t ReadAlwaysCompareBits() {
  std::string text = REXCVAR_GET(ssasr_renut_host50_always_compare);
#if defined(NFSMW_MOTOR_BASE)  // nfsmw-nx (2026-12-29): a player's nfsmw.toml keeps an older list: the game's own chunks in any case
  text = text.empty() ? NFSMW_ALWAYS_COMPARE : text + "," NFSMW_ALWAYS_COMPARE;
#endif
  const uint64_t bits = marked_compare::ParseBits(text, kTouchBit.at, kReadTouchBits, [](const std::string &item) {
    RGPU_WARN("[renut] ssasr_renut_host50_always_compare: \"{}\" is not a read chunk's device offset: left out", item);
  });
  if (bits)
    RGPU_INFO("[renut] ssasr_renut_host50_always_compare: {} chunks compared at every marked delta (touch bits "
                "{:016X})", std::popcount(bits), bits);
  return bits;
}
std::atomic<uint64_t> g_always_compare_bits{UINT64_MAX};  // UINT64_MAX: not read yet
std::atomic<uint64_t> g_learned_compare{0};  // ssasr_renut_host50_learn_chunks (MarkMissed)
[[gnu::cold, gnu::noinline]] uint64_t LatchAlwaysCompareBits() {  // port 1410: the first read, not in the capture
  const uint64_t v = ReadAlwaysCompareBits();  // (a late latch on two threads: the same value)
  g_always_compare_bits.store(v, std::memory_order_relaxed);
  return v;
}
[[gnu::always_inline]] inline uint64_t AlwaysCompareBits() {
  uint64_t v = g_always_compare_bits.load(std::memory_order_relaxed);
  if (v == UINT64_MAX) [[unlikely]]
    v = LatchAlwaysCompareBits();
  return v | g_learned_compare.load(std::memory_order_relaxed);
}
// Port 601 (kanelynch-nx, 9d5186f, 2026-12-07, its base handoff; renut_marked_deltas_own_declaration): the XDK's
// SetFVF is guest code (no hook, no setter mark). It builds its declaration inside the device (render/draw.h
// kDeviceOwnDeclarationBegin / End, culdcept-nx's port 213), writes the FVF word next to it, and points the declaration
// word at it with plain stores. The marked compare's check then found a chunk changed with no mark (Kane & Lynch: +0x2FC0,
// about a minute into every run; a PC hardware watchpoint named the XDK's SetFVF) and turned the marked compare off for
// the rest of the run. Now those chunks (the declaration's and the declaration word's) count as tagged once the
// declaration word has pointed at the device's own declaration, for the rest of the run (a SetVertexDeclaration can
// follow a SetFVF before any draw). A check that finds a change only in them before that turns this on instead of the
// marks off. Exact: more chunks compared, never fewer. A game that never uses SetFVF pays one compare of a word a draw.
REXCVAR_DEFINE_BOOL(renut_marked_deltas_own_declaration, true, "Renut",
                    "The marked device compare (ssasr_renut_host50 #2) also compares the device's own vertex "
                    "declaration (the XDK's SetFVF writes it with no setter mark) once a draw has used it, instead of "
                    "turning the marked compare off at the first such change. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr uint64_t MakeOwnDeclarationBits() {
  uint64_t m = 0;
  for (u32 b = 0; b < 64; ++b) {
    const u32 i = TouchBitChunk(b);
    if (i >= kDeltaChunks)
      continue;
    const u32 at = DeltaChunkOffset(i), end = at + DeltaChunkSize(i);
    const bool declaration = at < kDeviceOwnDeclarationEnd && end > kDeviceOwnDeclarationBegin;
    const bool word = at <= d3d::kDeviceOffsetVertexDeclaration && d3d::kDeviceOffsetVertexDeclaration + 4 <= end;
    if (declaration || word)
      m |= uint64_t(1) << b;
  }
  return m & kReadTouchBits;
}
constexpr uint64_t kOwnDeclarationBits = MakeOwnDeclarationBits();
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09): no declaration inside NFSMW's device (draw.h): the declaration word's chunk alone.
static_assert(std::popcount(kOwnDeclarationBits) == 1, "the declaration word's chunk is a read touch chunk");
#else
static_assert(std::popcount(kOwnDeclarationBits) >= 2 && std::popcount(kOwnDeclarationBits) <= 7,
              "the own declaration's chunks and the declaration word's are read touch chunks");
#endif
std::atomic<bool> g_own_declaration_seen{false};
std::atomic<uint64_t> g_own_declaration_learned{0};
std::atomic<int8_t> g_own_declaration_latch{0};
[[gnu::always_inline]] inline bool OwnDeclarationOn() {
#if defined(NFSMW_MOTOR_BASE)
  return false;  // nfsmw-nx: none inside its device
#endif
  return ::rex::LatchedFlag(g_own_declaration_latch,
                            [] { return bool(REXCVAR_GET(renut_marked_deltas_own_declaration)); });
}
// Port 1410 (host code round, 2026-12-27): once a run, so not in the capture every draw runs.
[[gnu::cold, gnu::noinline]] void NoteOwnDeclarationSeen() {
  g_own_declaration_seen.store(true, std::memory_order_relaxed);
  RGPU_INFO("[renut] marked compare: the device's own vertex declaration (SetFVF's) is in use; its chunks are compared "
            "at every draw from now on (renut_marked_deltas_own_declaration)");
}
// The chunks to count as tagged at this draw.
[[gnu::always_inline]] inline uint64_t OwnDeclarationBits(const u8 *bytes, u32 device_va) {
  if (!OwnDeclarationOn())
    return 0;
  if (g_own_declaration_seen.load(std::memory_order_relaxed))
    return kOwnDeclarationBits;
  u32 word;
  std::memcpy(&word, bytes + d3d::kDeviceOffsetVertexDeclaration, 4);
  if (__builtin_bswap32(word) != device_va + kDeviceOwnDeclarationBegin) [[likely]]
    return 0;
  NoteOwnDeclarationSeen();
  return kOwnDeclarationBits;
}
// Port 1412: the chunks every usual delta compares though nothing marked them (AlwaysCompareBits, and the own
// declaration's once it was seen), in one word of the chain's second line, and the declaration word whose sight adds
// the latter: 1 (no guest declaration's address) when it is seen already or the key is off. Under the chain's lock: at
// each rebase, when the word is met and after a check (which may learn chunks).
[[gnu::noinline]] void KeepAlwaysBits(u32 device_va) {
  DeltaChain &c = g_delta;
  const bool on = OwnDeclarationOn(), seen = g_own_declaration_seen.load(std::memory_order_relaxed);
  c.always = AlwaysCompareBits() | (on && seen ? kOwnDeclarationBits : 0);
  c.own_word = on && !seen ? __builtin_bswap32(device_va + kDeviceOwnDeclarationBegin) : 1u;
}
[[gnu::cold, gnu::noinline]] void OwnDeclarationMet(const u8 *bytes) {
  const u32 device_va = native::g_setter_hot.dev_va;  // (a usual draw's: QueueDraw's test)
  (void)OwnDeclarationBits(bytes, device_va);         // (notes it, once)
  KeepAlwaysBits(device_va);
}
// A check's miss in one of those chunks before a draw used it: learnt, not a failure of the marks.
bool OwnDeclarationLearn(u32 b) {
  if (!OwnDeclarationOn() || !((kOwnDeclarationBits >> b) & 1))
    return false;
  g_own_declaration_seen.store(true, std::memory_order_relaxed);
  if (g_own_declaration_learned.fetch_add(1, std::memory_order_relaxed) == 0)
    RGPU_INFO("[renut] marked compare: a change in the device's own vertex declaration found by a check; its chunks are "
              "compared at every draw from now on (renut_marked_deltas_own_declaration)");
  return true;
}

// Port 1272 (MPayne3-nx, maafeu, 2026-12-26): what changed in such a chunk ('now' the device's bytes, 'was' the shadow's),
// for finding the code that wrote it: at most twice a chunk and 64 lines a run.
[[gnu::cold, gnu::noinline]] void LogMissedWords(u32 bit, const u8 *now, const u8 *was) {
  static std::atomic<u8> per_chunk[64] = {};
  static std::atomic<u32> logged{0};
  if (bit >= 64 || per_chunk[bit].load(std::memory_order_relaxed) >= 2 || logged.fetch_add(1, std::memory_order_relaxed) >= 64)
    return;
  per_chunk[bit].fetch_add(1, std::memory_order_relaxed);
  const u32 size = ((kTouchBit.short_bits >> bit) & 1) ? DeltaChunkSize(kTouchBit.chunk[bit]) : kDeltaUnitBytes;
  RGPU_WARN("[renut] device chunk +0x{:X} changed with no mark, its words: {}", kTouchBit.at[bit],
            marked_compare::ChangedWordsText(now, was, size));
}

// Port 594 (BigTheftNX-4 beta 1): a chunk the sparse check found changed with no mark (touch bit 'bit'; the delta that
// found it takes it already). With ssasr_renut_host50_learn_chunks N > 0 it is compared at every delta from now on while
// at most N are learnt; otherwise (or past N) the marked compare goes off for the run, as before. Port 601's own
// declaration chunks first: those are learnt whatever N is.
void MarkMissed(u32 bit, uint64_t marked, const u8 *now, const u8 *was) {
  if (OwnDeclarationLearn(bit))
    return;
  LogMissedWords(bit, now, was);  // port 1272
  // (a miss is rare: the guard's cost too)
  static std::atomic<int64_t> learn_slot{std::numeric_limits<int64_t>::min()};  // port 1178
  const int32_t learn = ::rex::LatchedInt(learn_slot, [] { return REXCVAR_GET(ssasr_renut_host50_learn_chunks); });
  if (learn > 0) {
    const uint64_t b = uint64_t(1) << bit;
    if (marked_compare::LearnFits(g_learned_compare.fetch_or(b, std::memory_order_relaxed), b, learn)) {
      ::ssasr::host50::MarksMissed(kTouchBit.at[bit], marked, true);
      return;
    }
  }
  ::ssasr::host50::MarksMissed(kTouchBit.at[bit], marked);
}

// The chunks of 'bits' that differ from the shadow, as touch bits: every line asked for first, then the compares.
// Port 1411: one copy, called with bits to compare only (with the marks' blind take most deltas have none).
[[gnu::noinline]] uint64_t DifferingChunks(uint64_t bits, const u8 *bytes, const u8 *shadow, bool neon) {
  for (uint64_t m = bits; m; m &= m - 1) {
    const u32 at = kTouchBit.at[std::countr_zero(m)];
    __builtin_prefetch(bytes + at);
    __builtin_prefetch(shadow + at);
  }
  uint64_t differ = 0;
  for (uint64_t m = bits & ~kTouchBit.short_bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b];
    differ |= uint64_t(banjo::renut_gpu::Line64Differs(bytes + at, shadow + at, neon)) << b;
  }
  for (uint64_t m = bits & kTouchBit.short_bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b];
    differ |= uint64_t(ShortChunkDiffers(bytes + at, shadow + at, DeltaChunkSize(kTouchBit.chunk[b]))) << b;
  }
  return differ;
}

// The dirty groups of one stage (bit 63 - group) whose bytes differ from the shadow's.
inline uint64_t ChangedGroups(uint64_t dirty, const u8 *bytes, const u8 *shadow, u32 base, bool neon) {
  // ssasr-nx (2026-11-27, loads batch M8): every line asked for first, then the compares (DifferingChunks' way): the
  // two compare loops (vertex and pixel constants) were 42 samples on their loads in loadsA, 0.8 % of the game thread,
  // ~12.5 dirty groups a delta, two lines each, each load waited for before the next group's address was worked out.
  if (dirty & (dirty - 1)) {
    for (uint64_t m = dirty; m; m &= m - 1) {
      const u32 at = base + (63 - u32(std::countr_zero(m))) * kDeltaUnitBytes;
      __builtin_prefetch(bytes + at);
      __builtin_prefetch(shadow + at);
    }
  }
  uint64_t changed = 0;
  for (uint64_t m = dirty; m; m &= m - 1) {
    const u32 bit = u32(std::countr_zero(m));
    const u32 at = base + (63 - bit) * kDeltaUnitBytes;
    changed |= uint64_t(banjo::renut_gpu::Line64Differs(bytes + at, shadow + at, neon)) << bit;
  }
  return changed;
}

// pgr4-nx (2026-12-10, renut_marks_learn): a chunk the sparse check found changed with no mark, compared from now on.
[[gnu::cold, gnu::noinline]] void LearnMarkMiss(u32 bit, uint64_t marks) {
  g_marks_learned |= uint64_t(1) << bit;
  g_delta.learned = g_marks_learned;  // (the chain's copy: under its lock, as this)
  const int learned = std::popcount(g_marks_learned);
  static std::atomic<int64_t> most_slot{std::numeric_limits<int64_t>::min()};  // port 1178
  const int most = ::rex::LatchedInt(most_slot, [] { return REXCVAR_GET(renut_marks_learn_most); });
  RGPU_WARN("[renut] renut_marks_learn: device chunk +{} (0x{:X}) changed with no mark (marks {:016X}): compared at "
            "every marked delta from now on ({} chunks learned of {}){}. For the game's toml: "
            "ssasr_renut_host50_always_compare = \"{}\"",
            kTouchBit.at[bit], kTouchBit.at[bit], marks, learned, most,
            learned > most ? "; too many: the marked compare is off for the rest of the run" : "",
            marked_compare::ListText(AlwaysCompareBits() | g_marks_learned, kTouchBit.at));
  if (learned > most)
    ::ssasr::host50::g_marks_failed.store(true, std::memory_order_relaxed);
}

// Port 1812 (renut_direct): DeltaChain::stale while the shadow has nothing of the device since the rebase. A draw's chunks are of the read ones
// alone, so no number of draws makes this value out of another.
constexpr uint64_t kStaleWhole = ~uint64_t(0);
static_assert(~kReadTouchBits != 0);
// ... and the device as it was at the chain's last draw, for who only compares with it: the shadow, or the copy it is behind.
[[gnu::always_inline]] inline const u8 *LastDevice(const DeltaChain &c) { return c.direct && c.stale ? g_delta_device : c.shadow; }

// Port 1410 (host code round, 2026-12-27): MarkedDelta's sparse check (every 256th delta by default, every one with
// ssasr_renut_host50_verify), a function of its own: its compares and its reports lay in the middle of the way every
// draw takes. 'named': the chunks the delta compared or took already; 'marked': the tagged and touched ones, for the
// report. The missed chunks. The same steps in the same order.
[[gnu::cold, gnu::noinline]] uint64_t CheckUnmarked(uint64_t named, uint64_t marked, const u8 *bytes, bool neon) {
  namespace h50 = ::ssasr::host50;
  const DeltaChain &c = g_delta;
  if (h50::CensusOn())
    h50::Add(h50::kMarkChecks);
  const u8 *const last = LastDevice(c);
  const uint64_t missed = DifferingChunks(kReadTouchBits & ~named, bytes, last, neon);
  for (uint64_t m = missed; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u8 *const now = bytes + kTouchBit.at[b], *const was = last + kTouchBit.at[b];  // port 1272
    if (c.learn && !h50::VerifyOn()) {  // pgr4-nx (2026-12-10): compared from now on, the marks kept on
      LogMissedWords(b, now, was);
      LearnMarkMiss(b, marked);
    } else {
      MarkMissed(b, marked, now, was);  // port 594 (its own learning, ports 594 / 601)
    }
  }
  if (missed)
    DrawHotMarksFailed();  // pgr4-nx (A/B 606): LearnMarkMiss or MarksMissed may have turned the marks off
  return missed;
}

// Port 1410: a marked delta's buffer to a bigger size (seldom: a pooled capture keeps its buffer).
// (port 1412: and measured here at once, so that a usual draw needs not know whether it grew)
[[gnu::cold, gnu::noinline]] void GrowDeltaOut(DrawCapture *capture, u32 size) {
  std::vector<u8> &out = capture->state;
  GrowWithRoom(out, size, 2048);
  // renut-ultimate (A/B 748): to its capacity at once, so later deltas fill no zeros
  out.resize(g_host_round.lazy_resize ? out.capacity() : size);
  CapturePool::Measure(*capture);
}

// Port 1633 (host code round 2, 2026-12-27): the noted chunks among 'bits' into the shadow, from the records they were sent in: those lie
// unchanged in the stream's memory until it is given out again (DrawStream::More, before which all are fetched). From here on the
// shadow is what it was when every draw wrote it. With renut_draw_stream_verify it was written too, and the two are compared.
// Port 1800: in direct mode they are in the renderer's copy of the device: no draw of the chain is waiting while anything is stale (the
// first one that has to wait settles the shadow for its own compare), so nobody writes the copy now.
// Port 1815: where the draws are held as records, those are run first.
[[gnu::cold, gnu::noinline]] void SettleShadowFromCopy() {
  DeltaChain &c = g_delta;
  if (!c.stale)
    return;
  if (c.holds) {
    render_thread::FinishHeld();
    ++g_held_settles;
    ++g_held_settled;
  }
  if (c.stale == kStaleWhole) {  // port 1812: nothing of it since the rebase
    std::memcpy(c.shadow, g_delta_device, d3d::kDeviceSnapshotSize);
    c.stale = c.StaleGroups() = 0;
    return;
  }
  for (uint64_t bits = std::exchange(c.stale, 0); bits; bits &= bits - 1) {
    const uint64_t bit = bits & (0 - bits);
    const u32 at = TouchBitOffset(u32(std::countr_zero(bits)));
    std::memcpy(c.shadow + at, g_delta_device + at, bit == kShortTouchBit ? kShortTouchBytes : kDeltaUnitBytes);
  }
  for (uint64_t m = std::exchange(c.StaleGroups(), 0); m; m &= m - 1)  // (port 1811: of both stages: the other's is the same bytes or stale too)
    for (const u32 base : {kDeltaVertexF, kDeltaPixelF}) {
      const u32 at = base + (63 - u32(std::countr_zero(m))) * kDeltaUnitBytes;
      std::memcpy(c.shadow + at, g_delta_device + at, kDeltaUnitBytes);
    }
}
[[gnu::noinline]] void SettleShadow(uint64_t bits) {
  DeltaChain &c = g_delta;
  if (c.direct) [[likely]]
    return SettleShadowFromCopy();
  bits &= c.stale;
  c.stale &= ~bits;
  for (; bits; bits &= bits - 1) {
    const u32 b = u32(std::countr_zero(bits));
    const u8 *const last = g_draw_stream.Written(c.sent[b]);
    u8 *const was = c.shadow + TouchBitOffset(b);
    if (c.stream_verify) [[unlikely]] {
      g_stream_checked.fetch_add(1, std::memory_order_relaxed);
      if (std::memcmp(was, last, kDeltaUnitBytes) && g_stream_differ.fetch_add(1, std::memory_order_relaxed) < 16)
        RGPU_WARN("[renut] renut_draw_stream_verify: device chunk +0x{:X}, noted in the draw stream, is not what was sent", TouchBitOffset(b));
    }
    std::memcpy(was, last, kDeltaUnitBytes);
  }
}

// Port 1411: a stage's dirty groups that differ from the shadow's, into the delta and the shadow (one copy of the pass
// for both stages; 'neon': banjo_renut_neon_compare).
[[gnu::cold, gnu::noinline]] delta_write::Groups TakeChangedGroupsPlain(uint64_t dirty, const u8 *now, u8 *was, u8 *to) {
  return delta_write::WriteChangedGroups<false>(dirty, now, was, to);
}
[[gnu::always_inline]] inline delta_write::Groups TakeChangedGroups(uint64_t dirty, const u8 *now, u8 *was, u8 *to,
                                                                   bool neon, bool asked = false) {
  if (!neon) [[unlikely]]
    return TakeChangedGroupsPlain(dirty, now, was, to);
  return delta_write::WriteChangedGroups<true>(dirty, now, was, to, asked);
}
// ... and all of them, with no compare and no shadow (renut_groups_uncompared, A/B 597).
[[gnu::noinline]] u8 *CopyDirtyGroups(uint64_t dirty, const u8 *now, u8 *to) {
  while (dirty) {  // in group order (bit 63 - group: the highest bit first), as ForEachGroupRun gives them
    const u32 group = u32(std::countl_zero(dirty));
    std::memcpy(to, now + group * kDeltaUnitBytes, kDeltaUnitBytes);
    to += kDeltaUnitBytes;
    dirty &= ~((uint64_t(1) << 63) >> group);
  }
  return to;
}

// Port 1412 (host code round, 2026-12-27): the two stages' changed groups in one call, the vertex shader's first, their
// masks written into the delta's header there: a call a stage had its caller keep a dozen registers around each.
// (port 1633: in line in QueuePlainDraw)
[[gnu::always_inline]] inline u8 *TakeChangedStagesHere(uint64_t vs, uint64_t ps, const u8 *bytes, u8 *shadow, u8 *to,
                                                        DeltaHeader *header, bool neon, bool asked = false) {
  if (vs) [[likely]] {
    const delta_write::Groups g = TakeChangedGroups(vs, bytes + kDeltaVertexF, shadow + kDeltaVertexF, to, neon, asked);
    to = g.to;
    vs = g.taken;
  }
  if (ps) {
    const delta_write::Groups g = TakeChangedGroups(ps, bytes + kDeltaPixelF, shadow + kDeltaPixelF, to, neon, asked);
    to = g.to;
    ps = g.taken;
  }
  header->vs = vs;
  header->ps = ps;
  return to;
}
[[gnu::noinline]] u8 *TakeChangedStages(uint64_t vs, uint64_t ps, const u8 *bytes, u8 *shadow, u8 *to,
                                        DeltaHeader *header, bool neon) {
  return TakeChangedStagesHere(vs, ps, bytes, shadow, to, header, neon);
}

// Port 1412: the sparse check at a usual delta ('named': tagged or touched). The own declaration's chunks are reported as
// marked once seen, as the general way has them among the tagged; the check may learn chunks: the kept word anew.
[[gnu::cold, gnu::noinline]] uint64_t CheckUnmarkedUsual(uint64_t named, uint64_t always, const u8 *bytes) {
  const u32 device_va = native::g_setter_hot.dev_va;  // (a usual draw's: QueueDraw's test)
  const uint64_t take = CheckUnmarked(named | always, named | OwnDeclarationBits(bytes, device_va), bytes, true);
  KeepAlwaysBits(device_va);
  return take;
}
// Port 1633: the same when the stream's count of its draws says it is due, and when it is due next.
[[gnu::cold, gnu::noinline]] uint64_t CheckUnmarkedStream(uint64_t named, uint64_t always, const u8 *bytes) {
  if (!g_delta.direct)  // port 1812: (there the check reads the copy that has them: LastDevice)
    SettleShadow(~uint64_t(0));
  else if (g_delta.holds)  // port 1815
    render_thread::FinishHeld();
  g_delta.check_at = g_delta.stream_draws + u32(g_draw_hot.mark_check);
  return CheckUnmarkedUsual(named, always, bytes);
}

// Port 1630: where the delta goes: a pooled capture's buffer, grown when it is too small for the most it may take, or the
// stream's record, which has room for the largest. Returns its bytes.
struct CapturePlace {
  static constexpr bool kStream = false;
  DrawCapture *capture;
  [[gnu::always_inline]] inline u8 *Begin(uint64_t take, uint64_t vs, uint64_t ps) const {
    const u32 room = u32(sizeof(DeltaHeader)) + delta_write::PopCount3(take, vs, ps) * kDeltaUnitBytes;
    auto &out = capture->state;
    NoteGrow(kGrowMarked, out.capacity(), room);  // ssasr-nx (the malloc census)
    if (out.size() < room) [[unlikely]]  // (a capacity below 'room' is a size below it too)
      GrowDeltaOut(capture, room);
    return out.data();
  }
};
// Port 1633: 'kPlain': QueuePlainDraw's, which holds that PlainLooks has nothing (the chunks always noted, the constants' pass in line).
template <bool kPlainDraw>
struct StreamPlace {
  static constexpr bool kStream = true, kPlain = kPlainDraw;
  u8 *at;
  [[gnu::always_inline]] inline u8 *Begin(uint64_t, uint64_t, uint64_t) const { return at; }
};

// Port 1633: the stream's other two forms of the chunks: written to the shadow as well, for the verify (noted besides) or for the off
// half of its A/B (not noted).
[[gnu::cold, gnu::noinline]] u8 *CopyAndNote(DeltaChain &c, uint64_t bits, const u8 *bytes, u8 *to) {
  u8 *const end = delta_write::WriteChunks(bits, bytes, c.shadow, to, [](u32 b) { return TouchBitOffset(b); });
  for (; bits; bits &= bits - 1, to += kDeltaUnitBytes)
    c.sent[std::countr_zero(bits)] = u32(reinterpret_cast<uintptr_t>(to));
  return end;
}
// ... and its counts since the last report, added to the pool's.
void TakeStreamSizes(DeltaChain &c, uint64_t &draws) {
  draws = c.stream_draws - c.stream_told;
  if (c.direct) {  // port 1811: they went by no stream, and the word is another: a delta with nothing copied but its header each
    c.stream_told = c.stream_draws;
    c.deltas += draws;
    c.bytes += draws * sizeof(DeltaHeader);
    if (c.holds) {  // port 1815: (what their records took of the stream, less each one's head)
      const uint64_t from = std::exchange(c.held_from, g_draw_stream.head());
      c.bytes += std::max(c.held_from - from, draws * (sizeof(StreamDraw) + sizeof(DeltaHeader))) - draws * (sizeof(StreamDraw) + sizeof(DeltaHeader));
    }
    return;
  }
  const uint64_t all = u32(c.stream_sizes), before_groups = c.stream_sizes >> 32;  // (units of 32 bytes; the header is one)
  c.deltas += draws;
  c.bytes += all * 32;
  c.chunks += (before_groups - draws + c.stream_shorts) / 2;
  c.groups += (all - before_groups) / 2;
  c.stream_told = c.stream_draws;
  c.stream_sizes = 0;
  c.stream_shorts = 0;
}

// Port 1412 (host code round, 2026-12-27): 'kUsual': the chain's usual way holds (DeltaChain::usual_va, KeepUsualWay's
// conditions), so none of its switches is read here: each has the value named beside it. The same steps in the same
// order.
template <bool kUsual, typename Place>
[[gnu::always_inline]] inline u32 MarkedDelta(u32 device_va, d3d::Device *device, const u8 *bytes, const Place place) {
  namespace h50 = ::ssasr::host50;
  // ssasr-nx (2026-11-27, batch 5 N16): the delta's buffer (grown only: the pooled capture's last delta and more) fetched
  // for writing while the chunks are compared: the render thread read it last, on another core, and the push's release
  // (stlr) waits for every store before it, these misses among them. Up to 512 bytes (a delta is ~460 on average).
  if constexpr (!kUsual) {
    if (g_delta.out_prefetch) {  // pgr4-nx (2026-12-10, A/B 594): N16, decided at the chain's rebase
      const u8 *const out_data = place.capture->state.data();
      const size_t ahead = std::min<size_t>(place.capture->state.capacity(), 512);
      for (size_t k = 0; k < ahead; k += 64)
        __builtin_prefetch(out_data + k, 1);
    }
  }
  DeltaChain &c = g_delta;
  const bool neon = kUsual || NeonCompareOn();
  // renut-ultimate (A/B 726): the drawing device's touch slot from the setter line (PlaceDeltaShadow's, cleared when a
  // device is made at its address), not the touch map's lookup: the same slot.
  const native::SetterHot &sh = native::g_setter_hot;
  const uint64_t touched = native::TakeMarks(kUsual || (g_host_round.marks_slot && device_va && device_va == sh.dev_va)
                                                 ? native::g_touch[sh.dev_slot]
                                                 : DeltaMarksOf(device_va)) &
                           kReadTouchBits;
  const uint64_t tag_states = d3d::PendingMask(device, 2), tag_fetch = d3d::PendingMask(device, 3),
                 tag_misc = d3d::PendingMask(device, 4);
  uint64_t tagged = native::TagChunks(tag_states, tag_fetch, tag_misc, kUsual || g_host_round.tags_off) & kReadTouchBits;
  if constexpr (kUsual) {  // (port 1412: the own declaration's chunks are among c.always once seen)
    u32 word;
    std::memcpy(&word, bytes + d3d::kDeviceOffsetVertexDeclaration, 4);
    if (word == c.own_word) [[unlikely]]
      OwnDeclarationMet(bytes);
  } else {
    tagged |= OwnDeclarationBits(bytes, device_va);  // port 601; renut-ultimate (A/B 728): tags_off
  }
  const uint64_t vs = c.vs | d3d::PendingVertexGroups(device);
  const uint64_t ps = c.ps | d3d::PendingPixelGroups(device);
  // Port 1841 (host code round 2, 2026-12-27; in-run A/B 1272): the shadow's lines of these groups asked for here, in front of the chunks and the
  // header, not right before the groups are compared with them, where the first ones were still on their way (12 of a plain draw's 116 samples).
  bool asked = false;
  if constexpr (Place::kStream) {
    if (Place::kPlain && (sh.round4 & native::kRound4AskGroups)) [[likely]] {
      asked = true;
      delta_write::AskGroups(vs, c.shadow + kDeltaVertexF);
      delta_write::AskGroups(ps, c.shadow + kDeltaPixelF);
    }
  }
  c.vs = c.ps = 0;
  native::ClearDeviceMasks(device);
  const bool blind = kUsual || c.blind;  // pgr4-nx (A/B 596): #45, or the key, decided at the chain's rebase
  const uint64_t blind_take = blind ? touched : 0;
  const uint64_t always = kUsual ? c.always : AlwaysCompareBits();  // port 594 (ssasr_renut_host50_always_compare)
  const uint64_t learned = kUsual ? 0 : c.learned;  // pgr4-nx (2026-12-10, renut_marks_learn: 0 with it off)
  const uint64_t compare = ((tagged | touched | always) & ~blind_take) | learned;
  uint64_t take = blind_take;
  // (seldom in the console's profile: the setters mark, and a marked chunk is taken unseen)
  if (compare) [[unlikely]] {
    if constexpr (Place::kStream)
      SettleShadow(compare);  // port 1633
    take |= DifferingChunks(compare, bytes, c.shadow, neon);
  }
  // The check: the chunks nothing named compared too (each a change the marks missed: taken, and counted).
  // pgr4-nx (A/B 606): the period, the verify switch and the count from the draw's line (QueueDraw read it)
  // Port 1633: a draw by the stream has its own count, which is the report's too: its check after as many of them.
  if constexpr (Place::kStream) {
    if (++c.stream_draws == c.check_at) [[unlikely]]
      take |= CheckUnmarkedStream(tagged | touched, always, bytes);
  } else {
    DrawHot &hot = g_draw_hot;
    const bool hot_on = kUsual || hot.on;
    const int every = hot_on ? hot.mark_check : h50::MarkCheckEvery();
    u32 &marked_count = hot_on ? hot.marked_deltas : g_marked_deltas;
    const bool check = (!kUsual && (g_capture_full_check || (hot_on ? hot.verify : h50::VerifyOn()))) ||
                       ((kUsual || every > 0) && ++marked_count >= u32(every));
    if (check) [[unlikely]] {
      marked_count = 0;
      take |= kUsual ? CheckUnmarkedUsual(tagged | touched, always, bytes)
                     : CheckUnmarked(tagged | touched | always | learned, tagged | touched, bytes, neon);
    }
  }
  if (h50::CensusOn())
    h50::NoteTags(tag_states, tag_fetch, tag_misc, take & ~touched);  // N13
  // The delta, written in place: the header, the chunks in their order, the groups (the vertex shader's first, each
  // stage's from group 0: ForEachGroupRun's order, which the render thread reads).
  // Port 1411 (host code round, 2026-12-27; delta_write.h, tools/tests/delta_write_test.cpp): the groups are compared and
  // copied in one pass, so the room is for every dirty group (which of them differ is not known yet); the header's bits
  // are the touch bits moved up; the short chunk is behind the loop, its size a constant. The same bytes.
  // Grown only, never shrunk: resize() fills what it adds with zeros a byte at a time (seen in the console profile),
  // and nothing reads a delta capture's size (the header says what follows; HeldBytes counts the capacity).
  u8 *const begin = place.Begin(take, vs, ps);  // (port 1630)
  u8 *const shadow = c.shadow;
  u8 *to = begin + sizeof(DeltaHeader);
  const uint64_t whole = take & ~kShortTouchBit;
  const auto offset = [](u32 b) { return TouchBitOffset(b); };
  if constexpr (Place::kStream) {  // port 1633
    if (Place::kPlain || !(c.stream_verify || c.shadow_copied)) [[likely]]
      to = delta_write::WriteChunksNoted(whole, bytes, c.sent, to, offset);
    else
      to = CopyAndNote(c, whole, bytes, to);
    if (Place::kPlain || !c.shadow_copied) [[likely]]
      c.stale |= whole;
  } else {
    to = delta_write::WriteChunks(whole, bytes, shadow, to, offset);
  }
  if constexpr (kShortTouchBit != 0) {
    if (take & kShortTouchBit) {
      if constexpr (Place::kStream)
        ++c.stream_shorts;
      std::memcpy(shadow + kShortTouchAt, bytes + kShortTouchAt, kShortTouchBytes);
      std::memcpy(to, bytes + kShortTouchAt, kShortTouchBytes);
      to += kShortTouchBytes;
    }
  }
  const u8 *const groups_begin = to;
  // The header's chunk bits and the chunks' count now, the groups' masks behind their pass (port 1412: less to keep
  // over its call).
  DeltaHeader *const header = new (begin) DeltaHeader;
  const delta_write::ChunkBits chunk_bits = delta_write::ChunkBitsOf(take, kTouchFirstChunk);
  header->chunks[0] = chunk_bits.word[0];
  header->chunks[1] = chunk_bits.word[1];
  if constexpr (Place::kStream) {  // port 1633: the same, counted in two words (h50's census is not on on the usual way)
    to = Place::kPlain ? TakeChangedStagesHere(vs, ps, bytes, shadow, to, header, true, asked)
                       : TakeChangedStages(vs, ps, bytes, shadow, to, header, true);
    const u32 size = u32(to - begin);
    c.stream_sizes += (uint64_t(groups_begin - begin) << 27) + (size >> 5);
    return size;
  }
  // (every chunk is 64 bytes but the last one, which is short: the bytes give their count)
  const u32 chunks = u32(groups_begin - begin - sizeof(DeltaHeader) + kDeltaUnitBytes - 1) / kDeltaUnitBytes;
  c.chunks += chunks;
  ++c.deltas;
  if constexpr (!kUsual)
    ++c.general;  // port 1568
  if (kUsual || c.groups_compared) [[likely]] {  // pgr4-nx (A/B 597): #5, decided at the chain's rebase
    to = TakeChangedStages(vs, ps, bytes, shadow, to, header, neon);
  } else {
    header->vs = vs;
    header->ps = ps;
    to = CopyDirtyGroups(vs, bytes + kDeltaVertexF, to);
    to = CopyDirtyGroups(ps, bytes + kDeltaPixelF, to);
  }
  const u32 size = u32(to - begin);
  const u32 groups = u32(to - groups_begin) / kDeltaUnitBytes;
  c.bytes += size;
  c.groups += groups;
  if (h50::CensusOn()) {
    h50::Add(h50::kDeltas);
    h50::Add(h50::kChunksMarked, uint64_t(std::popcount(tagged | touched)));
    h50::Add(h50::kChunksCompared, uint64_t(std::popcount(compare)));
    h50::Add(h50::kChunksTaken, chunks);
    h50::Add(h50::kChunksTakenBlind, uint64_t(std::popcount(blind_take)));
    if (!(tagged | touched | vs | ps))
      h50::Add(h50::kEmptyDeltas);
    h50::Add(h50::kGroupsDirty, uint64_t(std::popcount(vs) + std::popcount(ps)));
    h50::Add(h50::kGroupsSame, uint64_t(std::popcount(vs) + std::popcount(ps)) - groups);
    h50::Add(h50::kDeltaBytes, size);
  }
  return size;
}

// ---------------------------------------------------------------------------
// ssasr-nx (2026-11-27, the thread batch T1 / T3 / T21 / T22; out/thread_plan.md): with the submit worker
// (render_thread.cpp, ssasr_submit_worker) the chain's shadow is the worker's. The game thread stages a delta: a header
// with its masks, the chunks it names raw (touch-bit order) and its dirty constant groups raw (group order), with no
// compare and no shadow; the worker's FinishStagedCapture compares them with the shadow, keeps the shadow, and
// compacts the buffer in place into the delta the render thread reads (DeltaHeader, the chunks and groups taken):
// byte for byte what MarkedDelta or the compare of every read chunk would have written, the compares made before any
// shadow update as there. A rebase stages the whole device as before; the worker places the shadow and copies it in.
// The order is the chain's: its captures are queued in the order they are made (a deferred one under the chain's
// lock before the next draw of its device), and the worker takes them in queue order.
// ---------------------------------------------------------------------------
struct StageHeader {
  uint64_t compare = 0;  // touch bits compared with the shadow (taken if they differ)
  uint64_t blind = 0;    // touch bits taken without a compare (#45)
  uint64_t check = 0;    // touch bits of the sparse check (compared; a difference is a missed mark, taken)
  uint64_t vs = 0, ps = 0;  // the dirty groups staged (bit 63 - group), the vertex stage's first
  uint64_t marked = 0;      // tagged | touched (MarksMissed's report)
  // ssasr-nx (2026-11-27, the thread batch F1): of the bits above, those the worker rebuilds from its shadow and the
  // setter log (no raw bytes staged), and of those, the ones staged raw as well for the sparse check (the rebuilt chunk
  // compared with the device's).
  uint64_t log = 0;
  uint64_t logcheck = 0;
  uint32_t groups_compared = 0;
  uint32_t log_count = 0;  // F1: the log entries staged after the raw chunks
  uint64_t pad[3] = {};
};
static_assert(sizeof(StageHeader) == 96 && sizeof(StageHeader) >= sizeof(DeltaHeader),
              "the staged chunks start at or after the delta's: the compaction never writes ahead of what it reads");
// The bytes a touch bit's chunk takes (the short tail chunk's own size).
[[gnu::always_inline]] inline u32 TouchChunkBytes(u32 b) {
  return ((kTouchBit.short_bits >> b) & 1) ? DeltaChunkSize(kTouchBit.chunk[b]) : kDeltaUnitBytes;
}
[[gnu::always_inline]] inline u32 TouchBitsBytes(uint64_t bits) {
  u32 n = u32(std::popcount(bits & ~kTouchBit.short_bits)) * kDeltaUnitBytes;
  for (uint64_t m = bits & kTouchBit.short_bits; m; m &= m - 1)
    n += DeltaChunkSize(kTouchBit.chunk[std::countr_zero(m)]);
  return n;
}
std::atomic<uint64_t> g_staged_deltas{0}, g_staged_bytes{0}, g_staged_chunks{0}, g_staged_groups{0};

// Staging is on: the submit worker and the narrow chunk list (the read chunks are the 64 touch bits). (A staged
// capture is never held as a tile twin: TakeTwinCapture.)
bool StagingOn() {
  static std::atomic<int8_t> on_latch{0};  // port 459: latched without a guard
  const bool on = ::rex::LatchedFlag(on_latch, [&] { return bool(render_thread::SubmitWorkerOn() && DeltasNarrowOn()); });
  return on;
}

// Port 676 (prototype-nx, 2026-12-04, run61: 36 % of MarkedStage's samples on the loads of the dirty float constant
// groups, which nothing asked for ahead): their lines asked for too, before the header and the chunks are copied. A
// prefetch changes no byte staged; false: the chunks' lines only, as before.
REXCVAR_DEFINE_BOOL(prototype_stage_const_prefetch, true, "Banjo/Enhancements",
                    "Port 676 (prototype-nx): the staged capture's dirty float constant groups are prefetched with "
                    "the chunks' lines (no byte differs). false: the chunks only, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool StageConstPrefetchOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(prototype_stage_const_prefetch)); });
  return on;
}

// The game thread's part: the header and the raw bytes into the capture's state (grown only, as MarkedDelta's). F1
// (sh.log): the chunks rebuilt from the log are not copied; the log's entries that touch them follow the raw chunks
// (the setter log is then empty for the next draw: the caller's), and the state is grown to the finished delta's most
// so that the worker never grows it.
[[gnu::hot]] void StageChunks(DrawCapture *capture, const u8 *bytes, StageHeader &sh) {
  const uint64_t bits = sh.compare | sh.blind | sh.check;
  const uint64_t raw = (bits & ~sh.log) | sh.logcheck;
  const u32 groups_bytes = u32(std::popcount(sh.vs) + std::popcount(sh.ps)) * kDeltaUnitBytes;
  u32 log_count = 0;
  if (sh.log) {
    const native::SetterLog &l = native::g_setter_log;
    for (u32 k = 0; k < l.count; ++k) {
      const native::SetterLogEntry &e = l.entry[k];
      if ((native::TouchBit(e.offset) | native::TouchBit(e.offset + e.size - 1u)) & sh.log)
        ++log_count;
    }
  }
  sh.log_count = log_count;
  const u32 size = u32(sizeof(StageHeader)) + TouchBitsBytes(raw) + log_count * u32(sizeof(native::SetterLogEntry)) +
                   groups_bytes;
  const u32 finished_most = sh.log ? u32(sizeof(DeltaHeader)) + TouchBitsBytes(bits) + groups_bytes : 0;
  // Every line asked for first (DifferingChunks' way), then the copies.
  for (uint64_t m = raw; m; m &= m - 1)
    __builtin_prefetch(bytes + kTouchBit.at[std::countr_zero(m)]);
  if (StageConstPrefetchOn()) [[likely]] {  // port 676
    for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
      for (uint64_t m = dirty; m;) {
        const u32 group = u32(std::countl_zero(m));
        __builtin_prefetch(bytes + base + group * kDeltaUnitBytes);
        m &= ~(uint64_t(1) << (63 - group));
      }
    }
  }
  auto &out = capture->state;
  NoteGrow(kGrowStaged, out.capacity(), std::max(size, finished_most));  // ssasr-nx (the malloc census)
  GrowWithRoom(out, std::max(size, finished_most), 2048);
  if (out.size() < std::max(size, finished_most))
    out.resize(std::max(size, finished_most));
  u8 *const begin = out.data();
  std::memcpy(begin, &sh, sizeof(sh));
  u8 *to = begin + sizeof(StageHeader);
  for (uint64_t m = raw; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b];
    if (!((kTouchBit.short_bits >> b) & 1)) [[likely]] {
      std::memcpy(to, bytes + at, kDeltaUnitBytes);
      to += kDeltaUnitBytes;
    } else {
      const u32 csize = DeltaChunkSize(kTouchBit.chunk[b]);
      std::memcpy(to, bytes + at, csize);
      to += csize;
    }
  }
  if (log_count) {
    const native::SetterLog &l = native::g_setter_log;
    for (u32 k = 0; k < l.count; ++k) {
      const native::SetterLogEntry &e = l.entry[k];
      if ((native::TouchBit(e.offset) | native::TouchBit(e.offset + e.size - 1u)) & sh.log) {
        std::memcpy(to, &e, sizeof(e));
        to += sizeof(e);
      }
    }
  }
  for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
    for (uint64_t m = dirty; m;) {
      const u32 group = u32(std::countl_zero(m));
      std::memcpy(to, bytes + base + group * kDeltaUnitBytes, kDeltaUnitBytes);
      to += kDeltaUnitBytes;
      m &= ~(uint64_t(1) << (63 - group));
    }
  }
  capture->staged = true;
  capture->snapshot = SnapshotKind::Delta;
  capture->delta_bytes = 0;  // pgr4-nx (A/B 519): finished on the submit worker, its length not known here
  if (::ssasr::host50::On(::ssasr::host50::N(60)))  // ssasr-nx (2026-11-28): the next draw's buffer, for writing
    g_capture_pool.PrefetchNextStateForWrite(1536);
}

// MarkedDelta's game-thread half: its masks worked out and cleared exactly as there, the bytes staged.
// (port 1410: noinline, this and CompareAllStage: only with ssasr_submit_worker, and then a call a draw)
[[gnu::hot, gnu::noinline]] void MarkedStage(u32 device_va, d3d::Device *device, const u8 *bytes, DrawCapture *capture) {
  namespace h50 = ::ssasr::host50;
  if (h50::On(h50::N(16)) && !h50::On(h50::N(60))) {  // MarkedDelta's N16 (N60 asked for these lines a draw ago)
    const u8 *const out_data = capture->state.data();
    const size_t ahead = std::min<size_t>(capture->state.capacity(), 512);
    for (size_t k = 0; k < ahead; k += 64)
      __builtin_prefetch(out_data + k, 1);
  }
  DeltaChain &c = g_delta;
  const uint64_t touched = native::TakeMarks(DeltaMarksOf(device_va)) & kReadTouchBits;
  const uint64_t st = d3d::PendingMask(device, 2), ft = d3d::PendingMask(device, 3),
                 mt = d3d::PendingMask(device, 4);  // (N18's census reads them after the clear below)
  const uint64_t tagged =
      (native::TagChunks(st, ft, mt) & kReadTouchBits) | OwnDeclarationBits(bytes, device_va);  // port 601
  const uint64_t vs = c.vs | d3d::PendingVertexGroups(device);
  const uint64_t ps = c.ps | d3d::PendingPixelGroups(device);
  c.vs = c.ps = 0;
  native::ClearDeviceMasks(device);
  const uint64_t blind_take = h50::On(45) ? touched : 0;
  const uint64_t always = AlwaysCompareBits();  // port 594 (ssasr_renut_host50_always_compare)
  StageHeader sh;
  sh.compare = (tagged | touched | always) & ~blind_take;
  sh.blind = blind_take;
  const int every = h50::MarkCheckEvery();
  bool check_draw = false;
  if (g_capture_full_check || h50::VerifyOn() || (every > 0 && ++g_marked_deltas >= u32(every))) {
    g_marked_deltas = 0;
    if (h50::CensusOn())
      h50::Add(h50::kMarkChecks);
    sh.check = kReadTouchBits & ~(tagged | touched | always);
    check_draw = true;
  }
  sh.vs = vs;
  sh.ps = ps;
  sh.marked = tagged | touched;
  if (h50::CensusOn()) [[unlikely]] {  // ssasr-nx (2026-11-27): N18's census after T1 (port 388: the port's map)
    g_n18_draws.fetch_add(1, std::memory_order_relaxed);
    g_n18_raw_chunks.fetch_add(uint64_t(std::popcount(sh.compare | sh.blind | sh.check)), std::memory_order_relaxed);
    if (st | mt | (ft >> 32)) {
      g_n18_state_tagged.fetch_add(1, std::memory_order_relaxed);
      if (st && mt == 0 && (ft >> 32) == 0) {
        g_n18_states_alone.fetch_add(1, std::memory_order_relaxed);
        for (uint64_t bits = st; bits; bits &= bits - 1)
          g_n18_tag_draws[std::countr_zero(bits)].fetch_add(1, std::memory_order_relaxed);
        if (native::g_narrow_tags && (st & ~native::g_narrow_tags) == 0) {
          uint64_t narrow_tag = 0;
          for (uint64_t bits = st; bits; bits &= bits - 1)
            narrow_tag |= native::g_narrow_chunks[std::countr_zero(bits)];
          for (uint32_t bits = uint32_t(ft); bits; bits &= bits - 1)
            narrow_tag |= native::kFetchTagChunks.chunks[31 - std::countr_zero(bits)];
          g_n18_in_map.fetch_add(1, std::memory_order_relaxed);
          g_n18_chunks_now.fetch_add(uint64_t(std::popcount(sh.compare | sh.blind)), std::memory_order_relaxed);
          g_n18_chunks_narrow.fetch_add(uint64_t(std::popcount(((narrow_tag & kReadTouchBits) | touched))),
                                        std::memory_order_relaxed);
        }
      }
    }
  }
  sh.groups_compared = h50::On(5) ? 1 : 0;
  // ssasr-nx (2026-11-27, the thread batch F1): the chunks only the setters wrote, rebuilt on the worker from the log
  // (none when it overflowed, or this is not its device); at a sparse check they are staged raw too and compared.
  native::SetterLog &setter_log = native::g_setter_log;
  if (native::g_log_slot == native::TouchSlotOf(device_va)) {
    if (!setter_log.overflow && !g_setter_log_failed.load(std::memory_order_relaxed))
      sh.log = touched & ~tagged & ~native::g_log_raw & (sh.compare | sh.blind);
    else
      g_log_overflows.fetch_add(setter_log.overflow ? 1 : 0, std::memory_order_relaxed);
    sh.logcheck = check_draw ? sh.log : 0;
  }
  StageChunks(capture, bytes, sh);
  setter_log.count = 0;  // (F1: the next draw's writes from here)
  setter_log.overflow = false;
  native::g_log_raw = 0;
  ++c.deltas;
  if (h50::CensusOn()) {
    h50::Add(h50::kChunksMarked, uint64_t(std::popcount(tagged | touched)));
    h50::Add(h50::kChunksCompared, uint64_t(std::popcount(sh.compare)));
    h50::Add(h50::kChunksTakenBlind, uint64_t(std::popcount(blind_take)));
    if (!(tagged | touched | vs | ps))
      h50::Add(h50::kEmptyDeltas);
    h50::Add(h50::kGroupsDirty, uint64_t(std::popcount(vs) + std::popcount(ps)));
  }
}

// The compare of every read chunk's game-thread half (CaptureDelta's own path with the narrow list: the marks off or
// failed): the masks as there, every read chunk staged for a compare, the groups taken whole.
[[gnu::hot, gnu::noinline]] void CompareAllStage(d3d::Device *device, const u8 *bytes, DrawCapture *capture) {
  DeltaChain &c = g_delta;
  const uint64_t vs = c.vs | d3d::PendingVertexGroups(device);
  const uint64_t ps = c.ps | d3d::PendingPixelGroups(device);
  c.vs = c.ps = 0;
  native::ClearDeviceMasks(device);
  StageHeader sh;
  sh.compare = kReadTouchBits;
  sh.vs = vs;
  sh.ps = ps;
  sh.groups_compared = 0;
  StageChunks(capture, bytes, sh);
  native::g_setter_log.count = 0;  // (F1: every read chunk copied raw here: the log starts again)
  native::g_setter_log.overflow = false;
  native::g_log_raw = 0;
  ++c.deltas;
}

// ssasr-nx (2026-11-27, the thread batch F1): a staged delta with chunks to rebuild from the setter log. The rebuilt
// chunks take no staged bytes, so the delta is written into the worker's own buffer and copied back (the game thread
// grew the state for it: StageChunks' finished_most). The same compares, order and shadow updates as the form below.
void FinishStagedWithLog(DrawCapture *capture, const StageHeader &sh) {
  namespace h50 = ::ssasr::host50;
  DeltaChain &c = g_delta;
  const bool neon = NeonCompareOn();
  u8 *const begin = capture->state.data();
  const uint64_t bits = sh.compare | sh.blind | sh.check;
  const uint64_t raw = (bits & ~sh.log) | sh.logcheck;
  // Where each raw chunk is, then the log's entries, then the groups.
  const u8 *raw_at[64] = {};
  const u8 *in = begin + sizeof(StageHeader);
  for (uint64_t m = raw; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    raw_at[b] = in;
    in += TouchChunkBytes(b);
  }
  const u8 *const entries = in;
  in += sh.log_count * sizeof(native::SetterLogEntry);
  const u8 *const groups_in = in;
  // The rebuilt chunks: the shadow's (the device at the last draw), then every logged write in its order.
  alignas(64) static thread_local u8 image[64][kDeltaUnitBytes];
  for (uint64_t m = sh.log; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    std::memcpy(image[b], c.shadow + kTouchBit.at[b], TouchChunkBytes(b));
  }
  for (u32 k = 0; k < sh.log_count; ++k) {
    native::SetterLogEntry e;
    std::memcpy(&e, entries + k * sizeof(native::SetterLogEntry), sizeof(e));
    const u8 *src = reinterpret_cast<const u8 *>(&e.bytes);
    for (u32 j = 0; j < e.size; ++j) {
      const u32 at = u32(e.offset) + j;
      const uint64_t bit = native::TouchBit(at);
      if (bit & sh.log) {
        const u32 b = u32(std::countr_zero(bit));
        image[b][at - kTouchBit.at[b]] = src[j];
      }
    }
  }
  g_log_chunks.fetch_add(uint64_t(std::popcount(sh.log)), std::memory_order_relaxed);
  g_log_entries.fetch_add(sh.log_count, std::memory_order_relaxed);
  // Each chunk's bytes: rebuilt, or raw; at a sparse check a rebuilt chunk that differs from the device's turns the log
  // off for the run, and the device's bytes are used.
  const u8 *chunk[64] = {};
  for (uint64_t m = bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    chunk[b] = ((sh.log >> b) & 1) ? image[b] : raw_at[b];
  }
  for (uint64_t m = sh.logcheck; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    if (std::memcmp(image[b], raw_at[b], TouchChunkBytes(b)) != 0) {
      chunk[b] = raw_at[b];
      if (!g_setter_log_failed.exchange(true, std::memory_order_relaxed)) {
        // The bytes that differ (device offset, rebuilt, device), up to eight, and how many log entries touched it.
        std::string where;
        int shown = 0;
        for (u32 j = 0; j < TouchChunkBytes(b) && shown < 8; ++j) {
          if (image[b][j] != raw_at[b][j]) {
            where += fmt::format(" +{:#x}: {:02x} not {:02x};", u32(kTouchBit.at[b]) + j, image[b][j], raw_at[b][j]);
            ++shown;
          }
        }
        u32 touching = 0;
        for (u32 k = 0; k < sh.log_count; ++k) {
          native::SetterLogEntry e;
          std::memcpy(&e, entries + k * sizeof(native::SetterLogEntry), sizeof(e));
          touching += ((native::TouchBit(e.offset) | native::TouchBit(e.offset + e.size - 1u)) >> b) & 1;
        }
        RGPU_WARN("[renut] ssasr thread batch F1: device chunk +{:#x} rebuilt from the setter log differs from the "
                  "device ({} of the draw's {} log entries touch it;{}): the setter log is off for the rest of the run",
                  u32(kTouchBit.at[b]), touching, sh.log_count, where);
      }
    }
  }
  // The compares, every one before any shadow update.
  uint64_t take = sh.blind;
  for (uint64_t m = bits & ~sh.blind; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b];
    const u32 csize = TouchChunkBytes(b);
    const bool differs = csize != kDeltaUnitBytes ? ShortChunkDiffers(chunk[b], c.shadow + at, csize)
                                                  : banjo::renut_gpu::Line64Differs(chunk[b], c.shadow + at, neon);
    if (differs) {
      take |= uint64_t(1) << b;
      if ((sh.check >> b) & 1) {
        MarkMissed(b, sh.marked, chunk[b], c.shadow + at);  // port 594
        DrawHotMarksFailed();  // pgr4-nx (A/B 606): MarkMissed may have turned the marks off
      }
    }
  }
  uint64_t taken_groups[2] = {0, 0};
  {
    const u8 *g = groups_in;
    int stage = 0;
    for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
      for (uint64_t m = dirty; m;) {
        const u32 group = u32(std::countl_zero(m));
        const uint64_t bit = uint64_t(1) << (63 - group);
        if (!sh.groups_compared ||
            banjo::renut_gpu::Line64Differs(g, c.shadow + base + group * kDeltaUnitBytes, neon))
          taken_groups[stage] |= bit;
        g += kDeltaUnitBytes;
        m &= ~bit;
      }
      ++stage;
    }
  }
  // The delta, in the worker's buffer, then over the staged bytes.
  alignas(64) static thread_local u8 out_buf[kDeltaMaxBytes];
  DeltaHeader h{};
  u8 *out = out_buf + sizeof(DeltaHeader);
  for (uint64_t m = bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    if (!((take >> b) & 1))
      continue;
    const u32 at = kTouchBit.at[b], i = kTouchBit.chunk[b];
    const u32 csize = TouchChunkBytes(b);
    std::memcpy(c.shadow + at, chunk[b], csize);
    std::memcpy(out, chunk[b], csize);
    out += csize;
    h.chunks[i / 64] |= uint64_t(1) << (i % 64);
  }
  {
    const u8 *g = groups_in;
    int stage = 0;
    for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
      for (uint64_t m = dirty; m;) {
        const u32 group = u32(std::countl_zero(m));
        const uint64_t bit = uint64_t(1) << (63 - group);
        if (taken_groups[stage] & bit) {
          if (sh.groups_compared)
            std::memcpy(c.shadow + base + group * kDeltaUnitBytes, g, kDeltaUnitBytes);
          std::memcpy(out, g, kDeltaUnitBytes);
          out += kDeltaUnitBytes;
        }
        g += kDeltaUnitBytes;
        m &= ~bit;
      }
      ++stage;
    }
  }
  h.vs = taken_groups[0];
  h.ps = taken_groups[1];
  std::memcpy(out_buf, &h, sizeof(h));
  const u32 size = u32(out - out_buf);
  std::memcpy(begin, out_buf, size);  // (state.size is at least the finished delta's most: StageChunks)
  capture->staged = false;
  const u32 chunks = u32(std::popcount(take));
  const u32 groups = u32(std::popcount(taken_groups[0]) + std::popcount(taken_groups[1]));
  g_staged_deltas.fetch_add(1, std::memory_order_relaxed);
  g_staged_bytes.fetch_add(size, std::memory_order_relaxed);
  g_staged_chunks.fetch_add(chunks, std::memory_order_relaxed);
  g_staged_groups.fetch_add(groups, std::memory_order_relaxed);
  if (h50::CensusOn()) {
    h50::Add(h50::kDeltas);
    h50::Add(h50::kChunksTaken, chunks);
    h50::Add(h50::kGroupsSame, uint64_t(std::popcount(sh.vs) + std::popcount(sh.ps)) - groups);
    h50::Add(h50::kDeltaBytes, size);
  }
}

// The submit worker's part ('pre' of the capture's item): a rebase's shadow, or a staged delta finished.
void FinishStagedCapture(void *arg) {
  namespace h50 = ::ssasr::host50;
  DrawCapture *capture = static_cast<DrawCapture *>(arg);
  DeltaChain &c = g_delta;
  if (capture->snapshot == SnapshotKind::Rebase) {
    PlaceShadowBuffer(GuestPtr<const u8>(capture->staged_va));
    std::memcpy(c.shadow, capture->state.data(), d3d::kDeviceSnapshotSize);
    capture->staged = false;
    return;
  }
  const bool neon = NeonCompareOn();
  u8 *const begin = capture->state.data();
  StageHeader sh;
  std::memcpy(&sh, begin, sizeof(sh));
  if (sh.log) {  // ssasr-nx (the thread batch F1)
    FinishStagedWithLog(capture, sh);
    return;
  }
  const uint64_t bits = sh.compare | sh.blind | sh.check;
  for (uint64_t m = bits; m; m &= m - 1)
    __builtin_prefetch(c.shadow + kTouchBit.at[std::countr_zero(m)]);
  // The compares, every one before any shadow update (MarkedDelta's order).
  const u8 *in = begin + sizeof(StageHeader);
  uint64_t take = sh.blind;
  for (uint64_t m = bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b];
    const bool is_short = (kTouchBit.short_bits >> b) & 1;
    const u32 csize = is_short ? DeltaChunkSize(kTouchBit.chunk[b]) : kDeltaUnitBytes;
    if (!((sh.blind >> b) & 1)) {
      const bool differs = is_short ? ShortChunkDiffers(in, c.shadow + at, csize)
                                    : banjo::renut_gpu::Line64Differs(in, c.shadow + at, neon);
      if (differs) {
        take |= uint64_t(1) << b;
        if ((sh.check >> b) & 1) {
          MarkMissed(b, sh.marked, in, c.shadow + at);  // port 594
          DrawHotMarksFailed();  // pgr4-nx (A/B 606): MarkMissed may have turned the marks off
        }
      }
    }
    in += csize;
  }
  uint64_t taken_groups[2] = {0, 0};
  const u8 *const groups_in = in;
  {
    const u8 *g = groups_in;
    int stage = 0;
    for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
      for (uint64_t m = dirty; m;) {
        const u32 group = u32(std::countl_zero(m));
        const uint64_t bit = uint64_t(1) << (63 - group);
        if (!sh.groups_compared ||
            banjo::renut_gpu::Line64Differs(g, c.shadow + base + group * kDeltaUnitBytes, neon))
          taken_groups[stage] |= bit;
        g += kDeltaUnitBytes;
        m &= ~bit;
      }
      ++stage;
    }
  }
  // The copies: the shadow first (from the staged bytes), then the bytes down into the delta's place.
  DeltaHeader h{};
  u8 *out = begin + sizeof(DeltaHeader);
  in = begin + sizeof(StageHeader);
  for (uint64_t m = bits; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b], i = kTouchBit.chunk[b];
    const u32 csize = ((kTouchBit.short_bits >> b) & 1) ? DeltaChunkSize(i) : kDeltaUnitBytes;
    if ((take >> b) & 1) {
      std::memcpy(c.shadow + at, in, csize);
      std::memmove(out, in, csize);
      out += csize;
      h.chunks[i / 64] |= uint64_t(1) << (i % 64);
    }
    in += csize;
  }
  {
    int stage = 0;
    for (const auto [dirty, base] : {std::pair{sh.vs, kDeltaVertexF}, std::pair{sh.ps, kDeltaPixelF}}) {
      for (uint64_t m = dirty; m;) {
        const u32 group = u32(std::countl_zero(m));
        const uint64_t bit = uint64_t(1) << (63 - group);
        if (taken_groups[stage] & bit) {
          if (sh.groups_compared)
            std::memcpy(c.shadow + base + group * kDeltaUnitBytes, in, kDeltaUnitBytes);
          std::memmove(out, in, kDeltaUnitBytes);
          out += kDeltaUnitBytes;
        }
        in += kDeltaUnitBytes;
        m &= ~bit;
      }
      ++stage;
    }
  }
  h.vs = taken_groups[0];
  h.ps = taken_groups[1];
  std::memcpy(begin, &h, sizeof(h));
  capture->staged = false;
  const u32 size = u32(out - begin);
  const u32 chunks = u32(std::popcount(take));
  const u32 groups = u32(std::popcount(taken_groups[0]) + std::popcount(taken_groups[1]));
  g_staged_deltas.fetch_add(1, std::memory_order_relaxed);
  g_staged_bytes.fetch_add(size, std::memory_order_relaxed);
  g_staged_chunks.fetch_add(chunks, std::memory_order_relaxed);
  g_staged_groups.fetch_add(groups, std::memory_order_relaxed);
  if (h50::CensusOn()) {  // (the census's counters are plain adds: one lost now and then with two threads adding)
    h50::Add(h50::kDeltas);
    h50::Add(h50::kChunksTaken, chunks);
    h50::Add(h50::kGroupsSame, uint64_t(std::popcount(sh.vs) + std::popcount(sh.ps)) - groups);
    h50::Add(h50::kDeltaBytes, size);
  }
}

// Port 391 (2026-11-28): the float constants' layout guard (backend/delta_layout_guard.h), on the chain's captures
// (CaptureDelta's callers serialise them, as the chain itself).
static_assert(kDeltaPixelF == kDeltaVertexF + layout_guard::kStageBytes);
void LayoutGuardInit() {
  const int32_t period = REXCVAR_GET(renut_delta_layout_guard), looks = REXCVAR_GET(renut_delta_layout_guard_looks);
  g_layout_guard.period = period <= 0 ? 0u : uint32_t(std::min<int32_t>(period, 65536));
  g_layout_guard.retire_after = looks <= 0 ? 0u : uint32_t(looks);
}
[[gnu::cold, gnu::noinline]] void LayoutGuardReport(layout_guard::Result r) {
  const layout_guard::Guard &g = g_layout_guard;
  switch (r) {
    case layout_guard::Result::kTripped:
      g_layout_mismatch.store(true, std::memory_order_relaxed);
      g_draw_hot.marked = false;  // pgr4-nx (A/B 606): MarkedDeltasOn is false from now on
      DropUsualWay();             // port 1412
      RGPU_ERROR("[renut] delta layout guard: float constant groups changed with no dirty mark (vertex {:016X}, pixel "
                 "{:016X}; bit 63 - group) at look {}: this game's float constants are not where d3d.h's Device puts "
                 "them (m_Constants +0x480, VertexShaderF +0x300: device +0x{:X}), or a path lost a mark. The marked "
                 "deltas and the group copies are off from now on{}. Fix d3d.h's layout for this game's XDK "
                 "(renut_delta_layout_guard)",
                 g.unmarked_vs, g.unmarked_ps, g.looks, kDeltaVertexF,
                 StagingOn() ? "; the staged deltas cannot change in a run: set ssasr_submit_worker = false" : "");
      break;
    case layout_guard::Result::kNeverChanges:
      RGPU_WARN("[renut] delta layout guard: {} marked float constant groups over {} looks, and none changed at device "
                "+0x{:X} (d3d.h's VertexShaderF): check this game's XDK device layout (renut_delta_layout_guard)",
                g.marked, g.looks, kDeltaVertexF);
      break;
    case layout_guard::Result::kRetired:
      RGPU_INFO("[renut] delta layout guard: {} clean looks ({} marked groups, {} changed, every change marked): "
                "retired for this run (renut_delta_layout_guard_looks)",
                g.looks, g.marked, g.changed);
      break;
    case layout_guard::Result::kNone:
      break;
  }
}

// Port 1410 (host code round, 2026-12-27): CaptureDelta was 12,520 bytes, most of them ways a usual draw never takes,
// laid between the instructions it does. Each is a function of its own now, the same steps in the same order: the
// chain's first draw (once a frame), the compare without marks, the layout guard's look (until it retires), the stack
// headers' other modes and the verify copy.

// Port 1412 (host code round, 2026-12-27): a usual draw read about 25 switches between its hook and its push, each a load
// and a branch, most of them fixed for the run and the rest set once a frame: all of them looked at here instead, at
// the chain's rebase (once a frame), and their answer kept as one word (DeltaChain::usual_va). It holds only when every
// one has the value the usual way (QueueUsualDraw, MarkedDelta<true>) is written for; with any other value every draw
// goes the way it went before. Under the chain's lock, after the chain's own switches and its device are set.
// Port 1568 (memory round 3, 2026-12-27): it asked for host50's N23 (which pooled capture a big draw takes) too, an idea
// that is off by default: no game's draws ever went the usual way, here or on the render thread (DeltaAlone), and
// nothing said so. The way needs no such thing (TakeWithUpData takes what the general way would). Each condition has a
// name now, the 10 s line says how many chains kept the way and what the last one without it was missing, and
// tools/tests/usual_way_test.py holds the list against the defaults.
#define RENUT_USUAL_CONDITIONS(X) \
  /* the chain's, decided at this rebase */ \
  X("the layout guard not set up yet", c.guard_ready) \
  X("the marks", c.marked) \
  X("the marks' blind take", c.blind) \
  X("the compared groups", c.groups_compared) \
  X("renut_marks_learn", !c.learn) \
  X("the deltas' verify", !c.verify) \
  X("the kicks' stream notes", !c.kick_notes) \
  X("renut_next_delta_prefetch", !c.next_delta_prefetch) \
  X("renut_delta_out_prefetch_off", !c.out_prefetch) \
  /* the frame's */ \
  X("the draw's line (renut_draw_hot_line)", h.ready && h.on) \
  X("the hooks' fast paths", h.fast15 && set(c.ready_inline)) \
  X("the marked compare", h.marked) \
  X("the kept bindings", h.h9 && h.bind4) \
  X("the stack headers' fast look", h.stack_fast) \
  X("the drawer's note", h.note_fast) \
  X("host50's verify", !h.verify) \
  X("the marks' sparse check (its period is 0)", h.mark_check > 0) \
  X("unmarked groups set for this game", set(c.skip_unmarked)) \
  X("the deltas", set(c.deltas_on)) \
  X("the submit worker", c.staging.load(std::memory_order_relaxed) == 0) \
  X("the chain's lock", set(c.mutex.fast_)) \
  X("renut_host_round2", r.marks_slot && r.dev_from_line && r.cap_line) \
  X("renut_host_round3", r.dev_capture && r.n15_line && r.measure_line && !r.measure_skip) \
  X("ssasr_tags_narrow", r.tags_off) \
  X("renut_ring_backlog_cap", r.cap == 0) \
  X("renut_kick_draws", r.kick_draws == 0) \
  X("host50's N15", r.n15) \
  /* the run's */ \
  X("the NEON compare", NeonCompareOn()) \
  X("banjo_renut_deferred_chain", !DeferredChainOn()) \
  X("banjo_renut_snapshot_deltas_verify", !DeltasVerifyOn()) \
  X("a census", !h50::CensusOn() && !host_batch::CensusOn()) \
  X("A/B 663", banjo::renut_gpu::g_ab_off_plain != 663) \
  /* the device */ \
  X("the drawing device's line", device_va && sh.dev_va == device_va && sh.dev_bytes == bytes && DeltaMarksSink(device_va))
constexpr const char *kUsualNames[] = {
#define RENUT_USUAL_NAME(name, holds) name,
    RENUT_USUAL_CONDITIONS(RENUT_USUAL_NAME)
#undef RENUT_USUAL_NAME
};
static_assert(std::size(kUsualNames) <= 64);
// Port 1630: the stream for this frame's usual draws (its memory made at the first), or the pool's captures.
// Port 1823: ... or neither, when the frame's draws are made straight from the device ('direct'), and not when they are held: then they are written
// down as for a render thread. One way for a frame: it is chosen at the chain's rebase, where the shadow is whole. (A rebase that has already been
// made straight, DirectRebase's, keeps the frame's draws so: the shadow has nothing yet.) The counts that both ways make are told apart, and the
// stream's goes on where it was: its records are numbered by it one by one (DrawStream::Done gives nothing back behind a gap).
uint64_t g_stream_draws_before = 0, g_direct_draws_before = 0;  // under the chain's lock, for the 10 s line
u32 g_stream_number = 0;  // the last record's, while the draws are made straight
// Port 1815: held draws leave the shadow alone too ('holds': 'direct' with records), if there is a stream for them.
void KeepDrawWay(DeltaChain &c, bool stream) {
  if (g_held_settles > kHeldSettlesMost) [[unlikely]]
    g_held_rest = kHeldRestFrames;
  else
    g_held_rest -= g_held_rest != 0;
  g_held_settles = 0;
  const bool on = render_thread::DirectOn(), held = on && render_thread::HoldsDraws();
  const bool holds = held && stream && HeldMarksOn();
  const bool direct = on && (!held || holds || c.stale == kStaleWhole);
  if (direct == c.direct && holds == c.holds) [[likely]]
    return;
  const bool records = !direct || holds, had = !c.direct || c.holds;
  uint64_t draws = 0;
  TakeStreamSizes(c, draws);
  (had ? g_stream_draws_before : g_direct_draws_before) += draws;
  if (had && !records)
    g_stream_number = c.stream_draws;
  else if (records && !had)
    c.stream_draws = c.stream_told = g_stream_number;
  c.direct = direct;
  c.holds = holds;
  c.held_from = g_draw_stream.head();
}
void KeepDrawStream(DeltaChain &c) {
  static const bool made = REXCVAR_GET(renut_draw_stream) && (!render_thread::DirectOn() || render_thread::HoldsDrawsEver()) &&
                           g_draw_stream.Make(uint64_t(std::max<int32_t>(0, REXCVAR_GET(renut_draw_stream_kb))) << 10);
  KeepDrawWay(c, made);  // port 1800: a draw that has to wait takes a capture, and 'stale' has one meaning
  c.direct_verify = c.direct && DirectVerifyOn();
  if ((c.direct_verify || BeginHeldVerifyOn()) && c.holds && g_held_devices.empty()) [[unlikely]]
    g_held_devices.resize(size_t(kHeldDevices) * d3d::kDeviceSnapshotSize);
  static const bool verify = [] {
    if (REXCVAR_GET(renut_draw_stream_verify) && made)
      g_stream_hashed.resize(g_draw_stream.size() / 128);  // (no record is shorter: its head and a delta's header)
    return bool(REXCVAR_GET(renut_draw_stream_verify));
  }();
  static_assert(sizeof(StreamDraw) + sizeof(DeltaHeader) > 64);
  c.stream_verify = verify;
  // Port 1633 (in-run A/B 1133: the draw's looks one by one and twice, its chunks written to the shadow). The rings' short laps, 1133's too at
  // first, have a number of their own (1136): 1133 seemed to lose on the console, and the two have nothing to do with each other.
  c.shadow_copied = banjo::renut_gpu::g_ab_off_plain == 1133;
  const u32 every = u32(std::max(1, g_draw_hot.mark_check));  // (0: not the usual way)
  if (u32(c.check_at - c.stream_draws - 1) >= every)
    c.check_at = c.stream_draws + every;
  const bool rows = RingRowsOn();
  g_ring_rows.store(rows, std::memory_order_relaxed);
  g_draw_stream.Use(made && (!c.direct || c.holds) && banjo::renut_gpu::g_ab_off_plain != 1130, banjo::renut_gpu::g_ab_off_plain != 1136,
                    banjo::renut_gpu::g_ab_off_plain == 1137   ? StreamReadyWhen::kBehind  // port 1639
                    : banjo::renut_gpu::g_ab_off_plain == 1134 ? StreamReadyWhen::kBefore
                    : rows && WarmRowsOn()                     ? (HeldLinesOn() ? StreamReadyWhen::kAsk : StreamReadyWhen::kNone)  // ports 1872, 1870
                                                               : StreamReadyWhen::kStart,
                    rows ? StreamRows::kTold : StreamRows::kNone);
}
// Port 1631: the image ring (its memory made at the first call), on or off. Port 1635: at each Swap, not at the chain's rebase: a menu may have
// no other draws than Begin*Vertices'. Under the chain's lock ('on' and 'room' are its; a thread that commits an image now touches neither).
void KeepImageStream() {
  static const bool made = REXCVAR_GET(renut_image_stream) &&
                           g_image_stream.Make(uint64_t(std::max<int32_t>(0, REXCVAR_GET(renut_image_stream_kb))) << 10);
  static const bool verify = REXCVAR_GET(renut_draw_stream_verify);
  const bool rows = RingRowsOn();
  g_image_stream.Use(made && banjo::renut_gpu::g_ab_off_plain != 1131, banjo::renut_gpu::g_ab_off_plain != 1136,
                     banjo::renut_gpu::g_ab_off_plain == 1138 ? StreamReadyWhen::kBehind  // (port 1639: CopyLines)
                     : rows && WarmRowsOn()                   ? (ImageLinesOn() ? StreamReadyWhen::kAsk : StreamReadyWhen::kNone)  // ports 1874, 1870
                                                              : StreamReadyWhen::kStart,
                     rows ? StreamRows::kEach : StreamRows::kNone);  // (an image is a hundred times the look)
  if (g_image_stream.marked != verify)
    g_image_stream.marked = verify;
}
void KeepPlainWord(DeltaChain &c, u32 usual, const u8 *bytes) {
  c.plain.store(REXCVAR_GET(renut_index_copy_at_draw) || usual == kNoUsualDevice || RecordsNow(bytes) ? kNoUsualDevice
                                                                                                       : PlainWord(usual, VerticesWaitingSlot(usual)),
                std::memory_order_relaxed);
  if (c.direct) [[likely]]  // port 1800: QueuePlainDirect looks at this one (nothing more to ask where a render thread draws)
    c.direct_plain.store(c.plain.exchange(kNoUsualDevice, std::memory_order_relaxed) != kNoUsualDevice, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (g_no_plain_draws.load(std::memory_order_relaxed)) [[unlikely]] {
    c.plain.store(kNoUsualDevice, std::memory_order_relaxed);
    c.direct_plain.store(false, std::memory_order_relaxed);
  }
}
// Port 1638 (host code round 2, 2026-12-27): see JoinByMarks.
REXCVAR_DEFINE_BOOL(renut_join_by_marks, true, "Renut",
                    "Port 1638: whether a Begin*Vertices draw has the state of the one before it (renut_merge_immediate_draws) is told by what "
                    "the game's calls marked as changed since, as for the other draws, not by a compare of the whole device each time. "
                    "The draws of every 64th image are compared whole besides (all with renut_draw_stream_verify); a difference ends it for the run. "
                    "In-run A/B 1135. false: compared whole, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// (port 1760: see JoinImmediateRun)
REXCVAR_DEFINE_BOOL(renut_merge_immediate_draws, true, "Renut",
                    "Port 1760: Begin*Vertices draws made one after the other (points, lines, triangles, quads) whose state is the same "
                    "byte for byte, constants included, are sent as one draw: text and HUD made of single quads. The same "
                    "primitives in the same order. deko3d only (the vertex shader must be known not to read its vertex's number), with "
                    "renut_image_stream. In-run A/B 1210. false: a draw each, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// (an image holds whole chunks, so that a chunk's compare reads nothing else of it)
constexpr bool kImageWholeChunks = kDeltaPrivateUnreadBegin % kDeltaUnitBytes == 0;
bool JoinsByMarks() {
  return kImageWholeChunks && REXCVAR_GET(renut_join_by_marks) && REXCVAR_GET(renut_merge_immediate_draws) &&
         !g_join_marks_failed.load(std::memory_order_relaxed) && banjo::renut_gpu::g_ab_off_plain != 1210 && banjo::renut_gpu::g_ab_off_plain != 1135;
}
// Port 1891 (2026-12-28)
REXCVAR_DEFINE_BOOL(renut_join_marks_kept, true, "Renut",
                    "With renut_join_by_marks: Begin*Vertices draws join by the marks between a frame's end and its first plain draw too, with the "
                    "device's own vertex declaration (SetFVF's), and while a callback of the game waits. They were compared whole there, each time "
                    "(2.6 KB of the device with the waiting draw's). The same draws. In-run A/B 1295. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
u8 JoinsNow() {
  return !JoinsByMarks() ? 0 : REXCVAR_GET(renut_join_marks_kept) && banjo::renut_gpu::g_ab_off_plain != 1295 ? kJoinMarks | kJoinKept : kJoinMarks;
}
void KeepUsualWay(DeltaChain &c, u32 device_va, const u8 *bytes) {
  namespace h50 = ::ssasr::host50;
  KeepDrawStream(c);  // port 1630
  const DrawHot &h = g_draw_hot;
  const HostRoundFlags &r = g_host_round;
  const native::SetterHot &sh = native::g_setter_hot;
  (void)TwinOnLatched();  // (its first call sets the push's hook: a usual draw asks only when one could be held)
  KeepAlwaysBits(device_va);
  c.guard_look = g_layout_guard.period != 0;
  const auto set = [](const auto &flag) { return flag.load(std::memory_order_relaxed) > 0; };
  const bool holds[] = {
#define RENUT_USUAL_HOLDS(name, holds) bool(holds),
      RENUT_USUAL_CONDITIONS(RENUT_USUAL_HOLDS)
#undef RENUT_USUAL_HOLDS
  };
  uint64_t missing = 0;
  for (size_t i = 0; i < std::size(holds); ++i)
    missing |= uint64_t(!holds[i]) << i;
  if (missing)
    c.usual_missing = missing;
  else
    ++c.usual_kept;
  if (sh.plain != native::kNoPlainDevice) [[likely]]  // port 1569
    ++c.setters_kept;
  else
    c.setters_missing = native::PlainDeviceMissing();
  c.joins.store(missing ? 0 : JoinsNow(), std::memory_order_relaxed);  // ports 1638 and 1891
  const u32 usual = missing ? kNoUsualDevice : device_va;
  c.usual_va.store(usual, std::memory_order_relaxed);
  // Port 1419: (the hook found the renderer ready before this draw, and it stays so; NoPlainDraws' store and look are the
  // other way round: one of the two sees the other's)
  // Port 1637: nor while the device records (it draws, so it does not: the draws' hooks look).
  KeepPlainWord(c, usual, bytes);
}

// Port 1812: 'capture' null (not with 'staging'): the draw is made at once from the renderer's copy, which gets the device behind this; the
// shadow follows when somebody wants it.
[[gnu::cold, gnu::noinline]] void RebaseChain(u32 device_va, d3d::Device *device, const u8 *bytes, DrawCapture *capture,
                                              bool staging) {
  DeltaChain &c = g_delta;
  // The chain's first draw (or a frame's): the whole device, which the render thread takes as its own.
  native::ClearDeviceMasks(device);
  TakeDeltaMarks(device_va);  // ssasr-nx (2026-11-26, batch 4 #2): the shadow is the whole device now
  c.stale = capture ? 0 : kStaleWhole;  // port 1633: ... every chunk of it (port 1812: none: DirectRebase)
  if (c.direct)
    c.StaleGroups() = 0;  // port 1800
  if (capture) {
    NoteGrow(kGrowRebase, capture->state.capacity(), d3d::kDeviceSnapshotSize);  // ssasr-nx (the malloc census)
    capture->state.assign(bytes, bytes + d3d::kDeviceSnapshotSize);
  }
  PlaceDeltaShadow(device_va, bytes, staging);  // ssasr-nx (2026-11-27, batch 5 H3, H31, H32)
  // pgr4-nx (2026-12-10, A/B 593): the path the chain keeps until its next rebase (see DeltaChain::marked).
  c.marked = banjo::renut_gpu::g_ab_off_plain != 593;
  c.learn = MarksLearnOn();
  c.learned = c.learn ? g_marks_learned : 0;
  c.verify = DeltasVerifyOn();
  c.kick_notes = SasrtKickNotesOn();
  c.next_delta_prefetch = NextDeltaPrefetchKey() && banjo::renut_gpu::g_ab_off_plain != 601;
  c.blind = ::ssasr::host50::On(45) || (MarksBlindTakeKey() && banjo::renut_gpu::g_ab_off_plain != 596);
  c.groups_compared =
      ::ssasr::host50::On(5) && !(GroupsUncomparedKey() && banjo::renut_gpu::g_ab_off_plain != 597);
  c.fallback_groups = c.groups_compared && FallbackGroupsKey();  // port 759
  c.out_prefetch = ::ssasr::host50::On(::ssasr::host50::N(16)) &&
                   !(DeltaOutPrefetchOffKey() && banjo::renut_gpu::g_ab_off_plain != 594);  // pgr4-nx (A/B 594)
  if (staging) {  // (the thread batch T1: the worker places the shadow and copies the device in)
    capture->staged = true;
    capture->staged_va = device_va;
  } else if (capture) {
    std::memcpy(c.shadow, bytes, d3d::kDeviceSnapshotSize);
  }
  c.device.store(device, std::memory_order_relaxed);
  c.vs = c.ps = 0;
  if (capture)
    capture->snapshot = SnapshotKind::Rebase;
  ++c.rebases;
  c.bytes += d3d::kDeviceSnapshotSize;
  KeepUsualWay(c, device_va, bytes);  // port 1412
}

// (not cold: every delta of a game whose marks are off or have failed)
[[gnu::noinline]] void CompareAllDelta(d3d::Device *device, const u8 *bytes, DrawCapture *capture) {
  DeltaChain &c = g_delta;
  uint64_t vs = c.vs | d3d::PendingVertexGroups(device);
  uint64_t ps = c.ps | d3d::PendingPixelGroups(device);
  c.vs = c.ps = 0;
  native::ClearDeviceMasks(device);
  if (c.fallback_groups) {  // port 759: only the groups that differ from the shadow's, which follows them
    const bool neon_groups = NeonCompareOn();
    vs = ChangedGroups(vs, bytes, c.shadow, kDeltaVertexF, neon_groups);
    ps = ChangedGroups(ps, bytes, c.shadow, kDeltaPixelF, neon_groups);
    for (const auto [changed, base] : {std::pair{vs, kDeltaVertexF}, std::pair{ps, kDeltaPixelF}})
      for (uint64_t m = changed; m; m &= m - 1) {
        const u32 at = base + (63 - u32(std::countr_zero(m))) * kDeltaUnitBytes;
        std::memcpy(c.shadow + at, bytes + at, kDeltaUnitBytes);
      }
  }
  std::vector<u8> &out = capture->state;
  // bangaio-nx (2026-10-29, banjo_renut_small_captures): into the chain's scratch, copied into the capture at its size
  // below; off, into the capture's own storage at its greatest size.
  const bool small = SmallCapturesOn();
  if (!small && out.size() < kDeltaMaxBytes)
    out.resize(kDeltaMaxBytes);  // once per pooled capture: written below, never cleared
  u8 *const begin = small ? c.scratch : out.data();
  u8 *to = begin + sizeof(DeltaHeader);
  DeltaHeader h{};
  u32 chunks = 0;
  // A changed chunk: into the shadow and the delta, and its bit. bangaio-nx (2026-10-29, ARM): a whole chunk with
  // constant-size copies (inline q-register pairs; a variable size was two memcpy calls).
  const auto take = [&](u32 i) {
    const u32 at = DeltaChunkOffset(i), size = DeltaChunkSize(i);
    if (size == kDeltaUnitBytes) {
      std::memcpy(c.shadow + at, bytes + at, kDeltaUnitBytes);
      std::memcpy(to, bytes + at, kDeltaUnitBytes);
    } else if (DeltaCopiesOn()) {  // deadpool-nx
      ShortChunkCopy(c.shadow + at, bytes + at, size);
      ShortChunkCopy(to, bytes + at, size);
    } else {
      std::memcpy(c.shadow + at, bytes + at, size);
      std::memcpy(to, bytes + at, size);
    }
    to += size;
    h.chunks[i / 64] |= uint64_t(1) << (i % 64);
    ++chunks;
  };
  const bool narrow = DeltasNarrowOn();
  if (DeltaMasksOn()) {
    // bangaio-nx (2026-10-29, banjo_renut_delta_masks): which chunks of each run differ, then those in order.
    const DeltaRuns &runs = narrow ? kDeltaReadRuns : kDeltaAllRuns;
    for (u32 r = 0; r < runs.count; ++r) {
      const DeltaRun &run = runs.run[r];
      const u32 at = DeltaChunkOffset(run.first);
      uint32_t mask = run.short_chunk ? uint32_t(ShortChunkDiffers(bytes + at, c.shadow + at, DeltaChunkSize(run.first)))
                                      : banjo::renut_gpu::Lines64DifferMask(bytes + at, c.shadow + at, run.count);
      for (; mask; mask &= mask - 1)
        take(run.first + u32(std::countr_zero(mask)));
    }
  } else {
    const DeltaChunkList &list = narrow ? kDeltaReadChunks : kDeltaAllChunks;
    const bool neon = NeonCompareOn();  // banjo-nx (from sa2-nx) (banjo_renut_neon_compare)
    for (u32 k = 0; k < list.count; ++k) {
      const u32 i = list.index[k];
      const u32 at = DeltaChunkOffset(i), size = DeltaChunkSize(i);
      const bool differs = size == kDeltaUnitBytes ? banjo::renut_gpu::Line64Differs(bytes + at, c.shadow + at, neon)
                                                   : std::memcmp(bytes + at, c.shadow + at, size) != 0;
      if (differs)
        take(i);
    }
  }
  for (const auto [dirty, base] : {std::pair{vs, kDeltaVertexF}, std::pair{ps, kDeltaPixelF}}) {
    ForEachGroupRun(dirty, [&](u32 first, u32 count) {
      if (DeltaCopiesOn()) {  // deadpool-nx: a fixed-size copy a group
        const u8 *src = bytes + base + first * kDeltaUnitBytes;
        for (u32 k = 0; k < count; ++k, to += kDeltaUnitBytes, src += kDeltaUnitBytes)
          std::memcpy(to, src, kDeltaUnitBytes);
        return;
      }
      const u32 group_bytes = count * kDeltaUnitBytes;
      std::memcpy(to, bytes + base + first * kDeltaUnitBytes, group_bytes);
      to += group_bytes;
    });
  }
  h.vs = vs;
  h.ps = ps;
  std::memcpy(begin, &h, sizeof(h));
  if (small) {
    NoteGrow(kGrowDelta, out.capacity(), size_t(to - begin));  // ssasr-nx (the malloc census)
    out.assign(begin, to);  // the capture's storage kept (a pooled vector keeps its capacity)
  }
  capture->snapshot = SnapshotKind::Delta;
  capture->delta_bytes = u32(to - begin);  // pgr4-nx (A/B 519)
  ++c.deltas;
  c.bytes += uint64_t(to - begin);
  c.chunks += chunks;
  c.groups += uint64_t(std::popcount(vs) + std::popcount(ps));
}

[[gnu::noinline]] void LayoutGuardLook(const d3d::Device *device) {
  const DeltaChain &c = g_delta;
  const layout_guard::Result r =
      g_layout_guard.Note(device, reinterpret_cast<const u8 *>(device) + kDeltaVertexF,
                          c.vs | d3d::PendingVertexGroups(device), c.ps | d3d::PendingPixelGroups(device));
  if (r != layout_guard::Result::kNone) [[unlikely]]
    LayoutGuardReport(r);
}

[[gnu::noinline]] void StackHeadersOther(const u8 *bytes, DrawCapture *capture) {
  static int stack_mode = 0;
  if (!stack_mode) [[unlikely]]
    stack_mode = StackHeaderModeNow();
  if (stack_mode == 1 && ::ssasr::host50::On(17))
    capture->stack_headers.count = 0;
  else
    CaptureStackHeaders(bytes, capture->stack_headers);  // blur-nx (2026-11-10, port 76; its key 215)
}

[[gnu::cold, gnu::noinline]] void KeepVerifyCopy(DrawCapture *capture, const u8 *bytes) {
  capture->verify.assign(bytes, bytes + d3d::kDeviceSnapshotSize);
}

// ssasr-nx (2026-11-28, the heavy scenes' host top 10): with Blur's fix off (the defaults) the call only cleared the
// count (60 ns a draw on the console): done here, the call skipped. The same set either way.
// pgr4-nx (2026-12-11, A/B 609): CaptureStackHeaders' mode 2 test (a guest stack address: 0x7xxxxxxx), its switches
// from the draw's line (DrawHot::stack_fast).
// Port 1416: true when the capture has none.
// (port 1630: the look by itself: whether one of the five bound surfaces' headers is on the guest's stack)
// Port 1633 (host code round 2, 2026-12-27): the five words together first: with one of the three bits that 0x7xxxxxxx has set not
// set in any of them, none is such an address (a game's headers lie in its heaps, mostly 0x4 and 0x8 to 0xF): 6
// instructions in place of the exact look's 14.
[[gnu::noinline]] bool StackSurfaceBoundExact(const u8 *bytes);
[[gnu::always_inline]] inline bool StackSurfaceBound(const u8 *bytes) {
  static_assert(d3d::kDeviceOffsetRenderTargets + 16 == d3d::kDeviceOffsetDepthStencil);
  uint64_t a, b;
  u32 d;
  std::memcpy(&a, bytes + d3d::kDeviceOffsetRenderTargets, 8);
  std::memcpy(&b, bytes + d3d::kDeviceOffsetRenderTargets + 8, 8);
  std::memcpy(&d, bytes + d3d::kDeviceOffsetDepthStencil, 4);
  const uint64_t ab = a | b;
  if (((u32(ab) | u32(ab >> 32) | d) & 0x70) != 0x70) [[likely]]  // (guest order: the address' first byte is the low one here)
    return false;
  return StackSurfaceBoundExact(bytes);
}
bool StackSurfaceBoundExact(const u8 *bytes) {
  u32 w[5];
  std::memcpy(w, bytes + d3d::kDeviceOffsetRenderTargets, 16);
  std::memcpy(w + 4, bytes + d3d::kDeviceOffsetDepthStencil, 4);
  u32 any = 0;
  for (const u32 v : w)
    any |= u32((__builtin_bswap32(v) >> 28) == 7u);
  return any != 0;
}
[[gnu::always_inline]] inline bool StackHeadersFast(const u8 *bytes, DrawCapture *capture) {
  if (!StackSurfaceBound(bytes)) [[likely]] {
    capture->stack_headers.count = 0;
    return true;
  }
  CaptureStackHeaders(bytes, capture->stack_headers);
  return false;
}

DrawCapture *CaptureDelta(u32 device_va, const DrawCall &call) {
  // renut-ultimate (A/B 737): the drawing device's bytes from the setter line (the same address), not GuestPtr's base.
  auto *device = g_host_round.dev_capture && device_va && device_va == native::g_setter_hot.dev_va
                     ? reinterpret_cast<d3d::Device *>(native::g_setter_hot.dev_bytes)
                     : GuestPtr<d3d::Device>(device_va);
  if (!device)
    return nullptr;
  DeltaChain &c = g_delta;
  // Port 391: the layout guard, before any path below consumes the marks (a pointer compare, two ORs and a count; a
  // look every Nth capture; nothing once off or retired).
  // pgr4-nx (2026-12-10, the game thread's host code): set up once through a flag on the chain's first line (under its
  // lock), not a static's guard: that guard's acquire load was 0.18 % of the main game thread, on a line of its own.
  if (!c.guard_ready) [[unlikely]] {
    LayoutGuardInit();
    c.guard_ready = true;
  }
  if (!c.skip_unmarked.load(std::memory_order_relaxed))  // renut-ultimate (A/B 710)
    MarkUnmarkedGroups(device);  // port 834 (pes13-nx): before the guard and the marks' readers
  if (!c.skip_guard.load(std::memory_order_relaxed) && g_layout_guard.period != 0)  // (A/B 712)
    LayoutGuardLook(device);
  // ssasr-nx (batch 5 N23): a Begin*Vertices draw's capture (QueueDeferredDraw) from the big ones: its vertices follow.
  // ssasr-nx (2026-11-27, the malloc follow-up's fix): a rebase too (the whole device, 12,888 bytes): it took a small
  // capture and grew it (the PC census: up to three in four of the rebases), which then went back to the big ones.
  const bool rebase = c.device.load(std::memory_order_relaxed) != device;
  DrawCapture *capture =
      (g_capture_big_next || rebase) && ::ssasr::host50::On(::ssasr::host50::N(23))
          ? g_capture_pool.TakeBig(rebase ? CapturePool::BigNeed::kState : CapturePool::BigNeed::kVertices)
          : g_capture_pool.Take(true);
  capture->call = call;
  capture->call.up_vertices = nullptr;
  capture->call.up_indices = nullptr;
  const auto *bytes = reinterpret_cast<const u8 *>(device);
  // sasrt-nx (2026-12-02, sasrt_renut_kick_stream_copies; nothing when off). pgr4-nx (2026-12-10): called only when the
  // key is on (DeltaChain::kick_notes, set at each rebase; a rebase calls it either way), not at every capture: a call
  // into draw.cpp and its static's guard that only returned (0.3 % of the main game thread with SasrtKickNotesOn's).
  if (c.kick_notes || rebase)
    SasrtNoteKickStreams(bytes);
  // (port 1410: the mode is read in StackHeadersOther alone; stack_fast means RefreshDrawHot has read it: A/B
  // 730's form for good, its switch gone)
  if (g_draw_hot.stack_fast) [[likely]]
    StackHeadersFast(bytes, capture);
  else
    StackHeadersOther(bytes, capture);
  if (c.stale && !rebase)  // port 1633: every way below reads or writes the shadow itself
    SettleShadow(~uint64_t(0));
  const int8_t staging_line = c.staging.load(std::memory_order_relaxed);  // renut-ultimate (A/B 711)
  const bool staging = staging_line >= 0 ? staging_line > 0 : StagingOn();  // ssasr-nx (the thread batch T1): the submit worker owns the shadow
  if (rebase) [[unlikely]] {
    RebaseChain(device_va, device, bytes, capture, staging);
  } else if (c.marked && MarkedDeltasHot(g_draw_hot, device_va)) {  // pgr4-nx (A/B 593): c.marked; (A/B 606)
    if (staging)
      MarkedStage(device_va, device, bytes, capture);  // ssasr-nx (the thread batch T1)
    else {
      capture->snapshot = SnapshotKind::Delta;  // (port 1416: QueueUsualDraw's own)
      capture->delta_bytes =  // pgr4-nx (A/B 519); ssasr-nx (2026-11-26, batch 4 #2-#6, #43-#45)
          MarkedDelta<false>(device_va, device, bytes, CapturePlace{capture});
    }
  } else if (staging) {
    CompareAllStage(device, bytes, capture);  // ssasr-nx (the thread batch T1)
  } else {
    CompareAllDelta(device, bytes, capture);
  }
  // pgr4-nx (2026-12-10, the game thread's host code): the chain's copy of the latched switch (set at its rebase, on its
  // first line), not the render thread's switch table through the GOT at every capture (0.3 % of the main thread).
  if (c.verify) [[unlikely]]
    KeepVerifyCopy(capture, bytes);
  // (off: never assigned this run, nothing to clear: M7)
  return capture;
}

} // namespace

// banjo-nx (2026-11-23, banjo_renut_tile_twin_merge): the game thread's side, for render/draw.cpp's 10 s twin line.
std::string TwinQueueCensus() {
  return fmt::format("; held {}: queued with its twin {}, alone before another draw {} ({} tessellated), alone before "
                     "other work {}",
                     g_twin_holds.load(std::memory_order_relaxed), g_twin_pairs_queued.load(std::memory_order_relaxed),
                     g_twin_flush_draw.load(std::memory_order_relaxed),
                     g_twin_flush_draw_tess.load(std::memory_order_relaxed),
                     g_twin_flush_hook.load(std::memory_order_relaxed));
}

std::atomic<uint32_t> &TurnBesideDrawLock() { return g_delta.mutex.door.who; }  // port 1871
// Port 1876 (2026-12-28): one after the other as the draws nest them (a draw's push under the first may queue the held clears or the held twin), but none
// is waited for with another held: whoever has one and wants another, or the turn, in whatever order, gets it when all are let go here.
bool TryHoldDrawLocks() {
  if (!g_delta.mutex.TryLock())
    return false;
  if (g_held_clears_mutex.TryLock()) {
    if (g_deferred_mutex.TryLock()) {
      if (TakeSoon([] { return g_twin_mutex.try_lock(); }))
        return true;
      g_deferred_mutex.unlock();
    }
    g_held_clears_mutex.unlock();
  }
  g_delta.mutex.unlock();
  return false;
}
void LetDrawLocksGo() {
  g_twin_mutex.unlock();
  g_deferred_mutex.unlock();
  g_held_clears_mutex.unlock();
  g_delta.mutex.unlock();
}
// Port 1817: a row of held records has been run: by the turn's holder (render_thread.cpp RunHeld), the reader of all three rings.
void HeldRowDone() {
  if (!LoadWord(g_ring_rows))
    return;
  g_draw_stream.RowDone();
  g_image_stream.RowDone();
  g_resolve_stream.RowDone();
}
void SnapshotDeltasNewFrame() {
  RefreshAtSwap();  // pgr4-nx (2026-12-11, A/B 606): the draw's switches, once a frame (the Swap); port 1840: where one can have changed
  if (!DeltasOn())
    return;
  std::lock_guard lock(g_delta.mutex);
  DropUsualDraws();  // (port 1891: the joins by the marks as RefreshAtSwap has left them)
  g_delta.device.store(nullptr, std::memory_order_relaxed);  // the frame's first draw rebases: whatever went wrong lasts a frame at most
  KeepImageStream();    // port 1635
}

// pgr4-nx (2026-12-11, A/B 606): beside each g_last_binding_gen raise (d3d/hooks/shader.cpp), the draw line's own.
void NoteDrawBindingsChanged() { g_draw_hot.binding_gen.fetch_add(1, std::memory_order_release); }

void ForgetSnapshotDeltas(const void *device) {
  if (!DeltasOn())
    return;
  // banjo-nx (2026-10-26): only the chain's own device's masks matter to it; a recording device's ops (every recorded
  // op came here) took the chain's lock each, and made its next draw a whole copy, for nothing. The chain's device is
  // the title device, which the game does not record on while it draws on it elsewhere: an op of it is ordered with
  // its draws by the game, and so is this load with the store that made it the chain's.
  if (g_delta.device.load(std::memory_order_relaxed) != device)
    return;
  std::lock_guard lock(g_delta.mutex);
  ForgetChainDevice();
  g_layout_guard.Restart(device);  // port 391: the masks went to a command buffer, which the guard does not see
  g_delta.skip_guard.store(0, std::memory_order_relaxed);  // renut-ultimate (A/B 712): looked at again
}

std::string SnapshotDeltaReport() {
  if (!DeltasOn())
    return {};
  uint64_t deltas, rebases, bytes, chunks, groups, whole, narrowed, narrowed_bytes, narrowed_prefix, cross;
  uint64_t usual_kept, general, usual_missing, setters_kept;
  u32 setters_missing;
  uint64_t direct_draws, direct_later;
  uint64_t held_settled;  // port 1815
  bool held_marks;
  DrawStream::Counts streamed;
  ImageStream::Counts imaged{};
  uint64_t stream_draws, stream_images = 0, stream_image_bytes = 0;
  u32 reads_made = 0, images_asked = 0;
  u32 begun_draws, begun_joined;
  uint64_t begun_bytes;
  {
    std::lock_guard lock(g_delta.mutex);
    whole = g_delta.whole;
    g_delta.whole = 0;
    streamed = g_draw_stream.TakeCounts();  // port 1630
    TakeStreamSizes(g_delta, stream_draws);  // port 1633
    // port 1631 (while one is in the making: with the next report); port 1635: these images are counted here alone
    if (WaitingImage &w = g_waiting_image; w.device.load(std::memory_order_acquire) == 0) {
      imaged = g_image_stream.TakeCounts();
      reads_made = std::exchange(g_images_told.reads_made, 0);
      images_asked = std::exchange(g_images_told.asked, 0);
      stream_images = w.number - std::exchange(g_images_told.number, w.number);
      stream_image_bytes = u32(w.bytes - std::exchange(g_images_told.bytes, w.bytes));
      whole += stream_images;
      g_delta.narrowed += stream_images;
      g_delta.narrowed_bytes += stream_images * kImageAlways + uint64_t(std::exchange(w.constants, 0)) * kDeltaUnitBytes;
      g_delta.narrowed_prefix_bytes +=
          stream_images * (d3d::kDeviceSnapshotSize - size_t(512) * 16) + uint64_t(std::exchange(w.registers, 0)) * 16;
    }
    cross = g_delta.cross;  // blur-nx (2026-11-13, #51)
    g_delta.cross = 0;
    narrowed = g_delta.narrowed;  // blur-nx (2026-11-13, #13)
    narrowed_bytes = g_delta.narrowed_bytes;
    narrowed_prefix = g_delta.narrowed_prefix_bytes;
    g_delta.narrowed = g_delta.narrowed_bytes = g_delta.narrowed_prefix_bytes = 0;
    deltas = g_delta.deltas;
    rebases = g_delta.rebases;
    bytes = g_delta.bytes;
    chunks = g_delta.chunks;
    groups = g_delta.groups;
    g_delta.deltas = g_delta.rebases = g_delta.bytes = g_delta.chunks = g_delta.groups = 0;
    usual_kept = std::exchange(g_delta.usual_kept, 0);  // port 1568
    general = std::exchange(g_delta.general, 0);
    usual_missing = std::exchange(g_delta.usual_missing, 0);
    setters_kept = std::exchange(g_delta.setters_kept, 0);  // port 1569
    setters_missing = std::exchange(g_delta.setters_missing, 0);
    direct_draws = (g_delta.direct && !g_delta.holds ? std::exchange(stream_draws, 0) : 0) + std::exchange(g_direct_draws_before, 0);  // port 1800
    held_settled = std::exchange(g_held_settled, 0);  // port 1815
    held_marks = g_delta.holds;
    stream_draws += std::exchange(g_stream_draws_before, 0);  // port 1823
    direct_later = std::exchange(g_delta.direct_later, 0);
    begun_draws = std::exchange(g_begun_told.draws, 0u);  // tabletennis-nx (2026-12-29)
    begun_joined = std::exchange(g_begun_told.joined, 0u);
    begun_bytes = std::exchange(g_begun_told.bytes, uint64_t(0));
  }
  // ssasr-nx (2026-11-27, the thread batch T22): the staged deltas' sizes, counted by the submit worker.
  bytes += g_staged_bytes.exchange(0, std::memory_order_relaxed);
  chunks += g_staged_chunks.exchange(0, std::memory_order_relaxed);
  groups += g_staged_groups.exchange(0, std::memory_order_relaxed);
  const uint64_t staged_done = g_staged_deltas.exchange(0, std::memory_order_relaxed);
  const uint64_t draws = deltas + rebases;
  if (!draws)
    return {};
  const double per_delta = double(std::max<uint64_t>(deltas, 1));
  std::string line = fmt::format(
      "device snapshots (banjo_renut_snapshot_deltas): {} draws, {:.0f} bytes kept a draw on average (the whole device "
      "is {}); {:.1f} chunks and {:.1f} constant groups a delta; {} whole copies (the frames' first draws); {} "
      "Begin*Vertices draws as whole copies ({} of them narrowed to their shaders' float constants, {:.0f} bytes a "
      "copy, {:.0f} with the prefixes alone; banjo_renut_deferred_narrow; {} checked on the render thread, {} drawn "
      "with other shaders since the start); their vertex data {} draws, {:.0f} KB (#52's census)",
      draws, double(bytes) / double(draws), d3d::kDeviceSnapshotSize, double(chunks) / per_delta,
      double(groups) / per_delta, rebases, whole, narrowed,
      narrowed ? double(narrowed_bytes) / double(narrowed) : 0.0,
      narrowed ? double(narrowed_prefix) / double(narrowed) : 0.0,
      g_narrow_checked.exchange(0, std::memory_order_relaxed),  // blur-nx (2026-11-13, #13's fix)
      g_narrow_differ.load(std::memory_order_relaxed),
      g_deferred_vertex_draws.exchange(0, std::memory_order_relaxed) + stream_images,
      double(g_deferred_vertex_bytes.exchange(0, std::memory_order_relaxed) + stream_image_bytes) / 1024.0);
  // Port 1568: whether the draws go the short way ports 1412, 1416 and 1419 made, and if not, what is missing.
  line += fmt::format("; the usual draws' short way kept by {} of the {} whole copies, {} deltas went the general one", usual_kept, rebases,
                      general);
  const char *between = ", missing: ";
  for (size_t i = 0; i < std::size(kUsualNames); ++i) {
    if ((usual_missing >> i) & 1) {
      line += between;
      line += kUsualNames[i];
      between = ", ";
    }
  }
  // Port 1630: of the usual draws, those that went by the stream, and those that found it full.
  // Port 1633: and how often it began again at its start, after how many KB at most.
  line += fmt::format("; {} draws by the draw stream ({} KB, renut_draw_stream; {} laps of at most {} KB), {} found it full", stream_draws,
                      g_draw_stream.size() >> 10, streamed.laps, streamed.longest >> 10, streamed.full);
  line += fmt::format("; {} Begin*Vertices draws by the image ring ({} KB, renut_image_stream; {} laps of at most {} KB), {} found it full, "
                      "{} looks at a shader's registers",
                      stream_images, g_image_stream.size() >> 10, imaged.laps, imaged.longest >> 10, imaged.full, reads_made);  // port 1631
  if (images_asked)
    line += fmt::format(", {} of them by the general way", images_asked);  // port 1842: not from BeginVertices' words (port 1636)
  // (port 1842: said as well when none joins while they may: port 1638's fault stood in no line)
  if (const uint64_t joined = g_immediate_joined.exchange(0, std::memory_order_relaxed); joined || (stream_images && LoadWord(g_delta.joins))) {
    line += fmt::format(", {} more joined the one before (renut_merge_immediate_draws; {} by the marks, {} looked at whole{}", joined,  // port 1760
                        g_joined_by_marks.exchange(0, std::memory_order_relaxed), g_joins_checked.exchange(0, std::memory_order_relaxed),
                        g_join_marks_failed.load(std::memory_order_relaxed) ? ": A DIFFERENCE, not by the marks any more" : "");
    if (const uint64_t early = g_joined_early.exchange(0, std::memory_order_relaxed))  // port 1891
      line += fmt::format("; {} before a frame's first plain draw", early);
    static constexpr const char *kWhy[kJoinRefusals] = {"no marks kept", "the device's own declaration", "a callback waits", "other draws wait",
                                                        "the waiting one without marks"};
    const char *why_between = "; not told by them: ";
    for (u32 i = 0; i < kJoinRefusals; ++i) {
      if (const u32 n = g_joins_refused[i].exchange(0, std::memory_order_relaxed)) {
        line += fmt::format("{}{} {}", std::exchange(why_between, ", "), n, kWhy[i]);
      }
    }
    line += ')';
  }
  if (const uint64_t checked = g_stream_checked.exchange(0, std::memory_order_relaxed))
    line += fmt::format(" (verify: {} looks, {} differ)", checked, g_stream_differ.load(std::memory_order_relaxed));
  if (begun_draws)  // tabletennis-nx (2026-12-29)
    line += fmt::format("; {} Begin*Vertices draws held by their marks (tt_begin_held; {} KB of vertices), {} more joined the one before", begun_draws,
                        begun_bytes >> 10, begun_joined);
  if (ask_ahead::Asks &a = ask_ahead::g_asks; a.meshes | a.textures | a.next_meshes) {  // ports 1831 and 1804 (held draws are not in 'direct_draws')
    line += fmt::format("; asked for ahead: {} mesh objects, {} shaders, {} declarations, {} textures, {} index buffers", std::exchange(a.meshes, 0u),
                        std::exchange(a.shaders, 0u), std::exchange(a.declarations, 0u), std::exchange(a.textures, 0u), std::exchange(a.indices, 0u));
    line += fmt::format(", {} textures' records, {} mesh objects by the one before ({} came behind the same one as the last time)",
                        std::exchange(a.records, 0u), std::exchange(a.next_meshes, 0u), std::exchange(a.next_right, 0u));
  }
  if (direct_draws || direct_later)  // port 1800
    line += fmt::format("; {} draws straight from the device (renut_direct), {} of them behind another list's", direct_draws, direct_later);
  if (held_marks || held_settled)  // port 1815
    line += fmt::format("; held draws by their marks alone (renut_direct_held_marks), run early {} times for a draw that is compared", held_settled);
  if (const uint64_t checked = g_direct_checked.exchange(0, std::memory_order_relaxed))
    line += fmt::format(" (renut_direct_verify: {} looks, {} differ in all)", checked, g_direct_differ.load(std::memory_order_relaxed));
  // Port 1569: and the setters (ports 1401 to 1405, 1409).
  line += fmt::format("; the setters' short way kept by {}", setters_kept);
  line += fmt::format("; the switches read whole at {} frames' ends (renut_switches_kept)", g_switches_read.exchange(0, std::memory_order_relaxed));  // port 1842
  if (setters_missing)
    line += ", missing: " + native::PlainDeviceNames(setters_missing);
  if (DeferredChainOn())  // blur-nx (2026-11-13, #51)
    line += fmt::format("; Begin*Vertices deltas in the chain (banjo_renut_deferred_chain), {} draws of another device "
                        "made whole while one waited", cross);
  line += DrawerCensus();  // blur-nx (2026-11-13, M-31)
  line += WordCensusReport();  // pgr4-nx (2026-12-07, renut_word_census: off)
  if (MaterialKeyOn() || MaterialClassesOn())
    line += MaterialCensusReport();  // pgr4-nx (2026-12-07, renut_material_census: off)
  // pgr4-nx (2026-12-07, renut_chain_word_fields, A/B 485): the deltas whose fields the words narrowed.
  if (const uint64_t wd = g_word_fields_deltas.exchange(0, std::memory_order_relaxed) + (direct_draws - direct_later))
    line += fmt::format("; fields by changed words (renut_chain_word_fields) {} deltas, {} with fewer fields than their "
                        "chunks", wd, g_word_fields_narrowed.exchange(0, std::memory_order_relaxed));
  // pgr4-nx (2026-12-07, renut_immediate_packet_keys): the kept packet keys checked against a full recompute.
  if (const uint64_t checked = g_immediate_key_checked.exchange(0, std::memory_order_relaxed))
    line += fmt::format("; packet keys kept a delta at a time checked {}, differ {}", checked,
                        g_immediate_key_differ.load(std::memory_order_relaxed));
  if (StagingOn())  // ssasr-nx (2026-11-27, the thread batch T1)
    line += fmt::format("; {} deltas staged and finished on the submit worker", staged_done);
  if (render_thread::SetterLogOn())  // ssasr-nx (2026-11-27, the thread batch F1)
    line += fmt::format("; setter log: {} chunks rebuilt from {} entries, {} draws overflowed{}",
                        g_log_chunks.exchange(0, std::memory_order_relaxed),
                        g_log_entries.exchange(0, std::memory_order_relaxed),
                        g_log_overflows.exchange(0, std::memory_order_relaxed),
                        g_setter_log_failed.load(std::memory_order_relaxed) ? " (OFF: a rebuilt chunk differed)" : "");
  line += render_thread::SubmitWorkerReport();
  if (::ssasr::host50::CensusOn()) {  // ssasr-nx (2026-11-27, the malloc census, N18's)
    line += GrowReport();
    line += N18Report();
  } else {
    // pgr4-nx (2026-12-08, the 20 ms goal): the pool's churn without the census (compiled out on the Switch): captures
    // the game thread made and the pool deleted (the render thread's give-back frees them under the malloc lock; the
    // e67 census run's sampled stacks put every render-thread free there).
    line += fmt::format("; capture pool: {} made, {} deleted, {:.1f} MB held",
                        g_pool_new.exchange(0, std::memory_order_relaxed),
                        g_pool_deleted.exchange(0, std::memory_order_relaxed),
                        double(g_capture_pool.HeldBytesNow()) / 1048576.0);
  }
  // pgr4-nx (2026-12-09, renut_chain_resume, A/B 541)
  line += fmt::format("; whole copies measured against the chain's device {}, chain draws resumed after them {} "
                      "(renut_chain_resume, A/B 541)",
                      g_resume_wholes.exchange(0, std::memory_order_relaxed),
                      g_resume_chains.exchange(0, std::memory_order_relaxed));
  if (DeltasVerifyOn())
    line += fmt::format(" (verify: {} checked, {} differ)", g_resume_verified.exchange(0, std::memory_order_relaxed),
                        g_resume_differ.load(std::memory_order_relaxed));
  if (DeltasVerifyOn()) {
    line += fmt::format("; verify: {} draws checked, {} differ", g_delta_verified.exchange(0, std::memory_order_relaxed),
                        g_delta_differ.exchange(0, std::memory_order_relaxed));
  }
  return line;
}

// bangaio-nx (2026-10-29, v6, banjo_renut_delta_prefetch): the lines CaptureDelta is about to compare, the device's and
// the shadow's, asked for at once (prfm: a hint, which cannot fault). The game's own work between two draws pushes them
// out of the L1, and the compare then waited on them a group at a time.
[[gnu::hot]] void PrefetchDeltaLines(u32 device_va) {
  const u8 *device = GuestPtr<const u8>(device_va);
  if (!device)
    return;
  // ssasr-nx (2026-11-26, batch 4 #4): with the marked deltas (#2) MarkedDelta asks for the lines it compares itself,
  // all of them before its first compare (the console race of 22:50: this pass, which worked the marks and the tags out
  // a second time, took 0.28 ms a frame against the old 40 chunks' 0.20).
  // pgr4-nx (A/B 593): the chain's path as decided at its rebase (a hint only: read outside the chain's lock).
  if (g_delta.marked && MarkedDeltasHot(g_draw_hot, device_va))  // (A/B 606)
    return;
  const DeltaRuns &runs = DeltasNarrowOn() ? kDeltaReadRuns : kDeltaAllRuns;
  if (DeltaCopiesOn()) {
    // deadpool-nx (deadpool_delta_copies): nothing when the chain's device is another (CaptureDelta rebases: no compare);
    // one line in four of the guest's runs (the hardware's stream prefetch takes the lines between); the shadow stays in
    // the game thread's cache from its last compare.
    if (g_delta.device.load(std::memory_order_relaxed) != reinterpret_cast<const d3d::Device *>(device))
      return;
    for (u32 r = 0; r < runs.count; ++r) {
      const u32 at = DeltaChunkOffset(runs.run[r].first);
      for (u32 k = 0; k < runs.run[r].count; k += 4)
        __builtin_prefetch(device + at + k * kDeltaUnitBytes);
    }
    return;
  }
  const bool shadow = !StagingOn();  // ssasr-nx (the thread batch T1): the shadow is the submit worker's
  for (u32 r = 0; r < runs.count; ++r) {
    const u32 at = DeltaChunkOffset(runs.run[r].first);
    for (u32 k = 0; k < runs.run[r].count; ++k) {
      __builtin_prefetch(device + at + k * kDeltaUnitBytes);
      if (shadow)
        __builtin_prefetch(g_delta.shadow + at + k * kDeltaUnitBytes);
    }
  }
}

// pgr4-nx (2026-12-08, the 16.5 ms goal; renut_ring_backlog_cap, A/B 518): the game thread ran up to ~1,500 items ahead
// of the render thread on average (5,800 at most) in the console's race (the ring holds 16,384): a draw's capture,
// written on the game thread's core, was read by the render thread ~0.6 frame later, long out of the cores' shared L2
// (the delta header, chunks and constant groups, and the ring slot: DeviceForDraw and the ring's loop read them cold).
// At a draw's entry, before any lock of this file's, every 32nd draw looks at the backlog and, past the cap, yields
// until it is under half of it (the ready callbacks run meanwhile, as at every draw), for 2 ms at most: a wait never
// blocks the render thread's progress, and no lock is held across it. The same items, in the same order.
// Off by default (0): console e45 -3.2 % a draw on the render thread (74 cycles, ~2.5 standard errors), but -0.9 fps
// (the game threads waited ~1 s a 10 s: the game thread is on the frame's critical path too). A/B 519 asks for the
// whole delta ahead instead.
REXCVAR_DEFINE_INT32(renut_ring_backlog_cap, 0, "Renut",
                     "Renut's renderer: the game thread waits at a draw (at most 2 ms) while more than this many items "
                     "are queued for the render thread, so the draws' captures are still in the cache when read. 0: "
                     "no cap. In-run A/B 518")
    .range(0, 16384)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
[[gnu::cold, gnu::noinline]] void WaitForBacklog(uint64_t cap) {
  const auto start = std::chrono::steady_clock::now();
  const auto until = start + std::chrono::milliseconds(2);
  do {
    RunReadyCallbacks();
    std::this_thread::yield();
  } while (render_thread::Backlog() > cap / 2 && std::chrono::steady_clock::now() < until);
  render_thread::NoteBacklogWait(uint64_t(
      std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count()));
}
// pgr4-nx (2026-12-10, the game thread's host code): renut_ring_backlog_cap read once into a plain global (~0: not read
// yet), not a static with a guard: the guard's acquire load at every draw was 0.11 % of the main game thread. Several
// game threads may draw: each reads the same value.
uint64_t g_backlog_cap = ~uint64_t(0);
// Port 1091 (Enslaved-NX, 2026-12-26; reworked): the console's D3D hands its ring to the GPU whenever a segment is full;
// here the ring only rewinds, and a game that kicks once a frame leaves the GPU idle until then: Enslaved's occlusion
// queries, and the counts they wait for, came a frame late. A kick of the renderer's own after so many draws since the last
// kick of any kind (the peer counted from its own kicks only), as KickDevice's: the vertices and textures of the draws
// so far are read then. Off by default: when the frame's work is submitted is timing, and each list costs the render thread
// its end and submit. Several game threads may draw: a lost count only moves a kick.
REXCVAR_DEFINE_INT32(renut_kick_draws, 0, "Renut",
                     "With banjo_deko3d_kick_submit and banjo_deko3d_eager_kicks: the renderer kicks by itself after "
                     "this many draws since the last kick (100 or more; at most 6 lists a frame), so that the GPU works "
                     "beside the game (Enslaved-NX: 300, with renut_occlusion_wait_us). 0: only the game's own kicks. Off "
                     "by default: timing, per game")
    .range(0, 10000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
std::atomic<u32> g_draws_since_kick{0};
void NoteKickQueued() { g_draws_since_kick.store(0, std::memory_order_relaxed); }
[[gnu::cold, gnu::noinline]] void KickAfterDraws(u32 device_va) {
  if (g_host_round.kick_draws == ~0u)
    g_host_round.kick_draws = u32(std::max<int32_t>(0, REXCVAR_GET(renut_kick_draws)));
  const u32 every = g_host_round.kick_draws;
  if (!every || g_draws_since_kick.fetch_add(1, std::memory_order_relaxed) + 1 < every ||
      IsRecordingCommandBuffer(device_va))
    return;
  banjo::renut_gpu::checks::QueueKickFlush();  // (NoteKickQueued starts the count again)
}
// H9's kept answers (DrawHot): the bind of vertex shader 'vs' at this draw. Under the chain's lock, as is the cache.
// Port 1412 (host code round, 2026-12-27): one function for both ways of QueueDraw; the usual one has its first look
// inline (the last answer found, of the same bindings).
// Port 1636 (host code round 2, 2026-12-27): the look-up comes behind the count's own load (an acquire: NoteDrawBindingsChanged's release), not
// behind a fence for loads, which waited for every load of the draw before it, the lines from memory among them, before the
// look-up's own line was asked for (console, the hub: 16 of this function's 28 samples stood behind it).
[[gnu::noinline]] u32 BindingKept(u32 vs) {
  DrawHot &h = g_draw_hot;
  const u32 gen = h.binding_gen.load(std::memory_order_acquire);
  if (gen != h.cached_gen) [[unlikely]] {  // renut-ultimate (A/B 700): every kept answer is of the old bindings
    for (u32 k = 0; k < 4; ++k)
      h.cached_vs[k] = h.cached_id[k] = 0;
    h.cached_gen = gen;
    h.bind_next = 0;
  }
  u32 k = 0;
  if (h.bind4) {
    // (the last one found first: a draw's vertex shader is mostly its last draw's)
    k = (h.bind_next >> 2) & 3u;
    if (h.cached_vs[k] != vs) {
      k = 0;
      while (k < 4 && h.cached_vs[k] != vs)
        ++k;
    }
    if (k < 4) {
      h.bind_next = uint8_t((h.bind_next & 3u) | (k << 2));
    } else {
      k = h.bind_next & 3u;
      h.bind_next = uint8_t(((k + 1) & 3u) | (k << 2));
      h.cached_id[k] = LastBindingOfProbes(vs, g_host_round.probes_relaxed, g_host_round.binding_known, true);  // (705, 724)
      h.cached_vs[k] = vs;
    }
  } else if (vs != h.cached_vs[0]) {
    h.cached_id[0] = LastBindingOfProbes(vs, g_host_round.probes_relaxed, g_host_round.binding_known, true);  // (705, 724)
    h.cached_vs[0] = vs;
  }
  return h.cached_id[k];
}

// 'n' bytes from a scratch buffer into a capture's (port 1418: one function for the vertices and indices of both kinds of draw).
// 'ahead' (A/B 707, 753; a hint): its lines asked for writing first.
[[gnu::noinline]] void CopyIntoCapture(std::vector<u8> &to, const u8 *from, u32 n, GrowSite site, u32 step, bool ahead) {
  NoteGrow(site, to.capacity(), n);  // ssasr-nx (the malloc census)
  GrowWithRoom(to, n, step);
  if (ahead)
    PrefetchLinesForWrite(to.data(), n);
  to.assign(from, from + n);
}

// A Draw*UP draw's vertices and indices into its capture (port 1412: one function for both ways of QueueDraw).
[[gnu::noinline]] void CopyUpData(DrawCapture *capture, const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes) {
  if (call.up_vertices)
    CopyIntoCapture(capture->vertices, static_cast<const u8 *>(call.up_vertices), up_vertex_bytes, kGrowUpVertices, 1024,
                    g_host_round.copy_ahead);
  if (call.up_indices)
    CopyIntoCapture(capture->indices, static_cast<const u8 *>(call.up_indices), up_index_bytes, kGrowUpIndices, 1024,
                    g_host_round.copy_ahead);
  CapturePool::Measure(*capture);  // (its buffers may have grown)
}

// Port 1412: a usual Draw*UP draw's capture with its vertices in it. The copy is made before the delta here, after it in
// QueueDrawOther: neither reads what the other writes.
[[gnu::noinline]] DrawCapture *TakeWithUpData(const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes) {
  DrawCapture *const capture = call.up_vertices && up_vertex_bytes + up_index_bytes >= 2048
                                   ? g_capture_pool.TakeBig(CapturePool::BigNeed::kVertices, true)
                                   : g_capture_pool.Take(true);
  CopyUpData(capture, call, up_vertex_bytes, up_index_bytes);
  return capture;
}

// Port 1412: the layout guard's look at a usual draw (until it retires). True: the usual way still holds.
[[gnu::noinline]] bool UsualGuardLook(DeltaChain &c, u32 device_va, const u8 *bytes) {
  if (g_layout_guard.period != 0)
    LayoutGuardLook(reinterpret_cast<const d3d::Device *>(bytes));
  else
    c.guard_look = false;
  return c.usual_va.load(std::memory_order_relaxed) == device_va;
}

// The bind of the device's vertex shader at a usual draw: the last answer found, while no bind changed since, else BindingKept.
[[gnu::always_inline]] inline u32 UsualBinding(const u8 *bytes) {
  u32 vs_word;
  std::memcpy(&vs_word, bytes + d3d::kDeviceOffsetVertexShader, 4);
  const u32 vs = __builtin_bswap32(vs_word);
  const DrawHot &h = g_draw_hot;
  const u32 last = (h.bind_next >> 2) & 3u;
  if (h.cached_vs[last] == vs && LoadWord(h.binding_gen) == h.cached_gen) [[likely]]
    return h.cached_id[last];
  return BindingKept(vs);
}

// Port 1630 (host code round 2, 2026-12-27): a usual draw into the stream: its record's place, or null: a draw that needs a
// capture (a surface header of the guest's stack bound as a target: StackHeaderSet; a tile's draw held for its twin; no room, or
// the stream is off). Nothing of the draw is taken yet, so the capture's way starts from its beginning.
// Port 1633: out of line when the stream has to look for more room: its older bytes are given out again then, the noted chunks' among
// them.
[[gnu::noinline]] u8 *MoreStream() {
  SettleShadow(~uint64_t(0));
  return g_draw_stream.More();
}
[[gnu::always_inline]] inline StreamDraw *StreamPlaceFor(const u8 *bytes) {
  u8 *at = g_draw_stream.Here();
  if (!at) [[unlikely]]
    at = MoreStream();
  if (!at || StackSurfaceBound(bytes) || LoadWord(g_twin_holding)) [[unlikely]]
    return nullptr;
  g_draw_stream.ReadyWindow();  // port 1639
  return reinterpret_cast<StreamDraw *>(at);
}
[[gnu::cold, gnu::noinline]] void HashStreamDraw(StreamDraw *draw, u32 bytes) {  // (renut_draw_stream_verify)
  draw->end |= kHashed;
  g_stream_hashed[draw->number % g_stream_hashed.size()] = {StreamHash(*draw, bytes), bytes};
}
// Port 1632: 'n' bytes of a draw's own behind 'size' bytes of its record's body, on a line's start. Their place (null: none), 'size' behind them.
[[gnu::always_inline]] inline const u8 *StreamOwnData(StreamDraw *draw, u32 &size, const u8 *from, u32 n) {
  if (!from || !n)
    return nullptr;  // (as a capture's empty vector: RunAnyCapture)
  u8 *const body = reinterpret_cast<u8 *>(draw + 1);
  const u32 at = ((u32(sizeof(StreamDraw)) + size + 63u) & ~63u) - u32(sizeof(StreamDraw));
  if (g_delta.stream_verify) [[unlikely]]
    std::memset(body + size, 0, at - size);  // (the bytes between: for the hash)
  std::memcpy(body + at, from, n);
  size = at + n;
  return body + at;
}
// QueueUsualDraw's steps for a record with its call in it: the delta, the bind, the push. Under the chain's lock.
// Port 1632: the call's vertices and indices are the game's (their bytes given; null: none): into the record.
// Port 1633: 'kPlain': QueuePlainDraw's: a call without any, and PlainLooks has nothing.
template <bool kPlain>
[[gnu::always_inline]] inline void PutStreamDraw(StreamDraw *draw, u32 vertex_bytes, u32 index_bytes) {
  u8 *const bytes = native::g_setter_hot.dev_bytes;
  u32 size = MarkedDelta<true>(0, reinterpret_cast<d3d::Device *>(bytes), bytes, StreamPlace<kPlain>{reinterpret_cast<u8 *>(draw + 1)});
  const u32 delta = size;  // (all the ring's look-ahead is told of: 255 lines would name a narrowed image there)
  if constexpr (!kPlain) {
    draw->call.up_vertices = StreamOwnData(draw, size, draw->call.up_vertices, vertex_bytes);
    draw->call.up_indices = StreamOwnData(draw, size, draw->call.up_indices, index_bytes);
  }
  draw->binding = UsualBinding(bytes);
  draw->number = g_delta.stream_draws;
  size += u32(sizeof(StreamDraw));
  const uint64_t end = draw->end = g_draw_stream.EndOf(size);
  if (!kPlain && g_delta.stream_verify) [[unlikely]]
    HashStreamDraw(draw, size);
  g_draw_stream.Commit(end);
  void *const item = reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(draw) | kStreamTag);
  // (the ring asks for two lines from the first address and six from the second: the record's first eight)
  render_thread::QueuePrefetchedPlain(item, reinterpret_cast<const u8 *>(draw) + 128, &RunCaptureItem, item, delta);
  // Port 1636 (host code round 2, 2026-12-27): the next record's lines are made ready behind the push, not in front of it: the exchange that
  // counts the draw into its run is through only when the stores before it are, and these eight are none of the draw's. (Port 1639: now where
  // the draw begins, StreamPlaceFor; this is A/B 1137's off half.)
  g_draw_stream.Ready(end);
}
[[gnu::noinline]] void QueueStreamDraw(StreamDraw *draw, u32 vertex_bytes, u32 index_bytes) {
  PutStreamDraw<false>(draw, vertex_bytes, index_bytes);
}

// Port 1412: a draw of the chain's device with every switch at its usual value (KeepUsualWay): QueueDrawOther's and
// CaptureDelta's steps for those values, in their order. Under the chain's lock, the way looked at under it.
// Port 1419: from the capture with its call in it on ('kind': DeltaAlone, or Delta with vertices or indices of its own): one
// function for the draws by their words (QueuePlainDraw) and the others (QueueDraw).
[[gnu::noinline, gnu::hot]] void QueueUsualDraw(DrawCapture *capture, SnapshotKind kind) {
  u8 *const bytes = native::g_setter_hot.dev_bytes;
  if (!StackHeadersFast(bytes, capture)) [[unlikely]]
    kind = SnapshotKind::Delta;
  capture->snapshot = kind;
  if (g_delta.stale)  // port 1633
    SettleShadow(~uint64_t(0));
  capture->delta_bytes = MarkedDelta<true>(0, reinterpret_cast<d3d::Device *>(bytes), bytes,  // (its address: the setter line's)
                                           CapturePlace{capture});
  capture->binding = UsualBinding(bytes);
  // TakeTwinCapture's own first look (nothing held, and only a tessellated draw can be): the call only past it.
  if ((capture->call.tessellation || LoadWord(g_twin_holding)) &&
      TakeTwinCapture(native::g_setter_hot.dev_va, capture->call, capture)) [[unlikely]]
    return;
  // The capture's size and kind (CapturePool::Measure) follow from its buffers' capacities alone, and whatever grew one
  // of them has measured it since: GrowDeltaOut and CopyUpData above, QueueCapture and QueueWholeOrDelta, or its way
  // back to the pool (Give). So they are not worked out again (seven loads from two lines more).
  capture->measured = true;
  render_thread::QueuePrefetchedPlain(capture, capture->state.data(), &RunCaptureItem, capture, capture->delta_bytes);
}

// ---------------------------------------------------------------------------
// Port 1800 (mf2_nx's pull request 3, its DirectDelta; renut_direct): a usual draw with no render thread. What MarkedDelta writes into a
// record and TakeDelta takes out of it again is one pass here: the chunks and constant groups that the game's calls marked, from the
// game's device into the renderer's copy of it (g_delta_device), each read once and compared as it is put there. The same chunks,
// groups and fields are given to the draw as by the two. The shadow is left behind ('stale'); whoever compares with it fetches those first.
// ---------------------------------------------------------------------------
// Port 1815: in two halves: what a draw's marks name (TakeNamed), and those chunks and groups put into the copy (PutNamed), from the device or from
// the record of a draw that was held.
struct Named {
  uint64_t named, touched;  // touch bits: all to look at, and those of them that count as changed without a look
  uint64_t vs, ps;          // the constant groups to look at
};
static_assert(sizeof(Named) == sizeof(DeltaHeader));  // (a held draw's record has it in the delta's header's place)
[[gnu::always_inline]] inline Named TakeNamed(DeltaChain &c, u8 *bytes) {
  auto *const device = reinterpret_cast<d3d::Device *>(bytes);
  const native::SetterHot &sh = native::g_setter_hot;
  // (MarkedDelta<true>'s masks, taken and cleared as there)
  uint64_t touched = native::TakeMarks(native::g_touch[sh.dev_slot]) & kReadTouchBits;
  const uint64_t tagged =
      native::TagChunks(d3d::PendingMask(device, 2), d3d::PendingMask(device, 3), d3d::PendingMask(device, 4), true) & kReadTouchBits;
  u32 word;  // (at every draw, whatever is marked: the game's SetFVF writes it with no mark, port 601)
  std::memcpy(&word, bytes + d3d::kDeviceOffsetVertexDeclaration, 4);
  if (word == c.own_word) [[unlikely]]
    OwnDeclarationMet(bytes);
  const uint64_t vs = c.vs | d3d::PendingVertexGroups(device);
  const uint64_t ps = c.ps | d3d::PendingPixelGroups(device);
  c.vs = c.ps = 0;
  native::ClearDeviceMasks(device);
  const uint64_t always = c.always;
  if (++c.stream_draws == c.check_at) [[unlikely]]
    touched |= CheckUnmarkedStream(tagged | touched, always, bytes);
  return {tagged | touched | always, touched, vs, ps};
}
// Where PutNamed finds them: in the device, or one behind the other in a record (HeldDelta's order, which is PutNamed's).
struct FromDevice {
  const u8 *bytes;
  [[gnu::always_inline]] inline const u8 *Chunk(u32 at, u32) { return bytes + at; }
  [[gnu::always_inline]] inline uint64_t Groups(uint64_t mask, u32 base) {
    return mask ? delta_write::PutChangedGroups(mask, bytes + base, g_delta_device + base) : 0;
  }
};
struct FromRecord {
  const u8 *at;
  [[gnu::always_inline]] inline const u8 *Chunk(u32, u32 size) { return std::exchange(at, at + size); }
  [[gnu::always_inline]] inline uint64_t Groups(uint64_t mask, u32 base) {
    return delta_write::PutChangedGroupsFrom(mask, [this](u32) { return std::exchange(at, at + kDeltaUnitBytes); }, g_delta_device + base);
  }
};
struct Changed {
  uint64_t chunks, vs, ps;
};
template <bool kNext, typename From>
[[gnu::always_inline]] inline Changed PutNamed(const Named &n, uint64_t seq, From from) {
  // (TakeDelta's part. Port 1811: g_chain_resume is not told of the draw: it is asked only for the number behind its own last one, which
  // this draw has taken.)
  // The copy's lines of the groups asked for in front of the chunks (as port 1841 does with the shadow's): the first draw of a row finds them cold.
  delta_write::AskGroups(n.vs, g_delta_device + kDeltaVertexF);
  delta_write::AskGroups(n.ps, g_delta_device + kDeltaPixelF);
  uint64_t changed = n.touched;
  u32 fields = 0;
  for (uint64_t bits = n.named & ~kShortTouchBit; bits; bits &= bits - 1) {
    const u32 b = u32(std::countr_zero(bits));
    const u32 at = TouchBitOffset(b), chunk = kTouchFirstChunk + b;
    const u8 *const now = from.Chunk(at, kDeltaUnitBytes);
#if defined(__aarch64__)
    const u32 diff = ChunkWordsDiffer16Copy(g_delta_device + at, now);
#else
    const u32 diff = ChunkWordsDiffer(16, g_delta_device + at, now);
    std::memcpy(g_delta_device + at, now, kDeltaUnitBytes);
#endif
    changed |= uint64_t(diff != 0) << b;
    if constexpr (kNext) {
      const u32 e = kChunkFieldOneTable.e[chunk];
      if (e & kChunkFieldMulti)
        fields |= ChunkMixedFields(chunk, e, diff);
      else
        fields |= u32((diff & e) != 0) << (e >> 16);
    }
  }
  if constexpr (kShortTouchBit != 0) {
    if (n.named & kShortTouchBit) {
      const u8 *const now = from.Chunk(kShortTouchAt, kShortTouchBytes);
      u32 diff;
#if defined(__aarch64__)
      if constexpr (kShortTouchBytes == 32)
        diff = ChunkWordsDiffer8Copy(g_delta_device + kShortTouchAt, now);
      else
#endif
      {
        diff = ChunkWordsDiffer(kShortTouchBytes / 4, g_delta_device + kShortTouchAt, now);
        std::memcpy(g_delta_device + kShortTouchAt, now, kShortTouchBytes);
      }
      changed |= uint64_t(diff != 0) << std::countr_zero(kShortTouchBit);
      if constexpr (kNext)
        fields |= ChunkMaskFieldsParts(kTouchFirstChunk + u32(std::countr_zero(kShortTouchBit)), diff);
    }
  }
  uint64_t new_vs = from.Groups(n.vs, kDeltaVertexF);
  uint64_t new_ps = from.Groups(n.ps, kDeltaPixelF);
#if defined(__aarch64__)
  asm("" : "+r"(new_vs), "+r"(new_ps));  // (two words, not a vector put together from them)
#endif
  g_chain_vs_dirty |= new_vs;
  g_chain_ps_dirty |= new_ps;
  const delta_write::ChunkBits chunk_bits = delta_write::ChunkBitsOf(changed, kTouchFirstChunk);
  g_chain_hint.seq = g_chain_seq = seq;
  g_chain_hint.changed[0] = kNext ? chunk_bits.word[0] : ~uint64_t(0);
  g_chain_hint.changed[1] = kNext ? chunk_bits.word[1] : ~uint64_t(0);
  g_chain_hint.fields = kNext ? fields : u32(kFieldsAll);
  return {changed, new_vs, new_ps};
}
static_assert(kShortTouchBit == 0 || kReadTouchBits < kShortTouchBit * 2, "the short chunk is the last one of a record");
constexpr uint64_t kStaleAny = kReadTouchBits & (0 - kReadTouchBits);  // (in 'stale' with every draw: never 0 with a group stale)
template <bool kNext>
[[gnu::always_inline]] inline void DirectDelta(DeltaChain &c, u8 *bytes, uint64_t seq) {
  const Changed changed = PutNamed<kNext>(TakeNamed(c, bytes), seq, FromDevice{bytes});
  c.stale |= changed.chunks | kStaleAny;
  c.StaleGroups() |= changed.vs | changed.ps;
}
[[gnu::noinline]] void DirectLaterDelta(DeltaChain &c, u8 *bytes, uint64_t seq) {  // (a whole copy or a replay was drawn since)
  ++c.direct_later;
  DirectDelta<false>(c, bytes, seq);
}
[[gnu::cold, gnu::noinline]] void DirectVerify(const u8 *before, const u8 *bytes) {
  g_direct_checked.fetch_add(1, std::memory_order_relaxed);
  const bool same = std::memcmp(g_delta_device + kDeltaUnreadEnd, bytes + kDeltaUnreadEnd, kDeltaPrivateUnreadBegin - kDeltaUnreadEnd) == 0 &&
                    std::memcmp(g_delta_device + kDeltaPrivateUnreadEnd, bytes + kDeltaPrivateUnreadEnd,
                                d3d::kDeviceSnapshotSize - kDeltaPrivateUnreadEnd) == 0;
  uint64_t chunks[2];
  u32 fields;
  WholeAgainstChain(bytes, before, chunks, fields);
  const bool named = !(chunks[0] & ~g_chain_hint.changed[0]) && !(chunks[1] & ~g_chain_hint.changed[1]) && !(fields & ~g_chain_hint.fields);
  if (same && named)
    return;
  if (g_direct_differ.fetch_add(1, std::memory_order_relaxed) >= 16)
    return;
  u32 at = 0;
  while (!same && at < d3d::kDeviceSnapshotSize && (g_delta_device[at] == bytes[at] || !DeltaByteRead(at)))
    ++at;
  RGPU_WARN("[renut] renut_direct_verify: DIFFERENCE: the copy at +{:X} ({}), chunks {:016X}{:016X} named {:016X}{:016X}, fields {:05X} named {:05X}",
            at, same ? "the same" : "not the device's", chunks[1], chunks[0], g_chain_hint.changed[1], g_chain_hint.changed[0], fields,
            g_chain_hint.fields);
}
// The draw, under the chain's lock, its way looked at under it. False: another thread has the renderer, a surface header on the guest's
// stack is bound, or a tile's draw is held for its twin: nothing is taken, the draw goes with a capture.
// 'call.up_vertices' and 'up_indices' are the game's own: they are read before this returns.
[[gnu::always_inline]] inline bool DirectDrawBegins(const u8 *bytes) {
  if (StackSurfaceBound(bytes)) [[unlikely]]
    return false;
  if (const bool usual = render_thread::UsualDirect(render_thread::g_push_look); !usual) [[unlikely]]
    if (LoadWord(g_twin_holding) || !render_thread::BeforeDirect())
      return false;
  return render_thread::BeginDirect();
}
// Port 1811: 'kPlain': PlainLooks has nothing (no verify).
template <bool kPlain>
[[gnu::always_inline]] inline bool DirectDrawHere(DeltaChain &c, const DrawCall &call) {
  u8 *const bytes = native::g_setter_hot.dev_bytes;
  if (!DirectDrawBegins(bytes)) [[unlikely]]
    return false;
  const bool verify = !kPlain && c.direct_verify;
  const u32 switches = HandOverSwitches();
  if (!(switches & kHandOverUsual)) [[unlikely]] {  // (the render side's switches: the general way knows them all)
    render_thread::EndDirect();
    return false;
  }
  if (native::g_setter_hot.round4 & native::kRound4AskRecords) [[likely]]  // port 1831
    AskMeshObject(bytes, call);
  static u8 before[d3d::kDeviceSnapshotSize];
  if (verify) [[unlikely]]
    std::memcpy(before, g_delta_device, sizeof(before));
  const uint64_t seq = NextChainSeq();
  if (seq == g_chain_seq + 1) [[likely]]
    DirectDelta<true>(c, bytes, seq);
  else
    DirectLaterDelta(c, bytes, seq);
  if (verify) [[unlikely]]
    DirectVerify(before, bytes);
  if ((switches & kHandOverAskIndex) && call.indexed)
    AskIndexHeader(g_delta_device, g_chain_hint.fields);
  CountImmediateDraw();
  if (const u32 binding = UsualBinding(bytes))
    ApplyBindingLocked(binding);
  DrawStateLocked(g_delta_device, call, &g_render_chain.constants);
  ClearChainHint();
  render_thread::EndDirect();
  return true;
}
[[gnu::noinline, gnu::hot]] bool DirectDraw(DeltaChain &c, const DrawCall &call) { return DirectDrawHere<false>(c, call); }
// Port 1812 (2026-12-27): a frame's first draw (the chain's rebase, CaptureDelta's and RebaseForDraw's) with no render thread and without
// a capture: the whole device is copied once, from the game's into the renderer's copy, not into a capture, the shadow and from the capture into
// that copy (12.9 KB each). The shadow is stale as a whole: a draw that must wait for another thread fetches it, the sparse check reads the copy
// itself. The same steps in the same order, under the chain's lock. False: nothing is taken, the draw goes with a capture.
[[gnu::noinline]] bool DirectRebase(DeltaChain &c, u32 device_va, const DrawCall &call) {
  auto *const device = GuestPtr<d3d::Device>(device_va);
  if (!device || c.device.load(std::memory_order_relaxed) == device || !c.guard_ready || call.tessellation || !g_draw_hot.stack_fast ||
      StagingOn() || DeltasVerifyOn() || !(HandOverSwitches() & kHandOverUsual))
    return false;
  const u8 *const bytes = reinterpret_cast<const u8 *>(device);
  u32 vs_word;
  std::memcpy(&vs_word, bytes + d3d::kDeviceOffsetVertexShader, 4);
  const u32 binding = LastBindingOf(__builtin_bswap32(vs_word));  // (before State().mutex, as ever)
  if (!DirectDrawBegins(bytes))
    return false;
  if (!c.skip_unmarked.load(std::memory_order_relaxed))
    MarkUnmarkedGroups(device);
  if (!c.skip_guard.load(std::memory_order_relaxed) && g_layout_guard.period != 0)
    LayoutGuardLook(device);
  SasrtNoteKickStreams(bytes);
  RebaseChain(device_va, device, bytes, nullptr, false);
  RebaseForDraw(bytes);
  DrawChainOther(call, binding);
  render_thread::EndDirect();
  return true;
}
// ---------------------------------------------------------------------------
// Port 1815 (2026-12-27, renut_direct_held_marks): a usual draw that is held (port 1823), without the drawing side's own copy of the device. Its
// record was the one a render thread gets: the constant groups compared with the shadow, a line each that nothing else reads there, and for each
// chunk a word that says where its last bytes lie, two or three lines more, all of them out of the first cache by the next draw. But this very
// thread will soon have the renderer's copy in its cache and compare the chunks with it: so there the groups are compared too, as for a draw that
// is made at once (DirectDelta). The record has the chunks and groups that the marks name, as they are, with their masks (Named) in the header's place.
// 'stale' says that the shadow is behind, as there; whoever wants it has what is held run first (SettleShadowFromCopy).
// ---------------------------------------------------------------------------
[[gnu::noinline]] void HeldLater(const Named &n, uint64_t seq, const u8 *from) { (void)PutNamed<false>(n, seq, FromRecord{from}); }
[[gnu::always_inline]] inline void DrawHeld(const StreamDraw &draw, u32 switches) {
  const u8 *const body = reinterpret_cast<const u8 *>(&draw + 1);
  const Named &n = *reinterpret_cast<const Named *>(body);
  const uint64_t seq = NextChainSeq();
  if (seq == g_chain_seq + 1) [[likely]]
    (void)PutNamed<true>(n, seq, FromRecord{body + sizeof(Named)});
  else
    HeldLater(n, seq, body + sizeof(Named));
  if ((switches & kHandOverAskIndex) && draw.call.indexed)
    AskIndexHeader(g_delta_device, g_chain_hint.fields);
}
[[gnu::always_inline]] inline void DrawHeldRest(const StreamDraw &draw) {
  CountImmediateDraw();
  if (draw.binding)
    ApplyBindingLocked(draw.binding);
  DrawStateLocked(g_delta_device, draw.call, &g_render_chain.constants);
  ClearChainHint();
}
// ... as the delta a render thread would have got, for the general way (the keys that ask for it): in the turn, so one buffer is enough.
const u8 *HeldAsDelta(const Named &n, const u8 *from) {
  alignas(64) static u8 delta[kDeltaMaxBytes];
  u8 *to = delta + sizeof(DeltaHeader);
  uint64_t chunks = 0;
  for (uint64_t bits = n.named; bits; bits &= bits - 1) {
    const u32 b = u32(std::countr_zero(bits)), at = TouchBitOffset(b), size = TouchChunkBytes(b);
    if (((n.touched >> b) & 1) || std::memcmp(g_delta_device + at, from, size) != 0) {
      std::memcpy(to, from, size);
      to += size;
      chunks |= uint64_t(1) << b;
    }
    from += size;
  }
  uint64_t taken[2] = {};
  for (int stage = 0; stage < 2; ++stage)
    for (uint64_t mask = stage ? n.ps : n.vs; mask;) {
      const u32 group = u32(std::countl_zero(mask));
      const uint64_t bit = (uint64_t(1) << 63) >> group;
      mask &= ~bit;
      if (std::memcmp(g_delta_device + (stage ? kDeltaPixelF : kDeltaVertexF) + group * kDeltaUnitBytes, from, kDeltaUnitBytes) != 0) {
        std::memcpy(to, from, kDeltaUnitBytes);
        to += kDeltaUnitBytes;
        taken[stage] |= bit;
      }
      from += kDeltaUnitBytes;
    }
  const delta_write::ChunkBits bits = delta_write::ChunkBitsOf(chunks, kTouchFirstChunk);
  const DeltaHeader header{{bits.word[0], bits.word[1]}, taken[0], taken[1]};
  std::memcpy(delta, &header, sizeof(header));
  return delta;
}
[[gnu::cold, gnu::noinline]] void RunHeldOther(const StreamDraw &draw) {
  const bool hashed = (draw.end & kHashed) != 0;
  if (hashed)
    StreamVerify(draw, "before");
  if (const u32 switches = HandOverSwitches(); switches & kHandOverUsual) {
    static u8 before[d3d::kDeviceSnapshotSize];
    const bool verify = (draw.end & kHeldVerified) != 0;
    if (verify)
      std::memcpy(before, g_delta_device, sizeof(before));
    DrawHeld(draw, switches);
    if (verify)
      DirectVerify(before, HeldDeviceOf(draw.number));
    DrawHeldRest(draw);
  } else {
    const u8 *const body = reinterpret_cast<const u8 *>(&draw + 1);
    DeltaForDraw(HeldAsDelta(*reinterpret_cast<const Named *>(body), body + sizeof(Named)));
    DrawChainOther(draw.call, draw.binding);
  }
  if (hashed)
    StreamVerify(draw, "after");
  g_draw_stream.Done(draw.number, draw.end & ~(kHashed | kHeldVerified));
}
[[gnu::hot, gnu::noinline]] void RunHeldDraw(void *arg) {
  const StreamDraw &draw = *static_cast<const StreamDraw *>(arg);
  const u32 switches = g_draw_side.hand_over;
  if ((draw.end & (kHashed | kHeldVerified)) || !(switches & kHandOverUsual)) [[unlikely]]
    return RunHeldOther(draw);
  // Port 1872: the draw before has asked for the record's first eight lines, which a dozen chunks and groups outrun. The chunks come first: time enough.
  if (switches & kHandOverHeldLines) [[likely]]
    for (u32 k = 8; k < 14; ++k)  // (inside the ring: a record begins with DrawStream::kMost bytes free)
      __builtin_prefetch(static_cast<const u8 *>(arg) + k * 64);
  DrawHeld(draw, switches);
  DrawHeldRest(draw);
  g_draw_stream.Done(draw.number, draw.end);
}
// Its record's place, or null, as StreamPlaceFor (no chunk is noted in the stream's older bytes).
// 'kTurn': by whoever has the renderer's turn too.
template <bool kTurn>
[[gnu::always_inline]] inline StreamDraw *HeldPlaceFor(const u8 *bytes) {
  u8 *at = g_draw_stream.Here();
  if (const bool ended = g_draw_stream.RowEnded(); !at || ended) [[unlikely]] {  // (port 1817)
    at = g_draw_stream.More();
    if (!at) [[unlikely]]
      return nullptr;
    if constexpr (kTurn)
      if (!ended && LoadWord(g_ring_rows))  // port 1875: a look in the middle of a row
        render_thread::RowHasMuch();
  }
  if (g_draw_stream.AsksLines()) [[likely]]  // port 1872
    DrawStream::AskLines(at);
  if (StackSurfaceBound(bytes) || LoadWord(g_twin_holding)) [[unlikely]]
    return nullptr;
  if (__builtin_expect_with_probability(g_draw_stream.WantsWindow(), 0, 1.0))  // (port 1870)
    g_draw_stream.ReadyWindow();
  return reinterpret_cast<StreamDraw *>(at);
}
[[gnu::cold, gnu::noinline]] StreamDraw *HeldPlaceAlone(const u8 *bytes) { return HeldPlaceFor<false>(bytes); }
[[gnu::cold, gnu::noinline]] void KeepHeldDevice(StreamDraw *draw, const u8 *bytes) {  // (renut_direct_verify)
  std::memcpy(HeldDeviceOf(draw->number), bytes, d3d::kDeviceSnapshotSize);
  draw->end |= kHeldVerified;
}
// The record with its call in it: what the marks name, the bind. Under the chain's lock, as PutStreamDraw. 'kPlain': as there. The bytes of what the
// marks name (port 1871: the push apart).
// tabletennis-nx (2026-12-29): its first half by itself, for a draw whose vertices come later (QueueBeginHeld): what the marks name. Its bytes.
[[gnu::always_inline]] inline u32 WriteHeldMarks(DeltaChain &c, StreamDraw *draw, u8 *bytes) {
  const Named n = TakeNamed(c, bytes);
  u8 *const body = reinterpret_cast<u8 *>(draw + 1);
  Named *const head = new (body) Named;  // (word by word: a copy went by the stack, and its two vectors waited for the four stores)
  head->named = n.named;
  head->touched = n.touched;
  head->vs = n.vs;
  head->ps = n.ps;
  u8 *to = delta_write::CopyChunks(n.named & ~kShortTouchBit, bytes, body + sizeof(Named), [](u32 b) { return TouchBitOffset(b); });
  if constexpr (kShortTouchBit != 0) {
    if (n.named & kShortTouchBit) {
      std::memcpy(to, bytes + kShortTouchAt, kShortTouchBytes);
      to += kShortTouchBytes;
    }
  }
  to = delta_write::CopyGroups(n.vs, bytes + kDeltaVertexF, to);
  to = delta_write::CopyGroups(n.ps, bytes + kDeltaPixelF, to);
  c.stale |= n.named | kStaleAny;
  c.StaleGroups() |= n.vs | n.ps;
  return u32(to - body);
}
template <bool kPlain>
[[gnu::always_inline]] inline u32 WriteHeldDraw(DeltaChain &c, StreamDraw *draw, u32 vertex_bytes, u32 index_bytes) {
  u8 *const bytes = native::g_setter_hot.dev_bytes;
  u32 size = WriteHeldMarks(c, draw, bytes);
  const u32 delta = size;
  if constexpr (!kPlain) {
    draw->call.up_vertices = StreamOwnData(draw, size, draw->call.up_vertices, vertex_bytes);
    draw->call.up_indices = StreamOwnData(draw, size, draw->call.up_indices, index_bytes);
  }
  draw->binding = UsualBinding(bytes);
  draw->number = c.stream_draws;
  size += u32(sizeof(StreamDraw));
  const uint64_t end = draw->end = g_draw_stream.EndOf(size);
  if constexpr (!kPlain) {
    if (c.direct_verify) [[unlikely]]
      KeepHeldDevice(draw, bytes);
    if (c.stream_verify) [[unlikely]]
      HashStreamDraw(draw, size);
  }
  g_draw_stream.Commit(end);
  return delta;
}
// ... and its push.
// Port 1818: the turn's word if the caller is to let it go with the chain's lock (HeldHold); a plain draw's alone.
template <bool kPlain>
[[gnu::always_inline]] inline std::atomic<direct::Key> *PutHeldDraw(DeltaChain &c, StreamDraw *draw, u32 vertex_bytes, u32 index_bytes) {
  const u32 delta = WriteHeldDraw<kPlain>(c, draw, vertex_bytes, index_bytes);
  if constexpr (kPlain)
    return render_thread::HoldPlain(reinterpret_cast<const u8 *>(draw) + 128, &RunHeldDraw, draw, delta);
  render_thread::QueuePrefetchedPlain(draw, reinterpret_cast<const u8 *>(draw) + 128, &RunHeldDraw, draw, delta);
  return nullptr;
}
// ---------------------------------------------------------------------------
// tabletennis-nx (2026-12-29): a Begin*Vertices draw as a held draw of the chain. Its image (BeginImage) copied 2.6 KB of the device, was drawn as if
// everything had changed, and so was the plain draw behind it. The thread that begins it is the one that draws it: the marks say what has changed
// since the draw before, as for any other draw. The record is begun at the game's Begin (WriteHeldMarks: the device as it is then), waits in the
// draw stream, and gets its vertices and its place in the list at the flush.
//   All of it is under the chain's lock, and 'g_waiting_image' and the slot's 'image' say that a draw waits, as for an image (kWaitsHeld: here).
// Nobody begins another record meanwhile: every hook of this device flushes first, and another device's draw goes outside the chain (BegunByOther).
// ---------------------------------------------------------------------------
constexpr u16 kWaitsHeld = 2;  // WaitingVertices::image (1: a draw of the image ring)
// The record that waits: StreamDraw with 'end' the bytes of its body so far (and kHeldVerified), 'binding' the draws that have joined it.
[[gnu::always_inline]] inline StreamDraw &BegunDraw() { return *reinterpret_cast<StreamDraw *>(g_draw_stream.Begun()); }
// Another device's draw waits so. Under the chain's lock.
[[gnu::noinline]] bool BegunByOther(u32 device_va) {
  const u32 begun = g_waiting_image.device.load(std::memory_order_relaxed);
  return begun && begun != kImageQueued && begun != device_va &&
         g_vertices_waiting[VerticesWaitingSlot(begun)].image.load(std::memory_order_relaxed) == kWaitsHeld;
}
// The record's vertices into it, and it waits no more: the caller puts it into the list. Under the chain's lock.
[[gnu::always_inline]] inline StreamDraw *EndBegun(u32 slot) {
  StreamDraw *const draw = &BegunDraw();
  g_begun_told.joined += std::exchange(draw->binding, 0u);  // (0: such a draw has never applied a bind of its own: RunImageDraw)
  ++g_begun_told.draws;
  const uint64_t verified = draw->end & kHeldVerified;
  u32 size = u32(draw->end - verified);
  const u32 vertex_bytes = draw->call.count * draw->call.up_stride;
  g_begun_told.bytes += vertex_bytes;
  draw->call.up_vertices = StreamOwnData(draw, size, draw->call.up_vertices, vertex_bytes);
  const uint64_t end = g_draw_stream.EndOf(size + u32(sizeof(StreamDraw)));
  draw->end = end | verified;
  g_draw_stream.Commit(end);
  g_vertices_waiting[slot].image.store(0, std::memory_order_relaxed);
  g_waiting_image.device.store(0, std::memory_order_release);
  return draw;
}
// ... and put into the list, by whoever has both locks. kNone: no draw of this device's waits so. kTurnGone: it has filled the row, whose run has given
// the turn back.
enum class Begun : u32 { kPut, kNone, kTurnGone };
[[gnu::noinline]] Begun PutBegun(u32 slot, u32 device_va, direct::Key me) {
  if (g_vertices_waiting[slot].image.load(std::memory_order_relaxed) != kWaitsHeld ||
      g_waiting_image.device.load(std::memory_order_relaxed) != device_va) [[unlikely]]
    return Begun::kNone;
  StreamDraw *const draw = EndBegun(slot);
  if (!render_thread::PutHeld(reinterpret_cast<const u8 *>(draw) + 128, &RunHeldDraw, draw)) [[likely]]
    return Begun::kPut;
  render_thread::RunFullRow(me);
  return Begun::kTurnGone;
}
// The draw that waits, if it is this device's, queued: the flush of every hook (QueueWaitingImage).
[[gnu::cold, gnu::noinline]] void QueueBegunOther(u32 slot, u32 device_va) {  // (something is held back before a push, or another thread has a lock)
  const ChainMutex::Hold lock(g_delta.mutex);
  if (g_vertices_waiting[slot].image.load(std::memory_order_relaxed) != kWaitsHeld ||
      g_waiting_image.device.load(std::memory_order_relaxed) != device_va)
    return;
  StreamDraw *const draw = EndBegun(slot);
  render_thread::QueuePrefetchedPlain(draw, reinterpret_cast<const u8 *>(draw) + 128, &RunHeldDraw, draw, 6 * 64);
}
[[gnu::noinline]] void QueueBegun(u32 device_va) {
  const u32 slot = VerticesWaitingSlot(device_va);
  const render_thread::PushLook &look = render_thread::g_push_look;
  if (LoadWord(look.hold_both)) [[likely]] {
    const direct::Key me = direct::ThisThreadKey();
    if (g_delta.mutex.door.TryBoth(me)) [[likely]] {
      ChainMutex::BothHold lock(g_delta.mutex);
      if (render_thread::HeldMayFollow(look)) [[likely]] {
        lock.turn_gone = PutBegun(slot, device_va, me) == Begun::kTurnGone;
        return;
      }
    }
  }
  QueueBegunOther(slot, device_va);
}
// Port 1815: QueueDraw's usual draw without a render thread, whatever it brings: held as a record, made at once, or with a capture.
[[gnu::noinline]] void QueueDirect(DeltaChain &c, const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes) {
  const bool own = call.up_vertices || call.up_indices;
  if (!call.tessellation) [[likely]] {
    if (!c.holds) {
      if (DirectDraw(c, call)) [[likely]]
        return;
    } else if (!own || uint64_t(up_vertex_bytes) + up_index_bytes <= kStreamOwnMost) {
      if (StreamDraw *const draw = HeldPlaceFor<false>(native::g_setter_hot.dev_bytes)) [[likely]] {
        draw->call = call;
        PutHeldDraw<false>(c, draw, up_vertex_bytes, up_index_bytes);
        return;
      }
    }
  }
  DrawCapture *const capture = own ? TakeWithUpData(call, up_vertex_bytes, up_index_bytes) : g_capture_pool.Take(true);
  capture->call = call;
  capture->call.up_vertices = nullptr;
  capture->call.up_indices = nullptr;
  QueueUsualDraw(capture, own ? SnapshotKind::Delta : SnapshotKind::DeltaAlone);
}
[[gnu::noinline]] void QueueDrawOther(u32 device_va, const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes);
// Port 1412 (host code round, 2026-12-27): the usual draw's looks (QueueDrawOther has each one's story), none of its
// switches read: the drawer noted, its device's waiting vertices, the callbacks that wait. Whatever the first look or
// the one under the lock finds changed goes the general way from its start: nothing done here is wrong to do twice.
[[gnu::always_inline]] inline void UsualLooks(u32 device_va) {
  if (LoadWord(g_draw_hot.note_last) != device_va) [[unlikely]]
    NoteDrawerSlow(device_va);
  if (!VerticesWaitingNone(device_va)) [[unlikely]]
    FlushDeferredVertices(device_va);
  if (LoadWord(g_callback_line.waiting) != 0) [[unlikely]]  // (CallbacksWaitingNone)
    RunReadyCallbacks();
}
[[gnu::noinline]] void UsualLooksOther(u32 device_va) { UsualLooks(device_va); }  // (port 1633: when there is something to do)
[[gnu::always_inline]] inline bool UsualUnderLock(DeltaChain &c, u32 device_va) {
  return LoadWord(c.usual_va) == device_va && native::g_setter_hot.dev_va == device_va &&
         (!c.guard_look || UsualGuardLook(c, device_va, native::g_setter_hot.dev_bytes));
}
void QueueDraw(u32 device_va, const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes) {
  DeltaChain &c = g_delta;
  if (LoadWord(c.usual_va) == device_va) [[likely]] {
    UsualLooks(device_va);
    const ChainMutex::FastHold lock(c.mutex);  // (let go before the general way takes it again)
    if (UsualUnderLock(c, device_va)) [[likely]] {
      if (c.direct) [[likely]]  // port 1800 (on by default), 1815
        return QueueDirect(c, call, up_vertex_bytes, up_index_bytes);
      const bool own = call.up_vertices || call.up_indices;  // port 1416: vertices or indices of its own
      // Port 1630 (a tessellated one may be held for its twin); port 1632: with its own data when that fits.
      if (!call.tessellation && (!own || uint64_t(up_vertex_bytes) + up_index_bytes <= kStreamOwnMost)) [[likely]] {
        if (StreamDraw *const draw = StreamPlaceFor(native::g_setter_hot.dev_bytes)) [[likely]] {
          draw->call = call;
          return QueueStreamDraw(draw, up_vertex_bytes, up_index_bytes);
        }
      }
      DrawCapture *const capture =
          own ? TakeWithUpData(call, up_vertex_bytes, up_index_bytes) : g_capture_pool.Take(true);
      capture->call = call;
      capture->call.up_vertices = nullptr;
      capture->call.up_indices = nullptr;
      return QueueUsualDraw(capture, own ? SnapshotKind::Delta : SnapshotKind::DeltaAlone);
    }
  }
  QueueDrawOther(device_va, call, up_vertex_bytes, up_index_bytes);
}

// Port 1419 (host code round, 2026-12-27): DrawVertices and DrawIndexedVertices from their hooks' arguments. The hook looked at
// five switches of its own at every draw (the renderer ready, not shutting down, a declaration of the game's own seen, the
// indices to be copied now with its guard), each on a line of its own, and made the call on the stack, from where it was
// copied into the capture. 'plain_va' answers the five with the usual way's own look (one word on a line the draw reads
// anyway), and the call is written once, where it stays. A device that records, and any other draw: the hook's way.
//
// Port 1633 (host code round 2, 2026-12-27): the whole of it in one function, for the draw that goes by the stream with nothing to look
// after. Its looks once: the way's word gives the device and the slot of its waiting vertices together, these, the
// drawer's note and the callbacks are looked at before the lock (what they do takes locks of its own), and the rest under it alone,
// where alone it holds: the word again, the setters' device, what asks for the general form (PlainLooks), the stream's
// room, the surfaces, a held twin. (The looks' order says nothing: each only sends the draw another way.) Any other
// plain draw of the device: QueuePlainUsual, from the start.
[[gnu::always_inline]] inline void WritePlainCall(DrawCall &call, u32 primitive, u32 start, u32 count, u32 base_vertex, bool indexed) {
  call.primitive = primitive;
  call.indexed = indexed;
  call.start_vertex = indexed ? 0 : start;
  call.count = count;
  call.base_vertex = i32(base_vertex);
  call.start_index = indexed ? start : 0;
  call.tessellation = false;
  call.own_declaration = 0;
  call.up_vertices = nullptr;
  call.up_stride = 0;
  call.up_vertex_count = 0;
  call.up_indices = nullptr;
  call.up_indices_32 = false;
}
// Port 1800: a plain draw with no render thread, made here before its hook returns.
// Port 1811 (2026-12-27): one function with the draw's pass in it, looked at as QueuePlainDraw looks: once before the lock for what takes locks of
// its own, once under it. The device is 'usual_va', on the line with everything else of the chain that the draw reads or writes.
[[gnu::noinline, gnu::hot]] void QueuePlainDirect(u32 device_va, u32 primitive, u32 start, u32 count, u32 base_vertex, bool indexed) {
  DeltaChain &c = g_delta;
  const native::SetterHot &sh = native::g_setter_hot;
  if (LoadWord(c.usual_va) == device_va && LoadWord(c.direct_plain)) [[likely]] {
    if (!VerticesWaitingNone(device_va) || LoadWord(g_draw_hot.note_last) != device_va || LoadWord(g_callback_line.waiting) != 0) [[unlikely]]
      UsualLooksOther(device_va);
    const ChainMutex::FastHold lock(c.mutex);  // (let go before the general way takes it again)
    // (Port 1637: whether the device records is in the word too: PlainDrawsWhileRecording.)
    if (LoadWord(c.usual_va) == device_va && LoadWord(c.direct_plain) && sh.dev_va == device_va && !c.holds) [[likely]] {
      // (written field by field where it stays: a DrawCall made with its defaults is written in pieces that lie across its fields)
      alignas(DrawCall) u8 place[sizeof(DrawCall)];
      DrawCall &call = *reinterpret_cast<DrawCall *>(place);
      WritePlainCall(call, primitive, start, count, base_vertex, indexed);
      const bool plain = !PlainLooks(c);
      if (plain ? DirectDrawHere<true>(c, call) : UsualUnderLock(c, device_va) && DirectDraw(c, call)) [[likely]]
        return;
      if (LoadWord(c.usual_va) == device_va) {  // (else the guard's look has taken the way back)
        DrawCapture *const capture = g_capture_pool.Take(true);
        capture->call = call;
        return QueueUsualDraw(capture, SnapshotKind::DeltaAlone);
      }
      // (from where they lie: kept in registers they are put away and fetched around every call of the usual way)
      primitive = call.primitive, start = call.indexed ? call.start_index : call.start_vertex, count = call.count;
      base_vertex = u32(call.base_vertex), indexed = call.indexed;
    }
  }
  DrawPlainOther(device_va, primitive, start, count, base_vertex, indexed);
}
// Port 1815: a plain draw that is held: QueuePlainDraw's looks, and the record of HeldMarksOn. Any other draw of such a frame: the hook's way.
// Port 1871: for those that QueuePlainHeld does not take, and with its key off.
[[gnu::noinline]] void QueueHeldApart(u32 device_va, u32 primitive, u32 start, u32 count, u32 base_vertex, bool indexed) {
  DeltaChain &c = g_delta;
  const native::SetterHot &sh = native::g_setter_hot;
  if (LoadWord(c.usual_va) == device_va && LoadWord(c.direct_plain)) [[likely]] {
    if (!VerticesWaitingNone(device_va) || LoadWord(g_draw_hot.note_last) != device_va || LoadWord(g_callback_line.waiting) != 0) [[unlikely]]
      UsualLooksOther(device_va);
    ChainMutex::HeldHold lock(c.mutex);  // (port 1818: lets the turn go too)
    if (LoadWord(c.usual_va) == device_va && LoadWord(c.direct_plain) && sh.dev_va == device_va && c.holds && !PlainLooks(c)) [[likely]] {
      if (StreamDraw *const draw = HeldPlaceFor<false>(sh.dev_bytes)) [[likely]] {
        WritePlainCall(draw->call, primitive, start, count, base_vertex, indexed);
        lock.turn = PutHeldDraw<true>(c, draw, 0, 0);
        return;
      }
    }
  }
  DrawPlainOther(device_va, primitive, start, count, base_vertex, indexed);
}
// Port 1871 (2026-12-28; renut_direct_one_word): the same with both locks taken at once (direct_turn.h Door), each thing looked at once, under them, and
// the draw put into the list here. Whatever is not as usual, nothing done yet: QueueHeldApart from the start.
[[gnu::noinline, gnu::hot]] void QueuePlainHeld(u32 device_va, u32 primitive, u32 start, u32 count, u32 base_vertex, bool indexed) {
  DeltaChain &c = g_delta;
  const render_thread::PushLook &look = render_thread::g_push_look;
  const u32 slot = VerticesWaitingSlot(device_va);
  const bool none = VerticesWaitingNoneIn(slot);
  // (tabletennis-nx, 2026-12-29: or nothing waits but a draw begun in the stream: queued under the same hold of the locks)
  if (LoadWord(look.hold_both) && LoadWord(g_callback_line.waiting) == 0 && (none || VerticesWaitBegunAlone(slot)) &&
      LoadWord(g_draw_hot.note_last) == device_va) [[likely]] {
    const direct::Key me = direct::ThisThreadKey();
    if (c.mutex.door.TryBoth(me)) [[likely]] {
      const native::SetterHot &sh = native::g_setter_hot;
      ChainMutex::BothHold lock(c.mutex);
      if (LoadWord(c.usual_va) == device_va && HeldLooks(c) && sh.dev_va == device_va && render_thread::HeldMayFollow(look)) [[likely]] {
        const Begun before = none ? Begun::kPut : PutBegun(slot, device_va, me);
        lock.turn_gone = before == Begun::kTurnGone;
        if (StreamDraw *const draw = before == Begun::kPut ? HeldPlaceFor<true>(sh.dev_bytes) : nullptr) [[likely]] {
          WritePlainCall(draw->call, primitive, start, count, base_vertex, indexed);
          (void)WriteHeldDraw<true>(c, draw, 0, 0);
          if (render_thread::PutHeld(reinterpret_cast<const u8 *>(draw) + 128, &RunHeldDraw, draw)) [[unlikely]] {
            lock.turn_gone = true;
            render_thread::RunFullRow(me);
          }
          return;
        }
      }
    }
  }
  QueueHeldApart(device_va, primitive, start, count, base_vertex, indexed);
}
[[gnu::noinline]] void QueuePlainUsual(u32 device_va, u32 primitive, u32 start, u32 count, u32 base_vertex, bool indexed) {
  DeltaChain &c = g_delta;
  if (c.direct)
    return c.holds ? QueuePlainHeld(device_va, primitive, start, count, base_vertex, indexed)
                   : QueuePlainDirect(device_va, primitive, start, count, base_vertex, indexed);
  if (u32(LoadWord(c.plain)) == device_va && native::g_setter_hot.dev_va == device_va &&
      !RecordsNow(native::g_setter_hot.dev_bytes)) [[likely]] {
    UsualLooks(device_va);
    const ChainMutex::FastHold lock(c.mutex);  // (let go before the general way takes it again)
    if (u32(LoadWord(c.plain)) == device_va && UsualUnderLock(c, device_va)) [[likely]] {
      StreamDraw *const draw = StreamPlaceFor(native::g_setter_hot.dev_bytes);  // port 1630
      DrawCapture *const capture = draw ? nullptr : g_capture_pool.Take(true);
      WritePlainCall(draw ? draw->call : capture->call, primitive, start, count, base_vertex, indexed);
      if (draw) [[likely]]
        return QueueStreamDraw(draw, 0, 0);
      return QueueUsualDraw(capture, SnapshotKind::DeltaAlone);
    }
  }
  DrawPlainOther(device_va, primitive, start, count, base_vertex, indexed);
}
[[gnu::hot]] void QueuePlainDraw(u32 device_va, u32 primitive, u32 start, u32 count, u32 base_vertex, bool indexed) {
  DeltaChain &c = g_delta;
  // Port 1841 (host code round 2, 2026-12-27; in-run A/B 1271): the three lines a draw begins with were waited for one after the other (15 of its
  // 116 samples in a level): the kept word, the device's slot of waiting draws, whose place was read out of that word, and the stream's line with
  // the lock, which nothing asks for ahead of its exclusive load. The slot is worked out from the device now (the word's high half is the
  // same: PlainWord), in front of the look at the word, and the stream's line asked for here.
  if (native::g_setter_hot.round4 & native::kRound4AskStream) [[likely]]
    __builtin_prefetch(&g_draw_stream.owner, 1);
  const u32 slot = VerticesWaitingSlot(device_va);
  const uint64_t way = LoadWord(c.plain);
  // (port 1871: straight on; with a render thread the word is kept. Port 1873: in front, not behind all of that way's code)
  if (__builtin_expect_with_probability(u32(way) != device_va, 1, 0.6)) {
    if (c.holds) [[likely]]
      return QueuePlainHeld(device_va, primitive, start, count, base_vertex, indexed);
  } else {
    if (!VerticesWaitingNoneIn(slot) || LoadWord(g_draw_hot.note_last) != device_va || LoadWord(g_callback_line.waiting) != 0) [[unlikely]]
      UsualLooksOther(device_va);
    const ChainMutex::FastHold lock(c.mutex);
    const native::SetterHot &sh = native::g_setter_hot;
    // (Port 1637: whether the device records is in the word too: PlainDrawsWhileRecording.)
    if (LoadWord(c.plain) == way && sh.dev_va == device_va && !PlainLooks(c)) [[likely]] {
      if (StreamDraw *const draw = StreamPlaceFor(sh.dev_bytes)) [[likely]] {
        WritePlainCall(draw->call, primitive, start, count, base_vertex, indexed);
        return PutStreamDraw<true>(draw, 0, 0);
      }
    }
  }
  QueuePlainUsual(device_va, primitive, start, count, base_vertex, indexed);
}
void NoPlainDraws() {
  g_no_plain_draws.store(true, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_seq_cst);  // (KeepUsualWay, KeepBeginWay)
  g_delta.plain.store(kNoUsualDevice, std::memory_order_relaxed);
  g_delta.direct_plain.store(false, std::memory_order_relaxed);  // port 1800
  g_waiting_image.way.store(0, std::memory_order_relaxed);
}
// Port 1637 (host code round 2, 2026-12-27): BeginCommandBuffer and EndCommandBuffer, behind their change of the device's word (RecordsNow):
// while a device records, its draws are recorded, so none of them may go by the kept words. The draws asked the device for it, a word
// on a line that no other part of a draw reads. A device is one thread's at a time, so its draws are before or behind this, and the
// hooks here are the only writers of that word. Behind the End the words are as the last rebase left them (KeepPlainWord), unless its usual way is gone.
void PlainDrawsWhileRecording(u32 device_va, bool records) {
  WaitingImage &waiting = g_waiting_image;
  if (records) {
    if (u32(LoadWord(g_delta.plain)) == device_va)
      g_delta.plain.store(kNoUsualDevice, std::memory_order_relaxed);
    if (LoadWord(g_delta.usual_va) == device_va)  // port 1800
      g_delta.direct_plain.store(false, std::memory_order_relaxed);
    if (u32(LoadWord(waiting.way)) == device_va)
      waiting.way.store(0, std::memory_order_relaxed);  // (KeepBeginWay's next one brings it back)
    return;
  }
  const ChainMutex::Hold lock(g_delta.mutex);
  if (device_va && LoadWord(g_delta.usual_va) == device_va && render_thread::UnseenDevice() != device_va)
    KeepPlainWord(g_delta, device_va, GuestPtr<const u8>(device_va));
}
void PausePlainDraws() {  // port 1765
  std::atomic_thread_fence(std::memory_order_seq_cst);  // (port 1636: KeepBeginWay's store and look are the other way round)
  g_delta.plain.store(kNoUsualDevice, std::memory_order_relaxed);
  g_delta.direct_plain.store(false, std::memory_order_relaxed);  // port 1800
  g_waiting_image.way.store(0, std::memory_order_relaxed);
}
void QueueDrawOther(u32 device_va, const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes) {
  if (g_host_round.kick_draws) [[unlikely]]  // port 1091 (0 after the first draw with the key off)
    KickAfterDraws(device_va);
  if (g_host_round.chain_ahead)  // renut-ultimate (A/B 706): the lock's line, for writing, while the looks below run
    __builtin_prefetch(&g_delta.mutex, 1);
  {
    uint64_t cap = g_host_round.cap_line ? g_host_round.cap : g_backlog_cap;  // renut-ultimate (A/B 733)
    if (cap == ~uint64_t(0)) [[unlikely]]
      cap = g_host_round.cap = g_backlog_cap = uint64_t(REXCVAR_GET(renut_ring_backlog_cap));
    static u32 tick = 0;  // (several game threads may draw: a lost count only moves the look)
    if (cap && (++tick & 31u) == 0 && banjo::renut_gpu::g_ab_off_plain != 518 && render_thread::Backlog() > cap)
      WaitForBacklog(cap);
  }
  // blur-nx (2026-11-18, the census's #29): the immediate draws and their queueing time on the game threads.
  struct HbScope {
    bool on;
    uint64_t t0;
    ~HbScope() {
      if (on) {
        ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kImmediateDraws);
        ::renut::gpu::host_batch::Add(::renut::gpu::host_batch::kImmediateTicks, ::renut::gpu::host_batch::Ticks() - t0);
      }
    }
  } hb_scope{::renut::gpu::host_batch::CensusOn(),
             ::renut::gpu::host_batch::CensusOn() ? ::renut::gpu::host_batch::Ticks() : 0};
  NoteDrawer(device_va);  // blur-nx (2026-11-13, M-31's census)
  namespace h50 = ::ssasr::host50;
  struct H50Scope {  // ssasr-nx (2026-11-26, batch 4 #50): the draw's host time (the census)
    uint64_t t0;
    ~H50Scope() {
      if (t0) {
        h50::Add(h50::kDrawCalls);
        h50::Add(h50::kDrawTicks, h50::Ticks() - t0);
      }
    }
  } h50_scope{h50::CensusOn() ? h50::Ticks() : 0};
  // renut-ultimate (A/B 715): the chain line's copy, else the latch's line.
  const int8_t deltas_line = g_delta.deltas_on.load(std::memory_order_relaxed);
  const bool deltas = deltas_line >= 0 ? deltas_line > 0 : DeltasOn();  // bangaio-nx (2026-10-29, ARM): read once
  // pgr4-nx (2026-12-10, the game thread's host code): the marked chain's early return here, not in the call (with the
  // marks on, PrefetchDeltaLines only returned: 0.6 % of the main game thread for the call and its device lookup).
  // pgr4-nx (2026-12-11, A/B 606): the draw's switches from one line (DrawHot), the prefetch's after the marked test.
  const DrawHot &hot = DrawHotNow();
  if (hot.on ? deltas && !(g_delta.marked && hot.marked && DeltaMarksSink(device_va)) && hot.delta_prefetch
             : deltas && DeltaPrefetchOn() && !(g_delta.marked && MarkedDeltasOn(device_va)))
    PrefetchDeltaLines(device_va);  // bangaio-nx (2026-10-29, v6)
  // ssasr-nx (2026-11-26, batch 4 #15): the two flushes' fast paths inline (their counts of this device: blur-nx's
  // blur_renut_flush_fast_local form), not two calls and their statics' guards at every draw.
  if (!((hot.on ? hot.fast15 : h50::On(15) && HookFastPathsOn()) && VerticesWaitingNone(device_va)))  // (see FlushDeferredVertices)
    FlushDeferredVertices(device_va);
  // renut-ultimate (A/B 716): RunReadyCallbacks' own first look (the hooks' fast paths on, nothing waiting), here: the
  // fast paths' switch from the draw line (hot.fast15 holds it), the count from its own line.
  if (!(g_delta.ready_inline.load(std::memory_order_relaxed) && CallbacksWaitingNone()))
    RunReadyCallbacks();
  // banjo-nx (2026-10-20, from sa2-nx, banjo_renut_snapshot_deltas): made and queued under the chain's lock.
  std::unique_lock<ChainMutex> chain;
  if (deltas)
    chain = std::unique_lock<ChainMutex>(g_delta.mutex);
  // blur-nx (2026-11-13, #51): another device's Begin*Vertices delta waiting: this draw whole, outside the chain.
  // (tabletennis-nx, 2026-12-29: nor while its draw waits in the draw stream)
  const bool cross = deltas && ((g_delta.deferred_device && g_delta.deferred_device != device_va) || (g_delta.holds && BegunByOther(device_va)));
  if (cross)
    ++g_delta.cross;
  if (deltas && !cross && g_delta.direct && (!render_thread::HoldsDraws() || HeldMarksOn()) &&
      DirectRebase(g_delta, device_va, call))  // port 1812 (1823, 1815)
    return;
  const uint64_t capture_t0 = h50::CensusOn() ? h50::Ticks() : 0;
  // ssasr-nx (2026-11-27, batch 5 N23): a DrawPrimitiveUP draw's capture from the big ones (its vertices follow; the
  // trail writer's 5-8 KB were two of the console census's allocation sites). Under the chain's lock, as CaptureDelta.
  if (deltas)
    g_capture_big_next = !cross && call.up_vertices && up_vertex_bytes + up_index_bytes >= 2048;
  DrawCapture *capture = deltas && !cross ? CaptureDelta(device_va, call) : Capture(device_va, call);
  if (deltas)
    g_capture_big_next = false;
  if (capture_t0)
    h50::Add(h50::kCaptureTicks, h50::Ticks() - capture_t0);
  if (!capture)
    return;
  if (call.up_vertices || call.up_indices)
    CopyUpData(capture, call, up_vertex_bytes, up_index_bytes);
  // renut-ultimate (A/B 732): the drawing device's bytes from the setter line (the same address), not GuestPtr's base.
  const native::SetterHot &sh = native::g_setter_hot;
  const u8 *const device_bytes = g_host_round.dev_from_line && device_va && device_va == sh.dev_va
                                     ? sh.dev_bytes : GuestPtr<const u8>(device_va);
  if (const auto *guest_device = device_bytes) {
    u32 vs_word;
    std::memcpy(&vs_word, guest_device + d3d::kDeviceOffsetVertexShader, 4);
    // ssasr-nx (2026-11-27, batch 5 H9): the answer kept for the vertex shader of the draw before while no binding
    // changed since (the generation read before the lookup: a change during it shows at the next draw). Under the
    // chain's lock (the draw hook's), as is the cache.
    static u32 cached_vs = 0, cached_id = 0, cached_gen = ~0u;
    const u32 vs = __builtin_bswap32(vs_word);
    if (hot.on) {
      // pgr4-nx (2026-12-11, A/B 606): H9 from the draw's line: its switch, its generation (raised beside
      // g_last_binding_gen, NoteDrawBindingsChanged) and its kept answer (the statics below are the off half's).
      if (hot.h9) {
        capture->binding = BindingKept(vs);
      } else {
        capture->binding = LastBindingOf(vs);
      }
    } else if (::ssasr::host50::On(::ssasr::host50::H(9))) {
      // pgr4-nx (2026-12-10, the game thread's host code): read relaxed, with the acquire fence only before a lookup
      // (the same ordering for the lookup; a kept answer reads nothing after it): the acquire load at every draw was
      // 0.2 % of the main game thread.
      const u32 gen = g_last_binding_gen.load(std::memory_order_relaxed);
      if (vs != cached_vs || gen != cached_gen) {
        std::atomic_thread_fence(std::memory_order_acquire);
        cached_id = LastBindingOf(vs);
        cached_vs = vs;
        cached_gen = gen;
      }
      capture->binding = cached_id;
    } else {
      capture->binding = LastBindingOf(vs);
    }
  }
  // banjo-nx (2026-11-23, banjo_renut_tile_twin_merge): an upper tile's tessellated draw held for its twin, or queued
  // with the one held (a draw of the chain only: under its lock, in its order).
  if (deltas && !cross && !g_delta.skip_twin.load(std::memory_order_relaxed) && TakeTwinCapture(device_va, call, capture))
    return;
  if (g_host_round.n15_line ? g_host_round.n15 : ::ssasr::host50::On(::ssasr::host50::N(15)))  // (A/B 747)
    QueueWholeOrDelta(capture);
  else
    QueueCapture(capture);
  // pgr4-nx (2026-12-10, the main game thread's host code; renut_next_delta_prefetch, A/B 601): the next draw's delta
  // buffer (the chain's next capture, whose first line Take asked for a draw ago) is asked for for writing now: its
  // first four lines (a delta is ~300 bytes), a whole draw of game code ahead of the stores. The render thread read them
  // last, on another core. (594 left out N16's eight lines asked for right before the stores: those cost.)
  if (deltas && g_delta.next_delta_prefetch)
    g_capture_pool.PrefetchNextStateForWrite(256);
}

// What a shader's cache entry says of the float constants it reads (port 1418: in one place, worked out once an entry).
struct ShaderReads {
  const ShaderCacheEntry *entry;  // null: no shader (nothing read), or nothing kept
  uint32_t mask[8];               // the entry's floatConstants when the rest was worked out
  u32 count;                      // the registers from 0 to its highest one
  u32 group_bytes;                // its groups' bytes
  uint64_t groups;                // blur-nx (2026-11-13, #53): bit g: a register of 4g..4g+3 (64 bytes) is read
};
constexpr ShaderReads kReadsNothing{};
// Port 1417: a loop of a few turns, not hot: one short body (the compiler wrote each turn out, or a vector form with its rest).
#if defined(__GNUC__) && !defined(__clang__)
#define RENUT_FEW_TURNS _Pragma("GCC unroll 1") _Pragma("GCC novector")
#else
#define RENUT_FEW_TURNS
#endif
[[gnu::noinline]] void FindShaderReads(const ShaderCacheEntry *entry, ShaderReads &out) {
  u32 count = 0;
  uint64_t groups = 0;
  RENUT_FEW_TURNS
  for (u32 w = 0; w < 8; ++w) {
    const u32 bits = entry->floatConstants[w];
    out.mask[w] = bits;
    if (!bits)
      continue;
    count = w * 32 + 32 - u32(std::countl_zero(bits));
    u32 four = bits | (bits >> 1);  // each four registers' bit on the lowest of them
    four = (four | (four >> 2)) & 0x11111111u;
    four = (four | (four >> 3)) & 0x03030303u;  // and the eight of them together
    four = (four | (four >> 6)) & 0x000F000Fu;
    groups |= uint64_t((four | (four >> 12)) & 0xFFu) << (w * 8);
  }
  out.entry = entry;
  out.count = count;
  out.group_bytes = u32(std::popcount(groups)) * 64;
  out.groups = groups;
}

// blur-nx (2026-11-13, #13, banjo_renut_deferred_narrow): the float constant registers the bound shader at 'offset' reads;
// null when it is neither a renderer record of 'kind' nor an in-place shader of 'kind' (FindShaderLocked's order: the
// record registry, then the in-place shaders), or has no cache entry. No pixel shader reads none (the render thread then
// uses kNoRegisters).
// ssasr-nx (2026-11-27, batch 5 H10): 'kept' has the last entry's of this kind, with its read mask (found again when either
// differs): two lookups a Begin*Vertices draw, the same shaders draw after draw (0.08-0.09 ms a frame in the console
// tables). Under the chain's lock (CaptureDeferred's callers hold it when the deltas are on).
// Port 1635: the entry by itself ('va': the shader's address). kEntryUnknown: the registers are not known; null: no pixel shader.
const ShaderCacheEntry *const kEntryUnknown = reinterpret_cast<const ShaderCacheEntry *>(uintptr_t(1));  // (no entry lies there)
[[gnu::noinline]] const ShaderCacheEntry *ShaderEntryElsewhere(u32 va, RecordKind kind) {
  if (!va)
    return kind == RecordKind::PixelShader ? nullptr : kEntryUnknown;
  const ShaderCacheEntry *entry = nullptr;
  RecordKind found;
  if (state_census::Add(state_census::kReadsTable); records::Lookup(va, &found) && found == kind) {
    const auto *record = GuestPtr<const ShaderRecord>(va);
    if (!record)
      return kEntryUnknown;
    entry = record->entry;
  } else if (!InPlaceShaderEntry(va, kind, &entry)) {  // blur-nx (2026-11-13, #13's fix): Blur's shaders
    return kEntryUnknown;
  }
  return entry ? entry : kEntryUnknown;
}
[[gnu::always_inline]] inline const ShaderCacheEntry *ShaderEntryOf(u32 va, RecordKind kind) {
  if (const ShaderRecord *const own = ShaderRecordAt(va, kind)) [[likely]] {  // port 1640: the record says it itself
    state_census::Add(state_census::kReadsRecord);
    return own->entry ? own->entry : kEntryUnknown;
  }
  return ShaderEntryElsewhere(va, kind);
}
[[gnu::always_inline]] inline u32 ShaderWord(const u8 *device, u32 offset) {
  u32 word;
  std::memcpy(&word, device + offset, 4);
  return __builtin_bswap32(word);
}
[[gnu::always_inline]] inline const ShaderReads *ShaderReadsOf(const u8 *device, u32 offset, RecordKind kind, ShaderReads &kept) {
  const ShaderCacheEntry *const entry = ShaderEntryOf(ShaderWord(device, offset), kind);
  if (entry == kEntryUnknown)
    return nullptr;
  if (!entry)
    return &kReadsNothing;
  if (kept.entry != entry || std::memcmp(kept.mask, entry->floatConstants, sizeof(kept.mask)) != 0) [[unlikely]]
    FindShaderReads(entry, kept);
  return &kept;
}
// Port 1635: what BeginImage needs of an entry, kept for sixteen of them by their addresses, so that a draw whose shaders are among them reads
// nothing of the entries themselves (two lines a draw that nothing else on this thread touches: a trip to memory each). An entry never
// changes: the two tables they lie in are made once, before the first shader (render/shader_library.cpp), and are read only.
// Under the chain's lock.
struct alignas(32) KeptReads {
  const ShaderCacheEntry *entry = nullptr;
  uint64_t groups = 0;
  u32 group_bytes = 0, count = 0;
};
// Port 1639: 64 places, not 16: each entry has one, and with the 28 images a frame of a level two that shared theirs were worked out again at every
// draw, each from its entry's own lines. Only the places in use are ever read. How often one is made: the 10 s report (reads_made).
constexpr u32 kKeptReadsBits = 6;
alignas(64) constinit KeptReads g_kept_reads[1u << kKeptReadsBits];
[[gnu::cold, gnu::noinline]] void FillKeptReads(KeptReads &kept, const ShaderCacheEntry *entry) {
  ShaderReads reads{};  // (no pixel shader: nothing)
  if (entry)
    FindShaderReads(entry, reads);
  kept = {entry, reads.groups, reads.group_bytes, reads.count};
}
[[gnu::cold, gnu::noinline]] void CheckKeptReads(const KeptReads &kept) {  // (renut_draw_stream_verify)
  KeptReads now;
  FillKeptReads(now, kept.entry);
  if (now.groups == kept.groups && now.group_bytes == kept.group_bytes && now.count == kept.count)
    return;
  if (g_stream_differ.fetch_add(1, std::memory_order_relaxed) < 16)
    RGPU_WARN("[renut] renut_draw_stream_verify: a shader's cache entry reads other constants than it did (groups {:016X}, then {:016X})",
              now.groups, kept.groups);
}
[[gnu::always_inline]] inline const KeptReads &KeptReadsOf(const ShaderCacheEntry *entry) {
  KeptReads &kept = g_kept_reads[(u32(uintptr_t(entry) >> 3) * 0x9E3779B1u) >> (32 - kKeptReadsBits)];
  if (kept.entry != entry) [[unlikely]] {
    ++g_images_told.reads_made;
    FillKeptReads(kept, entry);
  }
  return kept;
}

// blur-nx (2026-11-13, #53): the groups of 'groups' (bit g = registers 4g..4g+3, 64 bytes) of one stage's constants.
// 'own' (port 1639): 'out' is in the images' ring: CopyLines.
[[gnu::always_inline]] inline void CopyGroups(u8 *out, const u8 *constants, uint64_t groups, bool own = false) {
  if (own)
    for (uint64_t m = groups; m; m &= m - 1)
      ImageStream::OwnLine(out + size_t(std::countr_zero(m)) * 64);
  for (; groups; groups &= groups - 1) {
    const size_t at = size_t(std::countr_zero(groups)) * 64;
    std::memcpy(out + at, constants + at, 64);
  }
}

// NaNs (0xFF bytes) in every byte a narrowed capture leaves out (banjo_renut_deferred_narrow_poison, off).
[[gnu::cold, gnu::noinline]] void PoisonNarrow(u8 *out) { std::memset(out, 0xFF, d3d::kDeviceSnapshotSize); }
// banjo_renut_deferred_narrow_groups off: the registers from 0 to each shader's highest one. The bytes.
[[gnu::cold, gnu::noinline]] size_t CopyPrefixes(u8 *out, const u8 *bytes, const ShaderReads &vs, const ShaderReads &ps) {
  std::memcpy(out + kDeltaVertexF, bytes + kDeltaVertexF, size_t(vs.count) * 16);
  std::memcpy(out + kDeltaPixelF, bytes + kDeltaPixelF, size_t(ps.count) * 16);
  return size_t(vs.count + ps.count) * 16;
}
[[gnu::cold, gnu::noinline]] u8 *NewNarrow(DrawCapture &capture) {
  capture.narrow.reset(new u8[d3d::kDeviceSnapshotSize]);
  return capture.narrow.get();
}

// The capture of a Begin*Vertices draw: Capture()'s, with only the float constant registers its shaders read (the
// rest of the device whole); Capture() itself when a shader's registers are not known.
// Port 1418 (host code round, 2026-12-27): here, behind the draw line's switches (the stack surfaces' look is a draw's), its own
// switches in one byte, what is off or seldom out of line.
// Port 1635: the draws that BeginImage does not take, into a capture (null: none).
DrawCapture *CaptureDeferred(u32 device_va, const DrawCall &call, bool deltas, const DrawHot &hot) {
  u8 how = g_narrow_how.load(std::memory_order_relaxed);
  if (!how) [[unlikely]]
    how = NarrowHowAsk();
  if (!(how & kNarrowOn)) [[unlikely]]
    return Capture(device_va, call);
  auto *device = GuestPtr<d3d::Device>(device_va);
  if (!device)
    return nullptr;
  const auto *bytes = reinterpret_cast<const u8 *>(device);
  static ShaderReads kept[2];  // (under the chain's lock)
  ShaderReads found[2];
  ShaderReads *reads = kept;
  if (!(how & kNarrowKept) || !deltas) [[unlikely]] {  // H10 or the deltas off (no lock): nothing is kept
    found[0].entry = found[1].entry = nullptr;
    reads = found;
  }
  const ShaderReads *const vs = ShaderReadsOf(bytes, d3d::kDeviceOffsetVertexShader, RecordKind::VertexShader, reads[0]);
  if (!vs) [[unlikely]]
    return Capture(device_va, call);
  const ShaderReads *const ps = ShaderReadsOf(bytes, d3d::kDeviceOffsetPixelShader, RecordKind::PixelShader, reads[1]);
  if (!ps) [[unlikely]]
    return Capture(device_va, call);
  ClearPending(device, device_va);
  DrawCapture *const capture = g_capture_pool.TakeBig();  // ssasr-nx (batch 5 N23): its narrow buffer kept
  capture->narrow_vs = vs->entry;  // blur-nx (2026-11-13, #13's fix): checked on the render thread (NarrowCheckLocked)
  capture->narrow_ps = ps->entry;
  u8 *out = capture->narrow.get();
  if (!out) [[unlikely]]
    out = NewNarrow(*capture);
  if (how & kNarrowPoison) [[unlikely]]
    PoisonNarrow(out);
  // blur-nx (2026-11-13, #54): the device's never-read ranges left out too (the delta chain's narrow map, which
  // banjo_renut_snapshot_deltas_verify checks: the dirty masks, ring pointers and call tables before the fetch
  // constants, the private words 10880-11775); banjo_renut_deferred_narrow_groups: #53's groups, else the prefixes.
  std::memcpy(out + kDeltaUnreadEnd, bytes + kDeltaUnreadEnd, kDeltaVertexF - kDeltaUnreadEnd);
  size_t constants = vs->group_bytes + ps->group_bytes;
  if (how & kNarrowGroups) [[likely]] {
    CopyGroups(out + kDeltaVertexF, bytes + kDeltaVertexF, vs->groups);
    CopyGroups(out + kDeltaPixelF, bytes + kDeltaPixelF, ps->groups);
  } else {
    constants = CopyPrefixes(out, bytes, *vs, *ps);
  }
  std::memcpy(out + kDeltaTailBegin, bytes + kDeltaTailBegin, kDeltaPrivateUnreadBegin - kDeltaTailBegin);
  std::memcpy(out + kDeltaPrivateUnreadEnd, bytes + kDeltaPrivateUnreadEnd,
              d3d::kDeviceSnapshotSize - kDeltaPrivateUnreadEnd);
  capture->narrowed = true;
  capture->snapshot = SnapshotKind::Whole;
  if (hot.stack_fast) [[likely]]  // (as a draw of the chain: CaptureDelta)
    StackHeadersFast(bytes, capture);
  else
    CaptureStackHeaders(bytes, capture->stack_headers);  // blur-nx (2026-11-10, port 76; its key 215)
  if (DeltasVerifyOn()) [[unlikely]]  // M7: off, never assigned this run
    capture->verify.clear();
  capture->call = call;
  capture->call.up_vertices = nullptr;
  capture->call.up_indices = nullptr;
  if (!deltas || g_delta.kick_notes) [[unlikely]]  // (port 1631: latched at the chain's rebase, as CaptureDelta looks)
    SasrtNoteKickStreams(bytes);  // sasrt-nx (2026-12-02, sasrt_renut_kick_stream_copies; nothing when off)
  if (deltas) {  // (the caller holds g_delta.mutex then)
    ++g_delta.narrowed;
    g_delta.narrowed_bytes += kImageAlways + constants;
    g_delta.narrowed_prefix_bytes += d3d::kDeviceSnapshotSize - size_t(512 - vs->count - ps->count) * 16;  // #13's alone
  }
  return capture;
}

// QueueDeferredDraw's chain draw (banjo_renut_deferred_chain, off by default; port 1418: a function of its own). False: not a
// draw for the chain (another device's delta waits): the whole capture instead.
// (Port 1635: no draw waits in the image ring while the chain's key is on: BeginsUsual.)
[[gnu::cold, gnu::noinline]] bool QueueDeferredChain(u32 device_va, const DrawCall &call, const DeferredDraw &draw) {
  std::unique_lock<ChainMutex> chain(g_delta.mutex);
  if (g_delta.deferred_device && g_delta.deferred_device != device_va) {
    ++g_delta.cross;  // blur-nx (2026-11-13, #51): the whole capture
    return false;
  }
  {
    std::lock_guard lock(g_deferred_mutex);
    DeferredDraw old;
    if (g_deferred.Take(device_va, old)) {
      // One not flushed (FlushDeferredVertices queued it before, so none is expected): dropped as the original
      // replaced it; its delta never reaches the render thread, so the chain rebases.
      old.capture->staged = false;  // ssasr-nx (the thread batch T1): never finished, never queued
      g_capture_pool.Give(old.capture);
      ForgetChainDevice();
    }
  }
  g_capture_big_next = true;  // ssasr-nx (batch 5 N23): under the chain's lock, read by CaptureDelta
  g_capture_full_check = true;  // pgr4-nx (A/B 543): every read chunk compared
  DrawCapture *capture = CaptureDelta(device_va, call);
  g_capture_big_next = false;
  g_capture_full_check = false;
  if (!capture)
    return true;
  DeferredDraw now = draw;
  now.capture = capture;
  std::lock_guard lock(g_deferred_mutex);
  DeferredDraw none;  // (taken out above)
  g_deferred.Put(device_va, now, none);
  g_delta.deferred_device = device_va;  // blur-nx (2026-11-13, #51): cleared when FlushDeferredVertices queues it
  return true;
}

// renut-ultimate (2026-12-18, A/B 749): QueueDraw's inline first looks of the two hooks' fast paths, for the other hooks (port
// 1418: one text for them).
[[gnu::always_inline]] inline const DrawHot &HookFirstLooks(u32 device_va) {
  const DrawHot &hot = DrawHotNow();
  if (!(g_host_round.inline_rc && hot.inline_ok && VerticesWaitingNone(device_va)))
    FlushDeferredVertices(device_va);
  if (!(g_host_round.inline_rc && g_delta.ready_inline.load(std::memory_order_relaxed) && CallbacksWaitingNone()))
    RunReadyCallbacks();
  return hot;
}

// Port 1591 (memory round 3, 2026-12-27; renut_draw_lookups_ahead, A/B 646): ShaderReadsOf goes from each shader's address to the registry's
// byte for it, then to the record's entry, the vertex shader first and then the pixel shader: up to four trips to memory one after
// the other (console, Katamari's hub: 19 of the drawing thread's 4,700 samples, ~8 us a frame for 40 such draws), and QueueWaitingDraw to
// the table of binds. All five lines are asked for here at once, at the start of the hook. Only addresses are worked out: a word
// that is no shader's address asks for some other line.
static void AskDeferredDraw(u32 device_va) {
  if (!(native::g_setter_hot.round4 & native::kRound4AskDraw))
    return;
  const u8 *const bytes = GuestPtr<const u8>(device_va);
  if (!bytes) [[unlikely]]
    return;
  for (const u32 offset : {d3d::kDeviceOffsetVertexShader, d3d::kDeviceOffsetPixelShader}) {
    u32 word;
    std::memcpy(&word, bytes + offset, 4);
    const u32 va = __builtin_bswap32(word);
    if (!va || AskShaderRecord(va))  // (port 1640: one line then, which has the entry and the last bind)
      continue;
    __builtin_prefetch(GuestPtr<const u8>(va) + offsetof(ShaderRecord, entry));
    if (offset == d3d::kDeviceOffsetVertexShader)
      AskLastBinding(va);
    records::Ask(va);
  }
}

// Port 1635 (host code round 2, 2026-12-27): a Begin*Vertices draw into the image ring, in one function: QueueDeferredDraw's, CaptureDeferred's and
// ClearPending's steps for the switches' usual values (BeginsUsual), its shaders' registers from the kept ones, the whole lines copied in
// place (three calls of memcpy before), and the call written where it stays ('write'). Under the chain's lock from the looks at the ring
// on; the draw then waits in its record (WaitingImage). False: nothing of the draw is done, the general way takes it from the start.
// Port 1636: 'kLooked': QueueBeginUsual has looked at the switches, the size and the device's slot (nothing waits there).
//   What the general way does that is not here: nothing waits for this device behind the looks (so no draw is replaced; were one put in
// the map meanwhile, both are queued, this one first); the ring's bytes are written before the shaders are known to have entries: they are
// free until the record is told of.
// Port 1639 (host code round 2, 2026-12-27): with 'own' each whole line of the image is made this core's own four lines before it is written, without
// being read from memory: every byte of it is written here (some 41 lines an image; the render thread's core had them last).
template <u32 kFrom, u32 kTo>
[[gnu::always_inline]] inline void CopyLines(u8 *out, const u8 *bytes, bool own) {
  constexpr u32 kTail = (kTo - kFrom) % kDeltaUnitBytes;
  static_assert(kFrom % kDeltaUnitBytes == 0 && kFrom < kTo - kTail);
  const u8 *from = bytes + kFrom;
  u8 *to = out + kFrom;
  static_assert(kDeltaUnitBytes == ImageStream::kLine);
  u8 *const last = out + (kTo - kTail), *ahead = own ? to : last;  // (always in front of 'to')
  for (u32 k = 0; k < 4 && ahead != last; ++k, ahead += kDeltaUnitBytes)
    ImageStream::OwnLine(ahead);
  for (const u8 *const end = bytes + (kTo - kTail); from != end; from += kDeltaUnitBytes, to += kDeltaUnitBytes) {
    if (ahead != last) {
      ImageStream::OwnLine(ahead);
      ahead += kDeltaUnitBytes;
    }
    std::memcpy(to, from, kDeltaUnitBytes);
#if defined(__GNUC__) || defined(__clang__)
    asm("" : "+r"(from), "+r"(to));  // (else the loop is made a call of memcpy again)
#endif
  }
  if constexpr (kTail != 0)
    std::memcpy(to, from, kTail);
}
// Port 1874 (host code round, 2026-12-28; renut_direct_image_lines): the three pieces of an image in one loop, with the lines to come asked for, four ahead over
// the pieces' ends: the device's for reading, the image's for writing. With no render thread nothing makes them ready any more (port 1870), and the copy
// took some 40 cycles a line on the console (half of QueueBeginUsual's samples in Katamari's hub), one miss after the other, the first lines of each
// piece most of all; the store that lets the lock go then waited for what was still to be written. Behind the last piece the vertex shader's first registers.
[[gnu::noinline]] static void CopyImageAsked(u8 *out, const u8 *bytes) {
  constexpr size_t kLine = kDeltaUnitBytes, kEnd = d3d::kDeviceSnapshotSize & ~(kDeltaUnitBytes - 1);
  static_assert((kDeltaUnreadEnd | kDeltaVertexF | kDeltaTailBegin | kDeltaPrivateUnreadBegin | kDeltaPrivateUnreadEnd) % kDeltaUnitBytes == 0);
  const auto ask = [&](size_t at) {
    __builtin_prefetch(bytes + at);
    __builtin_prefetch(out + at, 1);
  };
  const auto piece = [&]<size_t kFrom, size_t kTo, size_t kNext>() {
    static_assert(kFrom + 4 * kLine < kTo);
    for (size_t at = kFrom, ahead = kFrom + 4 * kLine; at != kTo; at += kLine, ahead += kLine) {
      if (ahead == kTo)
        ahead = kNext;
#if defined(__GNUC__) || defined(__clang__)
      asm("" : "+r"(at), "+r"(ahead));  // (else a call of memcpy, as in CopyLines, and both places asked for)
#endif
      ask(ahead);
      std::memcpy(out + at, bytes + at, kLine);
    }
  };
  __builtin_prefetch(out, 1);  // (the head: WritePlainCall)
  for (size_t at = 0; at < 4 * kLine; at += kLine)
    ask(kDeltaUnreadEnd + at);
  piece.template operator()<kDeltaUnreadEnd, kDeltaVertexF, kDeltaTailBegin>();
  piece.template operator()<kDeltaTailBegin, kDeltaPrivateUnreadBegin, kDeltaPrivateUnreadEnd>();
  piece.template operator()<kDeltaPrivateUnreadEnd, kEnd, kDeltaVertexF>();
  if constexpr (kEnd != d3d::kDeviceSnapshotSize)
    std::memcpy(out + kEnd, bytes + kEnd, d3d::kDeviceSnapshotSize - kEnd);
}
template <bool kLooked, typename Write>
[[gnu::always_inline]] inline bool BeginImage(u32 device_va, u32 vertex_bytes, u32 index_bytes, Write &&write) {
  if (!kLooked && (!g_host_round.begins_usual || !device_va || uint64_t(vertex_bytes) + index_bytes > kImageUpMost)) [[unlikely]]
    return false;
  const u32 slot = VerticesWaitingSlot(device_va);
  if ((!kLooked && !VerticesWaitingNoneIn(slot)) || LoadWord(g_draw_hot.note_last) != device_va || LoadWord(g_callback_line.waiting) != 0) [[unlikely]]
    UsualLooksOther(device_va);
  auto *const device = GuestPtr<d3d::Device>(device_va);
  const u8 *const bytes = reinterpret_cast<const u8 *>(device);
  const u32 vs_va = ShaderWord(bytes, d3d::kDeviceOffsetVertexShader), ps_va = ShaderWord(bytes, d3d::kDeviceOffsetPixelShader);
  (void)AskShaderRecord(vs_va);  // (read behind the copies below)
  (void)AskShaderRecord(ps_va);
  DeltaChain &c = g_delta;
  WaitingImage &waiting = g_waiting_image;
  const ChainMutex::FastHold lock(c.mutex);
  if (waiting.device.load(std::memory_order_acquire) != 0 || StackSurfaceBound(bytes)) [[unlikely]]
    return false;
  u8 *const out = g_image_stream.Begin();
  if (!out) [[unlikely]]
    return false;
  // (blur-nx #54: without the ranges no draw reads: CaptureDeferred)
  const bool own = g_image_stream.OwnsLines();  // port 1639
  if (g_image_stream.AsksLines()) [[likely]] {  // port 1874
    CopyImageAsked(out, bytes);
  } else {
    CopyLines<kDeltaUnreadEnd, kDeltaVertexF>(out, bytes, own);
    CopyLines<kDeltaTailBegin, kDeltaPrivateUnreadBegin>(out, bytes, own);
    CopyLines<kDeltaPrivateUnreadEnd, d3d::kDeviceSnapshotSize>(out, bytes, own);
  }
  const ShaderCacheEntry *const vs = ShaderEntryOf(vs_va, RecordKind::VertexShader), *const ps = ShaderEntryOf(ps_va, RecordKind::PixelShader);
  if (vs == kEntryUnknown || ps == kEntryUnknown) [[unlikely]]
    return false;
  // ClearPending's steps, which has their story.
  if (device == c.device.load(std::memory_order_relaxed)) {
    c.vs |= d3d::PendingVertexGroups(device);
    c.ps |= d3d::PendingPixelGroups(device);
  }
  if (!c.skip_guard.load(std::memory_order_relaxed)) [[unlikely]]  // (the guard has retired: nothing to fold)
    g_layout_guard.Fold(device, d3d::PendingVertexGroups(device), d3d::PendingPixelGroups(device));
  uint64_t tags = 0, by_marks = 0;
  if (const uint64_t states = d3d::PendingMask(device, 2), fetch = d3d::PendingMask(device, 3), misc = d3d::PendingMask(device, 4);
      states | fetch | misc)
    tags = native::TagChunks(states, fetch, misc, true);
  const native::SetterHot &sh = native::g_setter_hot;
  // Port 1638: what is marked from here on has changed since this image (JoinByMarks). Port 1891: also before the frame's first plain draw, which
  // takes the whole device and all marks (TakeDeltaMarks): it does not matter to it which of the two words they are in.
  if (LoadWord(c.joins) != 0 && sh.dev_va == device_va) [[likely]] {
    native::TouchSlot &slot_marks = native::g_touch[sh.dev_slot];
    slot_marks.before |= slot_marks.chunks | tags;
    slot_marks.chunks = 0;
    by_marks = LoadWord(c.usual_va) == device_va ? kByMarks : kByMarks | kEarlyImage;
  } else if (tags) {
    native::g_touch[device_va == sh.dev_va ? sh.dev_slot : native::TouchSlotOf(device_va)].chunks |= tags;
  }
  native::ClearDeviceMasks(device);
  // (each stage's words before the other's are looked up: both may want one place)
  const auto constants = [&](const ShaderCacheEntry *entry, u32 from) {
    const KeptReads &reads = KeptReadsOf(entry);
    if (g_image_stream.marked) [[unlikely]]  // (renut_draw_stream_verify)
      CheckKeptReads(reads);
    const uint64_t groups = reads.groups;
    waiting.constants += reads.group_bytes / kDeltaUnitBytes;
    waiting.registers += reads.count;
    CopyGroups(out + from, bytes + from, groups, own);
    return groups;
  };
  const uint64_t vs_groups = constants(vs, kDeltaVertexF), ps_groups = constants(ps, kDeltaPixelF);
  // The head, where the image has nothing; its last words at the flush (QueueWaitingImage).
  ImageDraw *const image = reinterpret_cast<ImageDraw *>(out);
  write(image->call);
  image->vs = vs;
  image->ps = ps;
  image->vs_groups = vs_groups;
  image->ps_groups = ps_groups;
  image->hash = by_marks;
  image->up_bytes = vertex_bytes;
  image->number = index_bytes;
  if constexpr (!kLooked)
    ++g_images_told.asked;
  g_vertices_waiting[slot].image.store(1, std::memory_order_relaxed);  // (before the device: whoever takes the draw then stores the 0 last)
  waiting.device.store(device_va, std::memory_order_release);
  return true;
}

[[gnu::noinline]] static void QueueDeferredOther(u32 device_va, const DrawCall &call, const u8 *scratch, u32 bytes, const u8 *index_scratch,
                                                 u32 index_bytes) {
  AskDeferredDraw(device_va);  // port 1591
  NoteDrawer(device_va);  // blur-nx (2026-11-13, M-31's census)
  const DrawHot &hot = HookFirstLooks(device_va);
  const bool deltas = DeltasOn();
  DeferredDraw draw{nullptr, scratch, bytes, index_scratch, index_bytes};
  // banjo-nx (2026-10-20, from futari-nx, banjo_renut_deferred_chain): a Begin*Vertices draw of the chain too. Made under
  // the chain's lock and queued by FlushDeferredVertices under it as well, before any other draw of the device is made
  // (every hook flushes its device's deferred draw first), so the render thread still applies the chain in order. A
  // recorded op made meanwhile (NewOp: ForgetSnapshotDeltas) only makes the next capture a whole one, queued after this
  // draw. A draw that will not be queued (no scratch) stays a whole capture outside the chain.
  // blur-nx (2026-11-13, #51): not while another device's delta waits (then a whole capture below, outside the chain).
  // pgr4-nx (2026-12-09, the 20 ms goal; A/B 543): with banjo_renut_deferred_chain on, A/B 543's off half makes the whole
  // capture below as before (decided here, where the draw is captured; FlushDeferredVertices takes the chain's lock for
  // either kind while the key is on, so both kinds are queued in order).
  if (deltas && DeferredChainOn() && scratch && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 543) [[unlikely]] {
    if (QueueDeferredChain(device_va, call, draw))
      return;
  }
  if (deltas) [[likely]] {
    // banjo-nx (from sa2-nx) (banjo_renut_snapshot_deltas): a whole capture (queued later than made: outside the chain), whose dirty
    // constant groups ClearPending hands to the chain's next delta.
    const ChainMutex::Hold chain(g_delta.mutex);
    draw.capture = CaptureDeferred(device_va, call, true, hot);  // blur-nx (2026-11-13, #13): Capture() unless narrowed
    ++g_delta.whole;
  } else {
    draw.capture = CaptureDeferred(device_va, call, false, hot);
  }
  if (!draw.capture)
    return;
  if (!scratch) {
    g_capture_pool.Give(draw.capture);
    return;
  }
  const ChainMutex::Hold lock(g_deferred_mutex);
  DeferredDraw old;
  if (g_deferred.Put(device_va, draw, old)) [[unlikely]]  // one not flushed (the original replaced it the same way)
    g_capture_pool.Give(old.capture);
}
void QueueDeferredDraw(u32 device_va, const DrawCall &call, const u8 *scratch, u32 bytes, const u8 *index_scratch, u32 index_bytes) {
  if (!scratch || !BeginImage<false>(device_va, bytes, index_bytes, [&](DrawCall &to) {
        to = call;
        to.up_vertices = scratch;
        to.up_indices = index_scratch;
      })) [[unlikely]]
    QueueDeferredOther(device_va, call, scratch, bytes, index_scratch, index_bytes);
}
// Port 1636: from the hook's own way, for a device that has found the renderer ready, no declaration of the game's own and its scratch memory:
// so it stays until NoPlainDraws or PausePlainDraws (their change is stored first, then the word is; here the word first, then the look at the
// change: one of the two sees the other's), or until the switches are others (RefreshDrawHot).
[[gnu::noinline]] void KeepBeginWay(u32 device_va, u32 scratch, u32 scratch_bytes) {
  WaitingImage &waiting = g_waiting_image;
  const uint64_t way = uint64_t(scratch) << 32 | device_va;
  if (LoadWord(waiting.way) == way || !g_host_round.begins_usual || !device_va || !scratch || banjo::renut_gpu::g_ab_off_plain == 1134 ||
      RecordsNow(GuestPtr<const u8>(device_va)))
    return;  // (kept already: a draw that may join the waiting one comes this way)
  waiting.scratch_bytes.store(std::min(scratch_bytes, kImageUpMost), std::memory_order_relaxed);  // (always the same)
  waiting.way.store(way, std::memory_order_release);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (g_no_plain_draws.load(std::memory_order_relaxed) || render_thread::UnseenDevice() == device_va || !g_host_round.begins_usual) [[unlikely]]
    waiting.way.store(0, std::memory_order_relaxed);
}

// (port 1638: apart, for a draw that does not join the one that waits: 'device' says kImageQueued already)
[[gnu::noinline]] static void PushTakenImage(u32 device_va) {
  WaitingImage &waiting = g_waiting_image;
  g_vertices_waiting[VerticesWaitingSlot(device_va)].image.store(0, std::memory_order_relaxed);
  ImageDraw &draw = *reinterpret_cast<ImageDraw *>(g_image_stream.Begun());
  if (const u32 joins = u32(draw.hash)) {
    g_immediate_joined.store(g_immediate_joined.load(std::memory_order_relaxed) + joins, std::memory_order_relaxed);
    g_joined_by_marks.store(g_joined_by_marks.load(std::memory_order_relaxed) + joins, std::memory_order_relaxed);
    if (draw.hash & kEarlyImage)  // port 1891
      g_joined_early.store(g_joined_early.load(std::memory_order_relaxed) + joins, std::memory_order_relaxed);
  }
  const u8 *const scratch = draw.call.up_vertices, *const index_scratch = draw.call.up_indices;
  const u32 bytes = draw.up_bytes, index_bytes = draw.number;
  u8 *const up = reinterpret_cast<u8 *>(&draw) + kImageUpAt;
  u32 used = 0;
  draw.call.up_vertices = draw.call.up_indices = nullptr;
  if (bytes) [[likely]] {
    std::memcpy(up, scratch, bytes);
    draw.call.up_vertices = up;
    used = bytes;
  }
  if (index_scratch && index_bytes) {
    const u32 at = (used + 63u) & ~63u;
    std::memcpy(up + at, index_scratch, index_bytes);
    draw.call.up_indices = up + at;
    std::memset(up + used, 0, at - used);  // (the bytes between: for the hash)
    used = at + index_bytes;
  }
  draw.up_bytes = used;
  const uint64_t end = draw.end = g_image_stream.EndOf(kImageUpAt + used);
  draw.number = ++waiting.number;
  waiting.bytes += uint64_t(bytes) + index_bytes;
  if (g_image_stream.marked) [[unlikely]] {
    draw.end = end | kHashed;
    draw.hash = ImageHash(draw);
  }
  g_image_stream.Commit(end);
  void *const item = reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(&draw) | kImageTag);
  render_thread::QueuePrefetchedPlain(item, &draw, &RunCaptureItem, item, render_thread::kNarrowedImageBytes);
  waiting.device.store(0, std::memory_order_release);
}
// Port 1631: a waiting image's vertices and indices into its record, and the record queued. Whoever made its device kImageQueued has it, and the
// ring's end, to itself until the 0 behind the push, so that images are pushed in the ring's order.
// Port 1635: the draw that waits (WaitingImage) if it is this device's. The change is an exchange without an order of its own and a fence for
// the loads behind it: with an acquiring one it would have waited for all the stores of the image itself (see WaitingImage).
[[gnu::noinline]] static void QueueWaitingImage(u32 device_va) {
  if (g_vertices_waiting[VerticesWaitingSlot(device_va)].image.load(std::memory_order_relaxed) == kWaitsHeld) [[likely]]
    return QueueBegun(device_va);  // tabletennis-nx (2026-12-29)
  WaitingImage &waiting = g_waiting_image;
  u32 now = waiting.device.load(std::memory_order_relaxed);
  if (now != device_va || !device_va || !waiting.device.compare_exchange_strong(now, kImageQueued, std::memory_order_relaxed)) [[unlikely]]
    return;  // (none, another device's of the same slot, or another thread queues it)
  std::atomic_thread_fence(std::memory_order_acquire);
  PushTakenImage(device_va);
}

// Port 1760 (svr2007-nx, seaman-271, 2026-12-27; immediate_run_rule.h): the waiting draw of the image ring grows by this one. The
// record is still ours (taken and committed only by the next hook that flushes, which every hook but this one
// does first), so its image is what the state is compared with: no copy of the device is kept for it. A draw in a pooled capture
// (surface headers of the guest's stack, the ring off or full) takes no other: what those point to is not in the device.
constexpr ImmediateStateLayout kImmediateLayout{kDeltaUnreadEnd,          kDeltaVertexF,          kDeltaPixelF,           kDeltaTailBegin,
                                                kDeltaPrivateUnreadBegin, kDeltaPrivateUnreadEnd, d3d::kDeviceSnapshotSize};
u32 JoinImmediateRun(u32 device_va, const DrawCall &call, u32 bytes, u32 scratch_bytes) {
  // (None waits: the first draw after any other call. That is all this costs a game that makes no such runs.)
  if (!VerticesWaitInImage(device_va)) [[likely]]
    return 0;
  if (g_vertices_waiting[VerticesWaitingSlot(device_va)].image.load(std::memory_order_relaxed) == kWaitsHeld)
    return 0;  // tabletennis-nx (2026-12-29): no image to compare with (JoinBegun is that way's); the caller's next step queues it
  static std::atomic<int8_t> latch{0};
  if (!::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(renut_merge_immediate_draws)); }) ||
      banjo::renut_gpu::g_ab_off_plain == 1210)
    return 0;
  if (!RunListVertices(call.primitive) || call.indexed || call.tessellation)
    return 0;
  // Before the look, as before a capture: a callback of the game may call Direct3D, whose hook then queues the draw that waits.
  if (!(g_host_round.inline_rc && g_delta.ready_inline.load(std::memory_order_relaxed) && CallbacksWaitingNone()))
    RunReadyCallbacks();
  const u8 *const device = GuestPtr<const u8>(device_va);
  if (!device)
    return 0;
  const auto shader = [device](u32 offset, RecordKind kind, bool &none) -> const ShaderRecord * {
    u32 word;
    std::memcpy(&word, device + offset, 4);
    none = word == 0;
    return none ? nullptr : ShaderRecordAt(__builtin_bswap32(word), kind);
  };
  bool no_vs, no_ps;
  const ShaderRecord *const vs = shader(d3d::kDeviceOffsetVertexShader, RecordKind::VertexShader, no_vs);
  const ShaderRecord *const ps = shader(d3d::kDeviceOffsetPixelShader, RecordKind::PixelShader, no_ps);
  if (!vs || (!ps && !no_ps) || __atomic_load_n(&vs->draw_summary.reads_vertex_id, __ATOMIC_RELAXED) != 0)
    return 0;
  // Port 1635: the draw is this thread's while its device says kImageQueued, as for the flush.
  WaitingImage &waiting = g_waiting_image;
  u32 now = device_va;
  if (!waiting.device.compare_exchange_strong(now, kImageQueued, std::memory_order_relaxed))
    return 0;
  std::atomic_thread_fence(std::memory_order_acquire);
  ImageDraw &draw = *reinterpret_cast<ImageDraw *>(g_image_stream.Begun());
  u32 at = 0;
  if (!draw.call.up_indices && !draw.call.indexed && !draw.call.tessellation && draw.vs == vs->entry && draw.ps == (ps ? ps->entry : nullptr))
    at = ImmediateRunAt({draw.call.primitive, draw.call.count, draw.call.up_stride, draw.call.own_declaration}, draw.up_bytes,
                        {call.primitive, call.count, call.up_stride, call.own_declaration}, std::min(kImageUpMost, scratch_bytes));
  if (at && !SameImmediateState(kImmediateLayout, reinterpret_cast<const u8 *>(&draw), device, draw.vs_groups, draw.ps_groups))
    at = 0;
  if (at) {
    draw.up_bytes += bytes;
    draw.call.count += call.count;
    draw.call.up_vertex_count = draw.call.count;
    g_immediate_joined.store(g_immediate_joined.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }
  waiting.device.store(device_va, std::memory_order_release);  // (it waits again)
  return at;
}

// Port 1638 (host code round 2, 2026-12-27): JoinImmediateRun's answer for a device whose draws go the usual way and whose image was made there
// (kByMarks): the state is what the image has unless something was marked since. It compared the image with the device each time, 2.6 KB
// of either, some 80 cache lines, behind the general way of the hook. Now the hook's kept way asks: the marks since the image, the dirty tags
// and constant groups the game's inline code leaves, the chunks known to change unmarked (DeltaChain::always), and compares those chunks
// and groups only. It is what every other draw trusts to find its delta (MarkedDelta<true>), and as there the whole is compared now and
// then: the draws that come to every 64th image, all of them with renut_draw_stream_verify; a difference takes the way back for the run.
//   0: not to be told here (nothing is done: the general way asks); kJoinsNot: another state, and the draw that waited is
// queued; else where the draw's vertices go behind the waiting ones, which it has joined.
constexpr u32 kJoinsNot = ~0u;
[[gnu::cold, gnu::noinline]] static bool JoinIsWhole(const ImageDraw &draw, const u8 *bytes) {
  g_joins_checked.store(g_joins_checked.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  if (SameImmediateState(kImmediateLayout, reinterpret_cast<const u8 *>(&draw), bytes, draw.vs_groups, draw.ps_groups)) [[likely]]
    return true;
  g_join_marks_failed.store(true, std::memory_order_relaxed);
  g_delta.joins.store(0, std::memory_order_relaxed);
  RGPU_WARN("[renut] renut_join_by_marks: the device changed with no mark between two Begin*Vertices draws: they are compared whole from now on");
  return false;
}
// (the vertex shader is the waiting image's: its word lies in a chunk that has not changed)
// Port 1842 (host code round 2, 2026-12-27): ShaderWord's answer is the address already; swapped once more it was no shader's, and no draw joined.
[[gnu::noinline]] static bool FirstJoin(const ImageDraw &draw, const u8 *bytes) {
  const ShaderRecord *const vs = ShaderRecordAt(ShaderWord(bytes, d3d::kDeviceOffsetVertexShader), RecordKind::VertexShader);
  return vs && vs->entry == draw.vs && __atomic_load_n(&vs->draw_summary.reads_vertex_id, __ATOMIC_RELAXED) == 0;
}
// The dirty groups (bit 63 - group) that the image holds (bit group) are as it has them.
[[gnu::always_inline]] inline bool SameDirtyGroups(uint64_t dirty, uint64_t held, const u8 *image, const u8 *bytes) {
  while (dirty) {
    const u32 group = u32(std::countl_zero(dirty));
    dirty &= ~((uint64_t(1) << 63) >> group);
    if ((held >> group & 1) && banjo::renut_gpu::Line64Differs(bytes + group * kDeltaUnitBytes, image + group * kDeltaUnitBytes, true))
      return false;
  }
  return true;
}
[[gnu::cold, gnu::noinline]] static u32 JoinRefused(JoinRefusal why) {  // port 1891: counted for the 10 s report
  g_joins_refused[why].store(g_joins_refused[why].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  return 0;
}
// Port 1891 (2026-12-28; A/B 1295): the marks hold without the chain's usual way, which a frame's first plain draw brings back: what they are
// trusted for is that every change since the image is marked, tagged, dirty or always compared, and that does not end at the Swap. In
// Katamari's levels and menus none of these draws was ever told here (in the hub all are); the 10 s report says why one is not.
//   The device's own declaration (own_word: SetFVF writes it with no mark, port 601): its chunks and the declaration's word are compared here,
// and nothing is noted for the plain draws, which would each compare them from then on.
//   A callback that waits: run where it is ready, as JoinImmediateRun did; one that calls Direct3D has queued the waiting draw, which is looked at
// behind it.
[[gnu::noinline]] static u32 JoinByMarks(u32 device_va, const u8 *bytes, u32 primitive, u32 count, u32 stride, u32 vertex_bytes) {
  const DeltaChain &c = g_delta;
  WaitingImage &waiting = g_waiting_image;
  if (LoadWord(g_callback_line.waiting) != 0) [[unlikely]] {
    if (!(LoadWord(c.joins) & kJoinKept))
      return JoinRefused(kJoinCallbacks);
    RunReadyCallbacks();
  }
  const u8 joins = LoadWord(c.joins);
  if (!joins || native::g_setter_hot.dev_va != device_va) [[unlikely]]
    return JoinRefused(kJoinNoMarks);
  if (!VerticesWaitInImageAlone(VerticesWaitingSlot(device_va))) [[unlikely]]
    return JoinRefused(kJoinOtherWait);
  u32 declaration;
  std::memcpy(&declaration, bytes + d3d::kDeviceOffsetVertexDeclaration, 4);
  uint64_t always = c.always;
  if (declaration == c.own_word) [[unlikely]] {
    if (!(joins & kJoinKept))
      return JoinRefused(kJoinOwnDeclaration);
    always |= kOwnDeclarationBits;
  }
  u32 now = device_va;  // (the draw is this thread's while its device says kImageQueued, as for the flush)
  if (!waiting.device.compare_exchange_strong(now, kImageQueued, std::memory_order_relaxed)) [[unlikely]]
    return 0;
  std::atomic_thread_fence(std::memory_order_acquire);
  ImageDraw &draw = *reinterpret_cast<ImageDraw *>(g_image_stream.Begun());
  if (!(draw.hash & kByMarks)) [[unlikely]] {
    waiting.device.store(device_va, std::memory_order_release);
    return JoinRefused(kJoinImageUnmarked);
  }
  const u8 *const image = reinterpret_cast<const u8 *>(&draw);
  const auto *const device = reinterpret_cast<const d3d::Device *>(bytes);
  u32 at = 0;
  if (!draw.call.up_indices && !draw.call.indexed && !draw.call.tessellation)
    at = ImmediateRunAt({draw.call.primitive, draw.call.count, draw.call.up_stride, draw.call.own_declaration}, draw.up_bytes,
                        {primitive, count, stride, 0}, LoadWord(waiting.scratch_bytes));
  const uint64_t named = ((native::g_touch[native::g_setter_hot.dev_slot].chunks |
                           native::TagChunks(d3d::PendingMask(device, 2), d3d::PendingMask(device, 3), d3d::PendingMask(device, 4), true)) &
                          kReadTouchBits) |
                         always;
  if (!at || (named && DifferingChunks(named, bytes, image, true)) ||
      !SameDirtyGroups(d3d::PendingVertexGroups(device), draw.vs_groups, image + kDeltaVertexF, bytes + kDeltaVertexF) ||
      !SameDirtyGroups(d3d::PendingPixelGroups(device), draw.ps_groups, image + kDeltaPixelF, bytes + kDeltaPixelF) ||
      (!u32(draw.hash) && !FirstJoin(draw, bytes)) ||
      ((g_image_stream.marked || waiting.number % 64 == 0) && !JoinIsWhole(draw, bytes))) {
    PushTakenImage(device_va);
    return kJoinsNot;
  }
  draw.up_bytes += vertex_bytes;
  draw.call.count += count;
  draw.call.up_vertex_count = draw.call.count;
  ++draw.hash;  // (fewer than there are vertices in a run: kRunMostVertices)
  waiting.device.store(device_va, std::memory_order_release);  // (it waits again)
  return at;
}
// tabletennis-nx (2026-12-29, tt_begin_held): JoinByMarks for a draw that waits in the draw stream: where this one's vertices go behind its own, or 0.
// Its record has taken the marks, so what is marked now has changed since. A chunk that the record has is compared with the record; one that it does
// not have was as the draw before left it, which nothing here knows: no join (a draw each, the same picture). So too for the constant groups, but for
// those that the shaders do not read: they stay marked for the next record. No look at the whole now and then: what is trusted here is what the
// next record would be made of (TakeNamed), and the sparse check looks after that (CheckUnmarkedStream).
[[gnu::cold, gnu::noinline]] static bool GroupsUnread(const u8 *bytes, uint64_t vs, uint64_t ps) {  // (masks as TakeNamed's: bit 63 - group)
  const ShaderCacheEntry *const v = ShaderEntryOf(ShaderWord(bytes, d3d::kDeviceOffsetVertexShader), RecordKind::VertexShader);
  const ShaderCacheEntry *const p = ShaderEntryOf(ShaderWord(bytes, d3d::kDeviceOffsetPixelShader), RecordKind::PixelShader);
  if (v == kEntryUnknown || p == kEntryUnknown)
    return false;
  for (; vs; vs &= vs - 1)
    if (KeptReadsOf(v).groups >> (63 - std::countr_zero(vs)) & 1)
      return false;
  for (; ps; ps &= ps - 1)
    if (KeptReadsOf(p).groups >> (63 - std::countr_zero(ps)) & 1)
      return false;
  return true;
}
// Those of 'dirty' that the record does not have as they are now.
[[gnu::always_inline]] inline uint64_t GroupsOther(uint64_t dirty, uint64_t has, const u8 *record, const u8 *now) {
  uint64_t other = dirty & ~has;
  for (uint64_t m = dirty & has; m; m &= m - 1) {
    const uint64_t bit = m & (0 - m);
    if (banjo::renut_gpu::Line64Differs(now + size_t(63 - std::countr_zero(m)) * kDeltaUnitBytes, record + held_record::GroupAt(has, bit), true))
      other |= bit;
  }
  return other;
}
[[gnu::cold, gnu::noinline]] static void CheckBegunJoin(const StreamDraw &draw, const u8 *bytes) {  // (tt_begin_held_verify)
  g_direct_checked.fetch_add(1, std::memory_order_relaxed);
  const ShaderCacheEntry *const v = ShaderEntryOf(ShaderWord(bytes, d3d::kDeviceOffsetVertexShader), RecordKind::VertexShader);
  const ShaderCacheEntry *const p = ShaderEntryOf(ShaderWord(bytes, d3d::kDeviceOffsetPixelShader), RecordKind::PixelShader);
  const uint64_t vs_groups = v != kEntryUnknown ? KeptReadsOf(v).groups : ~uint64_t(0), ps_groups = p != kEntryUnknown ? KeptReadsOf(p).groups : ~uint64_t(0);
  if (SameImmediateState(kImmediateLayout, HeldDeviceOf(draw.number), bytes, vs_groups, ps_groups))
    return;
  if (g_direct_differ.fetch_add(1, std::memory_order_relaxed) < 16)
    RGPU_WARN("[renut] tt_begin_held_verify: DIFFERENCE: a Begin*Vertices draw joined one of another state");
}
[[gnu::noinline]] static u32 JoinBegun(DeltaChain &c, const u8 *bytes, u32 primitive, u32 count, u32 stride) {
  StreamDraw &draw = BegunDraw();
  const u32 has = draw.call.count * draw.call.up_stride;
  const u32 at = !LoadWord(c.joins) ? 0
                                    : ImmediateRunAt({draw.call.primitive, draw.call.count, draw.call.up_stride, 0}, has, {primitive, count, stride, 0},
                                                     std::min(LoadWord(g_waiting_image.scratch_bytes), kStreamOwnMost));
  if (!at)
    return 0;
  u32 declaration;
  std::memcpy(&declaration, bytes + d3d::kDeviceOffsetVertexDeclaration, 4);
  if (declaration == c.own_word) [[unlikely]]  // (written with no mark: OwnDeclarationMet)
    return 0;
  const auto *const device = reinterpret_cast<const d3d::Device *>(bytes);
  const native::TouchSlot &marks = native::g_touch[native::g_setter_hot.dev_slot];
  const u8 *const body = reinterpret_cast<const u8 *>(&draw + 1), *const record = body + sizeof(Named);
  const Named &n = *reinterpret_cast<const Named *>(body);
  const uint64_t changed = ((marks.chunks | marks.before |
                             native::TagChunks(d3d::PendingMask(device, 2), d3d::PendingMask(device, 3), d3d::PendingMask(device, 4), true)) &
                            kReadTouchBits) |
                           c.always;
  if (changed & ~n.named)
    return 0;
  for (uint64_t m = changed; m; m &= m - 1) {
    const uint64_t bit = m & (0 - m);
    const u32 b = u32(std::countr_zero(m));
    const u8 *const now = bytes + TouchBitOffset(b), *const then = record + held_record::ChunkAt(n.named, bit);
    if (bit == kShortTouchBit ? std::memcmp(now, then, kShortTouchBytes) != 0 : banjo::renut_gpu::Line64Differs(now, then, true))
      return 0;
  }
  const u8 *const groups = record + held_record::ChunkBytes(n.named, kShortTouchBit, kShortTouchBytes);
  const uint64_t vs = GroupsOther(c.vs | d3d::PendingVertexGroups(device), n.vs, groups, bytes + kDeltaVertexF);
  const uint64_t ps = GroupsOther(c.ps | d3d::PendingPixelGroups(device), n.ps, groups + size_t(std::popcount(n.vs)) * kDeltaUnitBytes, bytes + kDeltaPixelF);
  if ((vs | ps) && !GroupsUnread(bytes, vs, ps))
    return 0;
  if (!draw.binding) {  // (the vertex shader is the waiting draw's: its word lies in a chunk that has not changed; as FirstJoin)
    const ShaderRecord *const shader = ShaderRecordAt(ShaderWord(bytes, d3d::kDeviceOffsetVertexShader), RecordKind::VertexShader);
    if (!shader || __atomic_load_n(&shader->draw_summary.reads_vertex_id, __ATOMIC_RELAXED) != 0)
      return 0;
  }
  if (draw.end & kHeldVerified) [[unlikely]]
    CheckBegunJoin(draw, bytes);
  draw.call.count += count;
  draw.call.up_vertex_count = draw.call.count;
  ++draw.binding;
  return at;
}
// The whole of such a Begin, with both locks taken once: the one that waits is joined or put into the list, and this one begun. The address of its
// vertices; 0: it goes the other way (the draw that waited may be queued then: the other way finds none).
[[gnu::noinline, gnu::hot]] static u32 QueueBeginHeld(u32 device_va, u32 primitive, u32 count, u32 stride, u32 vertex_bytes, u32 scratch) {
  DeltaChain &c = g_delta;
  WaitingImage &waiting = g_waiting_image;
  const render_thread::PushLook &look = render_thread::g_push_look;
  const u32 slot = VerticesWaitingSlot(device_va);
  if (!LoadWord(look.hold_both) || LoadWord(g_callback_line.waiting) != 0 || LoadWord(g_draw_hot.note_last) != device_va || vertex_bytes > kStreamOwnMost ||
      !(VerticesWaitingNoneIn(slot) || VerticesWaitBegunAlone(slot))) [[unlikely]]
    return 0;
  const direct::Key me = direct::ThisThreadKey();
  if (!c.mutex.door.TryBoth(me)) [[unlikely]]
    return 0;
  ChainMutex::BothHold lock(c.mutex);
  const native::SetterHot &sh = native::g_setter_hot;
  if (LoadWord(c.usual_va) != device_va || !HeldLooks(c) || sh.dev_va != device_va || !render_thread::HeldMayFollow(look)) [[unlikely]]
    return 0;
  u8 *const bytes = sh.dev_bytes;
  // The inline end: m_pRing = [device + kDeviceOffsetVerticesRingEnd].
  const auto ring_end = [bytes] { std::memcpy(bytes + d3d::kDeviceOffsetVerticesRingEnd, bytes + offsetof(d3d::Device, m_pRing), 4); };
  if (waiting.device.load(std::memory_order_acquire) != 0) {
    if (VerticesWaitBegunAlone(slot) && waiting.device.load(std::memory_order_relaxed) == device_va) [[likely]]
      if (const u32 at = JoinBegun(c, bytes, primitive, count, stride)) {
        ring_end();
        return scratch + at;
      }
    // (a full row has been run and the turn given back: the chain's lock is all that the record needs)
    const Begun before = PutBegun(slot, device_va, me);
    lock.turn_gone = before == Begun::kTurnGone;
    if (before != Begun::kPut && !(lock.turn_gone && LoadWord(c.usual_va) == device_va && HeldLooks(c))) [[unlikely]]
      return 0;
  }
  StreamDraw *const draw = lock.turn_gone ? HeldPlaceAlone(bytes) : HeldPlaceFor<true>(bytes);
  if (!draw) [[unlikely]]
    return 0;
  ring_end();
  WritePlainCall(draw->call, primitive, 0, count, 0, false);
  draw->call.up_vertices = GuestPtr<const u8>(scratch);
  draw->call.up_stride = stride;
  draw->call.up_vertex_count = count;
  draw->end = WriteHeldMarks(c, draw, bytes);
  draw->binding = 0;
  draw->number = c.stream_draws;
  if (BeginHeldVerifyOn()) [[unlikely]]
    KeepHeldDevice(draw, bytes);
  g_vertices_waiting[slot].image.store(kWaitsHeld, std::memory_order_relaxed);
  waiting.device.store(device_va, std::memory_order_relaxed);
  return scratch;
}
bool BeginHeldOn() {
  static std::atomic<int8_t> latch{0};
  return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(tt_begin_held)); });
}
// Port 1635: BeginVertices' draw from the hook's arguments (no declaration of the game's own): the call is written once, where it stays.
// Port 1636: the whole hook for a device whose way is kept; 0: not such a draw, and nothing done.
[[gnu::hot]] u32 QueueBeginUsual(u32 device_va, u32 primitive, u32 count, u32 stride) {
  const WaitingImage &waiting = g_waiting_image;
  const uint64_t way = LoadWord(waiting.way), bytes = uint64_t(count) * stride;
  if (u32(way) != device_va || !way || bytes - 1 >= LoadWord(waiting.scratch_bytes)) [[unlikely]]  // (none kept, or a size of 0 or past it)
    return 0;
  if (g_delta.holds && BeginHeldOn()) [[likely]] {  // tabletennis-nx (2026-12-29)
    if (const u32 at = !banjo::renut_gpu::TtAbOn(100401) ? 0 : QueueBeginHeld(device_va, primitive, count, stride, u32(bytes), u32(way >> 32))) [[likely]]
      return at;
    if (g_vertices_waiting[VerticesWaitingSlot(device_va)].image.load(std::memory_order_relaxed) == kWaitsHeld)
      QueueBegun(device_va);  // (an image comes behind it)
  }
  u8 *const device = GuestPtr<u8>(device_va);
  if (!VerticesWaitingNoneIn(VerticesWaitingSlot(device_va))) {  // (one waits: this one may join it)
    const u32 at = JoinByMarks(device_va, device, primitive, count, stride, u32(bytes));  // port 1638
    if (at - 1 < kJoinsNot - 1) {
      std::memcpy(device + d3d::kDeviceOffsetVerticesRingEnd, device + offsetof(d3d::Device, m_pRing), 4);
      return u32(way >> 32) + at;
    }
    if (!at || !VerticesWaitingNoneIn(VerticesWaitingSlot(device_va))) [[unlikely]]
      return 0;
  }
  // The inline end: m_pRing = [device + kDeviceOffsetVerticesRingEnd].
  std::memcpy(device + d3d::kDeviceOffsetVerticesRingEnd, device + offsetof(d3d::Device, m_pRing), 4);
  const u32 scratch = u32(way >> 32);
  const auto write = [&](DrawCall &call) {
    WritePlainCall(call, primitive, 0, count, 0, false);
    call.up_vertices = GuestPtr<const u8>(scratch);
    call.up_stride = stride;
    call.up_vertex_count = count;
  };
  if (!BeginImage<true>(device_va, u32(bytes), 0, write)) [[unlikely]] {
    DrawCall call;
    write(call);
    QueueDeferredOther(device_va, call, GuestPtr<const u8>(scratch), u32(bytes), nullptr, 0);
  }
  return scratch;
}

// FlushDeferredVertices' looks without the draw line (renut_draw_hot_line off, the hooks' fast paths off, or
// blur_renut_flush_fast_local off). True: none waits in the map.
[[gnu::cold, gnu::noinline]] bool NoneDeferred(u32 device_va) {
  FlushRecordedVertices(device_va);
  QueueWaitingImage(device_va);  // port 1635
  // banjo-nx (2026-10-20, from sa2-nx): none waiting, no lock. blur-nx (2026-11-17, blur_renut_flush_fast_local): none of
  // this device's (the find looks for nothing else).
  static std::atomic<int8_t> local_latch{0};  // port 459: latched without a guard
  const bool local = ::rex::LatchedFlag(local_latch, [&] { return bool(REXCVAR_GET(blur_renut_flush_fast_local)); });
  return HookFastPathsOn() && (local ? DeferredOf(device_va).load(std::memory_order_relaxed) == 0
                                     : g_deferred_count.load(std::memory_order_relaxed) == 0);
}

// The device's waiting draw that is a capture, with its vertices, queued. False: none waited.
bool QueueWaitingDraw(u32 device_va) {
  DeferredDraw deferred;
  {
    const ChainMutex::Hold lock(g_deferred_mutex);
    if (!g_deferred.Take(device_va, deferred))
      return false;
  }
  CopyIntoCapture(deferred.capture->vertices, deferred.scratch, deferred.bytes, kGrowDeferred, 8192, g_host_round.copy_ahead);
  if (deferred.index_scratch && deferred.index_bytes)
    CopyIntoCapture(deferred.capture->indices, deferred.index_scratch, deferred.index_bytes, kGrowDeferredIndices, 1024,
                    g_host_round.index_ahead);
  // blur-nx (2026-11-13, #52's census): the vertex bytes the flush copies (a scratch ring could leave them in place).
  // ssasr-nx (2026-11-27, batch 5 H38): a census: a load and a store (the A57 has no LSE: a fetch_add is an exclusive
  // pair); a lost count between two threads is a census's error.
  g_deferred_vertex_bytes.store(g_deferred_vertex_bytes.load(std::memory_order_relaxed) + deferred.bytes +
                                    deferred.index_bytes,
                                std::memory_order_relaxed);
  g_deferred_vertex_draws.store(g_deferred_vertex_draws.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  QueueCapture(deferred.capture);
  return true;
}
// banjo-nx (2026-10-20, from futari-nx, banjo_renut_deferred_chain): a chain draw is queued under the chain's lock
// (taken before the deferred map's, as QueueDeferredDraw takes them), so no draw of the chain is made or queued between.
[[gnu::cold, gnu::noinline]] void QueueWaitingChainDraw(u32 device_va) {
  std::unique_lock<ChainMutex> chain(g_delta.mutex);
  if (QueueWaitingDraw(device_va) && g_delta.deferred_device == device_va)
    g_delta.deferred_device = 0;  // blur-nx (2026-11-13, #51): its delta queued; the chain is free for any device
}

void FlushDeferredVertices(u32 device_va) {
  // ssasr-nx (2026-11-27, the host follow-up): relaxed loads (were acquire: an LDAR at every hook, ~20 % of QueueDraw's
  // console samples on its three): a count read as 0 skips, one read otherwise takes the locks below, which order the
  // map; acquire never made the count fresher.
  // Port 1418: this device's two counts, beside each other, with the switches from the draw's line (as QueueDraw looks).
  // (Not DrawHotNow: any thread's hooks come here; false until the first draw made the line.)
  if (g_draw_hot.inline_ok) [[likely]] {
    const WaitingVertices &waiting = g_vertices_waiting[VerticesWaitingSlot(device_va)];
    if (waiting.recorded.load(std::memory_order_relaxed)) [[unlikely]]
      FlushRecordedVertices(device_va);
    if (waiting.image.load(std::memory_order_relaxed)) [[likely]]  // port 1635
      QueueWaitingImage(device_va);
    if (waiting.deferred.load(std::memory_order_relaxed) == 0) [[likely]]
      return;
  } else if (NoneDeferred(device_va)) {
    return;
  }
  if (DeltasOn() && DeferredChainOn()) [[unlikely]]
    return QueueWaitingChainDraw(device_va);
  QueueWaitingDraw(device_va);
}

namespace {
// Port 1634 (host code round 2, 2026-12-27): a clear's and a resolve's arguments are values: held in a row, queued as one record of a small ring
// of their own (backend/draw_stream.h), never in pooled captures. About 30 of those a frame went through the pool (Katamari's hub: 19 resolves,
// 11 held clears): a take and a give-back each, with the pool's lock, and lines of a capture that no draw reads any more, for 150 bytes. Everything here is under g_held_clears_mutex: what is held, the ring's writer, and a record's push, so the ring's
// order is the pushes'. The same operations in the same order with the same values. tools/tests/held_resolves_test.py drives all of it.
struct ResolveArgs {
  // What a join of two strips changes.
  ClearRect rect{};
  i32 dest_x = 0, dest_y = 0;
  // What the strips of one resolve share, and those of its clears (SameSource compares it as one piece: no byte of it is ever left unset).
  u32 flags = 0;
  u32 dest_texture_va = 0, dest_level = 0, dest_slice = 0;
  u32 resolve_targets[kResolveTargetWords] = {};  // blur-nx (2026-11-13, M-35): the device words a resolve reads (draw.h)
  d3d::TextureFetchConstant dest_format{};        // (zero without one)
  u32 has_rect = 0, has_dest_format = 0;
  // What a clear's strips share besides (SameClear).
  float color[4] = {};  // (zero without one)
  u32 has_color = 0;
  float depth = 0.0f;
  u32 stencil = 0, unused = 0;
  ReadbackClaim readback_claim;  // port 1251: a resolve's (draw.h)
  float clear_viewport[4] = {};  // blur-nx (2026-11-13, #55): a clear's (draw.h)
  // Last: with none in use, which is nearly always, only its count is copied (CopyArgs).
  StackHeaderSet stack_headers;
};
constexpr size_t kArgsUsual = offsetof(ResolveArgs, stack_headers) + 8;  // (the count and what lies beside it)
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09, nfsmw_tapados): a depth resolve may be the scene's; a colour resolve that clears its depth after may be the road
// reflection's or a cube face's (the view the game asked about since the last one). The view and its view-projection as the resolve is
// queued, kept here; the resolve carries the place's number + 1 (0: none) where a clear has its viewport, which a resolve does not use, so
// a held or joined one and its clear alone bring it too.
struct ResolveView {
  float vp[16];
  int view;
};
constexpr u32 kResolveViews = 128;  // (a frame has fewer than ten)
constinit ResolveView g_resolve_views[kResolveViews]{};
constinit u32 g_resolve_view_next = 0;  // under g_held_clears_mutex
void KeepResolveView(ResolveArgs &args, u32 flags) {
  const int view = (flags & 7) == 4 ? 0 : (flags & 0x200) ? tapados::VistaDelBorrado() : -1;
  if (view < 0)
    return;
  const u32 place = g_resolve_view_next;
  ResolveView &v = g_resolve_views[place];
  if (!tapados::LeerVP(view, v.vp))
    return;
  v.view = view;
  g_resolve_view_next = (place + 1) % kResolveViews;
  args.clear_viewport[0] = std::bit_cast<float>(place + 1);
}
const ResolveView *ResolveViewOf(const ResolveArgs &args) {
  const u32 place = std::bit_cast<u32>(args.clear_viewport[0]);
  return place - 1 < kResolveViews ? &g_resolve_views[place - 1] : nullptr;
}
#endif
static_assert(std::is_trivially_copyable_v<ResolveArgs> && offsetof(StackHeaderSet, count) == 0 && sizeof(StackHeaderSet) >= 8);
template <size_t kFrom, size_t kTo>
[[gnu::always_inline]] inline bool SameArgs(const ResolveArgs &a, const ResolveArgs &b) {
  static_assert((kTo - kFrom) % 8 == 0);
  uint64_t differs = 0;
  for (size_t i = kFrom; i < kTo; i += 8) {
    uint64_t x, y;
    std::memcpy(&x, reinterpret_cast<const u8 *>(&a) + i, 8);
    std::memcpy(&y, reinterpret_cast<const u8 *>(&b) + i, 8);
    differs |= x ^ y;
  }
  return !differs;
}
// The same source, flags, destination (its format too, level, slice) and stack headers. (Port 1060, clos2-nx and gracemeria-nx, 2026-12-26: the
// headers in use alone, SameStackHeaders; one stack address can be another surface by the next resolve.)
[[gnu::always_inline]] inline bool SameSource(const ResolveArgs &a, const ResolveArgs &b) {
  static_assert(offsetof(ResolveArgs, has_dest_format) + 4 - offsetof(ResolveArgs, flags) ==
                16 + sizeof(ResolveArgs::resolve_targets) + sizeof(d3d::TextureFetchConstant) + 8);  // (nothing between them)
  return SameArgs<offsetof(ResolveArgs, flags), offsetof(ResolveArgs, has_dest_format) + 4>(a, b) &&
         SameStackHeaders(a.stack_headers, b.stack_headers);
}
[[gnu::always_inline]] inline bool SameClear(const ResolveArgs &a, const ResolveArgs &b) {
  return SameArgs<offsetof(ResolveArgs, color), offsetof(ResolveArgs, unused) + 4>(a, b);
}
[[gnu::always_inline]] inline void CopyArgs(ResolveArgs &to, const ResolveArgs &from) {
  std::memcpy(static_cast<void *>(&to), &from, kArgsUsual);
  if (from.stack_headers.count) [[unlikely]]
    std::memcpy(static_cast<void *>(&to.stack_headers), &from.stack_headers, sizeof(from.stack_headers));
}

// Port 797 (renut-ultimate, 2026-12-15, Katamari's GPU at 4x MSAA): see renut_resolve_clear_joins below.
constexpr u32 kMostHeldClears = 16;
struct HeldClears {
  static constexpr u32 &device_va = g_resolve_stream.owner.device_va;  // (port 1637: beside the lock)
  static constexpr u32 &count = g_resolve_stream.owner.count;
  // Port 796, second form: the resolves that passed are held too, and a strip next to a held one of the same source, flags and
  // destination (its offset the same) is joined to it: one resolve of the union, the same pixels.
  static constexpr u32 &copies = g_resolve_stream.owner.copies;
  bool single_sampled[kMostHeldClears]{};  // port 1061: the clear's targets have one sample a pixel here
  ResolveArgs args[kMostHeldClears];
  ResolveArgs copy[kMostHeldClears + 1];  // (port 1887: the next resolve is written behind the held ones, with 16 of them too)
};
constinit HeldClears g_held_clears;  // under g_held_clears_mutex
// a clear is held (the hook's check without the lock; port 1413: in the word every push looks at)
std::atomic<bool> &g_held_clears_armed = render_thread::g_push_look.clears_held;

// A queued clear, resolve, or (a resolve without a destination) a resolve's clear alone.
struct ResolveRecord {
  uint64_t end;  // the ring's position behind it; 0: it is a block of the heap's
  u32 number;    // (DrawStreamOf::Done)
  u32 strips;    // port 1061: a clear joined from so many, whose rects lie behind the record
  ResolveArgs args;
};
static_assert(sizeof(ResolveRecord) % alignof(ClearRect) == 0 && offsetof(ResolveRecord, args) + kArgsUsual <= 192);  // (three lines)
static_assert(sizeof(ResolveRecord) + kMostHeldClears * sizeof(ClearRect) <= ResolveStream::kMost);
// Port 1639 (host code round 2, 2026-12-27; in-run A/B 1139): the three lines of the record this call will write, asked for at its start. The record
// is written a few instructions before the lock is let go, which waited there until the lines had come (5 of QueueResolve's 8 samples in the hub).
[[gnu::always_inline]] inline void AskResolveRecord() {
  if (banjo::renut_gpu::g_ab_off_plain != 1139)
    g_resolve_stream.AskNext(192);
}
// The ring's memory, at the first record; or no room in it (some 500 resolves behind) or no memory for it: a block of the heap's.
[[gnu::cold, gnu::noinline]] ResolveRecord *ResolveRecordOther() {
  if (!g_resolve_stream.size() && g_resolve_stream.Make(ResolveStream::kLeast)) {
    g_resolve_stream.Use(true);
    if (u8 *const at = g_resolve_stream.Begin()) {
      reinterpret_cast<ResolveRecord *>(at)->end = 1;
      return reinterpret_cast<ResolveRecord *>(at);
    }
  }
  auto *const block = static_cast<ResolveRecord *>(::operator new(ResolveStream::kMost, std::align_val_t(ResolveStream::kLine)));
  block->end = 0;
  return block;
}
// The place of a record (all of it is to be written); PushRecord queues it, a joined clear's rects behind it. Both under g_held_clears_mutex, one
// after the other.
[[gnu::always_inline]] inline ResolveRecord *NewResolveRecord() {
  if (u8 *const at = g_resolve_stream.Begin()) [[likely]] {
    reinterpret_cast<ResolveRecord *>(at)->end = 1;
    return reinterpret_cast<ResolveRecord *>(at);
  }
  return ResolveRecordOther();
}
inline void PushRecord(ResolveRecord *record, void (*run)(void *), u32 strips = 0) {
  record->strips = strips;
  if (record->end) [[likely]] {
    record->end = g_resolve_stream.EndOf(strips ? sizeof(ResolveRecord) + strips * sizeof(ClearRect)
                                         : record->args.stack_headers.count ? sizeof(ResolveRecord)
                                                                            : offsetof(ResolveRecord, args) + kArgsUsual);
    record->number = ++g_resolve_stream.owner.records;
    g_resolve_stream.Commit(record->end);
  }
  if (render_thread::g_push_look.hold_passes) [[unlikely]] {
    g_resolve_stream.LookNext(LoadWord(g_ring_rows) ? StreamRows::kTold : StreamRows::kNone);  // port 1817
    return render_thread::HoldPass(run, record);  // port 1824
  }
  render_thread::QueuePlain(run, record);
}
// The render thread has read it for the last time.
inline void RecordDone(const ResolveRecord *record) {
  if (record->end) [[likely]]
    g_resolve_stream.Done(record->number, record->end);
  else
    ::operator delete(const_cast<ResolveRecord *>(record), std::align_val_t(ResolveStream::kLine));
}
void FlushHeldLocked();  // (below)
// Port 1813 (2026-12-27; renut_direct): with no render thread, nobody else at work and nothing held (g_held_clears_armed is among the three
// flags) a clear or a resolve is made where it is queued: no record, no item. True: until render_thread::EndDirect. False: the record's way.
// Port 1824: which it takes too where the draws are held: made here it would stand between two pieces of the game's code, and its draws before it.
[[gnu::always_inline]] inline bool StraightBegins() {
  return render_thread::UsualDirect(render_thread::g_push_look) && !render_thread::g_push_look.hold_passes && render_thread::BeginDirect();
}
// Render thread: a queued clear. (Port 1887: a function, as RunResolve.)
inline void RunClear(const ResolveArgs &args) {
  SetReplayStackHeaders(args.stack_headers.count ? &args.stack_headers : nullptr);
  ClearTargetsLocked(args.resolve_targets, args.clear_viewport, args.flags, args.has_rect ? &args.rect : nullptr, args.color, args.depth,
                     args.stencil);
  SetReplayStackHeaders(nullptr);
}
void RunClearRecord(void *arg) {
  const auto *const record = static_cast<const ResolveRecord *>(arg);
  RunClear(record->args);
  RecordDone(record);
}
}  // namespace

void QueueClear(u32 device_va, u32 flags, const ClearRect *rect, const float color[4], float depth,
                u32 stencil) {
  AskResolveRecord();  // port 1639
  if (render_thread::g_push_look.hold_passes) [[likely]]
    cold_start::AskPass(cold_start::Pass::kClear);  // port 1889
  HookFirstLooks(device_va);
  const auto *device = GuestPtr<const u8>(device_va);
  if (!device)
    return;
  render_thread::QueueHeld();  // port 1634: what goes first, before the lock (the push below finds nothing held then)
  const ChainMutex::Hold lock(g_held_clears_mutex, true);
  if (g_held_clears.count | g_held_clears.copies) [[unlikely]]
    FlushHeldLocked();  // (another thread's, held since)
  // (null, port 1813: the clear is made here, put together in the first held resolve's place, which is free: nothing is held)
  ResolveRecord *const record = StraightBegins() ? nullptr : NewResolveRecord();
  ResolveArgs &args = record ? record->args : g_held_clears.copy[0];
  // blur-nx (2026-11-13, #55): the target words and the viewport the clear reads, not the whole device.
  ReadResolveTargets(device, args.resolve_targets);
  ReadClearViewport(device, args.clear_viewport);
  args.has_rect = rect != nullptr;
  args.rect = rect ? *rect : ClearRect{};
  std::memcpy(args.color, color, sizeof(args.color));
  args.flags = flags;
  args.depth = depth;
  args.stencil = stencil;
  CaptureTargetHeaders(device, args.resolve_targets, args.stack_headers);  // blur-nx (2026-11-10, port 76; its key 215)
  if (record) [[likely]]
    return PushRecord(record, &RunClearRecord);
  RunClear(args);
  render_thread::EndDirect();
}

// Port 796 (renut-ultimate, 2026-12-15, Beautiful Katamari's GPU at 4x MSAA): a resolve that clears after it (flags 0x100 colour,
// 0x200 depth and stencil) has its clear held back while the resolves after it read rects it does not clear. Katamari resolves its
// 1280x720 4x target in four 320-pixel strips, each strip's depth (no clear) and then its colour clearing both: every strip's depth
// read came after the strip before was cleared, and the renderer decompressed the whole multisampled depth again
// (dkCmdBufResolveDepthValues): 8 a frame, the depth resolves 5.3 ms of a 19.8 ms frame against 1.3 with MSAA off. Held, the
// strips are resolved first and the clears made after, each into its own rect with its own values and the targets it would have
// cleared (captured with it), in the same order. A held clear goes in before anything else is queued: a resolve whose rect is not
// apart from every held one, or has none, and every other push (render_thread's third before-push hook). A resolve reads its own
// rect and a clear writes its own, so with the rects apart nothing reads another order: the same bits.
REXCVAR_DEFINE_BOOL(renut_resolve_clears_held, true, "Renut",
                    "Port 796: a resolve's clear after it is made after the next resolves when they read other rects of "
                    "the targets (strips of a tiled frame): a multisampled depth target is decompressed once instead of "
                    "once a strip. Anything else first queues the held clears. Same pixels")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 797 (renut-ultimate, 2026-12-15, Katamari's GPU at 4x MSAA): the held clears joined as the held resolves are: strips next
// to each other with the same targets, flags, values and stack headers are one clear of their union (Katamari's four strips are
// then a whole-target clear, which the GPU makes from its compression and renut_clear_repeat can leave out). The same values in
// the same pixels. In-run A/B 622. OFF by default: on the console (2026-12-17, Beautiful Katamari at 4x MSAA, normal clocks, the A/B
// over one demo run) the GPU took 20.68 ms a frame with the joins and 20.47 without (+0.2 ms; the median of 3 windows +0.17).
REXCVAR_DEFINE_BOOL(renut_resolve_clear_joins, false, "Renut",
                    "Port 797, with renut_resolve_clears_held: held clears of strips side by side with the same targets and "
                    "values are made as one clear (a tiled frame's strips: one whole-target clear). Same pixels. Off by "
                    "default: Katamari's GPU was not faster with it (+0.2 ms a frame)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_resolve_joins, true, "Renut",
                    "Port 796, with renut_resolve_clears_held: the resolves that pass held clears are held too, and strips of "
                    "one source into one texture side by side are resolved as one (Katamari: 2 colour resolves a frame through "
                    "the copy engine instead of 8). Same pixels. Off: each resolve as it comes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1061 (clos2-nx, jetstrike94, its 18268f8ba; the same need as gracemeria-nx's two half resolves and spongebob-nx's and
// kanelynch-nx's held strips, answered once here; 2026-12-26): every target's strips joined, not every second one's. A frame
// drawn in tiles into several targets resolves them one after another, each in strips that clear after them. The next target's
// first strip reads a rect the target before has a held clear in, so it let the held ones go first and was then pushed by
// itself: its second strip found nothing to join, and only the target after that was joined again. Nothing is held once the
// held ones are queued, so that resolve now starts a group of its own, as the first resolve after a draw does. And a joined
// resolve is only left in its target (banjo_deko3d_color_handover, _depth_handover) when a whole clear follows it, so where the
// target is single-sampled, which a hand-over needs, the group's clears are joined as well (what each strip's clear wipes
// elsewhere in the EDRAM is still asked strip by strip: ClearTargets). A multisampled target keeps port 797's own switch (off:
// Katamari at 4x was not faster with joined clears). The same resolves and clears of the same pixels in the same order. What is
// held is queued before any other push, any wait for the render thread (Drain, WaitForFenceProgress) and the frame's end, all
// through render_thread's BeforePush: gracemeria-nx held its half on the render thread, where Drain returned without it.
REXCVAR_DEFINE_BOOL(renut_resolve_strips_whole, true, "Renut",
                    "Port 1061, with renut_resolve_clears_held and renut_resolve_joins: the strips (or halves) of every target of a "
                    "tiled frame are joined into one resolve, not every second target's, and for a single-sampled target their clears "
                    "into one clear, so the colour and depth hand-overs can leave the image without a copy. Same pixels. In-run A/B "
                    "861. false: as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
namespace {
bool ResolveStripsWholeOn() {
  static std::atomic<int8_t> slot{0};  // (port 1887: without a guard to wait for)
  const bool on = ::rex::LatchedFlag(slot, [] { return bool(REXCVAR_GET(renut_resolve_strips_whole)); });
  return on && banjo::renut_gpu::g_ab_off_plain != 861;
}
thread_local bool t_held_clears_push = false;   // this thread pushes a held clear or a resolve that may pass them
std::atomic<uint64_t> g_resolve_clears_held{0}, g_resolve_clears_passed{0}, g_resolve_clear_flushes{0}, g_resolves_joined{0},
    g_resolve_clears_joined{0};
// (port 1634: all of them counted under g_held_clears_mutex: a load and a store; the count before)
inline uint64_t CountHeld(std::atomic<uint64_t> &counter) {
  const uint64_t before = counter.load(std::memory_order_relaxed);
  counter.store(before + 1, std::memory_order_relaxed);
  return before;
}

// Render thread: a queued resolve (or, without a destination, its clear alone; joined from strips, their rects go with it: draw.h
// SetClearStripsLocked, port 1061).
[[gnu::noinline]] void RunResolve(const ResolveArgs &args, const ClearRect *rects, u32 strips) {  // (port 1813: by itself)
  if (strips) [[unlikely]]
    SetClearStripsLocked(rects, strips);
  SetReplayStackHeaders(args.stack_headers.count ? &args.stack_headers : nullptr);
  detail::SetResolveReadbackClaimLocked(&args.readback_claim);  // port 1251
#if defined(NFSMW_MOTOR_BASE)
  const ResolveView *const view = ResolveViewOf(args);
  TapadosFijarVP(view ? view->vp : nullptr, view ? view->view : -1);
#endif
  ResolveTargetsLocked(args.resolve_targets, args.flags, args.has_rect ? &args.rect : nullptr, args.dest_texture_va,
                       args.has_dest_format ? &args.dest_format : nullptr, args.dest_x, args.dest_y, args.dest_level, args.dest_slice,
                       args.has_color ? args.color : nullptr, args.depth, args.stencil);
  detail::SetResolveReadbackClaimLocked(nullptr);
#if defined(NFSMW_MOTOR_BASE)
  TapadosFijarVP(nullptr);
#endif
  SetReplayStackHeaders(nullptr);
  if (strips) [[unlikely]]
    SetClearStripsLocked(nullptr, 0);
}
void RunResolveRecord(void *arg) {
  const auto *const record = static_cast<const ResolveRecord *>(arg);
  RunResolve(record->args, reinterpret_cast<const ClearRect *>(record + 1), record->strips);
  RecordDone(record);
}

// The render thread's item of a resolve (or, without a destination, of its clear alone; joined from 'strips' of them). Under
// g_held_clears_mutex.
[[gnu::noinline]] void PushResolve(const ResolveArgs &args, const ClearRect *rects = nullptr, u32 strips = 0) {
  if (StraightBegins()) {  // port 1813
    RunResolve(args, rects, strips);
    render_thread::EndDirect();
    return;
  }
  ResolveRecord *const record = NewResolveRecord();
  if (strips) [[unlikely]] {
    std::memcpy(static_cast<void *>(&record->args), &args, sizeof(args));  // (all of it: the rects lie behind it)
    std::memcpy(static_cast<void *>(record + 1), rects, strips * sizeof(ClearRect));
  } else {
    CopyArgs(record->args, args);
  }
  PushRecord(record, &RunResolveRecord, strips);
}

// Port 1061: whether the host targets a resolve's clear reaches have one sample a pixel: the headers say so, or the player's
// msaa_level takes the samples away. Read as the resolve is issued (game thread), as its captured words are.
bool ResolveClearsSingleSampled(const u32 *targets, u32 flags) {
  if (banjo::renut_gpu::MsaaLevel() < 2)
    return true;
  const auto single = [&](u32 slot) {
    const u32 va = slot < kResolveTargetWords ? targets[slot] : 0;
    return !va || ((u32(d3d::SurfaceDescOf(GuestPtr<const u8>(va)).SurfaceInfo) >> 16) & 3u) == 0;
  };
  return single(flags & 7u) && single((flags & 7u) == 4u ? 0u : 4u);  // the source, and what is cleared with it
}

bool JoinClear(ResolveArgs &held, const ResolveArgs &next);  // port 797 (below)

// The held clears queued, in their order (render_thread's third before-push hook, and below).
void FlushHeldClears() {
  if (!g_held_clears_armed.load(std::memory_order_relaxed) || t_held_clears_push)
    return;
  const ChainMutex::Hold lock(g_held_clears_mutex, true);
  if (g_held_clears.count | g_held_clears.copies)
    FlushHeldLocked();
}
void FlushHeldLocked() {  // (something is held)
  HeldClears &h = g_held_clears;
  g_held_clears_armed.store(false, std::memory_order_relaxed);  // (port 1887: read relaxed, or under the lock, which orders the rest)
  // Port 797: the held clears joined, each strip to the one before it when they are next to each other (renut_resolve_clear_joins)
  static std::atomic<int8_t> clear_joins_key_slot{0};  // port 1178
  const bool clear_joins_key =
      ::rex::LatchedFlag(clear_joins_key_slot, [] { return bool(REXCVAR_GET(renut_resolve_clear_joins)); });
  u32 clears = h.count;
  const bool clear_joins = clear_joins_key && banjo::renut_gpu::g_ab_off_plain != 622;
  const bool strips_whole = ResolveStripsWholeOn();  // port 1061: single-sampled targets' clears joined too
  // renut_depth_resolve_late: a multisampled target's clears too when a depth resolve is held with them: it waits for a read
  // only past one whole clear (four strips' first one would have it drawn).
  bool late_depth = false;
  if (h.copies && h.count > 1 && DepthResolveLateOn()) {
    RENUT_FEW_TURNS
    for (u32 i = 0; i < h.copies; ++i)
      late_depth |= (h.copy[i].flags & 7u) == 4u && h.copy[i].dest_texture_va != 0;
  }
  // Port 1061: the strips as they came: joined clear k is made of rects[first[k]] .. (a strip only ever joins the one before it)
  ClearRect rects[kMostHeldClears];
  u32 first[kMostHeldClears + 1]{};
  RENUT_FEW_TURNS
  for (u32 i = 0; i < h.count; ++i) {
    rects[i] = h.args[i].rect;
    first[i] = i;
  }
  if ((clear_joins || strips_whole || late_depth) && h.count > 1) {
    clears = 1;
    for (u32 i = 1; i < h.count; ++i) {
      if ((clear_joins || late_depth || (h.single_sampled[clears - 1] && h.single_sampled[i])) &&
          JoinClear(h.args[clears - 1], h.args[i])) {
        CountHeld(g_resolve_clears_joined);
      } else {
        first[clears] = i;
        h.single_sampled[clears] = h.single_sampled[i];
        if (clears != i)
          CopyArgs(h.args[clears], h.args[i]);
        ++clears;
      }
    }
  }
  first[clears] = h.count;
  t_held_clears_push = true;
  for (u32 i = 0; i < h.copies; ++i)  // the held resolves first (joined ones as one), in their order
    PushResolve(h.copy[i]);
  for (u32 i = 0; i < clears; ++i) {
    const u32 strips = first[i + 1] - first[i];
    PushResolve(h.args[i], rects + first[i], strips > 1 ? strips : 0);
  }
  t_held_clears_push = false;
  h.count = h.copies = 0;
  CountHeld(g_resolve_clear_flushes);
}

bool RectsApart(const ClearRect &a, const ClearRect &b) {
  return a.x2 <= b.x1 || b.x2 <= a.x1 || a.y2 <= b.y1 || b.y2 <= a.y1;
}

// Port 797: the held clear 'next' joined to the held clear 'held' (both without a destination): the same targets, flags, values and
// stack headers, its rect the next strip across or down. The union is one rect, cleared with the same values.
bool JoinClear(ResolveArgs &held, const ResolveArgs &next) {
  if (held.dest_texture_va || !held.has_rect || !SameSource(held, next) || !SameClear(held, next))
    return false;
  const ClearRect &a = held.rect, &b = next.rect;
  if (b.x1 == a.x2 && b.y1 == a.y1 && b.y2 == a.y2) {
    held.rect.x2 = b.x2;
    return true;
  }
  if (b.y1 == a.y2 && b.x1 == a.x1 && b.x2 == a.x2) {
    held.rect.y2 = b.y2;
    return true;
  }
  return false;
}

// Port 796: 'next' (a resolve that passed) joined to the held resolve 'held': the same targets, flags, destination, level,
// slice and format, its rect the next strip across or down with the same offset to the destination. The union is one rect.
bool JoinResolve(ResolveArgs &held, const ResolveArgs &next) {
  if (!held.dest_texture_va || !held.has_rect || !SameSource(held, next) || held.dest_x - held.rect.x1 != next.dest_x - next.rect.x1 ||
      held.dest_y - held.rect.y1 != next.dest_y - next.rect.y1)
    return false;
  const ClearRect &a = held.rect, &b = next.rect;
  if (b.x1 == a.x2 && b.y1 == a.y1 && b.y2 == a.y2) {
    held.rect.x2 = b.x2;
    return true;
  }
  if (b.y1 == a.y2 && b.x1 == a.x1 && b.x2 == a.x2) {
    held.rect.y2 = b.y2;
    return true;
  }
  return false;
}
// Port 1417 (host code round, 2026-12-27): what QueueResolve does seldom, or with resolves held, out of its way.
[[gnu::cold, gnu::noinline]] bool HoldClearsAsk() {
  const bool on = REXCVAR_GET(renut_resolve_clears_held);
  if (on)
    render_thread::SetBeforePushHook3(&FlushHeldClears, &g_held_clears_armed);
  return on;
}
[[gnu::cold, gnu::noinline]] void HeldClearsReport(uint64_t n) {
  RGPU_INFO("[renut] renut_resolve_clears_held: {} clears made after the resolves that followed them ({} resolves passed held "
            "clears, {} joined to the one before, {} clears joined, {} flushes)", n,
            g_resolve_clears_passed.load(std::memory_order_relaxed), g_resolves_joined.load(std::memory_order_relaxed),
            g_resolve_clears_joined.load(std::memory_order_relaxed), g_resolve_clear_flushes.load(std::memory_order_relaxed));
}
// 'args' joined to a held resolve into the same texture, when it is the only held one into it (under g_held_clears_mutex).
bool JoinHeldResolve(HeldClears &h, const ResolveArgs &args) {
  ResolveArgs *only = nullptr;
  for (u32 i = 0; i < h.copies; ++i) {
    if (h.copy[i].dest_texture_va != args.dest_texture_va)
      continue;
    if (only)
      return false;
    only = &h.copy[i];
  }
  return only && JoinResolve(*only, args);
}
}  // namespace

// Port 1720 (d3d/code_ahead.h): the pieces of a Resolve that only this file can name.
RENUT_CODE_PIECE(g_code_resolve_join, kResolve, &JoinResolve, 8);
RENUT_CODE_PIECE(g_code_resolve_held, kResolve, &JoinHeldResolve, 2);

// Port 1887 (2026-12-28; renut_direct): a resolve is written once, where it will be read: into its record when nothing of it is held, else behind the
// held ones. It was put together on the stack with room for five stack headers (464 bytes cleared), copied to its place, and with a clear of its
// own once more. Every byte of it is set (a held one is compared as one piece). What a resolve that may be held does is a function of its own.
[[gnu::always_inline]] inline void WriteResolve(ResolveArgs &args, const u8 *device, u32 flags, const ClearRect *source_rect, u32 dest_texture_va,
                                                const d3d::BaseTexture *header, i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                                                const float clear_color[4], float clear_depth, u32 clear_stencil, const ReadbackClaim &claim) {
  args.rect = source_rect ? *source_rect : ClearRect{};
  args.dest_x = dest_x;
  args.dest_y = dest_y;
  args.flags = flags;
  args.dest_texture_va = dest_texture_va;
  args.dest_level = dest_level;
  args.dest_slice = dest_slice;
  // blur-nx (2026-11-13, M-35): the eight target words the resolve reads, not the whole device (12.9 KB a resolve on the
  // Game Master).
  ReadResolveTargets(device, args.resolve_targets);
  // The destination header as it is now: the game often builds it on the stack (as for recorded resolves).
  args.dest_format = header ? header->Format : d3d::TextureFetchConstant{};
  args.has_rect = source_rect != nullptr;
  args.has_dest_format = header != nullptr;
  if (clear_color)
    std::memcpy(args.color, clear_color, sizeof(args.color));
  else
    std::memset(args.color, 0, sizeof(args.color));
  args.has_color = clear_color != nullptr;
  args.depth = clear_depth;
  args.stencil = clear_stencil;
  args.unused = 0;
  args.readback_claim = claim;
  std::memset(args.clear_viewport, 0, sizeof(args.clear_viewport));
#if defined(NFSMW_MOTOR_BASE)
  KeepResolveView(args, flags);
#endif
  CaptureTargetHeaders(device, args.resolve_targets, args.stack_headers);  // blur-nx (2026-11-10, port 76; its key 215)
}
// A resolve that may be held (its rect has pixels, renut_resolve_clears_held).
[[gnu::noinline]] static void QueueResolveHeld(u32 device_va, const u8 *device, u32 flags, const ClearRect *source_rect, u32 dest_texture_va,
                                               const d3d::BaseTexture *header, i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                                               const float clear_color[4], float clear_depth, u32 clear_stencil, const ReadbackClaim &claim) {
  // port 1061: when nothing is held (any more), this one starts a group of its own
  const bool starts = ResolveStripsWholeOn();
  const u32 clears = flags & 0x300u;
  static std::atomic<int8_t> joins_key_slot{0};  // port 1178
  const bool joins_key = ::rex::LatchedFlag(joins_key_slot, [] { return bool(REXCVAR_GET(renut_resolve_joins)); });
  const bool joins = joins_key && banjo::renut_gpu::g_ab_off_plain != 621;  // (in-run A/B 621: the off half joins nothing)
  uint64_t held_before = 1;
  {
    // Port 1634: one hold of the lock (the look at what is held, the look after a flush and the hold itself were three).
    const ChainMutex::Hold lock(g_held_clears_mutex, true);
    HeldClears &h = g_held_clears;
    ResolveArgs *next = &h.copy[h.copies];  // (port 1887: a place nobody has; one more than are ever held)
    WriteResolve(*next, device, flags, source_rect, dest_texture_va, header, dest_x, dest_y, dest_level, dest_slice, clear_color, clear_depth,
                 clear_stencil, claim);
    const bool single_sampled = clears && starts && ResolveClearsSingleSampled(next->resolve_targets, flags);  // port 1061
    bool passes = (h.count == 0 || h.device_va == device_va) && h.count < kMostHeldClears;
    for (u32 i = 0; passes && i < h.count; ++i)
      passes = RectsApart(*source_rect, h.args[i].rect);
    if (!passes) {
      if (h.count | h.copies)
        FlushHeldLocked();
      if (!starts) {
        PushResolve(*next);
        return;
      }
      if (next != h.copy)  // (nothing is held any more: the first place)
        CopyArgs(h.copy[0], *next), next = h.copy;
    }
    CountHeld(g_resolve_clears_passed);
    // Port 796: this resolve goes before the held clears; a clear of its own is held with them (the targets, rect and values as now, no
    // destination: the renderer clears and copies nothing).
    next->flags = flags & ~0x300u;
    // Port 796, second form: the resolve held as well, joined to a held one of the same kind next to it (renut_resolve_joins); a
    // group is joined only while no other held resolve writes its destination texture, so no write passes another of the same place.
    if (joins && h.copies && JoinHeldResolve(h, *next)) {
      CountHeld(g_resolves_joined);
    } else if (h.copies < kMostHeldClears && (joins || h.copies)) {
      // held (behind any held resolve: a resolve never passes another one)
      h.device_va = device_va;
      ++h.copies;
    } else if (!h.copies) {  // (not joining, none held: pushed now, ahead of the held clears, as the first form did)
      t_held_clears_push = true;
      PushResolve(*next);
      t_held_clears_push = false;
    } else {  // (no room: everything held goes first, then this one)
      FlushHeldLocked();
      PushResolve(*next);
    }
    if (clears) {
      h.device_va = device_va;
      h.single_sampled[h.count] = single_sampled;
      ResolveArgs &held = h.args[h.count++];
      CopyArgs(held, *next);  // (the surfaces the game described on its stack too, as for the resolve)
      held.flags = flags;
      held.dest_x = held.dest_y = 0;
      held.dest_texture_va = held.dest_level = held.dest_slice = 0;
      held.dest_format = {};
      held.has_dest_format = 0;
      held.readback_claim = {};
      held_before = CountHeld(g_resolve_clears_held);
    }
    if (h.copies || clears)
      g_held_clears_armed.store(true, std::memory_order_relaxed);  // (port 1887: as it is taken away)
  }
  if (held_before % 20000 == 19999 || !held_before) [[unlikely]]  // (the first, and every 20,000th)
    HeldClearsReport(held_before + 1);
}

void QueueResolve(u32 device_va, u32 flags, const ClearRect *source_rect, u32 dest_texture_va,
                  i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                  const float clear_color[4], float clear_depth, u32 clear_stencil) {
  AskResolveRecord();  // port 1639
  if (render_thread::g_push_look.hold_passes) [[likely]]
    cold_start::AskResolve(flags, dest_texture_va != 0);  // port 1889
  HookFirstLooks(device_va);
  const auto *device = GuestPtr<const u8>(device_va);
  if (!device)
    return;
  const auto *const header = GuestPtr<const d3d::BaseTexture>(dest_texture_va);
#if defined(NFSMW_MOTOR_BASE)
  NotarResolveLuminancia(dest_texture_va);  // nfsmw-nx (lecturas_resueltas.h: LuminanciaAlDia)
#endif
  ReadbackClaim claim;
  // Port 1251 (a joined strip's goes with it: the first one's, the oldest, stays). Port 1721 (speed round, 2026-12-27): asked only
  // where the header does not say already that the picture is far too large to be read back (resolve_readback_rule.h).
  if (header) {
    const ClearRect rect = source_rect ? *source_rect : ClearRect{};
    if (!ResolveReadbackNever(u32(header->Format.dword[1]), u32(header->Format.dword[2]), u32(header->Format.dword[3]),
                              u32(header->Format.dword[5]), dest_level, source_rect != nullptr, rect.x1, rect.y1, rect.x2, rect.y2, dest_x,
                              dest_y))
      claim = detail::ClaimResolveReadback(dest_texture_va, header->Format, source_rect, dest_x, dest_y, dest_level, dest_slice);
  }
  // Port 796: may this resolve pass the held clears (its rect apart from all of theirs, the same device)? And may it hold its own?
  static std::atomic<int8_t> hold_key_slot{0};  // (port 1887: without a guard to wait for)
  const bool hold_key = ::rex::LatchedFlag(hold_key_slot, HoldClearsAsk);
  // (in-run A/B 620: its off half holds nothing, as before the port)
  if (hold_key && banjo::renut_gpu::g_ab_off_plain != 620 && source_rect && source_rect->x2 > source_rect->x1 &&
      source_rect->y2 > source_rect->y1)
    return QueueResolveHeld(device_va, device, flags, source_rect, dest_texture_va, header, dest_x, dest_y, dest_level, dest_slice, clear_color,
                            clear_depth, clear_stencil, claim);
  render_thread::QueueHeld();  // (what is held, and the other held work, before the lock)
  const ChainMutex::Hold lock(g_held_clears_mutex, true);
  if (g_held_clears.count | g_held_clears.copies) [[unlikely]]
    FlushHeldLocked();
  ResolveRecord *const record = StraightBegins() ? nullptr : NewResolveRecord();  // (null, port 1813: made here)
  ResolveArgs &args = record ? record->args : g_held_clears.copy[0];
  WriteResolve(args, device, flags, source_rect, dest_texture_va, header, dest_x, dest_y, dest_level, dest_slice, clear_color, clear_depth,
               clear_stencil, claim);
  if (record) [[likely]]
    return PushRecord(record, &RunResolveRecord);
  RunResolve(args, nullptr, 0);
  render_thread::EndDirect();
}

} // namespace renut::gpu

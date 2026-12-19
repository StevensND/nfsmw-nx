/**
 * @file    gpu/backend/queued.cpp
 */
#include "renut_engine/gpu/backend/queued.h"
#if defined(NFSMW_MOTOR_BASE)
#include "tapados.h"  // nfsmw-nx (2026-12-09, nfsmw_tapados): src/nfsmw_motor
#endif
#include <rex/latched_switch.h>  // port 459
#include "renut_engine/gpu/host_batch.h"  // blur-nx (2026-11-18, the Renut host batch)
#include "renut_engine/gpu/ssasr_host50.h"  // ssasr-nx (2026-11-26, batch 4)
#include "renut_engine/gpu/backend/latched_switch.h"  // ssasr-nx (2026-11-27, loads batch L107)
#include "renut_engine/gpu/backend/delta_layout_guard.h"  // port 391 (2026-11-28)
#include "renut_engine/gpu/backend/unmarked_groups.h"  // port 834 (pes13-nx)
#include "renut_engine/gpu/backend/marked_compare_rule.h"  // port 594
#include "renut_engine/gpu/render/draw.h"  // port 601 (kanelynch-nx): kDeviceOwnDeclarationBegin / End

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
#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/surfaces.h"  // blur-nx (2026-11-10, port 76; its key 215): StackHeaderSet
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/line_compare.h"
#include "renut_engine/gpu/host30_ab.h"  // renut-ultimate (2026-12-18): group A/B targets 695-699

REXCVAR_DECLARE(bool, blur_renut_flush_fast_local);  // blur-nx (2026-11-17): defined in guest/command_buffers.cpp
REXCVAR_DECLARE(bool, banjo_renut_host_packets);     // pgr4-nx (2026-12-07): defined in render/draw.cpp
REXCVAR_DECLARE(bool, renut_binding_probes_relaxed);  // renut-ultimate (2026-12-18, A/B 705): d3d/hooks/shader.cpp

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
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09 night): see NfsmwTagChunks (MarkedDelta). Off by default since 2026-12-10: Heritage 25.0 / 27.7
// FPS on against 27.4 off (noise), and CaptureDelta's share of the game thread rose (17.2 % against 12.1 %): the tag
// tables' bit loops and the 22 always-compared chunks cost about what the NEON compare of all 43 saves.
REXCVAR_DEFINE_BOOL(nfsmw_deltas_marcados, false, "NFSMW",
                    "Each draw's delta compares only the device chunks NFSMW's dirty masks (m_Pending) name and those no mask "
                    "covers, not all 43. The base's occasional check stays on (ssasr_renut_host50_mark_check)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#endif
// Port 594 (Theft4-NX U45): see ReadAlwaysCompareBits.
REXCVAR_DEFINE_STRING(ssasr_renut_host50_always_compare, "", "Banjo/Enhancements",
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
  bool stack_first = false;      // A/B 730
  bool dev_from_line = false;    // A/B 732
  bool cap_line = false;         // A/B 733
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
enum class SnapshotKind : u8 { Whole, Rebase, Delta };

// nfsmw-nx (2026-12-09, docs/motor-base-plan.md): NFSMW's vertex shader into a whole copy's slot (d3d_nfsmw.h:
// SnapshotVertexShader); the base's lies inside the snapshot, copied with it.
inline void PlaceVertexShader(u8 *snapshot, const u8 *device) {
#if defined(NFSMW_MOTOR_BASE)
  d3d::SnapshotVertexShader(snapshot, device);
#else
  (void)snapshot;
  (void)device;
#endif
}

// What a queued draw reads besides guest memory the game keeps until a fence.
// ssasr-nx (2026-11-27, loads batch L122): what every draw writes on the game thread and reads on the render thread first,
// on the record's first three cache lines (the state, the call, the bind, the kind, the narrowed flag, the vertex and
// index storage, the stack headers' count); the clears' and resolves' arguments, the verify copy, the pool's byte count
// and the narrowed device after them. A draw touched five lines of it before (0, 1, 2, the stack headers' at 4, the
// narrowed flag's at 7). The render thread's give-back now writes only the cold line of 'held' (L93: CapturePool).
struct DrawCapture {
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
  // nfsmw-nx (2026-12-09, docs/motor-base-plan.md): NFSMW's vertex shader word as the device held it (big-endian bytes).
  // It lies past the snapshot (d3d_nfsmw.h): a whole copy carries it in its slot, a delta here, and the render thread
  // puts it in its device copy's slot (DeviceOf).
  u32 vertex_shader = 0;
  std::vector<u8> vertices, indices;
  // blur-nx (2026-11-13, #13, banjo_renut_deferred_narrow): a narrowed whole capture's device (allocated once per
  // pooled capture, not initialised: a narrowed capture writes every byte the render thread reads).
  // pgr4-nx (2026-12-10, the game thread's host code): here, beside 'indices' (the line the pool's take reads in Fresh),
  // not after the clear's and resolve's arguments: CapturePool::Measure reads it at every queued draw, and that line was
  // otherwise cold (Measure's load of it was QueueDraw's most sampled instruction, 1.4 % of the main game thread).
  std::unique_ptr<u8[]> narrow;
  // blur-nx (2026-11-10, port 76; its key 215: blur_renut_stack_surface_headers): the headers of the stack surfaces bound
  // as targets when this draw, clear or resolve was captured (render/surfaces.h); count 0 nearly always.
  StackHeaderSet stack_headers;
  std::vector<u8> verify;  // banjo-nx (from sa2-nx): the whole device as well (banjo_renut_snapshot_deltas_verify)
  // banjo-nx (2026-10-19, CPU proposal 23): a queued clear's or resolve's arguments. They come from the same pool as
  // the draws' captures: each made three heap allocations on the game thread (its arguments, a device snapshot, a
  // closure too large for std::function's own storage), freed on the render thread through the one malloc lock.
  u32 flags = 0;
  bool has_rect = false, has_color = false, has_dest_format = false;
  ClearRect rect{};
  float color[4] = {};
  float depth = 0.0f;
  u32 stencil = 0;
  u32 dest_texture_va = 0, dest_level = 0, dest_slice = 0;
  i32 dest_x = 0, dest_y = 0;
  d3d::TextureFetchConstant dest_format{};
  u32 resolve_targets[kResolveTargetWords] = {};  // blur-nx (2026-11-13, M-35): a resolve's device words (draw.h)
#if defined(NFSMW_MOTOR_BASE)
  float vp[16] = {};  // nfsmw-nx (2026-12-09, nfsmw_tapados): the resolve's view and its view-projection
  bool vp_ok = false;
  int vp_vista = -1;
#endif
  float clear_viewport[4] = {};                    // blur-nx (2026-11-13, #55): a clear's viewport (draw.h)
  // blur-nx (2026-11-13, #13's fix): the cache entries whose registers a narrowed capture holds (NarrowCheckLocked).
  const ShaderCacheEntry *narrow_vs = nullptr;
  const ShaderCacheEntry *narrow_ps = nullptr;
  // ssasr-nx (2026-11-27, the thread batch T1): a staged rebase's device (the shadow's place: FinishStagedCapture).
  u32 staged_va = 0;
};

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
inline bool BindingResetOn() {
  static std::atomic<int8_t> latch{0};  // port 459: latched without a guard
  // pgr4-nx (A/B 548): through the switch table (a key: fixed, whichever thread fills it)
  return ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsBindingReset, [] {
    return ::rex::LatchedFlag(latch, [] { return bool(REXCVAR_GET(deadpool_capture_binding_reset)); });
  });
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
  static const bool on = REXCVAR_GET(renut_capture_give_readonly);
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
  DrawCapture *TakeBig(BigNeed need = BigNeed::kAny) {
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
    return Take();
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
  DrawCapture *Take(bool chain_locked = false) {
    if (CaptureBatchesOn() && chain_locked) {
      std::vector<DrawCapture *> &taken = chain_taken_;
      if (taken.empty()) {
        const size_t older = CaptureReuseOlder();  // pgr4-nx (A/B 604/605): outside the pool's lock
        std::lock_guard lock(mutex_);
        const size_t n = std::min(kBatch, free_.size());
        if (older == 0 || free_.size() == n) {
          taken.assign(free_.end() - std::ptrdiff_t(n), free_.end());
          free_.resize(free_.size() - n);
          DropHeldLocked(free_held_, n);
        } else {
          // pgr4-nx (A/B 604/605): 'older' captures before the end, or the list's first n when it is shorter
          const size_t start = free_.size() - n - std::min(older, free_.size() - n);
          const auto at = free_.begin() + std::ptrdiff_t(start);
          taken.assign(at, at + std::ptrdiff_t(n));
          free_.erase(at, at + std::ptrdiff_t(n));
          DropHeldRangeLocked(free_held_, start, n);
        }
        if (n == 0 && !big_.empty()) {  // ssasr-nx (batch 5 N23): the big ones rather than new captures
          const size_t m = std::min(kBatch, big_.size());
          taken.assign(big_.end() - std::ptrdiff_t(m), big_.end());
          big_.resize(big_.size() - m);
          DropHeldLocked(big_held_, m);
        }
      }
      if (!taken.empty()) {
        DrawCapture *capture = taken.back();
        taken.pop_back();
        Fresh(*capture);  // L93
        // bangaio-nx (2026-10-29, ARM): the next draw's capture, last written by the render thread on another core, is
        // fetched for writing while the game runs to that draw (its first lines read in CaptureDelta were a miss each
        // draw in the v4 console profile).
        if (!taken.empty()) {
          const char *next = reinterpret_cast<const char *>(taken.back());
          __builtin_prefetch(next, 1);
          __builtin_prefetch(next + 64, 1);
          // (sasrt-nx's C8 fetched +256 too, the stack headers' count: it is on the third line now, L122)
          __builtin_prefetch(next + 128, 1);
        }
        return capture;
      }
      g_pool_new.fetch_add(1, std::memory_order_relaxed);  // ssasr-nx (the malloc census)
      return new DrawCapture();
    }
    {
      std::lock_guard lock(mutex_);
      if (!free_.empty()) {
        DrawCapture *capture = free_.back();
        free_.pop_back();
        DropHeldLocked(free_held_, 1);
        Fresh(*capture);  // L93
        return capture;
      }
    }
    g_pool_new.fetch_add(1, std::memory_order_relaxed);  // ssasr-nx (the malloc census)
    return new DrawCapture();
  }
  // banjo-nx (2026-10-20, from sa2-nx): 'render_thread' from the render thread's items (only that thread then touches its batch; a
  // queue run inline at shutdown has the render thread gone).
  // bangaio-nx (2026-10-29): the captures the pool does not keep are deleted after its lock is let go (the frees take
  // the malloc lock, which the game thread's allocations wait on).
  void Give(DrawCapture *capture, bool render_thread = false, const GiveHint *hint = nullptr) {
    if (!capture)
      return;
    // pgr4-nx (2026-12-09, A/B 557): the render thread's give-back (every draw) reads the pool's switches from the
    // switch table, filled only here (CapturePoolOn takes the A/B half: a game thread's fill could land after a clear).
    if (render_thread ? ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsCapturePoolRt,
                                                            [] { return banjo::renut_gpu::CapturePoolOn(); })
                      : banjo::renut_gpu::CapturePoolOn()) {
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
      if (render_thread && ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsCaptureBatchesRt,
                                                               [] { return CaptureBatchesOn(); })) {  // (A/B 557)
        // pgr4-nx (2026-12-05): its size and kind kept beside it, read here on the line the draw read: KeepLocked, 32
        // draws later, read them from each capture again (a line long gone from the cache by then).
        // pgr4-nx (2026-12-09, A/B 572): the list on its own line (render_given_own_), not the one beside the game
        // thread's chain_taken_ (the off half's).
        std::vector<Given> &given = banjo::renut_gpu::g_ab_off_plain != 572 ? render_given_own_ : render_given_;
        if (hint && measured)  // pgr4-nx (A/B 570): as read before the draw (nothing writes them in between)
          given.push_back({capture, hint->held, hint->big});
        else
          given.push_back({capture, capture->held, capture->big});
        // pgr4-nx (2026-12-10, renut_capture_give_batch_128, A/B 592): the render thread's give-back 128 at a time:
        // the pool's lock (its line last the game thread's, which takes captures under it) was Give's hottest line in
        // e138 (~0.5 % of the render thread at ~88 locks a frame); a quarter as many.
        const size_t give_batch =
            ::banjo::renut_gpu::DrawSwitchValue(::banjo::renut_gpu::kDsGiveBatchBig, [] { return GiveBatchBigOn(); })
                ? kGiveBatchBig
                : kBatch;
        if (given.size() < give_batch)
          return;
        const bool small = SmallCapturesOn();  // its guard and the A/B word read once, not under the lock a capture
        {
          std::lock_guard lock(mutex_);
          for (Given &g : given) {
            if (KeepLocked(g.capture, g.held, g.big, small))
              g.capture = nullptr;
          }
        }
        for (const Given &g : given) {
          if (g.capture)
            g_pool_deleted.fetch_add(1, std::memory_order_relaxed);  // ssasr-nx (the malloc census)
          delete g.capture;
        }
        given.clear();
        return;
      }
      const bool small = SmallCapturesOn();
      {
        std::lock_guard lock(mutex_);
        if (KeepLocked(capture, capture->held, capture->big, small))
          return;
      }
    }
    g_pool_deleted.fetch_add(1, std::memory_order_relaxed);  // ssasr-nx (the malloc census)
    delete capture;
  }
  size_t HeldBytesNow() const { return held_; }  // ssasr-nx (the malloc census; read without the lock)

private:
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
  static constexpr size_t kGiveBatchBig = 128;  // pgr4-nx (A/B 592): the render thread's give-back (Give)

  static u32 HeldBytes(const DrawCapture &c) {
    return u32(sizeof(DrawCapture) + c.state.capacity() + c.vertices.capacity() + c.indices.capacity() +
               (DeltasVerifyOn() ? c.verify.capacity() : 0) + (c.narrow ? d3d::kDeviceSnapshotSize : 0));  // M7
  }
  // Under mutex_; 'small': SmallCapturesOn.
  // pgr4-nx (2026-12-05): 'c_held' and 'c_big', its measured size and kind (Give), passed in, not read from it.
  bool KeepLocked(DrawCapture *c, u32 c_held, bool c_big, bool small) {
    // ssasr-nx (2026-11-27, batch 5 N23): a capture holding a big buffer to big_ (its bytes count toward the same cap).
    const bool big = ::ssasr::host50::On(::ssasr::host50::N(23)) && c_big;  // pgr4-nx: measured (Give)
    std::vector<DrawCapture *> &list = big ? big_ : free_;
    std::vector<u32> &held = big ? big_held_ : free_held_;
    const size_t count = free_.size() + big_.size();
    if (small ? count >= kMaxFreeSmall || held_ + c_held > MaxHeldBytes()
              : count >= MaxFree() || (count >= kMaxFree && held_ + c_held > MaxHeldBytes()))  // pgr3-nx (2026-12-14)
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
    held.resize(end - n);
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
  struct Given {  // pgr4-nx (2026-12-05): a given-back capture with its measured size and kind (Give)
    DrawCapture *capture;
    u32 held;
    bool big;
  };
  std::vector<Given> render_given_;  // banjo-nx (from sa2-nx): the render thread's
  // pgr4-nx (2026-12-09, A/B 572): the render thread's list on a line of its own (the class's last member, so the
  // object's size rounds the line out): render_given_ shared its line with chain_taken_'s tail, the game thread's.
  alignas(64) std::vector<Given> render_given_own_;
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
                                                 "UP indices", "deferred vertices"};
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
class ChainMutex {
public:
  // renut-ultimate (2026-12-18, renut_chain_mutex_latched, A/B 708): host50 #13 (the one-word lock, else the fallback
  // mutex) read at every lock and unlock from ssasr_host50's switch line, which the game's code between two draws
  // pushes out; RefreshDrawHot copies it here once a frame (the item is fixed: only where it is read from changes).
  std::atomic<bool> fast_{false};
  void lock() {
    if (!fast_.load(std::memory_order_relaxed) && !::ssasr::host50::On(13)) [[unlikely]] {
      fallback_.lock();
      return;
    }
    if (!flag_.exchange(true, std::memory_order_acquire)) [[likely]]
      return;
    LockSlow();
  }
  void unlock() {
    if (!fast_.load(std::memory_order_relaxed) && !::ssasr::host50::On(13)) [[unlikely]] {
      fallback_.unlock();
      return;
    }
    flag_.store(false, std::memory_order_release);
  }

private:
  [[gnu::noinline, gnu::cold]] void LockSlow() {
    for (u32 n = 0;; ++n) {
      while (flag_.load(std::memory_order_relaxed)) {
        if (++n > 64)
          std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
      if (!flag_.exchange(true, std::memory_order_acquire))
        return;
    }
  }
  std::atomic<bool> flag_{false};
  std::mutex fallback_;
};

struct DeferredDraw {
  DrawCapture *capture = nullptr;  // owned (g_capture_pool)
  const u8 *scratch = nullptr;
  u32 bytes = 0;
  const u8 *index_scratch = nullptr;
  u32 index_bytes = 0;
};
ChainMutex g_deferred_mutex;  // ssasr-nx (2026-11-27, batch 5 H81): one word, as the chain's (H13)
// ssasr-nx (2026-11-26, batch 4 #31, ssasr_renut_host50): the waiting draws by device as a short vector (a device or two
// wait at once), not an unordered_map, which made and freed a node at every Begin*Vertices draw (the hash table's
// functions and the allocator on the game thread's profile). The map's interface as QueueDeferredDraw and
// FlushDeferredVertices use it (find / end / erase / count / [] / size); the same entries either way.
class DeferredMap {
public:
  struct Entry {
    u32 first = 0;
    DeferredDraw second;
  };
  DeferredMap() { entries_.reserve(16); }
  Entry *find(u32 key) {
    if (!::ssasr::host50::On(31))
      return MapFind(key);
    for (Entry &e : entries_)
      if (e.first == key)
        return &e;
    return nullptr;
  }
  Entry *end() { return nullptr; }
  void erase(Entry *e) {
    if (!::ssasr::host50::On(31)) {
      map_.erase(e->first);
      return;
    }
    *e = entries_.back();
    entries_.pop_back();
  }
  size_t count(u32 key) { return find(key) ? 1 : 0; }
  DeferredDraw &operator[](u32 key) {
    if (!::ssasr::host50::On(31))
      return map_[key];
    if (Entry *e = find(key))
      return e->second;
    entries_.push_back({key, {}});
    return entries_.back().second;
  }
  size_t size() const { return ::ssasr::host50::On(31) ? entries_.size() : map_.size(); }

private:
  Entry *MapFind(u32 key) {
    const auto it = map_.find(key);
    if (it == map_.end())
      return nullptr;
    map_entry_ = {it->first, it->second};
    return &map_entry_;
  }
  std::vector<Entry> entries_;
  std::unordered_map<u32, DeferredDraw> map_;  // item 31 off: as before
  Entry map_entry_;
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
constexpr u32 kDeferredSlots = 64;
std::atomic<u32> g_deferred_by_device[kDeferredSlots];
inline std::atomic<u32> &DeferredOf(u32 device_va) { return g_deferred_by_device[(device_va * 2654435761u) >> 26]; }
// blur-nx (2026-11-13, #52's census): FlushDeferredVertices' copies, for the snapshot report.
std::atomic<uint64_t> g_deferred_vertex_bytes{0}, g_deferred_vertex_draws{0};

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
constexpr ChunkFieldOneTable MakeChunkFieldOneTable() {
  ChunkFieldOneTable t{};
  for (u32 c = 0; c < kDeltaChunks; ++c) {
    const ChunkFieldParts &p = kChunkFieldTable.c[c];
    if (p.n == 1 && p.field[0] && (p.field[0] & (p.field[0] - 1)) == 0) {
      u32 bit = 0;
      while (!((p.field[0] >> bit) & 1u))
        ++bit;
      t.e[c] = u32(p.mask[0]) | bit << 16;
    } else if (p.n != 0) {
      t.e[c] = kChunkFieldMulti;
    }
  }
  return t;
}
alignas(64) constexpr ChunkFieldOneTable kChunkFieldOneTable = MakeChunkFieldOneTable();
REXCVAR_DEFINE_BOOL(renut_chunk_field_one, true, "Renut",
                    "Renut's renderer, with renut_chain_word_fields: a delta chunk whose words are of one field "
                    "answers from a 512-byte table, not the 5 KB parts table. Exact. In-run A/B 573")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
RENUT_SWITCH_HOT(ChunkFieldOneOn, ::banjo::renut_gpu::kDsChunkFieldOne)  // pgr4-nx (A/B 573)
bool ChunkFieldOneOn_slow_() {
  static const bool on = REXCVAR_GET(renut_chunk_field_one);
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
  static const bool on = REXCVAR_GET(renut_chunk_words_neon);
  return ::banjo::renut_gpu::DrawSwitchFill(::banjo::renut_gpu::kDsChunkWordsNeon, on && banjo::renut_gpu::g_ab_off_plain != 517);
}
#if defined(__aarch64__)
[[gnu::always_inline]] inline u32 ChunkWordsDiffer16(const u8 *old, const u8 *now) {
  const auto *o = reinterpret_cast<const uint32_t *>(old);
  const auto *n = reinterpret_cast<const uint32_t *>(now);
  const uint32x4_t e0 = vceqq_u32(vld1q_u32(o), vld1q_u32(n));
  const uint32x4_t e1 = vceqq_u32(vld1q_u32(o + 4), vld1q_u32(n + 4));
  const uint32x4_t e2 = vceqq_u32(vld1q_u32(o + 8), vld1q_u32(n + 8));
  const uint32x4_t e3 = vceqq_u32(vld1q_u32(o + 12), vld1q_u32(n + 12));
  // Each word's lane, 0xFF when equal, in word order: bytes 0-7 words 0-7, bytes 8-15 words 8-15.
  const uint8x16_t eq = vcombine_u8(vmovn_u16(vcombine_u16(vmovn_u32(e0), vmovn_u32(e1))),
                                    vmovn_u16(vcombine_u16(vmovn_u32(e2), vmovn_u32(e3))));
  static const uint8_t kWeights[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
  const uint8x16_t ne = vandq_u8(vmvnq_u8(eq), vld1q_u8(kWeights));
  return u32(vaddv_u8(vget_low_u8(ne))) | u32(vaddv_u8(vget_high_u8(ne))) << 8;
}
#endif
// The fields of chunk 'c' whose words differ between 'old' and 'now' (its DeltaChunkSize bytes).
[[gnu::always_inline]] inline u32 ChunkChangedFields(u32 c, const u8 *old, const u8 *now) {
  const u32 words = DeltaChunkSize(c) / 4;
#if defined(__aarch64__)
  const u32 diff = words == 16 && ChunkWordsNeonOn() ? ChunkWordsDiffer16(old, now) : ChunkWordsDiffer(words, old, now);
  if (words == 16 && DeltasVerifyOn()) [[unlikely]] {  // (the scalar compare's mask, under the deltas' verify)
    static uint32_t logged = 0;
    const u32 scalar = ChunkWordsDiffer(words, old, now);
    if (diff != scalar && logged++ < 8)
      RGPU_WARN("[renut] renut_chunk_words_neon: chunk {} mask {:04X}, the scalar compare's {:04X}", c, diff, scalar);
  }
#else
  const u32 diff = ChunkWordsDiffer(words, old, now);
#endif
  if (ChunkFieldOneOn()) {  // pgr4-nx (A/B 573): a chunk of one field (or none) from the small table
    const u32 e = kChunkFieldOneTable.e[c];
    if (!(e & kChunkFieldMulti))
      return (diff & e & 0xFFFFu) ? 1u << (e >> 16) : 0u;
  }
  const ChunkFieldParts &p = kChunkFieldTable.c[c];
  u32 fields = 0;
  for (u32 k = 0; k < p.n; ++k)
    if (diff & p.mask[k])
      fields |= p.field[k];
  return fields;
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
  static const bool on = REXCVAR_GET(renut_word_census);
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
  static const bool on = REXCVAR_GET(renut_chain_word_fields);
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
  static const bool on = REXCVAR_GET(renut_chain_fields_skip);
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
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09): and NFSMW's vertex shader slot in the first chunk (d3d_nfsmw.h), which the delta's VS
// adds to the delta's chunks when it changes (DeviceOf).
static_assert((kImmediatePacketWords.chunks[0] & ((uint64_t(1) << kDeltaHeadChunks) - 1)) == 1,
              "the packet words are all after the float constants (the chain's tail) but the VS slot");
#else
static_assert((kImmediatePacketWords.chunks[0] & ((uint64_t(1) << kDeltaHeadChunks) - 1)) == 0,
              "the packet words are all after the float constants (the chain's tail)");
#endif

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
  static const bool on = REXCVAR_GET(renut_material_census);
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
  static const bool on = REXCVAR_GET(renut_material_classes);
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
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09): NFSMW's private words between the integer constants and its packets (0x2820-0x2CC0, d3d_nfsmw.h):
// the fences (+10376..+10400) and the blocks byte (+10432, ZPass and tiling) in the chunk from 0x2880, read; from 0x2900
// to the chunk before the vertex declaration's (+11408), unread.
constexpr u32 kDeltaPrivateUnreadBegin = 10496, kDeltaPrivateUnreadEnd = 11392;
#else
constexpr u32 kDeltaPrivateUnreadBegin = 10880, kDeltaPrivateUnreadEnd = 11776;
#endif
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
struct DeltaChain {
  ChainMutex mutex;                     // the chain's draws are made and queued in one order
  // The device it follows; none: the next draw rebases. banjo-nx (2026-10-26): atomic so ForgetSnapshotDeltas can
  // tell without the lock that a recorded op's device is not the chain's; written under the lock only.
  std::atomic<const d3d::Device *> device{nullptr};
  uint64_t vs = 0, ps = 0;              // groups whole captures consumed since its last draw: they follow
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
  uint64_t deltas = 0, rebases = 0, bytes = 0, chunks = 0, groups = 0;  // the 10 s report's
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
  // The device at its last draw (the chunks). ssasr-nx (2026-11-27, batch 5 H32): a pointer into a buffer 16 KB
  // longer, placed at each rebase (PlaceDeltaShadow) so that its line of each offset falls in another L1 set than the
  // device's own (the A57's L1 data cache: 32 KB, two ways of 16 KB): the compare loads both lines of an offset.
  alignas(64) u8 shadow_storage[d3d::kDeviceSnapshotSize + 16384];
  u8 *shadow = shadow_storage;
  // bangaio-nx (2026-10-29, banjo_renut_small_captures): each delta is written here, then copied into its capture at its
  // size. The same lines every draw: they stay in the game thread's cache.
  alignas(64) u8 scratch[kDeltaMaxBytes];
};
DeltaChain g_delta;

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
  uint64_t seq = 0;
};
RenderChainState g_render_chain;
uint64_t &g_chain_id = g_render_chain.id, &g_chain_count = g_render_chain.count;
uint64_t &g_chain_vs_dirty = g_render_chain.vs_dirty, &g_chain_ps_dirty = g_render_chain.ps_dirty;
uint64_t &g_chain_seq = g_render_chain.seq;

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
  static const bool on = REXCVAR_GET(renut_capture_give_batch_128);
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
#if defined(NFSMW_MOTOR_BASE)
void NoteWholeCaptureGroups(uint64_t vs, uint64_t ps);  // (defined before CaptureDelta)
#endif
void ClearPending(d3d::Device *device, u32 device_va) {
  // banjo-nx (from sa2-nx) (banjo_renut_snapshot_deltas): the dirty constant groups a whole capture consumes go with the chain's next
  // delta (its callers hold g_delta.mutex when the deltas are on).
  if (device == g_delta.device.load(std::memory_order_relaxed)) {
    MarkUnmarkedGroups(device);  // port 834 (pes13-nx)
    g_delta.vs |= uint64_t(device->m_Pending[0]);
    g_delta.ps |= uint64_t(device->m_Pending[1]);
#if defined(NFSMW_MOTOR_BASE)
    NoteWholeCaptureGroups(g_delta.vs, g_delta.ps);  // nfsmw-nx: past CaptureDelta's compare
#endif
  }
  // ssasr-nx (2026-11-26, batch 4 #2, the PC verify race's 4 misses of chunk +0x4C0): the dirty tags it clears stay
  // marked in the device's slot, so the chain's next delta (MarkedDelta) still compares what they stood for: the
  // Begin*Vertices draws' whole captures (a fifth of the race's draws on the PC) came between two of the chain's.
  // ssasr-nx (2026-11-27, the thread batch F1's fix: the PC guard race's chunk +0x5C0): the chunks those tags stand for
  // were written by the game's own code, which the setter log never sees: copied raw at the chain's next delta.
  if (::ssasr::host50::On(2) && device_va) {
    const u32 slot = native::TouchSlotOf(device_va);
    const uint64_t bits =
        native::TagChunks(uint64_t(device->m_Pending[2]), uint64_t(device->m_Pending[3]), uint64_t(device->m_Pending[4]));
    native::g_touch[slot].chunks |= bits;
    if (slot == native::g_log_slot) [[unlikely]]
      native::g_log_raw |= bits;
  }
  // Port 391: the marks this whole capture consumes still count for the layout guard's window on this device.
  g_layout_guard.Fold(device, uint64_t(device->m_Pending[0]), uint64_t(device->m_Pending[1]));
  native::ClearDeviceMasks(device);  // nfsmw-nx: none cleared in NFSMW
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
  static const bool on = REXCVAR_GET(renut_chain_resume);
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

// banjo-nx (from sa2-nx) (banjo_renut_snapshot_deltas), on the render thread: the device a queued draw reads.
const u8 *DeviceForDraw(const DrawCapture &capture) {
  // pgr4-nx (2026-12-08): the diagnostics' switches (fixed at start) read once a call, not one call each (in the chunks'
  // loop, the word census's) at every draw.
  struct Switches {
    bool word_census, material_key, material_classes;
  };
  // pgr4-nx (2026-12-09, A/B 564): the three from one byte of the switch table (the static's guard and its line were
  // read at every draw), the static only when this half has none.
  Switches sw;
  if (const uint8_t b = ::banjo::renut_gpu::g_draw_switches.v[::banjo::renut_gpu::kDsHandOverCensus]) {
    sw = Switches{(b & 2) != 0, (b & 4) != 0, (b & 8) != 0};
  } else {
    static const Switches sw_slow{WordCensusOn(), MaterialKeyOn(), MaterialClassesOn()};
    sw = sw_slow;
    if (::banjo::renut_gpu::DrawSwitchAllowed(::banjo::renut_gpu::kDsHandOverCensus) &&
        banjo::renut_gpu::g_ab_off_plain != 564)
      ::banjo::renut_gpu::g_draw_switches.v[::banjo::renut_gpu::kDsHandOverCensus] =
          u8(1u | u32(sw.word_census) << 1 | u32(sw.material_key) << 2 | u32(sw.material_classes) << 3);
  }
  if (capture.snapshot == SnapshotKind::Whole) {
    // banjo-nx (2026-10-28, per-draw night, A/B 62): a number of its own, every chunk and field changed (as a replay's
    // first draw): the fast path may take it after the draw before it. The chain's own number stays (its next delta
    // draw is not consecutive with it: every chunk then too). Off half: not a chain draw, as before.
    const u8 *whole = capture.narrowed ? capture.narrow.get() : capture.state.data();  // blur-nx (2026-11-13, #13)
    if (banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 62) {
      g_chain_hint = {};  // not a chain draw (banjo_renut_chain_reuse)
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
        if (DeltasVerifyOn()) [[unlikely]] {
          // Against the draw before's device: the last whole copy's when this follows one, else the chain's.
          ResumeVerify(after_whole && g_resume_verify_have ? g_resume_verify_copy : g_delta_device, whole,
                       after_whole ? "a whole copy after a whole copy:" : "a whole copy after the chain's draw:");
          std::memcpy(g_resume_verify_copy, whole, d3d::kDeviceSnapshotSize);
          g_resume_verify_have = true;
        }
      } else {
        g_chain_hint.changed[0] = g_chain_hint.changed[1] = ~uint64_t(0);
        g_chain_hint.fields = kFieldsAll;
        g_chain_resume.valid = false;
        g_resume_verify_have = false;
      }
      g_chain_resume.last_seq = seq;
    }
    return whole;
  }
  if (capture.snapshot == SnapshotKind::Rebase) {
    std::memcpy(g_delta_device, capture.state.data(), d3d::kDeviceSnapshotSize);
    g_chain_id = (uint64_t(1) << 63) | ++g_chain_count;  // its first draw compares every group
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
  } else {
    const u8 *from = capture.state.data();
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
#if defined(NFSMW_MOTOR_BASE)
    // nfsmw-nx (2026-12-09): the vertex shader, which no chunk carries (DrawCapture::vertex_shader).
    if (std::memcmp(g_delta_device + d3d::kDeviceOffsetVertexShader, &capture.vertex_shader, 4) != 0) {
      std::memcpy(g_delta_device + d3d::kDeviceOffsetVertexShader, &capture.vertex_shader, 4);
      changed_fields |= kFieldShaders;
      g_chain_hint.fields |= kFieldShaders;
      g_chain_hint.changed[0] |= 1;  // its chunk
      h.chunks[0] |= 1;              // and so for the packet and material keys below
    }
#endif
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
  if (DeltasVerifyOn() && ImmediateKeysFirst() && g_immediate_key.valid && ImmediatePacketKeysOn()) {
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
  if (DeltasVerifyOn() && !capture.verify.empty()) {  // M7: the switch first (a latched flag), then the record's line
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
  return g_delta_device;
}

// blur-nx (2026-11-13, #13's fix): a narrowed capture's shaders as the render thread finds them for its draw. One whose
// cache entry is not the one the capture was narrowed for (the guest re-registering a shader in the memory of one a
// queued draw uses) reads registers the capture may have left out: counted, and reported every 10 s.
std::atomic<uint64_t> g_narrow_checked{0}, g_narrow_differ{0};

void NarrowCheckLocked(const DrawCapture &capture, const u8 *device) {
  auto word = [device](u32 offset) {
    u32 v;
    std::memcpy(&v, device + offset, 4);
    return __builtin_bswap32(v);
  };
  const ShaderRecord *vs = FindShaderLocked(word(d3d::kDeviceOffsetVertexShader), RecordKind::VertexShader);
  const ShaderRecord *ps = FindShaderLocked(word(d3d::kDeviceOffsetPixelShader), RecordKind::PixelShader);
  // A shader the draw cannot use (none found, or no cache entry: GetHostShader gives none) reads no register.
  const bool vs_differs = vs && vs->entry && vs->entry != capture.narrow_vs;
  const bool ps_differs = ps && ps->entry && ps->entry != capture.narrow_ps;
  g_narrow_checked.fetch_add(1, std::memory_order_relaxed);
  if (vs_differs || ps_differs)
    g_narrow_differ.fetch_add(1, std::memory_order_relaxed);
}

// ssasr-nx (2026-11-26, batch 4 #1): the render thread's item for a queued draw, a plain function (QueuePrefetchedPlain).
// nfsmw-nx (2026-12-09): its body, for ZPass's two passes too ('give': the capture back to the pool after the draw;
// 'chainless': drawn with no chain hint, so nothing kept from another draw is taken: ZPass's depth-only pass).
void DrawCaptureItem(DrawCapture *capture, bool give, bool chainless);
#if defined(NFSMW_MOTOR_BASE)
REXCVAR_DEFINE_BOOL(nfsmw_zpass, true, "NFSMW-NX",
                    "The block between BeginZPass and EndZPass is drawn twice, as on the Xbox 360: depth only, then "
                    "normally against the finished depth (less shading of what ends up hidden; more render-thread CPU)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// nfsmw-nx (2026-12-09, Deko3D-NFSMW's of 2026-10-19). Between BeginZPass and EndZPass the 360 runs the block twice:
// depth only (but the draws with alpha test, kill or exported depth, drawn normally) and then normally, against the
// finished depth. Here the block's draws are recorded on the render thread (each as a whole copy of its device: the
// chain's deltas are applied as they come) and drawn so at EndZPass, or before any other work (render_thread.h,
// SetBeforeOtherWork). Render thread only.
bool g_zpass_grabando = false;
std::vector<DrawCapture *> g_zpass;
bool ZPassPendiente() {
  return !g_zpass.empty();
}
void VaciarZPassLocked() {
  if (g_zpass.empty())
    return;
  static uint64_t vaciados = 0, dibujos = 0;
  ++vaciados;
  dibujos += g_zpass.size();
  static auto ultimo = std::chrono::steady_clock::now();
  if (const auto ahora = std::chrono::steady_clock::now(); ahora - ultimo >= std::chrono::seconds(10)) {
    ultimo = ahora;
    RGPU_INFO("[nfsmw] ZPass: {} blocks and {} draws drawn twice (depth only, then normally)", vaciados, dibujos);
  }
  SetZPassFirstPassLocked(true);
  for (DrawCapture *capture : g_zpass)
    DrawCaptureItem(capture, false, true);
  SetZPassFirstPassLocked(false);
  for (DrawCapture *capture : g_zpass)
    DrawCaptureItem(capture, true, false);
  g_zpass.clear();
}
// A draw of the block, recorded: its device as it is now (the chain's delta applied), a whole copy of its own.
void GrabarZPass(DrawCapture *capture) {
  const u8 *device = DeviceForDraw(*capture);
  if (capture->snapshot != SnapshotKind::Whole || capture->narrowed) {
    capture->state.assign(device, device + d3d::kDeviceSnapshotSize);
    capture->snapshot = SnapshotKind::Whole;
    capture->narrowed = false;
  }
  g_chain_hint = {};  // drawn twice and in another order: outside the chain
  g_zpass.push_back(capture);
}
#endif

[[gnu::hot]] void RunCaptureItem(void *arg) {
  DrawCapture *capture = static_cast<DrawCapture *>(arg);
#if defined(NFSMW_MOTOR_BASE)
  if (g_zpass_grabando) [[unlikely]] {
    GrabarZPass(capture);
    return;
  }
#endif
  DrawCaptureItem(capture, true, false);
}

void DrawCaptureItem(DrawCapture *capture, bool give, bool chainless) {
  DrawCall call = capture->call;
  if (!capture->vertices.empty())
    call.up_vertices = capture->vertices.data();
  if (!capture->indices.empty())
    call.up_indices = capture->indices.data();
  const u8 *device = DeviceForDraw(*capture);
  if (chainless) [[unlikely]]
    g_chain_hint = {};  // nfsmw-nx (ZPass's depth-only pass): no chain hint, no packet key, nothing kept taken
  // pgr4-nx (2026-12-07, renut_immediate_packet_keys / A/B 478): a chain draw's packet key (its device is the chain's,
  // whose key DeviceForDraw kept), and its packet's lines asked for while the draw's other lines come.
  if (capture->snapshot != SnapshotKind::Whole && ImmediateKeysFirst() && g_chain_hint.seq &&  // (A/B 564)
      g_immediate_key.valid && ImmediatePacketKeysOn() && banjo::renut_gpu::g_ab_off_plain != 478) {
    g_chain_hint.packet_key = ImmediatePacketKeyOf(g_immediate_key.state, call);
    PrefetchHostPacket(g_chain_hint.packet_key);
  }
  const GiveHint give_hint{capture->held, capture->measured, capture->big};  // pgr4-nx (A/B 570): see GiveHint
  if (capture->narrowed)  // blur-nx (2026-11-13, #13's fix)
    NarrowCheckLocked(*capture, device);
  banjo::renut_gpu::CountDrawSource(0);
  // blur-nx (2026-11-10, port 76; its key 215)
  SetReplayStackHeaders(capture->stack_headers.count ? &capture->stack_headers : nullptr);
  if (capture->binding) {  // halo3-nx (2026-11-03): after a replay's, this draw's own
    ApplyBindingLocked(capture->binding);
    // pgr4-nx (A/B 520): left for Fresh to clear when the capture is taken again (the item reads it no more), not a
    // store into the game thread's line at every draw. nfsmw-nx: kept for ZPass's second pass (give false).
    if (give && !(GiveReadonlyOn() && BindingResetOn()))
      capture->binding = 0;
  }
  if (capture->snapshot != SnapshotKind::Whole && ChainConstantsOn()) {
    // banjo-nx (from sa2-nx) (banjo_renut_snapshot_deltas_constants): every constant is the rebuilt device's (no running device).
    const ReplayConstants chain{nullptr, ~uint64_t(0), ~uint64_t(0), &g_chain_vs_dirty, &g_chain_ps_dirty,
                                g_chain_id};
    DrawStateLocked(device, call, &chain);
  } else {
    DrawStateLocked(device, call);
  }
  g_chain_hint = {};  // banjo-nx (from sa2-nx): only for the draw itself
  SetReplayStackHeaders(nullptr);  // blur-nx (2026-11-10, port 76; its key 215)
  if (!give)  // nfsmw-nx (ZPass's first pass): drawn again in the second
    return;
  g_capture_pool.Give(capture, true,  // (port 659: renut_draw_round3_keeps)
                      banjo::renut_gpu::g_ab_off_plain != 570 && ::banjo::renut_gpu::DrawRound3KeepsOn() ? &give_hint : nullptr);
}

void FinishStagedCapture(void *arg);  // ssasr-nx (2026-11-27, the thread batch T1): below, with CaptureDelta
bool StagingOn();                    // (the same)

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
                                      !capture->narrowed && capture->snapshot == SnapshotKind::Delta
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
                                      capture->snapshot == SnapshotKind::Delta ? capture->delta_bytes : 0u);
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
std::atomic<bool> g_twin_holding{false};  // a capture is held (the hook's check without the lock)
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
      NarrowCheckLocked(*a, device_a);
    std::memcpy(image.data(), device_a, image.size());
    const u8 *device_b = DeviceForDraw(*b);
    if (b->narrowed)
      NarrowCheckLocked(*b, device_b);
    banjo::renut_gpu::CountDrawSource(0);
    banjo::renut_gpu::CountDrawSource(0);
    const auto draw = [](DrawCapture *c, const u8 *device) {
      // No chain hint: the second's delta is in the chain's device already, so the first is not the next of the chain's
      // draws, and the second's draw follows a draw of another device image (the reuses then make everything again).
      g_chain_hint = {};
      SetReplayStackHeaders(c->stack_headers.count ? &c->stack_headers : nullptr);
      if (c->binding) {
        ApplyBindingLocked(c->binding);
        c->binding = 0;
      }
      if (c->snapshot != SnapshotKind::Whole && ChainConstantsOn()) {
        const ReplayConstants chain{nullptr, ~uint64_t(0), ~uint64_t(0), &g_chain_vs_dirty, &g_chain_ps_dirty,
                                    g_chain_id};
        DrawStateLocked(device, c->call, &chain);
      } else {
        DrawStateLocked(device, c->call);
      }
      // The constant uploads compare every group at the next draw: the first's draw took the groups the second's delta
      // wrote with the first's values.
      g_chain_vs_dirty = g_chain_ps_dirty = ~uint64_t(0);
      g_chain_hint = {};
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
        c.base_vertex == call.base_vertex && c.start_index == call.start_index && c.tessellation) {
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
  PlaceVertexShader(capture->state.data(), bytes);  // nfsmw-nx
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

// blur-nx (2026-11-13, #13, banjo_renut_deferred_narrow): the float constant registers the bound shader at 'offset' reads,
// as a count from register 0 (its highest one + 1); false when it is neither a renderer record of 'kind' nor an in-place
// shader of 'kind' (FindShaderLocked's order: the record registry, then the in-place shaders), or has no cache entry.
// 'none_ok': a null shader reads none (the pixel shader: the render thread then uses kNoRegisters). 'out': the entry.
bool ShaderRegisters(const u8 *device, u32 offset, RecordKind kind, bool none_ok, u32 &count, uint64_t &groups,
                     const ShaderCacheEntry *&out) {
  const u32 va = (u32(device[offset]) << 24) | (u32(device[offset + 1]) << 16) | (u32(device[offset + 2]) << 8) |
                 u32(device[offset + 3]);
  groups = 0;
  out = nullptr;
  if (!va) {
    count = 0;
    return none_ok;
  }
  RecordKind found;
  const ShaderCacheEntry *entry = nullptr;
  if (records::Lookup(va, &found) && found == kind) {
    const auto *record = GuestPtr<const ShaderRecord>(va);
    if (!record)
      return false;
    entry = record->entry;
  } else if (!InPlaceShaderEntry(va, kind, &entry)) {  // blur-nx (2026-11-13, #13's fix): Blur's shaders
    return false;
  }
  if (!entry)
    return false;
  out = entry;
  // ssasr-nx (2026-11-27, batch 5 H10): the count and groups kept for the last entry of each kind, with its read mask
  // (recomputed when either differs): two lookups a Begin*Vertices draw, the same shaders draw after draw (0.08-0.09 ms
  // a frame in the console tables). Under the chain's lock (CaptureDeferred's callers hold it when the deltas are on).
  struct Memo {
    const ShaderCacheEntry *entry = nullptr;
    uint32_t mask[8] = {};
    u32 count = 0;
    uint64_t groups = 0;
  };
  static Memo memo[2];
  const bool memo_on = ::ssasr::host50::On(::ssasr::host50::H(10)) && DeltasOn();
  Memo &m = memo[kind == RecordKind::PixelShader ? 1 : 0];
  if (memo_on && m.entry == entry && std::memcmp(m.mask, entry->floatConstants, sizeof(m.mask)) == 0) {
    count = m.count;
    groups = m.groups;
    return true;
  }
  count = 0;
  for (int w = 7; w >= 0; --w) {
    if (const u32 bits = entry->floatConstants[w]) {
      count = u32(w) * 32 + 32 - u32(__builtin_clz(bits));
      break;
    }
  }
  // blur-nx (2026-11-13, #53): the 64-byte groups (four registers) holding a register it reads.
  for (u32 w = 0; w < 8; ++w) {
    const u32 bits = entry->floatConstants[w];
    for (u32 g = 0; g < 8; ++g)
      if ((bits >> (4 * g)) & 0xFu) groups |= uint64_t(1) << (w * 8 + g);
  }
  if (memo_on) {  // H10
    m.entry = entry;
    std::memcpy(m.mask, entry->floatConstants, sizeof(m.mask));
    m.count = count;
    m.groups = groups;
  }
  return true;
}

// blur-nx (2026-11-13, #53): the groups of 'groups' (bit g = registers 4g..4g+3, 64 bytes) copied in runs; the bytes.
size_t CopyGroups(u8 *out, const u8 *bytes, u32 base, uint64_t groups) {
  size_t copied = 0;
  while (groups) {
    const u32 first = u32(__builtin_ctzll(groups));
    const uint64_t rest = groups >> first;
    const u32 run = rest == ~uint64_t(0) >> first ? 64 - first : u32(__builtin_ctzll(~rest));
    std::memcpy(out + base + first * 64, bytes + base + first * 64, size_t(run) * 64);
    copied += size_t(run) * 64;
    groups = first + run >= 64 ? 0 : groups & ~((uint64_t(1) << (first + run)) - 1);
  }
  return copied;
}

// The capture of a Begin*Vertices draw: Capture's, with only the float constant registers its shaders read (the
// rest of the device whole); Capture itself when a shader's registers are not known.
DrawCapture *CaptureDeferred(u32 device_va, const DrawCall &call) {
  static std::atomic<int8_t> narrow_on_latch{0};  // port 459: latched without a guard
  const bool narrow_on = ::rex::LatchedFlag(narrow_on_latch, [&] { return bool(REXCVAR_GET(banjo_renut_deferred_narrow)); });
  if (!narrow_on)
    return Capture(device_va, call);
  auto *device = GuestPtr<d3d::Device>(device_va);
  if (!device)
    return nullptr;
  const auto *bytes = reinterpret_cast<const u8 *>(device);
  u32 vs_regs = 0, ps_regs = 0;
  uint64_t vs_groups = 0, ps_groups = 0;
  const ShaderCacheEntry *vs_entry = nullptr, *ps_entry = nullptr;
  if (!ShaderRegisters(bytes, d3d::kDeviceOffsetVertexShaderLive, RecordKind::VertexShader, false, vs_regs, vs_groups,
                       vs_entry) ||
      !ShaderRegisters(bytes, d3d::kDeviceOffsetPixelShader, RecordKind::PixelShader, true, ps_regs, ps_groups,
                       ps_entry))
    return Capture(device_va, call);
  ClearPending(device, device_va);
  DrawCapture *capture = g_capture_pool.TakeBig();  // ssasr-nx (batch 5 N23): its narrow buffer kept
  capture->narrow_vs = vs_entry;  // blur-nx (2026-11-13, #13's fix): checked on the render thread (NarrowCheckLocked)
  capture->narrow_ps = ps_entry;
  if (!capture->narrow)
    capture->narrow.reset(new u8[d3d::kDeviceSnapshotSize]);
  u8 *out = capture->narrow.get();
  static std::atomic<int8_t> poison_latch{0};  // port 459: latched without a guard
  const bool poison = ::rex::LatchedFlag(poison_latch, [&] { return bool(REXCVAR_GET(banjo_renut_deferred_narrow_poison)); });
  if (poison)  // NaNs (0xFF bytes) in every byte left out
    std::memset(out, 0xFF, d3d::kDeviceSnapshotSize);
  // blur-nx (2026-11-13, #54): the device's never-read ranges left out too (the delta chain's narrow map, which
  // banjo_renut_snapshot_deltas_verify checks: the dirty masks, ring pointers and call tables before the fetch
  // constants, the private words 10880-11775); banjo_renut_deferred_narrow_groups: #53's groups, else the prefixes.
  static std::atomic<int8_t> groups_on_latch{0};  // port 459: latched without a guard
  const bool groups_on = ::rex::LatchedFlag(groups_on_latch, [&] { return bool(REXCVAR_GET(banjo_renut_deferred_narrow_groups)); });
  size_t copied = 0;
  std::memcpy(out + kDeltaUnreadEnd, bytes + kDeltaUnreadEnd, kDeltaVertexF - kDeltaUnreadEnd);
  copied += kDeltaVertexF - kDeltaUnreadEnd;
  if (groups_on) {
    copied += CopyGroups(out, bytes, kDeltaVertexF, vs_groups);
    copied += CopyGroups(out, bytes, kDeltaPixelF, ps_groups);
  } else {
    std::memcpy(out + kDeltaVertexF, bytes + kDeltaVertexF, size_t(vs_regs) * 16);
    std::memcpy(out + kDeltaPixelF, bytes + kDeltaPixelF, size_t(ps_regs) * 16);
    copied += size_t(vs_regs + ps_regs) * 16;
  }
  std::memcpy(out + kDeltaTailBegin, bytes + kDeltaTailBegin, kDeltaPrivateUnreadBegin - kDeltaTailBegin);
  std::memcpy(out + kDeltaPrivateUnreadEnd, bytes + kDeltaPrivateUnreadEnd,
              d3d::kDeviceSnapshotSize - kDeltaPrivateUnreadEnd);
  copied += (kDeltaPrivateUnreadBegin - kDeltaTailBegin) + (d3d::kDeviceSnapshotSize - kDeltaPrivateUnreadEnd);
  PlaceVertexShader(out, bytes);  // nfsmw-nx
  capture->narrowed = true;
  capture->snapshot = SnapshotKind::Whole;
  CaptureStackHeaders(bytes, capture->stack_headers);  // blur-nx (2026-11-10, port 76; its key 215)
  if (DeltasVerifyOn())  // M7: off, never assigned this run
    capture->verify.clear();
  capture->call = call;
  SasrtNoteKickStreams(bytes);  // sasrt-nx (2026-12-02, sasrt_renut_kick_stream_copies; nothing when off)
  capture->call.up_vertices = nullptr;
  capture->call.up_indices = nullptr;
  if (DeltasOn()) {  // (the caller holds g_delta.mutex then)
    ++g_delta.narrowed;
    g_delta.narrowed_bytes += copied;
    g_delta.narrowed_prefix_bytes += d3d::kDeviceSnapshotSize - size_t(512 - vs_regs - ps_regs) * 16;  // #13's alone
  }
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

inline uint64_t &DeltaMarksOf(u32 device_va) {
  return native::g_touch[native::TouchSlotOf(device_va)].chunks;
}
// A device of the chain whose marks are a sink (no slot of its own: NewOp takes a slot's).
inline bool DeltaMarksSink(u32 device_va) {
  return native::TouchSlotOf(device_va) >= native::kTouchSlots;
}
// ssasr-nx (2026-11-27, batch 5 H6): inline (a call twice a draw: 0.05-0.09 ms a frame in the console tables).
[[gnu::always_inline]] inline bool MarkedDeltasOn(u32 device_va) {
#if defined(NFSMW_MOTOR_BASE)
  // nfsmw-nx (2026-12-09): the base's TagChunks is Katamari's (its m_Pending bits); NFSMW's own map is MarkedDelta's
  // (NfsmwTagChunks, from the tags its FlushState cleared: NoteFlushedTags). nfsmw_deltas_marcados off: compare all.
  // (12/12/2026: a plain byte read once, not a local static: its guard was an ldar at every call.)
  static int8_t nfsmw_on = -1;
  if (nfsmw_on < 0) [[unlikely]]
    nfsmw_on = REXCVAR_GET(nfsmw_deltas_marcados) ? 1 : 0;
  if (!nfsmw_on)
    return false;
#endif
  return ::ssasr::host50::On(2) && DeltasNarrowOn() &&
         !::ssasr::host50::g_marks_failed.load(std::memory_order_relaxed) &&
         !g_layout_mismatch.load(std::memory_order_relaxed) && DeltaMarksSink(device_va);  // port 391
}
void TakeDeltaMarks(u32 device_va) {
  if (::ssasr::host50::On(2) && DeltaMarksSink(device_va))
    DeltaMarksOf(device_va) = 0;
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
  static const bool on = REXCVAR_GET(renut_stack_headers_fast);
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
[[gnu::cold, gnu::noinline]] void RefreshDrawHot() {
  namespace h50 = ::ssasr::host50;
  static const bool key = REXCVAR_GET(renut_draw_hot_line);
  DrawHot &h = g_draw_hot;
  h.on = key && banjo::renut_gpu::g_ab_off_plain != 606;
  h.fast15 = h50::On(15) && HookFastPathsOn();
  h.marked = h50::On(2) && DeltasNarrowOn() && !h50::g_marks_failed.load(std::memory_order_relaxed) &&
             !g_layout_mismatch.load(std::memory_order_relaxed);
  h.delta_prefetch = DeltaPrefetchOn();
  h.h9 = h50::On(h50::H(9));
  h.verify = h50::VerifyOn();
  h.mark_check = h50::MarkCheckEvery();
  h.inline_ok = h.on && h.fast15;
  static const bool bind4_key = REXCVAR_GET(renut_binding_cache4);
  h.bind4 = bind4_key && !banjo::renut_gpu::H30AbOff(banjo::renut_gpu::g_ab_off_plain, 700);
  {  // renut-ultimate (2026-12-18): 706-716
    const int ab = banjo::renut_gpu::g_ab_off_plain;
    static const bool ahead_key = REXCVAR_GET(renut_chain_line_ahead), copy_key = REXCVAR_GET(renut_capture_copy_ahead),
                      mutex_key = REXCVAR_GET(renut_chain_mutex_latched), line_key = REXCVAR_GET(renut_chain_line_switches),
                      note_key = REXCVAR_GET(renut_drawer_note_hot);
    g_host_round.chain_ahead = ahead_key && !::banjo::renut_gpu::H30AbOff(ab, 706);
    g_host_round.copy_ahead = copy_key && !::banjo::renut_gpu::H30AbOff(ab, 707);
    static const bool probes_key = REXCVAR_GET(renut_binding_probes_relaxed);
    g_host_round.probes_relaxed = probes_key && !::banjo::renut_gpu::H30AbOff(ab, 705);
    const bool fast13 = mutex_key && !::banjo::renut_gpu::H30AbOff(ab, 708) && h50::On(13);
    g_delta.mutex.fast_.store(fast13, std::memory_order_relaxed);
    g_deferred_mutex.fast_.store(fast13, std::memory_order_relaxed);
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
    static const bool r2 = REXCVAR_GET(renut_host_round2);
    HostRoundFlags &r = g_host_round;
    r.binding_known = r2 && !::banjo::renut_gpu::H30AbOff(ab, 724) ? BindingSwitchesNow() : int8_t(-1);
    r.marks_slot = r2 && !::banjo::renut_gpu::H30AbOff(ab, 726);
    r.tags_off = r2 && !::banjo::renut_gpu::H30AbOff(ab, 728) && !native::g_tags_narrow;
    r.stack_first = r2 && !::banjo::renut_gpu::H30AbOff(ab, 730);
    r.dev_from_line = r2 && !::banjo::renut_gpu::H30AbOff(ab, 732);
    r.cap_line = r2 && !::banjo::renut_gpu::H30AbOff(ab, 733);
    // renut-ultimate (2026-12-18): the third round, 735-749
    static const bool r3 = REXCVAR_GET(renut_host_round3);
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
    rex::kernel::g_kernel_fast.off.store((r3 ? 0u : 3u) | (::banjo::renut_gpu::H30AbOff(ab, 745) ? 1u : 0u) | (::banjo::renut_gpu::H30AbOff(ab, 746) ? 2u : 0u),
                                         std::memory_order_relaxed);
    // renut-ultimate (2026-12-18): the fourth round, 750-764
    static const bool r4 = REXCVAR_GET(renut_host_round4);
    r.index_ahead = r4 && !::banjo::renut_gpu::H30AbOff(ab, 753);
    native::g_setter_hot.round4 = uint8_t(r4 && !::banjo::renut_gpu::H30AbOff(ab, 758) ? native::kRound4ListLines : 0);
  }
  render_thread::RefreshPushHot();  // pgr4-nx (2026-12-11, A/B 611): the push's line, at the same time
  h.stack_fast = StackHeadersFastKey() && banjo::renut_gpu::g_ab_off_plain != 609 && h50::On(17) &&
                 StackHeaderModeNow() == 2 && banjo::renut_gpu::g_ab_off_plain != 215;
  h.ready = true;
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
  if (::ssasr::host50::g_marks_failed.load(std::memory_order_relaxed))
    g_draw_hot.marked = false;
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
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-11): on in NFSMW (its known unmarked chunks are kNfsmwUnmarkedBits): a new one is compared from its
// sparse check on rather than turning the marked compare off for the run.
REXCVAR_DEFINE_BOOL(renut_marks_learn, true, "Renut",
#else
REXCVAR_DEFINE_BOOL(renut_marks_learn, false, "Renut",
#endif
                    "Renut's renderer: a chunk the marks' sparse check finds changed with no mark is compared at every "
                    "delta from then on, so the marked compare (ssasr_renut_host50 #2) stays on (past "
                    "renut_marks_learn_most such chunks it goes off as before). Off: one change with no mark turns the marked compare off for the run, as "
                    "before; a game's known unmarked chunks go in ssasr_renut_host50_always_compare. In-run A/B 593")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool MarksLearnOn() {
  static const bool on = REXCVAR_GET(renut_marks_learn);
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
  static const bool on = REXCVAR_GET(renut_delta_out_prefetch_off);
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
  static const bool on = REXCVAR_GET(renut_marks_blind_take);
  return on;
}
bool GroupsUncomparedKey() {
  static const bool on = REXCVAR_GET(renut_groups_uncompared);
  return on;
}
// pgr4-nx (2026-12-10, A/B 601): see QueueDraw's end.
// (e152's balanced A/B, 40 pairs: main thread +0.001 ms (se 0.008): no gain; off by default.)
REXCVAR_DEFINE_BOOL(renut_next_delta_prefetch, false, "Renut",
                    "Renut's renderer: at a draw's end the next draw's delta buffer (four lines) is asked for for "
                    "writing. A hint only. In-run A/B 601")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool NextDeltaPrefetchKey() {
  static const bool on = REXCVAR_GET(renut_next_delta_prefetch);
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
  static const bool on = REXCVAR_GET(renut_fallback_groups_compared);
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
  static const bool key = REXCVAR_GET(renut_setter_shadow_prefetch_off);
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
  native::SyncSetterHot();  // pgr4-nx (2026-12-11, A/B 610): the setter line's copies
  // pgr4-nx (2026-12-11, A/B 612): the drawing device for DeviceAt (the same slot TouchSlotOf gives it, its bytes)
  native::g_setter_hot.dev_slot = slot;
  native::g_setter_hot.dev_bytes = const_cast<u8 *>(bytes);
  native::g_setter_hot.dev_va = device_va;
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

// Port 594 (Theft4-NX U45, ffaa3ac, its t4_marked_tail_compare; made general): the device chunks a port's game changes
// with no setter mark or dirty tag, compared at every marked delta. Theft4's GTA IV writes its viewport chunk (0x3140)
// inline and changes 0x3180 (scissor, shaders, predication) unmarked: every console run lost the marked deltas within
// a minute to the sparse check's miss on one of the two, and compared the whole device at every draw after
// (Lines64DifferMask 8.9 % of its game render thread). The check's warning ("device chunk +N (0xN) changed with no
// mark") names the offsets to list here. Only read chunks are taken (another offset: a warning, left out).
static_assert(kReadTouchBits != ~uint64_t(0), "UINT64_MAX marks the always-compare bits as not read yet");
uint64_t ReadAlwaysCompareBits() {
  const std::string text = REXCVAR_GET(ssasr_renut_host50_always_compare);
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
[[gnu::always_inline]] inline uint64_t AlwaysCompareBits() {
  uint64_t v = g_always_compare_bits.load(std::memory_order_relaxed);
  if (v == UINT64_MAX) [[unlikely]] {
    v = ReadAlwaysCompareBits();  // (a late latch on two threads: the same value)
    g_always_compare_bits.store(v, std::memory_order_relaxed);
  }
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
  return ::rex::LatchedFlag(g_own_declaration_latch,
                            [] { return bool(REXCVAR_GET(renut_marked_deltas_own_declaration)); });
}
// The chunks to count as tagged at this draw.
[[gnu::always_inline]] inline uint64_t OwnDeclarationBits(const u8 *bytes, u32 device_va) {
  if (!OwnDeclarationOn())
    return 0;
  if (g_own_declaration_seen.load(std::memory_order_relaxed))
    return kOwnDeclarationBits;
  u32 word;
  std::memcpy(&word, bytes + d3d::kDeviceOffsetVertexDeclaration, 4);
  if (__builtin_bswap32(word) != device_va + kDeviceOwnDeclarationBegin)
    return 0;
  g_own_declaration_seen.store(true, std::memory_order_relaxed);
  RGPU_INFO("[renut] marked compare: the device's own vertex declaration (SetFVF's) is in use; its chunks are compared "
            "at every draw from now on (renut_marked_deltas_own_declaration)");
  return kOwnDeclarationBits;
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

// Port 594 (BigTheftNX-4 beta 1): a chunk the sparse check found changed with no mark (touch bit 'bit'; the delta that
// found it takes it already). With ssasr_renut_host50_learn_chunks N > 0 it is compared at every delta from now on while
// at most N are learnt; otherwise (or past N) the marked compare goes off for the run, as before. Port 601's own
// declaration chunks first: those are learnt whatever N is.
void MarkMissed(u32 bit, uint64_t marked) {
  if (OwnDeclarationLearn(bit))
    return;
  static const int32_t learn = REXCVAR_GET(ssasr_renut_host50_learn_chunks);  // (a miss is rare: the guard's cost too)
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
[[gnu::always_inline]] inline uint64_t DifferingChunks(uint64_t bits, const u8 *bytes, const u8 *shadow, bool neon) {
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

#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09 night, the game thread's CaptureDelta at 12 %: 43 chunks compared a draw, 3.5 changed): NFSMW's
// own tag map for the marked deltas. Its FlushState (825A40C0; nfsmw_d3d_registros_nativo.cpp, Colectar) sends a
// register only for its dirty bit, so every write the game or a native makes to a register mirror sets that bit; the bit
// says which mirror bytes may have changed:
//   +0x20 bits 63-32 fetch constant 63-b (24 bytes at 0x480); bit 31 the booleans (0x2780, 40 words) and FlushState's own
//         0x2CB0; bits 29-14 group 0x2000 (0x2CC0 + 4 (29-b))
//   +0x28 bits 63-43 group 0x2100 (0x2D0C), 42-38 0x2180 (0x2D60), 37-26 0x2200 (0x2D74), 25-5 0x2280 (0x2DA4)
//   +0x30 bits 63-26 group 0x2300 (0x2DF8), 25-18 0x2380 (0x2E90)
// Any other bit (planes, streams, shader load, unknown) stands for every taggable chunk. A read chunk not wholly inside
// those mirrors (the private words: shaders, streams, textures, the declaration, the fences; the edges of the bool block
// and of the packets) is compared at every delta, as before. The sparse check (ssasr_renut_host50_mark_check) still
// compares everything now and then; a miss there is learnt (ssasr_renut_host50_learn_chunks) or turns this off.
struct NfsmwTagTables {
  uint64_t w20[64] = {}, w28[64] = {}, w30[64] = {};
  uint64_t taggable = 0;  // every chunk wholly inside a mirror (a tag's chunks never leave it)
};
constexpr uint64_t NfsmwWholeChunks(u32 begin, u32 end) {  // the touch bits of the 64-byte chunks inside [begin, end)
  uint64_t bits = 0;
  for (u32 at = (begin + 63) & ~63u; at + 64 <= end; at += 64)
    bits |= native::TouchBit(at);
  return bits;
}
constexpr NfsmwTagTables MakeNfsmwTagTables() {
  NfsmwTagTables t{};
  t.taggable = (NfsmwWholeChunks(0x480, 0x780) | NfsmwWholeChunks(0x2780, 0x2820) | NfsmwWholeChunks(0x2CC0, 0x2EB0)) &
               kReadTouchBits;
  const auto mirror = [](u32 at, u32 size) { return native::TouchBits(at, size); };
  for (u32 b = 0; b < 64; ++b) {
    uint64_t c20, c28, c30;
    if (b >= 32)
      c20 = mirror(0x480 + (63 - b) * 24, 24);
    else if (b == 31)
      c20 = mirror(0x2780, 160) | mirror(0x2CB0, 8);
    else if (b >= 14 && b <= 29)
      c20 = mirror(0x2CC0 + (29 - b) * 4, 4);
    else
      c20 = t.taggable;
    if (b >= 43)
      c28 = mirror(0x2D0C + (63 - b) * 4, 4);
    else if (b >= 38)
      c28 = mirror(0x2D60 + (42 - b) * 4, 4);
    else if (b >= 26)
      c28 = mirror(0x2D74 + (37 - b) * 4, 4);
    else if (b >= 5)
      c28 = mirror(0x2DA4 + (25 - b) * 4, 4);
    else
      c28 = t.taggable;
    if (b >= 26)
      c30 = mirror(0x2DF8 + (63 - b) * 4, 4);
    else if (b >= 18)
      c30 = mirror(0x2E90 + (25 - b) * 4, 4);
    else
      c30 = t.taggable;
    t.w20[b] = c20 & t.taggable;
    t.w28[b] = c28 & t.taggable;
    t.w30[b] = c30 & t.taggable;
  }
  return t;
}
constexpr NfsmwTagTables kNfsmwTags = MakeNfsmwTagTables();
constexpr uint64_t kNfsmwAlwaysBits = kReadTouchBits & ~kNfsmwTags.taggable;
static_assert(std::popcount(kNfsmwTags.taggable) >= 15, "the fetch, bool and packet chunks are taggable");
// nfsmw-nx (2026-12-11 night, the gas station: MarkedDelta 23 % of the game thread, nearly all of it comparing the
// untaggable chunks with the shadow at every draw, their lines a miss each): NFSMW's layer (nfsmw_motor/nfsmw_d3d.h
// Dispositivo) now marks the chunks it writes, as the base's setters do. false: the untaggable chunks are compared only
// when marked, tagged, in ssasr_renut_host50_always_compare or learnt (renut_marks_learn) from the sparse check.
REXCVAR_DEFINE_BOOL(nfsmw_marcados_siempre, false, "NFSMW",
                    "NFSMW's marked deltas: the chunks its tag map does not cover compared at every draw (true, as "
                    "before). false: only when marked by its layer, tagged, listed or learnt (renut_marks_learn), plus "
                    "the 9 the game writes with no mark, always")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// nfsmw-nx (2026-12-11 morning): the untaggable chunks the game itself writes with no mark (recompiled code and the
// D3D's own stores: nothing hooked marks them). The night's run with renut_marks_learn learned exactly these 9, all
// before the race, and its 9th turned the marked compare off for the rest of the run (kMarksLearnedMost is 8), so that
// run compared the whole device at every draw (Heritage's start 28.1 fps; with these listed, nfsmw_336, 29.0). Compared
// at every draw from the start instead (as
// ssasr_renut_host50_always_compare would), with nfsmw_marcados_siempre = false.
constexpr uint64_t kNfsmwUnmarkedBits = (native::TouchBit(0x2880) | native::TouchBit(0x28C0) | native::TouchBit(0x2C80) |
                                         native::TouchBit(0x2F40) | native::TouchBit(0x30C0) | native::TouchBit(0x3100) |
                                         native::TouchBit(0x3180) | native::TouchBit(0x3200) | native::TouchBit(0x3280) |
                                         native::TouchBit(0x2E80)) &
                                        kReadTouchBits;
// (0x2E80: learned at the race's first frame in the morning's run with the 9 listed, nfsmw_336.)
static_assert(std::popcount(kNfsmwUnmarkedBits) == 10, "NFSMW's unmarked chunks are read touch chunks");
[[gnu::always_inline]] inline uint64_t NfsmwAlwaysBits() {
  // (12/12/2026: zero-initialised static, set once: no guard, so no ldar at every marked delta.)
  static uint64_t bits = 0;
  if (bits == 0) [[unlikely]]
    bits = REXCVAR_GET(nfsmw_marcados_siempre) ? kNfsmwAlwaysBits : kNfsmwUnmarkedBits;
  return bits;
}
// The tags NFSMW's FlushState cleared since the last delta (NoteFlushedTags), as NoteFlushedConstantGroups' groups.
std::atomic<uint64_t> g_flushed_tags[3] = {};
// nfsmw-nx (2026-12-12): FlushState's notes and the delta that takes them run on the same thread (the game's D3D calls
// are the main thread's): there a plain load and store, not the exclusive pair (ldxr/stxr) of fetch_or and exchange,
// five of them a draw (MarkedDelta's hot loop in the gas station's profile). The first thread to come owns them; any
// other one ever seen turns the exclusive pair back on for the rest of the run.
std::atomic<const void *> g_flushed_owner{nullptr};
std::atomic<bool> g_flushed_shared{false};
[[gnu::always_inline]] inline bool FlushedOneThread() {
  const void *const me = __builtin_thread_pointer();
  const void *owner = g_flushed_owner.load(std::memory_order_relaxed);
  if (owner == me) [[likely]]
    return !g_flushed_shared.load(std::memory_order_relaxed);
  if (owner == nullptr && g_flushed_owner.compare_exchange_strong(owner, me, std::memory_order_relaxed))
    return !g_flushed_shared.load(std::memory_order_relaxed);
  if (!g_flushed_shared.exchange(true, std::memory_order_relaxed)) {
    static std::atomic<uint64_t> frames{0};
    const uint64_t n = frames.fetch_add(1, std::memory_order_relaxed) + 1;
    if ((n & (n - 1)) == 0)  // 1, 2, 4, 8...
      RGPU_INFO("[nfsmw] FlushState's notes from a second thread: fetch_or and exchange for the rest of the frame "
                "({} frames so far)",
                n);
  }
  return false;
}
[[gnu::always_inline]] inline uint64_t TakeFlushed(std::atomic<uint64_t> &bits, bool one_thread) {
  if (one_thread) {
    const uint64_t v = bits.load(std::memory_order_relaxed);
    if (v)
      bits.store(0, std::memory_order_relaxed);
    return v;
  }
  return bits.load(std::memory_order_relaxed) ? bits.exchange(0, std::memory_order_relaxed) : 0;
}
[[gnu::always_inline]] inline void AddFlushed(std::atomic<uint64_t> &bits, uint64_t w, bool one_thread) {
  if (one_thread)
    bits.store(bits.load(std::memory_order_relaxed) | w, std::memory_order_relaxed);
  else
    bits.fetch_or(w, std::memory_order_relaxed);
}
// nfsmw-nx (2026-12-11 morning): the bits FlushState (nfsmw_d3d_registros_nativo.cpp, Colectar) flushes as register
// mirrors: +0x20 63-31 and 29-14, +0x28 63-5, +0x30 63-18. The others (planes, streams, shader loads) name no mirror
// FlushState sends, and the private words they stand for are outside the taggable chunks (marked, listed in
// kNfsmwUnmarkedBits or learnt), yet each counted as every taggable chunk (~21) at its delta. With
// nfsmw_etiquetas_solo_espejos they count for nothing; the sparse check (and renut_marks_learn) still catches a chunk
// one of them changed.
REXCVAR_DEFINE_BOOL(nfsmw_etiquetas_solo_espejos, true, "NFSMW",
                    "NFSMW's marked deltas: only the dirty bits FlushState flushes as register mirrors name chunks; "
                    "the others (planes, streams, shader loads) no longer stand for every taggable chunk. false: as "
                    "before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
constexpr uint64_t kNfsmwMirrors20 = 0xFFFFFFFF80000000ull | 0x3FFFC000ull, kNfsmwMirrors28 = ~uint64_t(0x1F),
                   kNfsmwMirrors30 = ~uint64_t(0x3FFFF);
[[gnu::always_inline]] inline uint64_t NfsmwTagChunks(uint64_t w20, uint64_t w28, uint64_t w30) {
  static int8_t mirrors_only = -1;  // (12/12/2026: a plain byte read once, not a guarded local static)
  if (mirrors_only < 0) [[unlikely]]
    mirrors_only = REXCVAR_GET(nfsmw_etiquetas_solo_espejos) ? 1 : 0;
  if (mirrors_only) {
    w20 &= kNfsmwMirrors20;
    w28 &= kNfsmwMirrors28;
    w30 &= kNfsmwMirrors30;
  }
  uint64_t chunks = 0;
  for (uint64_t m = w20; m; m &= m - 1)
    chunks |= kNfsmwTags.w20[std::countr_zero(m)];
  for (uint64_t m = w28; m; m &= m - 1)
    chunks |= kNfsmwTags.w28[std::countr_zero(m)];
  for (uint64_t m = w30; m; m &= m - 1)
    chunks |= kNfsmwTags.w30[std::countr_zero(m)];
  return chunks;
}
uint64_t ChangedConstantGroups(u8 *shadow, const u8 *bytes, u32 base, uint64_t marked, uint64_t forced);
extern uint64_t g_whole_vs, g_whole_ps;
#endif
// pgr4-nx (2026-12-10, renut_marks_learn): a chunk the sparse check found changed with no mark, compared from now on.
[[gnu::cold, gnu::noinline]] void LearnMarkMiss(u32 bit, uint64_t marks) {
  g_marks_learned |= uint64_t(1) << bit;
  g_delta.learned = g_marks_learned;  // (the chain's copy: under its lock, as this)
  const int learned = std::popcount(g_marks_learned);
  static const int most = REXCVAR_GET(renut_marks_learn_most);
  RGPU_WARN("[renut] renut_marks_learn: device chunk +{} (0x{:X}) changed with no mark (marks {:016X}): compared at "
            "every marked delta from now on ({} chunks learned of {}){}. For the game's toml: "
            "ssasr_renut_host50_always_compare = \"{}\"",
            kTouchBit.at[bit], kTouchBit.at[bit], marks, learned, most,
            learned > most ? "; too many: the marked compare is off for the rest of the run" : "",
            marked_compare::ListText(AlwaysCompareBits() | g_marks_learned, kTouchBit.at));
  if (learned > most)
    ::ssasr::host50::g_marks_failed.store(true, std::memory_order_relaxed);
}

[[gnu::hot]] void MarkedDelta(u32 device_va, d3d::Device *device, const u8 *bytes, DrawCapture *capture) {
  namespace h50 = ::ssasr::host50;
  // ssasr-nx (2026-11-27, batch 5 N16): the delta's buffer (grown only: the pooled capture's last delta and more) fetched
  // for writing while the chunks are compared: the render thread read it last, on another core, and the push's release
  // (stlr) waits for every store before it, these misses among them. Up to 512 bytes (a delta is ~460 on average).
  if (g_delta.out_prefetch) {  // pgr4-nx (2026-12-10, A/B 594): N16, decided at the chain's rebase
    const u8 *const out_data = capture->state.data();
    const size_t ahead = std::min<size_t>(capture->state.capacity(), 512);
    for (size_t k = 0; k < ahead; k += 64)
      __builtin_prefetch(out_data + k, 1);
  }
  DeltaChain &c = g_delta;
  const bool neon = NeonCompareOn();
  // renut-ultimate (A/B 726): the drawing device's touch slot from the setter line (PlaceDeltaShadow's, cleared when a
  // device is made at its address), not the touch map's lookup: the same slot.
  const native::SetterHot &sh = native::g_setter_hot;
  uint64_t &marks = g_host_round.marks_slot && device_va && device_va == sh.dev_va ? native::g_touch[sh.dev_slot].chunks
                                                                                  : DeltaMarksOf(device_va);
  const uint64_t touched = marks & kReadTouchBits;
  marks = 0;
#if defined(NFSMW_MOTOR_BASE)
  // nfsmw-nx: the tags its FlushState cleared since the last delta and those still pending, through NFSMW's map; the
  // chunks no tag covers, always.
  const bool one_thread = FlushedOneThread();
  const uint64_t tag_states = TakeFlushed(g_flushed_tags[0], one_thread) | uint64_t(device->m_Pending[2]),
                 tag_fetch = TakeFlushed(g_flushed_tags[1], one_thread) | uint64_t(device->m_Pending[3]),
                 tag_misc = TakeFlushed(g_flushed_tags[2], one_thread) | uint64_t(device->m_Pending[4]);
  const uint64_t tagged = (NfsmwTagChunks(tag_states, tag_fetch, tag_misc) | NfsmwAlwaysBits()) & kReadTouchBits;
#else
  const uint64_t tag_states = uint64_t(device->m_Pending[2]), tag_fetch = uint64_t(device->m_Pending[3]),
                 tag_misc = uint64_t(device->m_Pending[4]);
  const uint64_t tagged = (native::TagChunks(tag_states, tag_fetch, tag_misc, g_host_round.tags_off) & kReadTouchBits) |
                          OwnDeclarationBits(bytes, device_va);  // port 601; renut-ultimate (A/B 728): tags_off
#endif
  const uint64_t vs = c.vs | uint64_t(device->m_Pending[0]);
  const uint64_t ps = c.ps | uint64_t(device->m_Pending[1]);
  c.vs = c.ps = 0;
  native::ClearDeviceMasks(device);  // nfsmw-nx: none cleared in NFSMW
  const bool blind = c.blind;  // pgr4-nx (A/B 596): #45, or the key, decided at the chain's rebase
  const uint64_t blind_take = blind ? touched : 0;
  const uint64_t always = AlwaysCompareBits();  // port 594 (ssasr_renut_host50_always_compare)
  const uint64_t learned = c.learned;  // pgr4-nx (2026-12-10, renut_marks_learn: 0 with it off)
  const uint64_t compare = ((tagged | touched | always) & ~blind_take) | learned;
  uint64_t take = blind_take | DifferingChunks(compare, bytes, c.shadow, neon);
  // The check: the chunks nothing named compared too (each a change the marks missed: taken, and counted).
  // pgr4-nx (A/B 606): the period, the verify switch and the count from the draw's line (QueueDraw read it)
  DrawHot &hot = g_draw_hot;
  const bool hot_on = hot.on;
  const int every = hot_on ? hot.mark_check : h50::MarkCheckEvery();
  u32 &marked_count = hot_on ? hot.marked_deltas : g_marked_deltas;
  const bool check = g_capture_full_check || (hot_on ? hot.verify : h50::VerifyOn()) ||
                     (every > 0 && ++marked_count >= u32(every));
  if (check) {
    marked_count = 0;
    if (h50::CensusOn())
      h50::Add(h50::kMarkChecks);
    const uint64_t missed =
        DifferingChunks(kReadTouchBits & ~(tagged | touched | always | learned), bytes, c.shadow, neon);
    for (uint64_t m = missed; m; m &= m - 1) {
      if (c.learn && !h50::VerifyOn())  // pgr4-nx (2026-12-10): compared from now on, the marks kept on
        LearnMarkMiss(u32(std::countr_zero(m)), tagged | touched);
      else
        MarkMissed(u32(std::countr_zero(m)), tagged | touched);  // port 594 (its own learning, ports 594 / 601)
    }
    take |= missed;
    if (missed)
      DrawHotMarksFailed();  // pgr4-nx (A/B 606): LearnMarkMiss or MarksMissed may have turned the marks off
  }
  if (h50::CensusOn())
    h50::NoteTags(tag_states, tag_fetch, tag_misc, take & ~touched);  // N13
#if defined(NFSMW_MOTOR_BASE)
  // nfsmw-nx: the constant groups as the compare-all path takes them (the forced groups of a whole capture uncompared;
  // ChangedConstantGroups updates the shadow itself).
  const bool groups_compared = true;
  const uint64_t vs_take = ChangedConstantGroups(c.shadow, bytes, kDeltaVertexF, vs, g_whole_vs);
  const uint64_t ps_take = ChangedConstantGroups(c.shadow, bytes, kDeltaPixelF, ps, g_whole_ps);
  g_whole_vs = g_whole_ps = 0;
#else
  const bool groups_compared = c.groups_compared;  // pgr4-nx (A/B 597): #5, decided at the chain's rebase
  const uint64_t vs_take = groups_compared ? ChangedGroups(vs, bytes, c.shadow, kDeltaVertexF, neon) : vs;
  const uint64_t ps_take = groups_compared ? ChangedGroups(ps, bytes, c.shadow, kDeltaPixelF, neon) : ps;
#endif
  // The delta at its size, written in place: the header, the chunks in their order, the groups (the vertex shader's
  // first, each stage's from group 0: ForEachGroupRun's order, which the render thread reads).
  u32 chunk_bytes = u32(std::popcount(take & ~kTouchBit.short_bits)) * kDeltaUnitBytes;
  for (uint64_t m = take & kTouchBit.short_bits; m; m &= m - 1)
    chunk_bytes += DeltaChunkSize(kTouchBit.chunk[std::countr_zero(m)]);
  const u32 groups = u32(std::popcount(vs_take) + std::popcount(ps_take));
  const u32 size = u32(sizeof(DeltaHeader)) + chunk_bytes + groups * kDeltaUnitBytes;
  // Grown only, never shrunk: resize fills what it adds with zeros a byte at a time (seen in the console profile),
  // and nothing reads a delta capture's size (the header says what follows; HeldBytes counts the capacity).
  auto &out = capture->state;
  NoteGrow(kGrowMarked, out.capacity(), size);  // ssasr-nx (the malloc census)
  GrowWithRoom(out, size, 2048);
  if (out.size() < size)  // renut-ultimate (A/B 748): to its capacity at once, so later deltas fill no zeros
    out.resize(g_host_round.lazy_resize ? out.capacity() : size);
  u8 *const begin = out.data();
  u8 *to = begin + sizeof(DeltaHeader);
  DeltaHeader h{};
  for (uint64_t m = take; m; m &= m - 1) {
    const u32 b = u32(std::countr_zero(m));
    const u32 at = kTouchBit.at[b], i = kTouchBit.chunk[b];
    if (!((kTouchBit.short_bits >> b) & 1)) [[likely]] {
      std::memcpy(c.shadow + at, bytes + at, kDeltaUnitBytes);
      std::memcpy(to, bytes + at, kDeltaUnitBytes);
      to += kDeltaUnitBytes;
    } else {
      const u32 csize = DeltaChunkSize(i);
      std::memcpy(c.shadow + at, bytes + at, csize);
      std::memcpy(to, bytes + at, csize);
      to += csize;
    }
    h.chunks[i / 64] |= uint64_t(1) << (i % 64);
  }
  for (const auto [dirty, base] : {std::pair{vs_take, kDeltaVertexF}, std::pair{ps_take, kDeltaPixelF}}) {
    // In group order (bit 63 - group: the highest bit first), as ForEachGroupRun gives them.
    for (uint64_t m = dirty; m;) {
      const u32 group = u32(std::countl_zero(m));
      const u32 at = base + group * kDeltaUnitBytes;
      std::memcpy(to, bytes + at, kDeltaUnitBytes);
      if (groups_compared)
        std::memcpy(c.shadow + at, bytes + at, kDeltaUnitBytes);
      to += kDeltaUnitBytes;
      m &= ~(uint64_t(1) << (63 - group));
    }
  }
  h.vs = vs_take;
  h.ps = ps_take;
  std::memcpy(begin, &h, sizeof(h));
  capture->snapshot = SnapshotKind::Delta;
  capture->delta_bytes = size;  // pgr4-nx (A/B 519)
  ++c.deltas;
  c.bytes += size;
  const u32 chunks = u32(std::popcount(take));
  c.chunks += chunks;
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
  static const bool on = REXCVAR_GET(prototype_stage_const_prefetch);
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
[[gnu::hot]] void MarkedStage(u32 device_va, d3d::Device *device, const u8 *bytes, DrawCapture *capture) {
  namespace h50 = ::ssasr::host50;
  if (h50::On(h50::N(16)) && !h50::On(h50::N(60))) {  // MarkedDelta's N16 (N60 asked for these lines a draw ago)
    const u8 *const out_data = capture->state.data();
    const size_t ahead = std::min<size_t>(capture->state.capacity(), 512);
    for (size_t k = 0; k < ahead; k += 64)
      __builtin_prefetch(out_data + k, 1);
  }
  DeltaChain &c = g_delta;
  uint64_t &marks = DeltaMarksOf(device_va);
  const uint64_t touched = marks & kReadTouchBits;
  marks = 0;
  const uint64_t st = uint64_t(device->m_Pending[2]), ft = uint64_t(device->m_Pending[3]),
                 mt = uint64_t(device->m_Pending[4]);  // (N18's census reads them after the clear below)
  const uint64_t tagged =
      (native::TagChunks(st, ft, mt) & kReadTouchBits) | OwnDeclarationBits(bytes, device_va);  // port 601
  const uint64_t vs = c.vs | uint64_t(device->m_Pending[0]);
  const uint64_t ps = c.ps | uint64_t(device->m_Pending[1]);
  c.vs = c.ps = 0;
  native::ClearDeviceMasks(device);  // nfsmw-nx: none cleared in NFSMW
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
[[gnu::hot]] void CompareAllStage(d3d::Device *device, const u8 *bytes, DrawCapture *capture) {
  DeltaChain &c = g_delta;
  const uint64_t vs = c.vs | uint64_t(device->m_Pending[0]);
  const uint64_t ps = c.ps | uint64_t(device->m_Pending[1]);
  c.vs = c.ps = 0;
  native::ClearDeviceMasks(device);  // nfsmw-nx: none cleared in NFSMW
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
        MarkMissed(b, sh.marked);  // port 594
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
          MarkMissed(b, sh.marked);  // port 594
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

#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09): the groups NFSMW's FlushState cleared (NoteFlushedConstantGroups), gathered without the chain's
// lock (a FlushState with no draw after it may come from another thread) and taken by the next delta under it.
std::atomic<uint64_t> g_flushed_vs{0}, g_flushed_ps{0};
uint64_t g_whole_vs = 0, g_whole_ps = 0;  // ChangedConstantGroups' forced groups (under the chain's lock)
void NoteWholeCaptureGroups(uint64_t vs, uint64_t ps) {
  g_whole_vs |= vs;
  g_whole_ps |= ps;
}

// nfsmw-nx (2026-12-09, the first console runs: 76 groups a delta, CaptureDelta and DeviceForDraw 10 % and 20 % of their
// threads in the city): NFSMW marks far more groups than it changes. The marked groups that differ from the chain's
// shadow, which they then update; the shadow's groups are the render thread's device's (both whole at a rebase, both
// given the same groups since), so an equal group is already there. Bit 63 is group 0 (ForEachGroupRun's order).
// The groups pending at a whole capture go uncompared (`forced`): that draw may have pushed a value the game then set
// back, which the shadow's equal group would hide from the next delta's draw.
uint64_t ChangedConstantGroups(u8 *shadow, const u8 *bytes, u32 base, uint64_t marked, uint64_t forced) {
  forced &= marked;
  ForEachGroupRun(forced, [&](u32 first, u32 count) {
    const u32 at = base + first * kDeltaUnitBytes;
    std::memcpy(shadow + at, bytes + at, count * kDeltaUnitBytes);
  });
  uint64_t changed = forced;
  marked &= ~forced;
  ForEachGroupRun(marked, [&](u32 first, u32 count) {
    for (u32 done = 0; done < count;) {
      const u32 n = std::min<u32>(count - done, 32);  // Lines64DifferMask's most
      const u32 at = base + (first + done) * kDeltaUnitBytes;
      for (uint32_t differ = banjo::renut_gpu::Lines64DifferMask(bytes + at, shadow + at, n); differ;
           differ &= differ - 1) {
        const u32 k = u32(std::countr_zero(differ));
        std::memcpy(shadow + at + k * kDeltaUnitBytes, bytes + at + k * kDeltaUnitBytes, kDeltaUnitBytes);
        changed |= uint64_t(1) << (63 - (first + done + k));
      }
      done += n;
    }
  });
  return changed;
}
#endif

[[gnu::hot]] DrawCapture *CaptureDelta(u32 device_va, const DrawCall &call) {
  // renut-ultimate (A/B 737): the drawing device's bytes from the setter line (the same address), not GuestPtr's base.
  auto *device = g_host_round.dev_capture && device_va && device_va == native::g_setter_hot.dev_va
                     ? reinterpret_cast<d3d::Device *>(native::g_setter_hot.dev_bytes)
                     : GuestPtr<d3d::Device>(device_va);
  if (!device)
    return nullptr;
  DeltaChain &c = g_delta;
#if defined(NFSMW_MOTOR_BASE)
  {
    const bool one_thread = FlushedOneThread();  // nfsmw-nx (2026-12-12): see FlushedOneThread
    c.vs |= TakeFlushed(g_flushed_vs, one_thread);
    c.ps |= TakeFlushed(g_flushed_ps, one_thread);
  }
#endif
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
  if (!c.skip_guard.load(std::memory_order_relaxed) && g_layout_guard.period != 0) {  // (A/B 712)
    const layout_guard::Result r =
        g_layout_guard.Note(device, reinterpret_cast<const u8 *>(device) + kDeltaVertexF,
                            c.vs | uint64_t(device->m_Pending[0]), c.ps | uint64_t(device->m_Pending[1]));
    if (r != layout_guard::Result::kNone) [[unlikely]]
      LayoutGuardReport(r);
  }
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
  std::memcpy(&capture->vertex_shader, bytes + d3d::kDeviceOffsetVertexShaderLive, 4);  // nfsmw-nx (a copy in the base)
  // sasrt-nx (2026-12-02, sasrt_renut_kick_stream_copies; nothing when off). pgr4-nx (2026-12-10): called only when the
  // key is on (DeltaChain::kick_notes, set at each rebase; a rebase calls it either way), not at every capture: a call
  // into draw.cpp and its static's guard that only returned (0.3 % of the main game thread with SasrtKickNotesOn's).
  if (c.kick_notes || rebase)
    SasrtNoteKickStreams(bytes);
  // ssasr-nx (2026-11-28, the heavy scenes' host top 10): with Blur's fix off (the defaults) the call only cleared the
  // count (60 ns a draw on the console): done here, the call skipped. The same set either way.
  static int stack_mode = 0;
  const bool stack_fast = g_draw_hot.stack_fast;
  if (!(stack_fast && g_host_round.stack_first) && !stack_mode) [[unlikely]]  // renut-ultimate (A/B 730): not read
    stack_mode = StackHeaderModeNow();                                     // on the fast path, which never uses it
  if (stack_fast) {
    // pgr4-nx (2026-12-11, A/B 609): CaptureStackHeaders' mode 2 test (a guest stack address: 0x7xxxxxxx), its
    // switches from the draw's line
    u32 w[5];
    std::memcpy(w, bytes + d3d::kDeviceOffsetRenderTargets, 16);
    std::memcpy(w + 4, bytes + d3d::kDeviceOffsetDepthStencil, 4);
    u32 any = 0;
    for (const u32 v : w)
      any |= u32((__builtin_bswap32(v) >> 28) == 7u);
    if (!any)
      capture->stack_headers.count = 0;
    else
      CaptureStackHeaders(bytes, capture->stack_headers);
  } else if (stack_mode == 1 && ::ssasr::host50::On(17))
    capture->stack_headers.count = 0;
  else
    CaptureStackHeaders(bytes, capture->stack_headers);  // blur-nx (2026-11-10, port 76; its key 215)
  const int8_t staging_line = c.staging.load(std::memory_order_relaxed);  // renut-ultimate (A/B 711)
  const bool staging = staging_line >= 0 ? staging_line > 0 : StagingOn();  // ssasr-nx (the thread batch T1): the submit worker owns the shadow
  if (rebase) {
    // The chain's first draw (or a frame's): the whole device, which the render thread takes as its own.
    native::ClearDeviceMasks(device);  // nfsmw-nx: none cleared in NFSMW
    TakeDeltaMarks(device_va);  // ssasr-nx (2026-11-26, batch 4 #2): the shadow is the whole device now
    NoteGrow(kGrowRebase, capture->state.capacity(), d3d::kDeviceSnapshotSize);  // ssasr-nx (the malloc census)
    capture->state.assign(bytes, bytes + d3d::kDeviceSnapshotSize);
    PlaceVertexShader(capture->state.data(), bytes);  // nfsmw-nx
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
    } else {
      std::memcpy(c.shadow, bytes, d3d::kDeviceSnapshotSize);
    }
    c.device.store(device, std::memory_order_relaxed);
    c.vs = c.ps = 0;
#if defined(NFSMW_MOTOR_BASE)
    g_whole_vs = g_whole_ps = 0;  // the shadow is the whole device again
#endif
    capture->snapshot = SnapshotKind::Rebase;
    ++c.rebases;
    c.bytes += d3d::kDeviceSnapshotSize;
  } else if (c.marked && MarkedDeltasHot(g_draw_hot, device_va)) {  // pgr4-nx (A/B 593): c.marked; (A/B 606)
    if (staging)
      MarkedStage(device_va, device, bytes, capture);  // ssasr-nx (the thread batch T1)
    else
      MarkedDelta(device_va, device, bytes, capture);  // ssasr-nx (2026-11-26, batch 4 #2-#6, #43-#45)
  } else if (staging) {
    CompareAllStage(device, bytes, capture);  // ssasr-nx (the thread batch T1)
  } else {
#if defined(NFSMW_MOTOR_BASE)
    const uint64_t vs =
        ChangedConstantGroups(c.shadow, bytes, kDeltaVertexF, c.vs | uint64_t(device->m_Pending[0]), g_whole_vs);
    const uint64_t ps =
        ChangedConstantGroups(c.shadow, bytes, kDeltaPixelF, c.ps | uint64_t(device->m_Pending[1]), g_whole_ps);
    g_whole_vs = g_whole_ps = 0;
#else
    const uint64_t vs = c.vs | uint64_t(device->m_Pending[0]);
    const uint64_t ps = c.ps | uint64_t(device->m_Pending[1]);
#endif
    c.vs = c.ps = 0;
    native::ClearDeviceMasks(device);  // nfsmw-nx: none cleared in NFSMW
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
  // pgr4-nx (2026-12-10, the game thread's host code): the chain's copy of the latched switch (set at its rebase, on its
  // first line), not the render thread's switch table through the GOT at every capture (0.3 % of the main thread).
  if (c.verify) {
    capture->verify.assign(bytes, bytes + d3d::kDeviceSnapshotSize);
    PlaceVertexShader(capture->verify.data(), bytes);  // nfsmw-nx
  }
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

#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-09): BeginZPass / EndZPass (src/nfsmw_motor/borrados.cpp). Not a draw: the render thread draws what
// it recorded first (both passes), then starts or stops recording.
void QueueZPass(u32 device_va, bool begin) {
  static const bool activo = [] {
    if (!REXCVAR_GET(nfsmw_zpass))
      return false;
    render_thread::SetBeforeOtherWork(&ZPassPendiente, &VaciarZPassLocked, &RunCaptureItem);
    return true;
  }();
  if (!activo)
    return;
  FlushDeferredVertices(device_va);
  render_thread::Queue([begin] { g_zpass_grabando = begin; });
}
#endif

// nfsmw-nx (2026-12-09, docs/motor-base-plan.md): NFSMW's FlushState (its layer's: src/nfsmw_motor/dibujos.cpp) clears
// the device's masks before the draw is captured, as the game's own does when it uploads the groups they mark; those
// groups follow the chain's next delta, as whole captures' do (DeltaChain::vs / ps).
void NoteFlushedConstantGroups(uint64_t vs, uint64_t ps) {
  // No lock (a FlushState a draw): gathered for CaptureDelta, which takes them under the chain's.
  const bool one_thread = FlushedOneThread();  // nfsmw-nx (2026-12-12): see FlushedOneThread
  if (vs)
    AddFlushed(g_flushed_vs, vs, one_thread);
  if (ps)
    AddFlushed(g_flushed_ps, ps, one_thread);
}
// nfsmw-nx (2026-12-09 night): the dirty tags (m_Pending words 2-4) the same FlushState cleared, for MarkedDelta's
// NfsmwTagChunks. No lock, as above.
void NoteFlushedTags(uint64_t w20, uint64_t w28, uint64_t w30) {
  const bool one_thread = FlushedOneThread();  // nfsmw-nx (2026-12-12): see FlushedOneThread
  if (w20)
    AddFlushed(g_flushed_tags[0], w20, one_thread);
  if (w28)
    AddFlushed(g_flushed_tags[1], w28, one_thread);
  if (w30)
    AddFlushed(g_flushed_tags[2], w30, one_thread);
}
#if defined(NFSMW_MOTOR_BASE)
// nfsmw-nx (2026-12-12, the gas station: MarkedDelta 12.7 % of the game thread, a fifth of it on the 64-byte loads of
// the chunks it compares, its own prefetches issued right before them): at the draw's entry (nfsmw_motor/dibujos.cpp,
// before FlushState), the lines of the chunks compared at every marked delta (the unmarked ones, the always-compared and
// the learnt: a fixed set), in the device and in the shadow. Hints only (PRFM: no read, no fault, nothing changes).
REXCVAR_DEFINE_BOOL(nfsmw_precarga_trozos, true, "NFSMW",
                    "At the start of each draw the device chunks the marked delta always compares are prefetched (hints; changes "
                    "nothing). false = no prefetch")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
int8_t g_precarga_trozos = -1;  // the key read once (a plain byte: a local static's guard is an ldar at every draw)
void PrefetchAlwaysChunks(u32 device_va) {
  if (g_precarga_trozos < 0) [[unlikely]]
    g_precarga_trozos = REXCVAR_GET(nfsmw_precarga_trozos) ? 1 : 0;
  if (g_precarga_trozos == 0 || !g_delta.marked)
    return;
  const u8 *device = GuestPtr<const u8>(device_va);
  if (!device)
    return;
  const u8 *shadow = g_delta.shadow;  // (read outside the chain's lock: a hint's address only)
  const uint64_t bits = (NfsmwAlwaysBits() | AlwaysCompareBits()) & kReadTouchBits;
  for (uint64_t m = bits; m; m &= m - 1) {
    const u32 at = kTouchBit.at[std::countr_zero(m)];
    __builtin_prefetch(device + at);
    if (shadow)
      __builtin_prefetch(shadow + at);
  }
}
#endif

void SnapshotDeltasNewFrame() {
  RefreshDrawHot();  // pgr4-nx (2026-12-11, A/B 606): the draw's switches, once a frame (the Swap)
#if defined(NFSMW_MOTOR_BASE)
  // nfsmw-nx (2026-12-12): FlushedOneThread's owner chosen again each frame (nfsmw_374: a second thread during the boot's
  // loading turned the exclusive pair on for the whole run). The frame's first draw rebases the chain, so a note lost
  // when a second thread starts mid-frame lasts that frame at most.
  g_flushed_owner.store(nullptr, std::memory_order_relaxed);
  g_flushed_shared.store(false, std::memory_order_relaxed);
#endif
  if (!DeltasOn())
    return;
  std::lock_guard lock(g_delta.mutex);
  g_delta.device.store(nullptr, std::memory_order_relaxed);  // the frame's first draw rebases: whatever went wrong lasts a frame at most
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
  g_delta.device.store(nullptr, std::memory_order_relaxed);
  g_layout_guard.Restart(device);  // port 391: the masks went to a command buffer, which the guard does not see
  g_delta.skip_guard.store(0, std::memory_order_relaxed);  // renut-ultimate (A/B 712): looked at again
}

std::string SnapshotDeltaReport() {
  if (!DeltasOn())
    return {};
  uint64_t deltas, rebases, bytes, chunks, groups, whole, narrowed, narrowed_bytes, narrowed_prefix, cross;
  {
    std::lock_guard lock(g_delta.mutex);
    whole = g_delta.whole;
    g_delta.whole = 0;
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
      g_deferred_vertex_draws.exchange(0, std::memory_order_relaxed),
      double(g_deferred_vertex_bytes.exchange(0, std::memory_order_relaxed)) / 1024.0);
  if (DeferredChainOn())  // blur-nx (2026-11-13, #51)
    line += fmt::format("; Begin*Vertices deltas in the chain (banjo_renut_deferred_chain), {} draws of another device "
                        "made whole while one waited", cross);
  line += DrawerCensus();  // blur-nx (2026-11-13, M-31)
  line += WordCensusReport();  // pgr4-nx (2026-12-07, renut_word_census: off)
  if (MaterialKeyOn() || MaterialClassesOn())
    line += MaterialCensusReport();  // pgr4-nx (2026-12-07, renut_material_census: off)
  // pgr4-nx (2026-12-07, renut_chain_word_fields, A/B 485): the deltas whose fields the words narrowed.
  if (const uint64_t wd = g_word_fields_deltas.exchange(0, std::memory_order_relaxed))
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
[[gnu::hot]] void QueueDraw(u32 device_va, const DrawCall &call, u32 up_vertex_bytes, u32 up_index_bytes) {
  if (g_host_round.chain_ahead)  // renut-ultimate (A/B 706): the lock's line, for writing, while the looks below run
    __builtin_prefetch(&g_delta, 1);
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
  if (!((hot.on ? hot.fast15 : h50::On(15) && HookFastPathsOn()) && RecordedVerticesNoneFor(device_va) &&
        DeferredOf(device_va).load(std::memory_order_relaxed) == 0))  // (see FlushDeferredVertices)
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
  const bool cross = deltas && g_delta.deferred_device && g_delta.deferred_device != device_va;
  if (cross)
    ++g_delta.cross;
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
  if (call.up_vertices) {
    NoteGrow(kGrowUpVertices, capture->vertices.capacity(), up_vertex_bytes);  // ssasr-nx (the malloc census)
    GrowWithRoom(capture->vertices, up_vertex_bytes, 1024);
    if (g_host_round.copy_ahead)  // renut-ultimate (A/B 707)
      PrefetchLinesForWrite(capture->vertices.data(), up_vertex_bytes);
    capture->vertices.assign(call.up_vertices, call.up_vertices + up_vertex_bytes);
  }
  if (call.up_indices) {
    NoteGrow(kGrowUpIndices, capture->indices.capacity(), up_index_bytes);
    GrowWithRoom(capture->indices, up_index_bytes, 1024);
    if (g_host_round.copy_ahead && capture->indices.capacity() >= up_index_bytes)  // renut-ultimate (A/B 707)
      PrefetchLinesForWrite(capture->indices.data(), up_index_bytes);
    capture->indices.assign(call.up_indices, call.up_indices + up_index_bytes);
  }
  // renut-ultimate (A/B 732): the drawing device's bytes from the setter line (the same address), not GuestPtr's base.
  const native::SetterHot &sh = native::g_setter_hot;
  const u8 *const device_bytes = g_host_round.dev_from_line && device_va && device_va == sh.dev_va
                                     ? sh.dev_bytes : GuestPtr<const u8>(device_va);
  if (const auto *guest_device = device_bytes) {
    u32 vs_word;
    std::memcpy(&vs_word, guest_device + d3d::kDeviceOffsetVertexShaderLive, 4);
    // ssasr-nx (2026-11-27, batch 5 H9): the answer kept for the vertex shader of the draw before while no binding
    // changed since (the generation read before the lookup: a change during it shows at the next draw). Under the
    // chain's lock (the draw hook's), as is the cache.
    static u32 cached_vs = 0, cached_id = 0, cached_gen = ~0u;
    const u32 vs = __builtin_bswap32(vs_word);
    if (hot.on) {
      // pgr4-nx (2026-12-11, A/B 606): H9 from the draw's line: its switch, its generation (raised beside
      // g_last_binding_gen, NoteDrawBindingsChanged) and its kept answer (the statics below are the off half's).
      DrawHot &h = g_draw_hot;
      if (h.h9) {
        const u32 gen = h.binding_gen.load(std::memory_order_relaxed);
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
            std::atomic_thread_fence(std::memory_order_acquire);
            h.cached_id[k] = LastBindingOfProbes(vs, g_host_round.probes_relaxed, g_host_round.binding_known, true);  // (705, 724)
            h.cached_vs[k] = vs;
          }
        } else if (vs != h.cached_vs[0]) {
          std::atomic_thread_fence(std::memory_order_acquire);
          h.cached_id[0] = LastBindingOfProbes(vs, g_host_round.probes_relaxed, g_host_round.binding_known, true);  // (705, 724)
          h.cached_vs[0] = vs;
        }
        capture->binding = h.cached_id[k];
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

void QueueDeferredDraw(u32 device_va, const DrawCall &call, const u8 *scratch, u32 bytes,
                       const u8 *index_scratch, u32 index_bytes) {
  NoteDrawer(device_va);  // blur-nx (2026-11-13, M-31's census)
  FlushDeferredVertices(device_va);
  RunReadyCallbacks();
  // banjo-nx (2026-10-20, from futari-nx, banjo_renut_deferred_chain): a Begin*Vertices draw of the chain too. Made under
  // the chain's lock and queued by FlushDeferredVertices under it as well, before any other draw of the device is made
  // (every hook flushes its device's deferred draw first), so the render thread still applies the chain in order. A
  // recorded op made meanwhile (NewOp: ForgetSnapshotDeltas) only makes the next capture a whole one, queued after this
  // draw. A draw that will not be queued (no scratch) stays a whole capture outside the chain.
  // blur-nx (2026-11-13, #51): not while another device's delta waits (then a whole capture below, outside the chain).
  // pgr4-nx (2026-12-09, the 20 ms goal; A/B 543): with banjo_renut_deferred_chain on, A/B 543's off half makes the whole
  // capture below as before (decided here, where the draw is captured; FlushDeferredVertices takes the chain's lock for
  // either kind while the key is on, so both kinds are queued in order).
  if (DeltasOn() && DeferredChainOn() && scratch && banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) != 543) {
    std::unique_lock<ChainMutex> chain(g_delta.mutex);
    if (g_delta.deferred_device && g_delta.deferred_device != device_va) {
      ++g_delta.cross;  // blur-nx (2026-11-13, #51): the whole capture below
    } else {
      {
        std::lock_guard lock(g_deferred_mutex);
        auto it = g_deferred.find(device_va);
        if (it != g_deferred.end()) {
          // One not flushed (FlushDeferredVertices above queued it, so none is expected): dropped as the original
          // replaced it; its delta never reaches the render thread, so the chain rebases.
          it->second.capture->staged = false;  // ssasr-nx (the thread batch T1): never finished, never queued
          g_capture_pool.Give(it->second.capture);
          g_deferred.erase(it);
          DeferredOf(device_va).fetch_sub(1, std::memory_order_acq_rel);  // blur-nx (2026-11-17)
          g_deferred_count.store(g_deferred.size(), std::memory_order_release);
          g_delta.device.store(nullptr, std::memory_order_relaxed);
        }
      }
      g_capture_big_next = true;  // ssasr-nx (batch 5 N23): under the chain's lock, read by CaptureDelta
      g_capture_full_check = true;  // pgr4-nx (A/B 543): every read chunk compared
      DrawCapture *capture = CaptureDelta(device_va, call);
      g_capture_big_next = false;
      g_capture_full_check = false;
      if (!capture)
        return;
      std::lock_guard lock(g_deferred_mutex);
      if (!g_deferred.count(device_va))
        DeferredOf(device_va).fetch_add(1, std::memory_order_acq_rel);  // blur-nx (2026-11-17)
      g_deferred[device_va] = {capture, scratch, bytes, index_scratch, index_bytes};
      g_deferred_count.store(g_deferred.size(), std::memory_order_release);
      g_delta.deferred_device = device_va;  // blur-nx (2026-11-13, #51): cleared when FlushDeferredVertices queues it
      return;
    }
  }
  DrawCapture *capture = nullptr;
  {
    // banjo-nx (from sa2-nx) (banjo_renut_snapshot_deltas): a whole capture (queued later than made: outside the chain), whose dirty
    // constant groups ClearPending hands to the chain's next delta.
    std::unique_lock<ChainMutex> chain;
    if (DeltasOn())
      chain = std::unique_lock<ChainMutex>(g_delta.mutex);
    capture = CaptureDeferred(device_va, call);  // blur-nx (2026-11-13, #13): Capture unless narrowed
    if (DeltasOn())
      ++g_delta.whole;
  }
  if (!capture)
    return;
  if (!scratch) {
    g_capture_pool.Give(capture);
    return;
  }
  std::lock_guard lock(g_deferred_mutex);
  if (!g_deferred.count(device_va))
    DeferredOf(device_va).fetch_add(1, std::memory_order_acq_rel);  // blur-nx (2026-11-17)
  DeferredDraw &slot = g_deferred[device_va];
  g_capture_pool.Give(slot.capture);  // one not flushed (the original replaced it the same way)
  slot = {capture, scratch, bytes, index_scratch, index_bytes};
  g_deferred_count.store(g_deferred.size(), std::memory_order_release);
}

void FlushDeferredVertices(u32 device_va) {
  FlushRecordedVertices(device_va);
  // banjo-nx (2026-10-20, from sa2-nx): none waiting, no lock. blur-nx (2026-11-17, blur_renut_flush_fast_local): none of
  // this device's (the find below looks for nothing else).
  static std::atomic<int8_t> local_latch{0};  // port 459: latched without a guard
  const bool local = ::rex::LatchedFlag(local_latch, [&] { return bool(REXCVAR_GET(blur_renut_flush_fast_local)); });
  // ssasr-nx (2026-11-27, the host follow-up): relaxed loads (were acquire: an LDAR at every hook, ~20 % of QueueDraw's
  // console samples on its three): a count read as 0 skips, one read otherwise takes the locks below, which order the
  // map; acquire never made the count fresher.
  if (HookFastPathsOn() && (local ? DeferredOf(device_va).load(std::memory_order_relaxed) == 0
                                  : g_deferred_count.load(std::memory_order_relaxed) == 0))
    return;
  // banjo-nx (2026-10-20, from futari-nx, banjo_renut_deferred_chain): a chain draw is queued under the chain's lock
  // (taken before the deferred map's, as QueueDeferredDraw takes them), so no draw of the chain is made or queued between.
  std::unique_lock<ChainMutex> chain;
  if (DeltasOn() && DeferredChainOn())
    chain = std::unique_lock<ChainMutex>(g_delta.mutex);
  DeferredDraw deferred;
  {
    std::lock_guard lock(g_deferred_mutex);
    auto it = g_deferred.find(device_va);
    if (it == g_deferred.end())
      return;
    deferred = std::move(it->second);
    g_deferred.erase(it);
    DeferredOf(device_va).fetch_sub(1, std::memory_order_acq_rel);  // blur-nx (2026-11-17)
    g_deferred_count.store(g_deferred.size(), std::memory_order_release);
  }
  NoteGrow(kGrowDeferred, deferred.capture->vertices.capacity(), deferred.bytes);  // ssasr-nx (the malloc census)
  GrowWithRoom(deferred.capture->vertices, deferred.bytes, 8192);
  if (g_host_round.copy_ahead)  // renut-ultimate (A/B 707)
    PrefetchLinesForWrite(deferred.capture->vertices.data(), deferred.bytes);
  deferred.capture->vertices.assign(deferred.scratch, deferred.scratch + deferred.bytes);
  if (deferred.index_scratch && deferred.index_bytes) {
    if (g_host_round.index_ahead && deferred.capture->indices.capacity() >= deferred.index_bytes)  // (A/B 753)
      PrefetchLinesForWrite(deferred.capture->indices.data(), deferred.index_bytes);
    deferred.capture->indices.assign(deferred.index_scratch, deferred.index_scratch + deferred.index_bytes);
  }
  // blur-nx (2026-11-13, #52's census): the vertex bytes the flush copies (a scratch ring could leave them in place).
  // ssasr-nx (2026-11-27, batch 5 H38): a census: a load and a store (the A57 has no LSE: a fetch_add is an exclusive
  // pair); a lost count between two threads is a census's error.
  g_deferred_vertex_bytes.store(g_deferred_vertex_bytes.load(std::memory_order_relaxed) + deferred.bytes +
                                    deferred.index_bytes,
                                std::memory_order_relaxed);
  g_deferred_vertex_draws.store(g_deferred_vertex_draws.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  QueueCapture(deferred.capture);
  if (chain.owns_lock() && g_delta.deferred_device == device_va)
    g_delta.deferred_device = 0;  // blur-nx (2026-11-13, #51): its delta queued; the chain is free for any device
}

void QueueClear(u32 device_va, u32 flags, const ClearRect *rect, const float color[4], float depth,
                u32 stencil) {
  {  // renut-ultimate (2026-12-18, A/B 749): QueueDraw's inline first looks of the two hooks' fast paths
    const DrawHot &hot = DrawHotNow();
    if (!(g_host_round.inline_rc && hot.inline_ok && RecordedVerticesNoneFor(device_va) &&
          DeferredOf(device_va).load(std::memory_order_relaxed) == 0))
      FlushDeferredVertices(device_va);
    if (!(g_host_round.inline_rc && g_delta.ready_inline.load(std::memory_order_relaxed) && CallbacksWaitingNone()))
      RunReadyCallbacks();
  }
  const auto *device = GuestPtr<const u8>(device_va);
  if (!device)
    return;
  DrawCapture *args = g_capture_pool.Take();  // banjo-nx (2026-10-19): pooled, see DrawCapture
  // blur-nx (2026-11-13, #55): the target words and the viewport the clear reads, not the whole device.
  ReadResolveTargets(device, args->resolve_targets);
  ReadClearViewport(device, args->clear_viewport);
  args->has_rect = rect != nullptr;
  args->rect = rect ? *rect : ClearRect{};
  std::memcpy(args->color, color, sizeof(args->color));
  args->flags = flags;
  args->depth = depth;
  args->stencil = stencil;
  CaptureStackHeaders(device, args->stack_headers);  // blur-nx (2026-11-10, port 76; its key 215)
  render_thread::Queue([args] {
    SetReplayStackHeaders(args->stack_headers.count ? &args->stack_headers : nullptr);
    ClearTargetsLocked(args->resolve_targets, args->clear_viewport, args->flags,
                       args->has_rect ? &args->rect : nullptr, args->color, args->depth, args->stencil);
    SetReplayStackHeaders(nullptr);
    g_capture_pool.Give(args, true);
  });
}

#if defined(NFSMW_MOTOR_BASE)
void NotarResolveLuminancia(uint32_t textura_va);  // nfsmw_motor/lecturas_resueltas.cpp
#endif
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
namespace {
constexpr u32 kMostHeldClears = 16;
struct HeldClears {
  u32 device_va = 0;
  u32 count = 0;
  DrawCapture *args[kMostHeldClears]{};
  // Port 796, second form: the resolves that passed are held too, and a strip next to a held one of the same source, flags and
  // destination (its offset the same) is joined to it: one resolve of the union, the same pixels.
  u32 copies = 0;
  DrawCapture *copy[kMostHeldClears]{};
};
std::mutex g_held_clears_mutex;
HeldClears g_held_clears;                       // under g_held_clears_mutex
std::atomic<bool> g_held_clears_armed{false};   // a clear is held (the hook's check without the lock)
thread_local bool t_held_clears_push = false;   // this thread pushes a held clear or a resolve that may pass them
std::atomic<uint64_t> g_resolve_clears_held{0}, g_resolve_clears_passed{0}, g_resolve_clear_flushes{0}, g_resolves_joined{0},
    g_resolve_clears_joined{0};

// The render thread's item of a resolve (or, without a destination, of its clear alone).
void PushResolve(DrawCapture *args) {
  render_thread::Queue([args] {
    SetReplayStackHeaders(args->stack_headers.count ? &args->stack_headers : nullptr);
#if defined(NFSMW_MOTOR_BASE)
    TapadosFijarVP(args->vp_ok ? args->vp : nullptr, args->vp_vista);
#endif
    ResolveTargetsLocked(args->resolve_targets, args->flags, args->has_rect ? &args->rect : nullptr,
                         args->dest_texture_va, args->has_dest_format ? &args->dest_format : nullptr,
                         args->dest_x, args->dest_y, args->dest_level, args->dest_slice,
                         args->has_color ? args->color : nullptr, args->depth, args->stencil);
#if defined(NFSMW_MOTOR_BASE)
    TapadosFijarVP(nullptr);
#endif
    SetReplayStackHeaders(nullptr);
    g_capture_pool.Give(args, true);
  });
}

bool JoinClear(DrawCapture &held, const DrawCapture &next);  // port 797 (below)

// The held clears queued, in their order (render_thread's third before-push hook, and below).
void FlushHeldClears() {
  if (!g_held_clears_armed.load(std::memory_order_relaxed) || t_held_clears_push)
    return;
  std::lock_guard lock(g_held_clears_mutex);
  HeldClears &h = g_held_clears;
  if (!h.count && !h.copies)
    return;
  g_held_clears_armed.store(false, std::memory_order_release);
  // Port 797: the held clears joined, each strip to the one before it when they are next to each other (renut_resolve_clear_joins)
  static const bool clear_joins_key = REXCVAR_GET(renut_resolve_clear_joins);
  u32 clears = h.count;
  if (clear_joins_key && banjo::renut_gpu::g_ab_off_plain != 622 && h.count > 1) {
    clears = 1;
    for (u32 i = 1; i < h.count; ++i) {
      if (JoinClear(*h.args[clears - 1], *h.args[i])) {
        g_capture_pool.Give(h.args[i]);  // (this thread's give-back)
        g_resolve_clears_joined.fetch_add(1, std::memory_order_relaxed);
      } else {
        h.args[clears++] = h.args[i];
      }
    }
  }
  t_held_clears_push = true;
  for (u32 i = 0; i < h.copies; ++i)  // the held resolves first (joined ones as one), in their order
    PushResolve(h.copy[i]);
  for (u32 i = 0; i < clears; ++i)
    PushResolve(h.args[i]);
  t_held_clears_push = false;
  h = {};
  g_resolve_clear_flushes.fetch_add(1, std::memory_order_relaxed);
}

bool RectsApart(const ClearRect &a, const ClearRect &b) {
  return a.x2 <= b.x1 || b.x2 <= a.x1 || a.y2 <= b.y1 || b.y2 <= a.y1;
}

// Port 797: the held clear 'next' joined to the held clear 'held' (both without a destination): the same targets, flags, values and
// stack headers, its rect the next strip across or down. The union is one rect, cleared with the same values.
bool JoinClear(DrawCapture &held, const DrawCapture &next) {
  if (held.dest_texture_va || next.dest_texture_va || held.flags != next.flags || !held.has_rect || !next.has_rect ||
      held.has_color != next.has_color || std::memcmp(held.color, next.color, sizeof(held.color)) != 0 ||
      std::memcmp(&held.depth, &next.depth, sizeof(held.depth)) != 0 || held.stencil != next.stencil ||
      std::memcmp(held.resolve_targets, next.resolve_targets, sizeof(held.resolve_targets)) != 0 ||
      held.stack_headers.count != next.stack_headers.count ||
      std::memcmp(&held.stack_headers, &next.stack_headers, sizeof(held.stack_headers)) != 0)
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
bool JoinResolve(DrawCapture &held, const DrawCapture &next) {
  if (held.dest_texture_va != next.dest_texture_va || !held.dest_texture_va || held.flags != next.flags ||
      held.dest_level != next.dest_level || held.dest_slice != next.dest_slice || !held.has_rect || !next.has_rect ||
      held.has_dest_format != next.has_dest_format ||
      (held.has_dest_format && std::memcmp(&held.dest_format, &next.dest_format, sizeof(held.dest_format)) != 0) ||
      std::memcmp(held.resolve_targets, next.resolve_targets, sizeof(held.resolve_targets)) != 0 ||
      held.dest_x - held.rect.x1 != next.dest_x - next.rect.x1 || held.dest_y - held.rect.y1 != next.dest_y - next.rect.y1)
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
}  // namespace

void QueueResolve(u32 device_va, u32 flags, const ClearRect *source_rect, u32 dest_texture_va,
                  i32 dest_x, i32 dest_y, u32 dest_level, u32 dest_slice,
                  const float clear_color[4], float clear_depth, u32 clear_stencil) {
  {  // renut-ultimate (2026-12-18, A/B 749): QueueDraw's inline first looks of the two hooks' fast paths
    const DrawHot &hot = DrawHotNow();
    if (!(g_host_round.inline_rc && hot.inline_ok && RecordedVerticesNoneFor(device_va) &&
          DeferredOf(device_va).load(std::memory_order_relaxed) == 0))
      FlushDeferredVertices(device_va);
    if (!(g_host_round.inline_rc && g_delta.ready_inline.load(std::memory_order_relaxed) && CallbacksWaitingNone()))
      RunReadyCallbacks();
  }
  const auto *device = GuestPtr<const u8>(device_va);
  if (!device)
    return;
  // Port 796: may this resolve pass the held clears (its rect apart from all of theirs, the same device)? And may it hold its own?
  static const bool hold_key = [] {
    const bool on = REXCVAR_GET(renut_resolve_clears_held);
    if (on)
      render_thread::SetBeforePushHook3(&FlushHeldClears, &g_held_clears_armed);
    return on;
  }();
  bool passes = false;
  // (in-run A/B 620: its off half holds nothing, as before the port)
  if (hold_key && banjo::renut_gpu::g_ab_off_plain != 620 && source_rect && source_rect->x2 > source_rect->x1 &&
      source_rect->y2 > source_rect->y1) {
    std::lock_guard lock(g_held_clears_mutex);
    const HeldClears &h = g_held_clears;
    passes = (h.count == 0 || h.device_va == device_va) && h.count < kMostHeldClears;
    for (u32 i = 0; passes && i < h.count; ++i)
      passes = RectsApart(*source_rect, h.args[i]->rect);
  }
  if (!passes)
    FlushHeldClears();  // (the push below would do it too: here before this resolve's capture reads anything)
  // The destination header as it is now: the game often builds it on the
  // stack (as for recorded resolves).
  DrawCapture *args = g_capture_pool.Take();  // banjo-nx (2026-10-19): pooled, see DrawCapture
  // blur-nx (2026-11-13, M-35): the eight target words the resolve reads, not the whole device (12.9 KB a resolve on the
  // Game Master); args->state is left as the pool had it (not read).
  ReadResolveTargets(device, args->resolve_targets);
  args->has_rect = source_rect != nullptr;
  args->rect = source_rect ? *source_rect : ClearRect{};
  args->has_color = clear_color != nullptr;
  if (clear_color)
    std::memcpy(args->color, clear_color, sizeof(args->color));
  const auto *header = GuestPtr<const d3d::BaseTexture>(dest_texture_va);
  args->has_dest_format = header != nullptr;
  if (header)
    args->dest_format = header->Format;
#if defined(NFSMW_MOTOR_BASE)
  NotarResolveLuminancia(dest_texture_va);  // nfsmw-nx (lecturas_resueltas.h: LuminanciaAlDia)
#endif
  args->flags = flags;
  args->dest_texture_va = dest_texture_va;
  args->dest_x = dest_x;
  args->dest_y = dest_y;
  args->dest_level = dest_level;
  args->dest_slice = dest_slice;
  args->depth = clear_depth;
  args->stencil = clear_stencil;
  CaptureStackHeaders(device, args->stack_headers);  // blur-nx (2026-11-10, port 76; its key 215)
#if defined(NFSMW_MOTOR_BASE)
  // nfsmw-nx (2026-12-09, nfsmw_tapados): a depth resolve may be the scene's; a colour resolve that clears its depth
  // after may be the road reflection's or a cube face's (the view the game asked about since the last one).
  args->vp_vista = (flags & 7) == 4 ? 0 : (flags & 0x200) ? tapados::VistaDelBorrado() : -1;
  args->vp_ok = args->vp_vista >= 0 && tapados::LeerVP(args->vp_vista, args->vp);
#endif
  if (!passes) {
    PushResolve(args);
    return;
  }
  // Port 796: this resolve goes before the held clears; a clear of its own is held with them (a capture of its own: the targets,
  // rect and values as now, no destination: the renderer clears and copies nothing).
  DrawCapture *held = nullptr;
  if (flags & 0x300) {
    held = g_capture_pool.Take();
    ReadResolveTargets(device, held->resolve_targets);
    held->has_rect = true;
    held->rect = *source_rect;
    held->has_color = args->has_color;
    std::memcpy(held->color, args->color, sizeof(held->color));
    held->has_dest_format = false;
    held->flags = flags;
    held->dest_texture_va = 0;
    held->dest_x = held->dest_y = 0;
    held->dest_level = held->dest_slice = 0;
    held->depth = clear_depth;
    held->stencil = clear_stencil;
    held->stack_headers = args->stack_headers;  // (the surfaces the game described on its stack, as for the resolve)
#if defined(NFSMW_MOTOR_BASE)
    // nfsmw-nx (2026-12-18): the clear brings the view too (a pooled capture keeps the last one's); the depth is reduced
    // once a frame a view, whichever of the two runs first.
    held->vp_vista = args->vp_vista;
    held->vp_ok = args->vp_ok;
    std::memcpy(held->vp, args->vp, sizeof(held->vp));
#endif
    args->flags = flags & ~0x300u;
  }
  g_resolve_clears_passed.fetch_add(1, std::memory_order_relaxed);
  {
    // Port 796, second form: the resolve held as well, joined to a held one of the same kind next to it (renut_resolve_joins); a
    // group is joined only while no other held resolve writes its destination texture, so no write passes another of the same place.
    static const bool joins_key = REXCVAR_GET(renut_resolve_joins);
    const bool joins = joins_key && banjo::renut_gpu::g_ab_off_plain != 621;  // (in-run A/B 621: the off half joins nothing)
    std::unique_lock lock(g_held_clears_mutex);
    HeldClears &h = g_held_clears;
    bool joined = false;
    if (joins && h.copies) {
      DrawCapture &last_same = *h.copy[h.copies - 1];
      for (u32 i = 0; i < h.copies && !joined; ++i) {
        DrawCapture &c = *h.copy[i];
        if (c.dest_texture_va != args->dest_texture_va)
          continue;
        bool alone = true;  // the only held resolve into this texture
        for (u32 j = 0; j < h.copies; ++j)
          alone = alone && (j == i || h.copy[j]->dest_texture_va != args->dest_texture_va);
        joined = alone && JoinResolve(c, *args);
      }
      (void)last_same;
    }
    if (joined) {
      g_capture_pool.Give(args);  // (the game thread's give-back: Give(.., true) is the render thread's own list)
      g_resolves_joined.fetch_add(1, std::memory_order_relaxed);
    } else if (h.copies < kMostHeldClears && (joins || h.copies)) {
      // held (behind any held resolve: a resolve never passes another one)
      h.device_va = device_va;
      h.copy[h.copies++] = args;
    } else if (!h.copies) {  // (not joining, none held: pushed now, ahead of the held clears, as the first form did)
      lock.unlock();
      t_held_clears_push = true;
      PushResolve(args);
      t_held_clears_push = false;
      lock.lock();
    } else {  // (no room: everything held goes first, then this one)
      lock.unlock();
      FlushHeldClears();
      PushResolve(args);
      lock.lock();
    }
    if (h.copies)
      g_held_clears_armed.store(true, std::memory_order_release);
  }
  if (held) {
    std::lock_guard lock(g_held_clears_mutex);
    HeldClears &h = g_held_clears;
    h.device_va = device_va;
    h.args[h.count++] = held;
    g_held_clears_armed.store(true, std::memory_order_release);
    const uint64_t n = g_resolve_clears_held.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == 1 || n % 20000 == 0)
      RGPU_INFO("[renut] renut_resolve_clears_held: {} clears made after the resolves that followed them ({} resolves passed held "
                "clears, {} joined to the one before, {} clears joined, {} flushes)", n,
                g_resolve_clears_passed.load(std::memory_order_relaxed), g_resolves_joined.load(std::memory_order_relaxed),
                g_resolve_clears_joined.load(std::memory_order_relaxed), g_resolve_clear_flushes.load(std::memory_order_relaxed));
  }
}

} // namespace renut::gpu

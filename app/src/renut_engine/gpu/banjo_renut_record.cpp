// banjo-nx (package 28b): banjo_renut_record_worker. See banjo_renut_record.h.
#include "renut_engine/gpu/banjo_renut_record.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>  // pgr4-nx (2026-12-09): offsetof in the cursor's checks
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <algorithm>  // pgr4-nx (std::sort: the op census)
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <plume_render_interface.h>
#include <plume_vulkan.h>
#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif

#include <rex/cvar.h>
#include <rex/latched_switch.h>  // port 1178
#include <rex/logging.h>

#include "banjo_switch_default.h"  // banjo-nx (2026-11-21): the stage's Switch default
#include "cpu/banjo_enhancements.h"
#include "me/me_platform_compat.h"  // RexSwitchPinCurrentThreadToCore and the priority helper (no-ops off the Switch)
#include "renut_engine/gpu/backend/backend.h"
#include "renut_engine/gpu/backend/cold_start.h"   // port 1564
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/backend/stage_ahead.h"  // port 1564
#include "renut_engine/gpu/record_ahead.h"  // port 1594
#include "renut_engine/gpu/stage_names.h"   // port 1655
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/stage_late.h"  // port 1310 (tested: tools/tests/stage_late_test.cpp)
#include "renut_engine/gpu/stage_queue.h"  // port 1650 (tested: tools/tests/stage_queue_test.py)

REXCVAR_DEFINE_BOOL(banjo_renut_record_worker, true, "Banjo/Enhancements",
                    "Renut's renderer (package 28b): its command recording split across two threads, as banjo-nx's "
                    "renderer's deferred recording: the render thread records into a proxy (each plume call copied "
                    "into a command stream) and a worker on another core plays it on the real command list in the "
                    "same order, so plume's and NVK's recording work (a quarter of the render thread on the console) "
                    "leaves the render thread. The list is ended and submitted once the worker has played all of it. "
                    "Same commands, same order. CPU group; in-run A/B target 14");
REXCVAR_DEFINE_INT32(banjo_renut_record_worker_core, 0, "Banjo",
                     "Renut's renderer, the Switch: the core of banjo_renut_record_worker's thread (-1: not pinned; "
                     "the render thread has banjo_ring_core, the pipeline workers banjo_background_compile_core)")
    .range(-1, 2);
// banjo-nx (2026-11-21): banjo_renut_record.h.
// banjo-nx (2026-11-21): on by default on the Switch after console runs c42 (A/B 182: render thread -5.0 % a draw,
// 68 of 68 pairs; fps +2.8 %) and c43 (batch 2 with it: 6.83 us a draw by day against 7.35). 4-core mode only.
// Port 440 (2026-11-30; Theft4-NX's U31: its stage never started under banjo_system_core 0): see StageCore.
REXCVAR_DEFINE_BOOL(renut_stage_core3_fallback, false, "Renut",
                    "deko3d command stage without the base's system core (banjo_system_core 0, a port with its own "
                    "thread layout): the stage on core 3 when the process has it, at its priority, sharing the core "
                    "with whatever the port put there (a placement change, so off by default). false: the stage needs "
                    "the system core or banjo_deko3d_command_stage_any_core, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_command_stage, BANJO_SWITCH_DEFAULT(true, false), "Banjo/Enhancements",
                    "deko3d renderer (2026-11-21, the core-3 command stage): the render thread records its command "
                    "list into a stream and a thread on the system core (core 3, 4-core mode only) plays it into "
                    "deko3d (plume's command list and libdeko3d's encoding move off the render thread). Same "
                    "commands, same order. In-run A/B target 182 (its off half: the render thread records directly)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_deko3d_command_stage_priority, 0x2E, "Banjo",
                     "deko3d command stage: its thread's priority on the system core (0x2E: below the game's audio "
                     "threads there, 0x2A-0x2D, above the shader compiler). Port 1310: PES18-NX runs it at 0x2B (43): at 0x2E something "
                     "of the console's own held the core for up to 0.8 s (\"[renut] stage late\" in the log); not the default, it "
                     "changes the threads' timing beside the audio. With another value than 0x2E, in-run A/B 1016 (its off half: 0x2E)")
    .range(0x20, 0x3F)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_stage_late_report, true, "Renut",
                    "deko3d command stage: how late its thread gets its core back after each sleep (port 1310, PES18-NX), a warning "
                    "in the log each 10 s it was 16 ms or more, or always during in-run A/B 1016. Measures only. false: not measured")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_deko3d_command_stage_batch, 1024, "Banjo",
                     "deko3d command stage: commands recorded before a hand-over to its thread, a command counted as 32 bytes (each a "
                     "possible wake: fewer, larger hand-overs cost the render thread less; the frame's last part waits for its play)")
    .range(64, 16384)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-11-21, the user's batch 2).
REXCVAR_DEFINE_INT32(banjo_deko3d_command_stage_poll_us, 200, "Banjo",
                     "deko3d command stage: with nothing to play its thread looks for work every this many microseconds "
                     "and the render thread never wakes it (each wake was a system call on the render thread, about 18 a "
                     "frame); 0: woken at each hand-over, as before. In-run A/B 186 (its off half: woken)")
    .range(0, 5000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1650 (host code round 2, 2026-12-27): the looks above went on all the time the display had the render thread waiting: about 44 a frame
// in Katamari's hub (0.05 ms of core 3), each up to 0.34 ms apart (the sleep's own lateness), and the frame's submit waited for the next one.
REXCVAR_DEFINE_INT32(renut_stage_idle_looks, 4, "Renut",
                     "deko3d command stage, with banjo_deko3d_command_stage_poll_us: after this many looks in vain its thread sleeps until "
                     "the render thread hands it something, which wakes it then: one wake after a pause of a millisecond, none "
                     "between hand-overs that follow each other. The same commands. 0: it looks for ever, as before. In-run A/B 1150 "
                     "(its off half: 0)")
    .range(0, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(banjo_deko3d_command_stage_peek, 8, "Banjo",
                     "deko3d command stage: commands it reads ahead of the one it plays, prefetching the pipelines, "
                     "framebuffers and buffers they name (0: none). In-run A/B 187 (its off half: none)")
    .range(0, 64)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-11-21, batch 2).
// banjo-nx (2026-11-22, console run c44): A/B 188 gave the render thread +0.3 %, GPU +0.4 % (8 of 10 pairs higher),
// fps -0.7 %: off by default (0).
REXCVAR_DEFINE_INT32(banjo_deko3d_command_stage_stream_ahead, 0, "Banjo",
                     "deko3d command stage (2026-11-21, its ARM audit): the stream's line this many bytes past each "
                     "command is prefetched as the command is played (0: none). In-run A/B 188 (its off half: none)")
    .range(0, 4096)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-11-22, the user).
// banjo-nx (2026-11-22, console run c44): A/B 189 gave the render thread -1.5 % a draw (9 of 9 pairs lower) but all
// threads' CPU +2.5 % (9 of 9 higher) and fps -3.3 %: on cores 1-2 the stage and the warm helper took the game's
// threads' time. Off by default (core 3 alone, as before).
REXCVAR_DEFINE_BOOL(banjo_deko3d_command_stage_float, false, "Banjo",
                    "deko3d command stage (and the cache-warming helper): its thread may run on cores 1-3, core 3 (the "
                    "system core) its preferred one, so Horizon moves it to core 1 or 2 while core 3 is busy (the game's "
                    "audio threads and the system's outrank it there; it outranks the game's threads on cores 1-2, the "
                    "render thread outranks it on core 1). Off: on core 3 alone. In-run A/B 189 (its off half: core 3)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// tabletennis-nx (2026-12-29): without a render thread the game's drawing thread prefers core 3 (switch_thread_cores), where the stage stands above
// it: 16 % of the core in a match, and a look every 0.2 ms, each of which stops a draw. Core 0 is idle for half of the time. Not measured yet, so not the default.
REXCVAR_DEFINE_INT32(tt_stage_core, -1, "Tabletennis",
                     "deko3d command stage: its thread (and the warm helper's) on this core alone, away from the thread that draws (placement only: the "
                     "same commands). -1: the system core, as the base. In-run A/B 100407 (its off half: the system core)")
    .range(-1, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// banjo-nx (2026-11-21, batch 3).
REXCVAR_DEFINE_BOOL(banjo_deko3d_command_stage_notify_waiters, true, "Banjo",
                    "deko3d command stage: after each chunk it signals the render thread only when that thread waits for "
                    "it (a drain, a staged submit): a signal is a kernel call on the Switch even with nobody waiting, and "
                    "it made one after every chunk (about 18 a frame on core 3). Off: after every chunk, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_stage_retired_free, true, "Banjo",
                    "deko3d command stage: the objects retired with a frame slot go at its DrainSlot without draining "
                    "the stage (it has played every command of that frame: the slot's staged submit was waited for). "
                    "Off: each such destructor waits for the stage to play all it has (with the frame-end drain gone "
                    "(banjo_deko3d_stage_submit) that was 20-300 waits in 10 s in the emulator)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_command_stage_any_core, false, "Banjo/Diagnostics",
                    "deko3d command stage without 4-core mode (the emulator's tests): its thread on any core, not pinned")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(banjo_deko3d_command_stage_verify, false, "Banjo/Diagnostics",
                    "deko3d command stage: before every recorded draw a hash of the render thread's shared constants "
                    "copy (what bindTextures reads) goes into the stream, and the stage compares its own copy's (the "
                    "10 s line's 'shared copies checked / differ')")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DECLARE(bool, banjo_cpu_verify);

#if REX_PLATFORM_SWITCH
extern "C" int RexSwitchSystemCore(void);
extern "C" bool RexSwitchMoveCurrentThreadToSystemCore(int priority);
extern "C" unsigned RexSwitchProcessCoreMask(void);  // port 440
#include "profiler/switch_cpu_profiler.h"  // pgr4-nx (2026-12-10): the stage thread's handle (StageThreadHandle)
#endif

namespace banjo::renut_gpu::record {
std::atomic<uint32_t> g_stage_thread_handle{0};  // pgr4-nx (2026-12-10): see StageThreadHandle
uint32_t StageThreadHandle() {
  return g_stage_thread_handle.load(std::memory_order_relaxed);
}
namespace {

constexpr int kWorkerPriority = 0x2D;          // just below the render thread (0x2C), above the game's threads (0x3B)
constexpr size_t kChunkBytes = 256u << 10;     // a chunk of the stream (a command never spans two)
constexpr size_t kPublishBytes = 64u << 10;    // handed to the worker once this much is recorded...
constexpr uint32_t kPublishCommands = 384;     // ...or this many commands (so it starts early in each list; the PC
                                               // run at 96 woke the worker about 70 times a frame)
// Port 1655 (host code round 2, 2026-12-27): a command counted as this many bytes, so that the hand-over looks at the bytes alone: no draw
// is less (its own command), and most of a draw's others are more.
constexpr size_t kCommandBytes = 32;
constexpr size_t PublishBytes(uint32_t commands) { return std::min(size_t(commands) * kCommandBytes, kPublishBytes); }

enum Op : uint16_t {
  kBegin, kEnd, kBarriers, kDispatch, kDraw, kDrawIndexed, kSetPipeline, kSetComputeLayout, kSetComputePush,
  kSetComputeSet, kSetGraphicsLayout, kSetGraphicsPush, kSetGraphicsSet, kSetGraphicsSetDynamic, kSetRootDescriptor,
  kSetIndexBuffer, kSetVertexBuffers, kSetViewports, kSetScissors, kSetFramebuffer, kSetDepthBias,
  kSetStencilReference, kClearColor, kClearDepthStencil, kCopyBufferRegion, kCopyTextureRegion, kCopyBuffer,
  kCopyTexture, kResolveTexture, kResolveTextureRegion, kDiscardTexture, kResetQueryPool, kWriteTimestamp,
  kBlendConstants,
  // banjo-nx (2026-11-21, the deko3d command stage): plume's deko3d calls that take the list, and the image tables.
  kD3PushUniform, kD3BindUniform, kD3BindStorage, kD3SetSharedWords, kD3SharedLines, kD3BindFragTextures,
  kD3BindMemExport, kD3BindFetchData, kD3FlushL2, kD3DiscardNextDraw, kD3SampleMask, kD3NextPrimitive, kD3BufferWait,
  kD3ReportCounter, kD3ImageTrack, kD3VerifyShared,
  kStageCall,  // banjo-nx (2026-11-21, item 5): StageCall
  kD3PushUniformRaw,  // banjo-nx (2026-11-21, item 3): detail::PushUniformRawBegin
  kD3InvalidateZcull,  // port 426 (Theft4-NX U32): the depth restore's Zcull drop (its U31 crashed calling plume on the proxy)
  kD3BindComputeImage,  // ssasr-nx (2026-12-01, the compute scan-out): plume::Deko3DBindComputeImage
  kD3BlitScaled,  // pgr4-nx (2026-12-11): plume::Deko3DBlitScaled (the upscale's 2D-engine blit, filter 4)
  kD3ResolveLayer,  // pgr4-nx (2026-12-11): plume::Deko3DResolveLayer (a multisampled resolve into a cube face)
  kD3CondDrawNext, kD3CondDrawOverwritten,  // port 1174 (mf2_nx): plume::Deko3DCondDrawNext, Deko3DCondDrawOverwritten
  kD3DispatchRaw,  // port 1340 (mf2_nx, FSR 3.1): plume::Deko3DDispatchRaw
  kD3NextDrawBehind,  // port 1538: plume::Deko3DNextDrawBehind
  kD3NextDrawCovers,  // port 1545: plume::Deko3DNextDrawCovers
  kD3PushGroups, kD3PushLines,  // port 1653: detail::PushGroups, detail::PushLines (stage_pushes.h)
  kD3DrawStreams,  // port 1656: detail::DrawStreams
  kOpCount
};

struct Header {
  uint16_t op;
  uint16_t way;   // port 1655: from a command that names an object (or the chunk's start) to the next that does, in 8 bytes; 0: none in the chunk
  uint32_t size;  // the whole command, a multiple of 8
};

template <typename T>
constexpr bool kPod = std::is_trivially_copyable_v<T>;
static_assert(kPod<plume::RenderBufferBarrier> && kPod<plume::RenderTextureBarrier> &&
              kPod<plume::RenderTextureCopyLocation> && kPod<plume::RenderVertexBufferView> &&
              kPod<plume::RenderInputSlot> && kPod<plume::RenderIndexBufferView> && kPod<plume::RenderViewport> &&
              kPod<plume::RenderRect> && kPod<plume::RenderBox> && kPod<plume::RenderColor> &&
              kPod<plume::RenderBufferReference>, "the proxy copies these as bytes");

constexpr size_t kChunkStart = sizeof(Header);  // port 1655: a chunk begins with the head of no command, for its way to the first named object
struct Chunk {
  uint8_t *bytes = nullptr;                    // kChunkBytes of them, the recorder's for good
  plume::RenderCommandList *target = nullptr;  // the real list the chunk's commands are for
  size_t used = 0;
};

// Render thread -> worker (port 1650: no mutex on the way, stage_queue.h).
constexpr uint32_t kChunksWaiting = 128;  // at most (two frames of the longest seen are about 40): then the render thread waits
StageQueue<Chunk, kChunksWaiting> g_queue;
bool g_started = false;

// Statistics. Port 1650: each written by one thread alone (the render thread, or whoever has the renderer's lock; g_worker_* the stage's), so an
// add is a load and a store, not an exclusive pair; Report keeps what it told last.
struct Count {
  std::atomic<uint64_t> sum{0};
  uint64_t told = 0;  // (Report's)
  void Add(uint64_t n) { sum.store(sum.load(std::memory_order_relaxed) + n, std::memory_order_relaxed); }
  uint64_t Take() {
    const uint64_t now = sum.load(std::memory_order_relaxed);
    return now - std::exchange(told, now);
  }
};
Count g_stream_bytes, g_draw_streams, g_chunks, g_drains, g_drain_wait_us, g_worker_busy_us, g_lists, g_direct_lists, g_wakes, g_worker_looks, g_worker_sleeps;
Count g_draw_layouts;                    // port 1659: the draws' layout, tables and constants bound in one command
Count g_worker_straight;                 // port 1658: sleeps without a look before
const void *g_stage_last_call = nullptr;  // port 1658: the function of the last StageCall in the chunk being played (the stage's own)
std::atomic<bool> g_late_report{false};  // port 1658: renut_stage_late_report as the stage started: the clock is read at a wake for it alone
std::atomic<int64_t> g_woken_at{0};  // port 1650: when the render thread woke the stage from its sleep (SteadyNs), for StageLate; 0: it did not
int64_t SteadyNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// pgr4-nx (2026-12-08, renut_proxy_op_census, diagnostics): the commands the stage played, by kind (the 10 s line's most
// frequent), to find commands recorded at every draw that change nothing. Counted on the stage's thread.
REXCVAR_DEFINE_BOOL(renut_proxy_op_census, false, "Renut/Diagnostics",
                    "Renut's deko3d command stage: a 10 s count of the commands it played by kind (the record worker's "
                    "line). Diagnostics")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
bool OpCensusOn() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] { return bool(REXCVAR_GET(renut_proxy_op_census)); });
  return on;
}
// pgr4-nx (2026-12-10, core 3's host threads; A/B 599): see Play's kPeekLead.
REXCVAR_DEFINE_BOOL(renut_stage_peek_lead, true, "Renut",
                    "Renut's deko3d command stage: the stream's line a few hundred bytes past the peek cursor is asked "
                    "for as the cursor moves on, so the next headers it reads are in. A hint only. In-run A/B 599")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr4-nx (2026-12-10, core 3's host threads; A/B 602, 603): plume's bindTextures asks for the newly bound textures'
// objects early (Deko3DSetMarkPrefetch); the peek cursor's lead asks for a second line, further on.
REXCVAR_DEFINE_BOOL(renut_stage_mark_prefetch, true, "Renut",
                    "Renut's deko3d command stage: bindTextures asks for each newly bound texture's object as soon as "
                    "its handle is known (its sampled marks then). A hint only. In-run A/B 602")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_stage_peek_lead_far, true, "Renut",
                    "Renut's deko3d command stage, with renut_stage_peek_lead: a second stream line, further past the "
                    "peek cursor, asked for too. A hint only. In-run A/B 603")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1594 (memory round 3, 2026-12-27; A/B 648): see record_ahead.h.
REXCVAR_DEFINE_BOOL(renut_stage_stream_window, true, "Renut",
                    "Renut's deko3d command stage, with renut_stage_peek_lead: the next command's header and then every line "
                    "of the stream up to 384 bytes past the peek cursor are asked for, each once, instead of two lines a "
                    "command (renut_stage_peek_lead_far is then unused). A hint only. In-run A/B 648")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
std::atomic<uint64_t> g_op_counts[kOpCount] = {};
constexpr const char *kOpNames[kOpCount] = {
    "Begin", "End", "Barriers", "Dispatch", "Draw", "DrawIndexed", "SetPipeline", "SetComputeLayout", "SetComputePush",
    "SetComputeSet", "SetGraphicsLayout", "SetGraphicsPush", "SetGraphicsSet", "SetGraphicsSetDynamic",
    "SetRootDescriptor", "SetIndexBuffer", "SetVertexBuffers", "SetViewports", "SetScissors", "SetFramebuffer",
    "SetDepthBias", "SetStencilReference", "ClearColor", "ClearDepthStencil", "CopyBufferRegion", "CopyTextureRegion",
    "CopyBuffer", "CopyTexture", "ResolveTexture", "ResolveTextureRegion", "DiscardTexture", "ResetQueryPool",
    "WriteTimestamp", "BlendConstants", "D3PushUniform", "D3BindUniform", "D3BindStorage", "D3SetSharedWords",
    "D3SharedLines", "D3BindFragTextures", "D3BindMemExport", "D3BindFetchData", "D3FlushL2", "D3DiscardNextDraw",
    "D3SampleMask", "D3NextPrimitive", "D3BufferWait", "D3ReportCounter", "D3ImageTrack", "D3VerifyShared",
    "StageCall", "D3PushUniformRaw", "D3InvalidateZcull", "D3BindComputeImage", "D3BlitScaled",
    "D3ResolveLayer", "D3CondDrawNext", "D3CondDrawOverwritten",
    "D3DispatchRaw", "D3NextDrawBehind", "D3NextDrawCovers", "D3PushGroups", "D3PushLines", "D3DrawStreams"};
static_assert(sizeof(kOpNames) / sizeof(kOpNames[0]) == kOpCount);
std::string OpCensusReport() {
  if (!OpCensusOn())
    return {};
  std::vector<std::pair<uint64_t, int>> ops;
  for (int i = 0; i < kOpCount; ++i)
    if (const uint64_t n = g_op_counts[i].exchange(0, std::memory_order_relaxed))
      ops.emplace_back(n, i);
  std::sort(ops.begin(), ops.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
  std::string out = "; commands played by kind (renut_proxy_op_census):";
  for (size_t k = 0; k < ops.size() && k < 16; ++k)
    out += fmt::format(" {} {},", kOpNames[ops[k].second], ops[k].first);
  return out;
}

bool On() {
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] {
    return EnhancementActive(EnhancementGroup::kCpu, REXCVAR_GET(banjo_renut_record_worker));
  });
  return on && RecordWorkerAbOn();
}
#if REX_PLATFORM_SWITCH
// Port 440 (2026-11-30; Theft4-NX's U31, renut_stage_core3_fallback): the stage's core. The base's system core when there
// is one; without it (a port that runs banjo_system_core 0 and places its own threads), core 3 when the key is on and the
// process has core 3; else -1 (as before: the stage needs the system core or banjo_deko3d_command_stage_any_core).
int StageCore() {
  const int sys = RexSwitchSystemCore();
  if (sys >= 0)
    return sys;
  static std::atomic<int8_t> fallback_slot{0};  // port 1178
  const bool fallback = ::rex::LatchedFlag(fallback_slot, [] { return bool(REXCVAR_GET(renut_stage_core3_fallback)); });
  return fallback && (RexSwitchProcessCoreMask() & 0x8u) ? 3 : -1;
}
#endif
// banjo-nx (2026-11-21): the deko3d command stage, in 4-core mode only (on the game's cores it would take their time).
bool StageOn() {
#if defined(PLUME_DEKO3D) && REX_PLATFORM_SWITCH
  // port 440
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] {
    return REXCVAR_GET(banjo_deko3d_command_stage) && (StageCore() >= 0 || REXCVAR_GET(banjo_deko3d_command_stage_any_core));
  });
  return on && g_ab_off.load(std::memory_order_relaxed) != 182;
#elif defined(PLUME_DEKO3D)
  static std::atomic<int8_t> on_slot{0};  // port 1178
  const bool on = ::rex::LatchedFlag(on_slot, [] {
    return REXCVAR_GET(banjo_deko3d_command_stage) && REXCVAR_GET(banjo_deko3d_command_stage_any_core);
  });
  return on && g_ab_off.load(std::memory_order_relaxed) != 182;
#else
  return false;
#endif
}
// The shared constants' copy's hash (banjo_deko3d_command_stage_verify): FNV-1a over 64-bit words.
uint64_t SharedHash(const uint8_t *p, uint32_t n) {
  uint64_t h = 0xCBF29CE484222325ull;
  uint32_t i = 0;
  for (; i + 8 <= n; i += 8) {
    uint64_t w;
    std::memcpy(&w, p + i, 8);
    h = (h ^ w) * 0x100000001B3ull;
  }
  for (; i < n; ++i)
    h = (h ^ p[i]) * 0x100000001B3ull;
  return h;
}
std::atomic<uint64_t> g_shared_checked{0}, g_shared_differ{0};
bool g_deko3d_stage = false;  // the worker plays deko3d lists (set before it starts)
thread_local bool t_recording_thread = false;  // this thread has wrapped a list
// Port 1800 (renut_direct): any thread that has the renderer's turn records: a thread that wrapped a list once is not the one then.
bool g_direct = false;  // set by Wrap, before the first stage list
thread_local bool t_without_turn = false;  // a WithoutTurnScope is alive on this thread
// Port 2004 (scconv-nx's crash of 2026-12-26, "record worker: unknown command 43142" during a load; by way of splatterhouse-nx): with a render
// thread too. There a thread that had wrapped one list counted for ever: the UI's, by the bring-up and by its own presents while the game
// loads. What it destroyed later, without State().mutex, handed out the stream the render thread was writing at that moment. Now: the
// thread that does the renderer's work, one that says so (WithoutTurnScope, the lock held), and before there is one the bring-up's.
inline bool Recording() {
  return ::renut::gpu::render_thread::OnRenderThread() || t_without_turn ||
         (t_recording_thread && !g_direct && !::renut::gpu::render_thread::Started());
}
StageLate g_stage_late[2];  // port 1310: at the key's priority, and in A/B 1016's off half
constexpr int kStagePriorityBase = 0x2E;

void Play(plume::RenderCommandList *cmd, const uint8_t *p, const uint8_t *end);

// The worker's thread placed and named, once (port 1415, host code round, 2026-12-27: apart from its loop).
// Port 1566 (memory round 3, 2026-12-27): not gnu::cold: Worker always calls it, and GCC then takes that loop and Play for cold as well
// (compiled for size, in .text.unlikely; tools/cold_callers.py).
[[gnu::noinline]] void PlaceWorker() {
#if REX_PLATFORM_SWITCH
  if (g_deko3d_stage) {
    const int priority = REXCVAR_GET(banjo_deko3d_command_stage_priority);
    // Port 440: without the base's system core, pinned to core 3 (StageCore, renut_stage_core3_fallback) at the same
    // priority, through the wrap that keeps core 3 in the mask; otherwise as before.
    const bool system = RexSwitchSystemCore() >= 0;
    const int core = StageCore();
    const bool moved = system || core < 0 ? RexSwitchMoveCurrentThreadToSystemCore(priority)
                                          : RexSwitchSetCurrentThreadCoresWithSystem(core, 1u << core) &&
                                                RexSwitchSetCurrentThreadPriorityOk(priority);
    NameHostThread("renut stage");  // port 431 (Theft4-NX's U20)
    g_stage_thread_handle.store(os::switch_cpu_profiler::CurrentThreadHandle(), std::memory_order_relaxed);  // pgr4-nx
    REXLOG_INFO("[renut] deko3d command stage: thread on {} core {}{} at priority 0x{:X}",
                system ? "the system" : core >= 0 ? "the fallback (renut_stage_core3_fallback)" : "no", core,
                moved ? "" : " (NOT accepted)", priority);
  } else {
  const int core = REXCVAR_GET(banjo_renut_record_worker_core);
  const bool priority_ok = RexSwitchSetCurrentThreadPriorityOk(kWorkerPriority);
  const bool core_ok = core < 0 || RexSwitchPinCurrentThreadToCore(core);
  NameHostThread("renut record");  // port 431
  REXLOG_INFO("[renut] record worker at priority 0x{:X}{}, {}", kWorkerPriority, priority_ok ? "" : " (NOT accepted)",
              core < 0 ? std::string("not pinned") : fmt::format("core {}{}", core, core_ok ? "" : " (NOT accepted)"));
  }
#endif
}

void Worker() {
  PlaceWorker();
  static std::atomic<int64_t> poll_us_slot{std::numeric_limits<int64_t>::min()};  // port 1178
  const int poll_us = ::rex::LatchedInt(poll_us_slot, [] { return REXCVAR_GET(banjo_deko3d_command_stage_poll_us); });
  static std::atomic<int8_t> notify_waiters_only_slot{0};  // port 1178
  const bool notify_waiters_only = ::rex::LatchedFlag(notify_waiters_only_slot, [] {
    return bool(REXCVAR_GET(banjo_deko3d_command_stage_notify_waiters));
  });
  int cores_applied = g_deko3d_stage ? 1 : 0;  // (moved to core 3 above; the record worker on Vulkan: not followed)
  const bool late_report = REXCVAR_GET(renut_stage_late_report);  // port 1310
  g_late_report.store(late_report, std::memory_order_relaxed);
  [[maybe_unused]] const int stage_priority = REXCVAR_GET(banjo_deko3d_command_stage_priority);
  int priority_half = 0;
  if (g_deko3d_stage)
    ::renut::gpu::cold_start::SetStageFrame(__builtin_frame_address(0));  // port 1564
  const int idle_looks = REXCVAR_GET(renut_stage_idle_looks);  // port 1650
  StageGaps gaps;                                              // port 1658
  const int64_t long_gap_ns = 2000 * int64_t(poll_us) * idle_looks;
  auto ended = std::chrono::steady_clock::now();
  for (;;) {
#if REX_PLATFORM_SWITCH
    if (g_deko3d_stage && stage_priority != kStagePriorityBase) [[unlikely]] {  // port 1310: in-run A/B 1016
      if (const int half = g_ab_off.load(std::memory_order_relaxed) == 1016; half != priority_half) {
        priority_half = half;
        (void)RexSwitchSetCurrentThreadPriorityOk(half ? kStagePriorityBase : stage_priority);
      }
    }
#endif
    if (g_deko3d_stage)
      FollowStageCores(cores_applied);  // banjo-nx (2026-11-22, A/B 189)
    const Chunk *c;
    const int first_look = gaps.Long(g_stage_last_call) && g_ab_off.load(std::memory_order_relaxed) != 1157 ? idle_looks : 0;  // port 1658
    for (int looks = first_look; !(c = g_queue.Next()); ++looks) {
      if (g_queue.Stopping()) [[unlikely]] {
        g_queue.Left();  // (everything is played: Shutdown)
        return;
      }
      // banjo-nx (2026-11-21, batch 2): the stage looks for work every poll_us instead of being woken (A/B 186's off
      // half, and the record worker on Vulkan: woken). Port 1650: for renut_stage_idle_looks looks, then it is woken.
      const int half = g_ab_off.load(std::memory_order_relaxed);
      if (g_deko3d_stage && poll_us > 0 && half != 186 && (looks < idle_looks || !idle_looks || half == 1150)) {
        if (late_report) {  // port 1310
          const auto before = std::chrono::steady_clock::now();
          std::this_thread::sleep_for(std::chrono::microseconds(poll_us));
          g_stage_late[priority_half].Note(
              poll_us, std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - before).count());
        } else {
          std::this_thread::sleep_for(std::chrono::microseconds(poll_us));
        }
        g_worker_looks.Add(1);
        continue;
      }
      if (late_report)
        g_woken_at.store(0, std::memory_order_relaxed);
      g_queue.Sleep();
      g_worker_sleeps.Add(1);
      if (first_look)
        g_worker_straight.Add(1);
      if (const int64_t woken_at = g_woken_at.load(std::memory_order_relaxed); woken_at && late_report && g_deko3d_stage)
        g_stage_late[priority_half].Note(0, (SteadyNs() - woken_at) / 1000);  // (from the wake on)
    }
    const auto t0 = std::chrono::steady_clock::now();
    // Port 1564: with nothing played for a millisecond this thread's lines are gone from the L2 (cold_start_rule.h).
    const int64_t gap_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t0 - ended).count();
    ::renut::gpu::cold_start::AfterStageWait(gap_ns);
    gaps.Note(g_stage_last_call, gap_ns >= long_gap_ns);  // port 1658
    g_stage_last_call = nullptr;
    Play(c->target, c->bytes, c->bytes + c->used);
    ended = std::chrono::steady_clock::now();
    g_worker_busy_us.Add(uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(ended - t0).count()));
    g_queue.NextPlayed(!notify_waiters_only);  // (port 1650: it wakes a thread whose wait is over, no other)
  }
}

template <typename T>
const T &At(const uint8_t *&p) {
  const T &v = *reinterpret_cast<const T *>(p);
  p += (sizeof(T) + 7) & ~size_t(7);
  return v;
}

template <typename T>
const T *Array(const uint8_t *&p, uint32_t count) {
  const T *v = count ? reinterpret_cast<const T *>(p) : nullptr;
  p += (sizeof(T) * count + 7) & ~size_t(7);
  return v;
}

struct Barriers { plume::RenderBarrierStages stages; uint32_t buffers, textures; };
struct U32x4 { uint32_t a, b, c, d; };
struct DrawIndexed { uint32_t count, instances, first; int32_t base; uint32_t first_instance; };
struct Ptr { const void *p; };
struct PushHead { uint32_t range, offset, size; };
struct SetHead { void *set; uint32_t index, count; };
struct RootHead { plume::RenderBufferReference ref; uint32_t index; };
struct VbHead { uint32_t start, count, has_slots; };
struct CountHead { uint32_t count; };
struct Word64Head { uint64_t word; };  // port 2060
struct DepthBias { float bias, clamp, slope; };
struct ClearColorHead { uint32_t attachment; plume::RenderColor color; uint32_t rects; };
struct ClearDepthHead { uint32_t depth, stencil; float value; uint32_t stencil_value, rects; };
struct CopyBufferRegion { plume::RenderBufferReference dst, src; uint64_t size; };
struct CopyTextureRegionHead { plume::RenderTextureCopyLocation dst, src; uint32_t x, y, z, has_box; };
struct TwoPtr { const void *a, *b; };
struct ResolveRegionHead { const plume::RenderTexture *dst; uint32_t x, y; const plume::RenderTexture *src;
                           uint32_t has_rect; plume::RenderResolveMode mode; };
struct QueryHead { const plume::RenderQueryPool *pool; uint32_t first, count; };
// nfsmw-nx (2026-12-15): NFSMW's occlusion queries (the sun's flare). Without them the proxy fell back to the
// interface's empty defaults: no samples-passed report was ever written and every query read 0 samples.
// (2026-12-29: they are kWriteTimestamp's 'count', 0 for a timestamp: the 64 kinds of kOpsNamingObjects are all taken.)
constexpr uint32_t kQueryBegins = 1, kQueryEnds = 2;
template <typename List>
inline void PlayQuery(List &list, const QueryHead &q) {
  if (q.count == kQueryBegins)
    list.beginOcclusionQuery(q.pool, q.first);
  else if (q.count == kQueryEnds)
    list.endOcclusionQuery(q.pool, q.first);
  else
    list.writeTimestamp(q.pool, q.first);
}
struct Floats4 { float v[4]; };
// banjo-nx (2026-11-21, the deko3d command stage)
struct PushUniformHead { uint64_t address; uint32_t ubo_size, offset, size, pad; };
struct BindBufHead { uint64_t address; uint32_t slot, size; };
struct SharedWordsHead { uint32_t size, has; };
struct FragTexHead { uint32_t first, count; };
struct FetchHead { uint64_t address; uint32_t size, pad; };
struct BufferWaitHead { uint32_t invalidate, counts; };
struct ReportHead { const void *pool; uint32_t index, counter; };
struct MarksEndHead { uint64_t address; uint32_t size, count, who, pad; };  // port 1976
struct VerifyHead { uint64_t hash; uint32_t size, pad; };
struct CallHead { void (*fn)(const void *); uint64_t serial; uint32_t size, pad; };
struct BlitHead { const plume::RenderTexture *dst, *src; uint32_t src_w, src_h, dst_w, dst_h, linear, pad; };  // pgr4-nx
struct LayerResolveHead { const plume::RenderTexture *dst, *src; uint32_t layer, pad; };  // pgr4-nx (2026-12-11)
#if defined(PLUME_DEKO3D)
struct RawDispatchHead { const plume::RenderPipeline *pipeline; plume::Deko3DRawBinds binds; uint32_t x, y, z, pad; };  // port 1340
#endif
#if defined(PLUME_DEKO3D)
static_assert(kPod<plume::Deko3DImageTrack>, "the stream copies an image track as bytes");
// The stage's own copy of the shared constants that plume's bindTextures reads (the render thread's, g_bound.pushed_shared,
// is the next draws' by the time a draw is played): set whole at each recorded Deko3DSetSharedWords, then every recorded
// push to the shared buffer (uniform slot 2) written into it at its offset, as the render thread writes its copy after
// each push. Worker only.
std::vector<uint8_t> g_stage_shared;
uint64_t g_stage_shared_address = 0;
constexpr uint32_t kSharedUboSlot = 2;  // plume_deko3d_commands.cpp SharedUboSlot

// The constants' commands (stage_pushes.h; port 1653), out of Play. The updates they make, their bytes and their order are those of one command
// a run, whose words were swapped in the stream itself.
[[gnu::cold, gnu::noinline]] void PlayPushRawInPlace(plume::RenderCommandList *cmd, const PushUniformHead &u, const uint8_t *data) {
  uint8_t *const p = const_cast<uint8_t *>(data);  // A/B 1152's half as before: in the stream
  if (u.pad)
    stage_pushes::SwapWords<true>(p, p, u.size);
  else
    stage_pushes::SwapWords<false>(p, p, u.size);
  plume::Deko3DPushUniform(cmd, u.address, u.ubo_size, u.offset, p, u.size);
}
[[gnu::noinline]] void PlayPushRaw(plume::RenderCommandList *cmd, const PushUniformHead &u, const uint8_t *data) {
  const uint64_t address = u.address;
  const uint32_t ubo_size = u.ubo_size, offset = u.offset, size = u.size;
  if (!size || offset + size > ubo_size) [[unlikely]]
    return;  // (Deko3DPushUniform's own test, before the pieces)
  if (g_ab_off.load(std::memory_order_relaxed) == 1152) [[unlikely]]
    return PlayPushRawInPlace(cmd, u, data);
  stage_pushes::InPieces(offset, data, size, [&, zero = u.pad != 0](uint32_t at, const uint8_t *bytes, uint32_t n) {
    plume::Deko3DPushUniformSwapped(cmd, address, ubo_size, at, bytes, n, zero);
  });
}
// Port 1538's command, and port 1976's three, which are told by the length of what follows: a number (or, with its highest bit, what port 1978 says of
// the next draw), an image and whether it is shared (or, port 1979, no image and one whose stencil is read next), and the end.
[[gnu::noinline, gnu::cold]] void PlayBehind(plume::RenderCommandList *cmd, const uint8_t *p, size_t size) {
  static_assert(sizeof(MarksEndHead) == 24 && sizeof(Ptr) == 8);
  if (!size) {
    plume::Deko3DNextDrawBehind(cmd);
  } else if (size == 8) {
    const uint32_t number = At<CountHead>(p).count;
    if (number & plume::Deko3DMarkCounts::kSaid)
      plume::Deko3DNextDrawCounts(cmd, number);
    else
      plume::Deko3DDepthMark(cmd, number);
  } else if (size == 16) {
    const auto *const image = static_cast<const plume::RenderTexture *>(At<Ptr>(p).p);
    const auto *const second = static_cast<const plume::RenderTexture *>(At<Ptr>(p).p);
    if (image)
      plume::Deko3DDepthMarksBegin(cmd, image, second != nullptr);
    else
      plume::Deko3DReadsStencil(cmd, second);
  } else {
    const MarksEndHead &e = At<MarksEndHead>(p);
    plume::Deko3DDepthMarksEnd(cmd, e.address, e.size, e.count, e.who);
  }
}
[[gnu::noinline]] void PlayPushGroups(plume::RenderCommandList *cmd, const uint8_t *p) {
  using namespace stage_pushes;
  PlayGroups(*reinterpret_cast<const GroupsHead *>(p), p + sizeof(GroupsHead),
             [cmd](uint64_t address, uint32_t at, const uint8_t *bytes, uint32_t n, bool zero) {
               plume::Deko3DPushUniformSwapped(cmd, address, kGroupsUbo, at, bytes, n, zero);
             });
}
[[gnu::noinline]] void PlayPushLines(plume::RenderCommandList *cmd, const uint8_t *p) {
  using namespace stage_pushes;
  const LinesHead &head = *reinterpret_cast<const LinesHead *>(p);
  plume::Deko3DSharedLinesWritten(cmd, head.lines);
  uint8_t *const own = head.address == g_stage_shared_address && head.size <= g_stage_shared.size() ? g_stage_shared.data() : nullptr;
  PlayLines(head, p + sizeof(LinesHead), own, [cmd, address = head.address, size = head.size](uint32_t at, const uint8_t *bytes, uint32_t n) {
    plume::Deko3DPushUniform(cmd, address, size, at, bytes, n);
  });
}
#endif

// banjo-nx (2026-11-21, batch 2): the objects a command names, prefetched while the commands before it are played (the
// stage's setPipeline was 14.5 % of its thread in console run c42, most of it the pipeline object's first lines).
// Port 1415 (host code round, 2026-12-27): the kinds that name one are bits of a word (a compare a kind at every command
// before), each with the object's address first in its payload, and a header is one load. Answers the next command.
constexpr uint64_t OpBit(Op op) { return uint64_t(1) << op; }
constexpr uint64_t kOpsNamingObjects =
    OpBit(kSetPipeline) | OpBit(kSetFramebuffer) | OpBit(kD3BindMemExport) | OpBit(kSetIndexBuffer);
static_assert(kOpCount <= 64 && offsetof(plume::RenderIndexBufferView, buffer) == 0 &&
              offsetof(plume::RenderBufferReference, ref) == 0 && offsetof(Ptr, p) == 0);
[[gnu::always_inline]] inline uint64_t HeadAt(const uint8_t *p) {  // a Header: op in the low half word, size in the upper word
  uint64_t head;
  std::memcpy(&head, p, sizeof(head));
  return head;
}
[[gnu::always_inline]] inline void PrefetchNamed(uint32_t op, const uint8_t *payload) {
  const char *pp;
  std::memcpy(&pp, payload, sizeof(pp));
  if (pp) {
    __builtin_prefetch(pp);
    if (op != kSetIndexBuffer)
      __builtin_prefetch(pp + 64);
    if (op == kSetPipeline) {
      __builtin_prefetch(pp + 128);
      __builtin_prefetch(pp + 192);
    }
  }
}
// (The way before port 1655: A/B 1154's off half, and where one of the switches below is off.)
[[gnu::always_inline]] inline const uint8_t *PeekPrefetch(const uint8_t *q) {
  const uint64_t head = HeadAt(q);
  const uint32_t op = uint16_t(head);
  if ((kOpsNamingObjects >> (op & 63u)) & 1u)
    PrefetchNamed(op, q + sizeof(Header));
  return q + (head >> 32);
}
// pgr4-nx (2026-12-08, renut_proxy_op_census): the stage's count by kind, a chunk at a time (port 1415: it was a test at
// every command played).
[[gnu::cold, gnu::noinline]] void CountOps(const uint8_t *p, const uint8_t *end) {
  p += kChunkStart;  // port 1655
  for (; p < end; p += HeadAt(p) >> 32) {
    const uint32_t op = uint16_t(HeadAt(p));
    if (op < kOpCount)
      g_op_counts[op].store(g_op_counts[op].load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }
}

// One command by plume's interface: the seldom ones, and all of the record worker's on Vulkan. Port 1415 (host code round,
// 2026-12-27): apart from the stage's loop below. False: not a command (the rest of the chunk is left out).
[[gnu::noinline]] bool PlayOne(plume::RenderCommandList *cmd, uint32_t op, const uint8_t *p) {
  switch (Op(op)) {
  case kBegin: cmd->begin(); break;
  case kEnd: cmd->end(); break;
  case kDispatch: { const U32x4 &d = At<U32x4>(p); cmd->dispatch(d.a, d.b, d.c); break; }
  case kSetComputeLayout:
    cmd->setComputePipelineLayout(static_cast<const plume::RenderPipelineLayout *>(At<Ptr>(p).p));
    break;
  case kSetRootDescriptor: { const RootHead &r = At<RootHead>(p); cmd->setGraphicsRootDescriptor(r.ref, r.index); break; }
  case kCopyBufferRegion: {
    const CopyBufferRegion &c = At<CopyBufferRegion>(p);
    cmd->copyBufferRegion(c.dst, c.src, c.size);
    break;
  }
  case kCopyTextureRegion: {
    const CopyTextureRegionHead &c = At<CopyTextureRegionHead>(p);
    const plume::RenderBox *box = c.has_box ? &At<plume::RenderBox>(p) : nullptr;
    cmd->copyTextureRegion(c.dst, c.src, c.x, c.y, c.z, box);
    break;
  }
  case kCopyBuffer: {
    const TwoPtr &t = At<TwoPtr>(p);
    cmd->copyBuffer(static_cast<const plume::RenderBuffer *>(t.a), static_cast<const plume::RenderBuffer *>(t.b));
    break;
  }
  case kCopyTexture:
  case kResolveTexture: {
    const TwoPtr &t = At<TwoPtr>(p);
    const auto *a = static_cast<const plume::RenderTexture *>(t.a);
    const auto *b = static_cast<const plume::RenderTexture *>(t.b);
    if (op == kCopyTexture)
      cmd->copyTexture(a, b);
    else
      cmd->resolveTexture(a, b);
    break;
  }
  case kDiscardTexture: cmd->discardTexture(static_cast<const plume::RenderTexture *>(At<Ptr>(p).p)); break;
  case kResetQueryPool: { const QueryHead &q = At<QueryHead>(p); cmd->resetQueryPool(q.pool, q.first, q.count); break; }
  case kSetComputePush: {
    const PushHead &ph = At<PushHead>(p);
    const uint8_t *data = Array<uint8_t>(p, ph.size);
    cmd->setComputePushConstants(ph.range, data, ph.offset, ph.size);
    break;
  }
  case kSetComputeSet: {
    const SetHead &s = At<SetHead>(p);
    cmd->setComputeDescriptorSet(static_cast<plume::RenderDescriptorSet *>(s.set), s.index);
    break;
  }
#if !defined(PLUME_DEKO3D) || !defined(BANJO_SWITCH_NO_VULKAN)  // (the usual ones: here for Vulkan alone)
  case kClearColor: {
    const ClearColorHead &c = At<ClearColorHead>(p);
    cmd->clearColor(c.attachment, c.color, Array<plume::RenderRect>(p, c.rects), c.rects);
    break;
  }
  case kClearDepthStencil: {
    const ClearDepthHead &c = At<ClearDepthHead>(p);
    cmd->clearDepthStencil(c.depth != 0, c.stencil != 0, c.value, c.stencil_value,
                           Array<plume::RenderRect>(p, c.rects), c.rects);
    break;
  }
  case kResolveTextureRegion: {
    const ResolveRegionHead &r = At<ResolveRegionHead>(p);
    const plume::RenderRect *rect = r.has_rect ? &At<plume::RenderRect>(p) : nullptr;
    cmd->resolveTextureRegion(r.dst, r.x, r.y, r.src, rect, r.mode);
    break;
  }
  case kWriteTimestamp: PlayQuery(*cmd, At<QueryHead>(p)); break;
  case kBarriers: {
    const Barriers &b = At<Barriers>(p);
    const auto *bb = Array<plume::RenderBufferBarrier>(p, b.buffers);
    const auto *tb = Array<plume::RenderTextureBarrier>(p, b.textures);
    cmd->barriers(b.stages, bb, b.buffers, tb, b.textures);
    break;
  }
  case kDraw: { const U32x4 &d = At<U32x4>(p); cmd->drawInstanced(d.a, d.b, d.c, d.d); break; }
  case kDrawIndexed: {
    const DrawIndexed &d = At<DrawIndexed>(p);
    cmd->drawIndexedInstanced(d.count, d.instances, d.first, d.base, d.first_instance);
    break;
  }
  case kSetPipeline: {
    auto *pipeline = static_cast<const plume::RenderPipeline *>(At<Ptr>(p).p);
#if !defined(PLUME_DEKO3D)
    // banjo_renut_tuning's NVK prefetch hint (the Switch), on the core that binds.
    // banjo-nx (2026-11-21, the stage's ARM audit): Vulkan's only (NVK): not on deko3d (it tested IsVulkan per bind).
    banjo::renut_gpu::BeforePipelineBind(const_cast<plume::RenderPipeline *>(pipeline));
#endif
    cmd->setPipeline(pipeline);
    break;
  }
  case kSetGraphicsLayout:
    cmd->setGraphicsPipelineLayout(static_cast<const plume::RenderPipelineLayout *>(At<Ptr>(p).p));
    break;
  case kSetGraphicsPush: {
    const PushHead &ph = At<PushHead>(p);
    const uint8_t *data = Array<uint8_t>(p, ph.size);
    cmd->setGraphicsPushConstants(ph.range, data, ph.offset, ph.size);
    break;
  }
  case kSetGraphicsSet: {
    const SetHead &s = At<SetHead>(p);
    cmd->setGraphicsDescriptorSet(static_cast<plume::RenderDescriptorSet *>(s.set), s.index);
    break;
  }
  case kSetGraphicsSetDynamic: {
    const SetHead &s = At<SetHead>(p);
    const uint32_t *offsets = Array<uint32_t>(p, s.count);
    cmd->setGraphicsDescriptorSetDynamic(static_cast<plume::RenderDescriptorSet *>(s.set), s.index, offsets, s.count);
    break;
  }
  case kSetIndexBuffer: {
    const auto &v = At<plume::RenderIndexBufferView>(p);
    cmd->setIndexBuffer(&v);
    break;
  }
  case kSetVertexBuffers: {
    const VbHead &v = At<VbHead>(p);
    const auto *views = Array<plume::RenderVertexBufferView>(p, v.count);
    const auto *slots = v.has_slots ? Array<plume::RenderInputSlot>(p, v.count) : nullptr;
    cmd->setVertexBuffers(v.start, views, v.count, slots);
    break;
  }
  case kSetViewports: {
    const uint32_t n = At<CountHead>(p).count;
    cmd->setViewports(Array<plume::RenderViewport>(p, n), n);
    break;
  }
  case kSetScissors: {
    const uint32_t n = At<CountHead>(p).count;
    cmd->setScissors(Array<plume::RenderRect>(p, n), n);
    break;
  }
  case kSetFramebuffer: cmd->setFramebuffer(static_cast<const plume::RenderFramebuffer *>(At<Ptr>(p).p)); break;
  case kSetDepthBias: { const DepthBias &d = At<DepthBias>(p); cmd->setDepthBias(d.bias, d.clamp, d.slope); break; }
  case kSetStencilReference: cmd->setStencilReference(At<CountHead>(p).count); break;
  case kBlendConstants: {
    const Floats4 &f = At<Floats4>(p);
    VkCommandBuffer vk = static_cast<plume::VulkanCommandList *>(cmd)->vk;
    if (vk && vkCmdSetBlendConstants)
      vkCmdSetBlendConstants(vk, f.v);
    break;
  }
#endif
#if defined(PLUME_DEKO3D)
  case kD3BindComputeImage: {  // ssasr-nx (2026-12-01): the binding, the set (as its address) and the slot
    const BindBufHead &b = At<BindBufHead>(p);
    plume::Deko3DBindComputeImage(cmd, b.slot,
                                  reinterpret_cast<const plume::RenderDescriptorSet *>(uintptr_t(b.address)), b.size);
    break;
  }
  case kD3DispatchRaw: {  // port 1340
    const RawDispatchHead &r = At<RawDispatchHead>(p);
    if (r.pipeline)
      plume::Deko3DDispatchRaw(cmd, r.pipeline, r.binds, r.x, r.y, r.z);
    else
      plume::Deko3DAliasBarrier(cmd);  // port 1345
    break;
  }
  case kD3BindMemExport:
    plume::Deko3DBindMemExport(cmd, static_cast<const plume::RenderBuffer *>(At<Ptr>(p).p));
    break;
  case kD3FlushL2: plume::Deko3DFlushL2(cmd); break;
  case kD3InvalidateZcull: plume::Deko3DInvalidateZcull(cmd); break;  // port 426
  case kD3BlitScaled: {  // pgr4-nx (2026-12-11)
    const BlitHead &b = At<BlitHead>(p);
    plume::Deko3DBlitScaled(cmd, b.dst, b.src, b.src_w, b.src_h, b.dst_w, b.dst_h, b.linear != 0);
    break;
  }
  case kD3ResolveLayer: {  // pgr4-nx (2026-12-11)
    const LayerResolveHead &r = At<LayerResolveHead>(p);
    plume::Deko3DResolveLayer(cmd, r.dst, r.layer, r.src);
    break;
  }
  case kD3CondDrawNext:  // port 1174
    plume::Deko3DCondDrawNext(cmd, static_cast<const plume::RenderTexture *>(At<Ptr>(p).p));
    break;
  case kD3CondDrawOverwritten:
    plume::Deko3DCondDrawOverwritten(cmd, static_cast<const plume::RenderTexture *>(At<Ptr>(p).p));
    break;
  case kD3ReportCounter: {
    const ReportHead &r = At<ReportHead>(p);
    plume::Deko3DReportCounter(cmd, static_cast<const plume::RenderQueryPool *>(r.pool), r.index, r.counter);
    break;
  }
  case kD3VerifyShared: {
    const VerifyHead &v = At<VerifyHead>(p);
    g_shared_checked.fetch_add(1, std::memory_order_relaxed);
    if (v.size != g_stage_shared.size() || SharedHash(g_stage_shared.data(), v.size) != v.hash) {
      if (g_shared_differ.fetch_add(1, std::memory_order_relaxed) < 8)
        REXLOG_WARN("[renut] deko3d command stage verify: the stage's shared constants copy differs from the render "
                    "thread's at a draw ({} bytes against {})", g_stage_shared.size(), v.size);
    }
    break;
  }
#endif
  default:
    REXLOG_ERROR("[renut] record worker: unknown command {}", op);
    return false;
  }
  return true;
}

// Port 1653: what Play asks at every chunk, once, in one line of memory (two statics and five latched keys behind their guards, on four
// lines that nothing else had kept in the caches since the chunk before).
struct alignas(64) PlayKeys {
  bool read = false;
  bool census = false, peek_lead = false, peek_lead_far = false, window = false, mark_prefetch = false;
  int8_t mark_now = -1;  // what plume was told last
  uint32_t peek = 0, stream_ahead = 0;
};
PlayKeys g_play_keys;  // the stage's thread alone
[[gnu::cold, gnu::noinline]] void PlayKeysRead() {
  PlayKeys &k = g_play_keys;
  k.peek = uint32_t(REXCVAR_GET(banjo_deko3d_command_stage_peek));
  k.stream_ahead = uint32_t(REXCVAR_GET(banjo_deko3d_command_stage_stream_ahead));
  k.census = OpCensusOn();
  k.peek_lead = REXCVAR_GET(renut_stage_peek_lead);
  k.peek_lead_far = REXCVAR_GET(renut_stage_peek_lead_far);
  k.window = REXCVAR_GET(renut_stage_stream_window);
  k.mark_prefetch = REXCVAR_GET(renut_stage_mark_prefetch);
  k.read = true;
}
// (Port 1415: a function of its own, so that the loop below has the registers to itself: in Worker it kept the command
// and the lead distances on the stack.)
[[gnu::noinline]] void Play(plume::RenderCommandList *cmd, const uint8_t *p, const uint8_t *end) {
  PlayKeys &keys = g_play_keys;
  if (!keys.read) [[unlikely]]
    PlayKeysRead();
  const int half = g_ab_off.load(std::memory_order_relaxed);
  const uint32_t ahead_max = g_deko3d_stage && half != 187 ? keys.peek : 0u;
  // banjo-nx (2026-11-21, the stage's ARM audit, banjo_deko3d_command_stage_stream_ahead): the stream's lines were
  // written on the render thread's core and missed at their first load here (console run c42: a command's header and
  // its payload's first word were 13 % of the stage's samples). The line 'stream_ahead' bytes past each command is
  // prefetched: its address needs no load (the peek cursor's headers do), so the misses overlap the playing. PRFM
  // never faults (past the chunk's end too). 0: none; A/B 188's off half: none.
  const uint32_t pf = g_deko3d_stage && half != 188 ? keys.stream_ahead : 0u;
  // pgr4-nx (2026-12-10, core 3's host threads): the op census' switch once a chunk, not at every command: its
  // static's guard (an acquire load) and the call were 6.4 % of the stage thread on the line, with the census off.
  if (keys.census) [[unlikely]]
    CountOps(p, end);
  // pgr4-nx (2026-12-10, A/B 599): the peek cursor's first load of each command header was the stage thread's most
  // sampled line (14 % on the line: PeekPrefetch's switch): the stream was just written on the render thread's core.
  // The line kPeekLead bytes past the peek cursor is asked for as it moves on, so its headers are in by then (a hint).
  constexpr uint32_t kPeekLead = 384, kPeekLeadFar = 768;
  const bool peek_lead = ahead_max && keys.peek_lead && half != 599;
  const bool peek_lead_far = peek_lead && keys.peek_lead_far && half != 603;
#if defined(PLUME_DEKO3D)
  // pgr4-nx (2026-12-10, A/B 602): this run's bindTextures (the stage's thread is the only one that plays them).
  if (const bool mark = keys.mark_prefetch && half != 602; keys.mark_now != int8_t(mark)) [[unlikely]] {
    keys.mark_now = int8_t(mark);
    plume::Deko3DSetMarkPrefetch(mark);
  }
#endif
  const uint8_t *const chunk = p;
  p += kChunkStart;  // port 1655: the head that only has the way to the first named object
  const uint32_t lead = peek_lead ? kPeekLead : 0u, lead_far = peek_lead_far ? kPeekLeadFar : lead;  // pgr4-nx (A/B 603)
  // Port 1594: every line of the stream once and the next header first, or the two lines a command as before.
  const bool window_on = peek_lead && keys.window && half != 648;
  StreamWindow window(p, end, kPeekLead);
  const auto ask = [](uint64_t line) { __builtin_prefetch(reinterpret_cast<const void *>(uintptr_t(line))); };
  // Port 1655: from one command that names an object to the next (stage_names.h), no second cursor over every command. As far ahead as that
  // cursor was, a command counted as 64 bytes. Where one of the switches above is off, or the old line ahead on: as before.
  const bool chain = window_on && !pf && half != 1154;
  StageAhead named(chunk, end, ahead_max * 64u, kPeekLead);
  if (chain) [[likely]]
    named.Start(chunk, ask);
  const uint8_t *q = ahead_max && !chain ? p : end;  // the peek cursor: the next command not peeked yet
  if (window_on && !chain)
    window.Move(p, ask);
  // Port 1415 (host code round, 2026-12-27): the cursor's start apart, so that a command played moves it on by one without
  // a count of how far it is ahead (the same prefetches in the same order).
  for (uint32_t i = 1; i < ahead_max && q < end; ++i) {
    q = PeekPrefetch(q);
    if (window_on) [[likely]] {
      window.Move(q, ask);
      continue;
    }
    __builtin_prefetch(q + lead);
    __builtin_prefetch(q + lead_far);
  }
#if defined(PLUME_DEKO3D)
  // Port 1415: the stage's list is plume's deko3d list (it is what Deko3DPushUniform and the others below take it for), so
  // its calls are direct ones: each was two loads and an indirect call.
  using DL = plume::Deko3DCommandList;
#if defined(BANJO_SWITCH_NO_VULKAN)
  DL *const list = static_cast<DL *>(cmd);  // (no other list in this build: Wrap starts the worker for the stage alone)
#else
  DL *const list = g_deko3d_stage ? static_cast<DL *>(cmd) : nullptr;
#endif
#endif
  while (p < end) {
    const uint64_t head = HeadAt(p);
    const uint32_t op = uint16_t(head);
    const uint8_t *const next = p + (head >> 32);
    if (chain) [[likely]] {
      named.Move(next, ask, PrefetchNamed);
    } else {
      if (q < end) {
        q = PeekPrefetch(q);
        if (window_on) {
          window.Move(q, ask);
        } else {
          __builtin_prefetch(q + lead);
          __builtin_prefetch(q + lead_far);
        }
      }
      if (pf)
        __builtin_prefetch(p + pf);
    }
    p += sizeof(Header);
#if defined(PLUME_DEKO3D)
#if !defined(BANJO_SWITCH_NO_VULKAN)
    if (!list) [[unlikely]] {
      if (!PlayOne(cmd, op, p))
        return;
      p = next;
      continue;
    }
#endif
    switch (Op(op)) {  // the usual ones, their calls direct
    case kDraw: { const U32x4 &d = At<U32x4>(p); list->DL::drawInstanced(d.a, d.b, d.c, d.d); break; }
    case kDrawIndexed: {
      const DrawIndexed &d = At<DrawIndexed>(p);
      list->DL::drawIndexedInstanced(d.count, d.instances, d.first, d.base, d.first_instance);
      break;
    }
    case kD3DrawStreams: {  // port 1656
      const detail::DrawStreamsHead &d = At<detail::DrawStreamsHead>(p);
      const uint32_t streams = d.streams;
      list->bindVertexRanges(reinterpret_cast<const plume::Deko3DVertexRange *>(p), streams & 0x7FFFFFFFu);
      if (streams >> 31) [[likely]]
        list->DL::drawIndexedInstanced(d.count, d.instances, d.first, d.base, d.first_instance);
      else
        list->DL::drawInstanced(d.count, d.instances, d.first, d.first_instance);
      break;
    }
    case kSetPipeline: list->DL::setPipeline(static_cast<const plume::RenderPipeline *>(At<Ptr>(p).p)); break;
    case kSetGraphicsLayout:
      if (size_t(next - p) > sizeof(Ptr)) {  // port 1659: with all that the draws have bound (there are 64 ops, and no room for one more)
        const auto &b = At<plume::Deko3DDrawLayout>(p);
        plume::Deko3DBindDrawLayout(cmd, b);
        if (b.constants)
          g_stage_shared_address = b.constants + b.sharedOffset;  // (kD3BindUniform's, slot 2)
        break;
      }
      list->DL::setGraphicsPipelineLayout(static_cast<const plume::RenderPipelineLayout *>(At<Ptr>(p).p));
      break;
    case kSetGraphicsPush: {
      const PushHead &ph = At<PushHead>(p);
      const uint8_t *data = Array<uint8_t>(p, ph.size);
      list->DL::setGraphicsPushConstants(ph.range, data, ph.offset, ph.size);
      break;
    }
    case kSetGraphicsSet: {
      const SetHead &s = At<SetHead>(p);
      list->DL::setGraphicsDescriptorSet(static_cast<plume::RenderDescriptorSet *>(s.set), s.index);
      break;
    }
    case kSetGraphicsSetDynamic: {
      const SetHead &s = At<SetHead>(p);
      const uint32_t *offsets = Array<uint32_t>(p, s.count);
      list->DL::setGraphicsDescriptorSetDynamic(static_cast<plume::RenderDescriptorSet *>(s.set), s.index, offsets, s.count);
      break;
    }
    case kSetIndexBuffer: {
      const auto &v = At<plume::RenderIndexBufferView>(p);
      list->DL::setIndexBuffer(&v);
      break;
    }
    case kSetVertexBuffers: {
      const VbHead &v = At<VbHead>(p);
      const auto *views = Array<plume::RenderVertexBufferView>(p, v.count);
      const auto *slots = v.has_slots ? Array<plume::RenderInputSlot>(p, v.count) : nullptr;
      list->DL::setVertexBuffers(v.start, views, v.count, slots);
      break;
    }
    case kSetViewports: {
      const uint32_t n = At<CountHead>(p).count;
      list->DL::setViewports(Array<plume::RenderViewport>(p, n), n);
      break;
    }
    case kSetScissors: {
      const uint32_t n = At<CountHead>(p).count;
      list->DL::setScissors(Array<plume::RenderRect>(p, n), n);
      break;
    }
    case kSetFramebuffer: {
      const auto *const f = static_cast<const plume::RenderFramebuffer *>(At<Ptr>(p).p);
      list->DL::setFramebuffer(f);
      ::renut::gpu::stage_ahead::Framebuffer(f);  // port 1564
      break;
    }
    // Port 1659 (host code round 2, 2026-12-27): every frame has these too, one or a few a pass. They went through PlayOne: a call, a second
    // jump table and plume's interface each.
    case kClearColor: {
      const ClearColorHead &c = At<ClearColorHead>(p);
      list->DL::clearColor(c.attachment, c.color, Array<plume::RenderRect>(p, c.rects), c.rects);
      break;
    }
    case kClearDepthStencil: {
      const ClearDepthHead &c = At<ClearDepthHead>(p);
      list->DL::clearDepthStencil(c.depth != 0, c.stencil != 0, c.value, c.stencil_value, Array<plume::RenderRect>(p, c.rects), c.rects);
      break;
    }
    case kResolveTextureRegion: {
      const ResolveRegionHead &r = At<ResolveRegionHead>(p);
      const plume::RenderRect *rect = r.has_rect ? &At<plume::RenderRect>(p) : nullptr;
      list->DL::resolveTextureRegion(r.dst, r.x, r.y, r.src, rect, r.mode);
      break;
    }
    case kWriteTimestamp: {
      const QueryHead &q = At<QueryHead>(p);
      if (q.count) PlayQuery(*list, q);  // nfsmw-nx (2026-12-29)
      else list->DL::writeTimestamp(q.pool, q.first);
      break;
    }
    case kD3NextDrawCovers:  // port 1545
      plume::Deko3DNextDrawCovers(cmd, static_cast<const plume::RenderTexture *>(At<Ptr>(p).p));
      break;
    case kSetDepthBias: { const DepthBias &d = At<DepthBias>(p); list->DL::setDepthBias(d.bias, d.clamp, d.slope); break; }
    case kSetStencilReference: list->DL::setStencilReference(At<CountHead>(p).count); break;
    case kBarriers: {
      const Barriers &b = At<Barriers>(p);
      const auto *bb = Array<plume::RenderBufferBarrier>(p, b.buffers);
      const auto *tb = Array<plume::RenderTextureBarrier>(p, b.textures);
      list->DL::barriers(b.stages, bb, b.buffers, tb, b.textures);
      ::renut::gpu::stage_ahead::Barriers(tb, b.textures);  // port 1564
      break;
    }
    case kBlendConstants: plume::Deko3DSetBlendConstant(cmd, At<Floats4>(p).v); break;
    case kD3PushUniform: {
      const PushUniformHead &u = At<PushUniformHead>(p);
      const uint8_t *data = Array<uint8_t>(p, u.size);
      plume::Deko3DPushUniform(cmd, u.address, u.ubo_size, u.offset, data, u.size);
      if (u.address == g_stage_shared_address && uint64_t(u.offset) + u.size <= g_stage_shared.size())
        std::memcpy(g_stage_shared.data() + u.offset, data, u.size);
      break;
    }
    case kD3BindUniform: {
      const BindBufHead &b = At<BindBufHead>(p);
      plume::Deko3DBindUniform(cmd, b.slot, b.address, b.size);
      if (b.slot == kSharedUboSlot)
        g_stage_shared_address = b.address;
      break;
    }
    case kD3BindStorage: {
      const BindBufHead &b = At<BindBufHead>(p);
      plume::Deko3DBindStorage(cmd, b.slot, b.address, b.size);
      break;
    }
    case kD3SetSharedWords: {
      const SharedWordsHead &w = At<SharedWordsHead>(p);
      if (w.has) {
        const uint8_t *bytes = Array<uint8_t>(p, w.size);
        g_stage_shared.assign(bytes, bytes + w.size);
        plume::Deko3DSetSharedWords(cmd, g_stage_shared.data(), w.size);
      } else {
        plume::Deko3DSetSharedWords(cmd, nullptr, 0);
      }
      break;
    }
    case kD3SharedLines: plume::Deko3DSharedLinesWritten(cmd, At<CountHead>(p).count); break;
    case kD3BindFragTextures: {
      const FragTexHead &f = At<FragTexHead>(p);
      plume::Deko3DBindFragmentTextures(cmd, f.first, Array<uint32_t>(p, f.count), f.count);
      break;
    }
    case kD3BindFetchData: {
      const FetchHead &f = At<FetchHead>(p);
      plume::Deko3DBindFetchData(cmd, f.address, f.size);
      break;
    }
    case kD3DiscardNextDraw:
      if (next != p) [[unlikely]]  // port 2060: told from it by its length (there is no room for one more op)
        plume::Deko3DNextDrawIndirect(cmd, At<Word64Head>(p).word);
      else
        plume::Deko3DDiscardNextDraw(cmd);
      break;
    case kD3NextDrawBehind: PlayBehind(cmd, p, size_t(next - p)); break;
    case kD3SampleMask: plume::Deko3DSetSampleMask(cmd, At<CountHead>(p).count); break;
    case kD3NextPrimitive: plume::Deko3DSetNextPrimitive(cmd, At<CountHead>(p).count); break;
    case kD3BufferWait: {
      const BufferWaitHead &w = At<BufferWaitHead>(p);
      plume::Deko3DBufferWait(cmd, w.invalidate, w.counts != 0);
      break;
    }
    case kD3ImageTrack: plume::Deko3DApplyImageTrack(At<plume::Deko3DImageTrack>(p)); break;
    case kD3PushUniformRaw: {
      const PushUniformHead &u = At<PushUniformHead>(p);
      PlayPushRaw(cmd, u, p);
      break;
    }
    case kD3PushGroups: PlayPushGroups(cmd, p); break;  // port 1653
    case kD3PushLines: PlayPushLines(cmd, p); break;
    case kStageCall: {
      const CallHead &call = At<CallHead>(p);
      const uint8_t *args = Array<uint8_t>(p, call.size);
      call.fn(args);
      g_queue.CallMade(call.serial);  // banjo-nx (2026-11-21, item 5): the last StageCall the stage made
      g_stage_last_call = reinterpret_cast<const void *>(call.fn);  // port 1658
      break;
    }
    default:
      if (!PlayOne(cmd, op, p)) [[unlikely]]
        return;
    }
#else
    if (!PlayOne(cmd, op, p)) [[unlikely]]
      return;
#endif
    p = next;
  }
}

// The proxy. Render thread only.
class Recorder final : public plume::RenderCommandList {
public:
  plume::RenderCommandList *real = nullptr;

  // A command: its header, then its parts one after another, each at a multiple of 8 bytes, its chunk handed over behind
  // it once enough is recorded. (Port 1414, host code round, 2026-12-27: every command through one pattern; it was an
  // Emit with the size, a Put a part and a Done, the hand-over's flag in memory between them. The cursor and the room's
  // test: banjo_renut_record.h EmitBegin.)
  template <typename T>
  struct Items {  // 'n' of them behind each other
    const T *v;
    uint32_t n;
  };
  template <typename T>
  static constexpr size_t Size(uint32_t n = 1) {
    return (sizeof(T) * n + 7) & ~size_t(7);
  }
  template <typename T>
  static constexpr size_t PartSize(const T &) { return Size<T>(); }
  template <typename T>
  static constexpr size_t PartSize(const Items<T> &i) { return Size<T>(i.n); }
  template <typename T>
  [[gnu::always_inline]] static uint8_t *PutPart(uint8_t *p, const T &v) {
    // (as a T, its fields from their registers: a memcpy had it built on the stack by words and read back by lines)
    ::new (static_cast<void *>(p)) T(v);
    return p + Size<T>();
  }
  template <typename T>
  [[gnu::always_inline]] static uint8_t *PutPart(uint8_t *p, const Items<T> &i) {
    if (sizeof(T) >= 8 && i.n == 1)  // (a viewport, a scissor, a barrier: one is the usual number, no library call for it)
      std::memcpy(p, i.v, sizeof(T));
    else if (i.n)
      std::memcpy(p, i.v, sizeof(T) * i.n);
    return p + Size<T>(i.n);
  }
  template <typename... Parts>
  [[gnu::always_inline]] static void Record(Op op, const Parts &...parts) {
    const Emitted e = EmitBegin(op, (size_t(0) + ... + PartSize(parts)));
    if ((kOpsNamingObjects >> op) & 1u)  // (known where it is written)
      EmitNamed(e);
    [[maybe_unused]] uint8_t *p = e.at;
    ((p = PutPart(p, parts)), ...);
    EmitEnd(e);
  }

  // Hands the recorded chunk to the worker (always when 'full'; else once enough is recorded).
  [[gnu::noinline]] void Publish(bool full) {
    if (cur_) {
      const size_t used = size_t(g_emit.wp - cur_);  // (batch 3: the write pointer is the recorder's)
      if (used <= kChunkStart || !(full || g_emit.wp >= g_emit.publish_at))
        return;
      if (g_queue.Handed() - back_ >= kChunksWaiting) [[unlikely]]
        AwaitPlace();
      // ('real': every command since the last hand-over is for the list open now (Wrap).)
      // Port 1177 (mf2_nx, MasaGratoR, 2026-12-26; renut_wake_once): the one that wakes takes the flag, so a chunk published before
      // the worker has run again signals nobody.
      if (g_queue.Hand({cur_, real, used}, [] { return ::renut::gpu::render_thread::RenderWakeOnce(); }, [] {
            if (g_late_report.load(std::memory_order_relaxed)) [[unlikely]]  // port 1658
              g_woken_at.store(SteadyNs(), std::memory_order_relaxed);
          }))
        g_wakes.Add(1);
      g_chunks.Add(1);
      g_stream_bytes.Add(used);
      g_draw_streams.Add(std::exchange(g_emit.draw_streams, 0u));  // port 1656
    }
    cur_ = TakeChunk();
    ::new (static_cast<void *>(cur_)) Header{0, 0, uint32_t(kChunkStart)};  // port 1655: the way to the first named object starts here
    g_emit.wp = cur_ + kChunkStart;
    g_emit.named = cur_;
    g_emit.publish_at = cur_ + publish_bytes_;
  }
  // Port 1655: before any command, so that none has to ask whether there is a chunk.
  void Start(uint32_t commands) {
    publish_bytes_ = PublishBytes(commands);
    Publish(true);
  }

  void Drain() {
    Publish(true);
    const auto t0 = std::chrono::steady_clock::now();
    if (g_queue.Played() != g_queue.Handed()) {
      ::renut::gpu::render_thread::WaitScope wait("renderer: the command stage");
      g_queue.WaitPlayed(g_queue.Handed());
    }
    g_drains.Add(1);
    g_drain_wait_us.Add(uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()));
  }

  void begin() override {
    // banjo-nx (2026-11-21): plume's begin forgets the list's shared constants copy (Deko3DSetSharedWords): so does the
    // verify form (the renderer's own copy is zeroed with the new list, ResetBound, and set again at its first pushed
    // draw; a draw before that binds its shared constants from the ring). Emulator run stage_verify: 6 "differ" were
    // such draws, at the start of a list.
    shared_cpu_ = nullptr;
    shared_size_ = 0;
    Record(kBegin);
  }
  void end() override { Record(kEnd); }
  void barriers(plume::RenderBarrierStages stages, const plume::RenderBufferBarrier *bb, uint32_t bn,
                const plume::RenderTextureBarrier *tb, uint32_t tn) override {
    if (bn)
      ++buffer_waits_;  // banjo-nx (2026-11-21): plume's Deko3DBufferWaits counts these
    Record(kBarriers, Barriers{stages, bn, tn}, Items<plume::RenderBufferBarrier>{bb, bn},
           Items<plume::RenderTextureBarrier>{tb, tn});
  }
  void dispatch(uint32_t x, uint32_t y, uint32_t z) override {
    Record(kDispatch, U32x4{x, y, z, 0});
  }
  void traceRays(uint32_t, uint32_t, uint32_t, plume::RenderBufferReference,
                 const plume::RenderShaderBindingGroupsInfo &) override {
    Unsupported("traceRays");
  }
  void drawInstanced(uint32_t a, uint32_t b, uint32_t c, uint32_t d) override {
    VerifyShared();  // banjo-nx (2026-11-21): banjo_deko3d_command_stage_verify
    Record(kDraw, U32x4{a, b, c, d});
  }
  void drawIndexedInstanced(uint32_t a, uint32_t b, uint32_t c, int32_t d, uint32_t e) override {
    VerifyShared();  // banjo-nx (2026-11-21): banjo_deko3d_command_stage_verify
    Record(kDrawIndexed, DrawIndexed{a, b, c, d, e});
  }
  void setPipeline(const plume::RenderPipeline *pipeline) override { PutPtr(kSetPipeline, pipeline); }
  void setComputePipelineLayout(const plume::RenderPipelineLayout *l) override { PutPtr(kSetComputeLayout, l); }
  void setComputePushConstants(uint32_t range, const void *data, uint32_t offset, uint32_t size) override {
    Push(kSetComputePush, range, data, offset, size);
  }
  void setComputeDescriptorSet(plume::RenderDescriptorSet *set, uint32_t index) override {
    Record(kSetComputeSet, SetHead{set, index, 0});
  }
  void setGraphicsPipelineLayout(const plume::RenderPipelineLayout *l) override { PutPtr(kSetGraphicsLayout, l); }
  void setGraphicsPushConstants(uint32_t range, const void *data, uint32_t offset, uint32_t size) override {
    Push(kSetGraphicsPush, range, data, offset, size);
  }
  void setGraphicsDescriptorSet(plume::RenderDescriptorSet *set, uint32_t index) override {
    Record(kSetGraphicsSet, SetHead{set, index, 0});
  }
  void setGraphicsDescriptorSetDynamic(plume::RenderDescriptorSet *set, uint32_t index, const uint32_t *offsets,
                                       uint32_t count) override {
    Record(kSetGraphicsSetDynamic, SetHead{set, index, count}, Items<uint32_t>{offsets, count});
  }
  void setGraphicsRootDescriptor(plume::RenderBufferReference ref, uint32_t index) override {
    Record(kSetRootDescriptor, RootHead{ref, index});
  }
  void setRaytracingPipelineLayout(const plume::RenderPipelineLayout *) override { Unsupported("raytracing"); }
  void setRaytracingPushConstants(uint32_t, const void *, uint32_t, uint32_t) override { Unsupported("raytracing"); }
  void setRaytracingDescriptorSet(plume::RenderDescriptorSet *, uint32_t) override { Unsupported("raytracing"); }
  void setIndexBuffer(const plume::RenderIndexBufferView *view) override {
    Record(kSetIndexBuffer, *view);
  }
  void setVertexBuffers(uint32_t start, const plume::RenderVertexBufferView *views, uint32_t count,
                        const plume::RenderInputSlot *slots) override {
    Record(kSetVertexBuffers, VbHead{start, count, slots ? 1u : 0u}, Items<plume::RenderVertexBufferView>{views, count},
           Items<plume::RenderInputSlot>{slots, slots ? count : 0u});
  }
  void setViewports(const plume::RenderViewport *v, uint32_t count) override {
    Record(kSetViewports, CountHead{count}, Items<plume::RenderViewport>{v, count});
  }
  void setScissors(const plume::RenderRect *r, uint32_t count) override {
    Record(kSetScissors, CountHead{count}, Items<plume::RenderRect>{r, count});
  }
  void setFramebuffer(const plume::RenderFramebuffer *fb) override { PutPtr(kSetFramebuffer, fb); }
  void setDepthBias(float a, float b, float c) override {
    Record(kSetDepthBias, DepthBias{a, b, c});
  }
  void setStencilReference(uint32_t reference) override {
    Record(kSetStencilReference, CountHead{reference});
  }
  void clearColor(uint32_t attachment, plume::RenderColor color, const plume::RenderRect *rects,
                  uint32_t count) override {
    Record(kClearColor, ClearColorHead{attachment, color, count}, Items<plume::RenderRect>{rects, count});
  }
  void clearDepthStencil(bool depth, bool stencil, float value, uint32_t stencil_value,
                         const plume::RenderRect *rects, uint32_t count) override {
    Record(kClearDepthStencil, ClearDepthHead{depth ? 1u : 0u, stencil ? 1u : 0u, value, stencil_value, count},
           Items<plume::RenderRect>{rects, count});
  }
  void copyBufferRegion(plume::RenderBufferReference dst, plume::RenderBufferReference src, uint64_t size) override {
    Record(kCopyBufferRegion, CopyBufferRegion{dst, src, size});
  }
  void copyTextureRegion(const plume::RenderTextureCopyLocation &dst, const plume::RenderTextureCopyLocation &src,
                         uint32_t x, uint32_t y, uint32_t z, const plume::RenderBox *box) override {
    Record(kCopyTextureRegion, CopyTextureRegionHead{dst, src, x, y, z, box ? 1u : 0u},
           Items<plume::RenderBox>{box, box ? 1u : 0u});
  }
  void copyBuffer(const plume::RenderBuffer *dst, const plume::RenderBuffer *src) override {
    Record(kCopyBuffer, TwoPtr{dst, src});
  }
  void copyTexture(const plume::RenderTexture *dst, const plume::RenderTexture *src) override {
    Record(kCopyTexture, TwoPtr{dst, src});
  }
  void resolveTexture(const plume::RenderTexture *dst, const plume::RenderTexture *src) override {
    Record(kResolveTexture, TwoPtr{dst, src});
  }
  void resolveTextureRegion(const plume::RenderTexture *dst, uint32_t x, uint32_t y, const plume::RenderTexture *src,
                            const plume::RenderRect *rect, plume::RenderResolveMode mode) override {
    Record(kResolveTextureRegion, ResolveRegionHead{dst, x, y, src, rect ? 1u : 0u, mode},
           Items<plume::RenderRect>{rect, rect ? 1u : 0u});
  }
  void buildBottomLevelAS(const plume::RenderAccelerationStructure *, plume::RenderBufferReference,
                          const plume::RenderBottomLevelASBuildInfo &) override {
    Unsupported("acceleration structures");
  }
  void buildTopLevelAS(const plume::RenderAccelerationStructure *, plume::RenderBufferReference,
                       plume::RenderBufferReference, const plume::RenderTopLevelASBuildInfo &) override {
    Unsupported("acceleration structures");
  }
  void discardTexture(const plume::RenderTexture *texture) override { PutPtr(kDiscardTexture, texture); }
  void resetQueryPool(const plume::RenderQueryPool *pool, uint32_t first, uint32_t count) override {
    Record(kResetQueryPool, QueryHead{pool, first, count});
  }
  void writeTimestamp(const plume::RenderQueryPool *pool, uint32_t index) override {
    Record(kWriteTimestamp, QueryHead{pool, index, 0});
  }
  void beginOcclusionQuery(const plume::RenderQueryPool *pool, uint32_t index) override {  // nfsmw-nx (2026-12-15)
    Record(kWriteTimestamp, QueryHead{pool, index, kQueryBegins});
  }
  void endOcclusionQuery(const plume::RenderQueryPool *pool, uint32_t index) override {
    Record(kWriteTimestamp, QueryHead{pool, index, kQueryEnds});
  }
  void BlendConstants(const float rgba[4]) {
    Floats4 f;
    std::memcpy(f.v, rgba, sizeof(f.v));
    Record(kBlendConstants, f);
  }

  // banjo-nx (2026-11-21, the deko3d command stage): banjo_renut_record.h's wrappers.
  uint64_t buffer_waits_ = 0;
  void D3BindBuf(Op op, uint32_t slot, uint64_t address, uint32_t size) {
    Record(op, BindBufHead{address, slot, size});
  }
#if defined(PLUME_DEKO3D)
  void D3DrawLayout(const plume::Deko3DDrawLayout &b) {  // port 1659: told from the layout alone by its length
    static_assert(kPod<plume::Deko3DDrawLayout> && sizeof(plume::Deko3DDrawLayout) > sizeof(Ptr));
    Record(kSetGraphicsLayout, b);
  }
#endif
  const uint8_t *shared_cpu_ = nullptr;  // the render thread's copy (Deko3DSetSharedWords), for the verify form
  uint32_t shared_size_ = 0;
  void VerifyShared() {
    if (g_emit.verify) [[unlikely]]
      RecordShared();
  }
  // (port 1414: apart, the hash was in line in both draws)
  [[gnu::cold, gnu::noinline]] void RecordShared() {
    if (shared_cpu_)
      Record(kD3VerifyShared, VerifyHead{SharedHash(shared_cpu_, shared_size_), shared_size_, 0});
  }
  void D3SetSharedWords(const void *cpu, uint32_t size) {
    shared_cpu_ = static_cast<const uint8_t *>(cpu);
    shared_size_ = cpu ? size : 0u;
    const uint32_t n = cpu ? size : 0u;
    Record(kD3SetSharedWords, SharedWordsHead{n, cpu ? 1u : 0u}, Items<uint8_t>{static_cast<const uint8_t *>(cpu), n});
  }
  void D3Word(Op op, uint32_t v) {
    Record(op, CountHead{v});
  }
  void D3Bare(Op op) {
    Record(op);
  }
  void D3Word64(Op op, uint64_t v) { Record(op, Word64Head{v}); }  // port 2060
  void D3MarksBegin(const plume::RenderTexture *image, bool shared) { Record(kD3NextDrawBehind, Ptr{image}, Ptr{shared ? image : nullptr}); }  // port 1976
  void D3ReadsStencil(const plume::RenderTexture *image) { Record(kD3NextDrawBehind, Ptr{nullptr}, Ptr{image}); }  // port 1979
  void D3MarksEnd(const MarksEndHead &e) { Record(kD3NextDrawBehind, e); }
  void D3FragTextures(uint32_t first, const uint32_t *slots, uint32_t count) {
    Record(kD3BindFragTextures, FragTexHead{first, count}, Items<uint32_t>{slots, count});
  }
  void D3Ptr(Op op, const void *ptr) { PutPtr(op, ptr); }
  void D3Blit(const BlitHead &b) {  // pgr4-nx (2026-12-11)
    Record(kD3BlitScaled, b);
  }
  void D3ResolveLayer(const LayerResolveHead &r) {  // pgr4-nx (2026-12-11)
    Record(kD3ResolveLayer, r);
  }
#if defined(PLUME_DEKO3D)
  void D3DispatchRaw(const RawDispatchHead &r) {  // port 1340
    Record(kD3DispatchRaw, r);
  }
#endif
  void D3FetchData(uint64_t address, uint32_t size) {
    Record(kD3BindFetchData, FetchHead{address, size, 0});
  }
  void D3BufferWait(uint32_t invalidate, bool counts) {
    if (counts)
      ++buffer_waits_;
    Record(kD3BufferWait, BufferWaitHead{invalidate, counts ? 1u : 0u});
  }
  void D3ReportCounter(const void *pool, uint32_t index, uint32_t counter) {
    Record(kD3ReportCounter, ReportHead{pool, index, counter});
  }
#if defined(PLUME_DEKO3D)
  void D3ImageTrack(const plume::Deko3DImageTrack &track) {
    Record(kD3ImageTrack, track);
  }
#endif
  bool Pending() const { return size_t(g_emit.wp - cur_) > kChunkStart; }  // (both null before the first chunk)
  uint64_t calls_ = 0;  // StageCall's serials (render thread)
  uint64_t Call(void (*fn)(const void *), const void *args, uint32_t size) {
    const uint64_t serial = ++calls_;
    Record(kStageCall, CallHead{fn, serial, size, 0}, Items<uint8_t>{static_cast<const uint8_t *>(args), size});
    return serial;
  }
  void HandNow() { Publish(true); }
  void RoomFor(size_t size) {  // a command larger than kEmitRoom
    if (size > size_t(cur_ + kChunkBytes - g_emit.wp))
      Publish(true);
  }
  void HandEnough() { Publish(false); }

private:
  uint8_t *cur_ = nullptr;  // the chunk being recorded
  size_t publish_bytes_ = PublishBytes(kPublishCommands);  // port 1655
  // (the write cursor, which was members here: g_emit since 2026-12-09, banjo_renut_record.h)

  // Port 1650: the chunks played since the last look back here, by their count alone (the stage gave each back under the mutex), and the next
  // one: the last played, whose lines are the likeliest to be in the L2 still, as before.
  uint64_t back_ = 0;        // the chunks taken back so far, in the order they went
  uint8_t *free_ = nullptr;  // the one taken back last; each has the one before it in its first bytes
  void TakeBack() {
    for (const uint64_t played = g_queue.Played(); back_ != played; ++back_) {
      uint8_t *const chunk = g_queue.At(back_).bytes;
      std::memcpy(chunk, &free_, sizeof(free_));
      free_ = chunk;
    }
  }
  uint8_t *TakeChunk() {
    TakeBack();
    uint8_t *const chunk = free_;
    if (!chunk) [[unlikely]]
      return new uint8_t[kChunkBytes];
    std::memcpy(&free_, chunk, sizeof(free_));
    return chunk;
  }
  // kChunksWaiting chunks not taken back: those played are, and one more is waited for if none was.
  [[gnu::cold, gnu::noinline]] void AwaitPlace() {
    if (g_queue.Handed() - g_queue.Played() >= kChunksWaiting) {
      ::renut::gpu::render_thread::WaitScope wait("renderer: the command stage, 128 chunks behind");
      g_queue.WaitPlayed(g_queue.Handed() - kChunksWaiting + 1);
    }
    TakeBack();
  }

  void PutPtr(Op op, const void *ptr) {
    Record(op, Ptr{ptr});
  }
  void Push(Op op, uint32_t range, const void *data, uint32_t offset, uint32_t size) {
    if (size == 0) {
      // plume reads the whole range then, whose size the proxy does not know: every caller gives it (package 28b).
      static bool logged = false;
      if (!logged) {
        logged = true;
        REXLOG_ERROR("[renut] record worker: push constants without a size (range {}); not recorded", range);
      }
      return;
    }
    Record(op, PushHead{range, offset, size}, Items<uint8_t>{static_cast<const uint8_t *>(data), size});
  }
  static void Unsupported(const char *what) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      REXLOG_ERROR("[renut] record worker: {} is not recorded (Renut's renderer does not use it)", what);
    }
  }
};

Recorder g_recorder;
static_assert(sizeof(Header) == 8 && offsetof(Header, op) == 0 && offsetof(Header, size) == 4);
static_assert(sizeof(PushUniformHead) == 24 && sizeof(CountHead) == 4 && sizeof(FetchHead) == 16);
static_assert(kEmitOpD3PushUniform == kD3PushUniform && kEmitOpD3SharedLines == kD3SharedLines &&
              kEmitOpD3BindFetchData == kD3BindFetchData && kEmitOpD3PushUniformRaw == kD3PushUniformRaw &&
              kEmitOpD3PushGroups == kD3PushGroups && kEmitOpD3PushLines == kD3PushLines && kEmitOpD3DrawStreams == kD3DrawStreams);
static_assert(kEmitRoom < kChunkBytes - kPublishBytes);  // (and more than the seldom command that asks nobody: VerifyShared's)
static_assert((kChunkBytes >> 3) <= UINT16_MAX && offsetof(Header, way) == 2);  // port 1655: EmitNamed
static_assert(kOpsNamingObjects == (OpBit(kSetPipeline) | OpBit(kSetIndexBuffer) | OpBit(kSetFramebuffer) | OpBit(kD3BindMemExport)));  // (the
              // first two are written by banjo_renut_record.h as well, each with its EmitNamed)
static_assert(kEmitOpSetPipeline == kSetPipeline && sizeof(Ptr) == 8);  // pgr4-nx (A/B 588)
static_assert(kEmitOpDraw == kDraw && kEmitOpDrawIndexed == kDrawIndexed && kEmitOpSetIndexBuffer == kSetIndexBuffer &&
              kEmitOpSetVertexBuffers == kSetVertexBuffers && sizeof(VbHead) == 12 && sizeof(DrawIndexed) == 20 &&
              sizeof(U32x4) == 16);  // pgr4-nx (A/B 588): banjo_renut_record.h's inline draws and binds
}  // namespace
EmitCursor g_emit;  // pgr4-nx (2026-12-09): see banjo_renut_record.h
void EmitRoomFor(size_t size) {
  g_recorder.RoomFor(size);
}
void EmitPublishDue() { g_recorder.HandEnough(); }
namespace {
// banjo-nx (2026-11-21, the deko3d command stage): a list is open on the proxy (between the Wrap that gave it and the
// next Wrap); the image tables' updates then go into the stream (render thread only).
bool g_stage_list = false;
std::atomic<uint64_t> g_image_tracks{0}, g_image_tracks_direct{0}, g_image_tracks_other_thread{0};

#if defined(PLUME_DEKO3D)
std::atomic<uint64_t> g_destroy_drains{0};
// pgr4-nx (2026-12-05): those drains by the object's kind (plume_deko3d.h Deko3DBeforeDestroy: 1-8).
std::atomic<uint64_t> g_destroy_drain_kinds[9]{};
// banjo-nx (2026-11-21, batch 2): RetiredFreeScope's flag and the destructors it let go without a drain.
bool g_retired_free = false;
std::atomic<uint64_t> g_retired_free_skips{0};
// plume's object destructors (g_deko3dBeforeDestroyHook): on the render thread with a stage list open and anything
// recorded not played yet, the stage plays it all first (a command naming the object may be among it). The objects
// retired with the frame go when the stream is empty (the frame's drain came first): a test, no wait.
void BeforeDestroyHook(int kind) {
  if (!g_stage_list || !Recording())
    return;
  if (g_retired_free) {
    g_retired_free_skips.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (g_recorder.Pending() || g_queue.Played() != g_queue.Handed()) {
    g_recorder.Drain();
    g_destroy_drains.fetch_add(1, std::memory_order_relaxed);
    g_destroy_drain_kinds[kind >= 1 && kind <= 8 ? kind : 0].fetch_add(1, std::memory_order_relaxed);
  }
}

// plume's setTexture, any thread: on the render thread with a stage list open, the image tables' update goes into the
// stream, after the draws recorded so far (the stage reads the tables in bindTextures and markSampled); else plume writes
// it now. (setTexture's callers hold State.mutex: the render thread's work, or none of it running.)
bool ImageTrackHook(const plume::Deko3DImageTrack &track) {
  if (!g_stage_list || !Recording()) {
    if (g_stage_list)
      g_image_tracks_other_thread.fetch_add(1, std::memory_order_relaxed);
    else
      g_image_tracks_direct.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  g_recorder.D3ImageTrack(track);
  g_image_tracks.fetch_add(1, std::memory_order_relaxed);
  return true;
}
#endif

[[gnu::cold, gnu::noinline]] void StartWorker(bool deko3d) {
  g_started = true;
  uint32_t commands = kPublishCommands;
#if defined(PLUME_DEKO3D)
  if (deko3d) {
    g_deko3d_stage = true;  // before the worker starts (it reads it once)
    commands = uint32_t(REXCVAR_GET(banjo_deko3d_command_stage_batch));
    g_emit.verify = REXCVAR_GET(banjo_deko3d_command_stage_verify);
    g_emit.proxy = &g_recorder;
    plume::Deko3DSetImageTrackHook(&ImageTrackHook);
    plume::g_deko3dBeforeDestroyHook = &BeforeDestroyHook;
  }
#else
  (void)deko3d;
#endif
  g_recorder.Start(commands);  // port 1655
  StartLongLivedThread(&Worker, 256u << 10);
}
}  // namespace

plume::RenderCommandList *Wrap(plume::RenderCommandList *real) {
  t_recording_thread = true;
  g_direct = ::renut::gpu::render_thread::DirectOn();
  // Vulkan: the blend constant is played as a Vulkan command (SetBlendConstant's own call). deko3d: the command stage.
  const bool deko3d = ::renut::gpu::IsDeko3D();
  const bool use = real && (deko3d ? StageOn() : (::renut::gpu::IsVulkan() && On()));
  if (!use) {
    // banjo-nx (2026-11-21): from the stage to direct recording (an A/B half): what the stream still holds (image tables'
    // updates made since the last drain) is played first, so they stay in order with what the render thread does now.
    if (g_stage_list) {
      g_stage_list = false;
      if (g_recorder.Pending() || g_started)
        g_recorder.Drain();
    }
    g_direct_lists.Add(1);
    return real;
  }
  if (!g_started) [[unlikely]]  // (the render thread's alone, as every use of the recorder)
    StartWorker(deko3d);
  // Every earlier list was drained before its submit: the stream holds no command for an earlier list here (at most
  // image tables' updates, which name no list), so the target switches cleanly.
  g_recorder.real = real;
  g_stage_list = deko3d;
  g_lists.Add(1);
  return &g_recorder;
}

#if defined(PLUME_DEKO3D)
namespace detail {
// (PushUniform, SharedLinesWritten, BindFetchData, PushUniformRawBegin/End: inline in the header since 2026-12-09)
void BindUniform(uint32_t slot, uint64_t address, uint32_t size) { g_recorder.D3BindBuf(kD3BindUniform, slot, address, size); }
void BindDrawLayout(const plume::Deko3DDrawLayout &b) {
  g_recorder.D3DrawLayout(b);
  g_draw_layouts.Add(1);
}
void BindStorage(uint32_t slot, uint64_t address, uint32_t size) { g_recorder.D3BindBuf(kD3BindStorage, slot, address, size); }
void BindComputeImage(uint32_t binding, const plume::RenderDescriptorSet *set, uint32_t descriptorIndex) {
  g_recorder.D3BindBuf(kD3BindComputeImage, binding, uint64_t(uintptr_t(set)), descriptorIndex);  // ssasr-nx (2026-12-01)
}
void SetSharedWords(const void *cpu, uint32_t size) { g_recorder.D3SetSharedWords(cpu, size); }
void BindFragmentTextures(uint32_t first, const uint32_t *slots, uint32_t count) {
  g_recorder.D3FragTextures(first, slots, count);
}
void BindMemExport(const plume::RenderBuffer *buffer) { g_recorder.D3Ptr(kD3BindMemExport, buffer); }
void FlushL2() { g_recorder.D3Bare(kD3FlushL2); }
void DiscardNextDraw() { g_recorder.D3Bare(kD3DiscardNextDraw); }
void NextDrawIndirect(uint64_t address) { g_recorder.D3Word64(kD3DiscardNextDraw, address); }  // port 2060
void NextDrawBehind() { g_recorder.D3Bare(kD3NextDrawBehind); }  // port 1538
void NextDrawCovers(const plume::RenderTexture *image) { g_recorder.D3Ptr(kD3NextDrawCovers, image); }  // port 1545
// Port 1976 (there are 64 ops, and no room for one more: they are told from the one of port 1538 by their lengths).
void DepthMark(uint32_t number) { g_recorder.D3Word(kD3NextDrawBehind, number); }
void DepthMarksBegin(const plume::RenderTexture *image, bool shared) { g_recorder.D3MarksBegin(image, shared); }
void ReadsStencil(const plume::RenderTexture *image) { g_recorder.D3ReadsStencil(image); }  // port 1979
void DepthMarksEnd(uint64_t address, uint32_t size, uint32_t count, uint32_t who) { g_recorder.D3MarksEnd({address, size, count, who, 0u}); }
void InvalidateZcull() { g_recorder.D3Bare(kD3InvalidateZcull); }  // port 426
void BlitScaled(const plume::RenderTexture *dst, const plume::RenderTexture *src, uint32_t src_w, uint32_t src_h,
                uint32_t dst_w, uint32_t dst_h, bool linear) {  // pgr4-nx (2026-12-11)
  g_recorder.D3Blit(BlitHead{dst, src, src_w, src_h, dst_w, dst_h, linear ? 1u : 0u, 0u});
}
void ResolveLayer(const plume::RenderTexture *dst, uint32_t layer, const plume::RenderTexture *src) {  // pgr4-nx
  g_recorder.D3ResolveLayer(LayerResolveHead{dst, src, layer, 0u});
}
void DispatchRaw(const plume::RenderPipeline *pipeline, const plume::Deko3DRawBinds &binds, uint32_t x, uint32_t y, uint32_t z) {
  g_recorder.D3DispatchRaw(RawDispatchHead{pipeline, binds, x, y, z, 0u});  // port 1340
}
void SetSampleMask(uint32_t mask) { g_recorder.D3Word(kD3SampleMask, mask); }
void SetNextPrimitive(uint32_t primitive) { g_recorder.D3Word(kD3NextPrimitive, primitive); }
void CondDrawNext(const plume::RenderTexture *image) { g_recorder.D3Ptr(kD3CondDrawNext, image); }  // port 1174
void CondDrawOverwritten(const plume::RenderTexture *image) { g_recorder.D3Ptr(kD3CondDrawOverwritten, image); }
void BufferWait(uint32_t invalidate, bool countsAsBufferWait) { g_recorder.D3BufferWait(invalidate, countsAsBufferWait); }
uint64_t BufferWaits() { return g_recorder.buffer_waits_; }
void ReportCounter(const plume::RenderQueryPool *pool, uint32_t index, uint32_t counter) {
  g_recorder.D3ReportCounter(pool, index, counter);
}
}  // namespace detail
#endif

void Drain() {
  if (g_started)
    g_recorder.Drain();
}

uint64_t StageCall(void (*fn)(const void *args), const void *args, uint32_t size) {
  return g_recorder.Call(fn, args, size);
}

// pgr4-nx (2026-12-08, A/B 526): the kick copier's thread on the stage's core, one priority step below the stage, so it
// takes the time the stage leaves (the core was ~55 % idle in PGR4's race).
void OnKickCopierStart() {
#if REX_PLATFORM_SWITCH
  const int priority = std::min(int(REXCVAR_GET(banjo_deko3d_command_stage_priority)) + 1, 0x3F);
  const bool system = RexSwitchSystemCore() >= 0;
  const int core = StageCore();
  const bool moved = system || core < 0 ? RexSwitchMoveCurrentThreadToSystemCore(priority)
                                        : RexSwitchSetCurrentThreadCoresWithSystem(core, 1u << core) &&
                                              RexSwitchSetCurrentThreadPriorityOk(priority);
  NameHostThread("renut kick copies");
  REXLOG_INFO("[renut] kick copier (renut_kick_copies_off_thread): thread on {} core {}{} at priority 0x{:X}",
              system ? "the system" : core >= 0 ? "the fallback" : "no", core, moved ? "" : " (NOT accepted)", priority);
#endif
}

void Hand() {
  if (g_started && g_recorder.Pending())
    g_recorder.HandNow();
}

bool StageCallDone(uint64_t serial) { return !serial || g_queue.CallsMade() >= serial; }  // port 1255

void WaitStageCall(uint64_t serial) {
  if (StageCallDone(serial))
    return;
  if (g_recorder.Pending())
    g_recorder.HandNow();  // (the call may be in the chunk still being recorded)
  const auto t0 = std::chrono::steady_clock::now();
  {
    ::renut::gpu::render_thread::WaitScope wait("renderer: a call of the command stage's");
    g_queue.WaitCall(serial);
  }
  g_drain_wait_us.Add(uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count()));
}

void WaitHandedStageCall(uint64_t serial) {  // port 1821
  if (!StageCallDone(serial))
    g_queue.WaitCall(serial);
}

// banjo-nx (2026-11-21, batch 2): banjo_deko3d_stage_retired_free.
RetiredFreeScope::RetiredFreeScope(bool played) {
#if defined(PLUME_DEKO3D)
  static std::atomic<int8_t> key_slot{0};  // port 1178
  const bool key = ::rex::LatchedFlag(key_slot, [] { return bool(REXCVAR_GET(banjo_deko3d_stage_retired_free)); });
  on = played && key && !g_retired_free;
  if (on)
    g_retired_free = true;
#else
  (void)played;
  on = false;
#endif
}
RetiredFreeScope::~RetiredFreeScope() {
#if defined(PLUME_DEKO3D)
  if (on)
    g_retired_free = false;
#endif
}

WithoutTurnScope::WithoutTurnScope() : was(t_without_turn) {
  t_without_turn = true;
}
WithoutTurnScope::~WithoutTurnScope() {
  t_without_turn = was;
}

bool SetBlendConstants(plume::RenderCommandList *cmd, const float rgba[4]) {
  if (cmd != &g_recorder)
    return false;
  g_recorder.BlendConstants(rgba);
  return true;
}

bool IsProxy(const plume::RenderCommandList *cmd) {
  return cmd == &g_recorder;
}

// banjo-nx (2026-11-22, banjo_deko3d_command_stage_float, A/B 189): the calling thread (the stage's, the warm helper's)
// on cores 1-3 with core 3 preferred, or on core 3 alone, as the key and the A/B's half say; the system call only when
// that changes (its 'applied' is the thread's own: 0 unset, 1 core 3, 2 cores 1-3, 3 tt_stage_core).
void FollowStageCores(int &applied) {
#if REX_PLATFORM_SWITCH
  static std::atomic<int8_t> key_slot{0};  // port 1178
  const bool key = ::rex::LatchedFlag(key_slot, [] { return bool(REXCVAR_GET(banjo_deko3d_command_stage_float)); });
  static const int other = REXCVAR_GET(tt_stage_core);
  const int want = key && g_ab_off.load(std::memory_order_relaxed) != 189 ? 2 : other >= 0 && TtAbOn(100407) ? 3 : 1;
  if (want == applied)
    return;
  applied = want;
  const int sys = RexSwitchSystemCore();
  if (sys < 0)
    return;
  if (want == 2)
    (void)RexSwitchSetCurrentThreadCoresWithSystem(sys, 0xEu);
  else if (want == 3)
    (void)RexSwitchSetCurrentThreadCoresWithSystem(other, 1u << other);
  else
    (void)RexSwitchMoveCurrentThreadToSystemCore(-1);
#else
  (void)applied;
#endif
}

bool StageActive() { return StageOn(); }

void Shutdown() {
  if (!g_started)
    return;
  g_recorder.Drain();
  g_queue.Stop();
}

void Report(int seconds) {
  (void)seconds;
  const uint64_t lists = g_lists.Take();
  const uint64_t direct = g_direct_lists.Take();
  if (!lists && !g_started)
    return;
  const uint64_t bytes = g_stream_bytes.Take(), chunks = g_chunks.Take(), drains = g_drains.Take();
  const uint64_t wait_us = g_drain_wait_us.Take(), busy_us = g_worker_busy_us.Take(), wakes = g_wakes.Take();
  const uint64_t looks = g_worker_looks.Take(), sleeps = g_worker_sleeps.Take(), draw_streams = g_draw_streams.Take();
#if defined(PLUME_DEKO3D)
  const uint64_t destroy_drains = g_destroy_drains.exchange(0, std::memory_order_relaxed);
  const uint64_t retired_skips = g_retired_free_skips.exchange(0, std::memory_order_relaxed);
  uint64_t kinds[9];
  for (int i = 0; i < 9; ++i)
    kinds[i] = g_destroy_drain_kinds[i].exchange(0, std::memory_order_relaxed);
#else
  const uint64_t destroy_drains = 0;
  const uint64_t retired_skips = 0;
  const uint64_t kinds[9] = {};
#endif
  REXLOG_INFO("[renut] record worker (banjo_renut_record_worker{}): {} lists through it, {} direct; {:.1f} KB of commands in {} "
              "chunks ({} wakes), {} vertex streams in their draw's command (A/B 1155), the draws' layout {} times in one command (A/B 1158); worker playing {:.1f} ms, {} looks in vain, {} sleeps until a hand-over (renut_stage_idle_looks, A/B 1150), {} of them without a look (A/B 1157); "
              "the render thread waited {:.1f} ms in {} drains; image "
              "tables' updates {} in the stream, {} direct, {} off the render thread with a stage list open; drains "
              "before an object went {} (buffers {}, textures {}, descriptor sets {}, query pools {}, pipelines {}, views {}, compute {}, framebuffers {}; {} retired "
              "objects went without one); shared copies checked {}, differ {}{}",
              g_deko3d_stage ? ", banjo_deko3d_command_stage" : "", lists, direct, double(bytes) / 1024.0, chunks, wakes, draw_streams, g_draw_layouts.Take(),
              double(busy_us) / 1000.0, looks, sleeps, g_worker_straight.Take(), double(wait_us) / 1000.0, drains,
              g_image_tracks.exchange(0, std::memory_order_relaxed),
              g_image_tracks_direct.exchange(0, std::memory_order_relaxed),
              g_image_tracks_other_thread.exchange(0, std::memory_order_relaxed), destroy_drains, kinds[1], kinds[2],
              kinds[3], kinds[4], kinds[5], kinds[6], kinds[7], kinds[8], retired_skips,
              g_shared_checked.exchange(0, std::memory_order_relaxed), g_shared_differ.load(std::memory_order_relaxed),
              OpCensusReport());
  // Port 1310 (PES18-NX): the render thread's wait for the stage's present is as long as this.
  const StageLate::Counts late[2] = {g_stage_late[0].Take(), g_stage_late[1].Take()};
  for (int i = 0; i < 2; ++i) {
    const StageLate::Counts &l = late[i];
    if (l.sleeps && (l.over_16ms || late[1].sleeps))
      REXLOG_WARN("[renut] stage late (port 1310{}): its core back 2 / 16 / 100 ms or more after it was due {} / {} / {} times in {} "
                  "sleeps, {:.1f} ms in all, the worst {:.1f} ms: a thread of a higher priority had it",
                  i ? ", A/B 1016's off half, priority 0x2E" : "", l.over_2ms, l.over_16ms, l.over_100ms, l.sleeps,
                  double(l.late_us) / 1000.0, double(l.worst_us) / 1000.0);
  }
}

}  // namespace banjo::renut_gpu::record

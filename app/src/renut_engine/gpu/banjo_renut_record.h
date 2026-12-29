// banjo-nx (package 28b): banjo_renut_record_worker, Renut's renderer's command recording split across two threads.
//
// On the console the render thread was the limit (about 38 ms a frame at 1020 MHz), and a quarter of it was inside
// plume and NVK recording the Vulkan commands. While a command list is open the render thread now records into a
// proxy (the same plume::RenderCommandList calls, each one copied into a chunk of a command stream, its arrays with
// it), and a worker thread on another core plays the chunks on the real command list in the same order. Before the
// list is ended and submitted the render thread waits until the worker has played everything (Drain). The GPU gets
// the same commands in the same order, so the image is the same; what moves to the worker is the driver's work.
// banjo-nx's own renderer does the same (its deferred recording, -10-12 % a draw on the console in package 24b).
//
// banjo-nx (2026-11-21; banjo_deko3d_command_stage): the same on deko3d, the worker on the
// system core (core 3 in 4-core mode, ~70 % idle in Showdown Town) as the command stage: plume's deko3d command list
// and libdeko3d's encoding into command memory leave the render thread (about 12-14 % of it in console run c40). The
// renderer's deko3d calls that take the list (constant pushes, uniform and storage binds, the shared constants' CPU
// copy, waits, ...) go through the wrappers below, which record them on the proxy and call plume otherwise. Two things
// the list reads from the render thread's state are kept in stream order instead: the shared constants' copy that
// bindTextures reads (the stage keeps its own, from the recorded pushes to the shared buffer) and a descriptor set's
// image tables (plume's setTexture hands their update to the stream: Deko3DSetImageTrackHook).
#pragma once

#include <cstdint>
#include <cstring>  // pgr4-nx (2026-12-09): the inline emits

#include "renut_engine/gpu/stage_pushes.h"  // port 1653
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#include <plume_deko3d_raw_compute.h>  // port 1340
#endif

namespace plume {
struct RenderCommandList;
}

namespace banjo::renut_gpu::record {

// Render thread, when a list is opened (Video::EnsureCommandListLocked): the list to record into, the proxy over
// 'real' when banjo_renut_record_worker is on (Vulkan; in-run A/B target 14 not in its off half) or
// banjo_deko3d_command_stage (deko3d, 4-core mode; A/B 182), else 'real'.
plume::RenderCommandList *Wrap(plume::RenderCommandList *real);
// Render thread: every command recorded so far played on the real list (before it is ended and submitted).
void Drain();
// SetBlendConstant (backend.cpp) calls Vulkan on the real command buffer itself: on the proxy it is a command too.
// True when 'cmd' is the proxy (the constant is then recorded).
bool SetBlendConstants(plume::RenderCommandList *cmd, const float rgba[4]);
// True when 'cmd' is the proxy: banjo_renut_tuning's NVK prefetch hint is then given by the worker before it binds.
bool IsProxy(const plume::RenderCommandList *cmd);
// banjo-nx (2026-11-21): the deko3d command stage plays the lists (its key, 4-core mode, not A/B 182's off half).
bool StageActive();
// banjo-nx (2026-11-22, banjo_deko3d_command_stage_float, A/B 189): the calling thread on cores 1-3 (core 3 preferred)
// or on core 3 alone as the key and the A/B half say; 'applied' is the caller's (0 at first), the system call made only
// when it changes. The stage's thread and the warm helper's call it in their loops.
void FollowStageCores(int &applied);
void Shutdown();
void Report(int seconds);  // the "[renut] record worker" line

// banjo-nx (2026-11-21, the next batch's item 5, banjo_deko3d_stage_submit): a call the stage makes in stream order
// (the list's end and its submit, the present): 'fn' gets a copy of the 'size' bytes at 'args' (at most 256), on the
// stage's thread. Returns the call's serial (1, 2, ...). Render thread, on the proxy (IsProxy).
uint64_t StageCall(void (*fn)(const void *args), const void *args, uint32_t size);
// pgr4-nx (2026-12-08, A/B 526): the calling thread (render_thread.cpp's kick copier) placed on the stage's core, one
// priority step below the stage.
void OnKickCopierStart();
// Render thread: what is recorded so far handed to the stage now, without waiting for it.
void Hand();
// Render thread: until the stage has made call 'serial' (StageCall's answer; 0: none).
void WaitStageCall(uint64_t serial);
// Port 1255: whether the stage has made it (0: none, true), without waiting. What the call wrote can be read then.
bool StageCallDone(uint64_t serial);
// Port 1821: any thread, without the renderer's lock: the same wait for a call that was handed over (Hand) since it was made. Nothing is
// handed over here: what is being recorded is another thread's.
void WaitHandedStageCall(uint64_t serial);
// banjo-nx (2026-11-21, batch 2, banjo_deko3d_stage_retired_free): while one is alive with 'played' true, plume's
// object destructors do not drain the stage: the objects retired with a frame slot whose every command the stage has
// played (its staged submit waited for, or drained at its submit) go at DrainSlot, and no command after names them.
// Render thread.
struct RetiredFreeScope {
  explicit RetiredFreeScope(bool played);
  ~RetiredFreeScope();
  RetiredFreeScope(const RetiredFreeScope &) = delete;
  RetiredFreeScope &operator=(const RetiredFreeScope &) = delete;
  bool on;
};
// The direct mode (port 1800): the thread with the renderer's turn records. While one of these is alive its thread does so as well,
// without the turn: the overlay's own present (the UI's thread), a file read that waits for memexports. State().mutex is held as long:
// then nobody else is at the recorder.
struct WithoutTurnScope {
  WithoutTurnScope();
  ~WithoutTurnScope();
  WithoutTurnScope(const WithoutTurnScope &) = delete;
  WithoutTurnScope &operator=(const WithoutTurnScope &) = delete;
  bool was;
};

// pgr4-nx (2026-12-09, the inlining pass): the record stream's write cursor (render thread only; the recorder's in
// banjo_renut_record.cpp, which was its members), so the hot pushes below emit inline: a command is an 8-byte
// header (op, 0, its whole size) and its payload, 8-byte aligned; the chunk goes to the worker once 'due'.
// Port 1414 (host code round, 2026-12-27): a command's place and its hand-over are looked at in registers, and whether the chunk goes
// behind this command stays with the caller (Emitted): it was a flag in memory, written before the payload and read back after it.
// Port 1655 (host code round 2, 2026-12-27): a command's hand-over is one compare of its end with 'publish_at', and its place none:
//  - below 'publish_at' (kPublishBytes into the chunk at most) there is room for kEmitRoom bytes more, so only a command that may be
//    larger than that looks at the chunk's end (known where it is written, for nearly all of them); there is a chunk from StartWorker on;
//  - the commands were counted down to the hand-over as well (a word loaded, stored and tested at each). A chunk is as full as before when it
//    goes: the count's limit stands in 'publish_at' at kCommandBytes a command, less than the least that draws come to.
struct alignas(64) EmitCursor {
  uint8_t *wp = nullptr;
  uint8_t *publish_at = nullptr;  // (no chunk before StartWorker: both null)
  uint8_t *named = nullptr;       // the chunk's last command that names an object, or its start (EmitNamed)
  // Read with every command that the wrappers below record (render thread only, as the rest):
  plume::RenderCommandList *proxy = nullptr;  // the recorder, once the first Wrap has returned it (deko3d's stage)
  bool verify = false;                        // banjo_deko3d_command_stage_verify (the draws then carry a hash first)
  uint32_t draw_streams = 0;                  // port 1656: the streams that draws brought with them, for the 10 s line
};
constexpr size_t kEmitRoom = 128u << 10;  // under kChunkBytes - kPublishBytes (static_assert in banjo_renut_record.cpp)
#if defined(__SWITCH__)
[[gnu::visibility("hidden")]]  // (reached without the GOT)
#endif
extern EmitCursor g_emit;
// (the recorder under the name render/draw.cpp asks it by: the cursor's field, no variable of its own)
inline constexpr plume::RenderCommandList *const &g_proxy = g_emit.proxy;
[[gnu::cold, gnu::noinline]] void EmitRoomFor(size_t size);  // the chunk out and a new one in, when it has no room for 'size'
[[gnu::cold, gnu::noinline]] void EmitPublishDue();
struct Emitted {
  uint8_t *at;  // where the command's payload goes
  bool due;     // the chunk goes to the worker behind this command
};
[[gnu::always_inline]] inline Emitted EmitBegin(uint16_t op, size_t payload) {
  const size_t size = 8 + ((payload + 7) & ~size_t(7));
  if (size > kEmitRoom) [[unlikely]]
    EmitRoomFor(size);
  uint8_t *const p = g_emit.wp, *const next = p + size;
  g_emit.wp = next;
  const uint64_t head = uint64_t(op) | uint64_t(uint32_t(size)) << 32;
  std::memcpy(p, &head, sizeof(head));
  return {p + sizeof(head), next >= g_emit.publish_at};
}
// Port 1655: the command that EmitBegin gave names an object whose lines the stage asks for ahead (a pipeline, a framebuffer, a buffer; its
// address stands first in the payload): the way to it goes into the head of the one before it, or of the chunk's start, in steps of
// 8 bytes, so that the stage finds them without a look at every command between.
[[gnu::always_inline]] inline void EmitNamed(const Emitted &e) {
  uint8_t *const head = e.at - 8, *const before = g_emit.named;
  const uint16_t way = uint16_t(size_t(head - before) >> 3);
  g_emit.named = head;
  std::memcpy(before + 2, &way, sizeof(way));
}
// 32-bit words one after another, each from its register (an array of them copied goes over the stack first).
template <typename... Words>
[[gnu::always_inline]] inline void PutWords(uint8_t *p, Words... words) {
  static_assert(((sizeof(Words) == 4) && ...));
  ((std::memcpy(p, &words, 4), p += 4), ...);
}
[[gnu::always_inline]] inline void EmitEnd(const Emitted &e) {
  if (e.due) [[unlikely]]
    EmitPublishDue();
}
constexpr uint16_t kEmitOpD3PushUniform = 34, kEmitOpD3SharedLines = 38, kEmitOpD3BindFetchData = 41,
                   kEmitOpD3PushUniformRaw = 51, kEmitOpD3PushGroups = 61,
                   kEmitOpD3PushLines = 62, kEmitOpD3DrawStreams = 63;  // (static_assert in banjo_renut_record.cpp)
// pgr4-nx (2026-12-09, A/B 588): the draws' and the stream and index binds' commands (the recorder's kDraw,
// kDrawIndexed, kSetIndexBuffer, kSetVertexBuffers; static_assert in banjo_renut_record.cpp).
constexpr uint16_t kEmitOpDraw = 4, kEmitOpDrawIndexed = 5, kEmitOpSetPipeline = 6, kEmitOpSetIndexBuffer = 15,
                   kEmitOpSetVertexBuffers = 16;
#if defined(PLUME_DEKO3D)
namespace detail {
// pgr4-nx (2026-12-09, the inlining pass): inline (the recorder's D3PushUniform: the head, the payload, done).
[[gnu::always_inline]] inline void PushUniform(uint64_t address, uint32_t uboSize, uint32_t offset, const void *data,
                                              uint32_t size) {
  const Emitted e = EmitBegin(kEmitOpD3PushUniform, 24 + ((size_t(size) + 7) & ~size_t(7)));
  uint8_t *const p = e.at;
  std::memcpy(p, &address, 8);
  PutWords(p + 8, uboSize, offset, size, 0u);
  const uint8_t *const from = static_cast<const uint8_t *>(data);
#if defined(__aarch64__)
  if ((size & 15u) == 0 && size <= 1024u) {  // (the renderer's pushes: 16-byte multiples, a few hundred bytes)
    for (uint32_t at = 0; at < size; at += 16)
      vst1q_u8(p + 24 + at, vld1q_u8(from + at));
  } else
#endif
    if (size)
      std::memcpy(p + 24, from, size);
  EmitEnd(e);
}
void BindUniform(uint32_t slot, uint64_t address, uint32_t size);
void BindDrawLayout(const plume::Deko3DDrawLayout &b);  // port 1659
void BindStorage(uint32_t slot, uint64_t address, uint32_t size);
void BindComputeImage(uint32_t binding, const plume::RenderDescriptorSet *set, uint32_t descriptorIndex);  // ssasr-nx
void SetSharedWords(const void *cpu, uint32_t size);
[[gnu::always_inline]] inline void SharedLinesWritten(uint32_t lines) {  // pgr4-nx (2026-12-09): inline
  const Emitted e = EmitBegin(kEmitOpD3SharedLines, 8);
  std::memcpy(e.at, &lines, 4);
  EmitEnd(e);
}
void BindFragmentTextures(uint32_t first, const uint32_t *slots, uint32_t count);
void BindMemExport(const plume::RenderBuffer *buffer);
[[gnu::always_inline]] inline void BindFetchData(uint64_t address, uint32_t size) {  // pgr4-nx (2026-12-09): inline
  const Emitted e = EmitBegin(kEmitOpD3BindFetchData, 16);
  std::memcpy(e.at, &address, 8);
  PutWords(e.at + 8, size, 0u);
  EmitEnd(e);
}
void FlushL2();
void DiscardNextDraw();
void NextDrawIndirect(uint64_t address);  // port 2060
void NextDrawBehind();  // port 1538
void NextDrawCovers(const plume::RenderTexture *image);  // port 1545
void DepthMarksBegin(const plume::RenderTexture *image, bool shared);  // port 1976
void DepthMark(uint32_t number);  // (or port 1978's Deko3DMarkCounts::Say, which has its highest bit)
void DepthMarksEnd(uint64_t address, uint32_t size, uint32_t count, uint32_t who);
void ReadsStencil(const plume::RenderTexture *image);  // port 1979
void InvalidateZcull();  // port 426
void BlitScaled(const plume::RenderTexture *dst, const plume::RenderTexture *src, uint32_t src_w, uint32_t src_h,
                uint32_t dst_w, uint32_t dst_h, bool linear);  // pgr4-nx (2026-12-11)
void ResolveLayer(const plume::RenderTexture *dst, uint32_t layer, const plume::RenderTexture *src);  // pgr4-nx
void DispatchRaw(const plume::RenderPipeline *pipeline, const plume::Deko3DRawBinds &binds, uint32_t x, uint32_t y, uint32_t z);
void SetSampleMask(uint32_t mask);
void SetNextPrimitive(uint32_t primitive);
void CondDrawNext(const plume::RenderTexture *image);  // port 1174
void CondDrawOverwritten(const plume::RenderTexture *image);
void BufferWait(uint32_t invalidate, bool countsAsBufferWait);
uint64_t BufferWaits();
void ReportCounter(const plume::RenderQueryPool *pool, uint32_t index, uint32_t counter);
// banjo-nx (2026-11-21, the next batch's item 3, banjo_deko3d_stage_swap): a constant push whose 'size' bytes the
// caller writes at the answer as the guest has them (big-endian words); the stage swaps them (and with 'nanFlush'
// zeroes a word whose exponent is all ones, as CopyAndSwapGroup does) and pushes them. The caller writes the bytes,
// then calls PushUniformRawEnd, with no other call on the proxy between. Render thread, on the proxy.
// pgr4-nx (2026-12-09, the inlining pass): both inline.
[[gnu::always_inline]] inline uint8_t *PushUniformRawBegin(uint64_t address, uint32_t uboSize, uint32_t offset,
                                                         uint32_t size, bool nanFlush) {
  uint8_t *const p = EmitBegin(kEmitOpD3PushUniformRaw, 24 + ((size_t(size) + 7) & ~size_t(7))).at;
  std::memcpy(p, &address, 8);
  PutWords(p + 8, uboSize, offset, size, nanFlush ? 1u : 0u);
  return p + 24;
}
[[gnu::always_inline]] inline void PushUniformRawEnd() {  // (port 1414: EmitBegin's answer, from the cursor)
  if (g_emit.wp >= g_emit.publish_at) [[unlikely]]
    EmitPublishDue();
}
// Port 1653 (host code round 2, 2026-12-27; stage_pushes.h): every group of a float constant buffer that a draw pushes in one command
// (it was one a run of neighbours), the guest's bytes; the stage swaps them. 'groups' (group g is bit 63 - g) has 'count' bits set;
// copy(g, to) writes group g's 64 bytes to 'to' and makes no other call on the proxy. Render thread, on the proxy.
template <typename Copy>
[[gnu::always_inline]] inline void PushGroups(uint64_t address, uint64_t groups, uint32_t count, bool nanFlush, Copy &&copy) {
  using stage_pushes::GroupsHead;
  const Emitted e = EmitBegin(kEmitOpD3PushGroups, sizeof(GroupsHead) + size_t(count) * stage_pushes::kGroupBytes);
  const uint64_t tagged = address | uint64_t(nanFlush);
  std::memcpy(e.at, &tagged, 8);
  std::memcpy(e.at + 8, &groups, 8);
  uint8_t *to = e.at + sizeof(GroupsHead);
  for (uint64_t rest = groups; rest; to += stage_pushes::kGroupBytes) {
    const uint32_t g = uint32_t(std::countl_zero(rest));
    rest &= ~(uint64_t(1) << 63 >> g);
    copy(g, to);
  }
  EmitEnd(e);
}
// The lines 'lines' of the block 'now' ('size' bytes, a multiple of 16) for the uniform buffer at 'address', and what SharedLinesWritten
// says of them, in one command (it was one for the lines and one a run of them); the same bytes into 'held' on the way. Their number.
[[gnu::always_inline]] inline uint32_t PushLines(uint64_t address, uint32_t size, uint32_t lines, const uint8_t *now, uint8_t *held) {
  using namespace stage_pushes;
  const uint32_t bytes = LinesBytes(size, lines), whole = size / kGroupBytes;
  const Emitted e = EmitBegin(kEmitOpD3PushLines, sizeof(LinesHead) + bytes);
  std::memcpy(e.at, &address, 8);
  PutWords(e.at + 8, size, lines);
  uint8_t *to = e.at + sizeof(LinesHead);
  for (uint32_t rest = lines & LinesIn(size); rest; rest &= rest - 1) {
    const uint32_t line = uint32_t(std::countr_zero(rest)), at = line * kGroupBytes;
    if (line < whole) [[likely]] {
      Copy64(to, now + at);
      Copy64(held + at, now + at);
      to += kGroupBytes;
      continue;
    }
    for (uint32_t i = at; i < size; i += 16, to += 16) {  // the block's end, a part of a line
      std::memcpy(to, now + i, 16);
      std::memcpy(held + i, now + i, 16);
    }
  }
  EmitEnd(e);
  return bytes;
}
// pgr4-nx (2026-12-09, A/B 588): the recorder's drawInstanced, drawIndexedInstanced, setIndexBuffer and a one-stream
// setVertexBuffers, inline (their payloads as its Put and PutArray lay them out: 8-byte steps).
[[gnu::always_inline]] inline void Draw(uint32_t vertices, uint32_t instances, uint32_t first, uint32_t first_instance) {
  const Emitted e = EmitBegin(kEmitOpDraw, 16);
  PutWords(e.at, vertices, instances, first, first_instance);
  EmitEnd(e);
}
[[gnu::always_inline]] inline void DrawIndexed(uint32_t count, uint32_t instances, uint32_t first, int32_t base,
                                               uint32_t first_instance) {
  const Emitted e = EmitBegin(kEmitOpDrawIndexed, 20);
  PutWords(e.at, count, instances, first, base, first_instance, 0u);
  EmitEnd(e);
}
// Port 1656 (host code round 2, 2026-12-27; in-run A/B 1155): a draw and the vertex streams it binds in one command. A stream was a command
// of its own with the interface's view and slot (64 bytes, the buffer by its object, whose address the stage asked it for); it is 16
// bytes behind the draw's words now, the address already made. The streams are bound first, then the draw.
struct DrawStreamsHead {
  uint32_t count, instances, first;
  int32_t base;
  uint32_t first_instance;
  uint32_t streams;  // their number; bit 31: an indexed draw
};
[[gnu::always_inline]] inline void DrawStreams(bool indexed, uint32_t count, uint32_t instances, uint32_t first, int32_t base,
                                               uint32_t first_instance, const plume::Deko3DVertexRange *streams, uint32_t n) {
  static_assert(sizeof(DrawStreamsHead) == 24 && sizeof(plume::Deko3DVertexRange) == 16);
  const Emitted e = EmitBegin(kEmitOpD3DrawStreams, sizeof(DrawStreamsHead) + size_t(n) * sizeof(*streams));
  PutWords(e.at, count, instances, first, base, first_instance, n | uint32_t(indexed) << 31);
  uint8_t *to = e.at + sizeof(DrawStreamsHead);
  g_emit.draw_streams += n;
  do {
    std::memcpy(to, streams, sizeof(*streams));
    to += sizeof(*streams);
    ++streams;
  } while (--n);
  EmitEnd(e);
}
[[gnu::always_inline]] inline void SetPipeline(const plume::RenderPipeline *pipeline) {
  const Emitted e = EmitBegin(kEmitOpSetPipeline, 8);
  EmitNamed(e);
  std::memcpy(e.at, &pipeline, 8);
  EmitEnd(e);
}
[[gnu::always_inline]] inline void SetIndexBuffer(const plume::RenderIndexBufferView &view) {
  static_assert(sizeof(plume::RenderIndexBufferView) == 24);
  const Emitted e = EmitBegin(kEmitOpSetIndexBuffer, 24);
  EmitNamed(e);
  std::memcpy(e.at, &view, 24);
  EmitEnd(e);
}
[[gnu::always_inline]] inline void SetVertexBuffer(uint32_t start, const plume::RenderVertexBufferView &view,
                                                   const plume::RenderInputSlot &slot) {
  static_assert(sizeof(plume::RenderVertexBufferView) == 24 && sizeof(plume::RenderInputSlot) == 12);
  const Emitted e = EmitBegin(kEmitOpSetVertexBuffers, 16 + 24 + 16);  // VbHead, a view, a slot
  uint8_t *const p = e.at;
  PutWords(p, start, 1u, 1u, 0u);
  std::memcpy(p + 16, &view, 24);
  std::memcpy(p + 40, &slot, 12);
  EmitEnd(e);
}
}  // namespace detail
// pgr4-nx (A/B 588): whether 'cmd' takes detail's inline draws and binds (the proxy, without the stage's verify).
[[gnu::always_inline]] inline bool InlineOps(plume::RenderCommandList *cmd) { return cmd == g_emit.proxy && !g_emit.verify; }

// plume's deko3d calls that take a command list, recorded when 'cmd' is the proxy (the bool ones then answer true: no
// caller reads the answer). Render thread.
inline bool PushUniform(plume::RenderCommandList *cmd, uint64_t address, uint32_t uboSize, uint32_t offset,
                        const void *data, uint32_t size) {
  if (cmd == g_emit.proxy) {
    detail::PushUniform(address, uboSize, offset, data, size);
    return true;
  }
  return plume::Deko3DPushUniform(cmd, address, uboSize, offset, data, size);
}
inline bool BindUniform(plume::RenderCommandList *cmd, uint32_t slot, uint64_t address, uint32_t size) {
  if (cmd == g_emit.proxy) {
    detail::BindUniform(slot, address, size);
    return true;
  }
  return plume::Deko3DBindUniform(cmd, slot, address, size);
}
inline void BindDrawLayout(plume::RenderCommandList *cmd, const plume::Deko3DDrawLayout &b) {  // port 1659
  if (cmd == g_emit.proxy)
    detail::BindDrawLayout(b);
  else
    plume::Deko3DBindDrawLayout(cmd, b);
}
inline bool BindStorage(plume::RenderCommandList *cmd, uint32_t slot, uint64_t address, uint32_t size) {
  if (cmd == g_emit.proxy) {
    detail::BindStorage(slot, address, size);
    return true;
  }
  return plume::Deko3DBindStorage(cmd, slot, address, size);
}
// ssasr-nx (2026-12-01, the compute scan-out): plume::Deko3DBindComputeImage, recorded on the proxy (a cast of the proxy
// to plume's list wrote into the recorder: the first console runs' crashes).
inline void BindComputeImage(plume::RenderCommandList *cmd, uint32_t binding, const plume::RenderDescriptorSet *set,
                             uint32_t descriptorIndex) {
  if (cmd == g_emit.proxy)
    detail::BindComputeImage(binding, set, descriptorIndex);
  else
    plume::Deko3DBindComputeImage(cmd, binding, set, descriptorIndex);
}
inline bool SetSharedWords(plume::RenderCommandList *cmd, const void *cpu, uint32_t size) {
  if (cmd == g_emit.proxy) {
    detail::SetSharedWords(cpu, size);
    return true;
  }
  return plume::Deko3DSetSharedWords(cmd, cpu, size);
}
inline void SharedLinesWritten(plume::RenderCommandList *cmd, uint32_t lines) {
  if (cmd == g_emit.proxy)
    detail::SharedLinesWritten(lines);
  else
    plume::Deko3DSharedLinesWritten(cmd, lines);
}
inline bool BindFragmentTextures(plume::RenderCommandList *cmd, uint32_t first, const uint32_t *slots, uint32_t count) {
  if (cmd == g_emit.proxy) {
    detail::BindFragmentTextures(first, slots, count);
    return true;
  }
  return plume::Deko3DBindFragmentTextures(cmd, first, slots, count);
}
inline bool BindMemExport(plume::RenderCommandList *cmd, const plume::RenderBuffer *buffer) {
  if (cmd == g_emit.proxy) {
    detail::BindMemExport(buffer);
    return true;
  }
  return plume::Deko3DBindMemExport(cmd, buffer);
}
inline bool BindFetchData(plume::RenderCommandList *cmd, uint64_t address, uint32_t size) {
  if (cmd == g_emit.proxy) {
    detail::BindFetchData(address, size);
    return true;
  }
  return plume::Deko3DBindFetchData(cmd, address, size);
}
inline void FlushL2(plume::RenderCommandList *cmd) {
  if (cmd == g_emit.proxy)
    detail::FlushL2();
  else
    plume::Deko3DFlushL2(cmd);
}
inline void DiscardNextDraw(plume::RenderCommandList *cmd) {
  if (cmd == g_emit.proxy)
    detail::DiscardNextDraw();
  else
    plume::Deko3DDiscardNextDraw(cmd);
}
inline void NextDrawIndirect(plume::RenderCommandList *cmd, uint64_t address) {  // port 2060
  if (cmd == g_emit.proxy)
    detail::NextDrawIndirect(address);
  else
    plume::Deko3DNextDrawIndirect(cmd, address);
}
inline void NextDrawBehind(plume::RenderCommandList *cmd) {  // port 1538
  if (cmd == g_emit.proxy)
    detail::NextDrawBehind();
  else
    plume::Deko3DNextDrawBehind(cmd);
}
inline void NextDrawCovers(plume::RenderCommandList *cmd, const plume::RenderTexture *image) {  // port 1545
  if (cmd == g_emit.proxy)
    detail::NextDrawCovers(image);
  else
    plume::Deko3DNextDrawCovers(cmd, image);
}
// Port 1976: plume::Deko3DDepthMarksBegin, Deko3DDepthMark and Deko3DDepthMarksEnd on the list or recorded; port 1978: Deko3DNextDrawCounts.
inline void DepthMarksBegin(plume::RenderCommandList *cmd, const plume::RenderTexture *image, bool shared) {
  if (cmd == g_emit.proxy)
    detail::DepthMarksBegin(image, shared);
  else
    plume::Deko3DDepthMarksBegin(cmd, image, shared);
}
inline void DepthMark(plume::RenderCommandList *cmd, uint32_t number) {
  if (cmd == g_emit.proxy)
    detail::DepthMark(number);
  else
    plume::Deko3DDepthMark(cmd, number);
}
inline void NextDrawCounts(plume::RenderCommandList *cmd, uint32_t about) {
  if (cmd == g_emit.proxy)
    detail::DepthMark(about);
  else
    plume::Deko3DNextDrawCounts(cmd, about);
}
// Port 1979: plume::Deko3DReadsStencil.
inline void ReadsStencil(plume::RenderCommandList *cmd, const plume::RenderTexture *image) {
  if (cmd == g_emit.proxy)
    detail::ReadsStencil(image);
  else
    plume::Deko3DReadsStencil(cmd, image);
}
inline void DepthMarksEnd(plume::RenderCommandList *cmd, uint64_t address, uint32_t size, uint32_t count, uint32_t who) {
  if (cmd == g_emit.proxy)
    detail::DepthMarksEnd(address, size, count, who);
  else
    plume::Deko3DDepthMarksEnd(cmd, address, size, count, who);
}
// Port 426 (Theft4-NX): a plume call that takes the command list goes through here, so with the command stage on it is
// recorded for the stage (calling plume on the proxy casts the recorder to a deko3d list: Theft4-NX's U31 crash).
// pgr4-nx (2026-12-11): plume::Deko3DBlitScaled on the list or through the stage (e163 called plume directly with the
// proxy: the game closed at the race's first upscale with banjo_renut_upscale_filter 4).
inline void BlitScaled(plume::RenderCommandList *cmd, const plume::RenderTexture *dst, const plume::RenderTexture *src,
                       uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h, bool linear) {
  if (cmd == g_emit.proxy)
    detail::BlitScaled(dst, src, src_w, src_h, dst_w, dst_h, linear);
  else
    plume::Deko3DBlitScaled(cmd, dst, src, src_w, src_h, dst_w, dst_h, linear);
}
// Port 1340 (from mf2_nx, FSR 3.1; 2026-12-27): plume::Deko3DDispatchRaw on the list or recorded.
inline void DispatchRaw(plume::RenderCommandList *cmd, const plume::RenderPipeline *pipeline, const plume::Deko3DRawBinds &binds,
                        uint32_t x, uint32_t y, uint32_t z) {
  if (cmd == g_proxy)
    detail::DispatchRaw(pipeline, binds, x, y, z);
  else
    (void)plume::Deko3DDispatchRaw(cmd, pipeline, binds, x, y, z);
}
// Port 1345: plume::Deko3DAliasBarrier on the list or recorded (as a dispatch of no pipeline).
inline void AliasBarrier(plume::RenderCommandList *cmd) {
  if (cmd == g_proxy)
    detail::DispatchRaw(nullptr, plume::Deko3DRawBinds{}, 0, 0, 0);
  else
    plume::Deko3DAliasBarrier(cmd);
}
// pgr4-nx (2026-12-11, MSAA resolves): plume::Deko3DResolveLayer (a whole resolve into one layer of dst) on the list or
// through the stage.
inline void ResolveLayer(plume::RenderCommandList *cmd, const plume::RenderTexture *dst, uint32_t layer,
                         const plume::RenderTexture *src) {
  if (cmd == g_emit.proxy)
    detail::ResolveLayer(dst, layer, src);
  else
    plume::Deko3DResolveLayer(cmd, dst, layer, src);
}
inline void InvalidateZcull(plume::RenderCommandList *cmd) {
  if (cmd == g_emit.proxy)
    detail::InvalidateZcull();
  else
    plume::Deko3DInvalidateZcull(cmd);
}
inline void SetSampleMask(plume::RenderCommandList *cmd, uint32_t mask) {
  if (cmd == g_emit.proxy)
    detail::SetSampleMask(mask);
  else
    plume::Deko3DSetSampleMask(cmd, mask);
}
inline void SetNextPrimitive(plume::RenderCommandList *cmd, uint32_t primitive) {
  if (cmd == g_emit.proxy)
    detail::SetNextPrimitive(primitive);
  else
    plume::Deko3DSetNextPrimitive(cmd, primitive);
}
// Port 1174 (mf2_nx): plume::Deko3DCondDrawNext, Deko3DCondDrawOverwritten, in the list's own order (with the command
// stage the draws in between are recorded there, and so is what reads the image).
inline void CondDrawNext(plume::RenderCommandList *cmd, const plume::RenderTexture *image) {
  if (cmd == g_emit.proxy)
    detail::CondDrawNext(image);
  else
    plume::Deko3DCondDrawNext(cmd, image);
}
inline void CondDrawOverwritten(plume::RenderCommandList *cmd, const plume::RenderTexture *image) {
  if (cmd == g_emit.proxy)
    detail::CondDrawOverwritten(image);
  else
    plume::Deko3DCondDrawOverwritten(cmd, image);
}
inline void BufferWait(plume::RenderCommandList *cmd, uint32_t invalidate, bool countsAsBufferWait) {
  if (cmd == g_emit.proxy)
    detail::BufferWait(invalidate, countsAsBufferWait);
  else
    plume::Deko3DBufferWait(cmd, invalidate, countsAsBufferWait);
}
// The list's buffer barriers so far. On the proxy: those recorded through it, counted across its lists (a barrier
// recorded later is later on the GPU's one queue, whatever list it is in): the two sasrt tests that read it keep a wait
// at most once more than they would on the real lists.
inline uint64_t BufferWaits(const plume::RenderCommandList *cmd) {
  if (cmd == g_emit.proxy)
    return detail::BufferWaits();
  return plume::Deko3DBufferWaits(cmd);
}
inline void ReportCounter(plume::RenderCommandList *cmd, const plume::RenderQueryPool *pool, uint32_t index,
                          uint32_t counter) {
  if (cmd == g_emit.proxy)
    detail::ReportCounter(pool, index, counter);
  else
    plume::Deko3DReportCounter(cmd, pool, index, counter);
}
#endif  // PLUME_DEKO3D

// pgr4-nx (2026-12-10, core 3's host threads): the deko3d command stage's kernel thread handle (0: none, or not the
// Switch), for the A/B halves' stage thread a frame (banjo_renut_tuning.cpp).
uint32_t StageThreadHandle();

}  // namespace banjo::renut_gpu::record

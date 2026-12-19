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
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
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

// pgr4-nx (2026-12-09, the inlining pass): the record stream's write cursor (render thread only; the recorder's in
// banjo_renut_record.cpp, which was its members), so the hot pushes below emit inline: a command is an 8-byte
// header (op, 0, its whole size) and its payload, 8-byte aligned; the chunk goes to the worker once 'due'.
struct EmitCursor {
  uint8_t *wp = nullptr;
  uint8_t *end = nullptr;  // (no chunk yet: both null)
  uint8_t *publish_at = nullptr;
  uint32_t commands = 0;
  uint32_t publish_commands = 384;  // kPublishCommands (banjo_deko3d_command_stage_batch sets it)
  bool due = false;
};
constexpr uint32_t kEmitChunkPublishCommands = 384;
extern EmitCursor g_emit;
[[gnu::cold, gnu::noinline]] uint8_t *EmitSlow(uint16_t op, size_t size);  // the chunk full: published first
[[gnu::noinline]] void EmitPublishDue();
[[gnu::always_inline]] inline uint8_t *EmitInline(uint16_t op, size_t payload) {
  const size_t size = 8 + ((payload + 7) & ~size_t(7));
  uint8_t *const p = g_emit.wp;
  if (__builtin_expect(size_t(g_emit.end - p) < size, 0))
    return EmitSlow(op, size);
  uint8_t *const next = p + size;
  g_emit.wp = next;
  const uint32_t n = ++g_emit.commands;
  g_emit.due = next >= g_emit.publish_at || n >= g_emit.publish_commands;
  const uint64_t head = uint64_t(op) | uint64_t(uint32_t(size)) << 32;
  std::memcpy(p, &head, sizeof(head));
  return p + sizeof(head);
}
[[gnu::always_inline]] inline void EmitDone() {
  if (g_emit.due)
    EmitPublishDue();
}
constexpr uint16_t kEmitOpD3PushUniform = 34, kEmitOpD3SharedLines = 38, kEmitOpD3BindFetchData = 41,
                   kEmitOpD3PushUniformRaw = 51;  // (static_assert in banjo_renut_record.cpp)
// pgr4-nx (2026-12-09, A/B 588): the draws' and the stream and index binds' commands (the recorder's kDraw,
// kDrawIndexed, kSetIndexBuffer, kSetVertexBuffers; static_assert in banjo_renut_record.cpp).
constexpr uint16_t kEmitOpDraw = 4, kEmitOpDrawIndexed = 5, kEmitOpSetPipeline = 6, kEmitOpSetIndexBuffer = 15,
                   kEmitOpSetVertexBuffers = 16;
// The recorder's banjo_deko3d_command_stage_verify (its draws then carry the shared words' hash first: the calls).
extern bool g_record_verify;

#if defined(PLUME_DEKO3D)
// The proxy (null until the first Wrap that returns it): the wrappers' test, inline.
extern plume::RenderCommandList *g_proxy;

namespace detail {
// pgr4-nx (2026-12-09, the inlining pass): inline (the recorder's D3PushUniform: the head, the payload, done).
[[gnu::always_inline]] inline void PushUniform(uint64_t address, uint32_t uboSize, uint32_t offset, const void *data,
                                              uint32_t size) {
  uint8_t *const p = EmitInline(kEmitOpD3PushUniform, 24 + ((size_t(size) + 7) & ~size_t(7)));
  const uint32_t words[4] = {uboSize, offset, size, 0};
  std::memcpy(p, &address, 8);
  std::memcpy(p + 8, words, 16);
  const uint8_t *const from = static_cast<const uint8_t *>(data);
#if defined(__aarch64__)
  if ((size & 15u) == 0 && size <= 1024u) {  // (the renderer's pushes: 16-byte multiples, a few hundred bytes)
    for (uint32_t at = 0; at < size; at += 16)
      vst1q_u8(p + 24 + at, vld1q_u8(from + at));
  } else
#endif
    if (size)
      std::memcpy(p + 24, from, size);
  EmitDone();
}
void BindUniform(uint32_t slot, uint64_t address, uint32_t size);
void BindStorage(uint32_t slot, uint64_t address, uint32_t size);
void BindComputeImage(uint32_t binding, const plume::RenderDescriptorSet *set, uint32_t descriptorIndex);  // ssasr-nx
void SetSharedWords(const void *cpu, uint32_t size);
[[gnu::always_inline]] inline void SharedLinesWritten(uint32_t lines) {  // pgr4-nx (2026-12-09): inline
  std::memcpy(EmitInline(kEmitOpD3SharedLines, 8), &lines, 4);
  EmitDone();
}
void BindFragmentTextures(uint32_t first, const uint32_t *slots, uint32_t count);
void BindMemExport(const plume::RenderBuffer *buffer);
[[gnu::always_inline]] inline void BindFetchData(uint64_t address, uint32_t size) {  // pgr4-nx (2026-12-09): inline
  uint8_t *const p = EmitInline(kEmitOpD3BindFetchData, 16);
  const uint32_t words[2] = {size, 0};
  std::memcpy(p, &address, 8);
  std::memcpy(p + 8, words, 8);
  EmitDone();
}
void FlushL2();
void DiscardNextDraw();
void InvalidateZcull();  // port 426
void BlitScaled(const plume::RenderTexture *dst, const plume::RenderTexture *src, uint32_t src_w, uint32_t src_h,
                uint32_t dst_w, uint32_t dst_h, bool linear);  // pgr4-nx (2026-12-11)
void ResolveLayer(const plume::RenderTexture *dst, uint32_t layer, const plume::RenderTexture *src);  // pgr4-nx
void SetSampleMask(uint32_t mask);
void SetNextPrimitive(uint32_t primitive);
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
  uint8_t *const p = EmitInline(kEmitOpD3PushUniformRaw, 24 + ((size_t(size) + 7) & ~size_t(7)));
  const uint32_t words[4] = {uboSize, offset, size, nanFlush ? 1u : 0u};
  std::memcpy(p, &address, 8);
  std::memcpy(p + 8, words, 16);
  return p + 24;
}
[[gnu::always_inline]] inline void PushUniformRawEnd() { EmitDone(); }
// pgr4-nx (2026-12-09, A/B 588): the recorder's drawInstanced, drawIndexedInstanced, setIndexBuffer and a one-stream
// setVertexBuffers, inline (their payloads as its Put and PutArray lay them out: 8-byte steps).
[[gnu::always_inline]] inline void Draw(uint32_t vertices, uint32_t instances, uint32_t first, uint32_t first_instance) {
  uint8_t *const p = EmitInline(kEmitOpDraw, 16);
  const uint32_t w[4] = {vertices, instances, first, first_instance};
  std::memcpy(p, w, 16);
  EmitDone();
}
[[gnu::always_inline]] inline void DrawIndexed(uint32_t count, uint32_t instances, uint32_t first, int32_t base,
                                               uint32_t first_instance) {
  uint8_t *const p = EmitInline(kEmitOpDrawIndexed, 20);
  const uint32_t w[6] = {count, instances, first, uint32_t(base), first_instance, 0u};
  std::memcpy(p, w, 24);
  EmitDone();
}
[[gnu::always_inline]] inline void SetPipeline(const plume::RenderPipeline *pipeline) {
  std::memcpy(EmitInline(kEmitOpSetPipeline, 8), &pipeline, 8);
  EmitDone();
}
[[gnu::always_inline]] inline void SetIndexBuffer(const plume::RenderIndexBufferView &view) {
  static_assert(sizeof(plume::RenderIndexBufferView) == 24);
  std::memcpy(EmitInline(kEmitOpSetIndexBuffer, 24), &view, 24);
  EmitDone();
}
[[gnu::always_inline]] inline void SetVertexBuffer(uint32_t start, const plume::RenderVertexBufferView &view,
                                                   const plume::RenderInputSlot &slot) {
  static_assert(sizeof(plume::RenderVertexBufferView) == 24 && sizeof(plume::RenderInputSlot) == 12);
  uint8_t *const p = EmitInline(kEmitOpSetVertexBuffers, 16 + 24 + 16);  // VbHead, a view, a slot
  const uint32_t head[4] = {start, 1u, 1u, 0u};
  std::memcpy(p, head, 16);
  std::memcpy(p + 16, &view, 24);
  std::memcpy(p + 40, &slot, 12);
  EmitDone();
}
}  // namespace detail
// pgr4-nx (A/B 588): whether 'cmd' takes detail's inline draws and binds (the proxy, without the stage's verify).
[[gnu::always_inline]] inline bool InlineOps(plume::RenderCommandList *cmd) { return cmd == g_proxy && !g_record_verify; }

// plume's deko3d calls that take a command list, recorded when 'cmd' is the proxy (the bool ones then answer true: no
// caller reads the answer). Render thread.
inline bool PushUniform(plume::RenderCommandList *cmd, uint64_t address, uint32_t uboSize, uint32_t offset,
                        const void *data, uint32_t size) {
  if (cmd == g_proxy) {
    detail::PushUniform(address, uboSize, offset, data, size);
    return true;
  }
  return plume::Deko3DPushUniform(cmd, address, uboSize, offset, data, size);
}
inline bool BindUniform(plume::RenderCommandList *cmd, uint32_t slot, uint64_t address, uint32_t size) {
  if (cmd == g_proxy) {
    detail::BindUniform(slot, address, size);
    return true;
  }
  return plume::Deko3DBindUniform(cmd, slot, address, size);
}
inline bool BindStorage(plume::RenderCommandList *cmd, uint32_t slot, uint64_t address, uint32_t size) {
  if (cmd == g_proxy) {
    detail::BindStorage(slot, address, size);
    return true;
  }
  return plume::Deko3DBindStorage(cmd, slot, address, size);
}
// ssasr-nx (2026-12-01, the compute scan-out): plume::Deko3DBindComputeImage, recorded on the proxy (a cast of the proxy
// to plume's list wrote into the recorder: the first console runs' crashes).
inline void BindComputeImage(plume::RenderCommandList *cmd, uint32_t binding, const plume::RenderDescriptorSet *set,
                             uint32_t descriptorIndex) {
  if (cmd == g_proxy)
    detail::BindComputeImage(binding, set, descriptorIndex);
  else
    plume::Deko3DBindComputeImage(cmd, binding, set, descriptorIndex);
}
inline bool SetSharedWords(plume::RenderCommandList *cmd, const void *cpu, uint32_t size) {
  if (cmd == g_proxy) {
    detail::SetSharedWords(cpu, size);
    return true;
  }
  return plume::Deko3DSetSharedWords(cmd, cpu, size);
}
inline void SharedLinesWritten(plume::RenderCommandList *cmd, uint32_t lines) {
  if (cmd == g_proxy)
    detail::SharedLinesWritten(lines);
  else
    plume::Deko3DSharedLinesWritten(cmd, lines);
}
inline bool BindFragmentTextures(plume::RenderCommandList *cmd, uint32_t first, const uint32_t *slots, uint32_t count) {
  if (cmd == g_proxy) {
    detail::BindFragmentTextures(first, slots, count);
    return true;
  }
  return plume::Deko3DBindFragmentTextures(cmd, first, slots, count);
}
inline bool BindMemExport(plume::RenderCommandList *cmd, const plume::RenderBuffer *buffer) {
  if (cmd == g_proxy) {
    detail::BindMemExport(buffer);
    return true;
  }
  return plume::Deko3DBindMemExport(cmd, buffer);
}
inline bool BindFetchData(plume::RenderCommandList *cmd, uint64_t address, uint32_t size) {
  if (cmd == g_proxy) {
    detail::BindFetchData(address, size);
    return true;
  }
  return plume::Deko3DBindFetchData(cmd, address, size);
}
inline void FlushL2(plume::RenderCommandList *cmd) {
  if (cmd == g_proxy)
    detail::FlushL2();
  else
    plume::Deko3DFlushL2(cmd);
}
inline void DiscardNextDraw(plume::RenderCommandList *cmd) {
  if (cmd == g_proxy)
    detail::DiscardNextDraw();
  else
    plume::Deko3DDiscardNextDraw(cmd);
}
// Port 426 (Theft4-NX): a plume call that takes the command list goes through here, so with the command stage on it is
// recorded for the stage (calling plume on the proxy casts the recorder to a deko3d list: Theft4-NX's U31 crash).
// pgr4-nx (2026-12-11): plume::Deko3DBlitScaled on the list or through the stage (e163 called plume directly with the
// proxy: the game closed at the race's first upscale with banjo_renut_upscale_filter 4).
inline void BlitScaled(plume::RenderCommandList *cmd, const plume::RenderTexture *dst, const plume::RenderTexture *src,
                       uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h, bool linear) {
  if (cmd == g_proxy)
    detail::BlitScaled(dst, src, src_w, src_h, dst_w, dst_h, linear);
  else
    plume::Deko3DBlitScaled(cmd, dst, src, src_w, src_h, dst_w, dst_h, linear);
}
// pgr4-nx (2026-12-11, MSAA resolves): plume::Deko3DResolveLayer (a whole resolve into one layer of dst) on the list or
// through the stage.
inline void ResolveLayer(plume::RenderCommandList *cmd, const plume::RenderTexture *dst, uint32_t layer,
                         const plume::RenderTexture *src) {
  if (cmd == g_proxy)
    detail::ResolveLayer(dst, layer, src);
  else
    plume::Deko3DResolveLayer(cmd, dst, layer, src);
}
inline void InvalidateZcull(plume::RenderCommandList *cmd) {
  if (cmd == g_proxy)
    detail::InvalidateZcull();
  else
    plume::Deko3DInvalidateZcull(cmd);
}
inline void SetSampleMask(plume::RenderCommandList *cmd, uint32_t mask) {
  if (cmd == g_proxy)
    detail::SetSampleMask(mask);
  else
    plume::Deko3DSetSampleMask(cmd, mask);
}
inline void SetNextPrimitive(plume::RenderCommandList *cmd, uint32_t primitive) {
  if (cmd == g_proxy)
    detail::SetNextPrimitive(primitive);
  else
    plume::Deko3DSetNextPrimitive(cmd, primitive);
}
inline void BufferWait(plume::RenderCommandList *cmd, uint32_t invalidate, bool countsAsBufferWait) {
  if (cmd == g_proxy)
    detail::BufferWait(invalidate, countsAsBufferWait);
  else
    plume::Deko3DBufferWait(cmd, invalidate, countsAsBufferWait);
}
// The list's buffer barriers so far. On the proxy: those recorded through it, counted across its lists (a barrier
// recorded later is later on the GPU's one queue, whatever list it is in): the two sasrt tests that read it keep a wait
// at most once more than they would on the real lists.
inline uint64_t BufferWaits(const plume::RenderCommandList *cmd) {
  if (cmd == g_proxy)
    return detail::BufferWaits();
  return plume::Deko3DBufferWaits(cmd);
}
inline void ReportCounter(plume::RenderCommandList *cmd, const plume::RenderQueryPool *pool, uint32_t index,
                          uint32_t counter) {
  if (cmd == g_proxy)
    detail::ReportCounter(pool, index, counter);
  else
    plume::Deko3DReportCounter(cmd, pool, index, counter);
}
#endif  // PLUME_DEKO3D

// pgr4-nx (2026-12-10, core 3's host threads): the deko3d command stage's kernel thread handle (0: none, or not the
// Switch), for the A/B halves' stage thread a frame (banjo_renut_tuning.cpp).
uint32_t StageThreadHandle();

}  // namespace banjo::renut_gpu::record

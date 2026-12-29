// banjo-nx (package 27c): QueueKickFlush. See banjo_renut_checks.h.
#include "renut_engine/gpu/banjo_renut_checks.h"

#include "renut_engine/gpu/backend/queued.h"  // port 1091: NoteKickQueued
#include "renut_engine/gpu/backend/render_thread.h"
#include "renut_engine/gpu/render/draw.h"
#include "renut_engine/gpu/render/textures.h"
#include "renut_engine/gpu/backend/video.h"

namespace banjo::renut_gpu::checks {

// Port 1447 (host code round, 2026-12-27): the kick's work on the render thread, a function without state: it is kept inside the
// queue's std::function. The one below, with a shared pointer in it, was an allocation, a free and two manager calls at every kick,
// with nothing in it (sasrt_renut_kick_stream_copies is off, or the kick had no dynamic stream).
// Port 1652: a plain item, and with a fence behind it (QueueKickFlushAndFence) one item for both.
void FlushKick(bool leaves) {
  const ::renut::gpu::KickHandOver one_wake;
  ::renut::gpu::FlushVertexFillsLocked();
  ::renut::gpu::FlushTextureFillsLocked();
  ::renut::gpu::Video::KickLocked(leaves);  // banjo-nx (2026-10-19): the ring cleaner and the kick submits
}
[[gnu::cold, gnu::noinline]] static void QueueKickWithCopies(std::shared_ptr<::renut::gpu::SasrtKickCopies> copies) {
  ::renut::gpu::render_thread::Queue([copies = std::move(copies)]() mutable {
    ::renut::gpu::SasrtSetKickCopies(std::move(copies));
    ::renut::gpu::FlushVertexFillsLocked();
    ::renut::gpu::SasrtSetKickCopies(nullptr);  // (null outside this function: nothing else sets it)
    ::renut::gpu::FlushTextureFillsLocked();
    ::renut::gpu::Video::KickLocked();
  });
}

// sasrt-nx (2026-12-02, sasrt_renut_kick_stream_copies): the dynamic vertex streams of the draws since the last kick,
// copied now on the game thread (before the fence lets it write the next frame's); the flush converts from them. False: none.
[[gnu::cold, gnu::noinline]] static bool KickWithCopies() {
  auto copies = ::renut::gpu::SasrtTakeKickCopies();
  if (!copies)
    return false;
  QueueKickWithCopies(std::move(copies));
  return true;
}
bool KickFlushWaits() {
  ::renut::gpu::NoteKickQueued();  // port 1091 (renut_kick_draws)
  // Port 1888: asked for only with its key: a function of 3.4 KB was entered at every kick to say that it is off.
  if (!::renut::gpu::render_thread::g_push_look.no_kick_copies && KickWithCopies()) [[unlikely]]
    return false;
  ::renut::gpu::render_thread::QueueHeld();
  return true;
}

void QueueKickFlush() {
  if (KickFlushWaits()) [[likely]]
    ::renut::gpu::render_thread::QueuePlain([](void *) { FlushKick(); }, nullptr);
}

void QueueKickFlushAndFence(uint32_t completion_va, uint32_t fence, uint64_t after_callback) {
  if (::renut::gpu::render_thread::KickHere(completion_va, fence, after_callback)) [[likely]]  // port 1885
    return;
  ::renut::gpu::render_thread::QueueWords([](void *words) {
    const auto [fence_word, after] = ::renut::gpu::render_thread::WordsOf(words);
    {
      std::lock_guard lock(::renut::gpu::State().mutex);
      FlushKick();
    }
    ::renut::gpu::render_thread::CompleteFence(uint32_t(fence_word), uint32_t(fence_word >> 32), after);
  }, uint64_t(fence) << 32 | completion_va, after_callback);
}

}  // namespace banjo::renut_gpu::checks

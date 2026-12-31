// Port 1564 (memory round 3, 2026-12-27): see stage_ahead.h.
#include "renut_engine/gpu/backend/stage_ahead.h"

#include <algorithm>
#include <cstddef>
#include <iterator>

#include <rex/cvar.h>

#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "renut_engine/gpu/render/frame_objects.h"

#if defined(PLUME_DEKO3D)
#include <plume_deko3d.h>
#endif

// Port 1584: off, as renut_stage_cold_start (cold_start.cpp says what the console measured, for both together).
REXCVAR_DEFINE_INT32(renut_stage_objects_ahead, 0, "Renut",
                     "Renut's deko3d command stage: the targets' textures, their held clears and the framebuffers' binding words a frame "
                     "uses are kept in their order, and the next frame asks for the ones this many places ahead of the one it uses. "
                     "Prefetches only. 0: off (8 was the value measured). In-run A/B 659")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu::stage_ahead {

uint32_t g_ahead = 0;

namespace {
frame_objects::CountedList g_list;

#if defined(PLUME_DEKO3D)
// The lines asked for are the ones the stage reads: a change of plume's structures has to look here again.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
using DkTex = plume::Deko3DTexture;
using DkFb = plume::Deko3DFramebuffer;
constexpr size_t kHot = offsetof(DkTex, type);
static_assert(alignof(DkTex) == 64 && kHot % 64 == 0 && offsetof(DkTex, valid) < kHot + 64 && offsetof(DkTex, writtenWaitEpoch) < kHot + 64 &&
              offsetof(DkTex, sunkHeld) < kHot + 64 && offsetof(DkTex, sunk) < kHot + 64 && offsetof(DkTex, serial) < kHot + 64);
static_assert(offsetof(DkTex, aliasOf) < kHot + 128 && offsetof(DkTex, rowAlias) < kHot + 128 &&
              offsetof(DkTex, desc) + offsetof(plume::RenderTextureDesc, flags) < 128 &&
              offsetof(DkTex, desc) + offsetof(plume::RenderTextureDesc, mipLevels) < 128);
static_assert(offsetof(DkTex::SunkClears, held) + offsetof(plume::Deko3DSunkClears, clears) + sizeof(plume::Deko3DSunkClears::Clear) <= 128);
static_assert(offsetof(DkFb, bindWords) == offsetof(DkFb, bindWordCount) + 8 && offsetof(DkFb, bindWordsOf) < offsetof(DkFb, bindWords));
#pragma GCC diagnostic pop

void Texture(const plume::Deko3DTexture *t) {
  g_list.Used(&t->type, 1, g_ahead);
  if (const auto *held = t->sunk.get())  // a target whose clears are held (Deko3DCommandList::holdClear reads these; port 1664: no others)
    g_list.Used(held, 2, g_ahead);
}
#endif
}  // namespace

void FramebufferNow([[maybe_unused]] const plume::RenderFramebuffer *framebuffer) {
#if defined(PLUME_DEKO3D)
  const auto *f = static_cast<const plume::Deko3DFramebuffer *>(framebuffer);
  const uint32_t words = std::min(f->bindWordCount.load(std::memory_order_relaxed), uint32_t(std::size(f->bindWords)));
  g_list.Used(&f->bindWordCount, 1 + words / 16, g_ahead);
  for (uint32_t i = 0; i < f->colorCount; ++i)
    if (const plume::Deko3DTexture *t = f->colorTextures[i])
      Texture(t);
  if (f->depthTexture)
    Texture(f->depthTexture);
#endif
}

void BarriersNow([[maybe_unused]] const plume::RenderTextureBarrier *barriers, [[maybe_unused]] uint32_t count) {
#if defined(PLUME_DEKO3D)
  for (uint32_t i = 0; i < count; ++i)
    if (const auto *t = static_cast<const plume::Deko3DTexture *>(barriers[i].texture))
      g_list.Used(&t->type, 1, g_ahead);
#endif
}

void NextFrame() {
  static const uint32_t ahead = uint32_t(std::clamp(int32_t(REXCVAR_GET(renut_stage_objects_ahead)), 0, 256));
  if (!ahead)
    return;
  g_list.NextFrame(g_ahead != 0);
  g_ahead = banjo::renut_gpu::g_ab_off.load(std::memory_order_relaxed) == 659 ? 0u : ahead;
}

std::string Report() {
  std::string said = g_list.Said();
  return said.empty() ? said : "the command stage's targets asked for ahead (renut_stage_objects_ahead, A/B 659): " + said;
}

}  // namespace renut::gpu::stage_ahead

// Port 1344 (FSR 3.1, 2026-12-27): the motion vectors of the draws that move by themselves. render/fsr3_scene.cpp says which
// (g_moves) and how (g_move_rows); draw.cpp draws such a draw once more right after itself, with everything it has bound but
// the pipeline (its vertex shader, fsr3_object_ps, only where its own depth is) and the target (the vectors, the scene's
// depth read). The upscaler's first pass takes them where the depth is still theirs. deko3d only: elsewhere nothing is ever
// asked for. On the render thread with State().mutex held.
#pragma once

#include <cstdint>

#include "renut_engine/gpu/render/fsr3_rules.h"
#include "renut_engine/gpu/render/fsr3_scene.h"
#include "renut_engine/gpu/render/pipeline.h"

namespace renut::gpu {
struct HostSurface;
}

namespace renut::gpu::fsr3 {

struct DrawAgain {
  plume::RenderPipeline *pipeline = nullptr;
  const plume::RenderFramebuffer *framebuffer = nullptr;
  float constants[16] = {};  // behind the draw's own push constants (kDrawAgainOffset)
  bool clear = false;        // the scene's first: the target is cleared
  plume::RenderRect clear_in[4];  // port 1973: there alone, so many of them (0: whole)
  uint32_t clears = 0;
  // The framebuffer is the draw's own with the vectors as one target more: it may stay bound for the draws after this one, whose
  // pipelines write nothing to it.
  bool wide = false;
};
constexpr uint32_t kDrawAgainOffset = 32;
static_assert(sizeof(DrawPushConstants) <= kDrawAgainOffset);

// False: the draw has no vectors (it blends, writes no colour, another depth target, no pipeline yet).
// 'color' is the draw's colour target when it has one alone, else null.
bool DrawAgainLocked(const PipelineKey &key, const PipelineInputs &inputs, const HostSurface *color, const HostSurface *depth,
                     DrawAgain &out);
// The target's texture slot, readable, when it has vectors of this scene (Scene::depth, ::serial) in it; else kInvalidDescriptor.
uint32_t ObjectMotionSlotLocked(const HostSurface *depth, uint64_t serial);
// Port 1973: before the target is read for a scene laid over another: it is cleared, or drawn, all over 'area' (its pixels: Scene::area). It binds
// another framebuffer if it was not.
void ObjectMotionCoverLocked(const Bounds::Rect &area);
// Its memory back.
void ObjectsDropLocked();

// Port 1976 (renut_taa_marks): the same without a second draw. Before a draw that NoteDrawLocked has just said is of the scene's own pass (g_marks.now), its
// targets bound: it writes its thing's number into the stencil where it writes its depth. 'plain': no rectangles and no point sprites, which go with the
// camera. With the marks alone (MarksTrial::kMarks) the draw does not move by itself any more (g_moves): it is not drawn again.
void MarkDrawLocked(const HostSurface *depth, bool plain, bool writes_depth);
// At the scene's resolve: what reads the marks. 'slot' of the stencil's view, kInvalidDescriptor: they are not to be read (made beside the vectors, or not
// at all); the things' rows are in the uniform buffer at 'address'.
struct MarksRead {
  uint32_t slot = kInvalidDescriptor;
  uint32_t things = 0;
  uint64_t address = 0;
  float cleared_to = 1.0f;
};
constexpr uint32_t kMarksUniformBytes = 48 + Things::kMost * 48;  // shaders/host/taa_resolve.glsli TaaThings
MarksRead MarksReadLocked(const Scene &scene);  // (for the diagnostic also where both were drawn: SceneUse::marks_and_draws)
// Behind the barrier for the scene's depth, before the first pass: no more marks. The uniform buffer has the rows, and how many before them: 0 if the marks
// were lost, and the camera's motion is that of all of it.
void MarksEndLocked(const Scene &scene, const MarksRead &marks);

}  // namespace renut::gpu::fsr3

// Port 1342 (FSR 3.1, 2026-12-27): what the temporal upscaler (render/fsr3.cpp) needs to know of a frame: which target is
// the scene, its projection, the camera's motion since the frame before, the jitter. Learnt from the draws themselves
// (fsr3_rules.h), so that a game needs no more than a line of its toml (renut_fsr3_scene), and most none. Every function on
// the render thread with State().mutex held.
#pragma once

#include <cstdint>
#include <memory>

#include <plume_render_interface.h>

#include "renut_engine/gpu/render/fsr3_rules.h"
#include "renut_engine/gpu/render/pass_state.h"  // port 1628

namespace renut::gpu {
struct DepthImage;
struct HostSurface;
}

namespace renut::gpu::fsr3 {

// FSR 3.1 is chosen and the frames reach the upscale: draws are looked at (NoteDrawLocked). False otherwise, and then nothing
// here costs a draw more than the test of this flag.
inline constexpr bool &g_live = g_pass_state.fsr3_live;  // (port 1628: pass_state.h)
// The offset, in the scene's pixels, that draw.cpp's SetViewport adds to the next draws' viewports (0, 0: none).
extern float g_jitter_x, g_jitter_y;

// The draw noted last moves by itself (port 1344), and how: rows as Scene::rows, its own. draw.cpp draws it once more then,
// into the target of vectors (render/fsr3_objects.h).
extern bool g_moves;
extern float g_move_rows[12];
// Port 1978 (renut_taa_marks_together), of the same draw in a marked pass: the number of an earlier thing it moves with (0: none; the rows may not
// be there with one), and what its own motion is, for a new one.
extern uint32_t g_move_as;
extern bool g_move_shares;  // its number may be another's too, and g_move_clip is there
extern Mat4 g_move_clip;
extern SameMotions g_same;
// Port 1973: where on its depth target that draw's scene can have a pixel so far, when it is one laid over another (port 1867); empty: anywhere.
extern Bounds::Rect g_move_in;

// Port 1976 (renut_taa_marks): the draw noted last goes into the scene's own pass, whose draws are marked: render/fsr3_objects.h MarkDrawLocked. What the
// marks of that scene are; 'serial' g_serial of its draws.
struct Marks {
  bool now = false;  // of the draw noted last; or it is the first of a scene without marks
  bool begun = false;
  bool shared = false;  // port 1978: the game's counts may stand beside them
  MarksTrial::Way way = MarksTrial::Way::kDraws;
  uint64_t serial = ~uint64_t(0);
  uint64_t image = 0;  // HostSurface::generation of the depth target
  uint32_t pass = 0, track = 0;
  float cleared_to = 1.0f;  // a pixel with this depth has no mark: nothing was drawn there
};
extern Marks g_marks;
// The draws with a stencil test in a marked pass, which end its marks: for the log. [0]: before the first of them, [1]: after it.
struct StencilDraws {
  struct One {
    uint64_t vs = 0, ps = 0;
    uint32_t depth_control = 0, words = 0, primitive = 0, count = 0;  // RB_DEPTHCONTROL, RB_STENCILREFMASK, the 360's primitive and its vertices
    int cover = 0;                                                    // whether it writes every pixel of the target: draw.cpp DrawCoversTargetLocked
    float alpha[2] = {1.0f, 0.0f};                                    // its pixels' least and greatest, where its alpha test asks (1, 0: not known)
    float corners[2][4] = {};                                         // where its first and third corner lie, for one that does not (0: not known)
    uint32_t behind = 0;                                              // the draws that write depth between it and the next one
  };
  std::array<One, 4> first;
  uint32_t draws = 0, depths[2] = {}, moves[2] = {};
  void Drawn(bool writes_depth, bool moved) {
    depths[draws != 0] += writes_depth, moves[draws != 0] += moved;
    if (draws && draws <= first.size())
      first[draws - 1].behind += writes_depth;
  }
  void Add(const One &one) {
    if (draws < first.size())
      first[draws] = one;
    ++draws;
  }
};
extern StencilDraws g_stencil_draws[SceneTurn::kScenes];  // of each track's last marked scene
extern bool g_marks_and_draws, g_marks_out;  // (SceneUse::marks_and_draws, marks_out)

// Port 1866: who has the scene's knowledge, FSR 3.1 or TAA (render/taa.cpp), and what it wants of it. Said before each frame's TakeSceneLocked;
// {}: FSR 3.1.
struct SceneUse {
  const char *name = "FSR 3.1";  // (a literal; for the log)
  float jitter = 1.0f;           // the share of the jitter's spread over a pixel
  bool objects = true;           // the things that move by themselves too (with renut_fsr3_objects)
  // Port 1867: every scene of a frame is wanted (each that is composited: the game's, a portrait or a menu's model drawn over it), and has its own
  // jitter, camera and history. False: the one with the most draws.
  bool every = false;
  bool marks = false;  // port 1976: things that move are to be marked in the stencil, where that can be, not drawn once more
  bool marks_and_draws = false;  // (a diagnostic: both, always)
  bool counts = false;           // port 1978: beside the game's counts in the stencil, where it has any
  bool marks_out = false;        // (a diagnostic: and taken out again before a count is asked for, each time)
  bool together = false;         // port 1978: things that move together have one number
};
void SetUseLocked(const SceneUse &use);
// Port 1976: the marks of 'scenes' scenes of that track were all there, or (scenes 0) those of one were not.
// 'why': what took them, in words.
void MarksSaidLocked(uint32_t track, uint32_t scenes, const char *why = "");
// Port 1978: a marked scene ended with 'numbers' given of 'most'; 'full': there were more things.
void MarksNumbersLocked(uint32_t track, uint32_t numbers, uint32_t most, bool full);

// A draw as draw.cpp has it at hand.
struct SceneDraw {
  HostSurface *depth = nullptr;  // the depth target bound
  uint64_t vs_hash = 0;
  const uint32_t *vs_used = nullptr;  // the float constants the shader reads, a bit each (8 words), or null: not known
  const void *constants = nullptr;    // for 'reg'
  const uint8_t *(*reg)(const void *constants, uint32_t r) = nullptr;  // a register's 16 guest bytes
  uint64_t range = 0;   // what is drawn of the buffers (first, count, base)
  uint64_t mesh = 0;    // the buffers
  const plume::RenderViewport *viewport = nullptr;
  bool screen_space = false, rectangles = false, depth_test = false, depth_write = false;
  uint32_t depth_control = 0;  // (for the line of a frame's passes)
};
// Notes it for the frame and sets the jitter for it. True: the jitter is another one than the draw before's.
bool NoteDrawLocked(const SceneDraw &draw);

// All of a depth target's depth was cleared (render/draw.cpp, ClearTargets).
void NoteClearedLocked(const HostSurface *surface);
// A depth target's image is about to go to the texture it was resolved to (render/draw.cpp, TakeImageLocked: the target is cleared
// whole next). The scene's depth goes with it: that is where the upscale reads it then.
void NoteTakenLocked(const HostSurface *surface, const std::shared_ptr<DepthImage> &image, uint32_t texture);

// Port 1867: a frame's scenes that can have a record of their own; those past them get what stands in.
inline constexpr uint32_t kTracks = SceneTurn::kScenes;
// Which scene of which frame the draws being noted belong to: what the target of vectors (render/fsr3_objects.h) is cleared by.
inline constexpr uint64_t kNoSerial = ~uint64_t(0);
extern uint64_t g_serial;

// The scene of this frame, asked for where the frame is upscaled.
struct Scene {
  const char *why = nullptr;  // why there is none (a text for the log); null: the rest holds
  bool other = false;         // it is not the frame's scene with the history (SceneTurn): no change of state, nothing to log
  Bounds::Rect area;          // then: where in the picture it was drawn. Of a scene over the main one (port 1867): where its depth was written, and one pixel around
  uint32_t track = 0;         // whose record it is (port 1867): 0 to kTracks - 1
  uint64_t serial = 0;        // g_serial of its draws
  // Port 1867: a scene laid over (or under) the frame's main one: only the pixels its depth covers are its own. 'far_depth' is what that depth was cleared to.
  bool over = false;
  float far_depth = 1.0f;
  HostSurface *depth = nullptr;
  std::shared_ptr<DepthImage> taken;  // its depth is in this image, no more in the target's
  MarksTrial::Way marks = MarksTrial::Way::kDraws;  // port 1976: the pixels of that depth are marked (g_marks); kDraws: they are not
  float rows[12] = {};        // MotionRows, or the still camera's
  DepthTerms terms;
  // Port 1867: its parts, each with its own camera: one, the whole picture, or a split screen's, each in its place. The first one's are the fields above too.
  struct Part {
    float rows[12] = {};
    DepthTerms terms;
    float motion = 0.0f;
    bool fresh = true;
    int32_t left = 0, top = 0, right = 0, bottom = 0;  // in the picture's pixels
  };
  std::array<Part, kMostParts> parts;
  uint32_t part_count = 0;
  float jitter[2] = {}, jitter_before[2] = {};
  uint32_t phases = 1;
  bool fresh = true;          // no history
  float motion = 0.0f;        // the camera's, at the picture's middle: pixels
};
// 'color' is what is upscaled, render_* its host size, output_* the size it gets. A scene once taken, the frame's later draws
// are only counted, and not jittered; a frame's other scenes get the fallback's upscale. 'steps': the render size may change with the history going on (port 1345).
Scene TakeSceneLocked(const HostSurface *color, uint32_t render_width, uint32_t render_height, uint32_t output_width,
                      uint32_t output_height, bool steps);
// The upscaler ran on the scene taken last (the next frame may be jittered and has a history).
void RanLocked();
// Whether the frame before was upscaled by it, and this one will be, as far as can be told now (draw.cpp leaves SMAA and FXAA
// out then: the upscaler is the anti-aliasing).
bool LikelyLocked();
// Switched off or on (render/ui_scale.cpp, each frame's upscale).
void SetLiveLocked(bool live);

}  // namespace renut::gpu::fsr3

// Port 1767 (svr2007-nx, seaman-271, 2026-12-27; its svr_particle_half, made general): blended layers (smoke, fire, pyro) drawn into
// a target of half the size each way and laid over the scene once. The rules alone, without project headers:
// tools/tests/half_layer_rule_test.cpp.
//
// A layer drawn over the scene: scene = scene * k + c, with k = 1 (additive) or 1 - a (drawn over), and c the shader's colour times
// its source factor. n layers: scene * (k1 k2 .. kn) + C, and C is what the same layers leave in a target that began black. So the
// small target's colour is blended as the scene's would be, its alpha (begun at 1) holds k1 k2 .. kn, and one pass writes
// scene * alpha + colour. The same picture but for the size (and for a scene that is cut off at white between two layers).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace renut::gpu::half_layers {

// RB_BLENDCONTROL's lower half is the colour's (source factor, bits 0 to 4; operation, 5 to 7; destination factor, 8 to 12), its
// upper half the alpha's. The word for the small target: the colour as it is; the alpha 0 * source + k * destination. 0: the draw
// is no such layer (it reads the scene in its source factor, or is not "source plus the scene times k").
constexpr uint32_t LayerBlend(uint32_t blend) {
  const uint32_t source = blend & 31u, operation = (blend >> 5) & 7u, destination = (blend >> 8) & 31u;
  constexpr uint32_t kOne = 1, kSourceColour = 4, kOneMinusSourceAlpha = 7, kBlendConstant = 12, kOneMinusConstantAlpha = 15;
  const bool own = source == kOne || (source >= kSourceColour && source <= kOneMinusSourceAlpha) ||
                   (source >= kBlendConstant && source <= kOneMinusConstantAlpha);
  if (operation != 0 || !own || (destination != kOne && destination != kOneMinusSourceAlpha))
    return 0;
  return (blend & 0x1FFFu) | destination << 24;
}

// RB_DEPTHCONTROL: a layer writes no depth (bit 2 with bit 1) and has nothing to do with the stencil (bit 0).
constexpr bool LayerDepth(uint32_t depth_control) { return !(depth_control & 1u) && (depth_control & 6u) != 6u; }

constexpr uint32_t Half(uint32_t size) { return (size + 1) / 2; }

struct Rect {
  int32_t left, top, right, bottom;
};
// A scissor of the scene (width x height) in the small target: every small pixel it touches.
inline Rect HalfScissor(const Rect &r, uint32_t width, uint32_t height) {
  const double fx = double(Half(width)) / double(width), fy = double(Half(height)) / double(height);
  return {int32_t(std::floor(r.left * fx)), int32_t(std::floor(r.top * fy)),
          std::min(int32_t(Half(width)), int32_t(std::ceil(r.right * fx))),
          std::min(int32_t(Half(height)), int32_t(std::ceil(r.bottom * fy)))};
}

// When it is worth the two passes it costs: while a frame draws many layers, and for a while after the last such frame, so that
// a scene does not change to and fro.
//
// Port 1953 (svr2007-nx 1.1.0, seaman-271, 2026-12-27, took its half-size pyro out again: "it made entrance fog blink"): a frame that needs a
// third pass draws the rest of its layers whole, and where the draws between them come and go, the same layer was small in one frame and whole
// in the next. So from the first such frame on they are all whole, until the frames of many layers are over.
class Gate {
public:
  static constexpr uint32_t kHoldFrames = 90;
  static constexpr uint32_t kPassesPerFrame = 2;  // another draw between two layers ends a pass

  // A layer is drawn in 'frame' (any number that grows): asked before MayOpen.
  void Layer(uint64_t frame, uint32_t many) {
    if (frame != frame_) {
      const uint64_t passed = frame - frame_;
      const uint32_t before = passed == 1 ? layers_ : 0;
      hold_ = before >= many ? kHoldFrames : hold_ > passed ? uint32_t(hold_ - passed) : 0;
      if (!hold_ || passed > kHoldFrames)
        whole_ = false;
      frame_ = frame;
      layers_ = passes_ = 0;
    }
    ++layers_;
  }
  // For a layer with no pass open.
  bool MayOpen() {
    whole_ |= passes_ >= kPassesPerFrame;
    return hold_ && !whole_;
  }
  void Opened() { ++passes_; }

private:
  uint64_t frame_ = 0;
  uint32_t layers_ = 0, passes_ = 0, hold_ = 0;
  bool whole_ = false;
};

}  // namespace renut::gpu::half_layers

// Port 2081 (2026-12-29): which of a frame's copies the anti-aliasing follows, with renut_aa_whole_picture.
//
// Beautiful Katamari copies its finished 3D picture back into the scene's target (the first copy after the depth of field), draws the Prince in
// the corner, the thing picked up, the King who talks and the numbers over it, and copies all of it into the target that is shown (the last copy).
// A menu's frame has the last copy alone. SMAA and CMAA2 followed the first copy, so what is drawn after it stayed as it was, and a menu
// had none. With the key they follow the last one: once a frame as before, all of the picture.
//   - the picture is scaled to the display after the first copy (an internal resolution below it): the scale wants a smooth picture, so the first
//     copy is followed as before, and the last one too (CMAA2 alone: it keeps textures for the largest picture it has seen);
//   - a frame whose last copy never came (none is known): the next 60 frames as before.
// Pure: tools/tests/whole_picture_rule_test.cpp.
#pragma once

#include <cstdint>

namespace banjo::renut_gpu {

enum class AaTurn : uint8_t {
  kAsBefore,   // what it was without the key
  kWait,       // the scene's copy: a later one is smoothed
  kLast,       // the last copy: now
  kLastAgain,  // the last copy of a frame whose scene was smoothed before it was scaled: now too
};

struct WholePicture {
  uint64_t frame = ~uint64_t(0);  // of what follows
  uint64_t as_before_until = 0;   // (a frame's last copy did not come)
  uint32_t copies = 0;
  bool waits = false, scaled = false;
  uint32_t lost = 0;              // frames whose last copy did not come

  // A copy is drawn in 'now'. 'scene': the frame has a 3D picture (the pair's earlier shader drew); 'scales': the scale to the display follows
  // this copy; 'temporal': TAA or FSR 3.1, which have the scene's own smoothing and find what lies over it themselves.
  AaTurn Take(uint64_t now, bool scene, bool scales, bool temporal) {
    if (now != frame) {
      if (waits)
        ++lost, as_before_until = now + 60;
      frame = now, copies = 0, waits = scaled = false;
    }
    ++copies;
    if (!scene)
      return copies == 1 ? AaTurn::kLast : AaTurn::kAsBefore;
    if (temporal)
      return AaTurn::kAsBefore;
    if (copies == 1) {
      scaled = scales;
      waits = !scales && now >= as_before_until;
      return waits ? AaTurn::kWait : AaTurn::kAsBefore;
    }
    if (copies != 2)
      return AaTurn::kAsBefore;
    const bool waited = waits;
    waits = false;
    return waited ? AaTurn::kLast : scaled ? AaTurn::kLastAgain : AaTurn::kAsBefore;
  }
};

}  // namespace banjo::renut_gpu

// Port 1866 (TAA, 2026-12-28): what the player's settings mean for the passes (render/taa.cpp). No renderer here: tested by
// tools/tests/taa_rules_test.cpp.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace renut::gpu::taa {

// The settings as the keys have them; each is held to its range, whatever a file says.
struct Settings {
  int frames = 8;     // renut_taa_frames: how many frames a still picture is made of
  int motion = 80;    // renut_taa_motion, per cent: how much faster it is renewed where it moves
  int ghosting = 70;  // renut_taa_ghost_removal, per cent
  int flicker = 50;   // renut_taa_flicker, per cent
  int sharpness = 40; // renut_taa_sharpness, per cent
  int jitter = 100;   // renut_taa_jitter, per cent
};

struct Shares {
  float still, moving;  // the new picture's share
  float box;            // the box's half width, in deviations of the five colours
  float still_box;      // how much wider it is where nothing moves
  float sharpen_still, sharpen_moving;  // how much the samples' shares sharpen (Filter), by the camera
  float jitter;         // of the whole pixel's spread
};

// The samples' shares in the new colour: middle, left, right, above, below. The scene is shifted by (x, y), so they lie that far beside the
// pixels' middles; a Gauss of a third of a pixel over how far each is from the middle of this pixel. 'sharpen': from each sample's share a part of the
// five's mean is taken away and the rest made as much larger: the pass sharpens while it filters, and no other has to (offline better than
// AMD's RCAS behind it).
inline std::array<float, 5> Filter(float x, float y, float sharpen = 0.0f) {
  const auto g = [](float dx, float dy) { return std::exp2(-6.0f * (dx * dx + dy * dy)); };
  std::array<float, 5> w = {g(x, y), g(1.0f + x, y), g(1.0f - x, y), g(x, 1.0f + y), g(x, 1.0f - y)};
  float sum = 0.0f;
  for (float v : w)
    sum += v;
  for (float &v : w)
    v = v / sum * (1.0f + sharpen) - 0.2f * sharpen;
  return w;
}
// How much, in a frame whose camera moved by 'motion' pixels at the picture's middle. The history is read between its texels then, by one bilinear sample,
// and grows softer with each frame: more sharpening makes that good (offline as good as a Catmull-Rom of five samples).
inline float SharpenOf(const Shares &r, float motion) {
  return r.sharpen_still + (r.sharpen_moving - r.sharpen_still) * std::clamp(motion * 4.0f, 0.0f, 1.0f);
}

inline float Part(int per_cent) { return float(std::clamp(per_cent, 0, 100)) / 100.0f; }

inline Shares SharesOf(const Settings &s) {
  Shares r;
  r.still = 1.0f / float(std::clamp(s.frames, 2, 32));
  const float most = std::max(r.still, 0.4f);  // (at 100 % two or three frames where the picture moves 2 pixels and more a frame)
  r.moving = r.still + (most - r.still) * Part(s.motion);
  r.box = 2.0f - 1.25f * Part(s.ghosting);
  r.still_box = Part(s.flicker) * (2.0f / 3.0f);  // (at the defaults 1.5 deviations where nothing moves, 1.125 where it moves 2 pixels)
  r.sharpen_still = Part(s.sharpness);
  r.sharpen_moving = std::min(2.25f * r.sharpen_still, 1.25f);
  r.jitter = Part(s.jitter);
  return r;
}

// Port 1971: a scene laid over another is smoothed only where it has drawn: in the tiles of 16 x 16 pixels taa_tiles_ps finds something in. The picture's
// own grid, so 'x' and 'y' are the first tile a part of the picture touches, 'across' and 'down' how many.
inline constexpr int32_t kTile = 16;
struct Tiles {
  int32_t x = 0, y = 0, across = 0, down = 0;
  // Of the buffer that has a word for each: eight at a time are looked at.
  int32_t Wide() const { return (across + 7) & ~7; }
};
inline Tiles TilesOf(int32_t left, int32_t top, int32_t right, int32_t bottom) {
  Tiles t;
  t.x = left / kTile, t.y = top / kTile;
  t.across = (right + kTile - 1) / kTile - t.x, t.down = (bottom + kTile - 1) / kTile - t.y;
  return t;
}
// The pass that looks for them has a pixel for each four of the picture's: those of a part of it.
struct Halves {
  int32_t left, top, right, bottom;
};
inline Halves HalvesOf(int32_t left, int32_t top, int32_t right, int32_t bottom) { return {left / 2, top / 2, (right + 1) / 2, (bottom + 1) / 2}; }
// Looking for the tiles costs a wait of its own: in a small part of the picture more than the pixels it saves.
inline bool TilesPay(int64_t pixels) { return pixels >= int64_t(128) * 128; }

}  // namespace renut::gpu::taa

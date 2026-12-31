// Port 1032 (burnout-nx, 2026-12-26): an H.265 movie nothing decodes (the PC build has no H.265 decoder; nxvideo may refuse one)
// left the game waiting for the movie's first picture for good. It is shown black instead: the player keeps its clock and the
// movie ends on time, with its sound. Pure: tools/tests/movie_black_rule_test.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace renut {

// Frames an open decoder may swallow before the movie is taken for one it cannot decode.
constexpr uint32_t kMovieFramesWithoutPicture = 8;

// decoder: one is open for it; pictured: it gave a picture of this movie; without: the frames in a row it gave none for. A
// movie that had a picture keeps it over a bad frame, as before.
constexpr bool ShowMovieBlack(bool on, bool hevc, bool decoder, bool pictured, uint32_t without) {
  return on && hevc && !pictured && (!decoder || without >= kMovieFramesWithoutPicture);
}

// Black (Y 16, U and V 128) in an I420 picture of w x h in `size` bytes; false, and nothing written, when it does not fit.
inline bool FillBlackI420(uint8_t *out, uint32_t w, uint32_t h, uint32_t size) {
  const uint64_t luma = uint64_t(w) * h;
  if (!out || !luma || luma + luma / 2 > size)
    return false;
  std::memset(out, 16, size_t(luma));
  std::memset(out + luma, 128, size_t(size - luma));
  return true;
}

}  // namespace renut

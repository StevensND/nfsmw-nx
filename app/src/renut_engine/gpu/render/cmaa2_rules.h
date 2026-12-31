// Port 2060 (CMAA2, 2026-12-28): the sizes and constants of its passes (cmaa2.cpp; shaders/host/cmaa2_common.glsli). No renderer in it:
// tools/tests/cmaa2_test.py compiles it alone.
#pragma once

#include <algorithm>
#include <cstdint>

namespace renut::gpu::cmaa2 {

constexpr uint32_t kHeadWords = 8;    // the two draws of what was found (DkDrawIndirectData: vertices, instances, first of each)
constexpr uint32_t kCorners = 6;      // of a drawn rectangle (cmaa2_common.glsli's CMAA2_CORNERS)
constexpr uint32_t kCellWords = 6;    // a cell with corners of edges
constexpr uint32_t kLineWords = 2;    // a Z of edges
constexpr uint32_t kCornerWords = 3;  // port 2065: a pixel with a corner of edges (port 2067: a word more, for its colour)
constexpr uint32_t kColourThreads = 8192;  // port 2067: that share the pixels with a corner (cmaa2_colours_cs)
constexpr uint32_t kZThreads = 2048;  // port 2065: that share the middles of Zs (cmaa2_zs_cs)
constexpr uint32_t kLargest = 4096;   // of the picture, across or down (a place in it is kept in 16 bits, and buffers and passes stay small)

struct Constants {
  float pic[4];      // a block of four pixels in the picture's uv; a pixel in it
  float edg[4];      // 1 / the picture of edges' size; the step an edge needs; the part of the steps beside it that is taken off
  float end[4];      // the last column and row of blocks where the picture ends within one (else past all)
  uint32_t most[4];  // room for cells (or corners) and lines; where the lines begin, in words after the head, and the middles of Zs
  uint32_t rest[4];  // the edges that are in the picture in such a column, such a row; the cells across and down
};
static_assert(sizeof(Constants) == 80);

struct Sizes {
  uint32_t width = 0, height = 0;                // the picture's
  uint32_t blocks_across = 0, blocks_down = 0;   // of 4 x 4 pixels, the last ones cut off by the picture's end
  uint32_t EdgesWidth() const { return blocks_across + 2; }  // (with an empty block all round)
  uint32_t EdgesHeight() const { return blocks_down + 2; }
  // The shapes' cells lie between the blocks: one more each way.
  uint32_t CellsAcross() const { return blocks_across + 1; }
  uint32_t CellsDown() const { return blocks_down + 1; }
  uint32_t Cells() const { return CellsAcross() * CellsDown(); }  // each once at most
  // Pictures of Katamari had a Z for every 4 to 6 cells found, 13 to 52 of all; slanted stripes of 3 pixels all over can have five in a cell (cmaa2_test.py;
  // Intel's own lists are full there too). Those past the room are left out, which also bounds what such a picture costs.
  uint32_t Lines() const { return Cells() * 2; }
  // Port 2065: room for the corners of a quarter of the pixels, as in Intel's lists (pictures of Katamari: 1 of 12 to 32), for the Zs and for as many middles
  // of Zs, which their number stands before.
  uint32_t Corners() const { return Cells() * 4; }
  uint32_t BufferBytes() const { return (kHeadWords + Corners() * kCornerWords + Lines() * kLineWords + 1 + Lines()) * 4; }
};
inline bool SizesOf(uint32_t width, uint32_t height, Sizes &out) {
  if (width < 16 || height < 16 || width > kLargest || height > kLargest)
    return false;
  out = {width, height, (width + 3) / 4, (height + 3) / 4};
  return true;
}
// Port 2061: what the textures and the buffer are made for: at least the picture's size. The dynamic resolution changes that every few frames, and the passes
// work in a part of larger ones as well: they are made again only for a picture that does not fit, or once it has been less than half as large for a
// long while (the console taken out of its dock).
constexpr uint32_t kSmallFrames = 600;
struct Room {
  Sizes sizes;
  uint32_t small_frames = 0;
  // Whether they must be made again, for 'sizes' as it is then.
  bool MadeAnew(const Sizes &want) {
    const auto area = [](const Sizes &s) { return uint64_t(s.width) * s.height; };
    if (want.width <= sizes.width && want.height <= sizes.height) {
      if (area(want) * 2 >= area(sizes))
        small_frames = 0;
      else if (++small_frames >= kSmallFrames)
        return small_frames = 0, sizes = want, true;
      return false;
    }
    small_frames = 0;
    Sizes both;
    // (one that is wider and one that is higher: room for either, unless that is far more than what is wanted now)
    if (!SizesOf(std::max(want.width, sizes.width), std::max(want.height, sizes.height), both) || area(both) > area(want) * 2)
      both = want;
    return sizes = both, true;
  }
};
// Intel's "high" quality: an edge is a step over 0.07, less a tenth of the greatest step beside it.
constexpr float kStep = 0.07f, kBeside = 0.10f;
// 'points': for the compute passes and the corners as points (port 2065).
inline Constants ConstantsOf(const Sizes &s, const Sizes &room, bool points) {
  Constants k{};
  const float w = float(s.width), h = float(s.height);
  k.pic[0] = 4.0f / w, k.pic[1] = 4.0f / h, k.pic[2] = 1.0f / w, k.pic[3] = 1.0f / h;
  k.edg[0] = 1.0f / float(room.EdgesWidth()), k.edg[1] = 1.0f / float(room.EdgesHeight()), k.edg[2] = kStep, k.edg[3] = kBeside;
  const uint32_t x = s.width & 3, y = s.height & 3;
  constexpr float kNone = 1.0e9f;
  // (a pass's first block is at 1: the last one's middle is at blocks + 0.5)
  k.end[0] = x ? float(s.blocks_across) : kNone, k.end[1] = y ? float(s.blocks_down) : kNone;
  k.most[0] = points ? s.Corners() : s.Cells(), k.most[1] = s.Lines(), k.most[2] = points ? s.Corners() * kCornerWords : s.Cells() * kCellWords;
  k.most[3] = k.most[2] + s.Lines() * kLineWords;
  // Bits 0 to 15: the edges at the right of a block's pixels, row by row; 16 to 31: those below them. Past the picture's end nothing may be marked: the
  // edges below pixels past its right side, those at the right of pixels past its bottom (the others are none: the border's pixels go on).
  k.rest[0] = x ? 0x0000FFFFu | 0x11110000u * ((1u << x) - 1u) : ~0u;
  k.rest[1] = y ? 0xFFFF0000u | ((1u << (4 * y)) - 1u) : ~0u;
  k.rest[2] = s.CellsAcross(), k.rest[3] = s.CellsDown();
  return k;
}

}  // namespace renut::gpu::cmaa2

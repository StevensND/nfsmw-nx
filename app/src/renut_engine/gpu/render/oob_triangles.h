// ssasr-nx (2026-11-28, ssasr_oob_triangles; port 394): where an indexed triangle list whose indices run past its vertex
// buffer's fetch range is cut (render/draw.cpp OobTriangleCount). No project headers, so
// tools/tests/oob_triangles_test.cpp builds it alone.
//
// The 360's vertex fetch returns zeros past the fetch constant's size, so a triangle whose vertices lie past it
// collapses to nothing; Renut converts only the vertices the fetch constant covers, and the GPU would read the rest from
// whatever follows them. ssasr-nx's particle batch: 41,040 indices over the live particles' vertices, its dead quads at
// the list's end. The list is cut at its first triangle reading past the range (any of its three vertices), but only
// when every triangle after it reads past the range too (a suffix of dead ones, renut-ultimate's hardening): a list
// with a triangle wholly in range after one that is not is drawn whole, as before (the 360 would draw that triangle).
#pragma once

#include <cstdint>

namespace renut::gpu::oob {

enum class Verdict {
  kWhole,  // no triangle past the range: drawn as it is
  kCut,    // a suffix past the range: drawn up to it
  kKept,   // a triangle in range after one past it: drawn whole, as before
};

// 'index(i)': the list's i-th index (byte-swapped already); 'base': the draw's base vertex; 'limit': stream 0's vertex
// count by its fetch constant. Returns the triangles to draw.
template <class IndexFn>
uint32_t CutTriangles(uint32_t triangles, int64_t base, uint32_t limit, IndexFn index, Verdict *verdict) {
  *verdict = Verdict::kWhole;
  if (triangles == 0)
    return 0;
  auto past = [&](uint32_t t) {
    for (uint32_t k = 0; k < 3; ++k) {
      const int64_t vertex = base + int64_t(index(t * 3 + k));
      if (vertex < 0 || vertex >= int64_t(limit))
        return true;
    }
    return false;
  };
  // The last triangle first (a dead suffix ends the list): in range, nothing to scan.
  if (!past(triangles - 1))
    return triangles;
  uint32_t first = triangles - 1;
  for (uint32_t t = 0; t < triangles - 1; ++t)
    if (past(t)) {
      first = t;
      break;
    }
  for (uint32_t t = first + 1; t < triangles - 1; ++t)
    if (!past(t)) {
      *verdict = Verdict::kKept;
      return triangles;
    }
  *verdict = Verdict::kCut;
  return first;
}

}  // namespace renut::gpu::oob

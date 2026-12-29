// Port 1760 (svr2007-nx, seaman-271, 2026-12-27; its svr_merge_quads, reworked): Begin*Vertices draws made one after the other with
// the same state as one draw. SvR 2007 draws its text, its HUD and every spark of its pyro with a BeginVertices of four vertices each
// (4,200 sparks a frame in one entrance), and each was a captured device and a host draw. Here the two rules, without the renderer:
// whether a draw may join the one that waits, and whether what the two read of the device is the same. Nothing is assumed: the
// state is compared byte by byte with the waiting draw's own image, the constants of every group its shaders read among it.
//
// Lists only (points, lines, triangles, quads: every primitive has vertices of its own, so the lists behind each other are the same
// primitives in the same order). Not rectangle lists: they are full-screen passes, which the renderer's cover rules know by their three
// vertices. The vertex shader must not read the vertex index (the caller's look): it is the only thing that differs in a joined draw.
// tools/tests/immediate_run_rule_test.cpp
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace renut::gpu {

// The vertices each primitive of a list has; 0: no list that may join.
constexpr uint32_t RunListVertices(uint32_t primitive) {
  switch (primitive) {
  case 1: return 1;   // point list
  case 2: return 2;   // line list
  case 4: return 3;   // triangle list
  case 13: return 4;  // quad list
  default: return 0;
  }
}

struct ImmediateShape {
  uint32_t primitive, count, stride, own_declaration;
};

inline constexpr uint32_t kRunMostVertices = 0xFFFC;  // (a quad list's indices are 16 bits wide)

// Where a draw's vertices go behind the waiting draw's 'run_bytes' in the scratch, or 0: it does not join. 'most': the bytes
// that the scratch and a record of the ring take.
constexpr uint32_t ImmediateRunAt(const ImmediateShape &run, uint32_t run_bytes, const ImmediateShape &next, uint32_t most) {
  const uint32_t each = RunListVertices(next.primitive);
  if (!each || run.primitive != next.primitive || run.stride != next.stride || run.own_declaration != next.own_declaration)
    return 0;
  if (!next.stride || next.stride % 4 || !next.count || !run.count || next.count % each || run.count % each)
    return 0;
  if (uint64_t(run.count) * run.stride != run_bytes || uint64_t(run.count) + next.count > kRunMostVertices)
    return 0;
  return run_bytes + uint64_t(next.count) * next.stride <= most ? run_bytes : 0;
}

// The device's parts that a draw reads, as the narrowed images hold them (backend/queued.cpp CaptureDeferred).
struct ImmediateStateLayout {
  uint32_t fetch, vertex_f, pixel_f, tail, unread_begin, unread_end, size;
};
// The constant groups of 'groups' (bit g: the 64 bytes of registers 4g to 4g + 3).
inline bool SameGroups(const uint8_t *a, const uint8_t *b, uint64_t groups) {
  for (; groups; groups &= groups - 1) {
    const size_t at = size_t(std::countr_zero(groups)) * 64;
    if (std::memcmp(a + at, b + at, 64) != 0)
      return false;
  }
  return true;
}
// Whether 'device' is what 'image' was made of, in all that a draw with these groups reads. The fetch constants first: the texture is
// what changes from one small draw to the next.
inline bool SameImmediateState(const ImmediateStateLayout &l, const uint8_t *image, const uint8_t *device, uint64_t vs_groups,
                               uint64_t ps_groups) {
  return std::memcmp(image + l.fetch, device + l.fetch, l.vertex_f - l.fetch) == 0 &&
         std::memcmp(image + l.tail, device + l.tail, l.unread_begin - l.tail) == 0 &&
         std::memcmp(image + l.unread_end, device + l.unread_end, l.size - l.unread_end) == 0 &&
         SameGroups(image + l.vertex_f, device + l.vertex_f, vs_groups) &&
         SameGroups(image + l.pixel_f, device + l.pixel_f, ps_groups);
}

}  // namespace renut::gpu

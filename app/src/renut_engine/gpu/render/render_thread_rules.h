/**
 * @file    gpu/render/render_thread_rules.h
 * @brief   Ports 570-572 (pgr4-nx's render-thread round, 2026-12-05; hardened): the rules of three of its items, pure.
 *          Checked by tools/tests/render_thread_rules_test.cpp. render/draw.cpp calls them.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// Port 570 (renut_fetch_copy_contained): where a draw's fetch data [src, src + size) lies inside a copy queued this kick
// into the same upload chunk, [copy_src, copy_end) at copy_offset in it: the same end, a start at or after the copy's
// and a multiple of 16 bytes on (tools/deko3d_glsl_opt.py's aw4 pass needs every slot base a multiple of 16). Its offset
// in the chunk, or UINT32_MAX (not inside, or an offset past 4 GB). Every copy queued since the last kick reads guest
// memory at the kick, so a range inside a queued one holds the same bytes there.
// Port 696 (Street12-NX, its street12_fetch_suffix_align): align_mask 15 is the 16-byte phase above; 3 a word's (a package
// with no shader of the aw4 pass: FIFA Street's crowd records are 12 bytes apart). Any other mask is taken as 15.
inline uint32_t ContainedOffsetOf(uintptr_t copy_src, uintptr_t copy_end, uint32_t copy_offset, uintptr_t src,
                                  uint32_t size, uint32_t align_mask = 15u) {
  if (align_mask != 3u && align_mask != 7u)
    align_mask = 15u;
  if (!src || !copy_src || copy_end != src + size || copy_src > src || ((src - copy_src) & align_mask) != 0)
    return UINT32_MAX;
  const uintptr_t into = src - copy_src;
  if (into > uintptr_t(UINT32_MAX - copy_offset))
    return UINT32_MAX;
  return copy_offset + uint32_t(into);
}

// Port 1101 (gracemeria-nx, 2026-12-26; reworked): the same for a copy an earlier kick of the frame made: the upload rings keep
// it until they are reset, and while the store cards show the asked bytes not written since it was made it still holds them.
// The peer proved the copy's whole range, once an interval between two kicks. A game that appends to one big dynamic buffer
// (a lock with NOOVERWRITE, the case the lookup is for) writes the next draw's vertices inside that range after the proof,
// and that draw then read the old bytes. So here the range the draw asks for is proven, at every draw that asks (a written
// page elsewhere in the copy does not matter either). The copy's own range is left to the fetch copies' own table.
struct ContainedEntry {
  uintptr_t src = 0, end = 0;    // the copy's guest bytes (the lead included)
  const void *buffer = nullptr;  // the upload chunk it is in, and where
  uint32_t offset = 0;
  uint64_t generation = 0;       // the kick that copies it
  uint64_t made = 0;             // the interval that kick starts (0: not known)
  uint64_t resets = 0;           // the rings' resets when it was made
  const uint8_t *host = nullptr;  // the copy (the cards' verify)
};
struct ContainedNow {
  uint64_t generation = 0, serial = 0, resets = 0;
  bool across_kicks = false;
};
// clean(src, size, since, host): whether no page of the range was written in interval 'since' or later. A copy whose bytes
// were written is forgotten: this draw's own copy takes its place.
template <class Clean>
inline uint32_t ContainedLookup(ContainedEntry &e, uintptr_t src, uint32_t size, const void *buffer,
                                const ContainedNow &now, uint32_t align_mask, Clean &&clean) {
  if (!buffer || e.buffer != buffer)
    return UINT32_MAX;
  const bool queued = e.generation == now.generation;
  if (!queued && (!now.across_kicks || e.resets != now.resets || !e.made || e.made > now.serial || src == e.src))
    return UINT32_MAX;
  const uint32_t offset = ContainedOffsetOf(e.src, e.end, e.offset, src, size, align_mask);
  if (queued || offset == UINT32_MAX)
    return offset;
  if (clean(src, size, e.made - 1, e.host ? e.host + (src - e.src) : nullptr))
    return offset;
  e = {};
  return UINT32_MAX;
}

// Port 571 (renut_push_constants_skip_compare): a dirty constant group the pushed buffer holds is pushed without the
// compare while under 1 in 10 of the groups compared turn out the same (counted over 1,024 compares); 1 group in 32 is
// still compared, to follow the rate. Pushing a group again is exact (the same bytes).
struct ConstCompareRate {
  uint32_t seen = 0, same = 0, tick = 0;
  bool skip = false;
};
// True: push the group without the compare (the tick advances only while skipping).
inline bool ConstCompareSkip(ConstCompareRate &r) {
  return r.skip && (++r.tick & 31u) != 0;
}
// A compare made: the rate follows it.
inline void ConstCompareNote(ConstCompareRate &r, bool same) {
  ++r.seen;
  r.same += same ? 1u : 0u;
  if (r.seen >= 1024u) {
    r.skip = r.same * 10u < r.seen;
    r.seen = r.same = 0;
  }
}

// Port 572 (renut_mesh_objects_2way): on a miss in a set of two mesh objects, which entry the new object goes over:
// the other entry (true) unless the first is free (empty or of an older generation), or when the other is free or was
// proven longer ago.
inline bool MeshFillOther(bool first_free, bool other_free, uint64_t first_proven, uint64_t other_proven) {
  return !first_free && (other_free || other_proven < first_proven);
}

}  // namespace renut::gpu

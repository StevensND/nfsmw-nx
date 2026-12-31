/**
 * @file    renut_engine/gpu/render/alt_resolve_rule.h
 * @brief   Port 972 (spacemarine-nx c6c5d7a5; hardened): the rules of the alternate-format resolve cache in textures.cpp.
 *
 * A game that resolves into the same address as two host formats in turn (Space Marine: R16F then R8G8B8A8 at one VA, 227 to
 * 1,096 destinations remade for "another host format" in 10 s on the console) had the destination made again at each change:
 * a new image, a barrier drain, the old one retired. With spacemarine_renut_resolve_alt_cache the destination of the other
 * format is parked and taken back at the next change. The rules below are what decides it; the cache itself (the textures,
 * the descriptors) is textures.cpp's. tools/tests/alt_resolve_rule_test.cpp checks them.
 *
 * Port 1066 (clos2-nx, jetstrike94, its 57a2c75c4; 2026-12-26; renut_resolve_alt_scale): the same for an address that takes
 * resolves of two scales in turn. Below 720 lines Lords of Shadow 2 resolves the scene into one texture before its final
 * composite (the 3D's scale) and the finished picture into the same one after it (the display's scale, the UI target): made again
 * twice a frame, and the first resolve into a new destination is drawn, not handed over (renut_handover_seed_dest): a whole
 * screen copied each time.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace renut::gpu {

// The most textures kept, and their host bytes together (the oldest go first past either).
constexpr size_t kAltResolveMaxCount = 16;
constexpr uint64_t kAltResolveMaxBytes = 48ull << 20;

// Whether the cache holds more than it may.
constexpr bool AltResolveOverBudget(size_t count, uint64_t bytes) {
  return count > kAltResolveMaxCount || bytes > kAltResolveMaxBytes;
}

// A destination whose own bytes are over the whole budget is not parked (it would be evicted at once): retired as before.
constexpr bool AltResolveMayPark(uint64_t bytes) { return bytes != 0 && bytes <= kAltResolveMaxBytes; }

// The destination at the address is parked (and one of the new format taken from the cache when there is one) only when the
// resolve would have made it again for its host format alone: a colour render target with an image, no depth words, the same
// fetch description, scale and allocated size, another host format, and not the partial resolve that keeps the destination.
constexpr bool AltResolveEligible(bool key_on, bool depth, bool keep_other_format, bool render_target, bool has_texture,
                                  bool has_words, bool same_desc, bool other_format, bool same_scale,
                                  bool same_alloc) {
  return key_on && !depth && !keep_other_format && render_target && has_texture && !has_words && same_desc &&
         other_format && same_scale && same_alloc;
}

// Port 1066: parked too when the resolve would have made it again for its scale (or the size it has at it) alone: the same
// format and description. Not while the remake carries the old content over ('carries', sasrt_resolve_remake_carry): the parked
// one holds its own older content.
constexpr bool AltResolveScaleEligible(bool key_on, bool depth, bool carries, bool render_target, bool has_texture,
                                       bool has_words, bool same_desc, bool other_format, bool same_scale, bool same_alloc) {
  return key_on && !depth && !carries && render_target && has_texture && !has_words && same_desc && !other_format &&
         !(same_scale && same_alloc);
}
// Port 1066: with nothing to take back, only one used in this very frame alternates; one last used in the frame before is a step of
// the dynamic resolution (every destination changes once) and is retired as before.
constexpr bool AltResolveScaleMayPark(bool eligible, uint64_t used_frame, uint64_t frame) {
  return eligible && used_frame == frame;
}
// Port 1066: a parked texture last used this many frames ago is let go when another is asked for (a scale the 3D has left).
constexpr uint64_t kAltResolveStaleFrames = 300;
constexpr bool AltResolveStale(uint64_t used_frame, uint64_t frame) {
  return frame > used_frame && frame - used_frame > kAltResolveStaleFrames;
}

// A parked texture answers for a resolve at 'va' in 'format' only at the same address, the same format and the same
// description, scale and allocated size.
constexpr bool AltResolveMatches(uint32_t entry_va, uint32_t va, bool same_format, bool has_texture, bool render_target,
                                 bool same_scale, bool same_alloc, bool same_desc) {
  return entry_va == va && same_format && has_texture && render_target && same_scale && same_alloc && same_desc;
}

static_assert(!AltResolveOverBudget(kAltResolveMaxCount, kAltResolveMaxBytes));
static_assert(AltResolveOverBudget(kAltResolveMaxCount + 1, 0));
static_assert(AltResolveOverBudget(0, kAltResolveMaxBytes + 1));
static_assert(AltResolveMayPark(1) && !AltResolveMayPark(0) && AltResolveMayPark(kAltResolveMaxBytes) &&
              !AltResolveMayPark(kAltResolveMaxBytes + 1));
static_assert(AltResolveEligible(true, false, false, true, true, false, true, true, true, true));
static_assert(!AltResolveEligible(false, false, false, true, true, false, true, true, true, true));  // the key off
static_assert(!AltResolveEligible(true, true, false, true, true, false, true, true, true, true));    // depth
static_assert(!AltResolveEligible(true, false, true, true, true, false, true, true, true, true));    // keeps the destination
static_assert(!AltResolveEligible(true, false, false, true, true, true, true, true, true, true));    // has depth words
static_assert(!AltResolveEligible(true, false, false, true, true, false, true, false, true, true));   // the same format
static_assert(!AltResolveEligible(true, false, false, true, true, false, false, true, true, true));   // another description
static_assert(!AltResolveStale(10, 10) && !AltResolveStale(11, 10) && !AltResolveStale(10, 10 + kAltResolveStaleFrames) &&
              AltResolveStale(10, 11 + kAltResolveStaleFrames));
static_assert(AltResolveScaleMayPark(true, 5, 5) && !AltResolveScaleMayPark(true, 4, 5) && !AltResolveScaleMayPark(false, 5, 5));
static_assert(AltResolveScaleEligible(true, false, false, true, true, false, true, false, false, true));    // another scale
static_assert(AltResolveScaleEligible(true, false, false, true, true, false, true, false, true, false));    // its size alone
static_assert(!AltResolveScaleEligible(true, false, false, true, true, false, true, false, true, true));    // nothing changes
static_assert(!AltResolveScaleEligible(true, false, false, true, true, false, true, true, false, true));    // the format too
static_assert(!AltResolveScaleEligible(false, false, false, true, true, false, true, false, false, true));  // the key off
static_assert(!AltResolveScaleEligible(true, true, false, true, true, false, true, false, false, true));    // depth
static_assert(!AltResolveScaleEligible(true, false, true, true, true, false, true, false, false, true));    // carried over
static_assert(!AltResolveScaleEligible(true, false, false, true, true, true, true, false, false, true));    // has depth words
static_assert(!AltResolveScaleEligible(true, false, false, true, true, false, false, false, false, true));  // another description
static_assert(AltResolveMatches(1, 1, true, true, true, true, true, true));
static_assert(!AltResolveMatches(1, 2, true, true, true, true, true, true));
static_assert(!AltResolveMatches(1, 1, false, true, true, true, true, true));

}  // namespace renut::gpu

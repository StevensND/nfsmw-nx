/**
 * @file    gpu/render/resolve_memory_rule.h
 * @brief   Port 2024 (juiced2-nx, EN07Z, 2026-12-28; reworked: nothing waits for the GPU): the memory of a resolve destination, once the
 *          CPU has written over it or the game's heap has moved it.
 *
 * Renut keeps a resolve on the host and takes a texture's memory for the GPU's from then on: the texture of the header it went
 * through, and any other that describes the same memory (textures.cpp ResolvedAlias). On the 360 the memory is all there is. Two things
 * went wrong with it in Juiced 2, whose heap closes its gaps by moving textures (new address in the header, the bytes copied):
 *  - written over: another picture is put where a resolved one was, by the CPU, and shows the old one (one player's portrait was
 *    another's car). Such a destination is let go: the next bind makes a texture of what the memory holds.
 *  - moved: the resolved picture itself goes to another address. The bytes the game copies are those from before the resolve, which
 *    only the GPU has: the texture was made again from them (black, or noise). It goes along instead.
 * The store cards say what was written. They are taken at a resolve into a destination that had been at rest (or is new), and the
 * destinations at rest are looked at in turn, kRestVisits a frame: one resolved every frame costs a compare a resolve and is passed
 * over by its frame number.
 *
 * Tested by tools/tests/resolve_memory_test.py, with the two functions of textures.cpp that use it.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// Base levels of 16 KB (64x64 at 32 bits) to 4 MB. In a smaller one a single store would pass for a new picture.
constexpr uint32_t kRestLeastBytes = 4u * 4096u, kRestMostBytes = 4u << 20;
constexpr bool RestSizeTaken(uint32_t bytes) { return bytes >= kRestLeastBytes && bytes <= kRestMostBytes; }
constexpr uint64_t kRestFrames = 4;
constexpr uint32_t kRestVisits = 4;
// A header whose resolves are let go this often is left alone after: its memory is shared in a way this does not know.
constexpr uint32_t kRestMostDrops = 16;

// What is known of a destination: the store cards' interval from which a write counts, and the frame of the resolve they were taken at;
// the frame of the resolve it was found at rest after (HostTexture::checked_frame is the last one's); a hash of the bytes under it,
// which the resolve did not write (0: some of them may have been written after it, so they prove nothing).
struct ResolveRest {
  uint64_t taken = UINT64_MAX;
  uint64_t resolved = UINT64_MAX;
  uint64_t interval = 0;
  uint64_t hash = 0;
};

// At a resolve in frame 'now', the one before in 'was': whether it may be one that comes to rest (the first after a pause), or another of
// the same frame.
constexpr bool RestMayBegin(uint64_t now, uint64_t was) { return now - was - 1 >= kRestFrames; }

enum class RestStep { Live, Note, Ask };
constexpr RestStep NextRestStep(uint64_t now, uint64_t resolved, uint64_t noted) {
  if (now < resolved + kRestFrames)
    return RestStep::Live;
  return noted == resolved ? RestStep::Ask : RestStep::Note;
}

// Whether each of pages first .. last was written in or after interval 'since' ('serials': the interval each page was last found
// written in). One that was not still holds a part of the resolve, and the whole stays the GPU's, as before the port.
constexpr bool EveryPageSince(const uint32_t *serials, uint32_t first, uint32_t last, uint32_t since) {
  for (uint32_t p = first; p <= last; ++p)
    if (serials[p] < since)
      return false;
  return true;
}

// Two descriptions (textures.cpp MaskedDesc) of the same texture at two addresses.
constexpr bool SameButAddress(const uint32_t a[6], const uint32_t b[6]) {
  constexpr uint32_t kAddress = 0xFFFFF000u;  // of dwords 1 (the base level) and 5 (the mip chain)
  return a[0] == b[0] && ((a[1] ^ b[1]) & ~kAddress) == 0 && a[2] == b[2] && a[3] == b[3] && a[4] == b[4] &&
         ((a[5] ^ b[5]) & ~kAddress) == 0 && ((a[1] ^ b[1]) & kAddress) != 0;
}

}  // namespace renut::gpu

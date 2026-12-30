/**
 * @file    renut_engine/gpu/render/present_alias_rule.h
 * @brief   Port 1252 (nfsmw-nx, 2026-12-26; reworked): which texture Swap shows when the game gives it another header than the one
 *          it resolved the frame through.
 *
 * Need for Speed: Most Wanted resolves the frame into the texture at 4000C380 and gives Swap the header at 4000C340, over the same
 * memory. Renut's textures are kept by their header's address: nothing was found for the second and no frame was shown. Draws that
 * sample such a header already read the resolve's texture (ResolvedAlias, textures.cpp); Swap now does as well.
 * tools/tests/present_alias_rule_test.cpp checks it.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// The last texture a resolve wrote at the front buffer's memory.
struct PresentLatest {
  uint32_t guest_va = 0;     // its header
  bool image = false;        // it has an image that can be scanned out
  bool depth = false;        // a depth resolve
  bool same_data = false;    // the same base address, format (or its twin), size and dimension as Swap's header
  bool registered = false;   // it is what its header's address finds (not a level's or a parked texture)
};

// The header address to show: the latest resolve's when it went through another header, else Swap's own. (The latest one is Swap's
// own for a game that shows what it resolved: nothing changes there.)
constexpr uint32_t PresentTextureVa(bool on, uint32_t swap_va, const PresentLatest &latest) {
  return on && latest.guest_va && latest.guest_va != swap_va && latest.image && !latest.depth && latest.same_data &&
                 latest.registered
             ? latest.guest_va
             : swap_va;
}

}  // namespace renut::gpu

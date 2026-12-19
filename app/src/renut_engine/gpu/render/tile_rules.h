/**
 * @file    gpu/render/tile_rules.h
 * @brief   Port 546 (fnxf_xiii-2, 2026-11-10; hardened): which one-tile draws keep screen coordinates
 *          (render/draw.cpp ComputeViewportSlow). Checked by tools/tests/tile_rules_test.cpp.
 *
 * A draw predicated to one tile is moved by its tile's corner when it is in the tile's own coordinates (N&B's per-tile
 * command buffers). With the viewport transform off altogether (PA_CL_VTE_CNTL bits 0-3 all 0) its positions are window
 * coordinates, which the 360 GPU's per-tile window offset already places: it is never moved.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// The draw's positions are window (screen) coordinates by the transform being off: one tile, not already taken as
// screen-wide, the key on, and VTE's x / y scale and offset bits all clear (other VTE bits do not matter).
constexpr bool TileWindowCoords(bool one_tile, bool screen_wide, bool key_on, uint32_t vte) {
  return one_tile && !screen_wide && key_on && (vte & 0x0Fu) == 0;
}

}  // namespace renut::gpu

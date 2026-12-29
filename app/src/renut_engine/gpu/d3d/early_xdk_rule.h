/**
 * @file    gpu/d3d/early_xdk_rule.h
 * @brief   Port 1107 (burnout-nx, 2026-12-26): what an early XDK's Direct3D (2.0.2417) does differently, as pure
 *          functions of d3d.h's constants (tools/tests/early_xdk_rule_test.cpp). With the base's constants each of them
 *          gives its argument back.
 */
#pragma once

#include <cstdint>

namespace renut::gpu::d3d::early {

// CreateIndexBuffer's format in bits 29-31 of the buffer's Common: a later XDK's D3DFMT_INDEX16 / INDEX32 are 1 (8in16)
// and 6 (32-bit, 8in32), the endian inside. The early one's are 0 and 1, with none: the indices reached the GPU unswapped
// (Burnout Revenge's black sky). The numbers overlap (1 is INDEX16 or INDEX32), so the XDK decides, not the value.
constexpr uint32_t IndexFormat(uint32_t format, bool early) {
  return !early || format > 1 ? format : format ? 6u : 1u;
}

// D3DRESOURCETYPE of textures: the early XDK has the PC's numbers (4 a volume texture, 5 a cube texture, 8 an array) for
// the later ones' 0x11, 0x12 and 0x13. In: as the game passes it. A cube taken for a 2D texture of 6 slices gave matte car
// paint and black windows.
constexpr uint32_t TextureTypeIn(uint32_t type, bool early) {
  if (!early)
    return type;
  switch (type) {
    case 4: return 0x11;
    case 5: return 0x12;
    case 8: return 0x13;
    default: return type;
  }
}
// Out: as D3DResource_GetType and the surface descriptions answer the game.
constexpr uint32_t TextureTypeOut(uint32_t type, bool early) {
  if (!early)
    return type;
  switch (type) {
    case 0x11: return 4;
    case 0x12: return 5;
    case 0x13: return 8;
    default: return type;
  }
}

// The m_Pending words the game's inlined SetVertex/PixelShaderConstantF mark their groups in: 0 and 1, or two words of
// their own among the state tags (the early XDK's 2 and 3).
constexpr bool ConstantTagWordsOk(uint32_t vertex, uint32_t pixel) {
  return (vertex == 0 && pixel == 1) || (vertex >= 2 && vertex < 5 && pixel >= 2 && pixel < 5 && vertex != pixel);
}

}  // namespace renut::gpu::d3d::early

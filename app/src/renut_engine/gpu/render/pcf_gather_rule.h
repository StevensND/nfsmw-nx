// Port 1173 (mf2_nx, MasaGratoR, 2026-12-26: its mf2_pcf_gather; renut_pcf_gather, off, A/B 1002): the fetch constants whose
// four point taps of one 2x2 footprint (a shadow map filtered by hand in the shader) may be one textureGather
// (tools/deko3d_glsl_opt.py pass pcfgather). The rule alone, for BindingWords (draw.cpp) and
// tools/tests/pcf_gather_rule_test.cpp.
//
// The taps must be nothing but the four texels of the footprint: a 2D image at 1x (so half a texel of the guest's size is
// half a texel of the image's), level 0 alone, both filters point, no anisotropy, and address modes that act on each texel
// (wrap, mirror, clamp to the last texel): a gather's four texels take them one by one. The border and mirror-once modes
// are left out: where the hardware applies them (to the position or to the texel) is not checked.
#pragma once

#include <cstdint>

namespace renut::gpu {

// The 2D texture word's flag (SharedConstants.texture_indices[0]; the stacked flags, bits 29-31, are 3D words' only) and
// the conversion word's (constants 950-957 and 1308-1315, draw.cpp SasrtSpecWordsOf: bit 15 known, bit 14 this).
inline constexpr uint32_t kPointFootprintBit = 1u << 29;
inline constexpr uint32_t kConvPointFootprint = 1u << 14;

struct PcfGatherInput {
  bool image_2d = false;     // not 3D, cube or stacked
  bool one_x = false;        // the image and its sampler at 1x
  bool points = false;       // the minification and magnification filters are point
  bool anisotropic = false;  // the sampler's anisotropy is on
  uint32_t min_level = 0;
  uint32_t max_level = 0;
  bool base_map = false;  // the mip filter samples the base level alone (the least level)
  uint32_t address_u = 0, address_v = 0;  // texture_layout.h TextureAddress
};

constexpr bool PcfAddressPerTexel(uint32_t mode) {
  return mode == 0 || mode == 1 || mode == 2 || mode == 4;  // Wrap, Mirror, Clamp, BorderHalf (the host's clamp)
}

constexpr bool PcfGatherFetch(const PcfGatherInput &in) {
  return in.image_2d && in.one_x && in.points && !in.anisotropic && in.min_level == 0 &&
         (in.base_map || in.max_level == 0) && PcfAddressPerTexel(in.address_u) && PcfAddressPerTexel(in.address_v);
}

} // namespace renut::gpu

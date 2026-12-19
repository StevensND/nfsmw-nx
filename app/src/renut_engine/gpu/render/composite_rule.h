// Port 821 (tekken6-nx 24031519, banjo_renut_composite_min_width): whether a composite draw counts as the frame's final one
// by the width of its target. Tekken's copy shader (D1B17C6623378102) also copies into 1024x576 targets earlier in some
// frames (dialog screens); only a draw into a target at least as wide as the front one is the final composite.
#pragma once

#include <cstdint>

namespace banjo::renut_gpu {

// min_width <= 0: any target counts (the base's rule). A target without a known width (width 0) never passes a set minimum.
constexpr bool CompositeWidthOk(uint32_t target_width, int32_t min_width) {
  return min_width <= 0 || target_width >= uint32_t(min_width);
}

}  // namespace banjo::renut_gpu

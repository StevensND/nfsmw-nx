#pragma once
// Port 899 (ncaa14-nx, ncaa14_deko3d_zero_stream_slot): which input slot the missing-input stream takes.
// Pure (tools/tests/zero_stream_rule_test.cpp).
#include <bit>
#include <cstdint>

namespace renut::gpu {

// deko3d has vertex buffers 0-15 only (plume leaves an element on slot 16 a constant zero), so there the missing-input
// stream takes the highest stream a layout leaves free; with all sixteen used, or off the deko3d backend, or with the
// key off, it keeps slot 'fixed' (16). 'used_mask': bit s = stream s is used.
constexpr uint32_t ZeroStreamSlotFor(uint32_t used_mask, bool deko3d, bool key_on, uint32_t fixed) {
  const uint32_t free_mask = ~used_mask & 0xFFFFu;
  if (!deko3d || !key_on || free_mask == 0)
    return fixed;
  return 31u - uint32_t(std::countl_zero(free_mask));
}

}  // namespace renut::gpu

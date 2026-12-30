/**
 * @file    gpu/d3d/gpu_constants_rule.h
 * @brief   Ports 629 and 2022: the registers a D3DDevice_Gpu...ShaderConstantF4 call names, and the groups of four they lie in, as
 *          m_Pending marks them (bit 63 - group). Pure functions (tools/tests/gpu_constants_rule_test.cpp).
 */
#pragma once

#include <cstdint>

namespace renut::gpu::d3d {

// A call whose registers all lie in one stage's 256: 'type' 0 the vertex shader's, 1 the pixel shader's.
constexpr bool GpuConstantsInRange(uint32_t type, uint32_t start, uint32_t count) {
  return type <= 1 && count && start < 256 && count <= 256 - start;
}

// The groups of registers start .. start + count - 1 (in range, as above).
constexpr uint64_t FloatConstantGroups(uint32_t start, uint32_t count) {
  const uint32_t first = start >> 2, last = (start + count - 1) >> 2;
  return (~uint64_t(0) >> first) & (~uint64_t(0) << (63 - last));
}

}  // namespace renut::gpu::d3d

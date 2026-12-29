/**
 * @file    gpu/guest/shader_look_rule.h
 * @brief   Port 1640 (speed round, 2026-12-27): whether a guest address is a live shader record of the renderer's, asked of the
 *          record itself. A pure rule, tested by tools/tests/shader_look_test.py.
 *
 * A shader the renderer made is a ShaderRecord at the shader's own guest address, in the one block of guest memory all records come
 * from. Every way that starts from such an address (the draw's shader, the last bind of a vertex shader, the constants a shader
 * reads) went through a table first (a 512 KB memo, a 128 KB table of binds, a byte per 16 bytes of the block), each a line of its
 * own that has left the cache by the next frame, and read the record afterwards. The record can say it itself: a mark made of its
 * address and its kind, on the line all of them read next, written when the record is ready and taken out before it goes.
 *
 * No other header of the project, so that the test runs this file.
 */
#pragma once

#include <bit>
#include <cstdint>

namespace renut::gpu {

// The block the records come from. 'granules' 0: nobody looks (no shader made yet, or the key off).
struct alignas(64) ShaderLookSpan {  // (a line of its own: nobody writes it while the game runs)
  uint8_t *bias = nullptr;  // + a guest address of the block: its host address
  uint32_t base = 0;        // the block's first guest address
  uint32_t granules = 0;    // places a record may start at: every 16 bytes, none so late that it would end past the block
};
constexpr uint32_t kShaderLookShift = 4;  // (an allocation of the block starts on 16 bytes: guest_records.cpp)

constexpr uint32_t ShaderLookGranules(uint32_t block_bytes, uint32_t record_bytes) {
  return block_bytes < record_bytes ? 0 : ((block_bytes - record_bytes) >> kShaderLookShift) + 1;
}
// Whether a record may start at 'va': its memory may be read. One rotation and one compare (the bits below a granule become the
// highest ones; an address below the block is a large one).
constexpr bool ShaderLookInside(uint32_t va, uint32_t base, uint32_t granules) {
  return std::rotr(va - base, int(kShaderLookShift)) < granules;
}
// What a live record of 'kind' at 'va' carries. The address is in it, so a copy of a record's bytes elsewhere is none; 0 (a record
// not ready, or on its way out) is never one. (The kind in the upper half word: a known one is made by one instruction.)
constexpr uint64_t ShaderLookMark(uint32_t va, uint32_t kind) {
  return (uint64_t(va) << 32) | (uint64_t(0x5AD0u + kind) << 16);
}

}  // namespace renut::gpu

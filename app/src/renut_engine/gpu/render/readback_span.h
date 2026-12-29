/**
 * @file    gpu/render/readback_span.h
 * @brief   Port 1086 (BAO-NX and gracemeria-nx, 2026-12-26; reworked): the bytes of a readback buffer that a frame's
 *          entries are read from. Checked by tools/tests/readback_span_test.cpp; render/draw.cpp calls it.
 *
 * A CPU-cached readback buffer has the lines it is about to read dropped by map(readRange) (plume's deko3d buffer: a cache
 * operation a line), so the range must hold every byte read and should hold little else: 2 MB of lines dropped for one
 * 64x32 level cost more than reading it. Add() takes an entry as it was copied: `rows` rows, `row_pitch` bytes apart, the
 * last one `row_bytes` long. An entry with nothing in it adds nothing; one that does not fit the buffer (or overflows)
 * makes the span the whole buffer, which is always right.
 */
#pragma once

#include <algorithm>
#include <cstdint>

namespace renut::gpu {

struct ReadbackSpan {
  uint64_t begin = UINT64_MAX, end = 0;
  bool whole = false;

  constexpr void Add(uint64_t offset, uint64_t rows, uint64_t row_pitch, uint64_t row_bytes, uint64_t buffer_bytes) {
    if (!rows || !row_bytes)
      return;
    if (offset > buffer_bytes || rows > buffer_bytes || row_pitch > buffer_bytes || row_bytes > buffer_bytes ||
        (rows - 1) * row_pitch > buffer_bytes || offset + (rows - 1) * row_pitch + row_bytes > buffer_bytes) {
      whole = true;
      return;
    }
    begin = std::min(begin, offset);
    end = std::max(end, offset + (rows - 1) * row_pitch + row_bytes);
  }
  constexpr uint64_t Begin() const { return whole || begin >= end ? 0 : begin; }
  constexpr uint64_t End(uint64_t buffer_bytes) const {
    return whole ? buffer_bytes : begin >= end ? 0 : std::min(end, buffer_bytes);
  }
};

// Where the next entry goes: after the last one, on a 512-byte boundary (what a copy's placement asks for).
constexpr uint32_t ReadbackNextOffset(uint32_t offset, uint32_t bytes) {
  return (offset + bytes + 511u) & ~511u;
}

}  // namespace renut::gpu

#pragma once
// renut-ultimate port 892 (ncaa14-nx cce4e0bf, 2026-12-08; its finding 16): the 0xE0000000 view of physical memory.
//
// The 360 maps physical memory (512 MB) at 0xA0000000 / 0xC0000000 / 0xE0000000. The 0xE0000000 view starts 4 KB into
// it (xmemory.cpp's map_info: file offset 0x100001000), so its last 4 KB page (guest 0xFFFFF000) lies past the end of
// physical memory (0x120000000), where a flat mapping has nothing: a fault on the Switch's guest window (the handler's
// physical commit takes offsets inside physical memory only). The 360 and the PC wrap it to physical page 0 (an
// address wraps at the end of the aperture): NCAA Football 14 reads there (-4 from a near-null pointer, port 891).
// A view that runs past the end is mapped in two parts, the overhang from the start of physical memory.
//
// Pure (tools/tests/physical_view_wrap_test.cpp).
#include <cstddef>
#include <cstdint>

namespace rex::memory {

constexpr uint64_t kPhysicalFileBegin = 0x100000000ull;  // xmemory.cpp map_info: the physical raw view's file offset
constexpr uint64_t kPhysicalFileEnd = 0x120000000ull;    // and its end (512 MB)

struct PhysicalViewSplit {
  bool wraps = false;   // false: map the view as it is (first = length, second = 0)
  size_t first = 0;     // bytes from file_offset
  size_t second = 0;    // bytes from kPhysicalFileBegin, mapped right after the first
};

// A view whose file range starts inside physical memory and runs past its end wraps; anything else (a view that fits,
// one that starts outside physical memory, a zero length, an offset + length that overflows) is left alone.
constexpr PhysicalViewSplit SplitPhysicalView(uint64_t file_offset, size_t length) {
  PhysicalViewSplit out;
  out.first = length;
  if (length == 0 || file_offset < kPhysicalFileBegin || file_offset >= kPhysicalFileEnd)
    return out;
  if (file_offset > UINT64_MAX - length || file_offset + length <= kPhysicalFileEnd)
    return out;
  const uint64_t first = kPhysicalFileEnd - file_offset;
  const uint64_t second = length - first;
  // The overhang must fit in the physical range itself (never wrap twice, never into the first part).
  if (second > kPhysicalFileEnd - kPhysicalFileBegin)
    return out;
  out.wraps = true;
  out.first = size_t(first);
  out.second = size_t(second);
  return out;
}

}  // namespace rex::memory

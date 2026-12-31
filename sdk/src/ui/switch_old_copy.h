#pragma once
// Port 1214 (fh1-nx, KazekiKitten, its 49dd3c9f; 2026-12-26): the loader's copy of the code is memory again once the code
// runs from another one. The rule of switch_code_blocks.cpp's RexCodeBlocksTakeOldCopy, without the kernel:
// tools/tests/old_code_copy_test.cpp.
#include <cstddef>
#include <cstdint>

namespace rex::old_copy {

struct Piece {
  uint64_t at = 0, size = 0;
};
// What the kernel says of an address: the range it is in, and whether that is plain heap memory (readable and writable,
// lent to nobody).
struct Memory {
  uint64_t at = 0, size = 0;
  bool plain = false;
};

// The loader's copy of the pieces that never change (the text and the read-only data), as one range: up to the first
// piece that does not follow the one before it, or 'data' (its copy is needed whole for the way back).
inline Piece Range(const Piece* pieces, int count, int data) {
  Piece out;
  for (int i = 0; i < count && i != data; ++i) {
    if (!pieces[i].size) continue;
    if (!out.size) {
      out = pieces[i];
    } else if (pieces[i].at == out.at + out.size) {
      out.size += pieces[i].size;
    } else {
      break;
    }
  }
  return out;
}

// 'bytes' at a multiple of 'align' (a power of two) from 'next' on inside 'range': its address, or 0 when they do not fit
// or any page of them is not plain memory. 'query' (address) -> Memory.
template <typename Query>
uint64_t Take(const Piece& range, uint64_t next, uint64_t bytes, uint64_t align, Query&& query) {
  if (!range.size || !bytes || !align || (align & (align - 1))) return 0;
  const uint64_t end = range.at + range.size;
  uint64_t at = next > range.at ? next : range.at;
  at = (at + align - 1) & ~(align - 1);
  if (at < range.at || at >= end || bytes > end - at) return 0;
  for (uint64_t seen = at; seen < at + bytes;) {
    const Memory m = query(seen);
    if (!m.plain || !m.size || seen < m.at || seen - m.at >= m.size) return 0;
    seen = m.at + m.size;
  }
  return at;
}

}  // namespace rex::old_copy

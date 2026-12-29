// Port 1275 (MPayne3-nx, maafeu, 2026-12-26): what RexCodeBlocksRestore (switch_code_blocks.cpp) looks at before it gives the
// program's segments back to the homebrew loader's copy, with the other threads stopped where they stood. Pure, over a
// query of the kernel's memory blocks: tools/tests/code_swap_rule_test.cpp.
#pragma once

#include <cstdint>

namespace rex::switch_swap {

struct Block {
  uint64_t begin = 0, end = 0;
  uint32_t attributes = 0;  // svcQueryMemory's: 1 lent out, 2 in a system call's hands, 4 a device's, 8 uncached, 16 its permission fixed
  bool readable = false;
};

// The kernel unmaps code memory only when no page of it has an attribute but the fixed permission. A stopped thread's
// system call may still have a buffer in the data; the service lets it go when it has answered.
constexpr uint32_t kHarmless = 16;

// Whether every page of [begin, end) can be moved now. query(address, &block): false when the kernel gives no answer.
template <typename Query>
bool CanMove(uint64_t begin, uint64_t end, Query&& query) {
  while (begin < end) {
    Block b;
    if (!query(begin, &b) || b.end <= begin || (b.attributes & ~kHarmless) != 0) return false;
    begin = b.end;
  }
  return true;
}

// The same for the pages the segments go back to: the kernel maps only plain memory as code, lent to nobody. (With the loader's
// copy in use as memory, port 1214, a stopped thread's system call may have a buffer there too.)
template <typename Query>
bool CanTake(uint64_t begin, uint64_t end, Query&& query) {
  while (begin < end) {
    Block b;
    if (!query(begin, &b) || b.end <= begin || b.attributes != 0 || !b.readable) return false;
    begin = b.end;
  }
  return true;
}

// Calls copy(begin, size) for the readable parts of [begin, end): a page that cannot be read (port 1260's, caught between its
// two permissions) is left out and does not end the program here.
template <typename Query, typename Copy>
void ForReadable(uint64_t begin, uint64_t end, Query&& query, Copy&& copy) {
  while (begin < end) {
    Block b;
    if (!query(begin, &b) || b.end <= begin) return;
    const uint64_t stop = b.end < end ? b.end : end;
    if (b.readable) copy(begin, stop - begin);
    begin = stop;
  }
}

}  // namespace rex::switch_swap

// Port 1014 (kanelynch-nx e7e9266d, iqbalriz; spongebob-nx has it too, 2026-12-26): how many blocks of a package file can
// be listed without reading its hash chain. Tested by tools/tests/stfs_contiguous_rule_test.cpp.
#pragma once

#include <cstdint>

namespace rex::filesystem {

// The blocks start, start + 1, ... of a file its directory entry marks contiguous, or 0: walk the chain. The bounds are
// the peers' missing ones: the run must lie inside the volume ('total_blocks' of the volume descriptor), have as many
// blocks as the entry says it was given ('allocated_blocks', what the walk's result is checked against), and never
// reach the end-of-chain number.
constexpr uint32_t ContiguousBlocks(bool marked_contiguous, uint32_t start_block, uint32_t length,
                                    uint32_t allocated_blocks, uint32_t total_blocks) {
  constexpr uint32_t kBlock = 0x1000, kEndOfChain = 0xFFFFFF;
  if (!marked_contiguous || length == 0) {
    return 0;
  }
  const uint32_t blocks = uint32_t((uint64_t(length) + kBlock - 1) / kBlock);
  const uint64_t end = uint64_t(start_block) + blocks;
  if (blocks != allocated_blocks || end > total_blocks || end > kEndOfChain) {
    return 0;
  }
  return blocks;
}

}  // namespace rex::filesystem

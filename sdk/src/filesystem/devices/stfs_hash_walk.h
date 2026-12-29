/**
 * @file        filesystem/devices/stfs_hash_walk.h
 * @brief       The way through a package's hash tables to the entry of one block.
 *
 * Port 1477 (host code round, 2026-12-27): GetBlockHash held the read of a table three times and asked the tables it keeps
 * twice for each block. Here the way is one loop: up from level 0 to the first table that is kept (or to the package's top
 * level), then down again, reading the missing ones; the entry on the way down says which of its two copies the table below
 * is read from. Test: tools/tests/stfs_hash_walk_test.cpp.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace rex::filesystem {

/// `offset(level)`: where the table of that level that covers the block lies. `kept(offset)`: the table if it was read before,
/// or null. `read(offset, second, level)`: reads it (its second copy when `second`) and keeps it, or null.
/// `per_table`: the entries of a table; `blocks[L]`: the blocks one table of level L covers.
template <class Offset, class Kept, class Read>
auto StfsWalkToHash(uint32_t block, uint32_t total_blocks, bool read_only, bool second_root, const uint32_t (&blocks)[3],
                    const Offset& offset, const Kept& kept, const Read& read) -> decltype(&kept(0)->entries[0]) {
  // A read-only package has no second copies, so the levels above are not needed.
  const uint32_t top = read_only || total_blocks <= blocks[0] ? 0 : total_blocks <= blocks[1] ? 1 : 2;
  size_t at[3];
  uint32_t level = 0;
  auto* table = kept(at[0] = offset(0));
  while (!table && level != top) {
    ++level;
    table = kept(at[level] = offset(level));
  }
  bool second = !read_only && second_root;
  for (;;) {
    if (!table && !(table = read(at[level], second, level))) return nullptr;
    if (!level) return &table->entries[block % blocks[0]];
    second = table->entries[(block / blocks[level - 1]) % blocks[0]].levelN_active_index();
    --level;
    table = nullptr;
  }
}

}  // namespace rex::filesystem

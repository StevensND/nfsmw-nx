// Port 1016 (torchlight-nx, 2026-12-26): a folder deleted entry by entry, for a host whose remove_all does nothing.
// Tested by tools/tests/remove_tree_test.cpp; used through rex::filesystem::RemoveTree (rex/filesystem.h).
#pragma once

#include <cstdint>
#include <filesystem>

namespace rex::filesystem {

// May 'path' be deleted with everything below it? Never an empty path, a relative one, or a drive's root.
inline bool RemovableTree(const std::filesystem::path& path) {
  if (path.empty() || !path.has_filename() || !path.has_parent_path()) {
    return false;
  }
  for (const auto& part : path) {
    if (part == "..") {
      return false;
    }
  }
  return path.parent_path() != path;
}

// Deletes what 'list' (folder -> range of {name, is_directory}) finds below 'path', then 'path' itself, each with
// 'remove' (path -> bool; a file or an empty folder). An entry that cannot be deleted does not stop the others. Returns
// how many went. Folders deeper than 'depth' are left (a listing that goes round in circles).
template <typename List, typename Remove>
uintmax_t RemoveListedTree(const std::filesystem::path& path, List&& list, Remove&& remove, int depth = 32) {
  uintmax_t removed = 0;
  if (depth > 0) {
    for (const auto& entry : list(path)) {
      if (entry.name.empty() || entry.name == "." || entry.name == "..") {
        continue;
      }
      if (entry.is_directory) {
        removed += RemoveListedTree(path / entry.name, list, remove, depth - 1);
      } else if (remove(path / entry.name)) {
        ++removed;
      }
    }
  }
  return removed + (remove(path) ? 1 : 0);
}

}  // namespace rex::filesystem

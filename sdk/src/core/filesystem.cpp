/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>

#include <rex/cvar.h>  // port 1016
#include <rex/filesystem.h>
#include <rex/filesystem/no_throw.h>  // port 2071
#include <rex/filesystem/remove_tree.h>  // port 1016
#include <rex/logging.h>  // port 1016

// Port 1016 (torchlight-nx's BorrarCarpeta, 2026-12-26): on its console std::filesystem::remove_all left a deleted
// character's folder where it was, without an error (the directory iterator of that toolchain's library saw no entries).
// Not seen in the base, whose saves are deleted with it too, so remove_all stays the first way and the result is looked
// at: only a folder that is still there is deleted entry by entry.
REXCVAR_DEFINE_BOOL(filesystem_remove_tree, true, "Filesystem",
                    "A deleted save, content folder or guest folder that is still there after the host library's "
                    "remove_all is deleted entry by entry from a listing of its own (torchlight-nx: remove_all did "
                    "nothing on the console and saves could not be deleted). false: remove_all alone, as before");

namespace rex {
namespace filesystem {

bool CreateParentFolder(const std::filesystem::path& path) {
  if (path.has_parent_path()) {
    auto parent_path = path.parent_path();
    if (!Exists(parent_path)) {
      return MakeFolders(parent_path);  // port 2071: no exception, and one made meanwhile is made
    }
  }
  return true;
}

[[gnu::cold]] std::uintmax_t RemoveTree(const std::filesystem::path& path, std::error_code& ec) {
  ec.clear();
  const std::uintmax_t removed = std::filesystem::remove_all(path, ec);
  std::error_code check;
  if (!REXCVAR_GET(filesystem_remove_tree) ||
      std::filesystem::symlink_status(path, check).type() == std::filesystem::file_type::not_found ||
      !RemovableTree(path)) {
    return removed;
  }
  struct Listed {
    std::filesystem::path name;
    bool is_directory;
  };
  const std::uintmax_t listed = RemoveListedTree(
      path,
      [](const std::filesystem::path& folder) {
        std::vector<Listed> out;
        std::error_code e;
        // A link is deleted, never followed (there are none on the card's FAT; ListFiles tells a link to a folder as one).
        if (std::filesystem::is_symlink(std::filesystem::symlink_status(folder, e))) {
          return out;
        }
        for (auto& info : ListFiles(folder)) {
          out.push_back({std::move(info.name), info.type == FileInfo::Type::kDirectory});
        }
        return out;
      },
      [](const std::filesystem::path& entry) {
        std::error_code e;
        return std::filesystem::remove(entry, e) && !e;
      });
  const bool gone = std::filesystem::symlink_status(path, check).type() == std::filesystem::file_type::not_found;
  REXLOG_WARN("RemoveTree: '{}' was still there after remove_all ({}); entry by entry: {} deleted, {}",
              rex::path_to_utf8(path), ec ? ec.message() : std::string("no error"), listed,
              gone ? "gone" : "STILL THERE");
  if (!gone) {
    if (!ec) {
      ec = std::make_error_code(std::errc::directory_not_empty);
    }
    return static_cast<std::uintmax_t>(-1);
  }
  ec.clear();
  return listed + (removed == static_cast<std::uintmax_t>(-1) ? 0 : removed);
}

}  // namespace filesystem
}  // namespace rex

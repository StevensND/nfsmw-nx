/**
 * @file        rex/filesystem/no_throw.h
 * @brief       Port 2071 (tf2rotf-nx, mzy1996, 2026-12-28): the host's folders looked at without an exception.
 *
 * A range-for over a std::filesystem::directory_iterator that was made with an error_code still throws when the next entry
 * cannot be read, and so do exists(path) and its like on any error but "not there". Nothing catches it: the game ended (the
 * peer's console: 2345-0104, a card's folder). Here an error is an answer: "not there", or the walk's end.
 * No other header of the SDK needed (tools/tests/fs_no_throw_test.cpp).
 */
#pragma once

#include <cstdint>
#include <filesystem>
#include <system_error>

namespace rex::filesystem {

inline bool Exists(const std::filesystem::path& path) {
  std::error_code ec;
  return std::filesystem::exists(path, ec) && !ec;
}
// Not there for certain. For a file that is written when it is missing (a toml, a save): one that only cannot be asked about
// must not be taken for a missing one and written over.
inline bool Missing(const std::filesystem::path& path) {
  std::error_code ec;
  return std::filesystem::status(path, ec).type() == std::filesystem::file_type::not_found;
}
inline bool IsFolder(const std::filesystem::path& path) {
  std::error_code ec;
  return std::filesystem::is_directory(path, ec) && !ec;
}
// 0 when it cannot be asked.
inline std::uintmax_t FileSize(const std::filesystem::path& path) {
  std::error_code ec;
  const std::uintmax_t size = std::filesystem::file_size(path, ec);
  return ec ? 0 : size;
}
// The folder with all above it; true when it is there at the end, whoever made it.
inline bool MakeFolders(const std::filesystem::path& path) {
  std::error_code ec;
  std::filesystem::create_directories(path, ec);
  return IsFolder(path);
}

// Every entry from `it` on, until visit(entry) says false or the next one cannot be read: false then, ec saying why.
template <class Iterator, class Visit>
bool WalkFrom(Iterator it, std::error_code& ec, Visit&& visit) {
  const Iterator end;
  while (!ec && it != end) {
    if (!visit(*it)) {
      return true;
    }
    it.increment(ec);
  }
  return !ec;
}

// The entries of one folder. visit(const directory_entry&) -> bool (false: enough). A folder that is not there or cannot be
// opened: false, with ec.
template <class Visit>
bool WalkFolder(const std::filesystem::path& folder, std::error_code& ec, Visit&& visit) {
  ec.clear();
  std::filesystem::directory_iterator it(folder, std::filesystem::directory_options::skip_permission_denied, ec);
  return WalkFrom(std::move(it), ec, visit);
}

// The files and folders below `folder`, a folder before what is in it, links not followed. A folder that cannot be read to
// its end costs only its own rest (a recursive_directory_iterator gives up everything that was still to come). Returns how
// many such folders there were; `first` is the first one's error. Folders deeper than `depth` are left.
template <class Visit>
int WalkTree(const std::filesystem::path& folder, std::error_code& first, Visit&& visit, int depth = 32) {
  int failed = 0;
  std::error_code ec;
  const bool whole = WalkFolder(folder, ec, [&](const std::filesystem::directory_entry& entry) {
    visit(entry);
    std::error_code ask;
    if (depth > 1 && !entry.is_symlink(ask) && entry.is_directory(ask)) {
      failed += WalkTree(entry.path(), first, visit, depth - 1);
    }
    return true;
  });
  if (!whole) {
    if (!first) {
      first = ec;
    }
    ++failed;
  }
  return failed;
}

}  // namespace rex::filesystem

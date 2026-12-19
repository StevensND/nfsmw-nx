#pragma once
// Two rules on guest paths (pure: tools/tests/guest_path_rules_test.cpp).
//
// Port 562 (fnv-nx, CypherNoodle/FNV-NX at e9e53ce, its docs/patches/vfs-relative-fallback.patch, 2026-12-04):
// Fallout: New Vegas opens most of its data by a bare relative name ("Fallout - Textures.bsa", no "game:" or "d:", no
// \Device\ path). The 360 resolves such a name from the title's current directory, the one its XEX ran from (game:\).
// The base found no device for it ("ResolvePath(...) failed - device not found"): the game ran without its BSAs and
// later called address 0. FNV-NX mounted a device with an empty prefix that matched every path no other device took
// (so "cache:\x" and every unmounted drive too) and then had to keep later mounts (DLC) ahead of it. Here only a path
// with no root and no drive is taken, and as game:\<path> (VirtualFileSystem::ResolvePath, vfs_relative_paths).
//
// Port 566 (fnv-nx, its xboxkrnl_io.cpp): the game opens "d:\" with FILE_NON_DIRECTORY_FILE to check its disc. On
// the console D: is the disc's volume and the open succeeds; the base opened the root directory and refused it
// (STATUS_FILE_IS_A_DIRECTORY), and the game showed its dirty-disc error. NtCreateFile drops the flag for the disc's
// root alone (io_disc_root_open_as_volume).
#include <cstddef>
#include <string_view>

namespace rex::filesystem {

// A path with neither a root (a leading separator) nor a drive (a ':' in its first component), after
// utf8_canonicalize_guest_path ("." and ".." gone). Empty: false.
inline bool IsBareRelativeGuestPath(std::string_view path) {
  if (path.empty() || path.front() == '\\' || path.front() == '/')
    return false;
  const size_t separator = path.find_first_of("\\/");
  const std::string_view first = path.substr(0, separator);
  if (first.empty() || first.find(':') != std::string_view::npos)
    return false;
  // Canonical paths have no "." or ".." left; one that still does is not a name.
  if (first == "." || first == "..")
    return false;
  return true;
}

// "d:" or "d:\" (either case, any run of separators after the colon): the disc volume's root, nothing below it.
inline bool IsDiscVolumeRoot(std::string_view path) {
  if (path.size() < 2 || (path[0] != 'd' && path[0] != 'D') || path[1] != ':')
    return false;
  for (size_t i = 2; i < path.size(); ++i)
    if (path[i] != '\\' && path[i] != '/')
      return false;
  return true;
}

}  // namespace rex::filesystem

/**
 * @file    rex/filesystem/dlc_index_rule.h
 * @brief   Port 542 (wwe2k14-nx v1.0.1, its 0906b13f; hardened): the pure decisions of the DLC package's VFS index.
 *          Checked by tools/tests/dlc_index_rule_test.cpp.
 *
 * A marketplace-content package (DLC) mounted as a writable host folder was scanned with one stat per file at every
 * open (WWE 2K14: 45-53 entries, 115-172 ms on the SD, four times, during the title movie). With
 * `vfs_index_dlc` it gets an on-disk index of its own, <cache folder>/vfs_index_dlc_<name>.bin, loaded and validated
 * by the game folder's index code (every directory listed again, names, types and sizes; a stale or unreadable index
 * is thrown away and the scan runs as before).
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace rex::filesystem {

// Whether a package gets an index: the key is on and it is a marketplace-content package mounted from a folder
// (one read in place from its package file has its own device).
constexpr bool DlcPackageUsesIndex(bool key_on, bool is_marketplace_content, bool read_in_place) {
  return key_on && is_marketplace_content && !read_in_place;
}

// The index file name for a package name: "vfs_index_dlc_" + the name with every character outside [A-Za-z0-9._-]
// replaced by '_' (a name may hold separators or other characters a file name cannot) + ".bin". A name that was
// changed by this, cut at 64 characters or is empty gets an 8-digit hash of the original, so that two names never
// share a file ("a/b" and "a_b").
inline std::string DlcIndexFileName(std::string_view package_name) {
  constexpr size_t kMaxName = 64;
  std::string clean;
  bool changed = package_name.empty();
  uint32_t hash = 2166136261u;  // FNV-1a of the original
  for (char c : package_name) {
    hash = (hash ^ static_cast<uint8_t>(c)) * 16777619u;
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                    c == '_' || c == '-';
    if (!ok) changed = true;
    if (clean.size() < kMaxName) {
      clean.push_back(ok ? c : '_');
    } else {
      changed = true;
    }
  }
  // "." and ".." are not file names.
  if (clean == "." || clean == "..") changed = true;
  if (changed) {
    static const char* const hex = "0123456789abcdef";
    clean.push_back('_');
    for (int shift = 28; shift >= 0; shift -= 4) clean.push_back(hex[(hash >> shift) & 15]);
  }
  return "vfs_index_dlc_" + clean + ".bin";
}

}  // namespace rex::filesystem

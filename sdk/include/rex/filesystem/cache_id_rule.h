/**
 * @file    rex/filesystem/cache_id_rule.h
 * @brief   Port 533 (wwe2k14-nx v1.0.1, its 0906b13f; hardened): the path a read-only file's cache id is keyed by
 *          (host_path_file.cpp, the block and range caches). Checked by tools/tests/cache_id_rule_test.cpp.
 *
 * The id came from the entry's path relative to its device, so the same name in two devices shared one id: WWE 2K14's
 * four DLC packages each hold info/catalog.dlc, catalog_hd.arc and catalog_sd.arc, and a read of one at the same
 * offset and size as an earlier read of another was answered with the other's bytes. With `io_cache_id_absolute` the
 * id is keyed by the absolute path (the device's mount path included); an entry without one keeps the relative path.
 */
#pragma once

#include <string>

namespace rex::filesystem {

inline const std::string& CacheIdKey(bool absolute_on, const std::string& relative, const std::string& absolute) {
  return absolute_on && !absolute.empty() ? absolute : relative;
}

}  // namespace rex::filesystem

// Port 1015 (torchlight-nx's nfsmw-sdk.patch, reworked, 2026-12-26): what a guest rename does when its new name is taken,
// and the replacement on a host whose rename refuses a taken name (Horizon). Tested by tools/tests/rename_rule_test.cpp.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string_view>
#include <system_error>

namespace rex::filesystem {

enum class RenameRule : uint8_t {
  kRename,     // the name is free, or it is this very file (another case of its own name)
  kReplace,    // the name is taken and the caller asked for it
  kCollision,  // taken, and the caller did not: X_STATUS_OBJECT_NAME_COLLISION, nothing touched
  kDenied,     // taken by a folder: never replaced (as NT): X_STATUS_ACCESS_DENIED
};

constexpr RenameRule DecideRename(bool target_exists, bool target_is_directory, bool same_file, bool replace_existing) {
  if (!target_exists || same_file) {
    return RenameRule::kRename;
  }
  if (!replace_existing) {
    return RenameRule::kCollision;
  }
  return target_is_directory ? RenameRule::kDenied : RenameRule::kReplace;
}

// The replaced file waits under this name until the new one is in place. One found at a mount is a replacement that was
// cut off: with the file itself missing it is put back, else it is what a finished one left behind.
inline constexpr std::string_view kReplacedSuffix = ".rexold";

// 'from' put in the place of 'to' by 'rename' (from, to) -> bool, which may refuse a taken name, and 'remove' (path).
// The old file is never truncated or deleted before the new one has its name: a failure puts it back. False: nothing
// changed.
template <typename Rename, typename Remove>
bool ReplaceByRename(const std::filesystem::path& from, const std::filesystem::path& to, Rename&& rename,
                     Remove&& remove) {
  if (rename(from, to)) {
    return true;  // Windows, POSIX: replaced in one step
  }
  std::filesystem::path aside = to;
  aside += kReplacedSuffix;
  remove(aside);  // left by an earlier replacement
  if (!rename(to, aside)) {
    return false;  // open somewhere, or not ours to move
  }
  if (!rename(from, to)) {
    rename(aside, to);
    return false;
  }
  remove(aside);
  return true;
}

// Port 1574: a replacement cut off (the power) between its two renames left the last whole file beside this name: put back
// when the name is free. Before a file so written is first read. True: it was.
inline bool PutBackReplaced(const std::filesystem::path& path) {
  std::error_code ec;
  if (path.empty() || std::filesystem::exists(path, ec)) {
    return false;
  }
  std::filesystem::path aside = path;
  aside += kReplacedSuffix;
  std::filesystem::rename(aside, path, ec);
  return !ec;
}

}  // namespace rex::filesystem

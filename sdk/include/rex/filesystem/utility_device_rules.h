#pragma once
// Port 897 (upstream rexglue-sdk 3dcc18b, NCAAFootball14Recomp, via ncaa14-nx cd 2026-12-07): StfsCreateDevice mounts the
// console's utility ("cache") partition. It is scratch space, not a content package, so it is backed by a host folder
// in the user data root. Pure rules (tools/tests/utility_device_rules_test.cpp).
#include <cstdint>
#include <filesystem>
#include <string>

namespace rex::filesystem {

// A title makes one or two (cache, and a second partition on some XDKs); a loop of calls is not given a folder each.
constexpr int kMaxUtilityDevices = 8;

// "\Device\cache<N>" and <root>/cache/cache<N>. A negative or too large index has none (empty).
inline std::string UtilityDeviceMountPath(int index) {
  if (index < 0 || index >= kMaxUtilityDevices)
    return {};
  return "\\Device\\cache" + std::to_string(index);
}

inline std::filesystem::path UtilityDeviceHostFolder(const std::filesystem::path& user_data_root, int index) {
  if (user_data_root.empty() || index < 0 || index >= kMaxUtilityDevices)
    return {};
  return user_data_root / "cache" / ("cache" + std::to_string(index));
}

// Port 1952 (svr2007-nx 1.1.0, seaman-271, 2026-12-27): a game that keeps copies of its disc's files on the utility partition (2 GB in WWE
// SmackDown vs. Raw 2007) gains by it on a console, where the disc is slow. On the Switch the copies are written to the card the game is read
// from, while it plays: stutter that got worse the longer a match took. Files of this many bytes there are said in the log.
constexpr uint64_t kUtilityCopiesBytes = 128ull << 20;

// With the partition off (stfs_create_device_utility = false) nobody reads what an earlier run left there: `remove`(folder) for each of the
// folders above that `is_folder`(folder) finds. How many went.
template <typename IsFolder, typename Remove>
int RemoveUtilityLeftovers(const std::filesystem::path& user_data_root, IsFolder&& is_folder, Remove&& remove) {
  int removed = 0;
  for (int index = 0; index < kMaxUtilityDevices; ++index) {
    const std::filesystem::path folder = UtilityDeviceHostFolder(user_data_root, index);
    removed += !folder.empty() && is_folder(folder) && remove(folder);
  }
  return removed;
}

}  // namespace rex::filesystem

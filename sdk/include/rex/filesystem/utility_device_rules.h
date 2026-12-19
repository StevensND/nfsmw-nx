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

}  // namespace rex::filesystem

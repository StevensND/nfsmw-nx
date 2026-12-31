/**
 * @file        rex/filesystem/device_path_rule.h
 * @brief       Port 2072 (tf2rotf-nx, mzy1996, 2026-12-28): is a path of a settings file whole, or beside the program?
 *
 * std::filesystem on the Switch does not know newlib's devices: "sdmc:/dlc" has no root to it, so it counted as relative and
 * became "/switch/game/sdmc:/dlc", a folder that is never there. The card's paths are given as "/dlc" (the form the rest of
 * the runtime uses and std::filesystem understands); another device's ("romfs:/x", "usbhs0:/x") stay as they are.
 * Tested by tools/tests/device_path_test.cpp.
 */
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace rex::filesystem {

// The length of the device's name when `path` starts with one ("sdmc:/x": 4), else 0. One letter is a Windows drive, not a
// device, and "name:x" without the slash is not a whole path.
constexpr std::size_t DeviceNameLength(std::string_view path) {
  std::size_t n = 0;
  while (n < path.size() && ((path[n] >= 'a' && path[n] <= 'z') || (path[n] >= 'A' && path[n] <= 'Z') ||
                             (path[n] >= '0' && path[n] <= '9') || path[n] == '_')) {
    ++n;
  }
  return n >= 2 && n + 1 < path.size() && path[n] == ':' && path[n + 1] == '/' ? n : 0;
}

// "sdmc:/x" as "/x"; everything else as it is.
constexpr std::string_view WithoutCard(std::string_view path) {
  return DeviceNameLength(path) == 4 && path.starts_with("sdmc") ? path.substr(5) : path;
}

// The path a settings file means: whole as given, or below `folder`. `devices`: the host is the Switch.
inline std::filesystem::path PathFrom(const std::filesystem::path& folder, const std::filesystem::path& path,
#if defined(__SWITCH__)
                                      bool devices = true
#else
                                      bool devices = false
#endif
) {
  if (devices) {
    const std::string text = path.string();
    if (DeviceNameLength(text)) {
      return std::filesystem::path(WithoutCard(text));
    }
  }
  return path.is_relative() ? folder / path : path;
}

// std::filesystem::absolute, which puts the current folder before a device's path too; `path` as it is when it fails.
inline std::filesystem::path WholePath(const std::filesystem::path& path) {
#if defined(__SWITCH__)
  if (DeviceNameLength(path.native())) {
    return PathFrom({}, path);
  }
#endif
  std::error_code ec;
  std::filesystem::path whole = std::filesystem::absolute(path, ec);
  return ec ? path : whole;
}

}  // namespace rex::filesystem

// Port 1019 (sims3-nx, Zumoly; nfsmw-nx, 2026-12-26): how many bytes a profile setting may hold. A setting's id says it: bits
// 16 to 27 are the bytes the console reserves for it, bits 28 to 31 its type (XPROFILE_TITLE_SPECIFIC1 0x63E83FFF: type 6,
// binary, 0x3E8 = 1,000 bytes). Pure rules: tools/tests/profile_setting_rule_test.cpp.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rex::system::xam {

constexpr uint32_t kProfileTypeString = 4;
constexpr uint32_t kProfileTypeBinary = 6;

constexpr uint32_t ProfileSettingType(uint32_t setting_id) { return setting_id >> 28; }

// The bytes the id reserves outside the record itself, as XamUserReadProfileSettings counts them for its caller's buffer:
// binary data and strings only. 0: the id reserves none (or names no size).
constexpr uint32_t ProfileSettingReserved(uint32_t setting_id) {
  const uint32_t type = ProfileSettingType(setting_id);
  return type == kProfileTypeBinary || type == kProfileTypeString ? (setting_id >> 16) & 0xFFF : 0;
}

// What is kept of `size` bytes written to the setting. An id that reserves nothing leaves the size as it is, so a setting is
// never emptied by this.
constexpr size_t CutToReserved(uint32_t setting_id, size_t size) {
  const size_t reserved = ProfileSettingReserved(setting_id);
  return reserved && size > reserved ? reserved : size;
}

// What is handed out of `size` stored bytes when `room` are left for this setting in the caller's buffer.
constexpr size_t CutForRead(uint32_t setting_id, size_t size, size_t room) {
  return std::min(CutToReserved(setting_id, size), room);
}

// Characters (without the closing zero) of a string of `length` that fit in `bytes` bytes with its zero.
constexpr size_t CutString(size_t length, size_t bytes) { return bytes < 2 ? 0 : std::min(length, bytes / 2 - 1); }

// A setting's file: ftell's answer is used only when it is a size a setting can have (a failed ftell gives -1, which became
// 4 GB). Far above the largest id size (4,095), for files an older build wrote with pokersmash_profile_binary_limit off.
constexpr bool ProfileFileSizeOk(long size) { return size >= 0 && size <= 64 * 1024; }

}  // namespace rex::system::xam

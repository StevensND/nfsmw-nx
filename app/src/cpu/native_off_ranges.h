// Port 982 (rr6-nx's sync, 2026-12-19): banjo_cpu_native_off_ranges, the machine copies switched off by address range
// with one key. A Ryujinx test that turned ~1,700 copies off by their own keys (banjo_cpu_native_sub_XXXXXXXX = false, one
// line each in the Switch's config.toml) made Ridge Racer 6 crawl below 1 frame a second; one line of ranges does not.
// The list: comma-separated items, each "LO-HI" (both ends included) or one address, hexadecimal, an optional "0x" or
// "sub_" before each number; spaces allowed; an item that does not read is skipped (and counted). Header only, so
// tools/tests/native_off_ranges_test.cpp checks it on the host.
#pragma once

#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace banjo::hot {

struct OffRanges {
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  uint32_t skipped = 0;  // items that did not read
};

namespace off_ranges_detail {
inline std::string_view Trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
  return s;
}
inline bool ReadHex(std::string_view s, uint32_t& out) {
  s = Trim(s);
  if (s.size() >= 4 && (s.substr(0, 4) == "sub_" || s.substr(0, 4) == "SUB_")) s.remove_prefix(4);
  if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s.remove_prefix(2);
  if (s.empty() || s.size() > 8) return false;
  uint32_t v = 0;
  for (char c : s) {
    uint32_t d;
    if (c >= '0' && c <= '9') d = uint32_t(c - '0');
    else if (c >= 'a' && c <= 'f') d = uint32_t(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') d = uint32_t(c - 'A' + 10);
    else return false;
    v = (v << 4) | d;
  }
  out = v;
  return true;
}
}  // namespace off_ranges_detail

inline OffRanges ParseOffRanges(std::string_view text) {
  using namespace off_ranges_detail;
  OffRanges out;
  size_t at = 0;
  while (at <= text.size()) {
    size_t comma = text.find(',', at);
    if (comma == std::string_view::npos) comma = text.size();
    const std::string_view item = Trim(text.substr(at, comma - at));
    at = comma + 1;
    if (item.empty()) continue;
    const size_t dash = item.find('-');
    uint32_t lo = 0, hi = 0;
    bool ok;
    if (dash == std::string_view::npos) {
      ok = ReadHex(item, lo);
      hi = lo;
    } else {
      ok = ReadHex(item.substr(0, dash), lo) && ReadHex(item.substr(dash + 1), hi) && lo <= hi;
    }
    if (ok) out.ranges.emplace_back(lo, hi);
    else ++out.skipped;
  }
  return out;
}

inline bool InOffRanges(const OffRanges& r, uint32_t address) {
  for (const auto& [lo, hi] : r.ranges)
    if (address >= lo && address <= hi) return true;
  return false;
}

}  // namespace banjo::hot

// Port 2055 (brazuca-nx, xsaja, 2026-12-28): which resolves the emulated GPU's readback_resolve copies back to the CPU. Pure:
// tools/tests/readback_filter_test.cpp.
#pragma once

#include <charconv>
#include <cstdint>
#include <string_view>

namespace rex::graphics {

// 'filter' is readback_resolve_filter: pieces "format:length" between commas, the format as FormatInfo names it or *, the length in bytes,
// decimal or 0x hexadecimal, or * or left out for any. Nothing listed: every resolve. A length that is no number matches none.
inline bool ReadbackFilterAllows(std::string_view filter, std::string_view format, uint32_t length) {
  const auto trim = [](std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
  };
  bool listed = false;
  while (!filter.empty()) {
    const size_t comma = filter.find(',');
    const std::string_view piece = trim(filter.substr(0, comma));
    filter = comma == std::string_view::npos ? std::string_view{} : filter.substr(comma + 1);
    if (piece.empty()) continue;
    listed = true;
    const size_t colon = piece.find(':');
    const std::string_view name = trim(piece.substr(0, colon));
    std::string_view bytes = colon == std::string_view::npos ? std::string_view("*") : trim(piece.substr(colon + 1));
    if (name != "*" && name != format) continue;
    if (bytes.empty() || bytes == "*") return true;
    const bool hex = bytes.starts_with("0x") || bytes.starts_with("0X");
    if (hex) bytes.remove_prefix(2);
    uint32_t want = 0;
    const auto [end, error] = std::from_chars(bytes.data(), bytes.data() + bytes.size(), want, hex ? 16 : 10);
    if (error == std::errc() && end == bytes.data() + bytes.size() && want == length) return true;
  }
  return !listed;
}

}  // namespace rex::graphics

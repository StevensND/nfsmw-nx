// Port 2049 (brazuca-nx, xsaja, 2026-12-28): the return addresses of bad_call_skip_sites (function_dispatcher.cpp). Pure:
// tools/tests/bad_call_sites_test.cpp.
#pragma once

#include <charconv>
#include <cstdint>
#include <string_view>
#include <vector>

namespace rex::system {

// "838D2B40, 0x82000004": hexadecimal words between commas, with blanks or 0x or without. A piece that is no such word, or no instruction's
// address, is left out.
inline std::vector<uint32_t> BadCallSites(std::string_view list) {
  std::vector<uint32_t> sites;
  while (!list.empty()) {
    const size_t comma = list.find(',');
    std::string_view piece = list.substr(0, comma);
    list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
    while (!piece.empty() && (piece.front() == ' ' || piece.front() == '\t')) piece.remove_prefix(1);
    while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\t')) piece.remove_suffix(1);
    if (piece.starts_with("0x") || piece.starts_with("0X")) piece.remove_prefix(2);
    uint32_t site = 0;
    const auto [end, error] = std::from_chars(piece.data(), piece.data() + piece.size(), site, 16);
    if (error == std::errc() && end == piece.data() + piece.size() && site && !(site & 3)) sites.push_back(site);
  }
  return sites;
}

// Whether the call is one to pass over: its target is in the first 64 KB, where no code can be (a function pointer read from a null
// object), and it returns to a listed address.
inline bool SkipBadCall(const std::vector<uint32_t>& sites, uint32_t target, uint32_t back) {
  if (target >= 0x10000u) return false;
  for (const uint32_t site : sites)
    if (site == back) return true;
  return false;
}

}  // namespace rex::system

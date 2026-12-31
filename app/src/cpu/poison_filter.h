// Port 1272 (MPayne3-nx, maafeu, 2026-12-26): banjo_hot_poison_regs and banjo_hot_poison_hooks, which registers and which
// copies a poison run (banjo_hot_poison_dead) fills with garbage: a wrong liveness is found by halving, without another
// build. Header only: tools/tests/poison_filter_test.cpp.
#pragma once

#include <cstdint>
#include <string_view>

namespace banjo::hot {

struct PoisonRegs {
  uint32_t gpr = 0, fpr = 0;
  uint64_t vr[2] = {};
  uint8_t cr = 0;
  bool ctr = false, xer = false;
  uint32_t skipped = 0;  // items that did not read
};

namespace poison_detail {
inline std::string_view Trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
  return s;
}
inline bool ReadNumber(std::string_view s, uint32_t& out) {
  s = Trim(s);
  if (s.empty() || s.size() > 7) return false;
  out = 0;
  for (char c : s) {
    if (c < '0' || c > '9') return false;
    out = out * 10 + uint32_t(c - '0');
  }
  return true;
}
// "NAME<n>" with that prefix.
inline bool ReadRegister(std::string_view s, std::string_view prefix, uint32_t count, uint32_t& out) {
  s = Trim(s);
  return s.size() > prefix.size() && s.substr(0, prefix.size()) == prefix && ReadNumber(s.substr(prefix.size()), out) &&
         out < count;
}
}  // namespace poison_detail

// "f0-f13,v32-v63,r11,cr6,ctr,xer". An item that does not read is skipped and counted. No item at all: everything.
inline PoisonRegs ParsePoisonRegs(std::string_view text) {
  using namespace poison_detail;
  PoisonRegs out;
  if (Trim(text).empty()) {
    out.gpr = out.fpr = 0xFFFFFFFFu;
    out.vr[0] = out.vr[1] = ~uint64_t(0);
    out.cr = 0xFF;
    out.ctr = out.xer = true;
    return out;
  }
  for (size_t at = 0; at <= text.size();) {
    size_t end = text.find(',', at);
    if (end == std::string_view::npos) end = text.size();
    const std::string_view item = Trim(text.substr(at, end - at));
    at = end + 1;
    if (item.empty()) continue;
    if (item == "ctr") { out.ctr = true; continue; }
    if (item == "xer") { out.xer = true; continue; }
    const size_t dash = item.find('-');
    const std::string_view first = item.substr(0, dash), last = dash == std::string_view::npos ? first : item.substr(dash + 1);
    bool read = false;
    for (const std::string_view kind : {std::string_view("cr"), std::string_view("r"), std::string_view("f"), std::string_view("v")}) {
      const uint32_t count = kind == "cr" ? 8 : kind == "v" ? 128 : 32;
      uint32_t a = 0, b = 0;
      if (!ReadRegister(first, kind, count, a) || !ReadRegister(last, kind, count, b) || b < a) continue;
      for (uint32_t i = a; i <= b; ++i) {
        if (kind == "cr") out.cr |= uint8_t(1u << i);
        else if (kind == "r") out.gpr |= 1u << i;
        else if (kind == "f") out.fpr |= 1u << i;
        else out.vr[i >> 6] |= uint64_t(1) << (i & 63);
      }
      read = true;
      break;
    }
    if (!read) ++out.skipped;
  }
  return out;
}

// "0-1113" or "17": places in the hook list, both ends included. False: every copy (an empty text, or one that does not
// read: *bad then).
inline bool ParsePoisonHooks(std::string_view text, uint32_t* first, uint32_t* last, bool* bad) {
  using namespace poison_detail;
  text = Trim(text);
  *bad = false;
  if (text.empty()) return false;
  const size_t dash = text.find('-');
  if (ReadNumber(text.substr(0, dash), *first) &&
      ReadNumber(dash == std::string_view::npos ? text : text.substr(dash + 1), *last) && *first <= *last)
    return true;
  *bad = true;
  return false;
}

}  // namespace banjo::hot

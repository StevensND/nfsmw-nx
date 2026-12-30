// Port 1018 (sims3-nx, Zumoly, 2026-12-26): which program the system is asked to start when a title relaunches itself
// (sdk/src/ui/switch_restart.cpp). Pure rules, no Switch header: tools/tests/relaunch_rule_test.cpp.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace rex::kernel::xam {

// "sdmc:/switch/a.nro" and "/switch/a.nro" are one file: the device in front is left out.
constexpr std::string_view PathWithoutDevice(std::string_view path) {
  const size_t colon = path.find(':');
  return colon == std::string_view::npos ? path : path.substr(colon + 1);
}

// The same file on the card (its names ignore case); an empty path is no file. A forwarder's path ends at a line break.
constexpr bool IsSameNro(std::string_view a, std::string_view b) {
  const auto trim = [](std::string_view s) {
    const size_t end = s.find_first_of("\r\n");
    return PathWithoutDevice(end == std::string_view::npos ? s : s.substr(0, end));
  };
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
  a = trim(a);
  b = trim(b);
  if (a.empty() || a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (lower(a[i]) != lower(b[i])) return false;
  }
  return true;
}

// forwarder_id.txt beside the NRO; empty when the NRO's folder is not known.
inline std::string ForwarderIdFile(std::string_view nro) {
  const size_t slash = nro.rfind('/');
  if (slash == std::string_view::npos) return "";
  return std::string(nro.find(':') == std::string_view::npos ? "sdmc:" : "") + std::string(nro.substr(0, slash + 1)) +
         "forwarder_id.txt";
}

struct RelaunchTarget {
  uint64_t id = 0;   // 0: nobody to ask for, the homebrew loader does it as before
  bool own = false;  // the program that runs now
};

// `starts_this_nro`: the running program's own RomFS names this NRO (a forwarder made for it). `saved`: the forwarder this
// NRO was last started from. A launcher's forwarder (05...) comes back to its own menu. A retail title the homebrew menu
// took over (01...) is never asked for: the system would start the game, not this program.
constexpr RelaunchTarget PickRelaunchTarget(uint64_t running, bool starts_this_nro, uint64_t saved) {
  const auto homebrew = [](uint64_t id) { return id != 0 && (id >> 56) != 0x01; };
  if (starts_this_nro && running != 0) return {running, true};
  if (homebrew(saved) && saved != running) return {saved, false};
  if ((running >> 56) == 0x05) return {running, true};
  return {};
}

}  // namespace rex::kernel::xam

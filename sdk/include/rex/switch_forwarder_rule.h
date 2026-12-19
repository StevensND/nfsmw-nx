// Port 805 (tekken6-nx 24031519, 2026-11-27): banjo_forwarder_program_id = "auto". The program ids a forwarder can have are
// the ones outside the 01xx... range of the system's modules and the retail titles (a homebrew forwarder's id is 05..., or
// whatever its maker chose); under title takeover the process has the game's own id (01...) and nothing is written.
#pragma once

#include <cstdint>
#include <string_view>

namespace rex::switchrt {

constexpr bool IsAutomaticForwarderId(uint64_t program_id) {
  return program_id != 0 && (program_id >> 56) != 0x01;
}

constexpr bool IsAutoSetting(std::string_view setting) { return setting == "auto"; }

// The id whose main.npdm is to be written: for "auto" the running process's id when it can be a forwarder, else 0 (never
// the running id of a retail title, and never 0 itself, which would name /atmosphere/contents/0000000000000000).
constexpr uint64_t AutomaticForwarderTarget(uint64_t running_program_id) {
  return IsAutomaticForwarderId(running_program_id) ? running_program_id : 0;
}

}  // namespace rex::switchrt

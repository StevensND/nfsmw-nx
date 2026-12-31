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

// Port 2075 (tf2rotf-nx, mzy1996, 2026-12-28): the program as an installed title (its main is the title's NSO; no loader and no
// forwarder). An emulator starts an NRO without a loader too, with no title's id: that is none.
constexpr bool IsInstalledTitle(bool nso, uint64_t program_id) { return nso && program_id != 0; }

// The heap taken when no loader gives one: what is free but 2 MB, in 2 MB blocks, never less than `least`. An installed title
// leaves what hbloader leaves an NRO: 96 MB for the console's recording of the last 30 seconds (its NACP may ask for it), and
// 64 MB for page tables, the GPU driver's queues and the file service, which come out of the same memory. If that would go
// below `least`, less is left.
constexpr uint64_t HeapWithoutLoader(uint64_t total, uint64_t used, uint64_t least, bool installed) {
  constexpr uint64_t kBlock = 0x200000;
  const uint64_t leave = kBlock + (installed ? 0x6000000 + 0x4000000 : 0);
  const uint64_t free = total > used ? total - used : 0;
  const uint64_t size = free > leave ? (free - leave) & ~(kBlock - 1) : 0;
  return size > least ? size : least;
}

}  // namespace rex::switchrt

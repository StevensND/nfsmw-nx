// Port 1472 (host code round, 2026-12-27): which guest player each controller is: InputSystem::Enumerate's rule, taken out of it as it was so
// that a host test can hold it against the form before the port (tools/tests/device_places_test.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <rex/input/device.h>

namespace rex::input {

class InputDriver;

// Synthetic devices are parked past every physical ordinal so they cannot push
// a real pad off guest user 0. SlotAssignment routes them by their synthetic
// flag and never reads this value.
inline constexpr uint32_t kSyntheticOrdinal = UINT32_MAX;

// A device as the drivers list it now.
struct SeenDevice {
  DeviceInfo info;
  InputDriver* owner = nullptr;
  bool fresh = false;   // needs an ordinal
  bool placed = false;  // by its player number
};

// Gives every device of `seen` its ordinal; `before`: the devices of the last look. True when a device came or its player changed, or when
// the number of devices did (one that went is for the caller to look for).
inline bool PlaceDevices(std::vector<SeenDevice>& seen, const std::vector<DeviceInfo>& before) {
  const size_t count = seen.size();
  auto known = [&before](DeviceId id) -> const DeviceInfo* {
    for (const DeviceInfo& d : before) {
      if (d.id == id) return &d;
    }
    return nullptr;
  };

  // Carry forward ordinals already handed out, so a device keeps its guest user
  // when another pad is unplugged.
  bool changed = count != before.size();
  for (SeenDevice& s : seen) {
    if (const DeviceInfo* existing = known(s.info.id)) {
      s.info.ordinal = existing->ordinal;
      continue;
    }
    s.fresh = true;
    changed = true;
  }

  // ilomilo-nx (2026-11-25, the user's console: in ilomilo's multiplayer player 1's controller was "not signed in"
  // and could not join, player 2's controller could start it): a device with a player number of its own (the Switch's,
  // the number its lights show) is that player whenever it connected, not the next free one. By connection order a
  // controller that connected or woke after another one was a later player than its number says, and only player 1
  // (guest user 0) has the profile. Contested (the handheld and No1 are both player 1): the one that holds it keeps it,
  // else the first listed. With nobody on player 1, the lowest-numbered device is player 1 (a lone No2 still plays as
  // the profile). Any other device that holds a number one of these now takes is given the lowest free one below.
  // renut-ultimate (port 290's hardening): only the numbers of the four guest users are placed. Ordinal N feeds guest
  // user N for N < 4 only (device_assignment.h), so a controller the Switch numbers No5-No8 is placed as before (the
  // lowest free ordinal), not at an ordinal no user reads while players 2-4 are free.
  {
    constexpr uint32_t kPlacedPlayers = 4;  // XUSER_MAX_COUNT
    bool any_number = false;
    for (size_t i = 0; i < count; i++) {
      const uint32_t want = seen[i].info.player_number;
      if (seen[i].info.synthetic || want == DeviceInfo::kNoPlayerNumber || want >= kPlacedPlayers) continue;
      any_number = true;
      bool loses = false;
      for (size_t j = 0; j < count && !loses; j++) {
        if (j == i || seen[j].info.synthetic || seen[j].info.player_number != want) continue;
        const bool i_holds = !seen[i].fresh && seen[i].info.ordinal == want;
        const bool j_holds = !seen[j].fresh && seen[j].info.ordinal == want;
        loses = j_holds || (!i_holds && j < i);
      }
      if (loses) continue;
      seen[i].info.ordinal = want;
      seen[i].fresh = false;
      seen[i].placed = true;
    }
    if (any_number) {
      SeenDevice* first = nullptr;
      bool one_taken = false;
      for (SeenDevice& s : seen) {
        if (!s.placed) continue;
        one_taken = one_taken || s.info.ordinal == 0;
        if (!first || s.info.player_number < first->info.player_number) first = &s;
      }
      if (!one_taken && first) first->info.ordinal = 0;
      for (SeenDevice& s : seen) {
        if (s.placed || s.fresh || s.info.synthetic) continue;
        for (const SeenDevice& other : seen) {
          if (other.placed && other.info.ordinal == s.info.ordinal) {
            s.fresh = true;  // given the lowest free ordinal below
            break;
          }
        }
      }
    }
  }

  // Runs after the carry-forward pass so a new device cannot take an ordinal a
  // live one is still holding. Lowest free rather than a growing counter,
  // because a reconnected pad arrives as a new device and would otherwise walk
  // off the end of the guest users.
  for (SeenDevice& s : seen) {
    if (!s.fresh) {
      continue;
    }
    // Only physical devices consume an ordinal, so the first pad to connect is
    // guest user 0 however many synthetic devices enumerated ahead of it.
    if (s.info.synthetic) {
      s.info.ordinal = kSyntheticOrdinal;
      s.fresh = false;
      continue;
    }
    auto taken = [&](uint32_t candidate) {
      for (const SeenDevice& other : seen) {
        if (!other.fresh && !other.info.synthetic && other.info.ordinal == candidate) {
          return true;
        }
      }
      return false;
    };
    uint32_t ordinal = 0;
    while (taken(ordinal)) {
      ordinal++;
    }
    s.info.ordinal = ordinal;
    s.fresh = false;
  }

  // ilomilo-nx: a device whose player changed (the player numbers above) is a change too; compared at the end, so a
  // device that only passes through another number on the way is not.
  for (const SeenDevice& s : seen) {
    const DeviceInfo* const existing = known(s.info.id);
    if (existing && existing->ordinal != s.info.ordinal) changed = true;
  }

  return changed;
}

// The devices by ordinal: calls take(device) for each of them once. Stable: synthetic devices share one ordinal, and their relative order
// decides which answers GetCapabilities when no pad is attached. (A handful of devices, in order already but for the enumeration that finds
// a new one: each step takes the first of the lowest that are left. std::stable_sort was 6 KB for it.) Empties the owners.
template <typename Take>
void TakeByOrdinal(std::vector<SeenDevice>& seen, Take&& take) {
  for (size_t taken = 0; taken < seen.size(); taken++) {
    SeenDevice* lowest = nullptr;
    for (SeenDevice& s : seen) {
      if (s.owner && (!lowest || s.info.ordinal < lowest->info.ordinal)) lowest = &s;
    }
    take(*lowest);
    lowest->owner = nullptr;
  }
}

}  // namespace rex::input

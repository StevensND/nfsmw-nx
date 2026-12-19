/**
 * @file        rex/input/switch/switch_pairing_plan.h
 * @brief       Pure mode-detection and Switch controller applet planning helpers
 *
 * Port 694 (Street12-NX v0.91.0, github.com/JohnJames29/Street12-NX, GPL-3.0; its sdk/include/rex/input/switch/
 * switch_pairing_plan.h, itself a copy of WOTW-NX's rules): header only, no libnx, so tools/tests/
 * switch_pairing_plan_test.cpp can check it on the PC. Used by the Switch input driver under `input_switch_pairing_plan`.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace rex::input::nx {

enum class ConsoleMode : uint8_t {
  kHandheld = 0,
  kTabletop = 1,
  kDocked = 2,
};

struct PairingPlan {
  int min_players = 1;
  int max_players = 4;
  bool single_mode = false;
};

constexpr const char* ConsoleModeName(ConsoleMode mode) {
  switch (mode) {
    case ConsoleMode::kHandheld:
      return "handheld";
    case ConsoleMode::kTabletop:
      return "tabletop";
    case ConsoleMode::kDocked:
      return "docked";
  }
  return "unknown";
}

// Distinguishes docked, handheld (undocked with attached Joy-Cons), and tabletop (undocked without the attached
// handheld rails).
constexpr ConsoleMode DetectConsoleMode(bool docked, bool handheld_connected, bool handheld_style) {
  if (docked) {
    return ConsoleMode::kDocked;
  }
  if (handheld_connected && handheld_style) {
    return ConsoleMode::kHandheld;
  }
  return ConsoleMode::kTabletop;
}

// The controller applet's parameters per console mode. enable_single_mode admits the handheld npad when the player is
// alone (human_count <= 1) and overrides the count limits; a multiplayer setup clears it and uses min 0, max the
// wireless slots left, so player 1 (the handheld) is kept. Counts outside 1-4 are clamped (port 694's hardening).
constexpr PairingPlan PlanControllerSupport(ConsoleMode mode, int playable_slots, int human_count) {
  const int cap = std::clamp(playable_slots, 1, 4);
  if (mode == ConsoleMode::kHandheld && human_count <= 1) {
    return PairingPlan{1, 1, true};
  }
  if (mode == ConsoleMode::kHandheld) {
    return PairingPlan{0, std::clamp(cap - 1, 1, 3), false};
  }
  return PairingPlan{1, cap, false};
}

// Maps a physical driver slot (0 the handheld, 1..4 the wireless npads No1..No4) to the guest player number, and
// UINT32_MAX for a slot the mode leaves out (no wireless No4 beside the handheld; no handheld when docked or on a
// table), so the handheld's and the wireless numbers never collide.
constexpr uint32_t AssignPlayerNumber(ConsoleMode mode, size_t slot_index) {
  if (mode == ConsoleMode::kHandheld) {
    if (slot_index == 0) {
      return 0u;
    }
    if (slot_index <= 3) {
      return static_cast<uint32_t>(slot_index);
    }
    return UINT32_MAX;
  }
  if (slot_index >= 1 && slot_index <= 4) {
    return static_cast<uint32_t>(slot_index - 1);
  }
  return UINT32_MAX;
}

}  // namespace rex::input::nx

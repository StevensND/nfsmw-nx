/**
 * @file    gpu/render/mode_pick_rule.h
 * @brief   Port 540 (pgr3-nx, its 2026-12-03 hand-off; hardened): MSAA and SMAA per console mode. Which keys rule
 *          (the per-mode pair or the single key a config may set alone) and which value the console's mode picks,
 *          apart from banjo_renut_tuning.cpp so tools/tests/mode_pick_rule_test.cpp can check them.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

// Whether the per-mode keys rule: unless a config set the single key (msaa_level, banjo_renut_smaa) and neither
// per-mode key, whose file then means "both modes". Decided once from where each key's value came from (not from the
// values: the game menu changes those at run time and writes the per-mode keys, which must not flip the decision).
constexpr bool SplitModeKeys(bool single_set, bool handheld_set, bool docked_set) {
  return !single_set || handheld_set || docked_set;
}

// The value taken: the single key's with the split off, else the console's mode's.
template <class T>
constexpr T PickByMode(bool split, bool docked, T single, T handheld, T docked_value) {
  return !split ? single : docked ? docked_value : handheld;
}

// A sample count as the renderer takes it: 8 or more is 8 (port 1974: more than any game's own), 4 to 7 is 4 (the game's own), 2 or 3
// is 2, anything else (0, negative) 1.
constexpr uint32_t MsaaSamples(int32_t level) {
  return level >= 8 ? 8u : level >= 4 ? 4u : level >= 2 ? 2u : 1u;
}

}  // namespace renut::gpu

// Port 1247 (nfsmw-nx, StevensND; the menu's rows by RandomTask-1; 2026-12-26): one stick's response, each stick with its own.
// A game ignores the first part of a stick's travel (its own dead zone, 20 to 25 % in many), and a worn stick rests off its centre or
// no longer reaches its edge. Four numbers, all of them "as the game has it" at their defaults:
//   dead zone        the part of the travel around the centre that gives 0 (a stick that drifts)
//   anti dead zone   what the game sees right past it (set near the game's own dead zone, the first small push already counts)
//   outer dead zone  the part at the edge that already gives everything (a stick that no longer gets there)
//   curve            1 even, above finer near the centre, below quicker there
// Each axis on its own, as the peer has it: a game that steers with X keeps all of X while the stick is also a little up or down.
// (input_stick_deadzone, port 195, is the round one, for both sticks; it comes first.)
// Header only: tools/tests/stick_response_test.cpp checks it on the host.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rex::input {

struct StickResponse {
  double dead_zone = 0.0;        // 0 to 0.5 of the travel
  double anti_dead_zone = 0.0;   // 0 to 0.9 of the output
  double outer_dead_zone = 0.0;  // 0 to 0.5 of the travel
  double curve = 1.0;            // 0.2 to 4

  bool IsIdentity() const {
    return !(dead_zone > 0.0) && !(anti_dead_zone > 0.0) && !(outer_dead_zone > 0.0) && curve == 1.0;
  }
};

// A config file's own numbers held to what makes sense (a NaN or a curve of 0 would give a dead or a full stick).
inline StickResponse Sane(StickResponse r) {
  const auto held = [](double v, double low, double high, double otherwise) {
    return std::isfinite(v) ? std::clamp(v, low, high) : otherwise;
  };
  r.dead_zone = held(r.dead_zone, 0.0, 0.5, 0.0);
  r.anti_dead_zone = held(r.anti_dead_zone, 0.0, 0.9, 0.0);
  r.outer_dead_zone = held(r.outer_dead_zone, 0.0, 0.5, 0.0);
  r.curve = held(r.curve, 0.2, 4.0, 1.0);
  return r;
}

// One axis, -32768 to 32767 (more is taken as the edge). Untouched when the response is the identity.
inline int32_t ShapeStickAxis(int32_t value, const StickResponse& r) {
  if (r.IsIdentity()) return value;
  const double pushed = std::min(std::abs(double(value)) / 32767.0, 1.0);
  if (pushed <= r.dead_zone) return 0;
  const double span = std::max(1.0 - r.dead_zone - r.outer_dead_zone, 0.01);
  const double travel = std::pow(std::min((pushed - r.dead_zone) / span, 1.0), r.curve);
  const double out = std::min(r.anti_dead_zone + (1.0 - r.anti_dead_zone) * travel, 1.0);
  const int32_t shaped = int32_t(std::lround(out * 32767.0));
  return value < 0 ? -shaped : shaped;
}

}  // namespace rex::input

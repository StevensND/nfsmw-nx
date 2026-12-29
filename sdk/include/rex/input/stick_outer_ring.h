// Port 1026 (Street12-NX, JohnJames29, 2026-12-26): a stick's outer ring, nothing by default. A Joy-Con's or Pro Controller's stick
// stops at 85 to 90 % of full on the diagonals or all round; the ring named is full tilt, the direction unchanged. (Each stick's
// dead zones and curve: stick_response_rule.h, port 1247.) Test: tools/tests/stick_outer_ring_test.cpp.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rex::input {

inline constexpr int32_t kStickFull = 32767;

// `percent` of full tilt is full tilt; 100 (or out of 1 to 99): nothing changes.
inline void ApplyOuterRing(int32_t& x, int32_t& y, int32_t percent) {
  if (percent <= 0 || percent >= 100 || (x == 0 && y == 0)) return;
  const double length = std::sqrt(double(x) * x + double(y) * y);
  const double factor = std::min(100.0 / percent, std::max(1.0, kStickFull / length));  // never past full, never shorter
  x = int32_t(std::clamp<double>(std::round(x * factor), -kStickFull, kStickFull));
  y = int32_t(std::clamp<double>(std::round(y * factor), -kStickFull, kStickFull));
}

}  // namespace rex::input

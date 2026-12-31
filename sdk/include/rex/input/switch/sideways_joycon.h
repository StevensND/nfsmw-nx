/**
 * @file    rex/input/switch/sideways_joycon.h
 * @brief   The buttons of a single Joy-Con held sideways (input_joycon_sideways), as a two-handed controller names the same places. No
 *          libnx here: tools/tests/sideways_joycon_test.cpp checks it on the PC, the driver checks the bits against libnx's.
 *
 * Held sideways the rail is on top: SL at the left hand, SR at the right one, on both Joy-Cons. The right face button is A, the bottom one
 * B, the top one X, the left one Y; minus or plus is Start; the stick's click is LSTICK (the table of devkitPro's SDL). SL and SR keep
 * their own names too, for the player's map (input_p1_* ... input_p4_*).
 *
 * Port 1312 (PES18-NX, JohnJames29, 2026-12-22), two things:
 *  - 'shoulders' (input_joycon_sideways_shoulders): SL and SR are L and R, the Joy-Con's own L or R is ZL and its ZL or ZR is ZR. Without it
 *    SL and SR are ZL and ZR, the two buttons on the end do nothing and the player has no LB and no RB at all.
 *  - SidewaysForMap: a map that names SL or SR has that button to itself; before, "input_p2_lb = SL" pressed LB and LT together.
 */
#pragma once

#include <cstdint>

namespace rex::input::switchpad {

constexpr uint64_t kPadA = 1ull << 0, kPadB = 1ull << 1, kPadX = 1ull << 2, kPadY = 1ull << 3;
constexpr uint64_t kPadStickL = 1ull << 4, kPadStickR = 1ull << 5;
constexpr uint64_t kPadL = 1ull << 6, kPadR = 1ull << 7, kPadZL = 1ull << 8, kPadZR = 1ull << 9;
constexpr uint64_t kPadPlus = 1ull << 10, kPadMinus = 1ull << 11;
constexpr uint64_t kPadLeft = 1ull << 12, kPadUp = 1ull << 13, kPadRight = 1ull << 14, kPadDown = 1ull << 15;
constexpr uint64_t kPadLeftSL = 1ull << 24, kPadLeftSR = 1ull << 25;    // on the left Joy-Con's rail
constexpr uint64_t kPadRightSL = 1ull << 26, kPadRightSR = 1ull << 27;  // on the right Joy-Con's rail
constexpr uint64_t kPadAnySL = kPadLeftSL | kPadRightSL, kPadAnySR = kPadLeftSR | kPadRightSR;
constexpr uint64_t kPadShoulders = kPadL | kPadR | kPadZL | kPadZR;

constexpr uint64_t SidewaysLeftJoyCon(uint64_t p, bool shoulders) {
  uint64_t v = 0;
  if (p & kPadDown) v |= kPadA;
  if (p & kPadLeft) v |= kPadB;
  if (p & kPadRight) v |= kPadX;
  if (p & kPadUp) v |= kPadY;
  if (p & kPadLeftSL) v |= (shoulders ? kPadL : kPadZL) | kPadLeftSL;
  if (p & kPadLeftSR) v |= (shoulders ? kPadR : kPadZR) | kPadLeftSR;
  if (shoulders && (p & kPadL)) v |= kPadZL;
  if (shoulders && (p & kPadZL)) v |= kPadZR;
  if (p & kPadMinus) v |= kPadPlus;
  if (p & kPadStickL) v |= kPadStickL;
  return v;
}

constexpr uint64_t SidewaysRightJoyCon(uint64_t p, bool shoulders) {
  uint64_t v = 0;
  if (p & kPadX) v |= kPadA;
  if (p & kPadA) v |= kPadB;
  if (p & kPadY) v |= kPadX;
  if (p & kPadB) v |= kPadY;
  if (p & kPadRightSL) v |= (shoulders ? kPadL : kPadZL) | kPadRightSL;
  if (p & kPadRightSR) v |= (shoulders ? kPadR : kPadZR) | kPadRightSR;
  if (shoulders && (p & kPadR)) v |= kPadZL;
  if (shoulders && (p & kPadZR)) v |= kPadZR;
  if (p & kPadPlus) v |= kPadPlus;
  if (p & kPadStickR) v |= kPadStickL;
  return v;
}

// What the map sees of 'held' (one of the two above). 'named': every button the player's own entries name. The rail button that stands for
// L, R, ZL or ZR is only itself once an entry names it (nothing else on a sideways Joy-Con gives that place).
constexpr uint64_t SidewaysForMap(uint64_t held, uint64_t named, bool shoulders) {
  if ((held & kPadAnySL) && (named & kPadAnySL)) held &= ~(shoulders ? kPadL : kPadZL);
  if ((held & kPadAnySR) && (named & kPadAnySR)) held &= ~(shoulders ? kPadR : kPadZR);
  return held;
}

}  // namespace rex::input::switchpad

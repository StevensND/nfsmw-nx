// Port 1570 (2026-12-27): the strength the game menu sets
// (input_rumble_intensity) and the short buzz that lets the player feel it. Test: tools/tests/rumble_menu_test.cpp (with input_system.cpp).
//
// The menu only says what it wants, from its own thread and without a lock: it is open; the strength was changed now. The game's
// controller calls do the rest, in the look for new controllers they take every 50 ms (InputSystem::Enumerate), so a controller read costs
// nothing more. The menu's thread must not call a driver itself: the Switch's reads the pad first, and a menu's buttons found there are
// pressed at once on that thread, with the driver's lock held.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace rex::input {

// The strength in force, in percent: 0 with input_rumble off. Above 100 nothing: a full motor is all a controller takes.
constexpr int32_t RumbleStrength(bool on, int32_t intensity) { return on ? std::clamp(intensity, 0, 100) : 0; }

// The gain of the shaped rumble (input_rumble_shaped), 0 to 1: its own input_rumble_strength times the strength for every driver. After
// its curve: before it (port 1022) a weaker motor value fell under the shaper's gate or was lifted to its floor, so 5 to 20 % felt alike.
constexpr float ShapedGain(int32_t strength, int32_t intensity) {
  return float(std::clamp(strength, 0, 100)) / 100.0f * (float(std::clamp(intensity, 0, 100)) / 100.0f);
}

class RumbleTest {
 public:
  static constexpr uint32_t kNobody = 0xFFFFFFFEu;
  // From the player's press on. A controller call begins the buzz up to 50 ms late and ends it up to 50 ms late: 200 to 300 ms are felt.
  static constexpr int64_t kLastsNs = 250000000;
  static constexpr uint32_t kGraceMs = 100;  // see LeftMs
  // The motors at 100 %: a strong moment of a game, not the hardest one.
  static constexpr uint16_t kHeavy = 0xC000, kLight = 0x8000;

  // ---- The menu's side (any thread) ----
  void SetMenuOpen(bool open) {
    if (!open) asked_ns_.store(0, std::memory_order_release);
    menu_open_.store(open, std::memory_order_release);
  }
  void Ask(int64_t now_ns) {
    menu_open_.store(true, std::memory_order_release);
    asked_ns_.store(now_ns != 0 ? now_ns : 1, std::memory_order_release);
  }

  // ---- The controller calls' side (one at a time: InputSystem's lock) ----
  bool menu_open() const { return menu_open_.load(std::memory_order_acquire); }
  // Is there anything to do? Not while no menu is open and the strength stays as it is.
  bool Due(int32_t strength) const { return menu_open() || user_ != kNobody || strength != strength_; }

  struct Step {
    uint32_t began = kNobody, ended = kNobody;  // the user whose buzz begins or ends with this step
    bool strength_changed = false;
  };
  // user: whose controller the menu is worked with; kNobody: it is gone, and with it what was asked.
  Step Advance(int64_t now_ns, int32_t strength, uint32_t user) {
    Step step;
    step.strength_changed = strength != strength_;
    strength_ = strength;
    const int64_t asked = asked_ns_.load(std::memory_order_acquire);
    if (user == kNobody) dropped_ns_ = asked;
    const int64_t age = now_ns - asked;  // (a little below 0: asked after the caller read the clock)
    const bool on = asked != 0 && asked != dropped_ns_ && menu_open() && strength > 0 && age > -kLastsNs && age < kLastsNs;
    const uint32_t next = on ? user : kNobody;
    if (next != user_) step.began = next, step.ended = user_;
    user_ = next;
    ends_ns_ = asked + kLastsNs;
    return step;
  }
  // Is this user's controller buzzing for the menu? Until then what the game sets is only kept (InputSystem::SetState).
  bool On(uint32_t user) const { return user == user_; }
  bool Running() const { return user_ != kNobody; }
  // For a driver that can end a buzz by itself (InputDriver::TestDeviceVibration): a little after the calls above would, for a game that
  // reads no controller for a while (it loads).
  uint32_t LeftMs(int64_t now_ns) const {
    return uint32_t(std::clamp<int64_t>(ends_ns_ - now_ns, 0, 2 * kLastsNs) / 1000000) + kGraceMs;
  }

 private:
  std::atomic<int64_t> asked_ns_{0};  // steady_clock; 0: nothing asked
  std::atomic<bool> menu_open_{false};
  uint32_t user_ = kNobody;
  int32_t strength_ = -1;  // none seen yet
  int64_t dropped_ns_ = 0;
  int64_t ends_ns_ = 0;
};

}  // namespace rex::input

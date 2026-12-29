#pragma once
/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <cstddef>
#include <functional>
#include <vector>

#include <rex/input/device.h>
#include <rex/input/input.h>
#include <rex/kernel.h>
#include <rex/ui/window.h>

namespace rex::ui {
class Window;
}

namespace rex::input {

class InputSystem;

class InputDriver {
 public:
  virtual ~InputDriver() = default;

  virtual X_STATUS Setup() = 0;

  /// Devices this driver has open, in its own arrival order. InputSystem
  /// assigns the cross-driver ordinal, so leave DeviceInfo::ordinal at zero.
  virtual void EnumerateDevices(std::vector<DeviceInfo>& out) = 0;

  /// Port 1910 (host code round, 2026-12-28): asked before every EnumerateDevices, 20 times a second, nearly always with nothing new.
  /// False: the devices, their names and numbers are those of the last look. True: they are not, or the driver does not say. A driver that
  /// has to look for its devices to answer does so here, and EnumerateDevices, which may follow, lists what was found.
  virtual bool LookForDevices() { return true; }

  virtual X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) = 0;
  virtual X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t flags,
                                         X_INPUT_CAPABILITIES* out_caps) = 0;
  virtual X_RESULT SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) = 0;
  // Port 1570, the game menu's short test of the rumble's strength (rumble_test_rule.h). The same, but felt although a menu has the
  // controllers, and a driver that can stops it by itself after `ms`. SetDeviceVibration with the game's own value follows.
  virtual X_RESULT TestDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration, uint32_t /*ms*/) {
    return SetDeviceVibration(id, vibration);
  }
  // Port 1570: what is held on a device as the last enumeration found it, also while a menu keeps it from the game (GetDeviceState gives
  // zeros then). Neutral where the driver does not say.
  virtual X_INPUT_GAMEPAD DeviceInput(DeviceId /*id*/) { return {}; }
  virtual X_RESULT GetDeviceKeystroke(DeviceId id, uint32_t flags,
                                      X_INPUT_KEYSTROKE* out_keystroke) = 0;

  virtual void OnWindowAvailable(rex::ui::Window* /*window*/) {}
  // sa2-nx: every device after the input system (re)assigned guest players (DeviceInfo::ordinal, 0 = player 1); a
  // driver with per-player settings picks them up here. Called with all drivers' devices.
  virtual void OnDevicesAssigned(const std::vector<DeviceInfo>& /*devices*/) {}

  void set_is_active_callback(std::function<bool()> is_active_callback) {
    is_active_callback_ = is_active_callback;
  }

  // Port 1472 (host code round, 2026-12-27): this driver's devices answer every read with a state of zeros (the NOP driver's). Merged into
  // another device's state that changes nothing (MergeInto), and it never becomes the device in hand (Observe): not asked then.
  bool always_idle() const { return always_idle_; }

 protected:
  explicit InputDriver(rex::ui::Window* window, size_t window_z_order)
      : window_(window), window_z_order_(window_z_order) {}

  rex::ui::Window* window() const { return window_; }
  size_t window_z_order() const { return window_z_order_; }

  void set_always_idle() { always_idle_ = true; }

  bool is_active() const { return !is_active_callback_ || is_active_callback_(); }

 private:
  rex::ui::Window* window_;
  size_t window_z_order_;
  std::function<bool()> is_active_callback_ = nullptr;
  bool always_idle_ = false;
};

}  // namespace rex::input

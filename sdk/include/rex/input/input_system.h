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

#include <array>  // port 1022
#include <atomic>
#include <chrono>  // port 1570
#include <functional>  // port 631
#include <memory>
#include <mutex>
#include <span>
#include <vector>

#include <rex/input/device_assignment.h>
#include <rex/input/input.h>
#include <rex/input/input_driver.h>
#include <rex/input/rumble_test_rule.h>  // port 1570
#include <rex/input/state_merge.h>
#include <rex/system/interfaces/input.h>

namespace rex::ui {
class Window;
}

namespace rex::input {

class InputSystem : public system::IInputSystem {
 public:
  explicit InputSystem(rex::ui::Window* window);
  ~InputSystem() override;

  rex::ui::Window* window() const { return window_; }

  X_STATUS Setup() override;
  void Shutdown() override;

  void AddDriver(std::unique_ptr<InputDriver> driver);
  void AttachWindow(rex::ui::Window* window);
  void SetActiveCallback(std::function<bool()> callback);

  /// Replaces any previous assignment. Call before the guest starts polling.
  void SetDeviceAssignment(std::unique_ptr<DeviceAssignment> assignment);

  /// nfsmw-nx (2026-12-20): the device that last gave this guest user input (kInvalid: none). Under devices_mutex_.
  DeviceId ActiveDevice(uint32_t user_index) const { return active_devices_.Active(user_index); }

  X_RESULT GetCapabilities(uint32_t user_index, uint32_t flags, X_INPUT_CAPABILITIES* out_caps);
  X_RESULT GetState(uint32_t user_index, X_INPUT_STATE* out_state);
  bool IsUserConnected(uint32_t user_index);  // hexic2-nx: a controller now, without a read (xam_guest_signin_on_connect)
  X_RESULT SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration);
  X_RESULT GetKeystroke(uint32_t user_index, uint32_t flags, X_INPUT_KEYSTROKE* out_keystroke);
  // Port 1025: the device that last gave this user input (devices_mutex_ held: for the device assignment).
  DeviceId DeviceInHand(uint32_t user_index) const { return active_devices_.Active(user_index); }
  // Port 1570, for the game menu (any thread, no lock): it is open or closed; the player has just changed input_rumble_intensity, so the
  // controller in use buzzes for a moment (rumble_test_rule.h). Closing ends it.
  void SetMenuOpen(bool open) { rumble_test_.SetMenuOpen(open); }
  void TestRumble() { rumble_test_.Ask(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now().time_since_epoch()).count()); }

 private:
  /// Re-enumerates every driver and notifies the assignment when the set
  /// changed. (Port 1472: devices_mutex_ held, as for the next three.)
  void RefreshDevices();
  void Enumerate();
  void PlaceDevicesAnew();  // port 1910: Enumerate's work when a driver has something new
  void NoteNobody();
  // Port 1694: no controller belongs to this user, and the devices are not due to be looked for: the call's answer, without the lock.
  bool Nobody(uint32_t user_index) const;
  // Port 631: GetState's read, before the app's state filter (SetStateFilter).
  X_RESULT ReadState(uint32_t user_index, X_INPUT_STATE* out_state);
  size_t IndexOf(DeviceId id) const;  // in devices_ and device_owners_; devices_.size(): not there
  InputDriver* DriverForDevice(DeviceId id) const;
  // Port 1472: has this user a test script (input_script, input_script_p2 to _p4)? See the constructor.
  bool Scripted(uint32_t user_index) const { return user_index < 4 && (scripted_users_ >> user_index & 1) != 0; }
  // Port 1570 (devices_mutex_ held): a changed strength given to the motors that run, the menu's test begun or ended; and that test's
  // values, for the user whose devices are in user_ids_.
  void ServeRumble(int32_t strength);
  X_RESULT BuzzForMenu(uint32_t user_index);

  rex::ui::Window* window_ = nullptr;

  std::vector<std::unique_ptr<InputDriver>> drivers_;

  std::unique_ptr<DeviceAssignment> assignment_;
  ActiveDeviceTracker active_devices_;
  // Port 1022: what the game last set for each user (devices_mutex_).
  std::array<X_INPUT_VIBRATION, kMaxGuestUsers> last_vibration_{};

  // Ordered by ordinal. Ordinals are never recycled, so unplugging pad one
  // does not renumber pad two.
  std::vector<DeviceInfo> devices_;
  std::vector<InputDriver*> device_owners_;
  // Port 1910: placing the drivers' lists once more changed nothing. As long as no driver has something new, devices_, device_owners_ and
  // what the assignment has are what they would become.
  bool settled_ = false;

  // Fork addition: when the controllers were last enumerated, in steady_clock nanoseconds. RefreshDevices used
  // to be called on every GetState, SetState and GetCapabilities from the game (several per frame),
  // allocating memory and querying every driver each time. See RefreshDevices. (Port 1472: under devices_mutex_.)
  // Port 1694: in the counter's own ticks (rex/chrono/raw_ticks.h), and atomic: Nobody reads it without the lock.
  std::atomic<uint64_t> last_refresh_{0};
  // Port 1694 (host code round, 2026-12-27): a bit for each user who has no controller, written under devices_mutex_ wherever devices_ or the
  // assignment changes; none while there is no device at all (then every call looks for one).
  std::atomic<uint32_t> nobody_{0};

  // blur-nx (2026-11-17, the Renut audit's #27, exact): the device list of a controller call, kept, so a call copies into a vector that
  // already has room instead of making one (GetState, SetState and the others, several times a frame). DevicesForUser clears it
  // first; none of these calls makes another while it holds the list. (Port 1472: one, under devices_mutex_ like all that use it; it
  // was one per thread, behind the thread's own first-use test. Port 1694: no copy at all: the assignment's own list, or the room.)
  std::span<const DeviceId> user_ids_;
  std::vector<DeviceId> user_room_;

  uint8_t scripted_users_ = 0;  // port 1472: see Scripted

  // Port 1570 (all but the menu's two calls: devices_mutex_). The controller the open menu is worked with, and its user.
  RumbleTest rumble_test_;
  DeviceId menu_pad_ = DeviceId::kInvalid;
  uint32_t menu_user_ = 0;
  bool serving_rumble_ = false;

  // sasrt-nx (2026-11-08; ported to rr6-nx and renut-ultimate the same day). A console crash: a double free inside
  // RefreshDevices, called from XamInputGetCapabilities. The game calls the controller functions from more than one
  // thread, and RefreshDevices rebuilds devices_ and device_owners_ (clear, then push_back) with no lock while
  // another thread reads or rebuilds them; its 50 ms check is a load then a store, so two threads can both pass it.
  // Every entry that refreshes or reads them holds this. Recursive, because those entries call one another
  // (GetState: RefreshDevices, DriverForDevice). Taken after the read hooks, never around them.
  mutable std::recursive_mutex devices_mutex_;
};

/// Create a default InputSystem with SDL + NOP drivers.
/// In tool mode, only the NOP driver is added.
std::unique_ptr<InputSystem> CreateDefaultInputSystem(bool tool_mode);

/// Port 631 (nier-nx): an app's filter of the controller state the game reads, called after every successful GetState
/// (the state may be changed in place). Set it before the game runs; an empty function: none.
void SetStateFilter(std::function<void(uint32_t user_index, X_INPUT_STATE* state)> filter);

}  // namespace rex::input

/**
 * @file        rex/input/switch/switch_input_driver.h
 * @brief       Input driver for Nintendo Switch pads through libnx HID
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include <rex/input/input_driver.h>
#include <rex/input/switch/switch_pairing_plan.h>  // port 694

namespace rex::input::nx {

// blur-nx (2026-11-18, the game menu): the per-player button maps built again from input_p1_* ... input_p4_* (set those
// first); Poll uses them from its next call. Any thread.
void RebuildButtonMaps();
// blur-nx (2026-11-18): the buttons that open the game menu from now on, as input_menu_combo writes them ("L+R+MINUS");
// false (nothing changed) when the text is not two or more known buttons. Any thread.
bool SetGameMenuCombo(const std::string& text);

// Polls the pads directly from HID shared memory on the calling guest thread.
// Unlike the SDL driver it needs no window and no UI-thread event pump.
//
// banjo-nx (2026-10-21): ported from sa2-nx's driver (per-player maps, Xbox layout, controller applet).
// One slot per controller the system reports: slot 0 is the handheld (Joy-Cons attached to the console), slots 1-4
// are players No1-No4 (Pro Controllers, Joy-Con pairs, single Joy-Cons held sideways). Each connected slot is a device;
// the input system gives devices guest users in connection order, so the handheld and a Pro Controller are players 1
// and 2. (Before 2026-10-07 the handheld and No1 shared slot 0: a second controller connected in handheld mode
// became No1 and also drove player 1.)
class SwitchInputDriver final : public InputDriver {
 public:
  static constexpr size_t kSlotCount = 5;   // the handheld and No1-No4
  static constexpr size_t kPlayerCount = 4;  // players the system may assign (padConfigureInput)

  explicit SwitchInputDriver(rex::ui::Window* window, size_t window_z_order);
  ~SwitchInputDriver() override;

  X_STATUS Setup() override;

  void EnumerateDevices(std::vector<DeviceInfo>& out) override;
  bool LookForDevices() override;  // port 1910: polls every slot
  void OnDevicesAssigned(const std::vector<DeviceInfo>& devices) override;
  X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) override;
  X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t flags,
                                 X_INPUT_CAPABILITIES* out_caps) override;
  X_RESULT SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) override;
  X_RESULT TestDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration, uint32_t ms) override;  // port 1570
  X_INPUT_GAMEPAD DeviceInput(DeviceId id) override;                                              // port 1570
  X_RESULT GetDeviceKeystroke(DeviceId id, uint32_t flags,
                              X_INPUT_KEYSTROKE* out_keystroke) override;

  /*
   * The driver is created without a window; it arrives later through InputSystem::AttachWindow.
   * It is kept to send the menu shortcuts to the UI thread.
   */
  void OnWindowAvailable(rex::ui::Window* window) override {
    window_ui_.store(window, std::memory_order_release);
  }

  // Port 694 (input_switch_pairing_plan): the system's controller applet, on the UI thread when there is one (one at a time;
  // a request while it is open is dropped). rex_input_show_controller_applet is its C entry for an app. mutex_held: the
  // caller holds mutex_ (Poll's shortcut). Takes mutex_ itself otherwise: never call it with the lock held but the flag false.
  void RequestControllerApplet(bool prefer_multiplayer = false, bool mutex_held = false);

 private:
  // Holds libnx types, which stay out of this header: switch.h declares global
  // Thread, Mutex and Event types.
  struct Slot;

  // Port 1476 (host code round, 2026-12-27): SetDeviceVibration's work when the motors or their controller change.
  static bool SetUpRumble(Slot& slot, uint32_t npad, uint32_t style, int count);
  static X_RESULT SendRumble(Slot& slot, uint16_t left, uint16_t right, uint32_t test_ms);

  // All of these require mutex_.
  // read: the game's own state read (port 1021: only that one takes the latched presses).
  Slot* FindSlot(DeviceId id, bool read = false);
  void Poll(size_t index, bool read = false);
  // Port 1471: the rarer ways of Poll.
  bool ConnectionMoved(Slot& slot, size_t index, bool connected, bool handheld_docked);
  uint64_t WithoutAppletPresses(Slot& slot, uint64_t held);
  void LatchPresses(Slot& slot, uint64_t& held, int32_t& right_x, int32_t& right_y, bool read);
  uint64_t OtherSets(Slot& slot, uint64_t held, bool no_combos);
  // The XInput buttons of what the pad holds: the menus' shortcuts and combos, then the player's map. kSingle (port 1312): a single
  // Joy-Con held sideways, `shoulders`: with input_joycon_sideways_shoulders. (Sample: the .cpp's PadSample.)
  template <bool kSingle, typename Sample>
  uint32_t PressedButtons(Slot& slot, size_t index, Sample& p, bool shoulders);
  template <typename Sample>
  uint32_t PressedSideways(Slot& slot, size_t index, Sample& p, uint32_t style);
  ConsoleMode UpdateConsoleModeLocked();  // port 694
  /* SDK menus on the gamepad: L+R+D-pad. See the .cpp. */
  void DispatchMenuShortcuts(Slot& slot, uint64_t held);
  /* The system's controller applet (connect, reorder, split Joy-Cons), on the UI thread. */
  void ShowControllerApplet(bool prefer_multiplayer = false, bool mutex_held = false);

  std::mutex mutex_;
  std::array<std::unique_ptr<Slot>, kSlotCount> slots_;
  // Port 1910: the devices the last look found, in numbers (InputSystem's lock, as the two functions above). The unused ones are empty.
  struct ListedPad {
    DeviceId id = DeviceId::kInvalid;  // (its low byte: the slot)
    uint32_t player_number = DeviceInfo::kNoPlayerNumber;
    uint32_t name = 0;  // in kPadNames
  };
  std::array<ListedPad, kSlotCount> listed_{};
  uint32_t connection_counter_ = 0;
  bool initialized_ = false;
  uint32_t test_ms_ = 0;  // port 1570: the value being set is the game menu's test, for this long (0: the game's; InputSystem's lock)
  // Port 694 / 695: the keys, read in Setup; the console mode and the automatic applet's bookkeeping (mutex_).
  bool pairing_plan_ = false;
  bool latch_presses_ = false;
  ConsoleMode console_mode_ = ConsoleMode::kHandheld;
  bool console_mode_known_ = false;
  bool had_connected_pad_ = false;
  int64_t setup_ns_ = 0;
  int64_t last_auto_applet_ns_ = 0;
  int64_t neutral_until_ns_ = 0;
  std::atomic<int64_t> applet_closed_ns_{0};  // port 2052: when the base's own applet last closed (0: not yet)
  std::atomic<bool> applet_busy_{false};
  std::atomic<rex::ui::Window*> window_ui_{nullptr};
};

}  // namespace rex::input::nx

// Port 694 (Street12-NX): an app asks for the system's controller applet (a game screen that wants the players paired, as
// FIFA Street's Select Sides). Does nothing before the Switch driver is set up or after it is gone; with input_switch_pairing_plan
// off the applet is the base's own (0-4 players).
extern "C" void rex_input_show_controller_applet();

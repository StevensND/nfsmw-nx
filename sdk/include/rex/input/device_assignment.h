#pragma once
/**
 * @file        rex/input/device_assignment.h
 * @brief       Policy assigning physical input devices to guest user indices.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <atomic>
#include <cstdint>
#include <functional>  // port 1025
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include <rex/input/device.h>

namespace rex::input {

class DeviceAssignment {
 public:
  virtual ~DeviceAssignment() = default;

  /// Devices arrive sorted by ordinal.
  virtual void OnDevicesChanged(const std::vector<DeviceInfo>& devices) = 0;

  /// An empty result means the guest sees X_ERROR_DEVICE_NOT_CONNECTED.
  /// Port 1694 (host code round, 2026-12-27): the policy's own list, not a copy of it (every controller read, vibration and key event
  /// copied it); good until the next call or change of devices. room: where a policy puts one that it has to make.
  virtual std::span<const DeviceId> DevicesForUser(uint32_t user_index, std::vector<DeviceId>& room) const = 0;
};

/// Device ordinal N feeds guest user N. Synthetic devices feed user 0.
class SlotAssignment final : public DeviceAssignment {
 public:
  void OnDevicesChanged(const std::vector<DeviceInfo>& devices) override;
  std::span<const DeviceId> DevicesForUser(uint32_t user_index, std::vector<DeviceId>& room) const override;

 private:
  std::vector<std::vector<DeviceId>> users_ = std::vector<std::vector<DeviceId>>(kMaxGuestUsers);
};

/// Every device feeds guest user 0. Users 1 and up report not connected. For
/// single-player titles that only ever poll user 0.
class SharedAssignment final : public DeviceAssignment {
 public:
  void OnDevicesChanged(const std::vector<DeviceInfo>& devices) override;
  std::span<const DeviceId> DevicesForUser(uint32_t user_index, std::vector<DeviceId>& room) const override;

 private:
  std::vector<DeviceId> user0_;
};

/// Port 552 (vivapinata-nx's input_single_player, 2026-12-04): the policy InputSystem uses. single_player: every
/// device feeds guest user 0 (SharedAssignment, for single-player games: whichever controller presses START is player 1
/// with the profile); otherwise one guest user per controller (SlotAssignment, as before).
/// Port 1025: in_hand gives the device player 1 last used, on_change is told of each change (SharedUntilMultiplayerAssignment).
std::unique_ptr<DeviceAssignment> MakeDeviceAssignment(bool single_player, std::function<DeviceId()> in_hand = {},
                                                       std::function<void(bool, uint32_t)> on_change = {});

/// Port 1025 (nfsmw-nx, 2026-12-26; its issue 37, player 2 could not join split screen): with input_single_player an app may
/// say that its game is in a local multiplayer mode now. While `query` answers true each controller is its own player
/// (SlotAssignment), otherwise every one is player 1. Asked at every controller read, with InputSystem's lock held, from any
/// thread: it must be cheap and call nothing of the input system. nullptr (the default): always player 1, as before.
void SetLocalMultiplayerQuery(bool (*query)());
/// Port 1694: is there one? (Then who has a controller is asked anew at every read.)
extern std::atomic<bool (*)()> g_local_multiplayer;
inline bool LocalMultiplayerAsked() { return g_local_multiplayer.load(std::memory_order_relaxed) != nullptr; }

/// The policy behind it. The controller in player 1's hands when the mode starts stays player 1 and trades places with the
/// first one: with the Joy-Cons on the console an external controller would be player 2 by its number, and no longer move the
/// menu it had just opened. The synthetic devices (the keyboard's pad) stay with player 1.
/// Port 1694: no lock of its own any more: InputSystem makes every call with its devices' lock held, as port 1025 says above.
class SharedUntilMultiplayerAssignment final : public DeviceAssignment {
 public:
  SharedUntilMultiplayerAssignment(std::function<DeviceId()> in_hand, std::function<void(bool, uint32_t)> on_change)
      : in_hand_(std::move(in_hand)), on_change_(std::move(on_change)) {}
  void OnDevicesChanged(const std::vector<DeviceInfo>& devices) override;
  std::span<const DeviceId> DevicesForUser(uint32_t user_index, std::vector<DeviceId>& room) const override;

 private:
  uint32_t SlotInHand() const;  // the slot of the device in player 1's hands (0: none known)

  const std::function<DeviceId()> in_hand_;
  const std::function<void(bool, uint32_t)> on_change_;  // split now, player 1's slot
  SharedAssignment shared_;
  SlotAssignment slots_;
  std::vector<DeviceId> synthetic_;
  mutable bool split_ = false;
  mutable uint32_t first_slot_ = 0;
};

}  // namespace rex::input

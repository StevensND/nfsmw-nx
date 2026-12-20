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

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include <rex/input/device.h>

namespace rex::input {

class DeviceAssignment {
 public:
  virtual ~DeviceAssignment() = default;

  /// Devices arrive sorted by ordinal.
  virtual void OnDevicesChanged(const std::vector<DeviceInfo>& devices) = 0;

  /// An empty result means the guest sees X_ERROR_DEVICE_NOT_CONNECTED.
  virtual void DevicesForUser(uint32_t user_index, std::vector<DeviceId>& out) const = 0;
};

/// Device ordinal N feeds guest user N. Synthetic devices feed user 0.
class SlotAssignment final : public DeviceAssignment {
 public:
  void OnDevicesChanged(const std::vector<DeviceInfo>& devices) override;
  void DevicesForUser(uint32_t user_index, std::vector<DeviceId>& out) const override;

 private:
  std::vector<std::vector<DeviceId>> users_ = std::vector<std::vector<DeviceId>>(kMaxGuestUsers);
};

/// Every device feeds guest user 0. Users 1 and up report not connected. For
/// single-player titles that only ever poll user 0.
class SharedAssignment final : public DeviceAssignment {
 public:
  void OnDevicesChanged(const std::vector<DeviceInfo>& devices) override;
  void DevicesForUser(uint32_t user_index, std::vector<DeviceId>& out) const override;

 private:
  std::vector<DeviceId> user0_;
};

/// Port 552 (vivapinata-nx's input_single_player, 2026-12-04): the policy InputSystem uses. single_player: every
/// device feeds guest user 0 (SharedAssignment, for single-player games: whichever controller presses START is player 1
/// with the profile); otherwise one guest user per controller (SlotAssignment, as before).
/// device_in_hand: the device that last gave player 1 input (SharedUntilMultiplayerAssignment).
std::unique_ptr<DeviceAssignment> MakeDeviceAssignment(bool single_player,
                                                       std::function<DeviceId()> device_in_hand = {});

/// nfsmw-nx (2026-12-20, issue 37: player 2 could not join split screen). With input_single_player, the app may say that
/// the game is in a local multiplayer mode now: while `query` returns true, each controller is its own player
/// (SlotAssignment); otherwise every controller is player 1. The idea is gears-nx's SharedUntilCoopAssignment, with the
/// game's own mode instead of its sign-in screen. The device in player 1's hands when the mode starts stays player 1,
/// trading places with the first one: with the Joy-Cons attached, an external controller would become player 2 by its
/// number and no longer move the menu it had just opened. Called at every controller read: it must be cheap. Set before the game
/// starts; null (the default): always player 1.
void SetLocalMultiplayerQuery(bool (*query)());

class SharedUntilMultiplayerAssignment final : public DeviceAssignment {
 public:
  explicit SharedUntilMultiplayerAssignment(std::function<DeviceId()> device_in_hand)
      : device_in_hand_(std::move(device_in_hand)) {}
  void OnDevicesChanged(const std::vector<DeviceInfo>& devices) override;
  void DevicesForUser(uint32_t user_index, std::vector<DeviceId>& out) const override;

 private:
  // The slot of the device in player 1's hands now (0: none, or the first).
  uint32_t SlotInHand() const;

  std::function<DeviceId()> device_in_hand_;
  SharedAssignment shared_;
  SlotAssignment slots_;
  // Called under InputSystem's devices_mutex_.
  mutable bool per_slot_ = false;     // the last answer
  mutable uint32_t first_slot_ = 0;  // the slot that is player 1 in this multiplayer session
};

}  // namespace rex::input

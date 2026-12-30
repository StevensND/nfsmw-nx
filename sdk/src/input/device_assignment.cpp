/**
 * @file        input/device_assignment.cpp
 * @brief       Policies assigning input devices to guest user indices.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/input/device_assignment.h>
#include <rex/logging.h>

#include <algorithm>
#include <atomic>

#include <algorithm>
#include <atomic>

namespace rex::input {

void SlotAssignment::OnDevicesChanged(const std::vector<DeviceInfo>& devices) {
  for (auto& user : users_) {
    user.clear();
  }

  // Key off the ordinal rather than list position, so unplugging pad one does
  // not promote pad two to player one.
  for (const auto& device : devices) {
    if (device.synthetic) {
      users_[0].push_back(device.id);
    } else if (device.ordinal < kMaxGuestUsers) {
      users_[device.ordinal].push_back(device.id);
    }
  }
}

std::span<const DeviceId> SlotAssignment::DevicesForUser(uint32_t user_index, std::vector<DeviceId>&) const {
  if (user_index >= kMaxGuestUsers) {
    return {};
  }
  return users_[user_index];
}

void SharedAssignment::OnDevicesChanged(const std::vector<DeviceInfo>& devices) {
  user0_.clear();
  user0_.reserve(devices.size());
  for (const auto& device : devices) {
    user0_.push_back(device.id);
  }
}

std::span<const DeviceId> SharedAssignment::DevicesForUser(uint32_t user_index, std::vector<DeviceId>&) const {
  if (user_index != 0) {
    return {};
  }
  return user0_;
}

// Port 1025 (nfsmw-nx).
constinit std::atomic<bool (*)()> g_local_multiplayer{nullptr};

void SetLocalMultiplayerQuery(bool (*query)()) { g_local_multiplayer.store(query, std::memory_order_release); }

void SharedUntilMultiplayerAssignment::OnDevicesChanged(const std::vector<DeviceInfo>& devices) {
  shared_.OnDevicesChanged(devices);
  std::vector<DeviceInfo> real;
  synthetic_.clear();
  for (const auto& device : devices) {
    if (device.synthetic) {
      synthetic_.push_back(device.id);
    } else {
      real.push_back(device);
    }
  }
  slots_.OnDevicesChanged(real);
}

uint32_t SharedUntilMultiplayerAssignment::SlotInHand() const {
  const DeviceId in_hand = in_hand_ ? in_hand_() : DeviceId::kInvalid;
  if (in_hand == DeviceId::kInvalid) {
    return 0;
  }
  std::vector<DeviceId> room;
  for (uint32_t slot = 0; slot < kMaxGuestUsers; ++slot) {
    const std::span<const DeviceId> ids = slots_.DevicesForUser(slot, room);
    if (std::find(ids.begin(), ids.end(), in_hand) != ids.end()) {
      return slot;
    }
  }
  return 0;
}

std::span<const DeviceId> SharedUntilMultiplayerAssignment::DevicesForUser(uint32_t user_index, std::vector<DeviceId>& room) const {
  const auto query = g_local_multiplayer.load(std::memory_order_acquire);
  const bool split = query && query();
  if (split != split_) {
    split_ = split;
    first_slot_ = split ? SlotInHand() : 0;
    if (on_change_) {
      on_change_(split, first_slot_);
    }
  }
  if (!split) {
    return shared_.DevicesForUser(user_index, room);
  }
  const std::span<const DeviceId> own =
      slots_.DevicesForUser(user_index == 0 ? first_slot_ : user_index == first_slot_ ? 0 : user_index, room);
  if (user_index != 0 || synthetic_.empty()) {
    return own;
  }
  room.assign(own.begin(), own.end());
  room.insert(room.end(), synthetic_.begin(), synthetic_.end());
  return room;
}

std::unique_ptr<DeviceAssignment> MakeDeviceAssignment(bool single_player, std::function<DeviceId()> in_hand,
                                                       std::function<void(bool, uint32_t)> on_change) {
  if (single_player) {
    return std::make_unique<SharedUntilMultiplayerAssignment>(std::move(in_hand), std::move(on_change));
  }
  return std::make_unique<SlotAssignment>();
}

}  // namespace rex::input

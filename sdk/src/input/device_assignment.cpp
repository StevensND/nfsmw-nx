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

void SlotAssignment::DevicesForUser(uint32_t user_index, std::vector<DeviceId>& out) const {
  out.clear();
  if (user_index >= kMaxGuestUsers) {
    return;
  }
  out = users_[user_index];
}

void SharedAssignment::OnDevicesChanged(const std::vector<DeviceInfo>& devices) {
  user0_.clear();
  user0_.reserve(devices.size());
  for (const auto& device : devices) {
    user0_.push_back(device.id);
  }
}

void SharedAssignment::DevicesForUser(uint32_t user_index, std::vector<DeviceId>& out) const {
  out.clear();
  if (user_index != 0) {
    return;
  }
  out = user0_;
}

namespace {
std::atomic<bool (*)()> g_local_multiplayer{nullptr};
}  // namespace

void SetLocalMultiplayerQuery(bool (*query)()) { g_local_multiplayer.store(query, std::memory_order_release); }

void SharedUntilMultiplayerAssignment::OnDevicesChanged(const std::vector<DeviceInfo>& devices) {
  shared_.OnDevicesChanged(devices);
  slots_.OnDevicesChanged(devices);
}

uint32_t SharedUntilMultiplayerAssignment::SlotInHand() const {
  const DeviceId in_hand = device_in_hand_ ? device_in_hand_() : DeviceId::kInvalid;
  if (in_hand == DeviceId::kInvalid) return 0;
  std::vector<DeviceId> ids;
  for (uint32_t slot = 0; slot < kMaxGuestUsers; ++slot) {
    slots_.DevicesForUser(slot, ids);
    if (std::find(ids.begin(), ids.end(), in_hand) != ids.end()) return slot;
  }
  return 0;
}

void SharedUntilMultiplayerAssignment::DevicesForUser(uint32_t user_index, std::vector<DeviceId>& out) const {
  const auto query = g_local_multiplayer.load(std::memory_order_acquire);
  const bool per_slot = query && query();
  if (per_slot != per_slot_) {
    per_slot_ = per_slot;
    first_slot_ = per_slot ? SlotInHand() : 0;
    if (per_slot) {
      REXLOG_INFO("[input] local multiplayer: one player per controller; controller {} is player 1", first_slot_ + 1);
    } else {
      REXLOG_INFO("[input] single player: every controller is player 1");
    }
  }
  if (per_slot) {
    const uint32_t slot = user_index == 0 ? first_slot_ : user_index == first_slot_ ? 0 : user_index;
    slots_.DevicesForUser(slot, out);
  } else {
    shared_.DevicesForUser(user_index, out);
  }
}

std::unique_ptr<DeviceAssignment> MakeDeviceAssignment(bool single_player, std::function<DeviceId()> device_in_hand) {
  if (single_player) {
    return std::make_unique<SharedUntilMultiplayerAssignment>(std::move(device_in_hand));
  }
  return std::make_unique<SlotAssignment>();
}

}  // namespace rex::input

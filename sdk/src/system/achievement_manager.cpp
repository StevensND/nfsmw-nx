/**
 * @file        system/achievement_manager.cpp
 * @brief       AchievementManager implementation.
 *
 * @copyright   Copyright (c) 2026 Rien Gupta <rgupta9@scu.edu>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/system/achievement_manager.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <utility>

#include <fmt/format.h>
#include <rex/cvar.h>  // port 632
#include <rex/filesystem.h>  // port 1297
#include <rex/filesystem/no_throw.h>  // port 2071
#include <rex/filesystem/rename_rule.h>  // port 1297
#include <rex/logging.h>
#include <toml++/toml.hpp>

namespace rex::system {

uint64_t AchievementManager::CurrentFileTime() {
  using namespace std::chrono;
  auto now = system_clock::now().time_since_epoch();
  auto intervals = duration_cast<duration<int64_t, std::ratio<1, 10'000'000>>>(now);
  constexpr uint64_t kEpochDelta = 116'444'736'000'000'000ULL;
  return static_cast<uint64_t>(intervals.count()) + kEpochDelta;
}

// Port 632 (nier-nx 5252791e, 2026-12-08; LoLrD/nier-nx): an achievement with ID 0 is an achievement. NieR's title data
// (XDBF) has one with ID 0, which the store refused, so it could never be unlocked or listed. The other stores (the
// unlock file, the names file) key by the ID as given. achievements_id_zero = false: refused, as before.
REXCVAR_DEFINE_BOOL(achievements_id_zero, true, "Kernel",
                    "An achievement with ID 0 (NieR's first) is registered like any other (nier-nx). false: refused, "
                    "as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
bool RefuseIdZero(uint32_t id) {
  static const bool accept = REXCVAR_GET(achievements_id_zero);
  if (id != 0 || accept)
    return false;
  REXSYS_WARN("Achievement store: refusing achievement with ID 0 (achievements_id_zero = false)");
  return true;
}
}  // namespace

bool AchievementManager::RegisterAchievement(AchievementInfo info) {
  if (RefuseIdZero(info.id))  // port 632
    return false;

  std::lock_guard lock(mutex_);
  PutAchievement(std::move(info));
  return true;
}

// Port 1468 (host code round, 2026-12-27; idea 6670): what RegisterAchievement and ReplaceAchievements both spelled out.
[[gnu::noinline]] void AchievementManager::PutAchievement(AchievementInfo&& info) {
  auto existing =
      std::find_if(achievements_.begin(), achievements_.end(),
                   [&](const AchievementInfo& current) { return current.id == info.id; });
  if (existing == achievements_.end()) {
    existing = achievements_.emplace(existing);
  }
  *existing = std::move(info);
}

void AchievementManager::RegisterAchievements(std::span<const AchievementInfo> achievements) {
  for (const auto& achievement : achievements) {
    RegisterAchievement(achievement);
  }
}

void AchievementManager::ReplaceAchievements(std::vector<AchievementInfo> achievements) {
  std::lock_guard lock(mutex_);
  achievements_.clear();
  for (auto& achievement : achievements) {
    if (RefuseIdZero(achievement.id))  // port 632
      continue;
    PutAchievement(std::move(achievement));
  }
  REXSYS_DEBUG("Achievement store: loaded {} entries", achievements_.size());
}

namespace {
// One value of an [[achievements]] table, as LoadMetadataFile reads them (port 1468, idea 6670).
[[gnu::noinline]] uint32_t TomlNumber(const toml::table& entry, const char* name) {
  return static_cast<uint32_t>(entry[name].value_or<int64_t>(0));
}
[[gnu::noinline]] void TomlText(const toml::table& entry, const char* name, std::string& out) {
  out = entry[name].value_or<std::string>("");
}
}  // namespace

bool AchievementManager::LoadMetadataFile(const std::filesystem::path& path) {
  try {
    auto table = toml::parse_file(path.string());
    const auto* entries = table["achievements"].as_array();
    if (!entries) {
      REXSYS_WARN("Achievement metadata has no [[achievements]] entries: {}", path.string());
      return false;
    }

    size_t loaded = 0;
    for (const auto& node : *entries) {
      const auto* entry = node.as_table();
      if (!entry) {
        continue;
      }

      AchievementInfo info;
      info.id = TomlNumber(*entry, "id");
      TomlText(*entry, "label", info.label);
      TomlText(*entry, "description", info.description);
      TomlText(*entry, "unachieved_description", info.unachieved_description);
      TomlText(*entry, "icon_path", info.icon_path);
      info.image_id = TomlNumber(*entry, "image_id");
      info.gamerscore = TomlNumber(*entry, "gamerscore");
      info.flags = TomlNumber(*entry, "flags");
      if (RegisterAchievement(std::move(info))) {
        ++loaded;
      }
    }
    REXSYS_DEBUG("Loaded achievements.toml: {} entries from {}", loaded, path.string());
    return true;
  } catch (const toml::parse_error& error) {
    REXSYS_WARN("Failed to parse {}: {}", path.string(), error.what());
    return false;
  }
}

std::vector<AchievementInfo> AchievementManager::ListAchievements() const {
  std::lock_guard lock(mutex_);
  return achievements_;
}

std::optional<AchievementInfo> AchievementManager::FindAchievement(uint32_t id) const {
  std::lock_guard lock(mutex_);
  auto it = std::find_if(achievements_.begin(), achievements_.end(),
                         [&](const AchievementInfo& info) { return info.id == id; });
  if (it == achievements_.end()) {
    return std::nullopt;
  }
  return *it;
}

AchievementUnlockResult AchievementManager::UnlockAchievement(
    uint32_t id, AchievementNotification notification) {
  AchievementEvent event;
  {
    std::lock_guard lock(mutex_);
    auto info = std::find_if(achievements_.begin(), achievements_.end(),
                             [&](const AchievementInfo& current) { return current.id == id; });
    if (info == achievements_.end()) {
      REXSYS_WARN("Achievement store: ignoring unknown achievement {:08X}", id);
      return AchievementUnlockResult::kUnknownAchievement;
    }

    uint64_t filetime = CurrentFileTime();
    auto [it, inserted] = unlocked_achievements_.emplace(id, filetime);
    if (!inserted) {
      return AchievementUnlockResult::kAlreadyUnlocked;
    }
    event = {*info, it->second};
  }

  REXSYS_INFO("Achievement unlocked: {:08X}", id);
  SaveUnlockState();
  DispatchCallbacks(unlock_callbacks_, event);
  if (notification == AchievementNotification::kShow) {
    DispatchCallbacks(notification_callbacks_, event);
  }
  return AchievementUnlockResult::kUnlocked;
}

bool AchievementManager::ShowAchievementNotification(uint32_t id) {
  AchievementEvent event;
  {
    std::lock_guard lock(mutex_);
    auto info = std::find_if(achievements_.begin(), achievements_.end(),
                             [&](const AchievementInfo& current) { return current.id == id; });
    if (info == achievements_.end()) {
      return false;
    }
    auto unlock = unlocked_achievements_.find(id);
    event = {*info, unlock != unlocked_achievements_.end() ? unlock->second : 0};
  }
  DispatchCallbacks(notification_callbacks_, event);
  return true;
}

bool AchievementManager::IsUnlocked(uint32_t id) const {
  std::lock_guard lock(mutex_);
  return unlocked_achievements_.contains(id);
}

uint64_t AchievementManager::GetUnlockTime(uint32_t id) const {
  std::lock_guard lock(mutex_);
  auto it = unlocked_achievements_.find(id);
  return it != unlocked_achievements_.end() ? it->second : 0;
}

AchievementListenerHandle AchievementManager::RegisterUnlockCallback(AchievementCallback callback) {
  if (!callback) {
    return 0;
  }
  std::lock_guard lock(mutex_);
  AchievementListenerHandle handle = next_listener_handle_++;
  unlock_callbacks_.emplace(handle, std::move(callback));
  return handle;
}

AchievementListenerHandle AchievementManager::RegisterNotificationCallback(
    AchievementCallback callback) {
  if (!callback) {
    return 0;
  }
  std::lock_guard lock(mutex_);
  AchievementListenerHandle handle = next_listener_handle_++;
  notification_callbacks_.emplace(handle, std::move(callback));
  return handle;
}

void AchievementManager::UnregisterCallback(AchievementListenerHandle handle) {
  std::lock_guard lock(mutex_);
  unlock_callbacks_.erase(handle);
  notification_callbacks_.erase(handle);
}

void AchievementManager::SetUnlockSavePath(std::filesystem::path path) {
  std::lock_guard lock(mutex_);
  unlock_save_path_ = std::move(path);
  unlocked_achievements_.clear();
}

void AchievementManager::LoadUnlockState() {
  std::filesystem::path save_path;
  {
    std::lock_guard lock(mutex_);
    save_path = unlock_save_path_;
  }
  if (!save_path.empty() && rex::filesystem::Missing(save_path)) {
    // Port 1297: a save that was cut off (the power) between its two renames left the last whole file beside this name.
    std::filesystem::path aside = save_path;
    aside += rex::filesystem::kReplacedSuffix;
    std::error_code none;
    std::filesystem::rename(aside, save_path, none);
  }
  if (save_path.empty() || rex::filesystem::Missing(save_path)) {
    return;
  }

  bool migrated = false;
  try {
    auto table = toml::parse_file(save_path.string());
    std::lock_guard lock(mutex_);
    if (const auto* unlocked = table["unlocked"].as_table()) {
      for (const auto& [key, value] : *unlocked) {
        uint32_t id = static_cast<uint32_t>(std::stoul(std::string(key.str())));
        uint64_t filetime = 0;
        if (const auto* entry = value.as_table()) {
          filetime = static_cast<uint64_t>((*entry)["filetime"].value_or<int64_t>(0));
        }
        unlocked_achievements_.emplace(id, filetime != 0 ? filetime : CurrentFileTime());
      }
    } else if (const auto* unlocked = table["unlocked"].as_array()) {
      migrated = true;
      uint64_t now = CurrentFileTime();
      for (const auto& node : *unlocked) {
        if (auto value = node.value<int64_t>()) {
          uint32_t id = static_cast<uint32_t>(*value);
          if (id != 0) {
            unlocked_achievements_.emplace(id, now);
          }
        }
      }
    }
    if (!unlocked_achievements_.empty()) {
      REXSYS_DEBUG("Loaded {} persisted unlocks from {}", unlocked_achievements_.size(),
                   save_path.string());
    }
  } catch (const std::exception& error) {
    REXSYS_WARN("Failed to parse unlock save {}: {}", save_path.string(), error.what());
    return;
  }

  if (migrated) {
    REXSYS_DEBUG("Migrating legacy achievement save format: {}", save_path.string());
    SaveUnlockState();
  }
}

bool WriteTextFileByTmp(const std::filesystem::path& path, std::string_view text, const char* who) {
  std::error_code ec;
  const std::filesystem::path folder = path.parent_path();
  if (!folder.empty()) {
    std::filesystem::create_directories(folder, ec);
  }
  if (ec) {
    REXSYS_WARN("{}: cannot create {}: {}", who, folder.string(), ec.message());
    return false;
  }

  std::filesystem::path temporary_path = path;
  temporary_path += ".tmp";
  // Port 1297 (2026-12-27): a card that is full was not noticed, and the cut text took the good file's place: the last bytes
  // (all of a short text) reach the file when it is closed, and only the close says that they did not.
  FILE* const file = rex::filesystem::OpenFile(temporary_path, "wb");
  const bool written = file && std::fwrite(text.data(), 1, text.size(), file) == text.size();
  const bool closed = file && std::fclose(file) == 0;
  if (!written || !closed) {
    REXSYS_WARN("{}: cannot write {}", who, temporary_path.string());
    if (file) {
      std::filesystem::remove(temporary_path, ec);  // a cut text: the card gets its room back
    }
    return false;
  }

  // The file before is only deleted when the new one has its name (it was deleted first); a folder is never replaced.
  if (std::filesystem::is_directory(path, ec)) {
    ec = std::make_error_code(std::errc::is_a_directory);
  } else if (rex::filesystem::ReplaceByRename(
                 temporary_path, path,
                 [&ec](const std::filesystem::path& from, const std::filesystem::path& to) {
                   std::error_code error;
                   std::filesystem::rename(from, to, error);
                   if (error) {
                     ec = error;
                   }
                   return !error;
                 },
                 [](const std::filesystem::path& aside) {
                   std::error_code none;
                   std::filesystem::remove(aside, none);
                 })) {
    return true;
  }
  REXSYS_WARN("{}: rename failed: {}", who, ec.message());
  return false;
}

void AchievementManager::SaveUnlockState() const {
  std::lock_guard save_lock(save_mutex_);

  std::filesystem::path save_path;
  std::unordered_map<uint32_t, uint64_t> unlocked;
  {
    std::lock_guard lock(mutex_);
    save_path = unlock_save_path_;
    unlocked = unlocked_achievements_;
  }
  if (save_path.empty()) {
    return;
  }

  std::string content = "# Achievement unlock state - managed by ReXGlue runtime\n\n";
  for (const auto& [id, filetime] : unlocked) {
    content += fmt::format("[unlocked.{}]\nfiletime = {}\n\n", id, filetime);
  }

  WriteTextFileByTmp(save_path, content, "Achievement save");
}

void AchievementManager::DispatchCallbacks(
    const std::unordered_map<AchievementListenerHandle, AchievementCallback>& callbacks,
    const AchievementEvent& event) const {
  std::vector<AchievementCallback> snapshot;
  {
    std::lock_guard lock(mutex_);
    snapshot.reserve(callbacks.size());
    for (const auto& [handle, callback] : callbacks) {
      (void)handle;
      snapshot.push_back(callback);
    }
  }
  for (const auto& callback : snapshot) {
    callback(event);
  }
}

}  // namespace rex::system

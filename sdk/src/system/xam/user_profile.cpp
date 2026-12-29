/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <cerrno>  // pokersmash-nx: errno in SaveSetting's log
#include <mutex>   // pokersmash-nx: the settings lock
#include <sstream>
#include <system_error>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xam/player_name_rule.h>  // port 1033
#include <rex/system/xam/profile_setting_rule.h>
#include <rex/system/xam/user_profile.h>

// pokersmash-nx (2026-11-25, its handoff 3: the PC profile run's fast fail in XamUserWriteProfileSettings).
REXCVAR_DEFINE_BOOL(pokersmash_profile_save_no_throw, true, "Kernel",
                    "A title-specific profile setting is saved without a throw and without a write through a null "
                    "FILE: a folder that cannot be made, a file that cannot be opened or a short write is logged, and "
                    "the setting stays in memory (the game reads it back from there this session). Poker Smash's PC "
                    "build ended with a fast fail (C0000409) inside XamUserWriteProfileSettings 5 minutes into play. "
                    "false: create_directories may throw and fwrite takes whatever OpenFile returned, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(pokersmash_profile_settings_lock, true, "Kernel",
                    "The profile's settings map and list behind one lock (AddSetting and GetSetting, the only two "
                    "that touch them): XamUserWriteProfileSettings may run on one game thread while another reads a "
                    "setting. false: no lock, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Port 1033 (tekken6-nx).
REXCVAR_DEFINE_STRING(xam_player_name, "", "Profile",
                      "The player's name (gamertag) a game shows, 15 letters at most (fewer with accents). Empty (the default): "
                      "\"User\". Saves and settings stay where they are. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex {
namespace system {
namespace xam {

namespace {
// pokersmash-nx (pokersmash_profile_settings_lock): recursive, since AddSetting saves (SaveSetting) and GetSetting
// loads (LoadSetting) under it. The lock covers the containers only: a Setting* that GetSetting returned is still the
// caller's to use, and a later AddSetting of the same id frees it, as before.
std::recursive_mutex g_settings_mutex;
std::unique_lock<std::recursive_mutex> SettingsLock() {
  static const bool on = REXCVAR_GET(pokersmash_profile_settings_lock);
  if (!on)
    return std::unique_lock<std::recursive_mutex>();
  return std::unique_lock<std::recursive_mutex>(g_settings_mutex);
}
}  // namespace

UserProfile::UserProfile() {
  // 58410A1F checks the user XUID against a mask of 0x00C0000000000000 (3<<54),
  // if non-zero, it prevents the user from playing the game.
  // "You do not have permissions to perform this operation."
  xuid_ = 0xB13EBABEBABEBABE;
  name_ = PlayerName(REXCVAR_GET(xam_player_name));  // port 1033

  // https://cs.rin.ru/forum/viewtopic.php?f=38&t=60668&hilit=gfwl+live&start=195
  // https://github.com/arkem/py360/blob/master/py360/constants.py
  // Port 1479 (host code round, 2026-12-27): a table and one loop, not 29 copies of make_unique and AddSetting. The top four bits of an id
  // are its type (Setting::Key): 1 an integer, 5 a float, 4 a text.
  static constexpr struct {
    uint32_t id, value;
  } kDefaults[] = {
      {0x10040002, 0},           // XPROFILE_GAMER_YAXIS_INVERSION
      {0x10040003, 3},           // XPROFILE_OPTION_CONTROLLER_VIBRATION
      {0x10040004, 0},           // XPROFILE_GAMERCARD_ZONE
      {0x10040005, 0},           // XPROFILE_GAMERCARD_REGION
      {0x10040006, 0xFA},        // XPROFILE_GAMERCARD_CRED
      {0x5004000B, 0},           // XPROFILE_GAMERCARD_REP
      {0x1004000C, 0},           // XPROFILE_OPTION_VOICE_MUTED
      {0x1004000D, 0},           // XPROFILE_OPTION_VOICE_THRU_SPEAKERS
      {0x1004000E, 0x64},        // XPROFILE_OPTION_VOICE_VOLUME
      {0x402C0011, 0},           // XPROFILE_GAMERCARD_MOTTO
      {0x10040012, 1},           // XPROFILE_GAMERCARD_TITLES_PLAYED
      {0x10040013, 0},           // XPROFILE_GAMERCARD_ACHIEVEMENTS_EARNED
      {0x10040015, 0},           // XPROFILE_GAMER_DIFFICULTY
      {0x10040018, 0},           // XPROFILE_GAMER_CONTROL_SENSITIVITY
      {0x1004001D, 0xFFFF0000u}, // Preferred color 1
      {0x1004001E, 0xFF00FF00u}, // Preferred color 2
      {0x10040022, 1},           // XPROFILE_GAMER_ACTION_AUTO_AIM
      {0x10040023, 0},           // XPROFILE_GAMER_ACTION_AUTO_CENTER
      {0x10040024, 0},           // XPROFILE_GAMER_ACTION_MOVEMENT_CONTROL
      {0x10040026, 0},           // XPROFILE_GAMER_RACE_TRANSMISSION
      {0x10040027, 0},           // XPROFILE_GAMER_RACE_CAMERA_LOCATION
      {0x10040028, 0},           // XPROFILE_GAMER_RACE_BRAKE_CONTROL
      {0x10040029, 0},           // XPROFILE_GAMER_RACE_ACCELERATOR_CONTROL
      {0x10040038, 0},           // XPROFILE_GAMERCARD_TITLE_CRED_EARNED
      {0x10040039, 0},           // XPROFILE_GAMERCARD_TITLE_ACHIEVEMENTS_EARNED
      {0x4064000F, 1},           // XPROFILE_GAMERCARD_PICTURE_KEY (if we set this, games will try to get it)
  };
  for (const auto& d : kDefaults) {
    if ((d.id >> 28) == uint32_t(Setting::Type::INT32)) {
      AddSetting(std::make_unique<Int32Setting>(d.id, int32_t(d.value)));
    } else if ((d.id >> 28) == uint32_t(Setting::Type::FLOAT)) {
      AddSetting(std::make_unique<FloatSetting>(d.id, float(d.value)));
    } else {
      AddSetting(std::make_unique<UnicodeSetting>(d.id, d.value ? u"gamercard_picture_key" : u""));
    }
  }

  // XPROFILE_TITLE_SPECIFIC1, 2, 3
  for (uint32_t id = 0x63E83FFF; id >= 0x63E83FFD; --id) AddSetting(std::make_unique<BinarySetting>(id));
}

void UserProfile::AddSetting(std::unique_ptr<Setting> setting) {
  const auto lock = SettingsLock();  // pokersmash-nx: pokersmash_profile_settings_lock
  Setting* previous_setting = setting.get();
  std::swap(settings_[setting->setting_id], previous_setting);

  if (setting->is_set && setting->is_title_specific()) {
    SaveSetting(setting.get());
  }

  if (previous_setting) {
    // replace: swap out the old setting from the owning list
    for (auto vec_it = setting_list_.begin(); vec_it != setting_list_.end(); ++vec_it) {
      if (vec_it->get() == previous_setting) {
        vec_it->swap(setting);
        break;
      }
    }
  } else {
    // new setting: add to the owning list
    setting_list_.push_back(std::move(setting));
  }
}

UserProfile::Setting* UserProfile::GetSetting(uint32_t setting_id) {
  const auto lock = SettingsLock();  // pokersmash-nx: pokersmash_profile_settings_lock
  const auto& it = settings_.find(setting_id);
  if (it == settings_.end()) {
    return nullptr;
  }
  UserProfile::Setting* setting = it->second;
  if (setting->is_title_specific()) {
    // If what we have loaded in memory isn't for the title that is running
    // right now, then load it from disk.
    if (kernel_state_->title_id() != setting->loaded_title_id) {
      LoadSetting(setting);
    }
  }
  return setting;
}

void UserProfile::LoadSetting(UserProfile::Setting* setting) {
  if (setting->is_title_specific()) {
    auto content_dir = kernel_state_->content_manager()->ResolveGameUserContentPath();
    auto setting_id = fmt::format("{:08X}", setting->setting_id);
    auto file_path = content_dir / setting_id;
    auto file = rex::filesystem::OpenFile(file_path, "rb");
    if (file) {
      // Port 1019 (nfsmw-nx, 2026-12-26): a file whose size cannot be read (ftell -1 asked for 4 GB), is no setting's, or
      // whose bytes do not all come, is left alone: the setting stays as if never saved.
      fseek(file, 0, SEEK_END);
      const long input_file_size = ftell(file);
      const bool size_ok = ProfileFileSizeOk(input_file_size) && fseek(file, 0, SEEK_SET) == 0;
      std::vector<uint8_t> serialized_data(size_ok ? size_t(input_file_size) : 0);
      const size_t got = size_ok ? fread(serialized_data.data(), 1, serialized_data.size(), file) : 0;
      fclose(file);
      if (!size_ok || got != serialized_data.size()) {
        REXSYS_WARN("Profile setting {}: {} could not be read ({} of {} bytes); left out", setting_id,
                    rex::path_to_utf8(file_path), got, input_file_size);
        return;
      }
      setting->Deserialize(serialized_data);
      setting->loaded_title_id = kernel_state_->title_id();
    }
  } else {
    // Unsupported for now.  Other settings aren't per-game and need to be
    // stored some other way.
    REXSYS_WARN("Attempting to load unsupported profile setting from disk");
  }
}

void UserProfile::SaveSetting(UserProfile::Setting* setting) {
  if (setting->is_title_specific()) {
    // pokersmash-nx (2026-11-25, pokersmash_profile_save_no_throw): Poker Smash's PC profile run ended 294 s in with
    // C0000409 (the C runtime's fast fail: an uncaught exception, or fwrite on a null FILE) inside
    // XamUserWriteProfileSettings, right after this had written one setting. Every failure is now logged and the
    // setting kept in memory; the key off is the code before.
    // (Port 1479: one body for both, the key off was a copy of it.)
    const bool no_throw = REXCVAR_GET(pokersmash_profile_save_no_throw);
    if (no_throw && (!kernel_state_ || !kernel_state_->content_manager())) {
      REXSYS_WARN("Profile setting {:08X}: no content manager yet; kept in memory only", setting->setting_id);
      return;
    }
    auto serialized_setting = setting->Serialize();
    auto content_dir = kernel_state_->content_manager()->ResolveGameUserContentPath();
    std::error_code ec;
    if (!no_throw) {
      std::filesystem::create_directories(content_dir);
    } else if (std::filesystem::create_directories(content_dir, ec); ec) {
      REXSYS_WARN("Profile setting {:08X}: the folder {} could not be made ({}); kept in memory only",
                  setting->setting_id, rex::path_to_utf8(content_dir), ec.message());
      return;
    }
    auto setting_id = fmt::format("{:08X}", setting->setting_id);
    auto file_path = content_dir / setting_id;
    auto file = rex::filesystem::OpenFile(file_path, "wb");
    if (no_throw && !file) {
      REXSYS_WARN("Profile setting {:08X}: {} could not be opened for writing (errno {}); kept in memory only",
                  setting->setting_id, rex::path_to_utf8(file_path), errno);
      return;
    }
    const size_t wrote = fwrite(serialized_setting.data(), 1, serialized_setting.size(), file);
    const int closed = fclose(file);
    if (no_throw && (wrote != serialized_setting.size() || closed != 0)) {
      REXSYS_WARN("Profile setting {:08X}: {} written short ({} of {} bytes{}); kept in memory", setting->setting_id,
                  rex::path_to_utf8(file_path), wrote, serialized_setting.size(), closed ? ", the close failed" : "");
    }
  } else {
    // Unsupported for now.  Other settings aren't per-game and need to be
    // stored some other way.
    REXSYS_WARN("Attempting to save unsupported profile setting to disk");
  }
}

}  // namespace xam
}  // namespace system
}  // namespace rex

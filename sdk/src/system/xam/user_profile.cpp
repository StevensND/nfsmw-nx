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
  name_ = "User";

  // https://cs.rin.ru/forum/viewtopic.php?f=38&t=60668&hilit=gfwl+live&start=195
  // https://github.com/arkem/py360/blob/master/py360/constants.py
  // XPROFILE_GAMER_YAXIS_INVERSION
  AddSetting(std::make_unique<Int32Setting>(0x10040002, 0));
  // XPROFILE_OPTION_CONTROLLER_VIBRATION
  AddSetting(std::make_unique<Int32Setting>(0x10040003, 3));
  // XPROFILE_GAMERCARD_ZONE
  AddSetting(std::make_unique<Int32Setting>(0x10040004, 0));
  // XPROFILE_GAMERCARD_REGION
  AddSetting(std::make_unique<Int32Setting>(0x10040005, 0));
  // XPROFILE_GAMERCARD_CRED
  AddSetting(std::make_unique<Int32Setting>(0x10040006, 0xFA));
  // XPROFILE_GAMERCARD_REP
  AddSetting(std::make_unique<FloatSetting>(0x5004000B, 0.0f));
  // XPROFILE_OPTION_VOICE_MUTED
  AddSetting(std::make_unique<Int32Setting>(0x1004000C, 0));
  // XPROFILE_OPTION_VOICE_THRU_SPEAKERS
  AddSetting(std::make_unique<Int32Setting>(0x1004000D, 0));
  // XPROFILE_OPTION_VOICE_VOLUME
  AddSetting(std::make_unique<Int32Setting>(0x1004000E, 0x64));
  // XPROFILE_GAMERCARD_MOTTO
  AddSetting(std::make_unique<UnicodeSetting>(0x402C0011, u""));
  // XPROFILE_GAMERCARD_TITLES_PLAYED
  AddSetting(std::make_unique<Int32Setting>(0x10040012, 1));
  // XPROFILE_GAMERCARD_ACHIEVEMENTS_EARNED
  AddSetting(std::make_unique<Int32Setting>(0x10040013, 0));
  // XPROFILE_GAMER_DIFFICULTY
  AddSetting(std::make_unique<Int32Setting>(0x10040015, 0));
  // XPROFILE_GAMER_CONTROL_SENSITIVITY
  AddSetting(std::make_unique<Int32Setting>(0x10040018, 0));
  // Preferred color 1
  AddSetting(std::make_unique<Int32Setting>(0x1004001D, 0xFFFF0000u));
  // Preferred color 2
  AddSetting(std::make_unique<Int32Setting>(0x1004001E, 0xFF00FF00u));
  // XPROFILE_GAMER_ACTION_AUTO_AIM
  AddSetting(std::make_unique<Int32Setting>(0x10040022, 1));
  // XPROFILE_GAMER_ACTION_AUTO_CENTER
  AddSetting(std::make_unique<Int32Setting>(0x10040023, 0));
  // XPROFILE_GAMER_ACTION_MOVEMENT_CONTROL
  AddSetting(std::make_unique<Int32Setting>(0x10040024, 0));
  // XPROFILE_GAMER_RACE_TRANSMISSION
  AddSetting(std::make_unique<Int32Setting>(0x10040026, 0));
  // XPROFILE_GAMER_RACE_CAMERA_LOCATION
  AddSetting(std::make_unique<Int32Setting>(0x10040027, 0));
  // XPROFILE_GAMER_RACE_BRAKE_CONTROL
  AddSetting(std::make_unique<Int32Setting>(0x10040028, 0));
  // XPROFILE_GAMER_RACE_ACCELERATOR_CONTROL
  AddSetting(std::make_unique<Int32Setting>(0x10040029, 0));
  // XPROFILE_GAMERCARD_TITLE_CRED_EARNED
  AddSetting(std::make_unique<Int32Setting>(0x10040038, 0));
  // XPROFILE_GAMERCARD_TITLE_ACHIEVEMENTS_EARNED
  AddSetting(std::make_unique<Int32Setting>(0x10040039, 0));

  // If we set this, games will try to get it.
  // XPROFILE_GAMERCARD_PICTURE_KEY
  AddSetting(std::make_unique<UnicodeSetting>(0x4064000F, u"gamercard_picture_key"));

  // XPROFILE_TITLE_SPECIFIC1
  AddSetting(std::make_unique<BinarySetting>(0x63E83FFF));
  // XPROFILE_TITLE_SPECIFIC2
  AddSetting(std::make_unique<BinarySetting>(0x63E83FFE));
  // XPROFILE_TITLE_SPECIFIC3
  AddSetting(std::make_unique<BinarySetting>(0x63E83FFD));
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
      // nfsmw-nx (2026-12-05, rebase; the 287's user_profile.cpp): size and read checked; a short or unreadable file is
      // not loaded (ftell's -1 would have asked for a 4 GB vector).
      fseek(file, 0, SEEK_END);
      const long input_file_size = ftell(file);
      fseek(file, 0, SEEK_SET);

      std::vector<uint8_t> serialized_data(input_file_size > 0 ? size_t(input_file_size) : 0);
      const size_t read = fread(serialized_data.data(), 1, serialized_data.size(), file);
      fclose(file);
      if (input_file_size > 0 && read == serialized_data.size()) {
        setting->Deserialize(serialized_data);
        setting->loaded_title_id = kernel_state_->title_id();
      } else {
        REXSYS_WARN("Profile setting {} could not be read completely; ignored", setting_id);
      }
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
    static const bool no_throw = REXCVAR_GET(pokersmash_profile_save_no_throw);
    if (!no_throw) {
      auto serialized_setting = setting->Serialize();
      auto content_dir = kernel_state_->content_manager()->ResolveGameUserContentPath();
      std::filesystem::create_directories(content_dir);
      auto setting_id = fmt::format("{:08X}", setting->setting_id);
      auto file_path = content_dir / setting_id;
      auto file = rex::filesystem::OpenFile(file_path, "wb");
      fwrite(serialized_setting.data(), 1, serialized_setting.size(), file);
      fclose(file);
      return;
    }
    if (!kernel_state_ || !kernel_state_->content_manager()) {
      REXSYS_WARN("Profile setting {:08X}: no content manager yet; kept in memory only", setting->setting_id);
      return;
    }
    auto serialized_setting = setting->Serialize();
    auto content_dir = kernel_state_->content_manager()->ResolveGameUserContentPath();
    std::error_code ec;
    std::filesystem::create_directories(content_dir, ec);
    if (ec) {
      REXSYS_WARN("Profile setting {:08X}: the folder {} could not be made ({}); kept in memory only",
                  setting->setting_id, rex::path_to_utf8(content_dir), ec.message());
      return;
    }
    auto setting_id = fmt::format("{:08X}", setting->setting_id);
    auto file_path = content_dir / setting_id;
    auto file = rex::filesystem::OpenFile(file_path, "wb");
    if (!file) {
      REXSYS_WARN("Profile setting {:08X}: {} could not be opened for writing (errno {}); kept in memory only",
                  setting->setting_id, rex::path_to_utf8(file_path), errno);
      return;
    }
    const size_t wrote = fwrite(serialized_setting.data(), 1, serialized_setting.size(), file);
    const int closed = fclose(file);
    if (wrote != serialized_setting.size() || closed != 0) {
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

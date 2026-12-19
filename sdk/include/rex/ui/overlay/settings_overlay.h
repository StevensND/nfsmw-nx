/**
 * @file        rex/ui/overlay/settings_overlay.h
 *
 * @brief       ImGui settings overlay dialog for cvar editing with save-to-config.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>
#include <rex/ui/imgui_dialog.h>

namespace rex::ui {

// Fork addition: the app removes from the settings menu the cvars that do nothing in its configuration (for
// example, the emulated path's ones when its own renderer draws). They are only hidden: the command
// line and the configuration file still read them. Can be called at any time; calls accumulate.
void HideSettingsInMenu(const std::vector<std::string>& names);

// nfsmw-nx (its SDK of 10/10, rebase 2026-12-02): an app section in the settings menu (NFSMW's "Save", its save
// copies). It shows in the tree on the left as one more category and, when chosen, draw() is called inside the panel on
// the right, on the UI thread, with the menu's ImGui. Not when the root is chosen or while searching. Registering the
// same name again replaces the drawing.
void RegisterMenuSection(const std::string& name, std::function<void()> draw);

// nfsmw-nx (its SDK of 04/11): the app can draw its own menu in place of the cvar tree (NFSMW's L+R menu). draw() is
// called on the UI thread with the configuration file's path and does its own Begin/End; when it returns false the
// usual tree is drawn. on_close() is called when the dialog is destroyed.
void RegisterMainMenu(std::function<bool(const std::filesystem::path&)> draw,
                      std::function<void(const std::filesystem::path&)> on_close);
// Draws a RegisterMenuSection section; false when there is none.
bool DrawMenuSection(const std::string& name);
// From the menu's drawing, which cannot destroy itself: done afterwards, on the UI thread.
void RequestCloseSettings();
void RequestQuitGame();
// The window those requests go to: needed too when the settings were never opened.
void RememberMenuWindow(class Window* window);

class SettingsDialog : public ImGuiDialog {
 public:
  // config_path: where "Save to config" writes (e.g. exe_dir / "app.toml")
  SettingsDialog(ImGuiDrawer* imgui_drawer, std::filesystem::path config_path);
  ~SettingsDialog();

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  std::filesystem::path config_path_;
  char search_buf_[128] = {};
  std::string selected_category_;
  std::string capturing_bind_name_;
};

}  // namespace rex::ui

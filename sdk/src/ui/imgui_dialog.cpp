/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <rex/assert.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/input_block_rule.h>  // port 524

#include <atomic>
#include <chrono>
#include <cstdint>

// Port 524 (lp3-nx, 2026-11-25, its test 13's lost input): imgui_dialog.h NoteGameInputBlockDrawn.
REXCVAR_DEFINE_INT32(lp3_menu_input_block_ms, 500, "UI",
                     "A full-screen menu that blocks the game's controllers (the game menu) blocks them only while it "
                     "was drawn in the last this many milliseconds: a menu open but not drawn (its UI thread busy for a "
                     "minute, lp3-nx's test 13) kept every pad from the game, unseen. 0: the block holds while the menu "
                     "is open, drawn or not (as before)")
    .range(0, 60000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex {
namespace ui {

// blur-nx (2026-11-18, the game menu): imgui_dialog.h.
namespace {
std::atomic<bool> g_game_input_blocked{false};
std::atomic<int64_t> g_game_input_block_drawn_ms{0};  // port 524
std::atomic<bool> g_game_input_block_lapsed_logged{false};
// A menu that calls NoteGameInputBlockDrawn: until one has, the block holds as before (a port's own menu that does not
// report its draws keeps its controllers).
std::atomic<bool> g_game_input_block_draws_reported{false};
int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
}  // namespace
void SetGameInputBlocked(bool blocked) {
  if (blocked) {  // port 524: an open counts as a draw, so the first frame's wait does not lapse it
    g_game_input_block_drawn_ms.store(NowMs(), std::memory_order_release);
    g_game_input_block_lapsed_logged.store(false, std::memory_order_relaxed);
  }
  g_game_input_blocked.store(blocked, std::memory_order_release);
}
void NoteGameInputBlockDrawn() {
  g_game_input_block_drawn_ms.store(NowMs(), std::memory_order_release);
  g_game_input_block_draws_reported.store(true, std::memory_order_release);
}
bool GameInputBlocked() {
  if (!g_game_input_blocked.load(std::memory_order_acquire))
    return false;
  static const int64_t limit_ms = REXCVAR_GET(lp3_menu_input_block_ms);
  if (GameInputBlockHolds(true, g_game_input_block_draws_reported.load(std::memory_order_acquire), NowMs(),
                          g_game_input_block_drawn_ms.load(std::memory_order_acquire), limit_ms))
    return true;
  if (!g_game_input_block_lapsed_logged.exchange(true, std::memory_order_relaxed))
    REXLOG_WARN("[menu] the game menu is open but was not drawn for {} ms: the controllers go back to the game "
                "(lp3_menu_input_block_ms)", limit_ms);
  return false;
}

ImGuiDialog::ImGuiDialog(ImGuiDrawer* imgui_drawer) : imgui_drawer_(imgui_drawer) {
  imgui_drawer_->AddDialog(this);
}

ImGuiDialog::~ImGuiDialog() {
  imgui_drawer_->RemoveDialog(this);
  for (auto fence : waiting_fences_) {
    fence->Signal();
  }
}

void ImGuiDialog::Then(rex::thread::Fence* fence) {
  waiting_fences_.push_back(fence);
}

void ImGuiDialog::Close() {
  has_close_pending_ = true;
}

ImGuiIO& ImGuiDialog::GetIO() {
  return imgui_drawer()->GetIO();
}

void ImGuiDialog::Draw() {
  // Draw UI.
  OnDraw(GetIO());

  // Check to see if the UI closed itself and needs to be deleted.
  if (has_close_pending_) {
    OnClose();
    delete this;
  }
}

class MessageBoxDialog final : public ImGuiDialog {
 public:
  MessageBoxDialog(ImGuiDrawer* imgui_drawer, std::string title, std::string body)
      : ImGuiDialog(imgui_drawer), title_(std::move(title)), body_(std::move(body)) {}

  void OnDraw(ImGuiIO& io) override {
    if (!has_opened_) {
      ImGui::OpenPopup(title_.c_str());
      has_opened_ = true;
    }
    if (ImGui::BeginPopupModal(title_.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      char* text = const_cast<char*>(body_.c_str());
      ImGui::InputTextMultiline("##body", text, body_.size(), ImVec2(600, 0),
                                ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_ReadOnly);
      if (ImGui::Button("OK")) {
        ImGui::CloseCurrentPopup();
        Close();
      }
      ImGui::EndPopup();
    } else {
      Close();
    }
  }

 private:
  bool has_opened_ = false;
  std::string title_;
  std::string body_;
};

ImGuiDialog* ImGuiDialog::ShowMessageBox(ImGuiDrawer* imgui_drawer, std::string title,
                                         std::string body) {
  return new MessageBoxDialog(imgui_drawer, std::move(title), std::move(body));
}

}  // namespace ui
}  // namespace rex

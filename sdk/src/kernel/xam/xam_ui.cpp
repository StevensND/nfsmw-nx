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

#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/string.h>
#include <rex/system/flags.h>
#include <rex/system/kernel_state.h>

#include <imgui.h>

REXCVAR_DEFINE_BOOL(headless, false, "Kernel",
                    "Don't display any UI, using defaults for prompts as needed");
// culdcept-nx (2026-11-19): test routes through a name the game leaves empty.
REXCVAR_DEFINE_STRING(headless_keyboard_text, "", "Kernel",
                      "With headless: the text a keyboard prompt (XamShowKeyboardUI) answers with, as if typed. Empty: "
                      "the game's default text, as before");
// banjo-nx (2026-10-21): the game's Xbox 360 keyboard (XShowKeyboardUI) as the Switch's own (xam_ui_switch.cpp).
REXCVAR_DEFINE_BOOL(switch_software_keyboard, true, "Kernel",
                    "Switch: the game's on-screen keyboard is the system's software keyboard applet. false = the "
                    "ImGui text box (no keys to type with on the console)");
// culdcept-nx (2026-11-19, a keyboard that came back after every cancel on the console): Culdcept Saga reads a
// cancel as XGetOverlappedResult returning ERROR_CANCELLED (its keyboard object, sub_822AFF18: 1223 -> "cancelled",
// 0 -> read the buffer). With the result ERROR_SUCCESS and only the extended error ERROR_CANCELLED (Xenia's), it read
// the cleared buffer as a name the player gave, so the name screen asked again, and the player could not leave it.
REXCVAR_DEFINE_BOOL(xam_keyboard_cancel_result, true, "Kernel",
                    "A cancelled keyboard (XamShowKeyboardUI) completes its overlapped with ERROR_CANCELLED as the "
                    "result as well as the extended error, as the console does. false: the result ERROR_SUCCESS with "
                    "the extended error only (as before)");
// Port 830 (pes13-nx f44d36ae, 2026-12-10, GPL-3.0): the system keyboard (swkbd) takes `hid` down with a fatal (0x10801,
// LimitReached) when the System memory pool has too little free: failed with 3.2 and 3.375 MB free, worked with 3.6 MB
// and more (pes13-nx's console; the threshold lies between). Below this many bytes free the game's keyboard is the ImGui
// one (switch_pad_keyboard). 0 = always the system keyboard, as before the port.
REXCVAR_DEFINE_UINT32(switch_software_keyboard_min_system_free, 3800000, "Kernel",
                      "Switch: the system keyboard is only opened when the System memory pool has at least this many "
                      "bytes free (it brings the console down otherwise, fatal in hid); below that the game's ImGui "
                      "keyboard is used. 0 = always the system keyboard. A pool that cannot be read counts as enough");
// Port 830 (pes13-nx): the ImGui keyboard on the Switch has no keys to type with; this one the controller drives.
REXCVAR_DEFINE_BOOL(switch_pad_keyboard, true, "Kernel",
                    "Switch: the ImGui keyboard (used when switch_software_keyboard is off or the System pool is too "
                    "low) is an on-screen grid the controller drives (D-pad / left stick move, A types, B erases, X "
                    "space, Y changes layer, + accepts, - cancels; touch works). false = ImGui's text box, as before");
REXCVAR_DEFINE_DOUBLE(switch_software_keyboard_test, 0.0, "Kernel",
                      "Test: this many seconds after the game first reads a controller, open the keyboard once as "
                      "the game does (XamShowKeyboardUI with an overlapped) and log the result. 0 = off");
// Port 1011 (tw2de_nx 3e6437219, 2026-12-26): a dialog answered without being shown completed at once since port 143
// took Xenia's 100 ms away (kernel_deferred_overlapped_delay_ms 0), from the dispatch thread on another core. A game may
// still be busy with the call's own bookkeeping: The Witcher 2 stores -1 ("no device") into the very word
// XamShowDeviceSelectorUI answers into right after the call, and when that store came second the save list was never
// read (a main menu without Load, on the console now and then). A dialog takes a person's time on the 360, so an
// answer after 50 ms is closer to it than one at once. Dialogs only: content, enumerators and the rest keep 0.
REXCVAR_DEFINE_INT32(xam_ui_min_answer_ms, 50, "Kernel",
                     "Milliseconds a system dialog that is answered without being shown (the device selector, a "
                     "message box, a keyboard with headless) takes at least before its overlapped completes, so the "
                     "caller has finished its own bookkeeping (tw2de_nx: an answer at once was overwritten by the "
                     "caller and the saves stayed unread). 0: at once, as before. At most 1000")
    .range(0, 1000);
REXCVAR_DECLARE(int32_t, kernel_deferred_overlapped_delay_ms);  // system/kernel_state.cpp (port 143)
#include <rex/kernel/xam/keyboard_rules.h>
#include <rex/kernel/xam/overlapped_rules.h>  // port 1011
#include <rex/kernel/xam/private.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/system/xtypes.h>
#include <rex/thread.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>
#include <rex/platform.h>
#include <rex/system/xio.h>

#include <algorithm>
#include <chrono>

// culdcept-nx (2026-11-19, the name screen frozen on the console): Culdcept Saga asks "is this name OK?" with
// XShowMessageBoxUI. The SDK's ImGui dialog for it was never seen on the console (its overlapped never completed: the
// game held XN_SYS_UI on and took no input), so on the Switch a message box takes the button the game focused, as with
// headless (the route runs' answer: the creation, the save, the story and the battle went through), and is logged.
// Port 398 (tekken6-nx v1.0.1): see MessageBoxDialog::DrawScaled.
REXCVAR_DEFINE_BOOL(xam_message_box_pad, true, "Kernel",
                    "A system message box's ImGui dialog takes the controller: the game's default button focused with "
                    "the cursor shown, the left stick moves it, the bottom or right face button or + accepts "
                    "(tekken6-nx). false: the first button focused, the D-pad only, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(switch_message_box_focused, true, "Kernel",
                    "Switch: a system message box (XamShowMessageBoxUI) is answered at once with the button the game "
                    "focused, as with headless, and logged. false = the SDK's ImGui dialog (never shown on the console)");

namespace rex {
namespace kernel {
namespace xam {
using namespace rex::system;

// TODO(gibbed): This is all one giant WIP that seems to work better than the
// previous immediate synchronous completion of dialogs.
//
// The deferred execution of dialog handling is done in such a way that there is
// a pre-, peri- (completion), and post- callback steps.
//
// pre;
// result = completion;
// CompleteOverlapped(result);
// post;
//
// There are games that are batshit insane enough to wait for the X_OVERLAPPED
// to be completed (ie not X_ERROR_PENDING) before creating a listener to
// receive a notification, which is why we have distinct pre- and post- steps.
//
// We deliberately delay the XN_SYS_UI = false notification to give games time
// to create a listener (if they're insane enough do this).

extern std::atomic<int> xam_dialogs_shown_;

class XamDialog : public rex::ui::ImGuiDialog {
 public:
  void set_close_callback(std::function<void()> close_callback) {
    close_callback_ = close_callback;
  }

 protected:
  XamDialog(rex::ui::ImGuiDrawer* imgui_drawer) : rex::ui::ImGuiDialog(imgui_drawer) {}

  void OnClose() override {
    if (close_callback_) {
      close_callback_();
    }
  }

  // renut-ultimate (2026-11-20, port 195): S4ep1-nx's of 2026-11-15 (github.com/FurryLilManChild/S4ep1-nx, GPL-3.0). The
  // game's message boxes (Sonic 4's save prompt at the title) drew at ImGui's 13 px design size, too small to read on
  // the handheld screen. Twice the size, the padding with it.
  virtual void DrawScaled(ImGuiIO& io) = 0;
  void OnDraw(ImGuiIO& io) final {
    constexpr float kScale = 2.0f;
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * kScale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8 * kScale, 4 * kScale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * kScale, 4 * kScale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * kScale, 10 * kScale));
    DrawScaled(io);
    ImGui::PopStyleVar(3);
    ImGui::PopFont();
  }

 private:
  std::function<void()> close_callback_ = nullptr;
};

template <typename T>
X_RESULT xeXamDispatchDialog(T* dialog, std::function<X_RESULT(T*)> close_callback,
                             uint32_t overlapped) {
  auto pre = []() {
    // Broadcast XN_SYS_UI = true
    REX_KERNEL_STATE()->BroadcastNotification(0x9, true);
  };
  auto run = [dialog, close_callback]() -> X_RESULT {
    X_RESULT result;
    dialog->set_close_callback(
        [&dialog, &result, &close_callback]() { result = close_callback(dialog); });
    rex::thread::Fence fence;
    rex::ui::WindowedAppContext* app_context = REX_KERNEL_STATE()->emulator()->app_context();
    if (app_context &&
        app_context->CallInUIThreadSynchronous([&dialog, &fence]() { dialog->Then(&fence); })) {
      ++xam_dialogs_shown_;
      fence.Wait();
      --xam_dialogs_shown_;
    } else {
      delete dialog;
    }
    // dialog should be deleted at this point!
    return result;
  };
  auto post = []() {
    rex::thread::Sleep(std::chrono::milliseconds(100));
    // Broadcast XN_SYS_UI = false
    REX_KERNEL_STATE()->BroadcastNotification(0x9, false);
  };
  if (!overlapped) {
    pre();
    auto result = run();
    post();
    return result;
  } else {
    REX_KERNEL_STATE()->CompleteOverlappedDeferred(run, overlapped, pre, post);
    return X_ERROR_IO_PENDING;
  }
}

template <typename T>
X_RESULT xeXamDispatchDialogEx(T* dialog,
                               std::function<X_RESULT(T*, uint32_t&, uint32_t&)> close_callback,
                               uint32_t overlapped) {
  auto pre = []() {
    // Broadcast XN_SYS_UI = true
    REX_KERNEL_STATE()->BroadcastNotification(0x9, true);
  };
  auto run = [dialog, close_callback](uint32_t& extended_error, uint32_t& length) -> X_RESULT {
    rex::ui::WindowedAppContext* app_context = REX_KERNEL_STATE()->emulator()->app_context();
    X_RESULT result;
    dialog->set_close_callback([&dialog, &result, &extended_error, &length, &close_callback]() {
      result = close_callback(dialog, extended_error, length);
    });
    rex::thread::Fence fence;
    if (app_context &&
        app_context->CallInUIThreadSynchronous([&dialog, &fence]() { dialog->Then(&fence); })) {
      ++xam_dialogs_shown_;
      fence.Wait();
      --xam_dialogs_shown_;
    } else {
      delete dialog;
    }
    // dialog should be deleted at this point!
    return result;
  };
  auto post = []() {
    rex::thread::Sleep(std::chrono::milliseconds(100));
    // Broadcast XN_SYS_UI = false
    REX_KERNEL_STATE()->BroadcastNotification(0x9, false);
  };
  if (!overlapped) {
    pre();
    uint32_t extended_error, length;
    auto result = run(extended_error, length);
    post();
    // TODO(gibbed): do something with extended_error/length?
    return result;
  } else {
    REX_KERNEL_STATE()->CompleteOverlappedDeferredEx(run, overlapped, pre, post);
    return X_ERROR_IO_PENDING;
  }
}

// Port 1011: see xam_ui_min_answer_ms. On the dispatch thread, with no lock held, before the answer is written.
static void WaitBeforeHeadlessAnswer() {
  const int32_t wait_ms = HeadlessAnswerWaitMs(REXCVAR_GET(xam_ui_min_answer_ms),
                                               REXCVAR_GET(kernel_deferred_overlapped_delay_ms));
  if (wait_ms > 0) {
    rex::thread::Sleep(std::chrono::milliseconds(wait_ms));
  }
}

X_RESULT xeXamDispatchHeadless(std::function<X_RESULT()> run_callback, uint32_t overlapped) {
  auto pre = []() {
    REXKRNL_DEBUG("xeXamDispatchHeadless: Broadcasting XN_SYS_UI = true");
    // Broadcast XN_SYS_UI = true
    REX_KERNEL_STATE()->BroadcastNotification(0x9, true);
  };
  auto post = []() {
    rex::thread::Sleep(std::chrono::milliseconds(100));
    REXKRNL_DEBUG("xeXamDispatchHeadless: Broadcasting XN_SYS_UI = false");
    // Broadcast XN_SYS_UI = false
    REX_KERNEL_STATE()->BroadcastNotification(0x9, false);
  };
  if (!overlapped) {
    pre();
    auto result = run_callback();
    post();
    return result;
  } else {
    auto run = [run_callback]() -> X_RESULT {
      WaitBeforeHeadlessAnswer();  // port 1011
      return run_callback();
    };
    REX_KERNEL_STATE()->CompleteOverlappedDeferred(run, overlapped, pre, post);
    return X_ERROR_IO_PENDING;
  }
}

X_RESULT xeXamDispatchHeadlessEx(std::function<X_RESULT(uint32_t&, uint32_t&)> run_callback,
                                 uint32_t overlapped) {
  auto pre = []() {
    // Broadcast XN_SYS_UI = true
    REX_KERNEL_STATE()->BroadcastNotification(0x9, true);
  };
  auto post = []() {
    rex::thread::Sleep(std::chrono::milliseconds(100));
    // Broadcast XN_SYS_UI = false
    REX_KERNEL_STATE()->BroadcastNotification(0x9, false);
  };
  if (!overlapped) {
    pre();
    uint32_t extended_error, length;
    auto result = run_callback(extended_error, length);
    post();
    // TODO(gibbed): do something with extended_error/length?
    return result;
  } else {
    REX_KERNEL_STATE()->CompleteOverlappedDeferredEx(run_callback, overlapped, pre, post);
    return X_ERROR_IO_PENDING;
  }
}

u32 XamIsUIActive_entry() {
  return xeXamIsUIActive();
}

class MessageBoxDialog : public XamDialog {
 public:
  MessageBoxDialog(rex::ui::ImGuiDrawer* imgui_drawer, std::string title, std::string description,
                   std::vector<std::string> buttons, uint32_t default_button)
      : XamDialog(imgui_drawer),
        title_(title),
        description_(description),
        buttons_(std::move(buttons)),
        default_button_(default_button),
        chosen_button_(default_button) {
    if (!title_.size()) {
      title_ = "Message Box";
    }
  }

  uint32_t chosen_button() const { return chosen_button_; }

  void DrawScaled(ImGuiIO& io) override {  // port 195
    bool first_draw = false;
    if (!has_opened_) {
      ImGui::OpenPopup(title_.c_str());
      has_opened_ = true;
      first_draw = true;
    }
    if (ImGui::BeginPopupModal(title_.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      if (description_.size()) {
        ImGui::Text("%s", description_.c_str());
      }
      // Port 398 (tekken6-nx v1.0.1, 2026-11-27; xam_message_box_pad): the box answers the controller as the system's
      // would. The focus went to the first button, not the game's default one, with no cursor drawn, and only one face
      // button accepted (which one depends on the Xbox 360 layout by position or by letter), so a Switch Lite player
      // could only choose by touch. With the key on: the game's default button focused and the cursor shown from the
      // start, the D-pad and the left stick move it (ImGui moves it with the D-pad only; the stick is read here, left or
      // up the previous button, right or down the next, repeating when held), and either bottom or right face button or
      // + accepts the button under the cursor. false: as before.
      static const bool pad = REXCVAR_GET(xam_message_box_pad);
      if (!pad) {
        if (first_draw) {
          ImGui::SetKeyboardFocusHere();
        }
        for (size_t i = 0; i < buttons_.size(); ++i) {
          if (ImGui::Button(buttons_[i].c_str())) {
            chosen_button_ = static_cast<uint32_t>(i);
            ImGui::CloseCurrentPopup();
            Close();
          }
          ImGui::SameLine();
        }
      } else if (!buttons_.empty()) {
        if (first_draw) {
          ImGui::SetNavCursorVisible(true);
        }
        const bool accept = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false) ||
                            ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                            ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false);
        const int step = (ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight, true) ||
                          ImGui::IsKeyPressed(ImGuiKey_GamepadLStickDown, true))
                             ? 1
                         : (ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft, true) ||
                            ImGui::IsKeyPressed(ImGuiKey_GamepadLStickUp, true))
                             ? -1
                             : 0;
        const int focus =
            first_draw ? int(std::min<size_t>(default_button_, buttons_.size() - 1)) : stick_focus_;
        stick_focus_ = -1;
        for (size_t i = 0; i < buttons_.size(); ++i) {
          if (int(i) == focus) {
            ImGui::SetKeyboardFocusHere();
          }
          const bool pressed = ImGui::Button(buttons_[i].c_str());
          if (step && ImGui::IsItemFocused()) {
            const int n = int(buttons_.size());
            stick_focus_ = (int(i) + step + n) % n;
            ImGui::SetNavCursorVisible(true);
          }
          if (pressed || (!first_draw && accept && ImGui::IsItemFocused())) {
            chosen_button_ = static_cast<uint32_t>(i);
            ImGui::CloseCurrentPopup();
            Close();
            break;
          }
          ImGui::SameLine();
        }
      }
      ImGui::Spacing();
      ImGui::Spacing();
      ImGui::EndPopup();
    } else {
      Close();
    }
  }

 private:
  bool has_opened_ = false;
  std::string title_;
  std::string description_;
  std::vector<std::string> buttons_;
  uint32_t default_button_ = 0;
  uint32_t chosen_button_ = 0;
  int stick_focus_ = -1;  // port 398: the button the left stick moved the cursor to, focused at the next draw
};

// https://www.se7ensins.com/forums/threads/working-xshowmessageboxui.844116/
u32 XamShowMessageBoxUI_entry(u32 user_index, mapped_wstring title_ptr, mapped_wstring text_ptr,
                              u32 button_count, mapped_u32 button_ptrs, u32 active_button,
                              u32 flags, mapped_u32 result_ptr, mapped_void overlapped) {
  REXKRNL_DEBUG(
      "XamShowMessageBoxUI({:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X})",
      uint32_t(user_index), title_ptr.guest_address(), text_ptr.guest_address(),
      uint32_t(button_count), button_ptrs.guest_address(), uint32_t(active_button), uint32_t(flags),
      result_ptr.guest_address(), overlapped.guest_address());
  std::string title;
  if (title_ptr) {
    title = rex::string::to_utf8(rex::memory::load_and_swap<std::u16string>(
        REX_KERNEL_MEMORY()->TranslateVirtual(title_ptr.guest_address())));
  } else {
    title = "";  // TODO(gibbed): default title based on flags?
  }
  std::string text_str = text_ptr
                             ? rex::string::to_utf8(rex::memory::load_and_swap<std::u16string>(
                                   REX_KERNEL_MEMORY()->TranslateVirtual(text_ptr.guest_address())))
                             : "";

  std::vector<std::string> buttons;
  for (uint32_t i = 0; i < button_count; ++i) {
    uint32_t button_ptr = button_ptrs[i];
    auto button = rex::memory::load_and_swap<std::u16string>(
        REX_KERNEL_MEMORY()->TranslateVirtual(button_ptr));
    buttons.push_back(rex::string::to_utf8(button));
  }

  // culdcept-nx (2026-11-19): every message box logged (the game's question, its buttons, the answer).
  {
    std::string listed;
    for (size_t i = 0; i < buttons.size(); ++i) {
      listed += (i ? " | " : "") + buttons[i];
    }
    REXKRNL_INFO("XamShowMessageBoxUI: \"{}\": \"{}\" [{}], focused button {}", title, text_str, listed,
                 uint32_t(active_button));
  }

  X_RESULT result;
  bool answer_focused = REXCVAR_GET(headless);
#if REX_PLATFORM_SWITCH
  answer_focused = answer_focused || REXCVAR_GET(switch_message_box_focused);
#endif
  if (answer_focused) {
    // Auto-pick the focused button.
    const uint32_t answer = uint32_t(active_button) < button_count ? uint32_t(active_button) : 0;
    if (!REXCVAR_GET(headless)) {
      REXKRNL_INFO("XamShowMessageBoxUI: answered with the focused button {} (\"{}\") (switch_message_box_focused)",
                   answer, answer < buttons.size() ? buttons[answer] : std::string());
    }
    auto run = [result_ptr, answer]() -> X_RESULT {
      *result_ptr = answer;
      return X_ERROR_SUCCESS;
    };
    result = xeXamDispatchHeadless(run, overlapped.guest_address());
  } else {
    // TODO(benvanik): setup icon states.
    switch (flags & 0xF) {
      case 0:
        // config.pszMainIcon = nullptr;
        break;
      case 1:
        // config.pszMainIcon = TD_ERROR_ICON;
        break;
      case 2:
        // config.pszMainIcon = TD_WARNING_ICON;
        break;
      case 3:
        // config.pszMainIcon = TD_INFORMATION_ICON;
        break;
    }
    auto close = [result_ptr](MessageBoxDialog* dialog) -> X_RESULT {
      *result_ptr = dialog->chosen_button();
      return X_ERROR_SUCCESS;
    };
    const Runtime* emulator = REX_KERNEL_STATE()->emulator();
    ui::ImGuiDrawer* imgui_drawer = emulator->imgui_drawer();
    if (imgui_drawer) {
      result = xeXamDispatchDialog<MessageBoxDialog>(
          new MessageBoxDialog(imgui_drawer, title, text_str, buttons, active_button), close,
          overlapped.guest_address());
    } else {
      // Fallback to headless if no drawer available
      auto run = [result_ptr, active_button]() -> X_RESULT {
        *result_ptr = static_cast<uint32_t>(active_button);
        return X_ERROR_SUCCESS;
      };
      result = xeXamDispatchHeadless(run, overlapped.guest_address());
    }
  }
  return result;
}

class KeyboardInputDialog : public XamDialog {
 public:
  KeyboardInputDialog(rex::ui::ImGuiDrawer* imgui_drawer, std::string title,
                      std::string description, std::string default_text, size_t max_length, bool pad = false)
      : XamDialog(imgui_drawer),
        pad_(pad),
        title_(title),
        description_(description),
        default_text_(default_text),
        max_length_(max_length),
        text_buffer_() {
    if (!title_.size()) {
      if (!description_.size()) {
        title_ = "Keyboard Input";
      } else {
        title_ = description_;
        description_ = "";
      }
    }
    text_ = default_text;
    text_buffer_.resize(max_length);
    rex::string::copy_truncating(text_buffer_.data(), default_text_, text_buffer_.size());
  }

  const std::string& text() const { return text_; }
  bool cancelled() const { return cancelled_; }

  void DrawScaled(ImGuiIO& io) override {  // port 195
    if (pad_) {
      DrawPad(io);
      return;
    }
    bool first_draw = false;
    if (!has_opened_) {
      ImGui::OpenPopup(title_.c_str());
      has_opened_ = true;
      first_draw = true;
    }
    if (ImGui::BeginPopupModal(title_.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      if (description_.size()) {
        ImGui::TextWrapped("%s", description_.c_str());
      }
      if (first_draw) {
        ImGui::SetKeyboardFocusHere();
      }
      if (ImGui::InputText("##body", text_buffer_.data(), text_buffer_.size(),
                           ImGuiInputTextFlags_EnterReturnsTrue)) {
        text_ = std::string(text_buffer_.data(), text_buffer_.size());
        cancelled_ = false;
        ImGui::CloseCurrentPopup();
        Close();
      }
      if (ImGui::Button("OK")) {
        text_ = std::string(text_buffer_.data(), text_buffer_.size());
        cancelled_ = false;
        ImGui::CloseCurrentPopup();
        Close();
      }
      ImGui::SameLine();
      if (ImGui::Button("Cancel")) {
        text_ = "";
        cancelled_ = true;
        ImGui::CloseCurrentPopup();
        Close();
      }
      ImGui::Spacing();
      ImGui::EndPopup();
    } else {
      Close();
    }
  }


  // Port 830 (pes13-nx, 2026-12-10): the on-screen keyboard the controller drives (switch_pad_keyboard). The layout has
  // the accents Spanish and Portuguese names need. Three layers: lower case, upper case, accents and symbols.
  static constexpr int kLayers = 3;
  static const std::vector<std::u16string>& Rows(int layer) {
    static const std::vector<std::u16string> kLayout[kLayers] = {
        {u"1234567890", u"qwertyuiop", u"asdfghjkl\u00f1", u"zxcvbnm,.-"},
        {u"1234567890", u"QWERTYUIOP", u"ASDFGHJKL\u00d1", u"ZXCVBNM;:_"},
        {u"\u00e1\u00e9\u00ed\u00f3\u00fa\u00e0\u00e8\u00f2\u00fc\u00e7",
         u"\u00c1\u00c9\u00cd\u00d3\u00da\u00c0\u00c8\u00d2\u00dc\u00c7", u"@#$%&*()+=",
         u"!?'\"/\u00e3\u00f5\u00e2\u00ea\u00f4"}};
    return kLayout[layer >= 0 && layer < kLayers ? layer : 0];
  }
  size_t PadMaxChars() const { return rex::kernel::xam::PadKeyboardMaxChars(max_length_); }
  void PadFinish(bool accepted) {
    text_ = accepted ? rex::string::to_utf8(typed_) : std::string();
    cancelled_ = !accepted;
    ImGui::CloseCurrentPopup();
    Close();
  }

  void DrawPad(ImGuiIO& io) {
    bool first_draw = false;
    if (!has_opened_) {
      ImGui::OpenPopup(title_.c_str());
      has_opened_ = true;
      first_draw = true;
      typed_ = rex::string::to_utf16(default_text_);
      if (typed_.size() > PadMaxChars()) {
        typed_.resize(PadMaxChars());
      }
    }
    if (!ImGui::BeginPopupModal(title_.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      Close();
      return;
    }
    if (description_.size()) {
      ImGui::TextWrapped("%s", description_.c_str());
    }
    const std::string shown = rex::string::to_utf8(typed_) + "_";
    ImGui::Text("%s", shown.c_str());
    ImGui::Separator();
    const std::vector<std::u16string>& rows = Rows(layer_);
    // The special row (after the letter rows): layer, space, erase, accept, cancel.
    const int special = int(rows.size());
    static const char* const kSpecial[] = {"Y: Aa/\u00e1@", "X: Space", "B: Erase", "+: OK", "-: Cancel"};
    constexpr int kSpecialCount = 5;
    const auto row_size = [&](int r) { return r == special ? kSpecialCount : int(rows[size_t(r)].size()); };
    row_ = std::clamp(row_, 0, special);
    if (!first_draw) {
      using rex::kernel::xam::PadKeyboardWrap;
      const auto pressed = [](ImGuiKey k) { return ImGui::IsKeyPressed(k, true); };
      if (pressed(ImGuiKey_GamepadDpadUp) || pressed(ImGuiKey_GamepadLStickUp)) row_ = PadKeyboardWrap(row_, -1, special + 1);
      if (pressed(ImGuiKey_GamepadDpadDown) || pressed(ImGuiKey_GamepadLStickDown)) row_ = PadKeyboardWrap(row_, 1, special + 1);
      if (pressed(ImGuiKey_GamepadDpadLeft) || pressed(ImGuiKey_GamepadLStickLeft)) {
        col_ = PadKeyboardWrap(col_, -1, row_size(row_));
      }
      if (pressed(ImGuiKey_GamepadDpadRight) || pressed(ImGuiKey_GamepadLStickRight)) {
        col_ = PadKeyboardWrap(col_, 1, row_size(row_));
      }
    }
    col_ = std::clamp(col_, 0, row_size(row_) - 1);
    const bool a = !first_draw && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false);
    const float unit = ImGui::GetFontSize() * 2.0f;
    for (int r = 0; r < special; ++r) {
      for (int c = 0; c < int(rows[size_t(r)].size()); ++c) {
        const bool here = (r == row_ && c == col_);
        if (here) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        ImGui::PushID(r * 32 + c);
        const std::string label = rex::string::to_utf8(std::u16string(1, rows[size_t(r)][size_t(c)]));
        if (ImGui::Button(label.c_str(), ImVec2(unit, unit)) || (here && a)) {
          row_ = r;
          col_ = c;
          if (typed_.size() < PadMaxChars()) typed_.push_back(rows[size_t(r)][size_t(c)]);
        }
        ImGui::PopID();
        if (here) ImGui::PopStyleColor();
        ImGui::SameLine();
      }
      ImGui::NewLine();
    }
    int action = -1;
    for (int c = 0; c < kSpecialCount; ++c) {
      const bool here = (row_ == special && c == col_);
      if (here) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
      ImGui::PushID(1000 + c);
      if (ImGui::Button(kSpecial[c]) || (here && a)) {
        row_ = special;
        col_ = c;
        action = c;
      }
      ImGui::PopID();
      if (here) ImGui::PopStyleColor();
      ImGui::SameLine();
    }
    ImGui::NewLine();
    if (!first_draw) {
      if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false)) action = 0;
      if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false)) action = 1;
      if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, true)) action = 2;
      if (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false)) action = 3;
      if (ImGui::IsKeyPressed(ImGuiKey_GamepadBack, false)) action = 4;
    }
    switch (action) {
      case 0: layer_ = (layer_ + 1) % kLayers; break;
      case 1: if (typed_.size() < PadMaxChars()) typed_.push_back(u' '); break;
      case 2: if (!typed_.empty()) typed_.pop_back(); break;
      case 3: PadFinish(true); break;
      case 4: PadFinish(false); break;
      default: break;
    }
    ImGui::EndPopup();
  }


 private:
  bool pad_ = false;
  std::u16string typed_;
  int row_ = 1, col_ = 0, layer_ = 0;
  bool has_opened_ = false;
  std::string title_;
  std::string description_;
  std::string default_text_;
  size_t max_length_ = 0;
  std::vector<char> text_buffer_;
  std::string text_ = "";
  bool cancelled_ = true;
};

// banjo-nx (2026-10-21): xam_ui_switch.cpp.
enum class SwitchKeyboardResult { kAccepted, kCancelled, kUnavailable };
// Port 830 (pes13-nx): the System pool's free bytes, or kSystemPoolUnknown (xam_ui_switch.cpp).
uint64_t SwitchSystemPoolFree();
SwitchKeyboardResult ShowSwitchKeyboard(const std::u16string& title, const std::u16string& description,
                                        const std::u16string& default_text, uint32_t flags, uint32_t max_chars,
                                        std::u16string& out_text);

namespace {

// A guest UTF-16 (big-endian) string, at most max_chars of it: a missing terminator cannot run on.
std::u16string ReadGuestWString(const char16_t* host, size_t max_chars) {
  std::u16string out;
  if (!host) {
    return out;
  }
  for (size_t i = 0; i < max_chars; ++i) {
    const uint16_t c = rex::memory::load_and_swap<uint16_t>(reinterpret_cast<const uint16_t*>(host) + i);
    if (!c) {
      break;
    }
    out.push_back(char16_t(c));
  }
  return out;
}

// The most the Switch keyboard takes (swkbd's text is 500 UTF-16 units) and the most of each prompt read.
constexpr uint32_t kSwitchKeyboardMaxChars = 500;
constexpr size_t kPromptMaxChars = 512;

}  // namespace

// The Switch's software keyboard for XamShowKeyboardUI (switch_software_keyboard). Everything is read from the guest
// now, on the game's thread (the prompts may be on its stack); the applet is shown by the kernel's dispatch thread
// (xeXamDispatchHeadlessEx: a host thread, no lock held, the overlapped completed when it closes), which blocks
// while the game runs on, as on the 360 (XN_SYS_UI tells it a system UI is up, and XamIsUIActive says so).
//   accepted: the text into the game's buffer (at most buffer_length - 1 units and a terminator), extended error 0;
//   cancelled: the buffer as it was, extended error ERROR_CANCELLED (the game checks XGetOverlappedExtendedError);
//   the applet could not be shown: as with no UI (headless): the default text, accepted.
[[maybe_unused]] static u32 XamShowKeyboardUISwitch(u32 user_index, u32 flags, mapped_wstring default_text,
                                                    mapped_wstring title, mapped_wstring description,
                                                    mapped_wstring buffer, u32 buffer_length,
                                                    mapped_void overlapped) {
  if (!buffer_length) {
    return X_ERROR_INVALID_PARAMETER;
  }
  const uint32_t max_chars = std::clamp<uint32_t>(uint32_t(buffer_length) - 1, 1, kSwitchKeyboardMaxChars);
  const std::u16string title_text = ReadGuestWString(title.host_address(), kPromptMaxChars);
  const std::u16string description_text = ReadGuestWString(description.host_address(), kPromptMaxChars);
  // The default text as it fits the buffer (the keyboard would not take a longer one).
  const std::u16string default_value = ReadGuestWString(default_text.host_address(), max_chars);
  const uint32_t flags_value = flags;
  REXKRNL_INFO("XamShowKeyboardUI: Switch keyboard for user {} (flags {:08X}, buffer {} characters): \"{}\"",
               uint32_t(user_index), flags_value, uint32_t(buffer_length), rex::string::to_utf8(title_text));
  char16_t* const out = buffer.host_address();
  const uint32_t out_count = buffer_length;
  auto run = [=](uint32_t& extended_error, uint32_t& length) -> X_RESULT {
    std::u16string text;
    ++xam_dialogs_shown_;
    const SwitchKeyboardResult result =
        ShowSwitchKeyboard(title_text, description_text, default_value, flags_value, max_chars, text);
    --xam_dialogs_shown_;
    length = 0;
    if (result == SwitchKeyboardResult::kCancelled) {
      extended_error = X_ERROR_CANCELLED;
      return REXCVAR_GET(xam_keyboard_cancel_result) ? X_ERROR_CANCELLED : X_ERROR_SUCCESS;
    }
    rex::string::copy_and_swap_truncating(
        out, result == SwitchKeyboardResult::kAccepted ? text : default_value, out_count);
    extended_error = X_ERROR_SUCCESS;
    return X_ERROR_SUCCESS;
  };
  return xeXamDispatchHeadlessEx(run, overlapped.guest_address());
}

u32 XamShowKeyboardUI_entry(u32 user_index, u32 flags, mapped_wstring default_text, mapped_wstring title,
                            mapped_wstring description, mapped_wstring buffer, u32 buffer_length,
                            mapped_void overlapped);

// switch_software_keyboard_test: the game's own call, made from its input thread (XamInputGetState) once the set
// time has passed: prompts, buffer and overlapped in guest memory, then the overlapped polled on later reads.
// Port 1472: false when there is nothing more to do (no test, or it is done): XamInputGetState does not call it again then.
bool SwitchKeyboardTestTick() {
  static const double delay = REXCVAR_GET(switch_software_keyboard_test);
  if (delay <= 0.0) {
    return false;
  }
  static std::atomic<int> stage{0};  // 0 waiting, 1 shown, 2 done
  static std::atomic<int64_t> start_ns{0};
  static uint32_t block = 0;
  constexpr uint32_t kBufferChars = 16;
  constexpr uint32_t kTitle = 0x00, kDescription = 0x80, kDefault = 0x100, kBuffer = 0x140, kOverlapped = 0x180;
  auto* memory = REX_KERNEL_MEMORY();
  int s = stage.load();
  if (s == 2) {
    return false;
  }
  if (s == 0) {
    const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
    int64_t first = 0;
    if (start_ns.compare_exchange_strong(first, now_ns) || double(now_ns - first) * 1e-9 < delay ||
        !stage.compare_exchange_strong(s, 1)) {
      return true;
    }
    block = memory->SystemHeapAlloc(0x200);
    if (!block) {
      REXKRNL_WARN("switch_software_keyboard_test: no guest memory");
      stage = 2;
      return true;
    }
    auto* base = memory->TranslateVirtual<uint8_t*>(block);
    std::memset(base, 0, 0x200);
    auto put = [&](uint32_t offset, std::u16string_view text) {
      rex::string::copy_and_swap_truncating(reinterpret_cast<char16_t*>(base + offset), text, 0x40);
    };
    put(kTitle, u"Name your vehicle");
    put(kDescription, u"switch_software_keyboard_test");
    put(kDefault, u"Banjo");
    auto wstr = [&](uint32_t offset) {
      return mapped_wstring(reinterpret_cast<char16_t*>(base + offset), block + offset);
    };
    const u32 r = XamShowKeyboardUI_entry(0, 0, wstr(kDefault), wstr(kTitle), wstr(kDescription), wstr(kBuffer),
                                          kBufferChars, mapped_void(base + kOverlapped, block + kOverlapped));
    REXKRNL_INFO("switch_software_keyboard_test: XamShowKeyboardUI returned {:08X}", uint32_t(r));
    return true;
  }
  // s == 1: done yet?
  auto* base = memory->TranslateVirtual<uint8_t*>(block);
  if (XOverlappedGetResult(base + kOverlapped) == X_ERROR_IO_PENDING || !stage.compare_exchange_strong(s, 2)) {
    return true;
  }
  const uint32_t extended = rex::memory::load_and_swap<uint32_t>(base + kOverlapped + 0x18);
  const std::u16string text =
      ReadGuestWString(reinterpret_cast<const char16_t*>(base + kBuffer), kBufferChars + 4);
  REXKRNL_INFO("switch_software_keyboard_test: done: result {:08X}, extended error {:08X}, buffer \"{}\" ({} "
               "characters of at most {})",
               XOverlappedGetResult(base + kOverlapped), extended, rex::string::to_utf8(text), text.size(),
               kBufferChars - 1);
  memory->SystemHeapFree(block);
  return false;
}

// https://www.se7ensins.com/forums/threads/release-how-to-use-xshowkeyboardui-release.906568/
u32 XamShowKeyboardUI_entry(u32 user_index, u32 flags, mapped_wstring default_text,
                            mapped_wstring title, mapped_wstring description, mapped_wstring buffer,
                            u32 buffer_length, mapped_void overlapped) {
  REXKRNL_DEBUG("XamShowKeyboardUI({:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X}, {:08X})",
                uint32_t(user_index), uint32_t(flags), default_text.guest_address(),
                title.guest_address(), description.guest_address(), buffer.guest_address(),
                uint32_t(buffer_length), overlapped.guest_address());
  if (!buffer) {
    return X_ERROR_INVALID_PARAMETER;
  }

  assert_true(overlapped.guest_address() != 0);

#if REX_PLATFORM_SWITCH
  // Port 830 (pes13-nx): the system keyboard only with enough free in the System pool (switch_software_keyboard_min_system_free).
  const bool switch_keyboard = REXCVAR_GET(switch_software_keyboard) && !REXCVAR_GET(headless);
  bool system_keyboard_ok = true;
  if (switch_keyboard) {
    const uint64_t system_free = SwitchSystemPoolFree();
    system_keyboard_ok =
        rex::kernel::xam::SystemKeyboardAllowed(system_free, REXCVAR_GET(switch_software_keyboard_min_system_free));
    if (!system_keyboard_ok) {
      REXKRNL_WARN("XamShowKeyboardUI: only {} bytes free in the System pool (the system keyboard needs {}): ImGui keyboard",
                   system_free, uint32_t(REXCVAR_GET(switch_software_keyboard_min_system_free)));
    }
  }
  if (switch_keyboard && system_keyboard_ok) {
    return XamShowKeyboardUISwitch(user_index, flags, default_text, title, description, buffer, buffer_length,
                                   overlapped);
  }
#endif

  auto buffer_size = static_cast<size_t>(buffer_length) * 2;

  X_RESULT result;
  if (REXCVAR_GET(headless)) {
    auto run = [default_text, buffer, buffer_length, buffer_size]() -> X_RESULT {
      // culdcept-nx (2026-11-19): a test route's answer for a game whose default text is empty (Culdcept Saga's
      // Cepter name: an empty name keeps "Create Cepter" disabled), as if typed.
      const std::string& typed = REXCVAR_GET(headless_keyboard_text);
      if (!typed.empty()) {
        rex::string::copy_and_swap_truncating(buffer, rex::string::to_utf16(typed), buffer_length);
        return X_ERROR_SUCCESS;
      }
      // Redirect default_text back into the buffer.
      if (!default_text) {
        std::memset(buffer, 0, buffer_size);
      } else {
        rex::string::copy_and_swap_truncating(buffer, default_text.value(), buffer_length);
      }
      return X_ERROR_SUCCESS;
    };
    result = xeXamDispatchHeadless(run, overlapped.guest_address());
  } else {
    auto close = [buffer, buffer_length](KeyboardInputDialog* dialog, uint32_t& extended_error,
                                         uint32_t& length) -> X_RESULT {
      if (dialog->cancelled()) {
        extended_error = X_ERROR_CANCELLED;
        length = 0;
        return REXCVAR_GET(xam_keyboard_cancel_result) ? X_ERROR_CANCELLED : X_ERROR_SUCCESS;
      } else {
        // Zero the output buffer.
        auto text = rex::string::to_utf16(dialog->text());
        rex::string::copy_and_swap_truncating(buffer, text, buffer_length);
        extended_error = X_ERROR_SUCCESS;
        length = 0;
        return X_ERROR_SUCCESS;
      }
    };
    const Runtime* emulator = REX_KERNEL_STATE()->emulator();
    ui::ImGuiDrawer* imgui_drawer = emulator->imgui_drawer();

    // Read and convert title/description/default_text from guest memory as utf16 to utf8 strings
    std::string title_str = title
                                ? rex::string::to_utf8(rex::memory::load_and_swap<std::u16string>(
                                      REX_KERNEL_MEMORY()->TranslateVirtual(title.guest_address())))
                                : "";
    std::string desc_str =
        description ? rex::string::to_utf8(rex::memory::load_and_swap<std::u16string>(
                          REX_KERNEL_MEMORY()->TranslateVirtual(description.guest_address())))
                    : "";
    std::string def_text_str =
        default_text ? rex::string::to_utf8(rex::memory::load_and_swap<std::u16string>(
                           REX_KERNEL_MEMORY()->TranslateVirtual(default_text.guest_address())))
                     : "";

    if (imgui_drawer) {
      uint32_t buffer_length_safe = buffer_length + 1;  // +1 for null terminator, just in case
#if REX_PLATFORM_SWITCH
      const bool pad_keyboard = REXCVAR_GET(switch_pad_keyboard);  // port 830
#else
      const bool pad_keyboard = false;
#endif
      result = xeXamDispatchDialogEx<KeyboardInputDialog>(
          new KeyboardInputDialog(imgui_drawer, title_str, desc_str, def_text_str,
                                  buffer_length_safe, pad_keyboard),
          close, overlapped.guest_address());
    } else {
      // Fallback to headless
      auto run = [default_text, buffer, buffer_length, buffer_size]() -> X_RESULT {
        if (!default_text) {
          std::memset(buffer, 0, buffer_size);
        } else {
          rex::string::copy_and_swap_truncating(buffer, default_text.value(), buffer_length);
        }
        return X_ERROR_SUCCESS;
      };
      result = xeXamDispatchHeadless(run, overlapped.guest_address());
    }
  }
  return result;
}

u32 XamShowDeviceSelectorUI_entry(u32 user_index, u32 content_type, u32 content_flags,
                                  u64 total_requested, mapped_u32 device_id_ptr,
                                  mapped_void overlapped) {
  REXKRNL_DEBUG("XamShowDeviceSelectorUI({:08X}, {:08X}, {:08X}, {:016X}, {:08X}, {:08X})",
                uint32_t(user_index), uint32_t(content_type), uint32_t(content_flags),
                uint64_t(total_requested), device_id_ptr.guest_address(),
                overlapped.guest_address());
  return xeXamDispatchHeadless(
      [device_id_ptr]() -> X_RESULT {
        // NOTE: 0x00000001 is our dummy device ID from xam_content.cc
        *device_id_ptr = 0x00000001;
        return X_ERROR_SUCCESS;
      },
      overlapped.guest_address());
}

void XamShowDirtyDiscErrorUI_entry(u32 user_index) {
  REXKRNL_ERROR("XamShowDirtyDiscErrorUI called! user_index={}", uint32_t(user_index));
  REXKRNL_ERROR("This indicates a disc/file read error - check that all game files exist");

  const Runtime* emulator = REX_KERNEL_STATE()->emulator();
  ui::ImGuiDrawer* imgui_drawer = emulator->imgui_drawer();
  if (imgui_drawer) {
    xeXamDispatchDialog<MessageBoxDialog>(
        new MessageBoxDialog(imgui_drawer, "Disc Read Error",
                             "There's been an issue reading content from the game disc.\nThis is "
                             "likely caused by bad or unimplemented file IO calls.",
                             {"OK"}, 0),
        [](MessageBoxDialog*) -> X_RESULT { return X_ERROR_SUCCESS; }, 0);
  } else {
    // No UI available - log prominently and pause to let user see the error
    REXKRNL_ERROR("===========================================");
    REXKRNL_ERROR("FATAL: Disc Read Error (no UI to display)");
    REXKRNL_ERROR("Check that all game content files are present");
    REXKRNL_ERROR("Missing files or bad mounts cause this error");
    REXKRNL_ERROR("===========================================");
  }
  // This is death, and should never return.
  // TODO(benvanik): cleaner exit.
  exit(1);
}

u32 XamShowPartyUI_entry(u32 r3, u32 r4) {
  return X_ERROR_FUNCTION_FAILED;
}

u32 XamShowCommunitySessionsUI_entry(u32 r3, u32 r4) {
  return X_ERROR_FUNCTION_FAILED;
}

uint32_t XamShowMessageBoxUIEx_entry() {
  // TODO(tomc): implement properly
  static bool warned = false;
  if (!warned) {
    REXKRNL_WARN("[STUB] XamShowMessageBoxUIEx - not implemented");
    warned = true;
  }
  return 0;
}

}  // namespace xam
}  // namespace kernel
}  // namespace rex

REX_EXPORT(__imp__XamIsUIActive, rex::kernel::xam::XamIsUIActive_entry)
REX_EXPORT(__imp__XamShowMessageBoxUI, rex::kernel::xam::XamShowMessageBoxUI_entry)
REX_EXPORT(__imp__XamShowKeyboardUI, rex::kernel::xam::XamShowKeyboardUI_entry)
REX_EXPORT(__imp__XamShowDeviceSelectorUI, rex::kernel::xam::XamShowDeviceSelectorUI_entry)
REX_EXPORT(__imp__XamShowDirtyDiscErrorUI, rex::kernel::xam::XamShowDirtyDiscErrorUI_entry)
REX_EXPORT(__imp__XamShowPartyUI, rex::kernel::xam::XamShowPartyUI_entry)
REX_EXPORT(__imp__XamShowCommunitySessionsUI, rex::kernel::xam::XamShowCommunitySessionsUI_entry)
REX_EXPORT(__imp__XamShowMessageBoxUIEx, rex::kernel::xam::XamShowMessageBoxUIEx_entry)

REX_EXPORT_STUB(__imp__XamIsGuideDisabled);
REX_EXPORT_STUB(__imp__XamIsMessageBoxActive);
REX_EXPORT_STUB(__imp__XamIsNuiUIActive);
REX_EXPORT_STUB(__imp__XamIsSysUiInvokedByTitle);
REX_EXPORT_STUB(__imp__XamIsSysUiInvokedByXenonButton);
REX_EXPORT_STUB(__imp__XamIsUIThread);
REX_EXPORT_STUB(__imp__XamNavigate);
REX_EXPORT_STUB(__imp__XamNavigateBack);
REX_EXPORT_STUB(__imp__XamOverrideHudOpenType);
REX_EXPORT_STUB(__imp__XamShowAchievementDetailsUI);
REX_EXPORT_STUB(__imp__XamShowAchievementsUI);
REX_EXPORT_STUB(__imp__XamShowAchievementsUIEx);
REX_EXPORT_STUB(__imp__XamShowAndWaitForMessageBoxEx);
REX_EXPORT_STUB(__imp__XamShowAvatarAwardGamesUI);
REX_EXPORT_STUB(__imp__XamShowAvatarAwardsUI);
REX_EXPORT_STUB(__imp__XamShowAvatarMiniCreatorUI);
REX_EXPORT_STUB(__imp__XamShowBadDiscErrorUI);
REX_EXPORT_STUB(__imp__XamShowBeaconsUI);
REX_EXPORT_STUB(__imp__XamShowBrandedKeyboardUI);
REX_EXPORT_STUB(__imp__XamShowChangeGamerTileUI);
REX_EXPORT_STUB(__imp__XamShowComplaintUI);
REX_EXPORT_STUB(__imp__XamShowCreateProfileUI);
REX_EXPORT_STUB(__imp__XamShowCreateProfileUIEx);
REX_EXPORT_STUB(__imp__XamShowCsvTransitionUI);
REX_EXPORT_STUB(__imp__XamShowCustomMessageComposeUI);
REX_EXPORT_STUB(__imp__XamShowCustomPlayerListUI);
REX_EXPORT_STUB(__imp__XamShowDirectAcquireUI);
REX_EXPORT_STUB(__imp__XamShowEditProfileUI);
REX_EXPORT_STUB(__imp__XamShowFirstRunWelcomeUI);
REX_EXPORT_STUB(__imp__XamShowFitnessBodyProfileUI);
REX_EXPORT_STUB(__imp__XamShowFitnessClearUI);
REX_EXPORT_STUB(__imp__XamShowFitnessWarnAboutPrivacyUI);
REX_EXPORT_STUB(__imp__XamShowFitnessWarnAboutTimeUI);
REX_EXPORT_STUB(__imp__XamShowFofUI);
REX_EXPORT_STUB(__imp__XamShowForcedNameChangeUI);
REX_EXPORT_STUB(__imp__XamShowFriendRequestUI);
REX_EXPORT_STUB(__imp__XamShowFriendsUI);
REX_EXPORT_STUB(__imp__XamShowFriendsUIp);
REX_EXPORT_STUB(__imp__XamShowGameInviteUI);
REX_EXPORT_STUB(__imp__XamShowGameVoiceChannelUI);
REX_EXPORT_STUB(__imp__XamShowGamerCardUI);
REX_EXPORT_STUB(__imp__XamShowGamerCardUIForXUID);
REX_EXPORT_STUB(__imp__XamShowGamerCardUIForXUIDp);
REX_EXPORT_STUB(__imp__XamShowGamesUI);
REX_EXPORT_STUB(__imp__XamShowGenericOnlineAppUI);
REX_EXPORT_STUB(__imp__XamShowGoldUpgradeUI);
REX_EXPORT_STUB(__imp__XamShowGraduateUserUI);
REX_EXPORT_STUB(__imp__XamShowGuideUI);
REX_EXPORT_STUB(__imp__XamShowJoinPartyUI);
REX_EXPORT_STUB(__imp__XamShowJoinSessionByIdInProgressUI);
REX_EXPORT_STUB(__imp__XamShowJoinSessionInProgressUI);
REX_EXPORT_STUB(__imp__XamShowKeyboardUIMessenger);
REX_EXPORT_STUB(__imp__XamShowLiveSignupUI);
REX_EXPORT_STUB(__imp__XamShowLiveUpsellUI);
REX_EXPORT_STUB(__imp__XamShowLiveUpsellUIEx);
REX_EXPORT_STUB(__imp__XamShowMarketplaceDownloadItemsUI);
REX_EXPORT_STUB(__imp__XamShowMarketplaceGetOrderReceipts);
REX_EXPORT_STUB(__imp__XamShowMarketplacePurchaseOrderUI);
REX_EXPORT_STUB(__imp__XamShowMarketplacePurchaseOrderUIEx);
REX_EXPORT_STUB(__imp__XamShowMarketplaceUI);
REX_EXPORT_STUB(__imp__XamShowMarketplaceUIEx);
REX_EXPORT_STUB(__imp__XamShowMessageBox);
REX_EXPORT_STUB(__imp__XamShowMessageComposeUI);
REX_EXPORT_STUB(__imp__XamShowMessagesUI);
REX_EXPORT_STUB(__imp__XamShowMessagesUIEx);
REX_EXPORT_STUB(__imp__XamShowMessengerUI);
REX_EXPORT_STUB(__imp__XamShowMultiplayerUpgradeUI);
REX_EXPORT_STUB(__imp__XamShowNetworkStorageSyncUI);
REX_EXPORT_STUB(__imp__XamShowNuiAchievementsUI);
REX_EXPORT_STUB(__imp__XamShowNuiCommunitySessionsUI);
REX_EXPORT_STUB(__imp__XamShowNuiControllerRequiredUI);
REX_EXPORT_STUB(__imp__XamShowNuiDeviceSelectorUI);
REX_EXPORT_STUB(__imp__XamShowNuiDirtyDiscErrorUI);
REX_EXPORT_STUB(__imp__XamShowNuiFriendRequestUI);
REX_EXPORT_STUB(__imp__XamShowNuiFriendsUI);
REX_EXPORT_STUB(__imp__XamShowNuiGameInviteUI);
REX_EXPORT_STUB(__imp__XamShowNuiGamerCardUIForXUID);
REX_EXPORT_STUB(__imp__XamShowNuiGamesUI);
REX_EXPORT_STUB(__imp__XamShowNuiGuideUI);
REX_EXPORT_STUB(__imp__XamShowNuiHardwareRequiredUI);
REX_EXPORT_STUB(__imp__XamShowNuiJoinSessionInProgressUI);
REX_EXPORT_STUB(__imp__XamShowNuiMarketplaceDownloadItemsUI);
REX_EXPORT_STUB(__imp__XamShowNuiMarketplaceUI);
REX_EXPORT_STUB(__imp__XamShowNuiMessageBoxUI);
REX_EXPORT_STUB(__imp__XamShowNuiMessagesUI);
REX_EXPORT_STUB(__imp__XamShowNuiPartyUI);
REX_EXPORT_STUB(__imp__XamShowNuiSigninUI);
REX_EXPORT_STUB(__imp__XamShowNuiVideoRichPresenceUI);
REX_EXPORT_STUB(__imp__XamShowOptionalMediaUpdateRequiredUI);
REX_EXPORT_STUB(__imp__XamShowOptionalMediaUpdateRequiredUIEx);
REX_EXPORT_STUB(__imp__XamShowOptionsUI);
REX_EXPORT_STUB(__imp__XamShowPamUI);
REX_EXPORT_STUB(__imp__XamShowPartyInviteUI);
REX_EXPORT_STUB(__imp__XamShowPartyJoinInProgressUI);
REX_EXPORT_STUB(__imp__XamShowPasscodeVerifyUI);
REX_EXPORT_STUB(__imp__XamShowPasscodeVerifyUIEx);
REX_EXPORT_STUB(__imp__XamShowPaymentOptionsUI);
REX_EXPORT_STUB(__imp__XamShowPersonalizationUI);
REX_EXPORT_STUB(__imp__XamShowPlayerReviewUI);
REX_EXPORT_STUB(__imp__XamShowPlayersUI);
REX_EXPORT_STUB(__imp__XamShowPrivateChatInviteUI);
REX_EXPORT_STUB(__imp__XamShowQuickChatUI);
REX_EXPORT_STUB(__imp__XamShowQuickChatUIp);
REX_EXPORT_STUB(__imp__XamShowQuickLaunchUI);
REX_EXPORT_STUB(__imp__XamShowRecentMessageUI);
REX_EXPORT_STUB(__imp__XamShowRecentMessageUIEx);
REX_EXPORT_STUB(__imp__XamShowReputationUI);
REX_EXPORT_STUB(__imp__XamShowSigninUIEx);
REX_EXPORT_STUB(__imp__XamShowSigninUIp);
REX_EXPORT_STUB(__imp__XamShowSignupCreditCardUI);
REX_EXPORT_STUB(__imp__XamShowSocialPostUI);
REX_EXPORT_STUB(__imp__XamShowStorePickerUI);
REX_EXPORT_STUB(__imp__XamShowTFAUI);
REX_EXPORT_STUB(__imp__XamShowTermsOfUseUI);
REX_EXPORT_STUB(__imp__XamShowUpdaterUI);
REX_EXPORT_STUB(__imp__XamShowVideoChatInviteUI);
REX_EXPORT_STUB(__imp__XamShowVideoRichPresenceUI);
REX_EXPORT_STUB(__imp__XamShowVoiceMailUI);
REX_EXPORT_STUB(__imp__XamShowVoiceSettingsUI);
REX_EXPORT_STUB(__imp__XamShowWhatsOnUI);
REX_EXPORT_STUB(__imp__XamShowWordRegisterUI);
REX_EXPORT_STUB(__imp__XamSysUiDisableAutoClose);

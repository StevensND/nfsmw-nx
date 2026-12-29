/**
 * @file        ui/windowed_app_context_switch.cpp
 * @brief       UI loop for Nintendo Switch on top of the libnx applet
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/ui/windowed_app_context_switch.h>

#include <algorithm>
#include <cstdlib>

#include <rex/logging.h>
#include <rex/ui/window_switch.h>

#include <switch.h>

#include "rex/ui/switch_saltynx.h"

namespace rex::ui {

namespace {

// Every source of work signals an event, so this only bounds how long a
// missed signal could go unnoticed.
constexpr u64 kWaitTimeoutNs = 100'000'000;

void AppletHookCallback(AppletHookType hook, void* param) {
  static_cast<SwitchWindowedAppContext*>(param)->OnAppletHook(int(hook));
}

const char* FocusStateName(AppletFocusState state) {
  switch (state) {
    case AppletFocusState_InFocus:
      return "in focus";
    case AppletFocusState_OutOfFocus:
      return "out of focus";
    case AppletFocusState_Background:
      return "in background";
    default:
      return "unknown focus";
  }
}

}  // namespace

struct SwitchWindowedAppContext::Impl {
  UEvent wakeup{};
  Event display_resolution_changed{};
  bool has_display_resolution_event = false;
  AppletHookCookie hook_cookie{};
  bool hooked = false;
  // The last effective mode seen. A Reverse-NX change is pure software: the applet does not
  // change operation mode, so neither the hook nor the resolution event ever fires and the
  // window would not notice. It is polled here, the only place that already loops on its own.
  bool effective_docked = false;
  bool effective_seen_docked = false;
  // Port 1696: SetTick's, in the counter's ticks.
  std::function<void()> tick;
  u64 tick_period = 0, tick_due = 0;
};

SwitchWindowedAppContext::SwitchWindowedAppContext() : impl_(std::make_unique<Impl>()) {
  // Created here rather than in Initialize: other threads may post functions
  // as soon as the context exists.
  ueventCreate(&impl_->wakeup, true);
}

SwitchWindowedAppContext::~SwitchWindowedAppContext() {
  // Execute leftover pending functions before the loop machinery goes away,
  // mirroring the shutdown contract documented in WindowedAppContext.
  ExecutePendingFunctionsFromUIThread();
  if (impl_->hooked) {
    appletUnhook(&impl_->hook_cookie);
  }
  if (impl_->has_display_resolution_event) {
    eventClose(&impl_->display_resolution_changed);
  }
}

bool SwitchWindowedAppContext::Initialize() {
  if (appletGetAppletType() != AppletType_Application) {
    // Applet mode leaves ~400 MB, far from the guest's needs.
    REXLOG_WARN("Switch: not running as an application (applet type {}); launch through title "
                "takeover",
                int(appletGetAppletType()));
  }
  // HOME and sleep still suspend the process, but the focus change is reported
  // first, so painting stops before the display stack stops taking frames.
  Result rc = appletSetFocusHandlingMode(AppletFocusHandlingMode_SuspendHomeSleepNotify);
  if (R_FAILED(rc)) {
    REXLOG_WARN("Switch: appletSetFocusHandlingMode failed: 0x{:08X}", rc);
  }
  appletHook(&impl_->hook_cookie, AppletHookCallback, this);
  impl_->hooked = true;
  impl_->has_display_resolution_event =
      R_SUCCEEDED(appletGetDefaultDisplayResolutionChangeEvent(&impl_->display_resolution_changed));
  REXLOG_INFO("Switch: {} mode, {}",
              rex::ui::switch_saltynx::BaseMode(appletGetOperationMode() == AppletOperationMode_Console) ? "docked" : "handheld",
              FocusStateName(appletGetFocusState()));
  return true;
}

void SwitchWindowedAppContext::NotifyUILoopOfPendingFunctions() {
  ueventSignal(&impl_->wakeup);
}

void SwitchWindowedAppContext::PlatformQuitFromUIThread() {
  // RunMainMessageLoop re-checks HasQuitFromUIThread after every wakeup.
  NotifyUILoopOfPendingFunctions();
}

void SwitchWindowedAppContext::RegisterWindow(WindowSwitch* window) {
  if (!IsRegistered(window)) {
    windows_.push_back(window);
  }
}

void SwitchWindowedAppContext::UnregisterWindow(WindowSwitch* window) {
  windows_.erase(std::remove(windows_.begin(), windows_.end(), window), windows_.end());
}

bool SwitchWindowedAppContext::IsRegistered(const WindowSwitch* window) const {
  return std::find(windows_.begin(), windows_.end(), window) != windows_.end();
}

void SwitchWindowedAppContext::OnAppletHook(int hook_type) {
  switch (AppletHookType(hook_type)) {
    case AppletHookType_OnOperationMode:
      REXLOG_INFO("Switch: now {}",
                  rex::ui::switch_saltynx::BaseMode(appletGetOperationMode() == AppletOperationMode_Console) ? "docked" : "handheld");
      display_changed_ = true;
      break;
    case AppletHookType_OnFocusState:
      REXLOG_INFO("Switch: {}", FocusStateName(appletGetFocusState()));
      focus_changed_ = true;
      break;
    case AppletHookType_OnResume:
      REXLOG_INFO("Switch: resumed");
      focus_changed_ = true;
      break;
    case AppletHookType_OnExitRequest:
      REXLOG_INFO("Switch: exit requested");
      break;
    default:
      break;
  }
}

void SwitchWindowedAppContext::ProcessQuitRequest() {
  // Use the normal close-request path rather than terminating the loop
  // directly. Window listeners use OnClosing to stop guest, audio and GPU
  // threads; bypassing it leaves the process hanging during teardown.
  if (quit_requested_) {
    return;
  }
  quit_requested_ = true;
  const std::vector<WindowSwitch*> windows = windows_;
  for (WindowSwitch* window : windows) {
    if (IsRegistered(window)) {
      window->HandleCloseRequest();
    }
  }
  if (windows_.empty() && !HasQuitFromUIThread()) {
    QuitFromUIThread();
  }
}

bool SwitchWindowedAppContext::SetTick(std::function<void()> tick, std::chrono::milliseconds period) {
  if (!IsInUIThread() || period.count() <= 0) {
    return false;
  }
  impl_->tick = std::move(tick);
  impl_->tick_period = armNsToTicks(u64(period.count()) * 1'000'000);
  impl_->tick_due = armGetSystemTick();
  return true;
}

int SwitchWindowedAppContext::RunMainMessageLoop() {
  std::vector<WindowSwitch*> windows;  // (port 1696: its room kept from round to round)
  while (!HasQuitFromUIThread()) {
    s32 index = -1;
    // Port 1696 (host code round, 2026-12-27): the renderer's tick, 62 times a second for the whole session, came from a thread that slept,
    // woke, posted a function and woke this one. This wait ends when it is due instead: one thread woken, not two, and nothing posted.
    u64 timeout = kWaitTimeoutNs;
    if (impl_->tick) {
      const s64 left = s64(impl_->tick_due - armGetSystemTick());
      timeout = left <= 0 ? 0 : std::min<u64>(timeout, armTicksToNs(u64(left)));
    }
    if (impl_->has_display_resolution_event) {
      waitMulti(&index, timeout, waiterForUEvent(&impl_->wakeup),
                waiterForEvent(appletGetMessageEvent()),
                waiterForEvent(&impl_->display_resolution_changed));
    } else {
      waitMulti(&index, timeout, waiterForUEvent(&impl_->wakeup),
                waiterForEvent(appletGetMessageEvent()));
    }
    // Port 1696: a wait that ran out has just been told by the kernel that neither event is signalled: they are not asked once more, each
    // with a call of its own. (An event stays signalled until it is taken here: the next wait ends with it.)
    const bool told = index >= 0;
    if (told && impl_->has_display_resolution_event &&
        R_SUCCEEDED(eventWait(&impl_->display_resolution_changed, 0))) {
      // Cleared explicitly: an event that stayed signaled would turn the wait
      // above into a busy loop.
      eventClear(&impl_->display_resolution_changed);
      display_changed_ = true;
    }
    // And the same if what changed is Reverse-NX, which signals no event.
    {
      const bool docked = rex::ui::switch_saltynx::BaseMode(
          appletGetOperationMode() == AppletOperationMode_Console);
      if (!impl_->effective_seen_docked) {
        impl_->effective_seen_docked = true;
        impl_->effective_docked = docked;
      } else if (docked != impl_->effective_docked) {
        impl_->effective_docked = docked;
        REXLOG_INFO("Switch: Reverse-NX now says {}: changing the window size",
                    docked ? "docked" : "handheld");
        display_changed_ = true;
      }
    }

    // Processes every queued applet message and runs the hooks.
    if (told && !appletMainLoop()) {
      ProcessQuitRequest();
    }

    ExecutePendingFunctionsFromUIThread();
    if (impl_->tick && !HasQuitFromUIThread() && s64(armGetSystemTick() - impl_->tick_due) >= 0) {
      impl_->tick_due = armGetSystemTick() + impl_->tick_period;
      impl_->tick();
    }
    if (HasQuitFromUIThread()) {
      break;
    }

    windows.assign(windows_.begin(), windows_.end());
    if (display_changed_) {
      display_changed_ = false;
      for (WindowSwitch* window : windows) {
        if (IsRegistered(window)) {
          window->HandleDisplayModeChange();
        }
      }
    }
    if (focus_changed_) {
      focus_changed_ = false;
      const bool has_focus = appletGetFocusState() == AppletFocusState_InFocus;
      for (WindowSwitch* window : windows) {
        if (IsRegistered(window)) {
          window->HandleFocusChange(has_focus);
        }
      }
    }
    for (WindowSwitch* window : windows) {
      if (IsRegistered(window)) {
        window->HandlePendingPaint();
      }
    }
  }
  return EXIT_SUCCESS;
}

}  // namespace rex::ui

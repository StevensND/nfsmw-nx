/**
 * @file        core/system_posix.cpp
 * @brief       POSIX implementations of rex/system.h platform helpers.
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#include <cstdio>
#include <string>

#include <rex/platform.h>
#include <rex/system.h>

#if REX_PLATFORM_SWITCH
#include <switch.h>

#include <rex/cvar.h>

REXCVAR_DEFINE_BOOL(switch_error_dialogs, true, "Kernel",
                    "Switch: an error that ends the program at its start (the game folder or default.xex missing, a wrong "
                    "title update) is shown in the system's error dialog, and the program goes on when it is closed; without it "
                    "the program just closes and only the log says why. The console keeps the text in its own error log, as "
                    "after a crash. false: the log only, as before");
#endif

namespace rex {

#if REX_PLATFORM_SWITCH
// Port 1156 (Enslaved-NX, 2026-12-26): an Error message in the console's error applet (the others stay in the log). Only for a
// program that runs as an application: from firmware 10.0.0 the applet ends in a fatal error in an applet's own process
// (the homebrew menu opened from the album; libnx's applets/error.h). A failure to show it changes nothing.
static void ShowErrorApplet(std::string_view message) {
  if (!REXCVAR_GET(switch_error_dialogs)) return;
  const AppletType type = appletGetAppletType();
  if (type != AppletType_Application && type != AppletType_SystemApplication) return;
  std::string text(message.substr(0, 2047));  // the applet's buffer is 2048 bytes
  if (text.size() < message.size())           // cut: not in the middle of a UTF-8 character
    while (!text.empty() && (uint8_t(message[text.size()]) & 0xC0) == 0x80) text.pop_back();
  static ErrorApplicationConfig config;  // 4 KB of texts: not on a small stack
  if (R_SUCCEEDED(errorApplicationCreate(&config, text.c_str(), nullptr))) errorApplicationShow(&config);
}
#endif

// TODO(tomc): add linux support for showing a native message box
void ShowSimpleMessageBox(SimpleMessageBoxType type, std::string_view message) {
  const char* level = "INFO";
  switch (type) {
    case SimpleMessageBoxType::Help:
      level = "INFO";
      break;
    case SimpleMessageBoxType::Warning:
      level = "WARNING";
      break;
    case SimpleMessageBoxType::Error:
      level = "ERROR";
      break;
  }
  std::fprintf(stderr, "[%s] %.*s\n", level, static_cast<int>(message.size()), message.data());
  std::fflush(stderr);
#if REX_PLATFORM_SWITCH
  if (type == SimpleMessageBoxType::Error) ShowErrorApplet(message);
#endif
}

}  // namespace rex

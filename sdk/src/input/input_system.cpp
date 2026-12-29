/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <rex/frame_latency.h>  // banjo-nx (2026-10-19)
#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <cstdio>
#include <functional>  // port 631
#include <string>
#include <utility>  // port 631: std::move
#include <vector>

#include <rex/chrono/raw_ticks.h>  // port 1694
#include <rex/dbg.h>
#include <rex/input/device_assignment.h>
#include <rex/input/device_places.h>  // port 1472
#include <rex/input/flags.h>
#include <rex/input/input_driver.h>
#include <rex/input/input_system.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/input/nop/nop_input_driver.h>
#include <rex/input/rumble_shaper.h>  // port 543
#include <rex/input/rumble_target_rule.h>  // port 1022
#include <rex/input/rumble_test_rule.h>    // port 1570
#if REX_PLATFORM_SWITCH
#include <rex/input/switch/switch_input_driver.h>
#else
#include <rex/input/sdl/sdl_input_driver.h>
#endif
#include <rex/input/state_merge.h>
#include <rex/input/xinput/xinput_input_driver.h>
#include <rex/logging.h>

#if REX_PLATFORM_SWITCH
REXCVAR_DEFINE_STRING(input_backend, "switch", "Input", "Input backend: switch")
    .allowed({"switch"});
#else
REXCVAR_DEFINE_STRING(input_backend, "sdl", "Input", "Input backend: sdl, xinput")
    .allowed({"sdl", "xinput"});
#endif

REXCVAR_DEFINE_BOOL(guide_button, false, "Input", "Enable guide button pass-through");
// Port 552 (vivapinata-nx's 714c2232, 2026-12-04; the user there: "there's no multiplayer ... just make it so that all
// control inputs activate the same profile"): every controller feeds guest user 0 (SharedAssignment,
// rex/input/device_assignment.h MakeDeviceAssignment), so whichever one presses START is player 1 with the profile. By
// the Switch's numbering the handheld and No1 both want player 1 and the handheld wins, so a Pro Controller (or a test
// tool's virtual one) came out as player 2: "You do not have an active gamer profile". Off by default (a multiplayer
// game would lose its players 2-4); a single-player port turns it on in its own toml. Read once, at start.
// nfsmw-nx (2026-12-07): on by default here (NFSMW is single-player). In handheld mode a Mobapad C2 Lite came out as
// player 2, signed in as guest User(1) ("No has entrado con ningún perfil de jugador"), and creating a new profile did
// not get past that screen; a first-time player with no toml of their own would hit the same.
REXCVAR_DEFINE_BOOL(input_single_player, true, "Input",
                    "Every controller is player 1 (guest user 0, the profile): for single-player games. Their buttons "
                    "and sticks are merged; users 1-3 report no controller, except in the game's split screen (one "
                    "player per controller there). false: one player per controller always")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 1020 (torchlight-nx): rex/input/keystroke_repeat_rule.h; the Switch and SDL drivers.
REXCVAR_DEFINE_BOOL(input_keystroke_repeat_held, true, "Input",
                    "XInputGetKeystroke repeats a button only while it is held. false: a button let go while the game did "
                    "not ask for key events is repeated once more before its KEYUP, as before");
REXCVAR_DEFINE_STRING(input_script, "", "Input",
                      "Test automation: button presses for user 0 as 'seconds:button,...' counted from the first input "
                      "poll (buttons A B X Y START BACK UP DOWN LEFT RIGHT LB RB, LS RS the sticks pressed in), each held 0.2 s, or as long as "
                      "'@seconds' after the name says; the sticks pushed all the way with LSUP LSDOWN LSLEFT LSRIGHT "
                      "and RSUP RSDOWN RSLEFT RSRIGHT (e.g. '30:LSUP@2.5'), the triggers pulled all the way with LT RT "
                      "(e.g. '90:RT@300'). A button with '@Nr' is held for N of the game's controller reads from "
                      "the first at or after its time (at most 2 s): never missed, never carried into the next "
                      "screen (pgr3-nx). While set, user 0 always has a pad "
                      "connected (works minimized, with no controller)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(input_script_sticks, 0, "Input",
                     "Test automation with input_script (banjo-nx 2026-10-23): from this many seconds after the first "
                     "input poll, both analog sticks of user 0 wander at random (a new direction every 1.5 s, eased "
                     "between them): the left stick moves the player, the right turns the camera. 0: off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// pgr3-nx (2026-12-03, the PGO training race: tools/make_pgo_train_toml.py): which axes wander and how far.
REXCVAR_DEFINE_INT32(input_script_sticks_axes, 15, "Input",
                     "input_script_sticks: the axes that wander, a bit each (1 left x, 2 left y, 4 right x, 8 right y); "
                     "the others stay centred. 15: all four, as before (1: steering alone, for a race)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(input_script_sticks_amp, 28000, "Input",
                     "input_script_sticks: the wander's largest deflection (of 32767). 28000 as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#if !defined(__SWITCH__)
// pgr3-nx (2026-12-14, from pgr4-nx, 2026-12-13; the memory predictor's recordings): a pad driven while the game runs, by another program. The
// recorder runs at a few frames a second, so no script of seconds reaches a place on the track.
REXCVAR_DEFINE_STRING(input_live_file, "", "Input",
                      "Test automation with input_script (PC): a text file read every 20 ms, 'BUTTONS LX LY RX RY LT RT' "
                      "(the buttons as XInput's bits in hex, the sticks -32767 to 32767, the triggers 0 to 255), on top of "
                      "the script's presses for user 0. Empty: off")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#endif
// culdcept-nx (2026-11-19, a second local player for a test route: Culdcept Saga's Versus join): user 1's presses.
REXCVAR_DEFINE_STRING(input_script_p2, "", "Input",
                      "Test automation: as input_script, for user 1 (the second controller): while set, user 1 always "
                      "has a pad connected")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(input_script_p3, "", "Input",
                      "Test automation: as input_script, for user 2 (the third controller); its pad connects 2 s "
                      "before its first press")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(input_script_p4, "", "Input",
                      "Test automation: as input_script, for user 3 (the fourth controller); its pad connects 2 s "
                      "before its first press")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// renut-ultimate (2026-11-10, the user's request): on by default. The Switch driver sends the game's two motors as HD
// rumble (the heavy one on the low band at 160 Hz, the light one on the high band at 320 Hz) to the handheld Joy-Cons,
// a Joy-Con pair, a single Joy-Con or a Pro Controller, and only when the value changes (one hid IPC then); the PC's
// SDL and XInput drivers pass it to the pad. Stopped when the process exits.
REXCVAR_DEFINE_BOOL(input_rumble, true, "Input",
                    "Controller vibration: the game's own rumble (on by default). false = controllers only get zero "
                    "vibration");
// nfsmw-nx (its SDK, rebase 2026-12-02): NFSMW had vibration off by default and its app's menu reads and writes
// input_vibracion. The controllers rumble only with input_rumble AND input_vibracion, so this port stays off by
// default while the base's input_rumble keeps its meaning.
REXCVAR_DEFINE_BOOL(input_vibracion, false, "Input",
                    "Controller vibration (off by default: controllers only get zero vibration). true = the game's "
                    "rumble (input_rumble must be on too)");
// Port 1022 (smwos-nx; gracemeria-nx): rex/input/rumble_target_rule.h. Both live.
REXCVAR_DEFINE_BOOL(input_rumble_active_pad_only, true, "Input",
                    "With several controllers on one player (input_single_player) only the one last used rumbles, not also "
                    "the ones lying on the table or on the console. false: all of them, as before");
REXCVAR_DEFINE_INT32(input_rumble_intensity, 100, "Input",
                     "Strength of the game's rumble in percent, both motors, every driver: the game menu's Rumble "
                     "strength. 100: the game's own values; 0: none. With input_rumble_shaped the two strengths multiply "
                     "(input_rumble_strength is that shape's own)")
    .range(0, 100);
// Port 543 (wwe2k14-nx v1.0.1, its a79e8407 + 71c3dd35, tuned in 0906b13f; hardened): the Switch driver shapes the two
// motors into HD bands (rex/input/rumble_shaper.h) on its own thread. Off: the base's rumble path, unchanged.
REXCVAR_DEFINE_BOOL(input_rumble_shaped, false, "Input",
                    "wwe2k14-nx (Switch only, a feel not a fix): the game's two motors shaped into HD rumble: a dead "
                    "zone, a floor/cap/gamma curve, a kick on each rise, a sustain, then a fade so a held rumble goes "
                    "quiet (only changes are felt), a short release; the heavy motor favours the left hand, the light "
                    "one the right. Sent from its own thread every 8 ms while a motor is on. The input_rumble_* keys "
                    "below tune it (their defaults are WWE 2K14's 1.0.1 values). false: the two motors sent as the "
                    "low and the high band as they are, only on change")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(input_rumble_strength, 100, "Input",
                     "Port 543 (input_rumble_shaped): Rumble strength, percent (0-100), applied on top of the "
                     "floor/cap curve");
REXCVAR_DEFINE_INT32(input_rumble_floor, 10, "Input",
                     "Port 543 (input_rumble_shaped): Amplitude of the lightest motor value above the gate, "
                     "percent (light moments: steps, grapples, taunts). Higher = light moments stronger");
REXCVAR_DEFINE_INT32(input_rumble_cap, 65, "Input",
                     "Port 543 (input_rumble_shaped): Amplitude of a full motor value, percent (slams, finishers). "
                     "Higher = big hits stronger");
REXCVAR_DEFINE_INT32(input_rumble_gamma, 160, "Input",
                     "Port 543 (input_rumble_shaped): Curve from floor to cap, x100 (100 = straight line; higher = "
                     "mid values nearer the floor, lighter; lower = mid values nearer the cap, heavier)");
REXCVAR_DEFINE_INT32(input_rumble_low_hz, 160, "Input",
                     "Port 543 (input_rumble_shaped): Heavy (left) motor: low-band pitch in Hz when soft (41-626)");
REXCVAR_DEFINE_INT32(input_rumble_low_hz_hit, 120, "Input",
                     "Port 543 (input_rumble_shaped): Heavy (left) motor: low-band pitch in Hz at full strength (a "
                     "deeper thump)");
REXCVAR_DEFINE_INT32(input_rumble_high_hz, 260, "Input",
                     "Port 543 (input_rumble_shaped): Light (right) motor: high-band pitch in Hz when soft "
                     "(82-1252)");
REXCVAR_DEFINE_INT32(input_rumble_high_hz_hit, 320, "Input",
                     "Port 543 (input_rumble_shaped): Light (right) motor: high-band pitch in Hz at full strength "
                     "(brighter)");
REXCVAR_DEFINE_INT32(input_rumble_blend, 15, "Input",
                     "Port 543 (input_rumble_shaped): Percent of each motor also played in the other band (heavy "
                     "adds edge, light adds body)");
REXCVAR_DEFINE_INT32(input_rumble_other_hand, 70, "Input",
                     "Port 543 (input_rumble_shaped): Percent of the heavy motor felt in the right hand and the "
                     "light motor in the left (100 = same in both hands)");
REXCVAR_DEFINE_INT32(input_rumble_kick, 40, "Input",
                     "Port 543 (input_rumble_shaped): Extra strength on each rise, percent of the rise (hits and "
                     "slams land harder; 0 = off)");
REXCVAR_DEFINE_INT32(input_rumble_kick_ms, 80, "Input",
                     "Port 543 (input_rumble_shaped): How fast the kick fades, ms (time constant)");
REXCVAR_DEFINE_INT32(input_rumble_sustain, 60, "Input",
                     "Port 543 (input_rumble_shaped): Held rumble level relative to a hit, percent (lower = long "
                     "rumbles buzz less)");
REXCVAR_DEFINE_INT32(input_rumble_fade_ms, 450, "Input",
                     "Port 543 (input_rumble_shaped): A held rumble fades after its hit, ms (time constant): "
                     "constant rumble during play goes quiet and only changes are felt. 0 = no fade");
REXCVAR_DEFINE_INT32(input_rumble_fade_floor, 0, "Input",
                     "Port 543 (input_rumble_shaped): Where a held rumble fades to, percent of the sustain level "
                     "(0 = silent)");
REXCVAR_DEFINE_INT32(input_rumble_gate, 4, "Input",
                     "Port 543 (input_rumble_shaped): Dead zone: motor values below this percent are dropped "
                     "(raise to silence the game's low background rumble)");
REXCVAR_DEFINE_INT32(input_rumble_release_ms, 30, "Input",
                     "Port 543 (input_rumble_shaped): Fall time when the game lowers a motor, ms (0 = cut at once)");
REXCVAR_DEFINE_INT32(input_rumble_hold_ms, 1000, "Input",
                     "Port 543 (input_rumble_shaped): Let a motor go after this long without the game setting "
                     "vibration, ms (a stall or a pause that stops the game's pad updates). 0 = hold until "
                     "changed, as XInput does");
namespace rex::input {

// Port 543: the input_rumble_* keys as a tuning, every value clamped to its range (the shaper clamps again).
RumbleTuning RumbleTuningFromCvars() {
  auto pct = [](int32_t v) { return float(std::clamp(v, 0, 100)) / 100.0f; };
  auto ms = [](int32_t v) { return float(std::clamp(v, 0, 2000)); };
  RumbleTuning t;
  t.strength = ShapedGain(REXCVAR_GET(input_rumble_strength), REXCVAR_GET(input_rumble_intensity));  // port 1570: the menu's too
  t.low_hz = float(std::clamp(REXCVAR_GET(input_rumble_low_hz), 41, 626));
  t.low_hz_hit = float(std::clamp(REXCVAR_GET(input_rumble_low_hz_hit), 41, 626));
  t.high_hz = float(std::clamp(REXCVAR_GET(input_rumble_high_hz), 82, 1252));
  t.high_hz_hit = float(std::clamp(REXCVAR_GET(input_rumble_high_hz_hit), 82, 1252));
  t.blend = pct(REXCVAR_GET(input_rumble_blend));
  t.other_hand = pct(REXCVAR_GET(input_rumble_other_hand));
  t.kick = pct(REXCVAR_GET(input_rumble_kick));
  t.kick_ms = ms(REXCVAR_GET(input_rumble_kick_ms));
  t.sustain = pct(REXCVAR_GET(input_rumble_sustain));
  t.release_ms = ms(REXCVAR_GET(input_rumble_release_ms));
  t.fade_ms = ms(REXCVAR_GET(input_rumble_fade_ms));
  t.fade_floor = pct(REXCVAR_GET(input_rumble_fade_floor));
  t.gate = float(std::clamp(REXCVAR_GET(input_rumble_gate), 0, 95)) / 100.0f;
  t.floor = pct(REXCVAR_GET(input_rumble_floor));
  t.cap = pct(REXCVAR_GET(input_rumble_cap));
  t.gamma = float(std::clamp(REXCVAR_GET(input_rumble_gamma), 20, 500)) / 100.0f;
  return t;
}

uint32_t RumbleHoldMs() {
  return uint32_t(std::clamp(REXCVAR_GET(input_rumble_hold_ms), 0, 60000));
}

InputSystem::InputSystem(rex::ui::Window* window) : window_(window) {
  // Port 1472 (host code round, 2026-12-27): the users whose controller is a test script. These keys are read at start only; a text that
  // holds no press is no script either (Scripted* look at the parsed one), so this only says whom to ask.
  scripted_users_ = uint8_t((REXCVAR_GET(input_script).empty() ? 0 : 1) | (REXCVAR_GET(input_script_p2).empty() ? 0 : 2) |
                            (REXCVAR_GET(input_script_p3).empty() ? 0 : 4) | (REXCVAR_GET(input_script_p4).empty() ? 0 : 8));
}

InputSystem::~InputSystem() = default;

X_STATUS InputSystem::Setup() {
  return X_STATUS_SUCCESS;
}

void InputSystem::Shutdown() {
  std::lock_guard<std::recursive_mutex> devices_lock(devices_mutex_);  // sasrt-nx (2026-11-08): devices_mutex_
  // device_owners_ holds raw driver pointers.
  devices_.clear();
  device_owners_.clear();
  drivers_.clear();
  settled_ = false;
}

void InputSystem::AddDriver(std::unique_ptr<InputDriver> driver) {
  drivers_.push_back(std::move(driver));
  settled_ = false;
}

void InputSystem::AttachWindow(rex::ui::Window* window) {
  window_ = window;
  for (auto& driver : drivers_) {
    driver->OnWindowAvailable(window);
  }
}

void InputSystem::SetActiveCallback(std::function<bool()> callback) {
  for (auto& driver : drivers_) {
    driver->set_is_active_callback(callback);
  }
}

void InputSystem::SetDeviceAssignment(std::unique_ptr<DeviceAssignment> assignment) {
  std::lock_guard<std::recursive_mutex> devices_lock(devices_mutex_);  // sasrt-nx (2026-11-08): devices_mutex_
  assignment_ = std::move(assignment);
  if (assignment_) {
    assignment_->OnDevicesChanged(devices_);
  }
  NoteNobody();
}

// Port 1472: the callers hold devices_mutex_ (every one of them did; it was locked here once more), and the enumeration itself, 20
// times a second at most, is a function of its own.
/*
 * At most one enumeration every 50 ms.
 *
 * Stack sampling found the thread that prepares each game frame spending 5.8 % of its time
 * inside SetState (vibration), and every game call to the controller went through here:
 * three new vectors and a query to each driver, several times per frame. A controller is not
 * connected or disconnected 30 times per second; with 50 ms a new controller shows up before
 * anyone notices. The first call always enumerates.
 */
static constexpr uint64_t kRefreshTicks = rex::chrono::RawTicksOfMs(50);
inline void InputSystem::RefreshDevices() {
  const uint64_t now = rex::chrono::RawTicks();  // (port 1694: the counter as it is, not its nanoseconds)
  const uint64_t last = last_refresh_.load(std::memory_order_relaxed);
  if (last != 0 && !devices_.empty() && now - last < kRefreshTicks) [[likely]] {
    return;
  }
  last_refresh_.store(now, std::memory_order_relaxed);
  Enumerate();
}

// Port 1694 (host code round, 2026-12-27): a game asks for players 2 to 4 as often as for player 1, and mostly there is none: each such
// call took the lock, looked at the clock, had the list copied and came back with "not connected". The bit says so at once, for as long
// as the call would not have looked for new devices either.
[[gnu::always_inline]] inline bool InputSystem::Nobody(uint32_t user_index) const {
  return user_index < kMaxGuestUsers && (nobody_.load(std::memory_order_relaxed) >> user_index & 1) != 0 && !LocalMultiplayerAsked() &&
         rex::chrono::RawTicks() - last_refresh_.load(std::memory_order_relaxed) < kRefreshTicks;
}

void InputSystem::NoteNobody() {
  static_assert(kMaxGuestUsers <= 32);
  uint32_t nobody = 0;
  if (assignment_ && !devices_.empty() && !LocalMultiplayerAsked()) {
    for (uint32_t user = 0; user < kMaxGuestUsers; ++user) {
      nobody |= uint32_t(assignment_->DevicesForUser(user, user_room_).empty()) << user;
    }
  }
  nobody_.store(nobody, std::memory_order_relaxed);
}

// Port 1910 (host code round, 2026-12-28): 20 times a second every device was written into new lists, with its name and its id's text (heap
// blocks), given its player and written back, to find that nothing had changed. The drivers say now whether they have something new; when
// none has, and the last placing changed nothing, another one would change nothing either: all it reads (their lists, devices_) is the same.
[[gnu::noinline]] void InputSystem::Enumerate() {
  bool same = settled_;
  for (auto& driver : drivers_) {
    if (driver->LookForDevices()) same = false;
  }
  if (!same) [[unlikely]] PlaceDevicesAnew();
  NoteNobody();  // port 1694
  // Port 1570: here, 20 times a second, not in the calls themselves.
  if (const int32_t strength = RumbleStrength(REXCVAR_GET(input_rumble), REXCVAR_GET(input_rumble_intensity)); rumble_test_.Due(strength))
    ServeRumble(strength);
}

[[gnu::cold, gnu::noinline]] void InputSystem::PlaceDevicesAnew() {
  // Port 1472: one list with what belongs to a device beside it (there were five: devices, drivers, two of flags, the order), the
  // devices moved, not copied, from list to list.
  std::vector<SeenDevice> seen;
  std::vector<DeviceInfo> enumerated;
  for (auto& driver : drivers_) {
    enumerated.clear();
    driver->EnumerateDevices(enumerated);
    for (auto& info : enumerated) {
      seen.push_back({std::move(info), driver.get()});
    }
  }
  bool changed = PlaceDevices(seen, devices_);

  for (const auto& old : devices_) {
    bool gone = true;
    for (const SeenDevice& s : seen) gone = gone && s.info.id != old.id;
    if (gone) {
      active_devices_.Forget(old.id);
      changed = true;
    }
  }

  devices_.clear();
  device_owners_.clear();
  TakeByOrdinal(seen, [this](SeenDevice& s) {
    devices_.push_back(std::move(s.info));
    device_owners_.push_back(s.owner);
  });

  if (changed && assignment_) {
    assignment_->OnDevicesChanged(devices_);
  }
  // sa2-nx (banjo-nx 2026-10-21): drivers with per-player settings (the Switch's per-player button maps) learn each
  // device's player.
  if (changed) {
    for (auto& driver : drivers_) {
      driver->OnDevicesAssigned(devices_);
    }
  }
  settled_ = !changed;
}

// (Port 1472: the callers hold devices_mutex_.)
inline size_t InputSystem::IndexOf(DeviceId id) const {
  size_t i = 0;
  while (i < devices_.size() && devices_[i].id != id) i++;
  return i;
}

InputDriver* InputSystem::DriverForDevice(DeviceId id) const {
  const size_t i = IndexOf(id);
  return i < devices_.size() ? device_owners_[i] : nullptr;
}

namespace {
// input_script: (seconds, buttons) presses, parsed once.
struct ScriptedPress {
  double at;
  uint16_t buttons;
  double hold = 0.2;
  // katamari-nx (2026-11-01): a stick pushed all the way (axis 0-3: left x, left y, right x, right y).
  int axis = -1;
  int16_t value = 0;
  // pgr3-nx (2026-12-01): 'A@2r' holds the press for that many of the game's controller reads (GetState) from the
  // first read at or after its time, at most 2 s: a press neither missed while the game reads the pad slowly (a
  // loading screen) nor carried into the next screen by a fast one (a held A accepted by three menus in a row, the
  // emulated GPU's runs). 0: held for 'hold' seconds, as before. 'seen': the reads that have seen it.
  int reads = 0;
  mutable int seen = 0;
};
std::vector<ScriptedPress> ParseInputScript(const std::string& text);
const std::vector<ScriptedPress>& InputScript() {
  static const std::vector<ScriptedPress> presses = ParseInputScript(REXCVAR_GET(input_script));
  return presses;
}
// culdcept-nx (2026-11-19): input_script_p2, user 1's.
const std::vector<ScriptedPress>& InputScriptP2() {
  static const std::vector<ScriptedPress> presses = ParseInputScript(REXCVAR_GET(input_script_p2));
  return presses;
}
const std::vector<ScriptedPress>& InputScriptP3() {
  static const std::vector<ScriptedPress> presses = ParseInputScript(REXCVAR_GET(input_script_p3));
  return presses;
}
const std::vector<ScriptedPress>& InputScriptP4() {
  static const std::vector<ScriptedPress> presses = ParseInputScript(REXCVAR_GET(input_script_p4));
  return presses;
}
// User 1's, 2's or 3's script (input_script_p2 / _p3 / _p4); empty for any other user.
const std::vector<ScriptedPress>& InputScriptOther(uint32_t user_index) {
  static const std::vector<ScriptedPress> none;
  return user_index == 1 ? InputScriptP2() : user_index == 2 ? InputScriptP3() : user_index == 3 ? InputScriptP4() : none;
}
double ScriptSeconds();
// culdcept-nx (2026-11-19): a scripted user's pad connects 2 s before its first press (a pad switched on late).
bool ScriptOtherConnected(uint32_t user_index) {
  const auto& script = InputScriptOther(user_index);
  if (script.empty()) return false;
  double first = script.front().at;
  for (const auto& press : script) first = std::min(first, press.at);
  return ScriptSeconds() >= first - 2.0;
}
std::vector<ScriptedPress> ParseInputScript(const std::string& text) {
  {
    std::vector<ScriptedPress> out;
    size_t at = 0;
    while (at < text.size()) {
      // Port 176 (from rehatched-nx, its commit 19bf40fc): ';' and spaces separate presses too (the cvar layer keeps a
      // command-line string only up to its first comma, so a comma list scripted one press there).
      size_t end = text.find_first_of(",; ", at);
      if (end == std::string::npos) end = text.size();
      const std::string item = text.substr(at, end - at);
      at = end + 1;
      const size_t colon = item.find(':');
      if (colon == std::string::npos) continue;
      const double seconds = std::atof(item.substr(0, colon).c_str());
      std::string name = item.substr(colon + 1);
      double hold = 0.2;
      int reads = 0;
      if (const size_t hold_at = name.find('@'); hold_at != std::string::npos) {
        const std::string spec = name.substr(hold_at + 1);
        if (!spec.empty() && (spec.back() == 'r' || spec.back() == 'R')) {  // pgr3-nx: '@Nr', N controller reads
          reads = std::max(1, std::atoi(spec.c_str()));
          hold = 2.0;
        } else {
          hold = std::atof(spec.c_str());
        }
        name.resize(hold_at);
      }
      static const std::pair<const char*, uint16_t> kButtons[] = {
          {"UP", 0x0001},    {"DOWN", 0x0002}, {"LEFT", 0x0004}, {"RIGHT", 0x0008}, {"START", 0x0010},
          {"BACK", 0x0020},  {"LB", 0x0100},   {"RB", 0x0200},   {"A", 0x1000},     {"B", 0x2000},
          {"X", 0x4000},     {"Y", 0x8000},
          {"LS", 0x0040},    {"RS", 0x0080}};  // port 1024 (smwos-nx, 2026-12-26): the sticks pressed in
      for (const auto& [button, bits] : kButtons)
        if (name == button) {
          ScriptedPress press{seconds, bits, hold};
          press.reads = reads;
          out.push_back(press);
        }
      static const struct {
        const char* name;
        int axis;
        int16_t value;
      } kSticks[] = {{"LSLEFT", 0, -32767}, {"LSRIGHT", 0, 32767}, {"LSDOWN", 1, -32767}, {"LSUP", 1, 32767},
                     {"RSLEFT", 2, -32767}, {"RSRIGHT", 2, 32767}, {"RSDOWN", 3, -32767}, {"RSUP", 3, 32767},
                     // blur-nx (2026-11-11): the triggers pulled all the way (Blur accelerates with RT: the PGO run
                     // drives through a race).
                     {"LT", 4, 255},        {"RT", 5, 255}};
      for (const auto& stick : kSticks)
        if (name == stick.name) out.push_back({seconds, 0, hold, stick.axis, stick.value});
    }
    if (!out.empty()) REXLOG_INFO("input_script: {} presses scripted", out.size());
    return out;
  }
}
// Seconds since the first input poll (the script's clock).
double ScriptSeconds() {
  static const auto start = std::chrono::steady_clock::now();
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}
// banjo-nx (2026-10-23, input_script_sticks): the sticks' random wander: segment k of 1.5 s eases from target k to
// target k + 1, each target four values in [-28000, 28000] from a hash of k.
void ScriptedSticks(X_INPUT_GAMEPAD& pad) {
  static const int32_t from = REXCVAR_GET(input_script_sticks);
  if (from <= 0) return;
  const double t = ScriptSeconds() - double(from);
  if (t < 0.0) return;
  static double logged = -1.0;
  if (logged < 0.0) {
    logged = t;
    REXLOG_INFO("input_script: random stick movement from {:.1f} s", ScriptSeconds());
  }
  const uint64_t k = uint64_t(t / 1.5);
  const double f = t / 1.5 - double(k);
  const double ease = f * f * (3.0 - 2.0 * f);
  // pgr3-nx (2026-12-03): input_script_sticks_axes / _amp (the defaults: all four axes, +-28000, as before).
  static const uint32_t mask = uint32_t(REXCVAR_GET(input_script_sticks_axes)) & 15u;
  static const int64_t amp = std::clamp<int64_t>(REXCVAR_GET(input_script_sticks_amp), 0, 32767);
  auto target = [](uint64_t segment, uint32_t axis) {
    uint64_t h = (segment * 4 + axis + 1) * 0x9E3779B97F4A7C15ull;
    h ^= h >> 31;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27;
    return double(int64_t(h % uint64_t(2 * amp + 1)) - amp);
  };
  int16_t axes[4];
  for (uint32_t axis = 0; axis < 4; ++axis)
    axes[axis] = ((mask >> axis) & 1u) ? int16_t(target(k, axis) + (target(k + 1, axis) - target(k, axis)) * ease)
                                       : int16_t(0);
  pad.thumb_lx = axes[0];
  pad.thumb_ly = axes[1];
  pad.thumb_rx = axes[2];
  pad.thumb_ry = axes[3];
}
#if !defined(__SWITCH__)
// input_live_file's last good line (a line caught half written keeps the one before).
struct LivePad {
  uint32_t buttons = 0;
  int axis[6] = {};  // LX LY RX RY LT RT
};
LivePad LiveInput() {
  static const std::string path = REXCVAR_GET(input_live_file);
  static std::mutex mutex;
  static LivePad pad;
  static double read_at = -1.0;
  if (path.empty()) return {};
  std::lock_guard<std::mutex> lock(mutex);
  const double now = ScriptSeconds();
  if (read_at >= 0.0 && now - read_at < 0.02) return pad;
  read_at = now;
  if (std::FILE* f = std::fopen(path.c_str(), "r")) {
    LivePad p;
    if (std::fscanf(f, "%x %d %d %d %d %d %d", &p.buttons, &p.axis[0], &p.axis[1], &p.axis[2], &p.axis[3], &p.axis[4],
                    &p.axis[5]) == 7)
      pad = p;
    std::fclose(f);
  }
  return pad;
}
#endif
// Buttons the script holds now for user 0 (the clock starts at the first poll); culdcept-nx: or user 1's script.
// pgr3-nx (2026-12-01): 'read' is true for the game's controller read (GetState), which counts towards an '@Nr' press.
uint16_t ScriptedButtons(const std::vector<ScriptedPress>& script = InputScript(), bool read = false) {
  const double now = ScriptSeconds();
  uint16_t buttons = 0;
#if !defined(__SWITCH__)
  if (&script == &InputScript()) buttons = uint16_t(LiveInput().buttons);
#endif
  for (const ScriptedPress& press : script) {
    if (press.axis < 0 && now >= press.at && now < press.at + press.hold &&
        (press.reads == 0 || press.seen < press.reads)) {
      buttons |= press.buttons;
      if (read && press.reads > 0 && ++press.seen == press.reads)
        REXLOG_INFO("input_script: {:04X} released after {} reads, {:.0f} ms after its time", press.buttons,
                    press.reads, (now - press.at) * 1000.0);
      static double logged = -1.0;
      if (logged != press.at) {
        logged = press.at;
        REXLOG_INFO("input_script: pressing {:04X} at {:.1f} s", press.buttons, now);
      }
    }
  }
  return buttons;
}
// The scripted stick pushes held now (katamari-nx, 2026-11-01); true when one is.
bool ScriptedStickPushes(X_INPUT_GAMEPAD& pad, const std::vector<ScriptedPress>& script = InputScript()) {
  const double now = ScriptSeconds();
  bool any = false;
#if !defined(__SWITCH__)
  if (&script == &InputScript()) {
    const LivePad live = LiveInput();
    for (int v : live.axis) any |= v != 0;
    if (any) {
      pad.thumb_lx = int16_t(live.axis[0]);
      pad.thumb_ly = int16_t(live.axis[1]);
      pad.thumb_rx = int16_t(live.axis[2]);
      pad.thumb_ry = int16_t(live.axis[3]);
      pad.left_trigger = uint8_t(live.axis[4]);
      pad.right_trigger = uint8_t(live.axis[5]);
    }
  }
#endif
  for (const ScriptedPress& press : script) {
    if (press.axis < 0 || now < press.at || now >= press.at + press.hold) continue;
    switch (press.axis) {
      case 0: pad.thumb_lx = press.value; break;
      case 1: pad.thumb_ly = press.value; break;
      case 2: pad.thumb_rx = press.value; break;
      case 3: pad.thumb_ry = press.value; break;
      case 4: pad.left_trigger = uint8_t(press.value); break;  // blur-nx (2026-11-11): LT
      default: pad.right_trigger = uint8_t(press.value); break;  // blur-nx: RT
    }
    any = true;
  }
  return any;
}

// Port 1472: the scripts' answers to the calls below, each in a function of its own (they were inside the calls the game makes every
// frame). true: the script answered (result); false: this user has none.
[[gnu::cold, gnu::noinline]] bool ScriptedCapabilities(uint32_t user_index, X_INPUT_CAPABILITIES* out_caps) {
  if (out_caps && ((user_index == 0 && !InputScript().empty()) ||
                   ScriptOtherConnected(user_index))) {  // input_script (_p2, _p3): a standard pad
    std::memset(out_caps, 0, sizeof(*out_caps));
    out_caps->type = 0x01;      // XINPUT_DEVTYPE_GAMEPAD
    out_caps->sub_type = 0x01;  // XINPUT_DEVSUBTYPE_GAMEPAD
    out_caps->gamepad.buttons = 0xF3FF;
    out_caps->gamepad.left_trigger = 0xFF;
    out_caps->gamepad.right_trigger = 0xFF;
    return true;
  }
  return false;
}

[[gnu::cold, gnu::noinline]] bool ScriptedState(uint32_t user_index, X_INPUT_STATE* out_state, X_RESULT& result) {
  if (user_index == 0 && !InputScript().empty()) {  // input_script: only the scripted presses
    const uint16_t buttons = ScriptedButtons(InputScript(), true);
    static uint32_t packet = 1;
    static uint16_t last = 0;
    if (buttons != last) {
      last = buttons;
      ++packet;
    }
    if (out_state) {
      std::memset(out_state, 0, sizeof(*out_state));
      out_state->packet_number = packet;
      out_state->gamepad.buttons = buttons;
      ScriptedSticks(out_state->gamepad);  // banjo-nx (2026-10-23)
      static bool was_pushed = false;
      const bool pushed = ScriptedStickPushes(out_state->gamepad);
      if (REXCVAR_GET(input_script_sticks) > 0 || pushed || was_pushed)
        out_state->packet_number = ++packet;  // the sticks change at every read (and once more on release)
      was_pushed = pushed;
    }
    return result = X_ERROR_SUCCESS, true;
  }
  if (user_index >= 1 && user_index <= 3 && !InputScriptOther(user_index).empty()) {  // culdcept-nx: _p2-_p4
    if (!ScriptOtherConnected(user_index)) return result = X_ERROR_DEVICE_NOT_CONNECTED, true;
    const uint16_t buttons = ScriptedButtons(InputScriptOther(user_index), true);
    static uint32_t packets[4] = {1, 1, 1, 1};
    static uint16_t lasts[4] = {};
    if (buttons != lasts[user_index]) {
      lasts[user_index] = buttons;
      ++packets[user_index];
    }
    if (out_state) {
      std::memset(out_state, 0, sizeof(*out_state));
      out_state->packet_number = packets[user_index];
      out_state->gamepad.buttons = buttons;
      static bool was_pushed[4] = {};
      const bool pushed = ScriptedStickPushes(out_state->gamepad, InputScriptOther(user_index));
      if (pushed || was_pushed[user_index]) out_state->packet_number = ++packets[user_index];
      was_pushed[user_index] = pushed;
    }
    return result = X_ERROR_SUCCESS, true;
  }
  return false;
}

[[gnu::cold, gnu::noinline]] bool ScriptedKeystroke(uint32_t user_index, X_INPUT_KEYSTROKE* out_keystroke, X_RESULT& result) {
  // kanelynch-nx (2026-12-06): input_script_p2 (_p3, _p4) give key events too, for their user (Kane & Lynch's co-op:
  // "press START on a 2nd controller" reads key events from any controller).
  const bool scripted_other = user_index >= 1 && user_index <= 3 && !InputScriptOther(user_index).empty();
  if (((user_index == 0 || user_index == 0xFF) && !InputScript().empty()) || scripted_other) {
    // input_script: menus read key events; one down / up event per change of the scripted buttons.
    static uint16_t reported_by_user[4] = {};
    uint16_t& reported = reported_by_user[scripted_other ? user_index : 0];
    if (scripted_other && !ScriptOtherConnected(user_index)) return result = X_ERROR_DEVICE_NOT_CONNECTED, true;
    const uint16_t buttons = scripted_other ? ScriptedButtons(InputScriptOther(user_index)) : ScriptedButtons();
    const uint16_t changed = uint16_t(buttons ^ reported);
    if (!changed) return result = X_ERROR_EMPTY, true;
    static const std::pair<uint16_t, uint16_t> kKeys[] = {
        {0x1000, 0x5800}, {0x2000, 0x5801}, {0x4000, 0x5802}, {0x8000, 0x5803}, {0x0200, 0x5804},
        {0x0100, 0x5805}, {0x0001, 0x5810}, {0x0002, 0x5811}, {0x0004, 0x5812}, {0x0008, 0x5813},
        {0x0010, 0x5814}, {0x0020, 0x5815}, {0x0040, 0x5816}, {0x0080, 0x5817}};  // port 1024: LS, RS
    for (const auto& [bit, virtual_key] : kKeys) {
      if (!(changed & bit)) continue;
      reported = uint16_t(reported ^ bit);
      if (out_keystroke) {
        std::memset(out_keystroke, 0, sizeof(*out_keystroke));
        out_keystroke->virtual_key = virtual_key;
        out_keystroke->flags = (buttons & bit) ? 0x0001 : 0x0002;  // XINPUT_KEYSTROKE_KEYDOWN / KEYUP
        out_keystroke->user_index = static_cast<uint8_t>(scripted_other ? user_index : 0);
      }
      return result = X_ERROR_SUCCESS, true;
    }
    reported = buttons;
    return result = X_ERROR_EMPTY, true;
  }
  return false;
}
}  // namespace

X_RESULT InputSystem::GetCapabilities(uint32_t user_index, uint32_t flags,
                                      X_INPUT_CAPABILITIES* out_caps) {
  SCOPE_profile_cpu_f("hid");
  if (Scripted(user_index) && ScriptedCapabilities(user_index, out_caps)) [[unlikely]] {
    return X_ERROR_SUCCESS;
  }
  if (!out_caps || Nobody(user_index) || !assignment_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  std::lock_guard<std::recursive_mutex> devices_lock(devices_mutex_);  // sasrt-nx (2026-11-08): devices_mutex_
  RefreshDevices();
  const std::span<const DeviceId> ids = user_ids_ = assignment_->DevicesForUser(user_index, user_room_);
  if (ids.empty()) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // Prefer the pad in hand, so button glyphs follow it rather than whichever
  // device enumerated first.
  DeviceId chosen = active_devices_.Active(user_index);
  if (std::find(ids.begin(), ids.end(), chosen) == ids.end()) {
    chosen = ids.front();
  }

  auto* driver = DriverForDevice(chosen);
  if (!driver) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  return driver->GetDeviceCapabilities(chosen, flags, out_caps);
}

// hexic2-nx (2026-11-04; ilomilo-nx 2026-11-25 took it): has this user a controller now? No read of it, so the
// input-latency probes in GetState stay on the game's reads (xam_guest_signin_on_connect, kernel/xam/xam_user.cpp).
bool InputSystem::IsUserConnected(uint32_t user_index) {
  if (user_index != 0 && Scripted(user_index) && !InputScriptOther(user_index).empty()) [[unlikely]] {
    return ScriptOtherConnected(user_index);
  }
  if (!assignment_) {
    return false;
  }
  std::lock_guard<std::recursive_mutex> devices_lock(devices_mutex_);
  RefreshDevices();
  const std::span<const DeviceId> ids = user_ids_ = assignment_->DevicesForUser(user_index, user_room_);
  return !ids.empty();
}

// Port 631 (nier-nx c9c10752, 2026-12-08; LoLrD/nier-nx): an app's filter of the controller state the game reads (nier-nx
// moves its options into the game's own Options menu and takes the buttons there). Called after every successful
// GetState with the user index and the state, which it may change. None set (the default): nothing, as before.
namespace {
std::function<void(uint32_t, X_INPUT_STATE*)>& StateFilter() {
  static std::function<void(uint32_t, X_INPUT_STATE*)> filter;
  return filter;
}
constinit bool g_state_filter_set = false;  // port 1472: asked first, without the static's guard
}  // namespace

void SetStateFilter(std::function<void(uint32_t user_index, X_INPUT_STATE* state)> filter) {
  StateFilter() = std::move(filter);
  g_state_filter_set = bool(StateFilter());
}

inline X_RESULT InputSystem::ReadState(uint32_t user_index, X_INPUT_STATE* out_state) {
  SCOPE_profile_cpu_f("hid");
  // banjo-nx (2026-10-19, input latency): the late input delay (first read after a Swap) and the latency probe.
  rex::latency::InputRead();
  if (X_RESULT scripted; Scripted(user_index) && ScriptedState(user_index, out_state, scripted)) [[unlikely]] {
    return scripted;
  }
  if (Nobody(user_index) || !assignment_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  std::lock_guard<std::recursive_mutex> devices_lock(devices_mutex_);  // sasrt-nx (2026-11-08): devices_mutex_
  RefreshDevices();
  const std::span<const DeviceId> ids = user_ids_ = assignment_->DevicesForUser(user_index, user_room_);

  const DeviceId hand_before = active_devices_.Active(user_index);  // port 1022
  X_INPUT_STATE merged = {};
  bool any = false;
  for (DeviceId id : ids) {
    auto* driver = DriverForDevice(id);
    if (!driver || (any && driver->always_idle())) {  // port 1472: nothing to merge (InputDriver::always_idle)
      continue;
    }
    X_INPUT_STATE state = {};
    if (driver->GetDeviceState(id, &state) != X_ERROR_SUCCESS) {
      continue;
    }
    active_devices_.Observe(user_index, id, state.gamepad);
    if (!any) {
      merged = state;
      any = true;
    } else {
      MergeInto(merged, state);
    }
  }
  // Port 1022: another controller in hand while the game's last rumble goes on: it moves over (the one put down stops).
  if (user_index < last_vibration_.size() && ids.size() > 1 && active_devices_.Active(user_index) != hand_before &&
      REXCVAR_GET(input_rumble_active_pad_only)) {
    if (X_INPUT_VIBRATION last = last_vibration_[user_index]; last.left_motor_speed != 0 || last.right_motor_speed != 0) {
      SetState(user_index, &last);  // (ids may be gone from here on)
    }
  }

  if (!any) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  if (out_state) {
    *out_state = merged;
  }
  return X_ERROR_SUCCESS;
}

X_RESULT InputSystem::GetState(uint32_t user_index, X_INPUT_STATE* out_state) {
  const X_RESULT result = ReadState(user_index, out_state);
  if (g_state_filter_set && result == X_ERROR_SUCCESS && out_state) [[unlikely]]  // port 631
    StateFilter()(user_index, out_state);
  return result;
}

// Port 1570: with input_rumble_shaped the Switch driver's shaper applies the strength (RumbleTuningFromCvars), so SetState does not.
static bool StrengthInShaper() {
#if REX_PLATFORM_SWITCH
  return REXCVAR_GET(input_rumble_shaped);
#else
  return false;
#endif
}

// Port 1570 (rumble_test_rule.h): from Enumerate, before the call that enumerated asks for its user's devices (user_ids_ is free).
[[gnu::cold, gnu::noinline]] void InputSystem::ServeRumble(int32_t strength) {
  if (serving_rumble_ || !assignment_ || devices_.empty()) return;  // (SetState below enumerates again when this took long)
  serving_rumble_ = true;
  // The menu takes the buttons of every controller: the one pressed last is the one that changes the strength.
  for (uint32_t user = 0; rumble_test_.menu_open() && user < kMaxGuestUsers; ++user) {
    user_ids_ = assignment_->DevicesForUser(user, user_room_);
    for (DeviceId id : user_ids_) {
      InputDriver* const driver = DriverForDevice(id);
      if (driver && !IsNeutral(driver->DeviceInput(id))) menu_pad_ = id, menu_user_ = user;
    }
  }
  const bool gone = menu_pad_ != DeviceId::kInvalid && IndexOf(menu_pad_) == devices_.size();
  if (gone) menu_pad_ = DeviceId::kInvalid;
  const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  const bool was_running = rumble_test_.Running();
  const RumbleTest::Step step = rumble_test_.Advance(now, strength, gone ? RumbleTest::kNobody : menu_user_);
  if (gone) menu_user_ = 0;
  // Each user's own last values once more, through SetState: it gives them the new strength, or puts the test in their place, or ends it.
  for (uint32_t user = 0; user < last_vibration_.size(); ++user) {
    X_INPUT_VIBRATION last = last_vibration_[user];
    const bool rumbles = last.left_motor_speed != 0 || last.right_motor_speed != 0;
    if (rumble_test_.On(user) || step.ended == user || (step.strength_changed && rumbles)) SetState(user, &last);
  }
  if (step.began != RumbleTest::kNobody) {
    REXLOG_INFO("input: rumble test for the menu at {} % (player {})", strength, step.began + 1);
  } else if (was_running && !rumble_test_.Running()) {
    REXLOG_INFO("input: rumble test over");
  }
  serving_rumble_ = false;
}

[[gnu::cold, gnu::noinline]] X_RESULT InputSystem::BuzzForMenu(uint32_t user_index) {
  const int32_t strength = RumbleStrength(REXCVAR_GET(input_rumble), REXCVAR_GET(input_rumble_intensity));
  const int32_t scale = strength > 0 && StrengthInShaper() ? 100 : strength;
  X_INPUT_VIBRATION still{}, buzz{};
  buzz.left_motor_speed = ScaleMotor(RumbleTest::kHeavy, scale);
  buzz.right_motor_speed = ScaleMotor(RumbleTest::kLight, scale);
  const uint32_t ms = rumble_test_.LeftMs(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                              std::chrono::steady_clock::now().time_since_epoch()).count());
  // Only the controller in the menu's use; none known (the PC's keyboard works the menu): as SetState chooses.
  const auto mine = [this](DeviceId id) { return std::find(user_ids_.begin(), user_ids_.end(), id) != user_ids_.end(); };
  const DeviceId hand = mine(menu_pad_) ? menu_pad_ : active_devices_.Active(user_index);
  const bool hand_known = mine(hand);
  bool any_pad = false, any_synthetic = false;
  X_RESULT result = X_ERROR_DEVICE_NOT_CONNECTED;
  for (DeviceId id : user_ids_) {
    const size_t i = IndexOf(id);
    if (i == devices_.size()) continue;
    if (devices_[i].synthetic) {  // (it has no motors; the game is answered as by SetState)
      any_synthetic = true;
      continue;
    }
    const X_RESULT sent = !hand_known || id == hand ? device_owners_[i]->TestDeviceVibration(id, &buzz, ms)
                                                    : device_owners_[i]->SetDeviceVibration(id, &still);
    if (!any_pad || result != X_ERROR_SUCCESS) result = sent;
    any_pad = true;
  }
  return !any_pad && any_synthetic ? X_ERROR_SUCCESS : result;
}

X_RESULT InputSystem::SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) {
  SCOPE_profile_cpu_f("hid");
  if (!assignment_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  std::lock_guard<std::recursive_mutex> devices_lock(devices_mutex_);  // sasrt-nx (2026-11-08): devices_mutex_
  RefreshDevices();
  const std::span<const DeviceId> ids = user_ids_ = assignment_->DevicesForUser(user_index, user_room_);

  // Every pad on this user belongs to the same player: the one in hand buzzes (port 1022; all of them before).
  // Only pads decide the result: synthetic devices accept any vibration and
  // would otherwise report success for a pad that never rumbled.
  bool any_pad = false;
  bool any_synthetic = false;
  bool pad_rumbled = false;
  X_RESULT pad_error = X_ERROR_DEVICE_NOT_CONNECTED;
  // input_rumble = false: the game still sees its call serviced, but the controllers only
  // receive zero vibration.
  X_INPUT_VIBRATION no_rumble{};
  if (!REXCVAR_GET(input_rumble) || !REXCVAR_GET(input_vibracion)) {  // nfsmw-nx: both must be on
    vibration = &no_rumble;
  }
  // Port 1022: the game's own values kept for a change of hands; the strength; which controller is in hand.
  if (vibration && user_index < last_vibration_.size()) last_vibration_[user_index] = *vibration;
  if (rumble_test_.On(user_index)) [[unlikely]] return BuzzForMenu(user_index);  // port 1570: the game's value waits until it is over
  X_INPUT_VIBRATION scaled{};
  if (const int32_t percent = REXCVAR_GET(input_rumble_intensity); vibration && percent < 100 && !StrengthInShaper()) {
    scaled.left_motor_speed = ScaleMotor(vibration->left_motor_speed, percent);
    scaled.right_motor_speed = ScaleMotor(vibration->right_motor_speed, percent);
    vibration = &scaled;
  }
  const bool active_only = REXCVAR_GET(input_rumble_active_pad_only);
  const DeviceId hand = active_devices_.Active(user_index);
  size_t real_pads = 0;
  bool hand_known = false;
  for (DeviceId id : ids) {
    const size_t i = IndexOf(id);
    if (i == devices_.size() || devices_[i].synthetic) continue;
    ++real_pads;
    hand_known |= id == hand;
  }
  for (DeviceId id : ids) {
    const size_t i = IndexOf(id);
    if (i == devices_.size()) {
      continue;
    }
    InputDriver* const driver = device_owners_[i];
    const bool synthetic = devices_[i].synthetic;
    const bool rumbles = synthetic || PadRumbles(active_only, real_pads, hand_known, id == hand);
    X_RESULT result = driver->SetDeviceVibration(id, rumbles ? vibration : &no_rumble);
    if (synthetic) {
      any_synthetic = true;
      continue;
    }
    any_pad = true;
    if (result == X_ERROR_SUCCESS) {
      pad_rumbled = true;
    } else {
      pad_error = result;
    }
  }
  if (any_pad) {
    return pad_rumbled ? X_ERROR_SUCCESS : pad_error;
  }
  return any_synthetic ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT InputSystem::GetKeystroke(uint32_t user_index, uint32_t flags,
                                   X_INPUT_KEYSTROKE* out_keystroke) {
  SCOPE_profile_cpu_f("hid");
  if (X_RESULT scripted; Scripted(user_index == 0xFF ? 0 : user_index) &&
                         ScriptedKeystroke(user_index, out_keystroke, scripted)) [[unlikely]] {
    return scripted;
  }
  if (Nobody(user_index) || !assignment_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  std::lock_guard<std::recursive_mutex> devices_lock(devices_mutex_);  // sasrt-nx (2026-11-08): devices_mutex_
  RefreshDevices();
  const std::span<const DeviceId> ids = user_ids_ = assignment_->DevicesForUser(user_index, user_room_);

  bool any_connected = false;
  for (DeviceId id : ids) {
    auto* driver = DriverForDevice(id);
    if (!driver) {
      continue;
    }
    X_RESULT result = driver->GetDeviceKeystroke(id, flags, out_keystroke);
    if (result == X_ERROR_SUCCESS) {
      out_keystroke->user_index = static_cast<uint8_t>(user_index);
      return result;
    }
    if (result != X_ERROR_DEVICE_NOT_CONNECTED) {
      any_connected = true;
    }
  }
  return any_connected ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
}

std::unique_ptr<InputSystem> CreateDefaultInputSystem(bool tool_mode) {
  auto input = std::make_unique<InputSystem>(nullptr);

  if (!tool_mode) {
#if REX_PLATFORM_WIN32
    if (REXCVAR_GET(input_backend) == "xinput") {
      auto xinput_driver = std::make_unique<xinput::XinputInputDriver>(nullptr, 0);
      if (xinput_driver->Setup() == X_STATUS_SUCCESS) {
        input->AddDriver(std::move(xinput_driver));
      }
    }
#endif

#if REX_PLATFORM_SWITCH
    if (REXCVAR_GET(input_backend) == "switch") {
      auto switch_driver = std::make_unique<nx::SwitchInputDriver>(nullptr, 0);
      if (switch_driver->Setup() == X_STATUS_SUCCESS) {
        input->AddDriver(std::move(switch_driver));
      }
    }
#else
    if (REXCVAR_GET(input_backend) == "sdl") {
      auto sdl_driver = std::make_unique<sdl::SDLInputDriver>(nullptr, 0);
      if (sdl_driver->Setup() == X_STATUS_SUCCESS) {
        input->AddDriver(std::move(sdl_driver));
      }
    }
#endif

    // MnK driver (keyboard/mouse -> controller emulation)
    auto mnk_driver = std::make_unique<mnk::MnkInputDriver>(nullptr, 0);
    if (mnk_driver->Setup() == X_STATUS_SUCCESS) {
      input->AddDriver(std::move(mnk_driver));
    }
  }

  // NOP driver (primary in tool mode, fallback otherwise)
  uint8_t nop_index = tool_mode ? 0 : 1;
  input->AddDriver(std::make_unique<nop::NopInputDriver>(nullptr, nop_index));
  // Port 552: input_single_player picks the policy (MakeDeviceAssignment, the one place).
  const bool single_player = REXCVAR_GET(input_single_player);
  if (single_player) {
    REXLOG_INFO("[input] input_single_player: every controller is player 1 (guest user 0); users 1-3 report none");
  }
  // Port 1025 (nfsmw-nx): split per controller while the app says so (SetLocalMultiplayerQuery); the assignment is the input
  // system's own, so the pointer outlives it.
  InputSystem* const system = input.get();
  input->SetDeviceAssignment(MakeDeviceAssignment(
      single_player, [system] { return system->DeviceInHand(0); },
      [](bool split, uint32_t first) {
        if (split) {
          REXLOG_INFO("[input] local multiplayer: one player per controller; controller {} is player 1", first + 1);
        } else {
          REXLOG_INFO("[input] single player again: every controller is player 1");
        }
      }));
  return input;
}

}  // namespace rex::input

/**
 * @file        input/switch/switch_input_driver.cpp
 * @brief       Input driver for Nintendo Switch pads through libnx HID
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <rex/input/switch/button_map_rule.h>  // port 1471
#include <rex/input/switch/combo_also.h>  // port 934
#include <rex/input/switch/combo_shoulder_rule.h>  // port 1024
#include <rex/input/switch/grace_rule.h>  // port 1023
#include <rex/input/switch/latch_rule.h>  // port 1021
#include <rex/input/switch/poll_reuse_rule.h>  // port 1027
#include <rex/input/switch/minus_hold_rule.h>  // port 1124
#include <rex/input/switch/sideways_joycon.h>  // port 1312
#include <rex/input/switch/slot_numbers.h>  // port 806
#include <rex/input/switch/switch_input_driver.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>  // port 195: input_stick_deadzone
#include <chrono>  // sasrt-nx (2026-11-03, input_switch_disconnect_grace_ms; port 52)
#include <cstdio>
#include <cstring>
#include <vector>
#include <string>
#include <tuple>
#include <atomic>
#include <condition_variable>  // blur-nx (2026-11-17, audit #6): the rumble thread
#include <mutex>

#include <rex/chrono/clock.h>
#include <rex/frame_latency.h>  // port 695: input_switch_latch_presses (the frame)
#include <rex/input/keystroke_repeat_rule.h>  // port 1020
#include <rex/input/right_stick_throttle_rule.h>  // port 540
#include <rex/input/stick_response_rule.h>  // port 1247
#include <rex/input/stick_outer_ring.h>  // port 1026
#include <rex/input/switch/switch_pairing_plan.h>  // port 694
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/virtual_key.h>
#include <rex/input/rumble_shaper.h>  // port 543
#include <rex/input/rumble_target_rule.h>  // port 1570: ScaleMotor
#include <rex/input/rumble_test_rule.h>    // port 1570

#include <arm_neon.h>
#include <switch.h>

// banjo-nx (2026-10-21, the user's request "copy SA2"): this file is sa2-nx's driver as of 2026-10-20 (credit:
// sa2-nx): per-player button maps (input_p1_* / input_p2_*), the Xbox 360 layout by position by default, the
// handheld and players No1-No4 as separate controllers, single Joy-Cons held sideways and the controller applet
// (L+R+ZR). Banjo's previous driver merged the handheld with No1 and went by letter.

// Face buttons. By position (the default since 2026-10-07, 's choice): as on the Xbox 360 pad the game was
// made for, the bottom button (B on Switch controllers) acts as A, the right one (A) as B, the left one (Y) as X and
// the top one (X) as Y. false = by letter (the Switch's A acts as A), as in other Switch games. It applies at once;
// the settings menu reads it too (window_switch.cpp). input_p1_* ... input_p4_* below override single buttons.
// nfsmw-nx (2026-12-02): by letter by default, as the 287 was.
REXCVAR_DEFINE_BOOL(input_xbox_layout, false, "Input",
                    "Face buttons by position, as on an Xbox 360 pad (the bottom button, B, acts as A). "
                    "false = by letter: the Switch's A acts as A");

// Remapping, per player: which Switch buttons press each Xbox 360 button, read at start (renut.toml sections
// [input_p1] to [input_p4]: a = "B, ZR" there is input_p1_a). Empty = the default (the layout above for A/B/X/Y; for
// the rest, the button in the same place). A comma-separated list of: A B X Y L R ZL ZR PLUS MINUS LSTICK RSTICK UP
// DOWN LEFT RIGHT SL SR, or NONE. Players 3 and 4 have their own maps (port 55, from feedingfrenzy2-nx's SDK, which
// had them from peggle2-nx; before, player 1's map served them). Single Joy-Cons held sideways name their
// four face buttons by the place they take there (the right one is A, the bottom one B, the top one X, the left one Y),
// as two-handed controllers do.
#define REX_INPUT_MAP_CVARS(P, WHO)                                                                                 \
  REXCVAR_DEFINE_STRING(input_##P##_a, "", "Input", WHO ": Switch buttons for the Xbox A button (empty = default)"); \
  REXCVAR_DEFINE_STRING(input_##P##_b, "", "Input", WHO ": Switch buttons for the Xbox B button");                  \
  REXCVAR_DEFINE_STRING(input_##P##_x, "", "Input", WHO ": Switch buttons for the Xbox X button");                  \
  REXCVAR_DEFINE_STRING(input_##P##_y, "", "Input", WHO ": Switch buttons for the Xbox Y button");                  \
  REXCVAR_DEFINE_STRING(input_##P##_lb, "", "Input", WHO ": Switch buttons for the left bumper (default L)");       \
  REXCVAR_DEFINE_STRING(input_##P##_rb, "", "Input", WHO ": Switch buttons for the right bumper (default R)");      \
  REXCVAR_DEFINE_STRING(input_##P##_lt, "", "Input", WHO ": Switch buttons for the left trigger (default ZL)");     \
  REXCVAR_DEFINE_STRING(input_##P##_rt, "", "Input", WHO ": Switch buttons for the right trigger (default ZR)");    \
  REXCVAR_DEFINE_STRING(input_##P##_start, "", "Input", WHO ": Switch buttons for Start (default PLUS)");           \
  REXCVAR_DEFINE_STRING(input_##P##_back, "", "Input", WHO ": Switch buttons for Back (default MINUS)");            \
  REXCVAR_DEFINE_STRING(input_##P##_ls, "", "Input", WHO ": Switch buttons for the left stick click (LSTICK)");     \
  REXCVAR_DEFINE_STRING(input_##P##_rs, "", "Input", WHO ": Switch buttons for the right stick click (RSTICK)");    \
  REXCVAR_DEFINE_STRING(input_##P##_up, "", "Input", WHO ": Switch buttons for D-pad up (default UP)");             \
  REXCVAR_DEFINE_STRING(input_##P##_down, "", "Input", WHO ": Switch buttons for D-pad down (default DOWN)");       \
  REXCVAR_DEFINE_STRING(input_##P##_left, "", "Input", WHO ": Switch buttons for D-pad left (default LEFT)");       \
  REXCVAR_DEFINE_STRING(input_##P##_right, "", "Input", WHO ": Switch buttons for D-pad right (default RIGHT)")
REX_INPUT_MAP_CVARS(p1, "Player 1");
REX_INPUT_MAP_CVARS(p2, "Player 2");
REX_INPUT_MAP_CVARS(p3, "Player 3");
REX_INPUT_MAP_CVARS(p4, "Player 4");
#undef REX_INPUT_MAP_CVARS

// blur-nx (2026-11-18): the game menu's buttons (DispatchMenuShortcuts), and the gate in Poll follows them.
REXCVAR_DEFINE_STRING(input_menu_combo, "L+R+RIGHT", "Input",  // nfsmw-nx (2026-12-19): was A+B+X+Y+L+R
                      "The Switch buttons that open the game menu, held together: two or more of A B X Y L R ZL ZR PLUS "
                      "MINUS LSTICK RSTICK UP DOWN LEFT RIGHT SL SR, joined by + (for example \"L+R+MINUS\"). A name "
                      "not known, or a single button, keeps L+R+RIGHT; empty: no game menu. While two or more of its L, R, ZL and ZR are "
                      "held, its other buttons do not reach the game");
// Port 560 (me2a-nx v1.0.2,  there): the SDK's
// developer windows on L+R and the D-pad can be turned off, for a game that uses L and R with the D-pad (the windows
// opened mid-game). The game menu (input_menu_combo) and the L+R+ZL / ZR and L3+R3 shortcuts are not changed.
// Port 715 (2026-12-11): OFF by default, and L+R+ZL's A/B lap below too. A player's build opens
// the game menu (input_menu_combo, A+B+X+Y+L+R) and, on L+R+ZR, the system's controller applet (pairing a second
// player: the game menu has no other way there). true in a toml: the developer windows on L+R and the D-pad, as before.
// nfsmw-nx (2026-12-11, 2026-12-19): ON in NFSMW: L+R+Up is the debug overlay (the other three directions are not the SDK's here).
REXCVAR_DEFINE_BOOL(input_lr_dpad_menus, true, "Input",
                    "L+R with a D-pad direction opens the SDK's developer windows (debug overlay, settings, log, "
                    "achievements; development). false (the default): they do not open; the game menu's combo opens "
                    "the game menu")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 621 (f3-nx v1.0.0, YottaImoto/F3NX 5c276b60, its switch_input_driver.cpp; its player: the log console opened on
// L+R+Down): for a player build, with input_lr_dpad_menus = false, L+R+ZL's GPU A/B test lap (a development tool) can go
// too, and the achievements list keeps a combination of its own, ZL+ZR+Right (clear of Ultrahand's ZL+ZR+Down; once per
// press, the buttons still reach the game). Both as before by default.
REXCVAR_DEFINE_BOOL(input_lr_zl_ab_lap, false, "Input",  // (port 715: off by default)
                    "L+R+ZL starts the GPU A/B test lap (development). false (the default): L+R+ZL goes to the game "
                    "only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 934 (mua2-nx d16a208d, 2026-12-08): a second set of
// buttons that opens the game menu too, in the same form; empty: none (the default). While it is held its buttons do not
// reach the game, and one of them pressed alone is held back from the game for input_menu_combo_also_wait_ms in case the
// rest follows (+ is a game's pause: pressed a frame before -, it paused the game as the menu opened).
REXCVAR_DEFINE_STRING(input_menu_combo_also, "", "Input",
                      "A second set of Switch buttons that also opens the game menu, held together, in "
                      "input_menu_combo's form (for example \"PLUS+MINUS\"); empty: none. Read at start");
REXCVAR_DEFINE_INT32(input_menu_combo_also_wait_ms, 80, "Input",
                     "One button of input_menu_combo_also pressed alone reaches the game this many ms late (0: at "
                     "once), so pressing the combo's buttons a little apart does not also press them in the game")
    .range(0, 250);
// Port 1124 (smwos-nx, 2026-12-26,  there).
REXCVAR_DEFINE_INT32(input_minus_hold_ms, 0, "Input",
                     "- held alone for this many milliseconds opens the game menu at the row game_menu_jump_row names (600 is "
                     "comfortable). 0 (the default): off, because a short press of - then reaches the game only when it is let "
                     "go, and Back held down is no longer the game's")
    .range(0, 3000);
// Port 806 (tekken6-nx, 2026-12-12, a player: after undocking, the console's own Joy-Cons were seen but did nothing in the game):
// the handheld and No1 are both player 1 (input_switch_player_numbers), and the one that held it keeps it, so the pad
// used on the TV stayed player 1 and the handheld became player 2. With this on, in handheld mode with the handheld pad
// connected, the handheld is player 1 and No1-No3 are players 2-4 (docked the handheld pad is not connected: as before).
REXCVAR_DEFINE_BOOL(input_handheld_player_one, false, "Input",
                    "In handheld mode with the console's own Joy-Cons attached, they are player 1 and the wireless "
                    "controllers No1-No3 players 2-4. false: the handheld and No1 are both player 1 (the one that "
                    "held it keeps it), as before");
// Port 807 (tekken6-nx, 2026-12-12, a player: L / R / ZL / ZR mapped to combos, and mashing them opened the controller
// screen over the fight): L+R+ZR's controller applet can be turned off (the game menu's Controllers row is not in the base).
REXCVAR_DEFINE_BOOL(input_lr_zr_controllers, true, "Input",
                    "L+R+ZR (ZR let go) opens the system's controller applet. false: L+R+ZR goes to the game only")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(input_achievements_zl_zr_right, false, "Input",
                    "ZL+ZR+Right opens the achievements list (F7), once per press; the buttons still reach the game "
                    "(f3-nx: with input_lr_dpad_menus = false, the list keeps a combination)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// asura-nx (v1.0.0): while the whole game-menu combo is held, none of its buttons reach the game (a combo with fewer than
// two of L, R, ZL and ZR, PLUS+MINUS for example, reached it while it opened the menu). false: only blur-nx's shoulder
// rule below, as before.
// Port 1027 (BAO-NX): rex/input/switch/poll_reuse_rule.h. Every XInputGetState reads the pad, the maps and the menu combos;
// Unreal Engine 3 asks all four pads twice, many times a frame.
REXCVAR_DEFINE_INT32(input_poll_reuse_us, 0, "Input",
                     "Within one frame, a controller read this many microseconds after the last one gets the same answer "
                     "without reading the pad again (HID has a new sample every 5 to 8 ms). 0 (the default): always a new "
                     "read; off because the input can be that much older. Not with input_switch_latch_presses")
    .range(0, 8000);
// Port 1024 (nfsmw-nx): rex/input/switch/combo_shoulder_rule.h.
// nfsmw-nx (2026-12-18; port 1024 is this game's): on, R changes Most Wanted's camera each time the menu is opened.
REXCVAR_DEFINE_BOOL(input_menu_combo_hide_shoulder, true, "Input",
                    "The shoulder or trigger that completes the ones of input_menu_combo (L held, then R) does not reach the "
                    "game until it is let go, so opening the menu does not press it there. Off: with a combo of L+R+... a "
                    "game would never get LB and RB held together, which many use");
REXCVAR_DEFINE_BOOL(asura_input_menu_combo_whole_hidden, true, "Input",
                    "While every button of input_menu_combo is held, none of them reach the game (asura-nx). false: "
                    "only the shoulder rule (two or more of L, R, ZL, ZR held first), as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Single Joy-Cons (one per player, for multiplayer) are held sideways: the system is told so (it then turns the
// stick for that grip), and the four buttons under the player's right thumb become the face buttons. SL and SR are
// the triggers (ZL / ZR; port 1312: or the shoulders, input_joycon_sideways_shoulders), the minus or plus button is
// Start, the stick is the left stick. false = held upright (the system's default; no remapping).
// blur-nx (2026-11-18, the game menu): both apply at once (Poll reads them; the hold type is told again on a change).
REXCVAR_DEFINE_BOOL(input_joycon_sideways, true, "Input",
                    "Single Joy-Cons are held sideways, one per player (face buttons, stick and SL/SR turned "
                    "accordingly)");
// Port 1312 (PES18-NX, JohnJames29, 2026-12-27): rex/input/switch/sideways_joycon.h.
REXCVAR_DEFINE_BOOL(input_joycon_sideways_shoulders, false, "Input",
                    "With input_joycon_sideways: SL and SR are the shoulders (LB / RB), the Joy-Con's own L or R the left trigger and "
                    "its ZL or ZR the right one. OFF: SL and SR are the triggers, as before, for games that need no LB or RB from a "
                    "single Joy-Con; a game that does turns it on");
// futari-nx (2026-10-22, guwange-nx's fix): the horizontal hold type turns the buttons' meaning for the system's own
// menus, but padGetStickPos still gives the stick as the Joy-Con is built (up = towards its L / R button). The stick
// is turned a quarter here.
REXCVAR_DEFINE_BOOL(input_joycon_sideways_stick, true, "Input",
                    "With input_joycon_sideways: a single Joy-Con's stick turned a quarter for the sideways grip (left "
                    "Joy-Con: its top points left; right Joy-Con: its top points right); false = as the Joy-Con "
                    "reports it");
// Port 540 (pgr3-nx, its 2026-12-03 hand-off; hardened): the right stick pushed right is the right trigger, as far as it
// is pushed (the Switch's ZR is digital: full or nothing), for a racing game whose throttle is a trigger. The game then
// gets a centred right stick (its camera). Off by default: it takes the camera off the right stick.
// Live (the game menu's row).
REXCVAR_DEFINE_BOOL(input_right_stick_throttle, false, "Input",
                    "The right stick pushed right is the right trigger (RT), as far as it is pushed: all the way is the "
                    "whole trigger, halfway half (a 6 % dead zone at the centre); the game then gets no right stick. ZR "
                    "still gives the whole trigger. Applied at once (the game menu's row)");
// sasrt-nx (2026-11-03; port 52): a pad HID reports absent for a moment (a Bluetooth hiccup, a style change) reached the
// game as a disconnect at once, and Sonic Transformed stops a race for it about once a race; shipped games wait before
// they say so.
// renut-ultimate (2026-11-20, port 195): S4ep1-nx's of 2026-11-15 (github.com/FurryLilManChild/S4ep1-nx, GPL-3.0). The
// driver passes the sticks through raw and the game applies its own dead zone; this adds one on top for worn sticks that
// drift. Radial, rescaled so full tilt stays full. Read live. 0 (the default): the game's own only, as before.
REXCVAR_DEFINE_INT32(input_stick_deadzone, 0, "Input",
                     "The Switch's controllers: an extra stick dead zone in percent of full tilt (0 = none, the "
                     "game's own only; 10 or 20 for drifting sticks). Radial, rescaled so full tilt stays full")
    .range(0, 50);
// Port 1247 (nfsmw-nx, StevensND and RandomTask-1, 2026-12-26): each stick's
// response (rex/input/stick_response_rule.h). Live: the game menu's Sticks tab writes them. The defaults leave the sticks as they are.
// nfsmw-nx (2026-12-13): the left stick's defaults are the menu's Responsive (0.06 / 0.22), as the user played it.
REXCVAR_DEFINE_DOUBLE(input_left_stick_deadzone, 0.06, "Input",
                      "Left stick: the part of its travel around the centre that gives nothing (0.06 is 6 %), for a stick that "
                      "drifts. 0: the game's own dead zone only")
    .range(0.0, 0.5);
REXCVAR_DEFINE_DOUBLE(input_left_stick_anti_deadzone, 0.22, "Input",
                      "Left stick: what the game sees as soon as the stick leaves the dead zone. Near the game's own dead zone "
                      "(0.2 to 0.25 in many games) small pushes count. 0: none")
    .range(0.0, 0.9);
REXCVAR_DEFINE_DOUBLE(input_left_stick_outer_deadzone, 0.0, "Input",
                      "Left stick: the part of its travel at the edge that already counts as fully pushed, for a stick that no "
                      "longer gets there. 0: none")
    .range(0.0, 0.5);
REXCVAR_DEFINE_DOUBLE(input_left_stick_curve, 1.0, "Input",
                      "Left stick: its response over the travel. 1: even; above 1: finer near the centre; below 1: quicker there")
    .range(0.2, 4.0);
REXCVAR_DEFINE_DOUBLE(input_right_stick_deadzone, 0.0, "Input",
                      "Right stick: the part of its travel around the centre that gives nothing (0.06 is 6 %), for a stick that "
                      "drifts. 0: the game's own dead zone only")
    .range(0.0, 0.5);
REXCVAR_DEFINE_DOUBLE(input_right_stick_anti_deadzone, 0.0, "Input",
                      "Right stick: what the game sees as soon as the stick leaves the dead zone. Near the game's own dead zone "
                      "(0.2 to 0.25 in many games) small pushes count. 0: none")
    .range(0.0, 0.9);
REXCVAR_DEFINE_DOUBLE(input_right_stick_outer_deadzone, 0.0, "Input",
                      "Right stick: the part of its travel at the edge that already counts as fully pushed, for a stick that no "
                      "longer gets there. 0: none")
    .range(0.0, 0.5);
REXCVAR_DEFINE_DOUBLE(input_right_stick_curve, 1.0, "Input",
                      "Right stick: its response over the travel. 1: even; above 1: finer near the centre; below 1: quicker there")
    .range(0.2, 4.0);
// Port 1026 (Street12-NX, JohnJames29): rex/input/stick_outer_ring.h. Live, nothing by default (FIFA Street: 88).
REXCVAR_DEFINE_INT32(input_stick_outer_ring_pct, 100, "Input",
                     "The Switch's controllers: this much of a stick's full tilt is already full (85 to 90 for sticks whose "
                     "rim stops short), the direction unchanged; before input_stick_deadzone. 100: as the controller says")
    .range(50, 100);
REXCVAR_DEFINE_INT32(input_switch_disconnect_grace_ms, 1000, "Input",
                     "A controller HID reports as not connected is kept, with its last state (then untouched: "
                     "input_switch_grace_hold_ms), for this long before "
                     "the game is told it is gone (a Bluetooth hiccup or a layout change clears in well under a "
                     "second); a controller that connects meanwhile (the handheld's Joy-Cons taken off, a new pad) ends "
                     "it at once. 0: reported at once, as before");
// Port 1023 (spongebob-nx, kanelynch-nx): rex/input/switch/grace_rule.h.
REXCVAR_DEFINE_INT32(input_switch_grace_hold_ms, 100, "Input",
                     "Within input_switch_disconnect_grace_ms: how long an absent controller keeps its last buttons and "
                     "sticks; then it reads as one nobody touches (a held stick no longer walks on). 0: untouched at once; "
                     "10000: its last state for the whole time, as before")
    .range(0, 10000);
// ilomilo-nx (2026-11-25, the user's console: in ilomilo's multiplayer player 1's controller was "not signed in", player
// 2's could start it): by connection order, a controller that connected or woke after another was a later player than
// its lights say, and only player 1 has the profile.
REXCVAR_DEFINE_BOOL(input_switch_player_numbers, true, "Input",
                    "The Switch's controllers are the players the Switch numbers them (the handheld and No1 player 1, "
                    "No2 player 2, ...: the number on the controller's lights, which the controller applet changes), "
                    "whenever they connected. false: by connection order (the first to connect is player 1), as before");
// Port 748 (blacklight_reswitch, 2026-12-11; for scripted console runs): in handheld mode the console's own controls are
// player 1 and a remote-control virtual controller (No1) player 2, which a game that takes one player ignores.
REXCVAR_DEFINE_BOOL(input_switch_handheld_last, false, "Input",
                    "Test runs: the handheld's controls do not claim player 1 (input_switch_player_numbers), so the "
                    "controller numbered No1 (a remote-control virtual one) is player 1. false: both are player 1, as "
                    "the Switch numbers them");
// Port 694 (Street12-NX v0.91.0, 2026-12-05; github.com/JohnJames29/Street12-NX, GPL-3.0; its "automatic controller pairing",
// which mirrors WOTW-NX's rules): the console mode (handheld, tabletop, docked) decides which slots are players and how the
// system's controller applet is asked. OFF here (a behaviour change for every game: the handheld pad is ignored when docked,
// the wireless pads are players 1-4 there and 2-4 beside the handheld, and the applet opens by itself when the last
// controller is gone); Street12-NX turns it on in its toml.
REXCVAR_DEFINE_BOOL(input_switch_pairing_plan, false, "Input",
                    "Controller pairing by console mode: docked or on a table the handheld pad is not a player and No1-No4 "
                    "are players 1-4; in handheld mode the handheld is player 1 and No1-No3 are 2-4. The controller applet "
                    "(L+R+ZR) is asked for one player alone in handheld mode and for the wireless slots left otherwise, "
                    "takes over the controllers already connected, and the pads are neutral until its buttons are let go. "
                    "With no controller connected after one was (or after leaving handheld mode) the applet opens by itself "
                    "(at most every 5 s). false: the base's own: the handheld pad always a player, an applet for 0-4 players, "
                    "no automatic applet. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 2052 (brazuca-nx, xsaja, 2026-12-28): what port 694's plan does after its applet, for the base's own applet as well.
REXCVAR_DEFINE_BOOL(input_applet_release, true, "Input",
                    "After the system's controller applet (L+R+ZR) has closed, the face buttons, PLUS, MINUS, ZL and ZR reach the game only once all "
                    "are let go: the press that closed the applet is not the game's. false: it is, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// Port 695 (Street12-NX v0.91.0, 2026-12-05, the user there: missed inputs in fake shots and skill moves): the game reads the
// pads once or a few times a frame (33 ms at 30 fps) and sees only the buttons held at that moment; HID keeps the controller's
// samples of the last few dozen ms, so a press made and let go between two reads (a quick tap) was never seen, nor a right-stick
// flick pushed and let go between them. OFF here: the game sees what the console's own XInput would (the state at each read).
REXCVAR_DEFINE_BOOL(input_switch_latch_presses, false, "Input",
                    "A button pressed and let go between two of the game's reads (HID keeps the samples between them) is "
                    "reported held until the next frame, and a right-stick flick let go between them at its furthest, so a "
                    "quick tap or flick is never lost at 30 fps. false: only the state at each read, as before. Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

// Route recording for unattended test runs: the game's own pad input, written and played back here.
// MINUS on pad 1 marks the start (and, while recording, the end), so the load time before the route does not
// matter; the game does not see MINUS while either is set. Lines: "ms<TAB>npad buttons (hex)<TAB>lx ly rx ry".
REXCVAR_DEFINE_STRING(input_record, "", "Input",
                      "Record pad 1 to this file (e.g. sdmc:/switch/banjo-nx/route.tsv) between two MINUS presses");
REXCVAR_DEFINE_STRING(input_play, "", "Input",
                      "Play this recorded file (input_record) back as pad 1, starting at the next MINUS press");

// S4ep2-XBLA-nx (its ab828155, after its 0.5.1): the frame capture button (both sticks in, L3 + R3), set by the app with
// s4ep2_capture_combo (app/src/renut_app.h); null: the combo is not looked at.
void (*rex_switch_capture_combo)() = nullptr;
// nfsmw (2026-12-17): the music player, set by the app (nfsmw_musica_propia.cpp): ZR + Right calls it with 1 (next
// song), ZR + Left with 2 (previous), ZR + Down with 3 (pause or resume), once per press; null: not looked at.
void (*rex_switch_music_combo)(int action) = nullptr;
// nfsmw (2026-12-19): the new version's dialog (nfsmw_actualizacion.cpp): L + R + Down, once per press; null: not looked at.
void (*rex_switch_update_combo)() = nullptr;
// nfsmw (2026-12-27): the cheat menu (nfsmw_trucos.cpp): L + R + Left, once per press; null: not looked at.
void (*rex_switch_cheat_combo)() = nullptr;

REXCVAR_DECLARE(bool, input_rumble_shaped);  // input_system.cpp (port 543)
REXCVAR_DECLARE(int32_t, input_rumble_intensity);  // input_system.cpp (ports 1022 and 1570)
REXCVAR_DECLARE(bool, input_keystroke_repeat_held);  // input_system.cpp (port 1020)

namespace rex::ui {
// rex/ui/overlay/debug_overlay.h (not included here because it pulls in ImGui).
bool DebugOverlayOpen();
bool GameInputBlocked();  // rex/ui/imgui_dialog.h, which pulls it in too (port 1124)
}  // namespace rex::ui

namespace rex::input::nx {

namespace {

constexpr int16_t kThumbThreshold = 0x4E00;
constexpr uint8_t kTriggerThreshold = 0x1F;
constexpr uint32_t kRepeatDelayMs = 400;
constexpr uint32_t kRepeatRateMs = 100;

// Low byte of a DeviceId is the slot, the upper half a per-run connection
// counter, so a pad that reconnects never gets an id it had before.
constexpr uint64_t kDeviceIdTag = 0x4E5800;  // "NX"

// Which Switch buttons press each Xbox 360 button: per player (1 to 4), one table per face-button layout
// (input_xbox_layout), that player's overrides (input_p1_* ... input_p4_*) applied to both. Built at Setup, and again
// when the game menu changes a map (RebuildButtonMaps, blur-nx 2026-11-18).
struct ButtonTable {
  std::array<uint64_t, 16> buttons{};  // per XInput button bit (X_INPUT_GAMEPAD_*: bit i)
  uint64_t left_trigger = 0, right_trigger = 0;
  uint64_t named = 0;  // port 1312: the buttons the player's own entries name (SidewaysForMap)
};
// Port 1471 (host code round, 2026-12-27): what Poll reads: the same tables turned round (rex/input/switch/button_map_rule.h), whole
// sets that never change once they are published. Poll locked a mutex and copied its player's 144 bytes at every read. A set the game
// menu replaced stays (4 KB for each change of a button there): a Poll on another thread may still look at it.
using ButtonMaps = std::array<std::array<rex::input::switchpad::ButtonMap, 2>, 4>;  // [player 1 to 4][0 by letter, 1 by position]
constinit ButtonMaps g_no_maps{};  // before Setup
constinit std::atomic<const ButtonMaps*> g_maps{&g_no_maps};

constexpr int BitIndex(uint16_t bit) { return std::countr_zero(bit); }

// One name of input_pN_*: the Switch buttons it stands for (0 for NONE), false when unknown.
bool SwitchButtonByName(std::string name, uint64_t& out) {
  for (char& c : name) c = char(std::toupper(static_cast<unsigned char>(c)));
  static const std::pair<const char*, uint64_t> kNames[] = {
      {"A", HidNpadButton_A},          {"B", HidNpadButton_B},          {"X", HidNpadButton_X},
      {"Y", HidNpadButton_Y},          {"L", HidNpadButton_L},          {"R", HidNpadButton_R},
      {"ZL", HidNpadButton_ZL},        {"ZR", HidNpadButton_ZR},        {"PLUS", HidNpadButton_Plus},
      {"+", HidNpadButton_Plus},       {"MINUS", HidNpadButton_Minus},  {"-", HidNpadButton_Minus},
      {"LSTICK", HidNpadButton_StickL}, {"L3", HidNpadButton_StickL},  {"RSTICK", HidNpadButton_StickR},
      {"R3", HidNpadButton_StickR},    {"UP", HidNpadButton_Up},        {"DOWN", HidNpadButton_Down},
      {"LEFT", HidNpadButton_Left},    {"RIGHT", HidNpadButton_Right},  {"SL", HidNpadButton_AnySL},
      {"SR", HidNpadButton_AnySR},     {"NONE", 0},
  };
  for (const auto& [n, mask] : kNames)
    if (name == n) {
      out = mask;
      return true;
    }
  return false;
}

// "A, ZR" -> their buttons; false (and logged) when a name is unknown, then the default stays.
bool ParseButtonList(const char* cvar, const std::string& list, uint64_t& out) {
  uint64_t mask = 0;
  std::string token;
  auto flush = [&]() {
    if (token.empty()) return true;
    uint64_t m = 0;
    if (!SwitchButtonByName(token, m)) {
      REXLOG_WARN("{}: unknown Switch button \"{}\" (A B X Y L R ZL ZR PLUS MINUS LSTICK RSTICK UP DOWN LEFT RIGHT "
                  "SL SR NONE); the default is kept",
                  cvar, token);
      return false;
    }
    mask |= m;
    token.clear();
    return true;
  };
  for (char c : list) {
    if (c == ',' || c == ';' || c == '|' || c == ' ' || c == '\t') {
      if (!flush()) return false;
    } else {
      token += c;
    }
  }
  if (!flush()) return false;
  out = mask;
  return true;
}

void BuildButtonTables() {
  std::array<std::array<ButtonTable, 2>, 4> tables;  // blur-nx (2026-11-18): built aside, then swapped in
  for (auto& player : tables) {
    for (int layout = 0; layout < 2; ++layout) {
      ButtonTable& t = player[layout];
      t = {};
      const bool by_position = layout == 1;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_A)] = by_position ? HidNpadButton_B : HidNpadButton_A;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_B)] = by_position ? HidNpadButton_A : HidNpadButton_B;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_X)] = by_position ? HidNpadButton_Y : HidNpadButton_X;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_Y)] = by_position ? HidNpadButton_X : HidNpadButton_Y;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_DPAD_UP)] = HidNpadButton_Up;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_DPAD_DOWN)] = HidNpadButton_Down;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_DPAD_LEFT)] = HidNpadButton_Left;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_DPAD_RIGHT)] = HidNpadButton_Right;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_START)] = HidNpadButton_Plus;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_BACK)] = HidNpadButton_Minus;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_LEFT_SHOULDER)] = HidNpadButton_L;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_RIGHT_SHOULDER)] = HidNpadButton_R;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_LEFT_THUMB)] = HidNpadButton_StickL;
      t.buttons[BitIndex(X_INPUT_GAMEPAD_RIGHT_THUMB)] = HidNpadButton_StickR;
      t.left_trigger = HidNpadButton_ZL;
      t.right_trigger = HidNpadButton_ZR;
    }
  }
  // The overrides: the same in both layouts, since they name Switch buttons.
  struct Override {
    const char* name;
    std::string value;
    int bit;  // XInput bit index; -1 / -2 = left / right trigger
  };
#define REX_INPUT_OVERRIDES(P)                                                                      \
  {                                                                                                 \
    {"input_" #P "_a", REXCVAR_GET(input_##P##_a), BitIndex(X_INPUT_GAMEPAD_A)},                  \
    {"input_" #P "_b", REXCVAR_GET(input_##P##_b), BitIndex(X_INPUT_GAMEPAD_B)},                  \
    {"input_" #P "_x", REXCVAR_GET(input_##P##_x), BitIndex(X_INPUT_GAMEPAD_X)},                  \
    {"input_" #P "_y", REXCVAR_GET(input_##P##_y), BitIndex(X_INPUT_GAMEPAD_Y)},                  \
    {"input_" #P "_lb", REXCVAR_GET(input_##P##_lb), BitIndex(X_INPUT_GAMEPAD_LEFT_SHOULDER)},    \
    {"input_" #P "_rb", REXCVAR_GET(input_##P##_rb), BitIndex(X_INPUT_GAMEPAD_RIGHT_SHOULDER)},   \
    {"input_" #P "_lt", REXCVAR_GET(input_##P##_lt), -1},                                         \
    {"input_" #P "_rt", REXCVAR_GET(input_##P##_rt), -2},                                         \
    {"input_" #P "_start", REXCVAR_GET(input_##P##_start), BitIndex(X_INPUT_GAMEPAD_START)},      \
    {"input_" #P "_back", REXCVAR_GET(input_##P##_back), BitIndex(X_INPUT_GAMEPAD_BACK)},         \
    {"input_" #P "_ls", REXCVAR_GET(input_##P##_ls), BitIndex(X_INPUT_GAMEPAD_LEFT_THUMB)},       \
    {"input_" #P "_rs", REXCVAR_GET(input_##P##_rs), BitIndex(X_INPUT_GAMEPAD_RIGHT_THUMB)},      \
    {"input_" #P "_up", REXCVAR_GET(input_##P##_up), BitIndex(X_INPUT_GAMEPAD_DPAD_UP)},          \
    {"input_" #P "_down", REXCVAR_GET(input_##P##_down), BitIndex(X_INPUT_GAMEPAD_DPAD_DOWN)},    \
    {"input_" #P "_left", REXCVAR_GET(input_##P##_left), BitIndex(X_INPUT_GAMEPAD_DPAD_LEFT)},    \
    {"input_" #P "_right", REXCVAR_GET(input_##P##_right), BitIndex(X_INPUT_GAMEPAD_DPAD_RIGHT)}, \
  }
  const Override overrides[4][16] = {REX_INPUT_OVERRIDES(p1), REX_INPUT_OVERRIDES(p2), REX_INPUT_OVERRIDES(p3),
                                     REX_INPUT_OVERRIDES(p4)};
#undef REX_INPUT_OVERRIDES
  for (size_t player = 0; player < tables.size(); ++player) {
    for (const Override& o : overrides[player]) {
      if (o.value.empty()) continue;
      uint64_t mask = 0;
      if (!ParseButtonList(o.name, o.value, mask)) continue;
      for (ButtonTable& t : tables[player]) {
        t.named |= mask;  // port 1312
        if (o.bit == -1) t.left_trigger = mask;
        else if (o.bit == -2) t.right_trigger = mask;
        else t.buttons[o.bit] = mask;
      }
      REXLOG_INFO("{} = {}", o.name, o.value);
    }
  }
  ButtonMaps* const maps = new ButtonMaps;  // port 1471: see g_maps
  for (size_t player = 0; player < tables.size(); ++player) {
    for (size_t layout = 0; layout < tables[player].size(); ++layout) {
      const ButtonTable& t = tables[player][layout];
      rex::input::switchpad::ButtonMap& map = (*maps)[player][layout];
      map.named = t.named;  // port 1312
      for (int i = 0; i < 16; ++i) map.Add(t.buttons[i], 1u << i);
      map.Add(t.left_trigger, map.kLeftTrigger);
      map.Add(t.right_trigger, map.kRightTrigger);
    }
  }
  g_maps.store(maps, std::memory_order_release);
}

// blur-nx (2026-11-18): the game menu's buttons (input_menu_combo; SetGameMenuCombo): 0 until Setup sets them.
std::atomic<uint64_t> g_game_menu_combo{0};
// Port 934 (mua2-nx): input_menu_combo_also's buttons (0: none).
std::atomic<uint64_t> g_game_menu_combo_also{0};
// Port 1471: three keys that are read at start only (kInitOnly), kept by Setup: Poll and DispatchMenuShortcuts asked a static's guard each time.
constinit bool g_whole_combo_hidden = true;    // asura_input_menu_combo_whole_hidden (asura-nx)
constinit bool g_lr_dpad_menus = false;        // input_lr_dpad_menus (port 560)
constinit bool g_achievements_combo = false;   // input_achievements_zl_zr_right (port 621)

// "A+B+X+Y+L+R" -> their buttons; 0 when a name is unknown or there are fewer than two.
uint64_t ParseMenuCombo(const std::string& text) {
  uint64_t mask = 0;
  std::string token;
  int count = 0;
  bool bad = false;
  auto flush = [&]() {
    if (token.empty()) return;
    uint64_t m = 0;
    if (!SwitchButtonByName(token, m) || m == 0) bad = true;
    mask |= m;
    ++count;
    token.clear();
  };
  for (char c : text) {
    if (c == '+' || c == ',' || c == ' ' || c == '\t')
      flush();
    else
      token += c;
  }
  flush();
  return bad || count < 2 || std::popcount(mask) < 2 ? 0 : mask;
}

// Port 1312: the presses of a single Joy-Con held sideways are in rex/input/switch/sideways_joycon.h (moved, tested on the PC).
static_assert(switchpad::kPadA == HidNpadButton_A && switchpad::kPadB == HidNpadButton_B && switchpad::kPadX == HidNpadButton_X &&
              switchpad::kPadY == HidNpadButton_Y && switchpad::kPadStickL == HidNpadButton_StickL &&
              switchpad::kPadStickR == HidNpadButton_StickR && switchpad::kPadL == HidNpadButton_L &&
              switchpad::kPadR == HidNpadButton_R && switchpad::kPadZL == HidNpadButton_ZL && switchpad::kPadZR == HidNpadButton_ZR &&
              switchpad::kPadPlus == HidNpadButton_Plus && switchpad::kPadMinus == HidNpadButton_Minus &&
              switchpad::kPadLeft == HidNpadButton_Left && switchpad::kPadUp == HidNpadButton_Up &&
              switchpad::kPadRight == HidNpadButton_Right && switchpad::kPadDown == HidNpadButton_Down &&
              switchpad::kPadLeftSL == HidNpadButton_LeftSL && switchpad::kPadLeftSR == HidNpadButton_LeftSR &&
              switchpad::kPadRightSL == HidNpadButton_RightSL && switchpad::kPadRightSR == HidNpadButton_RightSR);

// The order of this list is also the order in which events are sent if
// multiple buttons change at once. Same table as the SDL driver.
constexpr std::array<rex::ui::VirtualKey, 34> kVkLookup = {
    // 00 - True buttons from xinput button field
    rex::ui::VirtualKey::kXInputPadDpadUp,
    rex::ui::VirtualKey::kXInputPadDpadDown,
    rex::ui::VirtualKey::kXInputPadDpadLeft,
    rex::ui::VirtualKey::kXInputPadDpadRight,
    rex::ui::VirtualKey::kXInputPadStart,
    rex::ui::VirtualKey::kXInputPadBack,
    rex::ui::VirtualKey::kXInputPadLThumbPress,
    rex::ui::VirtualKey::kXInputPadRThumbPress,
    rex::ui::VirtualKey::kXInputPadLShoulder,
    rex::ui::VirtualKey::kXInputPadRShoulder,
    rex::ui::VirtualKey::kNone, /* Guide has no VK */
    rex::ui::VirtualKey::kNone, /* Unknown */
    rex::ui::VirtualKey::kXInputPadA,
    rex::ui::VirtualKey::kXInputPadB,
    rex::ui::VirtualKey::kXInputPadX,
    rex::ui::VirtualKey::kXInputPadY,
    // 16 - Fake buttons generated from analog inputs
    rex::ui::VirtualKey::kXInputPadLTrigger,
    rex::ui::VirtualKey::kXInputPadRTrigger,
    // 18
    rex::ui::VirtualKey::kXInputPadLThumbUp,
    rex::ui::VirtualKey::kXInputPadLThumbDown,
    rex::ui::VirtualKey::kXInputPadLThumbRight,
    rex::ui::VirtualKey::kXInputPadLThumbLeft,
    rex::ui::VirtualKey::kXInputPadLThumbUpLeft,
    rex::ui::VirtualKey::kXInputPadLThumbUpRight,
    rex::ui::VirtualKey::kXInputPadLThumbDownRight,
    rex::ui::VirtualKey::kXInputPadLThumbDownLeft,
    // 26
    rex::ui::VirtualKey::kXInputPadRThumbUp,
    rex::ui::VirtualKey::kXInputPadRThumbDown,
    rex::ui::VirtualKey::kXInputPadRThumbRight,
    rex::ui::VirtualKey::kXInputPadRThumbLeft,
    rex::ui::VirtualKey::kXInputPadRThumbUpLeft,
    rex::ui::VirtualKey::kXInputPadRThumbUpRight,
    rex::ui::VirtualKey::kXInputPadRThumbDownRight,
    rex::ui::VirtualKey::kXInputPadRThumbDownLeft,
};

enum class RepeatState {
  kIdle,       // no buttons pressed or repeating has ended
  kWaiting,    // a button is held and the delay is awaited
  kRepeating,  // actively repeating at a rate
};

int16_t ClampStickAxis(s32 value) {
  return static_cast<int16_t>(std::clamp<s32>(value, INT16_MIN, INT16_MAX));
}

// Check if the analog inputs exceed their thresholds to become a button press
// and build the bitfield.
uint64_t AnalogToKeyfield(const X_INPUT_GAMEPAD& gamepad) {
  uint64_t f = 0;

  f |= static_cast<uint64_t>(gamepad.left_trigger > kTriggerThreshold) << 16;
  f |= static_cast<uint64_t>(gamepad.right_trigger > kTriggerThreshold) << 17;

  auto thumb_x = static_cast<int16_t>(gamepad.thumb_lx);
  auto thumb_y = static_cast<int16_t>(gamepad.thumb_ly);
  for (size_t i = 0; i <= 8; i = i + 8) {
    uint64_t u = thumb_y > kThumbThreshold;
    uint64_t d = thumb_y < ~kThumbThreshold;
    uint64_t r = thumb_x > kThumbThreshold;
    uint64_t l = thumb_x < ~kThumbThreshold;
    if (u && l) {
      u = l = 0;
      f |= uint64_t(1) << (22 + i);
    }
    if (u && r) {
      u = r = 0;
      f |= uint64_t(1) << (23 + i);
    }
    if (d && r) {
      d = r = 0;
      f |= uint64_t(1) << (24 + i);
    }
    if (d && l) {
      d = l = 0;
      f |= uint64_t(1) << (25 + i);
    }
    f |= u << (18 + i);
    f |= d << (19 + i);
    f |= r << (20 + i);
    f |= l << (21 + i);

    thumb_x = static_cast<int16_t>(gamepad.thumb_rx);
    thumb_y = static_cast<int16_t>(gamepad.thumb_ry);
  }
  return f;
}

// Port 1471 (host code round, 2026-12-27): Poll runs at every one of the game's controller calls, several times a frame, and carried
// each option, test tool and change of controllers in its own body (10.9 KB, a frame of 1.3 KB). What a poll of a controller that is
// simply there does not need is in functions of its own now, called only when it is needed: the same code in the same order.
int64_t SteadyNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
[[gnu::noinline]] int64_t SteadyMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The pad's values on their way through Poll.
struct PadSample {
  uint64_t held;
  HidAnalogStickState left, right;
};

// A key event of the SDK's menus, on the UI thread when there is one: each creates or destroys an ImGui menu, and the UI thread
// draws them continuously while any is open. From this game thread a menu could be deleted in the middle of its Draw.
[[gnu::cold, gnu::noinline]] void PressMenuKey(rex::ui::Window* window, rex::ui::VirtualKey vk) {
  auto press = [vk] {
    rex::ui::KeyEvent keystroke(nullptr, vk, 1, false, false, false, false, false);
    rex::ui::ProcessKeyEvent(keystroke);
  };
  if (!window || !window->app_context().CallInUIThread(press)) {
    press();
  }
}
[[gnu::cold, gnu::noinline]] void LogMenuShortcut(const char* what) { REXLOG_INFO("menu shortcut: {}", what); }

}  // namespace

// Port 694: the driver Setup made (none before, none after the destructor), for rex_input_show_controller_applet. An app
// asks for the system's controller applet through it (Street12-NX: when its Select Sides screen opens).
namespace {
std::atomic<SwitchInputDriver*> g_rex_switch_input_driver{nullptr};
// Port 695: input_switch_latch_presses's counts (the log, every 10 s at most).
std::atomic<uint64_t> g_latched_taps{0}, g_latched_flicks{0};
}  // namespace
extern "C" void rex_input_show_controller_applet() {
  if (SwitchInputDriver* driver = g_rex_switch_input_driver.load(std::memory_order_acquire))
    driver->RequestControllerApplet();
}
static_assert(rex::input::switchpad::kNoNumber == rex::input::DeviceInfo::kNoPlayerNumber);  // port 806

// (Port 1471: what every poll reads and writes first, on two cache lines; it was spread over six.)
struct alignas(64) SwitchInputDriver::Slot {
  HidNpadIdType npad_id = HidNpadIdType_No1;
  PadState pad{};
  bool connected = false;
  bool state_changed = false;
  bool is_active = true;
  // Port 694 (input_switch_pairing_plan): after the controller applet closed, the face buttons, PLUS, MINUS, ZL and ZR
  // do not reach the game until all are let go (the applet's own presses must not become the game's).
  bool wait_applet_release = false;
  int64_t applet_closed_seen = 0;  // port 2052: applet_closed_ns_ as this slot last saw it
  bool sets_on = false;  // port 1471: see OtherSets
  // The guest player this controller is (0 = player 1), as the input system assigned it (OnDevicesAssigned): picks
  // the button table (each of players 1 to 4 its own map; port 55).
  uint32_t ordinal = 0;
  DeviceId id = DeviceId::kInvalid;
  X_INPUT_STATE state{};
  /*
   * One bit per menu shortcut, so it fires only on press and not while held.
   * See DispatchMenuShortcuts.
   */
  uint64_t menu_shortcuts = 0;
  // Port 206 (sims3-nx's): ZL and ZR seen during the current L+R hold (the two trigger shortcuts below).
  uint64_t trigger_seen = 0;
  // sasrt-nx (2026-11-03, input_switch_disconnect_grace_ms; port 52): when HID first reported the pad absent (0: it is
  // there), and the connection count then (another pad connecting ends the grace).
  int64_t disconnected_since_ns = 0;
  uint32_t disconnected_at_count = 0;

  // Port 695 (input_switch_latch_presses): the newest HID sample seen, and the taps and right-stick flicks made between
  // the game's reads, shown until the frame (Swap count) changes (port 1021: rex/input/switch/latch_rule.h).
  uint64_t sampling = 0;
  rex::input::switchpad::ButtonLatch taps;
  rex::input::switchpad::FlickLatch flick;
  int64_t last_poll_ns = 0;  // port 1027
  uint64_t last_poll_frame = 0;

  // Port 934 (input_menu_combo_also): the state of the second set (rex/input/switch/combo_also.h).
  rex::input::switchpad::ComboAlso combo_also;
  rex::input::switchpad::ComboShoulders combo_shoulders;  // port 1024
  rex::input::switchpad::MinusHold minus_hold;  // port 1124

  // Keystroke synthesis, per pad rather than per guest user.
  uint64_t key_buttons = 0;
  RepeatState repeat_state = RepeatState::kIdle;
  uint8_t repeat_index = 0;
  uint32_t repeat_time = 0;

  // Vibration devices are initialized for one controller layout; redone only
  // when the attached layout changes.
  HidNpadIdType vibration_npad_id = HidNpadIdType_No1;
  uint32_t vibration_style = 0;
  int vibration_count = 0;
  std::array<HidVibrationDeviceHandle, 2> vibration_handles{};
  // The last value sent to the controller. Stack sampling put 5.8 % of the thread that prepares
  // each frame inside SetState: the game calls XInputSetState very often, and every call ended
  // in hidSendVibrationValues, an IPC request that blocks the thread. With vibration off
  // (input_rumble = false) it kept sending "zero" over and over. If the requested value is
  // the same as the controller already has, nothing is sent: the controller is already in that
  // state.
  bool vibration_sent = false;
  uint16_t vibration_left = 0;
  uint16_t vibration_right = 0;
};

// blur-nx (2026-11-17, the Renut audit's #6, input_switch_rumble_thread): hidSendVibrationValues is an IPC request to
// the HID service that blocks its caller; Blur's race had it at 0.46 % of the Game Master (the frame's critical thread),
// the game changing the rumble every few frames. With the key on, SetDeviceVibration hands the latest values of each
// pad to this thread, which sends them: the same values in the same order per pad, a little later (well within a
// frame). A send that fails is retried by the game thread's next call, as before (TakeFailed).
REXCVAR_DEFINE_BOOL(input_switch_rumble_thread, true, "Input",
                    "blur-nx (the Renut audit's #6): rumble values go to the controller from a background thread, not "
                    "from the game thread that set them (an IPC request that blocks: 0.46 % of Blur's Game Master). "
                    "false: sent on the game thread, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
class RumbleSender {
 public:
  static constexpr size_t kKeys = 9;  // npads No1-No8, then handheld
  static size_t KeyOf(HidNpadIdType id) { return id == HidNpadIdType_Handheld ? 8 : size_t(id) & 7; }

  // false: the rumble thread is not running (the caller sends the values itself).
  // Port 1570: last_ms, for the game menu's test: the thread stops the motors itself after this long when nothing else comes. 0: they
  // keep the value, as XInput's do.
  bool Post(HidNpadIdType id, const HidVibrationDeviceHandle* handles, int count,
            const std::array<HidVibrationValue, 2>& values, uint32_t last_ms) {
    const size_t k = KeyOf(id);
    bool wake;
    {
      std::lock_guard<std::mutex> lock(m_);
      if (stopped_) return true;  // the driver's teardown: nothing more is sent
      if (!started_) {
        started_ = true;
        // A libnx thread: std::thread is not implemented on Horizon (std::system_error "Function not implemented",
        // batch 3's first console run, 2026-11-17 12:48). Priority 0x3B, the game threads' and the lowest this
        // process may use (0x3C was refused: the second run fell back to the game thread); the process's default
        // core, a 32 KiB stack; never joined (the sender lives as long as the process). It sleeps in its condition
        // variable or in the HID request, so it takes little of the game threads' time slices.
        Result rc = threadCreate(&thread_, &RumbleSender::Entry, this, nullptr, 0x8000, 0x3B, -2);
        if (R_SUCCEEDED(rc)) rc = threadStart(&thread_);
        if (R_FAILED(rc)) {
          failed_start_ = true;
          static uint32_t logged = 0;
          if (logged++ < 4)
            REXLOG_WARN("input: the rumble thread could not start (0x{:X}): rumble sent from the game thread",
                        unsigned(rc));
        } else {
          REXLOG_INFO("input: rumble thread started (input_switch_rumble_thread)");
        }
      }
      if (failed_start_) return false;
      Request& r = req_[k];
      std::copy(handles, handles + count, r.handles.begin());
      r.count = count;
      r.values = values;
      r.pending = true;
      r.off_at = last_ms != 0 ? armGetSystemTick() + armNsToTicks(uint64_t(last_ms) * 1000000) : 0;  // port 1570
      wake = waiting_;
    }
    if (wake) cv_.notify_one();
    return true;
  }

  // The last send for this pad failed: the game thread sends its next value even if unchanged.
  bool TakeFailed(HidNpadIdType id) { return failed_[KeyOf(id)].exchange(false, std::memory_order_relaxed); }

  // Nothing is sent after this returns (the driver's teardown stops the pads itself).
  void Stop() {
    std::unique_lock<std::mutex> lock(m_);
    stopped_ = true;
    for (Request& r : req_) r.pending = false;
    idle_cv_.wait(lock, [this] { return !sending_; });
  }

 private:
  struct Request {
    std::array<HidVibrationDeviceHandle, 2> handles{};
    int count = 0;
    std::array<HidVibrationValue, 2> values{};
    bool pending = false;
    uint64_t off_at = 0;  // port 1570: the system tick at which these values end (0: they stay)
  };

  bool Started() const { return !failed_start_; }

  // Is there something to do (m_ held)? Port 1570: a test whose time is over is a still value to send. next_ns: how long until the next
  // one is, 0 when none runs.
  bool Due(uint64_t& next_ns) {
    bool due = stopped_;
    next_ns = 0;
    for (Request& r : req_) {
      if (r.off_at != 0) {
        const uint64_t now = armGetSystemTick();
        if (now >= r.off_at) {
          r.off_at = 0;
          for (HidVibrationValue& value : r.values) value.amp_low = value.amp_high = 0.0f;
          r.pending = true;
        } else {
          const uint64_t left_ns = armTicksToNs(r.off_at - now) + 1000;
          next_ns = next_ns != 0 ? std::min(next_ns, left_ns) : left_ns;
        }
      }
      due = due || r.pending;
    }
    return due;
  }

  static void Entry(void* self) { static_cast<RumbleSender*>(self)->Main(); }

  void Main() {
    std::array<Request, kKeys> todo;
    for (;;) {
      size_t n = 0;
      {
        std::unique_lock<std::mutex> lock(m_);
        waiting_ = true;
        for (uint64_t next_ns = 0; !Due(next_ns);) {
          if (next_ns != 0)
            cv_.wait_for(lock, std::chrono::nanoseconds(next_ns));
          else
            cv_.wait(lock);
        }
        waiting_ = false;
        if (stopped_) return;
        for (size_t k = 0; k < kKeys; ++k) {
          if (req_[k].pending) {
            todo[k] = req_[k];
            req_[k].pending = false;
            ++n;
          } else {
            todo[k].pending = false;
          }
        }
        sending_ = true;
      }
      for (size_t k = 0; k < kKeys; ++k) {
        if (!todo[k].pending) continue;
        if (R_FAILED(hidSendVibrationValues(todo[k].handles.data(), todo[k].values.data(), todo[k].count))) {
          failed_[k].store(true, std::memory_order_relaxed);
          static uint32_t failures = 0;
          if (failures++ < 4) REXLOG_WARN("input: rumble send failed on the rumble thread (pad key {})", k);
        }
      }
      {
        std::lock_guard<std::mutex> lock(m_);
        sending_ = false;
      }
      idle_cv_.notify_all();
      (void)n;
    }
  }

  std::mutex m_;
  std::condition_variable cv_, idle_cv_;
  std::array<Request, kKeys> req_{};
  std::array<std::atomic<bool>, kKeys> failed_{};
  bool started_ = false, waiting_ = false, sending_ = false, stopped_ = false;
  bool failed_start_ = false;  // the thread could not start: the game thread sends (RumbleThreadOn's caller checks)
  Thread thread_{};
};

RumbleSender& Rumble() {
  static RumbleSender* sender = new RumbleSender;  // never destroyed: its thread is detached
  return *sender;
}

bool RumbleThreadOn() {
  static const bool on = REXCVAR_GET(input_switch_rumble_thread);
  return on;
}
}  // namespace

// Port 543 (wwe2k14-nx v1.0.1, its a79e8407 + 71c3dd35, tuned in 0906b13f; hardened): input_rumble_shaped, off. The two
// motors shaped into HD bands (rex/input/rumble_shaper.h) by a thread of their own. SetDeviceVibration only stores the
// motor values (atomics); this thread, ticking every kTickMs while anything rumbles, steps a shaper per pad and sends
// only when the shaped value changes; it waits on a condition variable while every pad is still, so it costs nothing
// outside rumble. It lets a pad go: when the game sets zero (after the short release), when the game has not set
// vibration for input_rumble_hold_ms, at once when the application leaves focus (HOME, sleep: no release), and when
// the SDK's menus take the input (zeros are stored). At exit the driver's destructor joins it first. If the thread
// cannot start, Set says so and the base's own path (input_switch_rumble_thread or the game thread) sends as before.
namespace {
class ShapedRumble {
 public:
  static constexpr uint32_t kTickMs = 8;
  static constexpr uint32_t kIdleWaitMs = 250;
  static constexpr size_t kKeys = RumbleSender::kKeys;

  // true: the values are taken (or dropped for a stopped driver); false: the thread is not running, send the old way.
  [[gnu::noinline]] bool Set(HidNpadIdType id, uint32_t style, const HidVibrationDeviceHandle* handles, int count, uint16_t left,
                             uint16_t right) {
    if (!handles || count < 1 || count > 2) return false;
    const size_t k = RumbleSender::KeyOf(id);
    {
      std::lock_guard<std::mutex> lock(m_);
      if (stop_.load(std::memory_order_relaxed)) return true;  // the driver's teardown: nothing more is sent
      if (!started_) {
        if (!(left | right)) return true;  // no thread until the first real vibration
        started_ = true;
        StartLocked();
      }
      if (failed_start_) return false;
      Pad& p = pads_[k];
      // A new controller or layout on this npad: the thread sends it the current value even if unchanged.
      if (p.count != count || p.style != style || p.npad != uint32_t(id) ||
          std::memcmp(handles, p.handles.data(), size_t(count) * sizeof(HidVibrationDeviceHandle)) != 0) {
        std::copy(handles, handles + count, p.handles.begin());
        p.count = count;
        p.style = style;
        p.npad = uint32_t(id);
        ++p.generation;
      }
    }
    Pad& p = pads_[k];
    p.motors.store((uint32_t(left) << 16) | right, std::memory_order_relaxed);
    // Highest value per motor since the thread last looked, so a pulse shorter than its tick is still felt.
    uint32_t peaks = p.peaks.load(std::memory_order_relaxed);
    uint32_t merged;
    do {
      merged = (std::max(peaks >> 16, uint32_t(left)) << 16) | std::max(peaks & 0xFFFFu, uint32_t(right));
    } while (merged != peaks && !p.peaks.compare_exchange_weak(peaks, merged, std::memory_order_relaxed));
    p.last_call_tick.store(armGetSystemTick(), std::memory_order_relaxed);
    if (left | right) {
      p.used.store(true, std::memory_order_release);
      // The fences pair with the one before the thread's wait: either it sees the new peaks and does not wait, or this
      // sees it sleeping and wakes it.
      std::atomic_thread_fence(std::memory_order_seq_cst);
      if (sleeping_.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> lock(wake_m_);
        wake_.notify_one();
      }
    }
    return true;
  }

  // The thread has ended when this returns; nothing is sent after it.
  void Stop() {
    {
      std::lock_guard<std::mutex> lock(m_);
      stop_.store(true, std::memory_order_release);
    }
    {
      std::lock_guard<std::mutex> lock(wake_m_);
      wake_.notify_one();
    }
    if (thread_created_) {
      threadWaitForExit(&thread_);
      threadClose(&thread_);
      thread_created_ = false;
    }
  }

 private:
  struct Pad {
    std::atomic<uint32_t> motors{0};  // left << 16 | right, as last set
    std::atomic<uint32_t> peaks{0};   // highest left / right set since the thread last looked
    std::atomic<uint64_t> last_call_tick{0};
    std::atomic<bool> used{false};  // the game has asked this pad for vibration at least once
    // Under m_ (the game thread writes, the rumble thread copies):
    std::array<HidVibrationDeviceHandle, 2> handles{};
    int count = 0;
    uint32_t style = 0;
    uint32_t npad = 0;
    uint32_t generation = 0;
    // The rumble thread's own:
    rex::input::RumbleShaper shaper;
    rex::input::RumbleFrame sent;
    bool sent_valid = false;
    uint32_t seen_generation = 0;
  };

  void StartLocked() {
    // As the base's RumbleSender (port 148): priority 0x3B (the game threads', the lowest this process may give) on the
    // process's default core. wwe2k14-nx ran its shaper at 0x2C on the last core; the base keeps rumble from pre-empting
    // the game's threads (renut-ultimate's hardening).
    const int core = -2;
    Result rc = threadCreate(&thread_, &ShapedRumble::Entry, this, nullptr, 0x8000, 0x3B, core);
    if (R_SUCCEEDED(rc)) {
      rc = threadStart(&thread_);
      if (R_SUCCEEDED(rc)) {
        thread_created_ = true;
      } else {
        threadClose(&thread_);  // never started: nothing to wait for
      }
    }
    if (R_FAILED(rc)) {
      failed_start_ = true;
      REXLOG_WARN("input: the shaped rumble thread could not start (0x{:X}): rumble sent unshaped", unsigned(rc));
    } else {
      const rex::input::RumbleTuning t = rex::input::RumbleTuningFromCvars();
      REXLOG_INFO(
          "input: shaped rumble thread started on core {} (input_rumble_shaped): strength {:.2f} floor {:.2f} cap "
          "{:.2f} gamma {:.2f} gate {:.2f} sustain {:.2f} kick {:.2f}/{:.0f} ms fade {:.0f} ms release {:.0f} ms",
          core, t.strength, t.floor, t.cap, t.gamma, t.gate, t.sustain, t.kick, t.kick_ms, t.fade_ms, t.release_ms);
    }
  }

  static void Entry(void* self) { static_cast<ShapedRumble*>(self)->Main(); }

  static HidVibrationValue ToHid(const rex::input::RumbleValue& v) {
    HidVibrationValue out{};
    out.amp_low = v.amp_low;
    out.freq_low = v.freq_low;
    out.amp_high = v.amp_high;
    out.freq_high = v.freq_high;
    return out;
  }

  static bool Send(const std::array<HidVibrationDeviceHandle, 2>& handles, int count,
                   const rex::input::RumbleFrame& frame) {
    std::array<HidVibrationValue, 2> values{};
    if (count == 2) {
      // Handheld, Joy-Con pair and Pro Controller: [0] is the left actuator, [1] the right one.
      values[0] = ToHid(frame.hand[0]);
      values[1] = ToHid(frame.hand[1]);
    } else {
      values[0] = ToHid(frame.single);
    }
    return R_SUCCEEDED(hidSendVibrationValues(handles.data(), values.data(), count));
  }

  void Main() {
    const uint64_t tick_hz = armGetSystemTickFreq();
    uint64_t last_tick = armGetSystemTick();
    uint32_t failures = 0;
    while (!stop_.load(std::memory_order_acquire)) {
      const uint64_t now = armGetSystemTick();
      const float dt_ms = tick_hz ? float(double(now - last_tick) * 1000.0 / double(tick_hz)) : float(kTickMs);
      last_tick = now;
      const bool focused = appletGetFocusState() == AppletFocusState_InFocus;
      const rex::input::RumbleTuning tuning = rex::input::RumbleTuningFromCvars();
      const uint32_t hold_ms = rex::input::RumbleHoldMs();
      bool busy = false;
      for (size_t k = 0; k < kKeys; ++k) {
        Pad& p = pads_[k];
        if (!p.used.load(std::memory_order_acquire)) continue;
        std::array<HidVibrationDeviceHandle, 2> handles{};
        int count = 0;
        uint32_t generation = 0;
        {
          std::lock_guard<std::mutex> lock(m_);
          handles = p.handles;
          count = p.count;
          generation = p.generation;
        }
        const uint32_t motors = p.motors.load(std::memory_order_relaxed);
        const uint32_t peaks = p.peaks.exchange(0, std::memory_order_relaxed);
        const uint64_t last_call = p.last_call_tick.load(std::memory_order_relaxed);
        const bool stale = hold_ms && tick_hz && now > last_call && (now - last_call) * 1000 / tick_hz > hold_ms;
        if (!focused) {
          p.shaper.Reset();  // out of focus: stop at once, no release
        } else if (stale) {
          p.shaper.Step(0, 0, 0, 0, dt_ms, tuning);  // released like a zero from the game
        } else {
          p.shaper.Step(uint16_t(motors >> 16), uint16_t(motors), uint16_t(peaks >> 16), uint16_t(peaks), dt_ms,
                        tuning);
        }
        if (generation != p.seen_generation) {
          p.seen_generation = generation;
          p.sent_valid = false;  // a new controller or layout: it gets the current value
        }
        const rex::input::RumbleFrame frame = p.shaper.Output(tuning);
        if (count && (!p.sent_valid || frame != p.sent)) {
          if (Send(handles, count, frame)) {
            p.sent = frame;
            p.sent_valid = true;
          } else {
            p.sent_valid = false;  // retried on the next tick
            if (failures++ < 4) REXLOG_WARN("input: shaped rumble send failed (pad key {})", k);
          }
        }
        if (!p.shaper.idle() || (motors && focused && !stale) || (count && !p.sent_valid)) busy = true;
      }
      if (busy) {
        svcSleepThread(int64_t(kTickMs) * 1000000);
      } else {
        // Every pad still and told so: wait for the game to set vibration again (or a periodic look, which also picks
        // up focus changes).
        std::unique_lock<std::mutex> lock(wake_m_);
        sleeping_.store(true, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        bool pending = stop_.load(std::memory_order_relaxed);
        for (const Pad& p : pads_) pending = pending || p.peaks.load(std::memory_order_relaxed) != 0;
        if (!pending) wake_.wait_for(lock, std::chrono::milliseconds(kIdleWaitMs));
        sleeping_.store(false, std::memory_order_release);
        last_tick = armGetSystemTick();  // no catch-up step after a long wait
      }
    }
  }

  std::mutex m_;  // started_, failed_start_, the pads' handles
  std::array<Pad, kKeys> pads_{};
  ::Thread thread_{};
  bool started_ = false, failed_start_ = false, thread_created_ = false;
  std::atomic<bool> stop_{false};
  std::atomic<bool> sleeping_{false};
  std::mutex wake_m_;
  std::condition_variable wake_;
};

ShapedRumble& Shaped() {
  static ShapedRumble* shaped = new ShapedRumble;  // never destroyed: the driver stops its thread
  return *shaped;
}

bool ShapedRumbleOn() {
  static const bool on = REXCVAR_GET(input_rumble_shaped);
  return on;
}
}  // namespace

SwitchInputDriver::SwitchInputDriver(rex::ui::Window* window, size_t window_z_order)
    : InputDriver(window, window_z_order) {}

SwitchInputDriver::~SwitchInputDriver() {
  {  // port 694: no request reaches a driver that is going away
    SwitchInputDriver* self = this;
    g_rex_switch_input_driver.compare_exchange_strong(self, nullptr, std::memory_order_acq_rel);
  }
  if (!initialized_) {
    return;
  }
  // XInput vibration holds until changed, so a pad left rumbling would keep
  // rumbling after the process exits.
  if (ShapedRumbleOn())
    Shaped().Stop();  // port 543: its thread ends first; the stops below silence every pad
  if (RumbleThreadOn())
    Rumble().Stop();  // blur-nx (2026-11-17, audit #6): nothing of the thread's after the stops below
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto& slot : slots_) {
    if (slot && slot->vibration_count) {
      std::array<HidVibrationValue, 2> stop{};
      for (auto& value : stop) {
        value.freq_low = 160.0f;
        value.freq_high = 320.0f;
      }
      hidSendVibrationValues(slot->vibration_handles.data(), stop.data(), slot->vibration_count);
    }
  }
}

X_STATUS SwitchInputDriver::Setup() {
  // Reference counted in libnx. MarathonRecomp-NX found that without it the
  // first padUpdate can abort with 2345-0008 when HID was not brought up by
  // __appInit.
  Result rc = hidInitialize();
  if (R_FAILED(rc)) {
    REXLOG_ERROR("SwitchInputDriver: hidInitialize failed: 0x{:08X}", rc);
    return X_STATUS_UNSUCCESSFUL;
  }
  padConfigureInput(kPlayerCount, HidNpadStyleSet_NpadStandard);
  // Single Joy-Cons are held sideways (input_joycon_sideways): the hold type is for the system's own applets; the
  // stick still comes as the Joy-Con is built and Poll turns it (input_joycon_sideways_stick).
  if (REXCVAR_GET(input_joycon_sideways)) {
    hidSetNpadJoyHoldType(HidNpadJoyHoldType_Horizontal);
  }

  // Slot 0 the handheld, slots 1-4 the system's players No1-No4 (see the header).
  static constexpr std::array<HidNpadIdType, kSlotCount> kNpadIds = {
      HidNpadIdType_Handheld, HidNpadIdType_No1, HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4};
  for (size_t i = 0; i < kSlotCount; ++i) {
    auto slot = std::make_unique<Slot>();
    slot->npad_id = kNpadIds[i];
    padInitialize(&slot->pad, kNpadIds[i]);
    slots_[i] = std::move(slot);
  }
  pairing_plan_ = REXCVAR_GET(input_switch_pairing_plan);  // port 694
  latch_presses_ = REXCVAR_GET(input_switch_latch_presses);  // port 695
  if (pairing_plan_) {
    for (size_t i = 0; i < kSlotCount; ++i) padUpdate(&slots_[i]->pad);
    setup_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                    .count();
    std::lock_guard<std::mutex> lock(mutex_);
    UpdateConsoleModeLocked();
  }
  g_whole_combo_hidden = REXCVAR_GET(asura_input_menu_combo_whole_hidden);  // port 1471
  g_lr_dpad_menus = REXCVAR_GET(input_lr_dpad_menus);
  g_achievements_combo = REXCVAR_GET(input_achievements_zl_zr_right);
  g_rex_switch_input_driver.store(this, std::memory_order_release);  // port 694
  BuildButtonTables();
  // blur-nx (2026-11-18): the game menu's buttons.
  // nfsmw-nx (2026-12-19, the user: L+R+Right opens it, A+B+X+Y+L+R is gone): a file that still has the old set.
  if (REXCVAR_GET(input_menu_combo) == "A+B+X+Y+L+R") REXCVAR_SET(input_menu_combo, std::string("L+R+RIGHT"));
  if (REXCVAR_GET(input_menu_combo).empty()) {
    g_game_menu_combo.store(0, std::memory_order_relaxed);
    REXLOG_INFO("game menu buttons: none (input_menu_combo is empty)");
  } else if (!SetGameMenuCombo(REXCVAR_GET(input_menu_combo))) {
    REXLOG_WARN("input_menu_combo = \"{}\": not two or more known buttons; L+R+RIGHT",
                REXCVAR_GET(input_menu_combo));
    SetGameMenuCombo("L+R+RIGHT");
  }
  // Port 934 (mua2-nx): the second set (input_menu_combo_also), read at start.
  if (const std::string also = REXCVAR_GET(input_menu_combo_also); !also.empty()) {
    const uint64_t mask = ParseMenuCombo(also);
    g_game_menu_combo_also.store(mask, std::memory_order_relaxed);
    if (mask)
      REXLOG_INFO("game menu buttons, also: {} (a single one reaches the game {} ms late)", also,
                  REXCVAR_GET(input_menu_combo_also_wait_ms));
    else
      REXLOG_WARN("input_menu_combo_also = \"{}\": not two or more known buttons; none", also);
  }
  hidPermitVibration(true);
  initialized_ = true;
  return X_STATUS_SUCCESS;
}

namespace {
struct RouteSample {
  uint32_t ms;
  uint64_t buttons;
  int32_t lx, ly, rx, ry;
};
struct RouteState {
  bool configured = false;
  bool idle = false;  // port 1471: configured, and nothing to record or play: Poll does not call RouteRecording again
  std::string record_path, play_path;
  FILE* record = nullptr;
  bool recording = false, playing = false, minus_before = false;
  uint64_t start_tick = 0, last_flush_tick = 0;
  RouteSample last{};
  std::vector<RouteSample> samples;
  size_t next = 0;
  RouteSample current{};
};
RouteState route_;
uint32_t RouteMs(uint64_t start) { return uint32_t(armTicksToNs(armGetSystemTick() - start) / 1000000); }
}  // namespace

// input_record / input_play (see the cvars above). Pad 1 only, on the polling thread.
[[gnu::cold, gnu::noinline]] static void RouteRecording(uint64_t& held, HidAnalogStickState& left, HidAnalogStickState& right) {
  RouteState& r = route_;
  if (!r.configured) {
    r.configured = true;
    r.record_path = REXCVAR_GET(input_record);
    r.play_path = REXCVAR_GET(input_play);
    if (!r.play_path.empty()) {
      if (FILE* f = std::fopen(r.play_path.c_str(), "r")) {
        RouteSample m{};
        unsigned long long buttons = 0;
        while (std::fscanf(f, "%u\t%llx\t%d %d %d %d", &m.ms, &buttons, &m.lx, &m.ly, &m.rx, &m.ry) == 6) {
          m.buttons = buttons;
          r.samples.push_back(m);
        }
        std::fclose(f);
      }
      REXLOG_INFO("input_play: {} samples from {}", r.samples.size(), r.play_path);
    }
  }
  if (r.record_path.empty() && r.play_path.empty()) {
    r.idle = true;
    return;
  }
  const bool minus = (held & HidNpadButton_Minus) != 0;
  const bool minus_pressed = minus && !r.minus_before;
  r.minus_before = minus;
  held &= ~uint64_t(HidNpadButton_Minus);  // the marker is not game input
  if (!r.record_path.empty()) {
    if (minus_pressed && !r.recording) {
      r.record = std::fopen(r.record_path.c_str(), "w");
      r.recording = r.record != nullptr;
      r.start_tick = r.last_flush_tick = armGetSystemTick();
      r.last = RouteSample{~0u, ~0ull, 0, 0, 0, 0};
      REXLOG_INFO("input_record: recording to {} ({})", r.record_path, r.recording ? "open" : "FAILED");
    } else if (minus_pressed && r.recording) {
      std::fclose(r.record);
      r.record = nullptr;
      r.recording = false;
      REXLOG_INFO("input_record: recording closed");
    }
    if (r.recording) {
      const RouteSample m{RouteMs(r.start_tick), held, left.x, left.y, right.x, right.y};
      if (m.buttons != r.last.buttons || m.lx != r.last.lx || m.ly != r.last.ly || m.rx != r.last.rx ||
          m.ry != r.last.ry) {
        std::fprintf(r.record, "%u\t%llx\t%d %d %d %d\n", m.ms, static_cast<unsigned long long>(m.buttons), m.lx,
                     m.ly, m.rx, m.ry);
        r.last = m;
      }
      if (armTicksToNs(armGetSystemTick() - r.last_flush_tick) > 1000000000ull) {
        std::fflush(r.record);
        r.last_flush_tick = armGetSystemTick();
      }
    }
  }
  if (!r.play_path.empty() && !r.samples.empty()) {
    if (minus_pressed && !r.playing) {
      r.playing = true;
      r.next = 0;
      r.current = RouteSample{};
      r.start_tick = armGetSystemTick();
      REXLOG_INFO("input_play: playback started");
    }
    if (r.playing) {
      const uint32_t now = RouteMs(r.start_tick);
      while (r.next < r.samples.size() && r.samples[r.next].ms <= now) {
        r.current = r.samples[r.next++];
      }
      if (r.next >= r.samples.size() && now > r.samples.back().ms + 500) {
        r.playing = false;
        r.current = RouteSample{};
        REXLOG_INFO("input_play: playback finished");
      }
      // The recording replaces the pad completely (sys-botbase's own presses included).
      held = r.current.buttons;
      left.x = r.current.lx;
      left.y = r.current.ly;
      right.x = r.current.rx;
      right.y = r.current.ry;
    }
  }
}

// The rarer ways of Poll (port 1471, see PadSample).

// A pad that appears, goes, or is within its grace time. False: this poll has nothing more to do.
[[gnu::cold, gnu::noinline]] bool SwitchInputDriver::ConnectionMoved(Slot& slot, size_t index, bool connected,
                                                                     bool handheld_docked) {
  // sasrt-nx (2026-11-03, input_switch_disconnect_grace_ms; port 52): a pad reported absent stays connected, with its
  // last state, until it has been absent for the grace time; a pad back within it was never gone to the game. The base
  // keeps the handheld on a slot of its own (slot 0), so a pad connecting meanwhile ends the grace: the player moved to
  // it, and the game is not shown two pads for the grace time.
  if (!connected && slot.connected) {
    const int64_t now = SteadyNs();
    const int64_t grace_ms = handheld_docked ? 0 : REXCVAR_GET(input_switch_disconnect_grace_ms);
    if (slot.disconnected_since_ns == 0) {
      slot.disconnected_since_ns = now;
      slot.disconnected_at_count = connection_counter_;
    }
    const int64_t absent_ms = (now - slot.disconnected_since_ns) / 1000000;
    const auto absent = rex::input::switchpad::AbsentPad(absent_ms, grace_ms, REXCVAR_GET(input_switch_grace_hold_ms),
                                                         connection_counter_ != slot.disconnected_at_count);
    if (absent != rex::input::switchpad::Absent::kGone) {
      if (absent == rex::input::switchpad::Absent::kNeutral) {  // port 1023
        const X_INPUT_GAMEPAD neutral{};
        if (std::memcmp(&neutral, &slot.state.gamepad, sizeof(neutral)) != 0) {
          slot.state.gamepad = neutral;
          slot.state_changed = true;
        }
        slot.taps.Clear();
        slot.flick.Clear();
      }
      return false;
    }
    REXLOG_INFO("SwitchInputDriver: pad {} absent for {} ms: reported disconnected{}", index, absent_ms,
                connection_counter_ != slot.disconnected_at_count ? " (another pad connected)" : "");
    slot.disconnected_since_ns = 0;
  } else if (connected && slot.disconnected_since_ns != 0) {
    const int64_t now = SteadyNs();
    REXLOG_INFO("SwitchInputDriver: pad {} back after {} ms absent: kept connected", index,
                (now - slot.disconnected_since_ns) / 1000000);
    slot.disconnected_since_ns = 0;
  }
  if (connected != slot.connected) {
    slot.connected = connected;
    if (connected) {
      slot.id = DeviceId((uint64_t(++connection_counter_) << 32) | (kDeviceIdTag << 8) | index);
      slot.state = {};
      slot.state_changed = true;
      slot.key_buttons = 0;
      slot.sampling = 0, slot.taps.Clear(), slot.flick.Clear();  // port 695: from its next samples
      slot.repeat_state = RepeatState::kIdle;
      slot.vibration_count = 0;
    } else {
      slot.id = DeviceId::kInvalid;
    }
  }
  return connected;
}

// Port 694: see Slot::wait_applet_release. Returns the buttons the game may have.
[[gnu::cold, gnu::noinline]] uint64_t SwitchInputDriver::WithoutAppletPresses(Slot& slot, uint64_t held) {
  constexpr uint64_t kGateButtons = HidNpadButton_A | HidNpadButton_B | HidNpadButton_X | HidNpadButton_Y |
                                    HidNpadButton_Plus | HidNpadButton_Minus | HidNpadButton_ZL | HidNpadButton_ZR;
  if (SteadyNs() >= neutral_until_ns_ && (held & kGateButtons) == 0) {
    slot.wait_applet_release = false;
  } else {
    held &= ~kGateButtons;
    slot.taps.Clear(held);
  }
  return held;
}

// Port 695 (input_switch_latch_presses).
[[gnu::noinline]] void SwitchInputDriver::LatchPresses(Slot& slot, uint64_t& held, int32_t& right_x, int32_t& right_y, bool read) {
  // The buttons down in any of HID's samples since the last read (padUpdate reads only the newest).
  HidNpadCommonState samples[16];
  const uint32_t style = padGetStyleSet(&slot.pad);
  size_t n = 0;
  if (slot.npad_id == HidNpadIdType_Handheld)
    n = hidGetNpadStatesHandheld(slot.npad_id, samples, 16);
  else if (style & HidNpadStyleTag_NpadFullKey)
    n = hidGetNpadStatesFullKey(slot.npad_id, samples, 16);
  else if (style & HidNpadStyleTag_NpadJoyDual)
    n = hidGetNpadStatesJoyDual(slot.npad_id, samples, 16);
  else if (style & HidNpadStyleTag_NpadJoyLeft)
    n = hidGetNpadStatesJoyLeft(slot.npad_id, samples, 16);
  else if (style & HidNpadStyleTag_NpadJoyRight)
    n = hidGetNpadStatesJoyRight(slot.npad_id, samples, 16);
  if (n > 16) n = 16;  // never past the array
  // Port 1021 (Street12-NX): gathered at every poll, handed over at the game's own read (rex/input/switch/latch_rule.h).
  uint64_t seen = 0, newest = 0;
  for (size_t i = 0; i < n; ++i) newest = std::max(newest, samples[i].sampling_number);
  // A pad just connected (its samples from before are no presses), or the numbering began again.
  const bool restarted = slot.sampling == 0 || newest < slot.sampling;
  const int64_t latch_ms = SteadyMs();
  for (size_t i = 0; i < n && !restarted; ++i) {
    if (samples[i].sampling_number <= slot.sampling) continue;
    seen |= samples[i].buttons;
    slot.flick.Sample(samples[i].analog_stick_r.x, samples[i].analog_stick_r.y, latch_ms);
  }
  if (n > 0) slot.sampling = newest;
  const uint64_t frame = rex::latency::SwapCount();
  held |= slot.taps.Poll(seen, held, read, frame, latch_ms);
  int32_t flick_x = right_x, flick_y = right_y;
  if (slot.flick.Poll(flick_x, flick_y, read, frame, latch_ms)) right_x = flick_x, right_y = flick_y;
  if (read) {
    g_latched_taps.fetch_add(uint64_t(std::popcount(slot.taps.new_taps())), std::memory_order_relaxed);
    g_latched_flicks.fetch_add(slot.flick.new_flick() ? 1 : 0, std::memory_order_relaxed);
  }
  // The log, when the count moved (at most every 10 s): how often a press or a flick was only seen through this.
  {
    static uint64_t logged_taps = 0, logged_flicks = 0;
    static int64_t last_log = 0;
    const int64_t now_ms = SteadyMs();
    const uint64_t taps = g_latched_taps.load(std::memory_order_relaxed);
    const uint64_t flicks = g_latched_flicks.load(std::memory_order_relaxed);
    if ((taps != logged_taps || flicks != logged_flicks) && now_ms - last_log >= 10000) {
      REXLOG_INFO("SwitchInputDriver: {} presses and {} right-stick flicks made between two of the game's reads were "
                  "held for it (input_switch_latch_presses, since the start)",
                  taps, flicks);
      logged_taps = taps, logged_flicks = flicks, last_log = now_ms;
    }
  }
}

namespace {
// blur-nx (2026-11-18): input_joycon_sideways changed in the game menu: the system is told the new hold type.
constinit std::atomic<int> g_hold_type_told{-1};  // -1: Setup told it (or left the system's upright default)
[[gnu::cold, gnu::noinline]] void TellHoldType(int want) {
  int was = g_hold_type_told.load(std::memory_order_relaxed);
  if (was != want && g_hold_type_told.compare_exchange_strong(was, want) && was != -1)
    hidSetNpadJoyHoldType(want ? HidNpadJoyHoldType_Horizontal : HidNpadJoyHoldType_Vertical);
}

// A single Joy-Con held sideways (input_joycon_sideways): its presses as a two-handed controller's, and its one
// stick as the left stick (the right Joy-Con reports its stick as stick 1), turned a quarter for the grip
// (input_joycon_sideways_stick; the stick values are -32767..32767, so the negation stays in range).
// Port 1312: `shoulders`: input_joycon_sideways_shoulders (rex/input/switch/sideways_joycon.h).
void TurnSideways(PadSample& p, uint32_t style, bool shoulders) {
  const bool turn = REXCVAR_GET(input_joycon_sideways_stick);  // blur-nx (2026-11-18): live (the game menu)
  if (style & HidNpadStyleTag_NpadJoyLeft) {
    p.held = rex::input::switchpad::SidewaysLeftJoyCon(p.held, shoulders);
    // Its top (the L button) points left: the Joy-Con's up is left, its right (the rail) is up.
    if (turn) p.left = HidAnalogStickState{-p.left.y, p.left.x};
    p.right = HidAnalogStickState{};
  } else {
    p.held = rex::input::switchpad::SidewaysRightJoyCon(p.held, shoulders);
    // Its top (the R button) points right: the Joy-Con's up is right, its right (away from the rail) is down.
    p.left = turn ? HidAnalogStickState{p.right.y, -p.right.x} : p.right;
    p.right = HidAnalogStickState{};
  }
}

// blur-nx (2026-11-18): the game menu's buttons (input_menu_combo, A+B+X+Y+L+R by default). While the combo's
// shoulders and triggers (two or more of its L, R, ZL, ZR) are all held, its other buttons do not reach the game:
// held first, they keep the rest of the combo from it (by default: L and R held, A, B, X and Y are the menu's). They
// reach the game again when one of those is let go. (Port 1471: called with two buttons down or more only; a combo has at least two,
// and `first` matters with two or more.)
constexpr uint64_t kComboHeldFirst = HidNpadButton_L | HidNpadButton_R | HidNpadButton_ZL | HidNpadButton_ZR;
[[gnu::noinline]] uint64_t WithoutMenuCombo(uint64_t held) {
  const uint64_t combo = g_game_menu_combo.load(std::memory_order_relaxed);
  return rex::input::switchpad::WithoutCombo(held, combo, combo & kComboHeldFirst, g_whole_combo_hidden);
}

// Everything that shapes the sticks (all of it off by default), then the four axes as the game reads them.
[[gnu::noinline]] void ShapeSticks(PadSample& p, X_INPUT_GAMEPAD& gamepad) {
  HidAnalogStickState &left = p.left, &right = p.right;
  if (const int32_t ring = REXCVAR_GET(input_stick_outer_ring_pct); ring < 100) {  // port 1026
    const auto apply = [ring](HidAnalogStickState& st) {
      int32_t x = st.x, y = st.y;
      ApplyOuterRing(x, y, ring);
      st.x = x, st.y = y;
    };
    apply(left);
    apply(right);
  }
  if (const int32_t dz = REXCVAR_GET(input_stick_deadzone); dz > 0) {  // port 195
    auto apply = [dz](HidAnalogStickState& st) {
      const float len = std::sqrt(float(st.x) * float(st.x) + float(st.y) * float(st.y));
      const float inner = 32767.0f * float(dz) / 100.0f;
      if (len <= inner) {
        st = HidAnalogStickState{};
        return;
      }
      const float out = std::min(32767.0f, (len - inner) * 32767.0f / (32767.0f - inner));
      st.x = s32(float(st.x) * out / len);
      st.y = s32(float(st.y) * out / len);
    };
    apply(left);
    apply(right);
  }
  // Port 1247: then each stick's own response (rex/input/stick_response_rule.h).
  const rex::input::StickResponse left_response = rex::input::Sane(
      {REXCVAR_GET(input_left_stick_deadzone), REXCVAR_GET(input_left_stick_anti_deadzone),
       REXCVAR_GET(input_left_stick_outer_deadzone), REXCVAR_GET(input_left_stick_curve)});
  const rex::input::StickResponse right_response = rex::input::Sane(
      {REXCVAR_GET(input_right_stick_deadzone), REXCVAR_GET(input_right_stick_anti_deadzone),
       REXCVAR_GET(input_right_stick_outer_deadzone), REXCVAR_GET(input_right_stick_curve)});
  gamepad.thumb_lx = ClampStickAxis(rex::input::ShapeStickAxis(left.x, left_response));
  gamepad.thumb_ly = ClampStickAxis(rex::input::ShapeStickAxis(left.y, left_response));
  gamepad.thumb_rx = ClampStickAxis(rex::input::ShapeStickAxis(right.x, right_response));
  gamepad.thumb_ry = ClampStickAxis(rex::input::ShapeStickAxis(right.y, right_response));
  // Port 540 (input_right_stick_throttle): the right stick's push to the right as RT (rex/input/
  // right_stick_throttle_rule.h: 0 to 255 from a 6 % dead zone, ZR's whole trigger kept); the game sees the right stick
  // centred. After the stick's own dead zone and swaps above, so a worn stick's rest position gives no throttle.
  if (REXCVAR_GET(input_right_stick_throttle)) {
    // (Port 1247: with the right stick's response, but not its anti dead zone: that one answers the game's stick, not a trigger.)
    rex::input::StickResponse throttle = right_response;
    throttle.anti_dead_zone = 0.0;
    gamepad.right_trigger =
        ::rex::input::ThrottleTrigger(gamepad.right_trigger, rex::input::ShapeStickAxis(right.x, throttle));
    gamepad.thumb_rx = 0;
    gamepad.thumb_ry = 0;
  }
}
}  // namespace

// What the menu's buttons do beyond input_menu_combo: three keys, all off by default. Slot::sets_on: one of them has kept something for
// this pad, so it is called once more after the key goes off, to let that go. no_combos: input_menu_combo is nobody's here (port 1312).
[[gnu::noinline]] uint64_t SwitchInputDriver::OtherSets(Slot& slot, uint64_t held, bool no_combos) {
  const bool hide_shoulder = REXCVAR_GET(input_menu_combo_hide_shoulder);
  if (hide_shoulder) {  // port 1024
    held = rex::input::switchpad::HideLastShoulder(
        slot.combo_shoulders, held, no_combos ? 0 : g_game_menu_combo.load(std::memory_order_relaxed) & kComboHeldFirst);
  } else {
    slot.combo_shoulders = {};
  }
  // Port 934 (mua2-nx): input_menu_combo_also. Held whole, none of its buttons reaches the game until all are up again; one pressed
  // alone reaches it input_menu_combo_also_wait_ms late, or never if the rest follows.
  if (const uint64_t also = g_game_menu_combo_also.load(std::memory_order_relaxed); also != 0) {
    held = rex::input::switchpad::ApplyComboAlso(slot.combo_also, held, also, SteadyMs(),
                                                 REXCVAR_GET(input_menu_combo_also_wait_ms));
  }
  // Port 1124 (smwos-nx): rex/input/switch/minus_hold_rule.h. After the sets above: a minus that is part of one is not the hold.
  if (const int32_t hold_ms = REXCVAR_GET(input_minus_hold_ms); hold_ms > 0 || slot.minus_hold.mode != 0) {
    constexpr uint64_t kOthers = 0xFFFF & ~uint64_t(HidNpadButton_Minus);  // A to the D-pad
    bool open = false;
    held = rex::input::switchpad::ApplyMinusHold(slot.minus_hold, held, HidNpadButton_Minus, kOthers, SteadyMs(), hold_ms,
                                                 rex::ui::GameInputBlocked(), &open);
    if (open) {
      PressMenuKey(window_ui_.load(std::memory_order_acquire), rex::ui::VirtualKey::kF9);
      LogMenuShortcut("the game menu at a row (input_minus_hold_ms)");
    }
  }
  slot.sets_on = hide_shoulder || slot.minus_hold.mode != 0;
  return held;
}

template <bool kSingle, typename Sample>
[[gnu::always_inline]] inline uint32_t SwitchInputDriver::PressedButtons(Slot& slot, size_t index, Sample& p, bool shoulders) {
  // Route recording (a test tool) follows player 1: the handheld, or No1 when the handheld is not in use.
  if (!route_.idle && (index == 0 || (index == 1 && !slots_[0]->connected))) [[unlikely]] {
    Sample route = p;
    RouteRecording(route.held, route.left, route.right);
    p = route;
  }
  // Port 1312: with the shoulders, SL + SR and a trigger held by one hand's grip are play, not a menu's combination (before, a single
  // Joy-Con had no L or R and could not hold one either).
  const bool no_combos = kSingle && shoulders;
  const uint64_t menus = no_combos ? p.held & ~rex::input::switchpad::kPadShoulders : p.held;
  // Port 1471: the shortcuts and the combo below are two buttons or more each, so with fewer down there is nothing to begin; a press
  // that is going on (menu_shortcuts, trigger_seen) is still followed to its end.
  const bool several = rex::input::switchpad::SeveralHeld(menus);
  if (several || (slot.menu_shortcuts | slot.trigger_seen) != 0) DispatchMenuShortcuts(slot, menus);
  // nfsmw (2026-12-17): the music player (rex_switch_music_combo, set by the app). While ZR is held, Right, Left and
  // Down are the music's (next, previous, pause or resume; once per press) and do not reach the game; Up (the map) and
  // ZR itself do.
  if (rex_switch_music_combo && !rex::ui::GameInputBlocked()) [[unlikely]] {  // 2026-12-18: not with a menu open
    static constexpr uint64_t kMusicButtons[] = {HidNpadButton_Right, HidNpadButton_Left, HidNpadButton_Down};
    constexpr uint64_t kMusicMask = HidNpadButton_Right | HidNpadButton_Left | HidNpadButton_Down;
    const bool zr = (p.held & HidNpadButton_ZR) != 0;
    for (int i = 0; i < 3; ++i) {
      const uint64_t bit = uint64_t(1) << (30 + i);  // bits no other shortcut uses
      const bool now = zr && (p.held & kMusicButtons[i]) != 0;
      const bool before = (slot.menu_shortcuts & bit) != 0;
      if (now && !before) {
        rex_switch_music_combo(i + 1);
        REXLOG_INFO("music shortcut: {}", i == 0 ? "next (ZR + Right)" : i == 1 ? "previous (ZR + Left)"
                                                                               : "pause / resume (ZR + Down)");
      }
      slot.menu_shortcuts = now ? (slot.menu_shortcuts | bit) : (slot.menu_shortcuts & ~bit);
    }
    if (zr) p.held &= ~kMusicMask;
  }
  // nfsmw (2026-12-27): with L and R held, Left is the cheat menu's and does not reach the game.
  if (constexpr uint64_t kLR = HidNpadButton_L | HidNpadButton_R; rex_switch_cheat_combo && (p.held & kLR) == kLR)
    p.held &= ~uint64_t(HidNpadButton_Left);
  if (several && !no_combos) p.held = WithoutMenuCombo(p.held);
  if (slot.sets_on || g_game_menu_combo_also.load(std::memory_order_relaxed) != 0 || REXCVAR_GET(input_minus_hold_ms) > 0 ||
      REXCVAR_GET(input_menu_combo_hide_shoulder)) [[unlikely]]
    p.held = OtherSets(slot, p.held, no_combos);

  const ButtonMaps& maps = *g_maps.load(std::memory_order_acquire);
  const rex::input::switchpad::ButtonMap& map =
      maps[slot.ordinal < maps.size() ? slot.ordinal : 0][REXCVAR_GET(input_xbox_layout) ? 1 : 0];
  if constexpr (kSingle) p.held = rex::input::switchpad::SidewaysForMap(p.held, map.named, shoulders);
  return map.Pressed(p.held);
}

// Port 1312: a single Joy-Con held sideways, apart from the usual pad's way (which asks none of this).
template <typename Sample>
[[gnu::noinline]] uint32_t SwitchInputDriver::PressedSideways(Slot& slot, size_t index, Sample& p, uint32_t style) {
  const bool shoulders = REXCVAR_GET(input_joycon_sideways_shoulders);
  TurnSideways(p, style, shoulders);
  return PressedButtons<true>(slot, index, p, shoulders);
}

void SwitchInputDriver::Poll(size_t index, bool read) {
  Slot& slot = *slots_[index];
  padUpdate(&slot.pad);

  // Port 694 (input_switch_pairing_plan): docked, the handheld pad is not a controller (no grace for it either).
  const bool handheld_docked = pairing_plan_ && index == 0 && appletGetOperationMode() == AppletOperationMode_Console;
  const bool connected = !handheld_docked && padIsConnected(&slot.pad);
  if (connected != slot.connected || slot.disconnected_since_ns != 0) [[unlikely]] {
    if (!ConnectionMoved(slot, index, connected, handheld_docked)) return;
  } else if (!connected) {
    return;
  }

  PadSample p{padGetButtons(&slot.pad), padGetStickPos(&slot.pad, 0), padGetStickPos(&slot.pad, 1)};
  if (const int64_t closed = applet_closed_ns_.load(std::memory_order_acquire); closed != slot.applet_closed_seen) [[unlikely]] {  // port 2052
    slot.applet_closed_seen = closed;
    slot.wait_applet_release = true;
    neutral_until_ns_ = std::max<int64_t>(neutral_until_ns_, closed + 250000000LL);
  }
  if (slot.wait_applet_release) [[unlikely]]  // port 694: see Slot::wait_applet_release
    p.held = WithoutAppletPresses(slot, p.held);
  if (latch_presses_) [[unlikely]] {  // port 695 (input_switch_latch_presses)
    PadSample latched = p;
    LatchPresses(slot, latched.held, latched.right.x, latched.right.y, read);
    p = latched;
  }
  const bool sideways = REXCVAR_GET(input_joycon_sideways);
  if (g_hold_type_told.load(std::memory_order_relaxed) != int(sideways)) [[unlikely]]
    TellHoldType(sideways ? 1 : 0);
  constexpr uint32_t kWhole = HidNpadStyleTag_NpadJoyDual | HidNpadStyleTag_NpadFullKey | HidNpadStyleTag_NpadHandheld;
  uint32_t pressed;
  if (const uint32_t style = index != 0 && sideways ? padGetStyleSet(&slot.pad) : 0;
      !(style & kWhole) && (style & (HidNpadStyleTag_NpadJoyLeft | HidNpadStyleTag_NpadJoyRight))) {
    PadSample turned = p;
    pressed = PressedSideways(slot, index, turned, style);
    p = turned;
  } else {
    pressed = PressedButtons<false>(slot, index, p, false);
  }
  X_INPUT_GAMEPAD gamepad{};
  gamepad.buttons = uint16_t(pressed);
  // ZL and ZR are digital.
  gamepad.left_trigger = (pressed & rex::input::switchpad::ButtonMap::kLeftTrigger) ? 0xFF : 0;
  gamepad.right_trigger = (pressed & rex::input::switchpad::ButtonMap::kRightTrigger) ? 0xFF : 0;
  // Port 1471: a stick without a dead zone, a ring or a response of its own is the game's as HID reports it (up is positive Y, like
  // XInput). The numbers are tested as they are in the config: Sane() keeps those that make the identity an identity (what is not above
  // 0 becomes 0, a NaN too; a curve of 1 stays 1), and ShapeStickAxis gives an identity's value back.
  const rex::input::StickResponse left_response{
      REXCVAR_GET(input_left_stick_deadzone), REXCVAR_GET(input_left_stick_anti_deadzone),
      REXCVAR_GET(input_left_stick_outer_deadzone), REXCVAR_GET(input_left_stick_curve)};
  const rex::input::StickResponse right_response{
      REXCVAR_GET(input_right_stick_deadzone), REXCVAR_GET(input_right_stick_anti_deadzone),
      REXCVAR_GET(input_right_stick_outer_deadzone), REXCVAR_GET(input_right_stick_curve)};
  if (REXCVAR_GET(input_stick_outer_ring_pct) < 100 || REXCVAR_GET(input_stick_deadzone) > 0 ||
      !left_response.IsIdentity() || !right_response.IsIdentity() || REXCVAR_GET(input_right_stick_throttle)) [[unlikely]] {
    PadSample sticks = p;
    ShapeSticks(sticks, gamepad);
  } else {
    // The four axes held to 16 bits (ClampStickAxis) and stored big-endian, at once.
    const int32x4_t axes = vcombine_s32(vld1_s32(&p.left.x), vld1_s32(&p.right.x));
    static_assert(offsetof(X_INPUT_GAMEPAD, thumb_ry) == offsetof(X_INPUT_GAMEPAD, thumb_lx) + 6);
    vst1_u8(reinterpret_cast<uint8_t*>(&gamepad.thumb_lx), vrev16_u8(vreinterpret_u8_s16(vqmovn_s32(axes))));
  }
  /*
   * With the debug overlay open, L+R and the right stick move it (debug_overlay.cpp,
   * on the UI thread). While L and R are held, the game sees neither those two
   * buttons nor the right stick.
   */
  constexpr uint64_t kMoveOverlay = HidNpadButton_L | HidNpadButton_R;
  if ((p.held & kMoveOverlay) == kMoveOverlay && rex::ui::DebugOverlayOpen()) {
    // The XInput state fields are stored big-endian: they are rewritten whole.
    gamepad.buttons = static_cast<uint16_t>(
        pressed & ~uint32_t(X_INPUT_GAMEPAD_LEFT_SHOULDER | X_INPUT_GAMEPAD_RIGHT_SHOULDER | X_INPUT_GAMEPAD_RIGHT_THUMB));
    gamepad.thumb_lx = static_cast<int16_t>(0);  // nfsmw-nx: NFSMW's performance panels take it
    gamepad.thumb_ly = static_cast<int16_t>(0);
    gamepad.thumb_rx = static_cast<int16_t>(0);
    gamepad.thumb_ry = static_cast<int16_t>(0);
  }

  if (std::memcmp(&gamepad, &slot.state.gamepad, sizeof(gamepad)) != 0) {
    slot.state.gamepad = gamepad;
    slot.state_changed = true;
  }
}

/* From the profiler (switch_perf.cpp): turns the GPU A/B test lap on and off. */
extern "C" void RexSwitchPerfToggleAb(void);
/*
 * The SDK menus, on the controller
 *
 * On the PC they are function keys (see RegisterBind in rex_app.cpp): F3 debug,
 * F4 settings, F7 achievements and the tilde key for the log console. The Switch
 * has no keyboard, so they go to combinations with L+R, which no game uses
 * together with the D-pad:
 *
 *   L + R + Up    -> debug overlay (counters, statistics)
 *   L + R + Right -> settings
 *   L + R + Down  -> log console
 *   L + R + Left  -> achievements
 *   L + R + ZL    -> GPU A/B test lap (for measuring, not for playing; port 621: input_lr_zl_ab_lap)
 *   ZL + ZR + Right -> achievements (port 621: with input_achievements_zl_zr_right only)
 *   L + R + right stick -> moves the debug overlay if it is open
 *                          (its position is saved; see Poll and debug_overlay.cpp)
 *
 * It fires once per press, not while held: each shortcut stores its bit in
 * slot.menu_shortcuts with the state from the previous poll.
 *
 * Port 423: a shortcut whose buttons are all in input_menu_combo is the game
 * menu's alone and opens nothing here.
 */
namespace {
[[gnu::cold, gnu::noinline]] void OpenGameMenu(rex::ui::Window* window) {
  static std::atomic<int64_t> game_menu_last_ms{INT64_MIN / 2};
  const int64_t now_ms = SteadyMs();
  int64_t prev_ms = game_menu_last_ms.load(std::memory_order_relaxed);
  if (now_ms - prev_ms >= 500 && game_menu_last_ms.compare_exchange_strong(prev_ms, now_ms, std::memory_order_relaxed)) {
    PressMenuKey(window, rex::ui::VirtualKey::kF8);
    LogMenuShortcut("the game menu (input_menu_combo)");
  }
}
}  // namespace

void SwitchInputDriver::DispatchMenuShortcuts(Slot& slot, uint64_t held) {
  struct Shortcut {
    uint64_t button;
    rex::ui::VirtualKey keystroke;
  };
  constexpr uint64_t kModifier = HidNpadButton_L | HidNpadButton_R;
  static const Shortcut kShortcuts[] = {
      {HidNpadButton_Up, rex::ui::VirtualKey::kF3},
      // nfsmw-nx (2026-12-19): no settings (F4), log console nor achievements (F7) on Right, Down and Left; the
      // game menu (L+R+Right) has the settings and the achievements.
  };

  // Port 423 (2026-11-30; Theft4-NX's game-menu combo collision, its U21 commit 135452db): a shortcut whose buttons
  // equal the game menu's combo (input_menu_combo), or are all inside it, is the game menu's alone: holding the combo
  // opened the game menu (F8, at the end) and that SDK menu as well (Theft4's L+R+UP: the debug overlay with it). The
  // D-pad shortcuts below, the frame capture's sticks and the trigger shortcuts alike. Only a collision changes
  // anything: the default combo (A+B+X+Y+L+R) holds no D-pad button, trigger or stick press, so no shortcut is inside
  // it and every one fires as before. No key, for that reason.
  const uint64_t game_menu_combo = g_game_menu_combo.load(std::memory_order_relaxed);
  auto game_menus = [game_menu_combo](uint64_t buttons) {
    return game_menu_combo != 0 && (buttons & ~game_menu_combo) == 0;
  };

  const bool modifier = (held & kModifier) == kModifier;
  for (size_t i = 0; i < std::size(kShortcuts); ++i) {  // port 560: with input_lr_dpad_menus off none of these four opens
    const uint64_t bit = uint64_t(1) << i;
    const bool now = g_lr_dpad_menus && modifier && (held & kShortcuts[i].button) != 0 &&
                     !game_menus(kModifier | kShortcuts[i].button);  // port 423
    const bool before = (slot.menu_shortcuts & bit) != 0;
    if (now && !before) {
      const rex::ui::VirtualKey vk = kShortcuts[i].keystroke;
      PressMenuKey(window_ui_.load(std::memory_order_acquire), vk);
      REXLOG_INFO("menu shortcut: {}", rex::ui::VirtualKeyToString(vk));
    }
    slot.menu_shortcuts = now ? (slot.menu_shortcuts | bit) : (slot.menu_shortcuts & ~bit);
  }

  /*
   * S4ep2-XBLA-nx (2026-11-22, its tester: a frame capture on a button, not through a menu, whose opening and closing
   * reach the game as presses): both sticks pressed in together (L3 + R3) asks the app for a frame capture, on the next
   * frame. Only with the app's hook set (s4ep2_capture_combo); the presses still reach the game.
   */
  if (rex_switch_update_combo) {  // nfsmw (2026-12-19): L + R + Down
    const uint64_t kBitUpdate = uint64_t(1) << 22;  // a bit no other shortcut uses
    const bool now = modifier && (held & HidNpadButton_Down) != 0 && !game_menus(kModifier | HidNpadButton_Down);
    const bool before = (slot.menu_shortcuts & kBitUpdate) != 0;
    if (now && !before && !rex::ui::GameInputBlocked()) rex_switch_update_combo();
    slot.menu_shortcuts = now ? (slot.menu_shortcuts | kBitUpdate) : (slot.menu_shortcuts & ~kBitUpdate);
  }
  if (rex_switch_cheat_combo) {  // nfsmw (2026-12-27): L + R + Left
    const uint64_t kBitCheats = uint64_t(1) << 23;  // a bit no other shortcut uses
    const bool now = modifier && (held & HidNpadButton_Left) != 0 && !game_menus(kModifier | HidNpadButton_Left);
    const bool before = (slot.menu_shortcuts & kBitCheats) != 0;
    if (now && !before && !rex::ui::GameInputBlocked()) rex_switch_cheat_combo();
    slot.menu_shortcuts = now ? (slot.menu_shortcuts | kBitCheats) : (slot.menu_shortcuts & ~kBitCheats);
  }
  if (rex_switch_capture_combo) [[unlikely]] {
    const uint64_t kBitCapture = uint64_t(1) << 20;  // a bit no other shortcut uses
    constexpr uint64_t kSticks = HidNpadButton_StickL | HidNpadButton_StickR;
    const bool now = (held & kSticks) == kSticks && !game_menus(kSticks);  // port 423
    const bool before = (slot.menu_shortcuts & kBitCapture) != 0;
    if (now && !before) {
      rex_switch_capture_combo();
      LogMenuShortcut("frame capture (L3 + R3)");
    }
    slot.menu_shortcuts = now ? (slot.menu_shortcuts | kBitCapture) : (slot.menu_shortcuts & ~kBitCapture);
  }

  /*
   * Port 621 (f3-nx v1.0.0, input_achievements_zl_zr_right): the achievements list on ZL+ZR+Right (the F7 bind, as
   * L+R+Left), once per press; the buttons still reach the game.
   */
  if (g_achievements_combo) [[unlikely]] {
    const uint64_t kBitAchievements = uint64_t(1) << 21;  // a bit no other shortcut uses
    constexpr uint64_t kAchievements = HidNpadButton_ZL | HidNpadButton_ZR | HidNpadButton_Right;
    const bool now = (held & kAchievements) == kAchievements && !game_menus(kAchievements);
    const bool before = (slot.menu_shortcuts & kBitAchievements) != 0;
    if (now && !before) {
      PressMenuKey(window_ui_.load(std::memory_order_acquire), rex::ui::VirtualKey::kF7);
      LogMenuShortcut("achievements (ZL+ZR+Right)");
    }
    slot.menu_shortcuts = now ? (slot.menu_shortcuts | kBitAchievements) : (slot.menu_shortcuts & ~kBitAchievements);
  }

  /*
   * L+R+ZL starts the A/B test lap (switch_perf.cpp; it talks to the profiler, no key to the game); L+R+ZR opens the
   * system's controller applet (connect a second controller, change the player order, split a Joy-Con pair; on the UI
   * thread, like the menus). renut-ultimate (2026-11-20, port 206; sims3-nx's): both fire when the trigger is let go,
   * and only if the other trigger was not pressed during the same L+R hold. L+R+ZL+ZR (LB+RB+LT+RT) is a game's own
   * combination in some titles (The Sims 3's cheats) and now reaches the game without opening anything.
   */
  constexpr uint64_t kTriggers = HidNpadButton_ZL | HidNpadButton_ZR;
  const uint64_t triggers = held & kTriggers;
  if (modifier) slot.trigger_seen |= triggers;
  if (!triggers && slot.trigger_seen) {
    const uint64_t seen = slot.trigger_seen;
    slot.trigger_seen = 0;
    static const bool ab_lap = REXCVAR_GET(input_lr_zl_ab_lap);  // port 621
    if (game_menus(kModifier | seen)) {  // port 423
      LogMenuShortcut("none (L+R and the triggers held are in input_menu_combo: the game menu's)");
    } else if (seen == HidNpadButton_ZL && !ab_lap) {
      // Port 621 (input_lr_zl_ab_lap = false): the A/B lap is a development tool; L+R+ZL goes to the game.
    } else if (seen == HidNpadButton_ZL) {
      RexSwitchPerfToggleAb();
      LogMenuShortcut("GPU A/B tests");
    } else if (seen == HidNpadButton_ZR && !REXCVAR_GET(input_lr_zr_controllers)) {
      // Port 807 (tekken6-nx, input_lr_zr_controllers = false): L+R+ZR goes to the game.
    } else if (seen == HidNpadButton_ZR) {
      // nfsmw-nx (2026-12-06, the user: the mark it had here was only for the audio, remove it): nothing, not the
      // base's controller applet either (in a race L+R+ZR would leave the game for the system's screen).
      // nfsmw-nx (2026-12-10): a numbered mark
      // in the log, read against the per-second [fotogramas] lines (tools/scripts_sesion/marcas_usuario.py).
      static std::atomic<uint32_t> marks{0};
      REXLOG_INFO("[marca] {} from the player (L+R+ZR): the game runs badly here",
                  marks.fetch_add(1, std::memory_order_relaxed) + 1);
    } else {
      LogMenuShortcut("none (L+R+ZL+ZR goes to the game)");
    }
  }

  /*
   * blur-nx (2026-11-18): the six held together open the game menu, the application's F8 bind (on the UI thread,
   * as the menus above). The menu closes itself on + and owns every button meanwhile (rex::ui::GameInputBlocked).
   */
  const uint64_t kBitGameMenu = uint64_t(1) << 10;
  const uint64_t kGameMenu = g_game_menu_combo.load(std::memory_order_relaxed);  // input_menu_combo
  const uint64_t kGameMenuAlso = g_game_menu_combo_also.load(std::memory_order_relaxed);  // port 934 (mua2-nx)
  const bool game_menu_now = (kGameMenu != 0 && (held & kGameMenu) == kGameMenu) ||
                             (kGameMenuAlso != 0 && (held & kGameMenuAlso) == kGameMenuAlso);
  const bool game_menu_before = (slot.menu_shortcuts & kBitGameMenu) != 0;
  // Port 182 (from blur-nx, its b3108d23 of 2026-11-18; RR6's finding in Ryujinx with three pads connected): one press
  // of the combo seen by several slots at once (the same buttons on more than one pad) sent F8 once per slot in the same
  // millisecond, and the menu opened and closed again. One dispatch per 500 ms across all slots: a press of the six
  // buttons is one.
  // (Port 1471: the clock is read for a new press only; it was read at every poll.)
  if (game_menu_now && !game_menu_before) [[unlikely]] OpenGameMenu(window_ui_.load(std::memory_order_acquire));
  slot.menu_shortcuts =
      game_menu_now ? (slot.menu_shortcuts | kBitGameMenu) : (slot.menu_shortcuts & ~kBitGameMenu);
}

// Port 694: the console mode from the system (docked; the handheld pad connected and of the handheld style), logged when
// it changes. Requires mutex_ (the slots are read).
ConsoleMode SwitchInputDriver::UpdateConsoleModeLocked() {
  const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
  Slot& hh = *slots_[0];
  const bool hh_connected = padIsConnected(&hh.pad);
  const bool hh_style = (padGetStyleSet(&hh.pad) & HidNpadStyleTag_NpadHandheld) != 0;
  const ConsoleMode next = DetectConsoleMode(docked, hh_connected, hh_style);
  if (!console_mode_known_ || next != console_mode_) {
    if (console_mode_known_) {
      REXLOG_INFO("[controllers] mode: {} -> {}", ConsoleModeName(console_mode_), ConsoleModeName(next));
    } else {
      REXLOG_INFO("[controllers] mode: {}", ConsoleModeName(next));
    }
    console_mode_ = next;
    console_mode_known_ = true;
  }
  return next;
}

// Port 694: the system's controller applet, on the UI thread when there is one. One at a time (a second request while
// it is open is dropped). mutex_held: the caller (Poll) holds mutex_, so with no UI thread to run it on the applet runs
// here with that lock, as the base's own call did.
void SwitchInputDriver::RequestControllerApplet(bool prefer_multiplayer, bool mutex_held) {
  if (applet_busy_.exchange(true, std::memory_order_acq_rel)) {
    REXLOG_INFO("controller applet: duplicate request ignored (applet already running)");
    return;
  }
  // On the UI thread the applet takes mutex_ itself, after the caller's Poll let it go: so with the lock held it is queued
  // (Deferred never runs inline; CallInUIThread would on the UI thread itself and wait for a lock its own thread holds).
  // Audit: a queued call can outlive the driver (shutdown): it runs only while this driver is still the one Setup made.
  auto show = [this, prefer_multiplayer] {
    if (g_rex_switch_input_driver.load(std::memory_order_acquire) != this) return;
    ShowControllerApplet(prefer_multiplayer, /*mutex_held=*/false);
  };
  rex::ui::Window* const window = window_ui_.load(std::memory_order_acquire);
  const bool queued = window && (mutex_held ? window->app_context().CallInUIThreadDeferred(show)
                                            : window->app_context().CallInUIThread(show));
  if (!queued) {
    ShowControllerApplet(prefer_multiplayer, mutex_held);
  }
}

void SwitchInputDriver::ShowControllerApplet(bool prefer_multiplayer, bool mutex_held) {
  HidLaControllerSupportArg arg;
  hidLaCreateControllerSupportArg(&arg);
  if (!pairing_plan_) {  // the base's own: 0-4 players, several allowed
    arg.hdr.player_count_min = 0;
    arg.hdr.player_count_max = static_cast<s8>(kPlayerCount);
    arg.hdr.enable_take_over_connection = 1;  // the controllers already connected stay
    arg.hdr.enable_left_justify = 1;          // players numbered without gaps
    arg.hdr.enable_permit_joy_dual = 1;       // a Joy-Con pair is one player
    arg.hdr.enable_single_mode = 0;           // several players (single Joy-Cons sideways allowed)
    HidLaControllerSupportResultInfo info{};
    const Result rc = hidLaShowControllerSupport(&info, &arg);
    if (R_FAILED(rc)) {
      REXLOG_WARN("controller applet: failed (0x{:08X})", rc);
    } else {
      REXLOG_INFO("controller applet: {} player(s), selected npad {}", int(info.player_count), int(info.selected_id));
    }
    // Port 2052: told by a time that each slot looks at in its next Poll; the caller may hold mutex_ (with no UI thread, or on it).
    if (REXCVAR_GET(input_applet_release)) applet_closed_ns_.store(SteadyNs(), std::memory_order_release);
    applet_busy_.store(false, std::memory_order_release);
    return;
  }
  ConsoleMode mode = ConsoleMode::kHandheld;
  int wireless = 0;
  {
    std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
    if (!mutex_held) lock.lock();
    for (size_t i = 0; i < kSlotCount; ++i) {
      padUpdate(&slots_[i]->pad);
    }
    mode = UpdateConsoleModeLocked();
    for (size_t i = 1; i < kSlotCount; ++i) {
      if (padIsConnected(&slots_[i]->pad)) {
        ++wireless;
      }
    }
  }
  const int human_count = (mode == ConsoleMode::kHandheld) ? (prefer_multiplayer ? std::max(2, 1 + wireless) : (1 + wireless))
                                                           : std::max(1, wireless);
  const PairingPlan plan = PlanControllerSupport(mode, static_cast<int>(kPlayerCount), human_count);
  arg.hdr.player_count_min = static_cast<s8>(plan.min_players);
  arg.hdr.player_count_max = static_cast<s8>(plan.max_players);
  arg.hdr.enable_take_over_connection = 1;  // the controllers already connected stay
  arg.hdr.enable_left_justify = 1;          // players numbered without gaps
  arg.hdr.enable_permit_joy_dual = 1;       // a Joy-Con pair is one player
  arg.hdr.enable_single_mode = plan.single_mode ? 1 : 0;
  HidLaControllerSupportResultInfo info{};
  REXLOG_INFO("controller applet: opening (mode={} wireless={} humans={} min={} max={} single={})", ConsoleModeName(mode),
              wireless, human_count, plan.min_players, plan.max_players, plan.single_mode);
  const Result rc = hidLaShowControllerSupportForSystem(&info, &arg, false);
  if (R_FAILED(rc)) {
    REXLOG_WARN("controller applet: failed (0x{:08X})", rc);
  } else {
    REXLOG_INFO("controller applet: {} player(s), selected npad {}", int(info.player_count), int(info.selected_id));
  }
  {
    std::unique_lock<std::mutex> lock(mutex_, std::defer_lock);
    if (!mutex_held) lock.lock();
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    last_auto_applet_ns_ = now;
    neutral_until_ns_ = now + 250000000LL;  // 250 ms after the applet: neutral
    const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
    for (size_t i = 0; i < kSlotCount; ++i) {
      Slot& slot = *slots_[i];
      padUpdate(&slot.pad);
      const bool conn = !(i == 0 && docked) && padIsConnected(&slot.pad);
      slot.disconnected_since_ns = 0;
      slot.taps.Clear(conn ? padGetButtons(&slot.pad) : 0);
      slot.flick.Clear();
      slot.wait_applet_release = true;
      slot.state.gamepad = {};
      slot.state_changed = true;
      if (conn != slot.connected) {
        slot.connected = conn;
        slot.id = conn ? DeviceId((uint64_t(++connection_counter_) << 32) | (kDeviceIdTag << 8) | i) : DeviceId::kInvalid;
        slot.key_buttons = 0;
        slot.repeat_state = RepeatState::kIdle;
        slot.vibration_count = 0;
      }
    }
    UpdateConsoleModeLocked();
  }
  applet_busy_.store(false, std::memory_order_release);
}

SwitchInputDriver::Slot* SwitchInputDriver::FindSlot(DeviceId id, bool read) {
  const size_t index = static_cast<uint64_t>(id) & 0xFF;
  if (id == DeviceId::kInvalid || index >= kSlotCount) {
    return nullptr;
  }
  Slot* slot = slots_[index].get();
  if (const int32_t reuse_us = REXCVAR_GET(input_poll_reuse_us); reuse_us > 0 && !latch_presses_) {  // port 1027
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    const uint64_t frame = rex::latency::SwapCount();
    if (!rex::input::switchpad::ReusePoll(now, slot->last_poll_ns, reuse_us, frame, slot->last_poll_frame)) {
      Poll(index, read);
      slot->last_poll_ns = now;
      slot->last_poll_frame = frame;
    }
  } else {
    Poll(index, read);
  }
  return slot->connected && slot->id == id ? slot : nullptr;
}

[[gnu::cold, gnu::noinline]] static void SayNoPads(bool mode_changed, const char* mode) {  // port 1476
  REXLOG_INFO("[controllers] {} in {} mode with no pads connected: opening controller applet",
              mode_changed ? "mode changed" : "all controllers disconnected", mode);
}

// Port 1910 (host code round, 2026-12-28): the look finds the devices in numbers; their names and texts are made only when one is another
// than before (20 times a second they were made and thrown away again).
static constexpr const char* kPadNames[] = {"Nintendo Switch (handheld)", "Pro Controller", "Joy-Con (L/R)",
                                            "Joy-Con (L)", "Joy-Con (R)", "Nintendo Switch controller"};
[[gnu::cold]] void SwitchInputDriver::EnumerateDevices(std::vector<DeviceInfo>& out) {
  for (const ListedPad& pad : listed_) {
    if (pad.id == DeviceId::kInvalid) continue;
    const size_t i = static_cast<uint64_t>(pad.id) & 0xFF;
    DeviceInfo info;
    info.id = pad.id;
    info.name = kPadNames[pad.name];
    static_assert(kSlotCount <= 10);
    char guid[] = "switch-npad-0";
    guid[sizeof(guid) - 2] = char('0' + i);
    info.guid = i == 0 ? "switch-handheld" : guid;
    info.synthetic = false;
    info.player_number = pad.player_number;
    out.push_back(std::move(info));
  }
}

bool SwitchInputDriver::LookForDevices() {
  if (!initialized_) {
    return false;
  }
  std::array<ListedPad, kSlotCount> seen{};
  bool any = false;
  bool auto_pair = false;
  std::unique_lock<std::mutex> lock(mutex_);
  ConsoleMode mode = ConsoleMode::kDocked;
  bool mode_to_wireless = false;
  const bool plan = pairing_plan_;
  for (size_t i = 0; i < kSlotCount; ++i) Poll(i);
  if (plan) {  // port 694
    const ConsoleMode prev_mode = console_mode_;
    const bool was_known = console_mode_known_;
    mode = UpdateConsoleModeLocked();
    mode_to_wireless = was_known && prev_mode == ConsoleMode::kHandheld && mode != ConsoleMode::kHandheld;
  }
  // tekken6-nx (2026-12-12, input_handheld_player_one): decided after slot 0 (the handheld) is polled.
  const bool handheld_first = !plan && slots_[0]->connected && REXCVAR_GET(input_handheld_player_one) &&
                              appletGetOperationMode() == AppletOperationMode_Handheld;
  for (size_t i = 0; i < kSlotCount; ++i) {
    const Slot& slot = *slots_[i];
    if (!slot.connected) {
      continue;
    }
    uint32_t player_num = rex::input::switchpad::PlayerNumberOfSlot(i, handheld_first);  // port 806
    if (plan) {  // port 694: the mode's own numbers (a slot the mode leaves out is no device)
      player_num = AssignPlayerNumber(mode, i);
      if (player_num == UINT32_MAX) {
        continue;
      }
    }
    ListedPad& pad = seen[i];
    any = true;
    pad.id = slot.id;
    const uint32_t style = padGetStyleSet(&slot.pad);
    pad.name = i == 0                                   ? 0
               : (style & HidNpadStyleTag_NpadFullKey)  ? 1
               : (style & HidNpadStyleTag_NpadJoyDual)  ? 2
               : (style & HidNpadStyleTag_NpadJoyLeft)  ? 3
               : (style & HidNpadStyleTag_NpadJoyRight) ? 4
                                                        : 5;
    // ilomilo-nx (2026-11-25): the Switch's own player number (the handheld and No1 player 1, NoN player N), which
    // InputSystem makes the guest user (input_switch_player_numbers).
    if (REXCVAR_GET(input_switch_player_numbers) && !(i == 0 && REXCVAR_GET(input_switch_handheld_last)) &&  // port 748
        player_num != rex::input::switchpad::kNoNumber)  // port 806: No4 with the handheld first has none
      pad.player_number = player_num;
  }
  if (plan) {  // port 694: no controller left after one was (or after leaving handheld mode): the applet
    if (any) {
      had_connected_pad_ = true;
    } else if ((had_connected_pad_ || mode_to_wireless) && mode != ConsoleMode::kHandheld &&
               window_ui_.load(std::memory_order_acquire) && !applet_busy_.load(std::memory_order_acquire)) {
      const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count();
      if (now - setup_ns_ >= 3000000000LL && now - last_auto_applet_ns_ >= 5000000000LL) {
        last_auto_applet_ns_ = now;
        had_connected_pad_ = false;
        auto_pair = true;
        SayNoPads(mode_to_wireless, ConsoleModeName(mode));
      }
    }
  }
  lock.unlock();
  if (auto_pair) {
    RequestControllerApplet();
  }
  static_assert(std::has_unique_object_representations_v<ListedPad>);
  if (std::memcmp(&seen, &listed_, sizeof(seen)) == 0) [[likely]] return false;
  listed_ = seen;
  return true;
}

void SwitchInputDriver::OnDevicesAssigned(const std::vector<DeviceInfo>& devices) {
  std::lock_guard<std::mutex> lock(mutex_);
  for (size_t i = 0; i < kSlotCount; ++i) {
    auto& slot = slots_[i];
    if (!slot) continue;
    uint32_t ordinal = 0;
    const DeviceInfo* assigned = nullptr;
    for (const DeviceInfo& device : devices)
      if (device.id == slot->id) ordinal = device.ordinal, assigned = &device;
    slot->ordinal = ordinal;
    // banjo-nx (2026-10-21): which controller is which player, in the log (two-player checks).
    if (assigned) {
      REXLOG_INFO("controller: {} ({}) is player {}", assigned->name,
                  i == 0 ? std::string("handheld") : "No" + std::to_string(i), ordinal + 1);
    }
  }
}

X_RESULT SwitchInputDriver::GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) {
  std::lock_guard<std::mutex> lock(mutex_);
  Slot* slot = FindSlot(id, /*read=*/true);
  if (!slot) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // Make sure packet_number is only incremented by 1, even if there have been
  // multiple updates between GetState calls. Also track `is_active` to
  // increment the packet number if it changed.
  const bool is_active = this->is_active();
  if (is_active != slot->is_active || (is_active && slot->state_changed)) {
    slot->state.packet_number = uint32_t(slot->state.packet_number) + 1;
    slot->is_active = is_active;
    slot->state_changed = false;
  }
  std::memcpy(out_state, &slot->state, sizeof(*out_state));
  if (!is_active) {
    // Simulate an "untouched" controller.
    std::memset(&out_state->gamepad, 0, sizeof(out_state->gamepad));
  }
  return X_ERROR_SUCCESS;
}

X_RESULT SwitchInputDriver::GetDeviceCapabilities(DeviceId id, uint32_t flags,
                                                  X_INPUT_CAPABILITIES* out_caps) {
  (void)flags;
  if (!out_caps) {
    return X_ERROR_BAD_ARGUMENTS;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Slot* slot = FindSlot(id);
  if (!slot) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  std::memset(out_caps, 0, sizeof(*out_caps));
  out_caps->type = 0x01;      // XINPUT_DEVTYPE_GAMEPAD
  out_caps->sub_type = 0x01;  // XINPUT_DEVSUBTYPE_GAMEPAD
  const bool handheld = slot->npad_id == HidNpadIdType_Handheld;
  out_caps->flags = handheld ? 0 : X_INPUT_CAPS_WIRELESS;
  out_caps->gamepad.buttons = 0xF3FF;
  out_caps->gamepad.left_trigger = 0xFF;
  out_caps->gamepad.right_trigger = 0xFF;
  out_caps->gamepad.thumb_lx = static_cast<int16_t>(0xFFFFu);
  out_caps->gamepad.thumb_ly = static_cast<int16_t>(0xFFFFu);
  out_caps->gamepad.thumb_rx = static_cast<int16_t>(0xFFFFu);
  out_caps->gamepad.thumb_ry = static_cast<int16_t>(0xFFFFu);
  out_caps->vibration.left_motor_speed = 0xFFFFu;
  out_caps->vibration.right_motor_speed = 0xFFFFu;
  return X_ERROR_SUCCESS;
}

// Port 1476 (host code round, 2026-12-27): a game sets the motors every frame, nearly always to what they have: that way alone is
// SetDeviceVibration now; a controller's motors looked up (with the log's lines) and a changed value sent are functions of their own.
[[gnu::cold, gnu::noinline]] bool SwitchInputDriver::SetUpRumble(Slot& slot, uint32_t npad, uint32_t style, int count) {
  Result rc = hidInitializeVibrationDevices(slot.vibration_handles.data(), count, HidNpadIdType(npad),
                                            static_cast<HidNpadStyleTag>(style));
  if (R_FAILED(rc)) {
    slot.vibration_count = 0;
    // renut-ultimate (2026-11-10, rumble on by default): the first few failures logged, as the sends below.
    static uint32_t init_failures = 0;
    if (init_failures++ < 4)
      REXLOG_WARN("input: rumble could not be set up on npad {} (style 0x{:X}): 0x{:X}", npad, style,
                  unsigned(rc));
    return false;
  }
  slot.vibration_npad_id = HidNpadIdType(npad);
  slot.vibration_style = style;
  slot.vibration_count = count;
  slot.vibration_sent = false;  // new or reassigned controller: it needs the state sent
  // renut-ultimate (2026-11-10): once per controller layout (a new pad, a Joy-Con pair split or joined).
  REXLOG_INFO("input: rumble ready on npad {} ({}, {} motor{})", npad,
              style == HidNpadStyleTag_NpadHandheld   ? "handheld"
              : style == HidNpadStyleTag_NpadFullKey  ? "Pro Controller"
              : style == HidNpadStyleTag_NpadJoyDual  ? "Joy-Con pair"
              : style == HidNpadStyleTag_NpadJoyLeft  ? "left Joy-Con"
                                                      : "right Joy-Con",
              count, count == 1 ? "" : "s");
  return true;
}

[[gnu::cold, gnu::noinline]] static void SayRumbleFailed(uint32_t npad, uint32_t result) {
  static uint32_t send_failures = 0;  // renut-ultimate (2026-11-10)
  if (send_failures++ < 4)
    REXLOG_WARN("input: rumble send failed on npad {}: 0x{:X}", npad, result);
}
// renut-ultimate (2026-11-10): the game's first rumble, once a run (the tests' proof that it reaches the pad).
[[gnu::cold, gnu::noinline]] static void SayFirstRumble(uint32_t npad, float heavy, float light) {
  REXLOG_INFO("input: first rumble sent to npad {} (heavy motor {:.2f}, light {:.2f})", npad, heavy, light);
}

// Port 1570: the game menu's test of the rumble's strength (rex/input/rumble_test_rule.h).
[[gnu::cold]] X_RESULT SwitchInputDriver::TestDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration, uint32_t ms) {
  test_ms_ = std::max(ms, uint32_t(1));
  const X_RESULT result = SetDeviceVibration(id, vibration);
  test_ms_ = 0;
  return result;
}

// Port 1570: as the last Poll left it (EnumerateDevices polls every slot).
[[gnu::cold]] X_INPUT_GAMEPAD SwitchInputDriver::DeviceInput(DeviceId id) {
  const size_t index = static_cast<uint64_t>(id) & 0xFF;
  std::lock_guard<std::mutex> lock(mutex_);
  if (id == DeviceId::kInvalid || index >= kSlotCount) return {};
  const Slot& slot = *slots_[index];
  return slot.connected && slot.id == id ? slot.state.gamepad : X_INPUT_GAMEPAD{};
}

[[gnu::noinline]] X_RESULT SwitchInputDriver::SendRumble(Slot& slot, uint16_t left, uint16_t right, uint32_t test_ms) {
  // XInput's left motor is the heavy low-frequency one, the right motor the
  // light high-frequency one.
  HidVibrationValue value{};
  value.amp_low = float(left) / 65535.0f;
  value.freq_low = 160.0f;
  value.amp_high = float(right) / 65535.0f;
  value.freq_high = 320.0f;
  std::array<HidVibrationValue, 2> values = {value, value};
  if (RumbleThreadOn() &&  // blur-nx (2026-11-17, audit #6): sent by the rumble thread when it runs
      Rumble().Post(slot.npad_id, slot.vibration_handles.data(), slot.vibration_count, values, test_ms)) {
  } else if (const Result rc = hidSendVibrationValues(slot.vibration_handles.data(), values.data(), slot.vibration_count);
      R_FAILED(rc)) {
    slot.vibration_sent = false;  // retried on the next call
    SayRumbleFailed(unsigned(slot.npad_id), unsigned(rc));
    return X_ERROR_FUNCTION_FAILED;
  }
  static bool first_rumble_logged = false;
  if (!first_rumble_logged && (left || right) && test_ms == 0) {
    first_rumble_logged = true;
    SayFirstRumble(unsigned(slot.npad_id), value.amp_low, value.amp_high);
  }
  slot.vibration_sent = test_ms == 0;  // port 1570: after a test the game's value is sent, whatever it is
  slot.vibration_left = left;
  slot.vibration_right = right;
  return X_ERROR_SUCCESS;
}

X_RESULT SwitchInputDriver::SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) {
  std::lock_guard<std::mutex> lock(mutex_);
  Slot* slot = FindSlot(id);
  if (!slot) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  HidNpadIdType npad_id = slot->npad_id;
  uint32_t style = 0;
  int count = 0;
  if (slot->npad_id == HidNpadIdType_Handheld) {
    style = HidNpadStyleTag_NpadHandheld;
    count = 2;
  } else {
    const uint32_t attached = hidGetNpadStyleSet(npad_id);
    if (attached & HidNpadStyleTag_NpadFullKey) {
      style = HidNpadStyleTag_NpadFullKey;
      count = 2;
    } else if (attached & HidNpadStyleTag_NpadJoyDual) {
      style = HidNpadStyleTag_NpadJoyDual;
      count = 2;
    } else if (attached & HidNpadStyleTag_NpadJoyLeft) {
      style = HidNpadStyleTag_NpadJoyLeft;
      count = 1;
    } else if (attached & HidNpadStyleTag_NpadJoyRight) {
      style = HidNpadStyleTag_NpadJoyRight;
      count = 1;
    } else {
      // Nothing that can rumble.
      return X_ERROR_SUCCESS;
    }
  }

  if (!slot->vibration_count || slot->vibration_npad_id != npad_id ||
      slot->vibration_style != style) [[unlikely]] {
    if (!SetUpRumble(*slot, uint32_t(npad_id), style, count)) return X_ERROR_FUNCTION_FAILED;
  }

  // Port 543 (wwe2k14-nx v1.0.1, input_rumble_shaped, off): the shaped path. The values go to the shaper thread (zeros
  // while the SDK's menus have the input, as the pads' buttons read unpressed there); if that thread is not running
  // the base's path below sends them as before.
  X_INPUT_VIBRATION weaker{};
  if (vibration && ShapedRumbleOn()) {
    const bool active = is_active() || test_ms_ != 0;  // port 1570: the menu's own test is felt
    if (Shaped().Set(npad_id, style, slot->vibration_handles.data(), slot->vibration_count,
                     active ? uint16_t(vibration->left_motor_speed) : uint16_t(0),
                     active ? uint16_t(vibration->right_motor_speed) : uint16_t(0)))
      return X_ERROR_SUCCESS;
    // Port 1570: InputSystem left the strength to the shaper (its gain), which does not run.
    const int32_t strength = RumbleStrength(true, REXCVAR_GET(input_rumble_intensity));
    weaker.left_motor_speed = ScaleMotor(vibration->left_motor_speed, strength);
    weaker.right_motor_speed = ScaleMotor(vibration->right_motor_speed, strength);
    vibration = &weaker;
  }

  // See the vibration_sent comment in Slot: same value as the last one sent, nothing to do.
  const uint16_t left = uint16_t(vibration->left_motor_speed);
  const uint16_t right = uint16_t(vibration->right_motor_speed);
  // blur-nx (2026-11-17, audit #6): a send the rumble thread could not make is made again.
  if (RumbleThreadOn() && Rumble().TakeFailed(npad_id))
    slot->vibration_sent = false;
  if (slot->vibration_sent && slot->vibration_left == left &&
      slot->vibration_right == right) {
    return X_ERROR_SUCCESS;
  }

  return SendRumble(*slot, left, right, test_ms_);
}

X_RESULT SwitchInputDriver::GetDeviceKeystroke(DeviceId id, uint32_t flags,
                                               X_INPUT_KEYSTROKE* out_keystroke) {
  (void)flags;
  if (!out_keystroke) {
    return X_ERROR_BAD_ARGUMENTS;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  Slot* slot = FindSlot(id);
  if (!slot) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // If input is not active (e.g. due to a dialog overlay), force buttons to
  // "unpressed". The algorithm will automatically send UP events when
  // 'is_active' goes low and DOWN events when it goes high again.
  const bool is_active = this->is_active();
  const uint64_t curr_butts =
      is_active ? (static_cast<uint64_t>(static_cast<uint16_t>(slot->state.gamepad.buttons)) |
                   AnalogToKeyfield(slot->state.gamepad))
                : uint64_t(0);

  // Port 1020 (torchlight-nx): let go since the last call: no repeat; its KEYUP follows below.
  if (slot->repeat_state != RepeatState::kIdle && REXCVAR_GET(input_keystroke_repeat_held) &&
      !RepeatButtonHeld(curr_butts, slot->repeat_index)) {
    slot->repeat_state = RepeatState::kIdle;
  }

  // Handle repeating
  const auto guest_now = static_cast<uint32_t>(rex::chrono::Clock::QueryGuestUptimeMillis());
  if (slot->repeat_state == RepeatState::kWaiting &&
      (slot->repeat_time + kRepeatDelayMs < guest_now)) {
    slot->repeat_state = RepeatState::kRepeating;
  }
  if (slot->repeat_state == RepeatState::kRepeating &&
      (slot->repeat_time + kRepeatRateMs < guest_now)) {
    slot->repeat_time = guest_now;
    rex::ui::VirtualKey vk = kVkLookup.at(slot->repeat_index);
    out_keystroke->virtual_key = uint16_t(vk);
    out_keystroke->unicode = 0;
    // InputSystem stamps the guest user this device is assigned to.
    out_keystroke->user_index = 0;
    out_keystroke->hid_code = 0;
    out_keystroke->flags = X_INPUT_KEYSTROKE_KEYDOWN | X_INPUT_KEYSTROKE_REPEAT;
    return X_ERROR_SUCCESS;
  }

  const uint64_t butts_changed = curr_butts ^ slot->key_buttons;
  if (!butts_changed) {
    return X_ERROR_EMPTY;
  }

  // First try to clear buttons with up events. This is to match xinput
  // behavior when transitioning thumb sticks, e.g. so that THUMB_UPLEFT is
  // up before THUMB_LEFT is down.
  for (auto [clear_pass, pass] = std::tuple{true, 0}; pass < 2; clear_pass = false, pass++) {
    for (uint8_t i = 0; i < uint8_t(std::size(kVkLookup)); i++) {
      const uint64_t fbutton = uint64_t(1) << i;
      if (!(butts_changed & fbutton)) {
        continue;
      }
      rex::ui::VirtualKey vk = kVkLookup.at(i);
      if (vk == rex::ui::VirtualKey::kNone) {
        continue;
      }

      out_keystroke->virtual_key = uint16_t(vk);
      out_keystroke->unicode = 0;
      out_keystroke->user_index = 0;
      out_keystroke->hid_code = 0;

      const bool is_pressed = curr_butts & fbutton;
      if (clear_pass && !is_pressed) {
        out_keystroke->flags = X_INPUT_KEYSTROKE_KEYUP;
        slot->key_buttons &= ~fbutton;
        slot->repeat_state = RepeatState::kIdle;
        return X_ERROR_SUCCESS;
      }
      if (!clear_pass && is_pressed) {
        out_keystroke->flags = X_INPUT_KEYSTROKE_KEYDOWN;
        slot->key_buttons |= fbutton;
        slot->repeat_state = RepeatState::kWaiting;
        slot->repeat_index = i;
        slot->repeat_time = guest_now;
        return X_ERROR_SUCCESS;
      }
    }
  }
  return X_ERROR_EMPTY;
}

// blur-nx (2026-11-18, the game menu): the button maps built again from input_p1_* ... input_p4_* (set them first).
void RebuildButtonMaps() { BuildButtonTables(); }

// blur-nx (2026-11-18): the game menu's buttons from now on (input_menu_combo's form); false (nothing changed) when the
// text is not two or more known buttons.
bool SetGameMenuCombo(const std::string& text) {
  const uint64_t mask = ParseMenuCombo(text);
  if (mask == 0) return false;
  g_game_menu_combo.store(mask, std::memory_order_relaxed);
  REXLOG_INFO("game menu buttons: {}", text);
  return true;
}

}  // namespace rex::input::nx

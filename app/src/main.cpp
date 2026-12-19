
// renut - ReXGlue Recompiled Project
//
// This file is yours to edit. 'rexglue migrate' will NOT overwrite it.

#include "generated/renut_init.h"

#include "renut_app.h"

// Port 395 (Gears-NX, StevensND/Gears-NX 1.0.0, GPL-3.0; 2026-11-27): the handheld GPU profile's request and check
// (RexSwitchApmApply: its StillMemoryDuring poll, about 1.5 s) on a thread of its own, joined at OnShutdown
// (std::thread::detach throws ENOSYS on the Switch), so the start no longer waits for it before making the window.
REXCVAR_DEFINE_BOOL(switch_apm_on_thread, true, "Switch",
                    "The handheld GPU profile's request and check on a thread of its own, so the start does not wait "
                    "about 1.5 s for it (Gears-NX). false: on the start's own thread, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_DEFINE_APP(renut, RenutApp::Create)

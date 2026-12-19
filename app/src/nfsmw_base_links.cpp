// nfsmw-nx (2026-12-02, rebase, decision B): what the base SDK takes from the base app's sources that the 287's app
// build (cmake/nfsmw_287_app.cmake) leaves out. The same definitions as src/me/me_native_system.cpp, where the base
// keeps them: the SDK's vblank worker (sdk/src/graphics/graphics_system.cpp) reads both.
#include <cstdint>

#include <rex/cvar.h>

// Port 172 (from fnxf_xiii): the guest's vblanks follow the display's refreshes. Off, as in the base: nothing sets
// g_display_refresh_wait in this build (the base's display_sync.cpp is not in it).
REXCVAR_DEFINE_BOOL(banjo_vblank_from_display, false, "GPU",
                    "The guest's vblanks follow the display's refreshes (its vsync event), the 60 Hz timer only while "
                    "none comes for 1.5 periods. false: the timer, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace rex::graphics {
uint64_t (*g_display_refresh_wait)(uint64_t seen, uint64_t timeout_ns) = nullptr;
}

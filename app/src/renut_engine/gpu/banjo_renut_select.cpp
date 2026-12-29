// banjo-nx: the boot-time choice between banjo-nx's native renderer and Renut's (banjo_renut_select.h).
#include "renut_engine/gpu/banjo_renut_select.h"

#include <algorithm>
#include <string>

#include <rex/cvar.h>
#include <rex/logging/macros.h>

REXCVAR_DEFINE_STRING(banjo_renderer, "native", "Banjo",
                      "Renderer, chosen at boot. native = banjo-nx's own native renderer (the default; the exact "
                      "reference, with every banjo_* GPU and ring key). renut = Renut's Direct3D-level renderer "
                      "(github.com/masterspike52/reNut): N&B's Direct3D runs natively through plume, with no PM4 and no "
                      "EDRAM tile model; its own renut_* keys apply. emulated (katamari-nx, PC only) = the SDK's "
                      "emulated Xbox 360 GPU (gpu_plugin = \"xenos\"): the game's own command stream, the reference "
                      "image for a picture question (slow)")
    .allowed({"native", "renut", "emulated"})
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(RENUT_HOOK_BISECT)
// Port 746 (the idea is Project G.E.C.K.'s fo3_hooks_off / fo3_hooks_only; written anew).
REXCVAR_DEFINE_STRING(renut_hooks_off, "", "Renut",
                      "A RENUT_HOOK_BISECT build: the hooks left to the game's own functions, as "
                      "\"sub_XXXXXXXX,sub_YYYYYYYY\". Empty: none")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_STRING(renut_hooks_only, "", "Renut",
                      "A RENUT_HOOK_BISECT build: when set, only these hooks run. Empty: all but renut_hooks_off's")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#endif

namespace banjo::renut_gpu {

#if defined(RENUT_HOOK_BISECT)
namespace {
// Whether 'name' is an item of 'list' (commas, blanks around an item left out).
bool ListHas(const std::string &list, const std::string &name) {
  size_t at = 0;
  while (at < list.size()) {
    const size_t comma = std::min(list.find(',', at), list.size());
    const size_t first = list.find_first_not_of(' ', at);
    if (first < comma) {
      const size_t last = list.find_last_not_of(' ', comma - 1);
      if (list.compare(first, last + 1 - first, name) == 0)
        return true;
    }
    at = comma + 1;
  }
  return false;
}
}  // namespace
bool HookEnabled(const char *name) {
  const std::string only = REXCVAR_GET(renut_hooks_only), off = REXCVAR_GET(renut_hooks_off);
  const bool on = (only.empty() || ListHas(only, name)) && !ListHas(off, name);
  if (!on)
    REXLOG_INFO("[renut] hook {} off: the game's own function runs (renut_hooks_off / renut_hooks_only)", name);
  return on;
}
#endif

// Port 1400 (banjo_renut_select.h). 'hook' started once more: the choice is read now, so it runs Renut's function or comes back
// here with it (never a second time round).
void RunInactiveHook(PPCContext& ctx, uint8_t* base, PPCFunc* hook, PPCFunc* original) {
  if (detail::g_active == 0 && detail::LatchActive()) {
    hook(ctx, base);
    return;
  }
  PreservedNonVolatiles keep(ctx);
  ::rex::ppc::CallGuest(original, ctx, base);
}

// banjo-nx (2026-10-19, CPU proposal 22): Active is inline (banjo_renut_select.h), a byte load after the first call.
namespace detail {
int8_t g_active = 0;
bool LatchActive() {
#if BANJO_SWITCH_NO_VULKAN
  // banjo-nx (2026-10-20): a Switch build without the Vulkan driver has only Renut's renderer on deko3d (the native
  // renderer and the emulated GPU need Vulkan).
  static const bool active = [] {
    if (REXCVAR_GET(banjo_renderer) != "renut")
      REXLOG_WARN("banjo_renderer = \"{}\" needs Vulkan, which this build does not have: Renut's renderer on deko3d "
                  "instead", REXCVAR_GET(banjo_renderer));
    return true;
  }();
#else
  // banjo-nx (2026-10-29, title update 3): the native renderer (app/src/me, app/src/native) reads the base game's
  // CDevice layout, which title update 3 changed (4 bytes more from 0x2AC0, 8 from 0x2E30; render/draw.h); it is kept
  // as source only, and Renut's renderer runs whatever banjo_renderer says.
  static const bool active = [] {
    // katamari-nx (2026-11-01, the user's question about the presents screen): the emulated GPU as a reference. With
    // Renut inactive its hooks run the game's own Direct3D and the app loads the SDK's GPU plugin (renut_app.h).
    if (REXCVAR_GET(banjo_renderer) == "emulated") {
      REXLOG_WARN("banjo_renderer = \"emulated\": the SDK's emulated Xbox 360 GPU (gpu_plugin), Renut's renderer off");
      return false;
    }
    if (REXCVAR_GET(banjo_renderer) != "renut")
      REXLOG_WARN("banjo_renderer = \"{}\": the native renderer reads the base game's Direct3D device layout, not "
                  "title update 3's: Renut's renderer instead", REXCVAR_GET(banjo_renderer));
    return true;
  }();
#endif
  g_active = active ? 1 : -1;
  return active;
}
}  // namespace detail

}  // namespace banjo::renut_gpu

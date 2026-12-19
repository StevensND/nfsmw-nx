// The creation of the game's D3D device. CreateDevice (825A1658) is the game's: it allocates the device (20,608
// bytes) and keeps it in the global 0x82A2CF60. Then the engine is told (Video::SetGuestDevice): with the guest's
// device ready, the pump of the SDK's menus (overlay/app_integration.cpp) only presents when the game stops
// presenting, and then repeats its last frame. Without that notice it presented an empty image every 16 ms between
// the game's frames.
#include <rex/hook.h>
#include <rex/types.h>

#include "renut_engine/gpu/backend/video.h"
#include "renut_engine/gpu/backend/queued.h"
#include "renut_engine/gpu/d3d/d3d.h"
#include "seleccion.h"
#include "renut_engine/gpu/guest/guest_memory.h"

using namespace renut::gpu;

DK_NFSMW_ORIGINAL(sub_825A1658);

// HRESULT CreateDevice(...) [825A1658]: the device is left in the global.
DK_NFSMW_GANCHO_CRUDO(sub_825A1658) {
  __imp__sub_825A1658(ctx, base);
  if (const auto *global = GuestPtr<const be_u32>(d3d::kDeviceGlobal)) {
    if (const u32 dev = *global)
      Video::SetGuestDevice(dev);
  }
  // Diagnostics: the byte that decides whether the scene goes through the ZPass (824431F0 reads it; nobody writes
  // it).
  if (const auto *zpass = GuestPtr<const u8>(0x82A2CEDA))
    REXLOG_INFO("[deko3d_d3d] byte de ZPass 0x82A2CEDA = {}", u32(*zpass));
}

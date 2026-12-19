// Port 951 (hydro-thunder-nx, 2026-12-16): D3DPRESENT_PARAMETERS with DisableAutoFrontBuffer clear (the Direct3D 9 default; Hydro
// Thunder Hurricane's own) ask the device for an automatic front buffer, a texture of the back buffer's size that D3DDevice_Present
// resolves the back buffer into before the Swap. InitializePresentationParameters (hooks/device.cpp) used to log "not supported" and
// go on without one, so such a game showed nothing. The rule here is pure (tools/tests/auto_front_buffer_rule_test.cpp).
#pragma once

#include <cstdint>

namespace renut::gpu::native {

// The largest edge of an automatic front buffer: the Xbox 360's own limit for a texture (and far above any back buffer).
constexpr uint32_t kAutoFrontBufferMaxEdge = 8192;

enum class AutoFrontBufferAction : uint8_t {
  kNone,    // the game disabled it (DisableAutoFrontBuffer): nothing to make, as always
  kMake,    // make the texture
  kSkipped  // asked for, but not made (the key is off, or an edge is 0 or past the limit): as before this port, with a message
};

constexpr AutoFrontBufferAction AutoFrontBufferRule(bool key_on, uint32_t disable_auto_front_buffer, uint32_t width,
                                                    uint32_t height) {
  if (disable_auto_front_buffer)
    return AutoFrontBufferAction::kNone;
  if (!key_on || width == 0 || height == 0 || width > kAutoFrontBufferMaxEdge || height > kAutoFrontBufferMaxEdge)
    return AutoFrontBufferAction::kSkipped;
  return AutoFrontBufferAction::kMake;
}

}  // namespace renut::gpu::native

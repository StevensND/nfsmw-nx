// Ports 1110, 1113 and 1123 (2026-12-26): the swap chain's rules that need no device, alone so that a host test drives them
// (tools/tests/swapchain_rules_test.cpp).
#pragma once

#include <algorithm>
#include <cstdint>

namespace plume {

// Port 1110 (tekken6-nx 2.1.0, from nfsmw-nx 2.0.1 and its issue 38): whether a window's format was left at 0 by libnx.
// nwindowCreate sets the format to ~0 ("not set": the first buffer configured gives its own), but nwindowReleaseBuffers
// clears it to 0, and nwindowConfigureBuffer takes a buffer's format only at ~0. So a swap chain made again on a window
// (docking, undocking, a new size) asked for buffers of format 0; firmware 23.0.1 refuses that chain's first dequeue and
// deko3d ends the game (2359-0001). 0 is no pixel format, and with no buffer configured nothing depends on the value.
constexpr bool WindowFormatLeftUnset(uint64_t slotsConfigured, uint32_t format) {
    return slotsConfigured == 0 && format == 0;
}
constexpr uint32_t kWindowFormatNotSet = ~0u;

// The refreshes each image stays with vsync on (Deko3DOptions::swapInterval, port 165), 0 with it off: the swap chain's own
// interval, which whoever changes it for a while (LSFG's present thread) must put back.
constexpr uint32_t SwapChainInterval(bool vsync, uint32_t swapInterval) {
    return vsync ? std::min<uint32_t>(std::max<uint32_t>(swapInterval, 1u), 4u) : 0u;
}

// Ports 1123 and 1248 (nfsmw-nx's; Deko3DOptions::swapchainOneBlock): the swap chain's images in one
// memory block: 'step' bytes from one image to the next, 'bytes' in all. The last image is not padded beyond a page: the block
// ends where it ends. Zeros: not to be had so (a block for each image).
struct SwapImagesBlock {
    uint32_t step = 0, bytes = 0;
};
constexpr SwapImagesBlock SwapImagesTogether(uint32_t imageBytes, uint32_t align, uint32_t page, uint32_t count) {
    const uint64_t to = std::max(align, page);
    if (!imageBytes || !count || !page || to % page)
        return {};
    const uint64_t step = (uint64_t(imageBytes) + to - 1) / to * to;
    const uint64_t bytes = step * (count - 1) + (uint64_t(imageBytes) + page - 1) / page * page;
    if (bytes > (256u << 20))
        return {};
    return {uint32_t(step), uint32_t(bytes)};
}

}  // namespace plume

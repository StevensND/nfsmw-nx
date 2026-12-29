/**
 * @file    gpu/d3d/fence_tag_rule.h
 * @brief   Port 1319 (PES18-NX, JohnJames29, 2026-12-27): where a device's fence tags start, and D3D's test of one (hooks/device.cpp).
 *
 * The console's D3D starts a cleared device's tag at 3 and writes the tag less 2 to the completion word (in its ring setup, which
 * Direct3D_CreateDevice_hook leaves out: Beautiful Katamari's own code at 0x824E086C to 0x824E088C does it word for word). The tags stay
 * odd, so no fence is ever 0, which D3D takes for "none" everywhere (IsFencePending, a resource never used by the GPU). From 0 the first
 * fence is 0: the resources of the first kick are never busy, and a game that waits for a non-zero fence waits for good: PES 2018's main
 * thread span before its first draw.
 *
 * Tested by tools/tests/fence_tag_rule_test.cpp.
 */
#pragma once

#include <cstdint>

namespace renut::gpu {

constexpr uint32_t kFenceTagStep = 2;   // a kick's
constexpr uint32_t kFirstFenceTag = 3;

// What the completion word holds before the first kick, with this tag.
constexpr uint32_t CompletedBefore(uint32_t tag) { return tag - kFenceTagStep; }

// IsFencePending's: the fences after 'completed' up to 'tag' (the one being filled) are pending; the words wrap.
constexpr bool FenceIsPending(uint32_t tag, uint32_t fence, uint32_t completed) { return tag - fence < tag - completed; }

}  // namespace renut::gpu

/**
 * @file    gpu/guest/vblank.h
 * @brief   Port 1106 (tekken6-nx and gracemeria-nx, 2026-12-26, one form for both): a game's vertical-blank callback
 *          (D3DDevice_SetVerticalBlankCallback).
 *
 * Direct3D's interrupt handler calls it, and the handler is registered in the device creation Renut's hook replaces, so
 * it was never called: Tekken 6 (it sets the event its frame loop waits on) stopped after its first Swap, Ace Combat 6
 * after its first image. A guest-capable host thread is that handler here. It starts with the first callback a game
 * sets, so a game without one (Katamari has none linked) has no thread.
 *
 * A port whose game has the setter: d3d.h's kDeviceOffsetVBlankCallback / kDeviceOffsetVBlankCount for its XDK
 * (docs/xdk-notes.md) and the hook line at the end of guest/vblank.cpp.
 */
#pragma once

#include <rex/types.h>

namespace renut::gpu::vblank {

// The hook of D3DDevice_SetVerticalBlankCallback(device, callback).
void SetCallback(u32 device_va, u32 callback);
// The device is gone (its last Release): no callback for it any more.
void ForgetDevice(u32 device_va);
// Video::BeginShutdown: the thread ends (waited for at most a moment: its callback is the game's code).
void Stop();

}  // namespace renut::gpu::vblank

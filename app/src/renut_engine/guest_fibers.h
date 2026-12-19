/**
 * @file    renut_engine/guest_fibers.h
 * @brief   Port 526 (lp3-nx, 2026-11-24): the XDK's SwitchToFiber, statically linked into a game, run as host fibers.
 *
 * Some 360 games run coroutines on XDK fibers. The XDK's SwitchToFiber saves the registers into the current fiber's
 * context (*(*(r13+256)+356): r1 at +48, lr at +28, r14-r31 at +152, f14-f31 at +424, v64-v127 at +1616), loads the
 * target's (r3), stores it as the current context and ends in KeSetCurrentStackPointers, so the code goes on on the
 * other fiber's stack at its saved lr. Recompiled code keeps its call chain on the host stack: switching the guest stack
 * alone returns into the wrong frame (Lost Planet 3's first PC boot: an access violation right after the switch). So each
 * guest fiber context gets a host fiber (rex::thread::Fiber: Windows fibers on the PC, the SDK's aarch64 switch on the
 * Switch), and a switch is a switch of host fibers, with the thread's PPCContext saved and restored around it.
 *
 * The SDK's own fiber hooks (sdk/src/kernel/crt/threading.cpp, rexcrt_CreateFiber / rexcrt_SwitchToFiber /
 * rexcrt_DeleteFiber..., mapped to the game's XAPI functions in its crt config) are the first choice: they see each
 * fiber made. This is for a game where only the switch is found (Lost Planet 3: its fibers are made by code nothing
 * hooks), so host fibers are made at a context's first switch.
 *
 * Use, in a port's own sources, with its game's SwitchToFiber (the function that matches the description above):
 *
 *   RENUT_GUEST_FIBER_SWITCH_HOOK(sub_8330FE30)
 *
 * and `guest_fibers_host = true`, plus `guest_fiber_start_stub` / `guest_fiber_start_call` when a new fiber's lr is a
 * start stub inside the game's code (renut_engine/guest_fiber_rules.h ChooseStart). With the key off, or anything it
 * cannot handle (an address that is not plausible, a start function that is not found, a fiber that cannot be made, a
 * fiber owned by another guest thread), the game's own SwitchToFiber runs, as before. Each switch out writes r1 at +48
 * (the half of the capture the switch back reads); a context the game made again at the same address (another r1 there)
 * gets a new host fiber. Not handled: DeleteFiber (a deleted fiber's host fiber stays until its memory is reused).
 */
#pragma once

#include <cstdint>

#include <rex/hook.h>
#include <rex/ppc.h>

namespace renut::guest_fibers {

// guest_fibers_host, read once.
bool On();

// The switch, for RENUT_GUEST_FIBER_SWITCH_HOOK: true when it was done here (it returns once this fiber is switched back
// to), false when the game's own code should run (the key off, or something it cannot handle; nothing changed then).
bool Switch(PPCContext &ctx, uint8_t *base);

}  // namespace renut::guest_fibers

// A port's hook of its game's SwitchToFiber (the bare sub_ name: tools/direct_calls.py then leaves the game's calls to
// the weak name, which this replaces).
#define RENUT_GUEST_FIBER_SWITCH_HOOK(name)               \
  REX_EXTERN(__imp__##name);                              \
  REX_HOOK_RAW(name) {                                    \
    if (!::renut::guest_fibers::Switch(ctx, base))        \
      __imp__##name(ctx, base);                           \
  }

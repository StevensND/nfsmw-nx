// Port 1249 (nfsmw-nx, StevensND, 2026-12-20): who has the system core while a capture tool is attached.
// Switch Frame Tap (github.com/TomasUribe/switch-frame-tap) streams through a debug handle and works on core 3; a heavy game thread that a
// port put there (RexSwitchShareSystemCore, or switch_thread_cores NAME=0xF@3) and the tool would take turns, and both stutter.
// Header only: tools/tests/stream_core_test.cpp checks it on the host.
#pragma once

#include <cstdint>

namespace rex::ui {

enum class StreamStep {
  kNothing,
  kMove,    // the heavy thread leaves the system core
  kBack,    // the thread moved before gets back what it had
  kForget,  // the thread moved before is no longer the heavy one (closed, or another took its place): nothing to give back
};

// Looked at about once a second. mode: switch_stream_free_core3 (0 never, 1 while a debugger is attached, 2 always). heavy: the heavy
// thread's handle now (0: none). moved: the handle moved before (0: none). After kForget it is asked again, for the new one.
constexpr StreamStep NextStreamStep(int mode, bool attached, uint32_t heavy, uint32_t moved) {
  if (moved && moved != heavy) return StreamStep::kForget;
  const bool free_it = mode == 2 || (mode == 1 && attached);
  if (free_it) return heavy && !moved ? StreamStep::kMove : StreamStep::kNothing;
  return moved ? StreamStep::kBack : StreamStep::kNothing;
}

}  // namespace rex::ui

// Port 1562 (memory round 3, 2026-12-27; renut_cold_start_us, A/B 657): the render thread's own lines asked for in one burst as
// it goes on after a long wait. backend/cold_start_rule.h says why. Port 1564 (renut_stage_cold_start, A/B 659): the command
// stage's thread its own.
#pragma once

#include <cstdint>
#include <string>

#include "renut_engine/gpu/backend/cold_start_rule.h"

namespace renut::gpu::cold_start {

// The render thread, once, from its loop: where its stack stands there.
void SetLoopFrame(const void *frame);
// The render thread, after a wait of 'waited_ns'. Prefetches only.
extern int32_t g_least_us;  // the key, read once by SetLoopFrame (0 before it: nothing is asked for)
void AskAll();
[[gnu::always_inline]] inline void AfterWait(int64_t waited_ns) {
  if (WasLong(waited_ns, g_least_us)) [[unlikely]]
    AskAll();
}
// The command stage's thread: the same two.
void SetStageFrame(const void *frame);
extern int32_t g_stage_least_us;
void AskStage();
[[gnu::always_inline]] inline void AfterStageWait(int64_t waited_ns) {
  if (WasLong(waited_ns, g_stage_least_us)) [[unlikely]]
    AskStage();
}
// Port 1889: the code of a pass, a kick or the tiles, before it is needed. For the drawing thread without a render thread
// (render_thread::g_push_look.hold_passes; SetPassCode, once a frame).
void SetPassCode(bool direct);
void AskPass(Pass pass);
void AskResolve(uint32_t flags, bool copies);  // a Resolve's flags; whether it has a destination
// The 10 s line; empty with the keys off.
std::string Report();

}  // namespace renut::gpu::cold_start

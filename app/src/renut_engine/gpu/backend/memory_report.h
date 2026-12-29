/**
 * @file    gpu/backend/memory_report.h
 * @brief   Periodic log line of where reNut's memory goes.
 *
 * The process's memory (private and resident), the GPU's (local and shared,
 * from the backend) and the renderer's own pools: render targets, textures,
 * upload rings, the vertex stream cache, memexport buffers, recorded command
 * buffers, pipelines and the shader cache. Every renut_memory_report seconds.
 */
#pragma once

#include <cstdint>

#include <rex/chrono/raw_ticks.h>
#include <rex/hot_data.h>

namespace renut::gpu {

// Port 1699 (host code round, 2026-12-27): the render thread's looks at the heap once a guest Swap, without State().mutex held (the command
// buffer lock is never taken inside it): the memory report (every renut_memory_report seconds), the prebuilt pipelines no draw took
// (every 5 or 20 s) and the spare command buffers (every 5 s). Each was a call with a look at the clock of its own; now one compare of
// the counter with the time the first of them is due, at most a second away (renut_memory_report may change during play).
REX_IN_PROGRAM extern uint64_t g_heap_looks_due;
void LookAtHeap(uint64_t now);
[[gnu::always_inline]] inline void MaybeLookAtHeap() {
  if (const uint64_t now = rex::chrono::RawTicks(); now >= g_heap_looks_due) [[unlikely]]
    LookAtHeap(now);
}

} // namespace renut::gpu

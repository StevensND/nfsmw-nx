#pragma once
#include <cstdint>
#include <string>  // blur-nx (2026-11-13): WaitReport
// Frame statistics for the FPS overlay. A game frame is one D3DDevice_Swap:
// the frames the game actually finishes, whatever its update loop does.

namespace renut::frame_stats {

// Port 1691 (host code round, 2026-12-27): the numbers alone, for who asks in every frame (the frame lengths behind them are 720 bytes).
struct Numbers {
    double fps = 0.0;        // game frames per second over the last second
    double frame_ms = 0.0;   // their average length
    double worst_ms = 0.0;   // the longest of them
    // Averages over the same frames. CPU is the game thread's update plus
    // render (appMainTickPreDraw + appMainDraw, wall time) less the time it
    // waited for the render thread (OnGameThreadWait); GPU is the time the
    // GPU spent executing each frame's command lists (timestamp queries).
    double cpu_ms = 0.0;
    double gpu_ms = 0.0;
    bool gpu_known = false;  // false until the renderer has reported a GPU time
    // The render thread's busy time per frame (it records the GPU work the
    // game thread queues), less its waits for the GPU and the display
    // (render_thread::WaitScope), averaged the same way.
    double render_thread_ms = 0.0;
    bool render_thread_known = false;
    double update_ms = 0.0;  // appMainTickPreDraw, last frame
    double render_ms = 0.0;  // appMainDraw, last frame (CPU time issuing the frame)
};
struct Snapshot : Numbers {
    static constexpr int kHistory = 180;
    float history[kHistory] = {};  // frame lengths in ms, oldest first
    int history_count = 0;
};

// Called by the renderer at each guest D3DDevice_Swap.
void OnGameFrame();
// Port 593 (Theft4-NX U45): how many times OnGameFrame has run (any thread may read it).
uint64_t GameFrames();

// Called by the renderer when a frame's GPU time is known (a frame or two
// after it was submitted).
void OnGpuFrame(double ms);

// Called by the render thread at the end of each frame's work.
void OnRenderThreadFrame(double busy_ms);

// Called by the renderer when the game thread has waited for the render
// thread (Swap's frame pacing, fence waits), for the CPU time to leave out.
// blur-nx (2026-11-13, #37 of Blur's docs/cpu-near-exact-50-1113.md: the census of the game thread's waits for the
// renderer): 'source' 0 a fence (BlockOnFence), 1 Swap's frames-ahead limit, 2 the display's refresh; 2026-11-18: 3 the
// frame limiter's sleep (profiler.cpp's RecordLimiterWait).
void OnGameThreadWait(double ms, int source = 0);
// The 10 s report's line of those waits (count and ms a second by source), and the window started again.
std::string WaitReport();
// blur-nx (2026-11-18, for 1 % lows, every port): the 10 s report's frame pacing (three lines): the window's game frames
// (mean, 1 % and 0.1 % lows, percentiles, the longest) with the render thread's and the GPU's frame times; its five
// slowest game frames with the game thread's waits in them; the histograms' bins (a quarter ms each, to add up a race's).
// The window starts again.
std::string PacingReport();

struct PacingSnapshot {
    int count = 0;
    double best_ms = 0.0;
    double worst_ms = 0.0;
    double median_ms = 0.0;
    double avg_ms = 0.0;
    double avg_fps = 0.0;
    double low1_fps = 0.0;
    int low1_count = 0;
    int stutters = 0;
    int hitches_45ms = 0;
    int vblank_pct[5] = {};  // 1, 2, 3, 4, 5+ vblanks
    double cur_cpu_active_ms = 0.0, avg_cpu_active_ms = 0.0;
    double cur_wait_fence_ms = 0.0, avg_wait_fence_ms = 0.0;
    double cur_wait_swap_ms = 0.0, avg_wait_swap_ms = 0.0;
    double cur_wait_display_ms = 0.0, avg_wait_display_ms = 0.0;
    double cur_wait_limiter_ms = 0.0, avg_wait_limiter_ms = 0.0;
    double cur_render_ms = 0.0, avg_render_ms = 0.0;
    double cur_gpu_ms = 0.0, avg_gpu_ms = 0.0;
};

Snapshot Get();
Numbers GetNumbers();  // port 1691
PacingSnapshot GetPacingSnapshot();

} // namespace renut::frame_stats

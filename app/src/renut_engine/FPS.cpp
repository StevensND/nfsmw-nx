#include <rex/logging.h>
#include "Fps.h"
#include <renut_engine/hooks.h>
#include <renut_engine/Timer.h>
#include <rex/hook.h>
#include "profiler/profiler.h"

// deadpool-nx (v1.0.0, bbccab91): Fps.h's overlay.
REXCVAR_DEFINE_BOOL(deadpool_fps_overlay_skip_empty, true, "Banjo/Enhancements",
                    "deadpool-nx: the FPS overlay draws no window while it has nothing to show (no counter yet, no host "
                    "or generated rate). false: an empty box in the corner then, as before");

namespace banjo::harvest { void Fotograma(); }  // native/banjo_shader_harvest.cpp
namespace banjo::renderdoc { void GameFrame(); }  // me/banjo_renderdoc.cpp (banjo_renderdoc_game_s)

// Port 258: the FPS overlay's "Shown" counter, one tick per image the player sees (renut_engine/display_sync.cpp, port
// 196; a weak empty one stands in there for a port without this file).
void RenutCountShownFrame() {
    static FPSCounter *shown_counter;  // (one thread, port 1691: no guard)
    if (!shown_counter) [[unlikely]]
        shown_counter = fpsManager.GetCreateCounter("Shown");
    shown_counter->Tick();
}

// katamari-nx (2026-10-30): appMainTickPreDraw / appMainDraw are N&B's named functions; Beautiful Katamari has no such
// names (its frame boundary is the Swap, docs/katamari-notes.md). Kept for reference, not built.
#if KATAMARI_BANJO_ADDRESS_HOOKS
//CPU Time
REX_EXTERN(__imp__appMainTickPreDraw);
REX_HOOK_RAW(appMainTickPreDraw){
    Timer timer;
    timer.start();
    __imp__appMainTickPreDraw(ctx, base);
    timer.stop();
    cpuMS = timer.elapsedMilliseconds();
    banjo::profiler::RecordTick(cpuMS);
    auto fpshook = fpsManager.GetCreateCounter("Tick");
    fpshook->Tick();
}

//GPU Time
void renutFrameLimit();             // frameHooks.cpp: our low-overhead frame cap ("vsync")
void renutApplyShaderCompileMode(); // frameHooks.cpp: sync-compile toggle (black-flash fix)

REX_EXTERN(__imp__appMainDraw);
REX_HOOK_RAW(appMainDraw){
    static uint32_t drawTicks = 0;
    if (++drawTicks <= 6 || (drawTicks % 300) == 0) {
        REXLOG_INFO("game: appMainDraw tick {}", drawTicks);
    }
    // Keep the engine's shader-compile mode in sync with our toggle (cheap; only
    // touches the engine cvar when the toggle actually changes).
    renutApplyShaderCompileMode();

    Timer timer;
    timer.start();
    __imp__appMainDraw(ctx, base);
    timer.stop();
    gpuMS = timer.elapsedMilliseconds();
    banjo::profiler::RecordDraw(gpuMS);

    // Pace the frame after the draw is submitted so the GPU renders fewer frames
    // instead of running uncapped. No-op while frame_cap is "Off".
    renutFrameLimit();

    // One game frame ends here (frame time, Switch CPU profiler frame marks, stall watchdog).
    banjo::profiler::FrameBoundary();
    banjo::harvest::Fotograma();  // shader harvesting fallback scan (banjo_volcar_shaders_en_sitio)
    banjo::renderdoc::GameFrame();  // PC diagnostic capture by time (banjo_renderdoc_game_s)
}
#endif  // KATAMARI_BANJO_ADDRESS_HOOKS

// nfsmw-nx (2026-12-08): the counter shows the rate of the last 4 finished frames, from their measured times (133 ms of
// game at 30 FPS, 200 ms at 20): only frames the game has finished, nothing estimated or predicted, and recomputed at
// every UI frame. One frame alone would read 40 then 22 when frames of 25 and 45 ms alternate (that game runs at 29).
static constexpr size_t kFotogramas = 4;

void FPSCounter::Tick(){
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(mutex_);
    lastTick = now;
    ticks_.push_back(now);
    while (ticks_.size() > kFotogramas + 1)
        ticks_.pop_front();
}

float FPSCounter::FpsNow(){
    using seconds = std::chrono::duration<double>;
    std::lock_guard lock(mutex_);
    double fps = 0.0;
    if (ticks_.size() >= 2) {
        const double span = seconds(ticks_.back() - ticks_.front()).count();
        fps = span > 0.0 ? double(ticks_.size() - 1) / span : 0.0;
    }
    averageFps = float(fps);
    averageMs = fps > 0.0 ? float(1000.0 / fps) : 0.0f;
    return averageFps;
}


#pragma once
#include <rex/cvar.h>

REXCVAR_DECLARE(bool, deadpool_fps_overlay_skip_empty);  // renut_engine/FPS.cpp (deadpool-nx)
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/keybinds.h>
#include "imgui.h"
#include "renut_engine/fps_window.h"  // port 1257
#include "renut_engine/gpu/backend/lsfg_status.h"  // port 1118
#include "renut_engine/overlays/app_imgui.h"  // renut-ultimate (port 66)
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>
#include <string>

// nfsmw-nx (2026-12-08): nfsmw_render/src/gpu/banjo_renut_tuning.cpp.
namespace nfsmw::contador {
uint32_t FotogramasUltimoSegundo();
}  // namespace nfsmw::contador

inline double cpuMS;
inline double gpuMS;
inline int flock;

class FPSCounter {
public:
    std::string name;
    void Tick();
    // nfsmw-nx (2026-12-08): the rate of the last 4 finished frames, from their measured times (the overlay asks it
    // every UI frame). It was the mean of the last 100 frames: at 22 FPS 4.5 s behind the game, so the counter showed
    // better or worse stretches seconds late.
    float FpsNow();
    float averageFps = 0.0f;
    float averageMs = 0.0f;
    std::chrono::steady_clock::time_point lastTick = std::chrono::steady_clock::now();
private:
    std::mutex mutex_;  // Tick runs on the game's or the display's thread, FpsNow on the UI's
    std::deque<std::chrono::steady_clock::time_point> ticks_;
};

class FPSManager {
public:
    std::vector<std::unique_ptr<FPSCounter>> counters;
    bool showFPS = true;

    FPSCounter* GetCreateCounter(const std::string& name) {
        for (auto& counter : counters) {
            if (counter->name == name) return counter.get();
        }
        auto newCounter = std::make_unique<FPSCounter>();
        newCounter->name = name;
        FPSCounter* ptr = newCounter.get();
        counters.push_back(std::move(newCounter));
        return ptr;
    }
};

class FpsOverlayDialog : public rex::ui::ImGuiDialog {
public:
    explicit FpsOverlayDialog(rex::ui::ImGuiDrawer* drawer) : rex::ui::ImGuiDialog(drawer) {
        rex::ui::RegisterBind("bind_fps_overlay", "F1", "Toggle FPS overlay", [this] {
            if (fpsManager) fpsManager->showFPS = !fpsManager->showFPS;
            });
    }

    ~FpsOverlayDialog() {
        rex::ui::UnregisterBind("bind_fps_overlay");
    }

    FPSManager* fpsManager = nullptr;

    // blur-nx (2026-11-18, #27): only while the counter shows.
    bool WantsFrame() const override { return fpsManager && fpsManager->showFPS; }

    void OnDraw(ImGuiIO& io) override {

        //Limit draw to every 10 frames
        if(flock > 120){ flock = 0;}
        else{ flock++; }

        if (!fpsManager || !fpsManager->showFPS) return;
        if (!AppImGuiReady()) return;  // renut-ultimate (port 66)

        // deadpool-nx (2026-11-19, v1.0.0): no window when there is nothing to show in it (no counter yet, no host or
        // generated rate): an empty dark box in the corner otherwise.
        float hostFps = static_cast<float>(rex::cvar::Query<double>("present_host_fps"));
        float generatedFps = static_cast<float>(rex::cvar::Query<double>("present_fsr3_generated_fps"));
        if (REXCVAR_GET(deadpool_fps_overlay_skip_empty) && fpsManager->counters.empty() && hostFps <= 0.5f &&
            generatedFps <= 0.5f)
            return;

        const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDecoration;

        ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.55f);
        ImGui::Begin("##FPSOverlay", nullptr, flags);

        // nfsmw-nx (2026-12-08): the frames of the last finished second, the number the log's [fotogramas] line writes
        // (nfsmw_render's FrameStats); the counter's own rate only until the first second closes.
        const uint32_t segundo = nfsmw::contador::FotogramasUltimoSegundo();
        // Port 1118 (evil_within-nx 1.1.0, 2026-12-26): with frame generation the "Shown" counter counts the game's own
        // frames only (30 where the screen shows 60). While frames are generated it shows the rate on screen, and the
        // real one beneath; 0 (not generating, or a build without LSFG): the counter as it was.
        const float lsfgShown = renut::gpu::lsfg_status::g_shown_fps.load(std::memory_order_relaxed);
        const float lsfgReal = renut::gpu::lsfg_status::g_real_fps.load(std::memory_order_relaxed);
        for (auto& counter : fpsManager->counters) {
            float fps = lsfgShown > 0.5f && counter->name == "Shown" ? lsfgShown
                        : segundo ? float(segundo) : counter->FpsNow();
            ImVec4 color;
            if (fps < 30.0f) color = ImVec4(1.0f, 0.15f, 0.15f, 1.0f);
            else if (fps < 60.0f) color = ImVec4(1.0f, 0.9f, 0.0f, 1.0f);
            else if (fps <= 70.0f) color = ImVec4(0.2f, 1.0f, 0.2f, 1.0f);
            else color = ImVec4(0.2f, 0.6f, 1.0f, 1.0f);

            // Port 196 (S4ep1-nx's): "Shown" counts new images on the display; cpu and gpu only where a game hook
            // sets them.
            ImGui::TextColored(color, "%.0f FPS", fps);
            if (cpuMS > 0.0) ImGui::TextColored(color,"cpu: %.1fms", cpuMS);
            if (gpuMS > 0.0) ImGui::TextColored(color,"gpu: %.1fms", gpuMS);
        }

        if (lsfgShown > 0.5f) {
            ImGui::TextColored(ImVec4(0.45f, 0.9f, 1.0f, 1.0f), "LSFG (%.0f real)", lsfgReal);
        }

        if (hostFps > 0.5f) {
            ImGui::TextColored(ImVec4(0.65f, 0.4f, 1.0f, 1.0f), "%.0f FPS (host)", hostFps);
        }

        if (generatedFps > 0.5f) {
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.85f, 1.0f), "%.0f FPS (generated)",
                               generatedFps);
        }

        ImGui::End();
    }
};
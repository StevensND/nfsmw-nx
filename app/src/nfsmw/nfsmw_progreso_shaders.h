// nfsmw - the progress bar of deko3d's shader warm-up. At the start RenderDk::PrecalentarShaders compiles in the
// background the base variants missing from the DKSH cache (hundreds the first time). Meanwhile a small box with a
// bar shows, so the player knows why there are hitches and how much is left.
//
// It only exists while compilations are left: a registered ImGuiDialog makes the presenter paint from the interface's
// thread, so the dialog closes (and is deleted) as soon as it ends, and with a complete cache it is not made. The
// renderer writes the counters; the app's watchdog (nfsmw_app.h) looks at them every second and makes the dialog on
// the interface's thread. In the Mesa build nobody writes them: it never shows.

#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>

#include <imgui.h>
#include <rex/ui/imgui_dialog.h>

namespace nfsmw::progreso_shaders {

inline std::atomic<uint32_t> g_total{0};    // compilaciones encargadas
inline std::atomic<uint32_t> g_hechas{0};   // terminadas (bien o mal)
inline std::atomic<bool> g_activo{false};   // the warm-up is running (false when it ends or stops)

// The renderer calls it before it orders the compilations (total > 0).
inline void Empezar(uint32_t total) {
  g_hechas.store(0, std::memory_order_relaxed);
  g_total.store(total, std::memory_order_relaxed);
  g_activo.store(total > 0, std::memory_order_release);
}
inline void UnaHecha() {
  const uint32_t hechas = g_hechas.fetch_add(1, std::memory_order_acq_rel) + 1;
  if (hechas >= g_total.load(std::memory_order_relaxed)) {
    g_activo.store(false, std::memory_order_release);
  }
}
inline void Parar() { g_activo.store(false, std::memory_order_release); }
inline bool Activo() { return g_activo.load(std::memory_order_acquire); }

class DialogoProgreso final : public rex::ui::ImGuiDialog {
 public:
  explicit DialogoProgreso(rex::ui::ImGuiDrawer* dibujante) : ImGuiDialog(dibujante) {}

 protected:
  void OnDraw(ImGuiIO& io) override {
    const uint32_t total = g_total.load(std::memory_order_relaxed);
    const uint32_t hechas = std::min(g_hechas.load(std::memory_order_relaxed), total);
    if (!Activo() || !total) {
      Close();  // ImGuiDialog::Draw deletes it on return
      return;
    }
    const float ancho = std::min(io.DisplaySize.x * 0.4f, 420.0f);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - ancho - 16.0f, io.DisplaySize.y - 16.0f), ImGuiCond_Always,
                            ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowSize(ImVec2(ancho, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.75f);
    const ImGuiWindowFlags banderas = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                      ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing |
                                      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize;
    if (ImGui::Begin("##nfsmw_progreso_shaders", nullptr, banderas)) {
      ImGui::TextUnformatted("Preparing shaders (first launch only)");
      char texto[32];
      std::snprintf(texto, sizeof(texto), "%u / %u", hechas, total);
      ImGui::ProgressBar(float(hechas) / float(total), ImVec2(-1.0f, 0.0f), texto);
    }
    ImGui::End();
  }
};

}  // namespace nfsmw::progreso_shaders

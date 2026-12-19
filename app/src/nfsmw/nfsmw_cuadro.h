// nfsmw - the pieces of the port's full-screen windows, with the menu's font and colours: the new version's
// (nfsmw_actualizacion.cpp) and the one that links MEGA (nfsmw_vincular_mega.cpp).
#pragma once

#include "../game_menu.h"
#include "../game_menu_text.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

#include <imgui.h>
#include <rex/ui/imgui_dialog.h>

namespace nfsmw {

class Cuadro : public rex::ui::ImGuiDialog {
 public:
  Cuadro(rex::ui::ImGuiDrawer* d, std::function<int()> idioma) : ImGuiDialog(d), idioma_(std::move(idioma)) {}
  ~Cuadro() override {
    if (abierto_) rex::ui::SetGameInputBlocked(false);
  }

 protected:
  static bool AlgunBoton() {
    for (ImGuiKey k :
         {ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceUp, ImGuiKey_GamepadFaceLeft,
          ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
          ImGuiKey_GamepadL1, ImGuiKey_GamepadR1, ImGuiKey_GamepadL2, ImGuiKey_GamepadR2, ImGuiKey_GamepadStart,
          ImGuiKey_GamepadBack, ImGuiKey_GamepadL3, ImGuiKey_GamepadR3, ImGuiKey_Enter, ImGuiKey_Escape})
      if (ImGui::IsKeyDown(k)) return true;
    return false;
  }

  // The window, with the menu's font and colours. ancho: as a share of the screen (0: that of its texts).
  bool Abrir(ImGuiIO& io, const char* id, ImVec2 pos, ImVec2 pivote, float ancho) {
    fila_ = std::clamp(idioma_ ? idioma_() : 0, 0, int(blur::kMenuLanguages) - 1);
    estilo_ = blur::GameMenuLook(io);
    ImGui::PushFont(estilo_.font, estilo_.font_size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, estilo_.back);
    ImGui::PushStyleColor(ImGuiCol_Border, estilo_.accent);
    ImGui::PushStyleColor(ImGuiCol_Text, estilo_.text);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(estilo_.font_size, estilo_.font_size * 0.7f));
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, pivote);
    if (ancho > 0) ImGui::SetNextWindowSize(ImVec2(std::floor(io.DisplaySize.x * ancho), 0.0f), ImGuiCond_Always);
    ImGuiWindowFlags banderas = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;
    if (ancho <= 0) banderas |= ImGuiWindowFlags_AlwaysAutoResize;
    return ImGui::Begin(id, nullptr, banderas);
  }
  void Cerrar() {
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(3);
    ImGui::PopFont();
  }
  void Titulo(const std::string& t) {
    ImGui::PushStyleColor(ImGuiCol_Text, estilo_.accent);
    ImGui::TextWrapped("%s", t.c_str());
    ImGui::PopStyleColor();
  }
  void Pequeno(const std::string& t, bool suave) {
    ImGui::PushFont(estilo_.small_font, estilo_.small_size);
    ImGui::PushStyleColor(ImGuiCol_Text, suave ? estilo_.dim : estilo_.text);
    ImGui::TextWrapped("%s", t.c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
  }
  void Hueco(float letras) { ImGui::Dummy(ImVec2(0, estilo_.font_size * letras)); }

  struct Boton {
    const char* letra;
    ImGuiKey tecla, tecla_pc;
    const char* texto;
    bool principal;
  };
  // The buttons, on the right; if they do not fit on a line, one a line. Returns the one pressed (controller or
  // finger) or -1.
  int Botones(const std::vector<Boton>& botones) {
    Hueco(0.3f);
    ImFont* f = estilo_.small_font;
    const float px = estilo_.small_size, pad = px * 0.6f, alto = px * 1.8f, hueco = px * 0.6f;
    std::vector<std::string> t;
    std::vector<float> w;
    float total = -hueco;
    for (const Boton& b : botones) {
      t.push_back(std::string(b.letra) + ": " + b.texto);
      w.push_back(f->CalcTextSizeA(px, FLT_MAX, 0.0f, t.back().c_str()).x + 2 * pad);
      total += w.back() + hueco;
    }
    const float ancho = ImGui::GetContentRegionAvail().x;
    const bool una_linea = total <= ancho;
    const ImVec2 o = ImGui::GetCursorScreenPos();
    ImDrawList* d = ImGui::GetWindowDrawList();
    int pulsado = -1;
    float x = o.x + ancho - total, y = o.y;
    for (size_t i = 0; i < botones.size(); ++i) {
      const ImVec2 a(una_linea ? x : o.x + ancho - w[i], y), b(a.x + w[i], a.y + alto);
      const ImU32 borde = ImGui::GetColorU32(estilo_.accent);
      if (botones[i].principal) d->AddRectFilled(a, b, borde, 4.0f);
      d->AddRect(a, b, borde, 4.0f);
      d->AddText(f, px, ImVec2(a.x + pad, a.y + (alto - px) * 0.5f),
                 ImGui::GetColorU32(botones[i].principal ? ImVec4(0.02f, 0.05f, 0.03f, 1.0f) : estilo_.text),
                 t[i].c_str());
      if (una_linea)
        x += w[i] + hueco;
      else
        y += alto + hueco * 0.6f;
      if (soltado_ && (ImGui::IsKeyPressed(botones[i].tecla, false) || ImGui::IsKeyPressed(botones[i].tecla_pc, false) ||
                       (ImGui::IsMouseClicked(0) && ImGui::IsMouseHoveringRect(a, b, false))))
        pulsado = int(i);
    }
    ImGui::Dummy(ImVec2(ancho, una_linea ? alto : y - o.y));
    return pulsado;
  }

  std::function<int()> idioma_;
  blur::GameMenuStyle estilo_{};
  int fila_ = 0;  // the language, in the order of game_menu_text.h
  bool abierto_ = false, cerrando_ = false, soltado_ = false;
};

}  // namespace nfsmw

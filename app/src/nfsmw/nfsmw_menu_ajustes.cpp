// nfsmw - the app's settings menu (see nfsmw_menu_ajustes.h). The rows are data; drawing is common.

#include "nfsmw_menu_ajustes.h"

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/overlay/settings_overlay.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#if REX_PLATFORM_SWITCH
#include <switch.h>
#endif

REXCVAR_DEFINE_STRING(nfsmw_menu_idioma, "auto", "NFSMW",
                      "Idioma del menu de ajustes (no el del juego). auto: el de la consola. Se aplica al reiniciar")
    .allowed({"auto", "en", "es", "pl", "fr", "de", "it", "ru", "pt-BR", "ko", "zh-Hant", "ja"})
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
REXCVAR_DEFINE_BOOL(nfsmw_menu_antiguo, false, "NFSMW",
                    "L + R + Derecha abre el arbol completo de ajustes en lugar del menu sencillo. Para diagnosticar");

namespace nfsmw::menu {
namespace {

constexpr size_t kIdiomas = 11;
using FilaTexto = std::array<const char*, kIdiomas>;
const FilaTexto kTextos[] = {
#include "nfsmw_menu_textos.inc"
};

// The same order as the columns of nfsmw_menu_textos.inc. The codes are the cvar's and those of the installer page.
constexpr const char* kCodigos[kIdiomas] = {"en", "es", "pl", "fr", "de", "it", "ru", "pt-BR", "ko", "zh-Hant", "ja"};

size_t IdiomaDeLaConsola() {
#if REX_PLATFORM_SWITCH
  u64 codigo = 0;
  SetLanguage idioma = SetLanguage_ENUS;
  if (R_SUCCEEDED(setInitialize())) {
    if (R_SUCCEEDED(setGetSystemLanguage(&codigo))) {
      setMakeLanguage(codigo, &idioma);
    }
    setExit();
  }
  switch (idioma) {
    case SetLanguage_ES:
    case SetLanguage_ES419:
      return 1;
    case SetLanguage_FR:
    case SetLanguage_FRCA:
      return 3;
    case SetLanguage_DE:
      return 4;
    case SetLanguage_IT:
      return 5;
    case SetLanguage_RU:
      return 6;
    case SetLanguage_PTBR:
    case SetLanguage_PT:
      return 7;
    case SetLanguage_KO:
      return 8;
    case SetLanguage_ZHTW:
    case SetLanguage_ZHHANT:
      return 9;
    case SetLanguage_JA:
      return 10;
    default:
      return 0;
  }
#else
  return 0;
#endif
}

// Decided once: a change applies after a restart, because the font is loaded only with that language's characters.
size_t Idioma() {
  static const size_t idioma = [] {
    const std::string pedido = REXCVAR_GET(nfsmw_menu_idioma);
    for (size_t i = 0; i < kIdiomas; ++i) {
      if (pedido == kCodigos[i]) {
        return i;
      }
    }
    return IdiomaDeLaConsola();
  }();
  return idioma;
}

ImFont* g_fuente = nullptr;
bool g_sucio = false;
std::chrono::steady_clock::time_point g_ultimo_cambio;

std::string Leer(const char* cvar) { return rex::cvar::GetFlagByName(cvar); }

void Poner(const char* cvar, const std::string& valor) {
  if (rex::cvar::SetFlagByName(cvar, valor)) {
    g_sucio = true;
    g_ultimo_cambio = std::chrono::steady_clock::now();
  }
}

// An option's value: what is kept in the cvar and what is shown, be it a translatable text or a fixed name.
struct Valor {
  const char* cvar;
  const char* texto;
};
struct Fila {
  const char* etiqueta;
  const char* cvar;
  std::vector<Valor> valores;
  const char* ayuda;
  bool reiniciar = false;
};

const std::vector<Fila>& FilasDe(int pestana);

// The left stick's fine settings (by RandomTask-1), which are cvars with decimals.
struct FilaNumero {
  const char* etiqueta;
  const char* cvar;
  double paso;
};
const FilaNumero kFinoStick[] = {
    {"Dead Zone", "input_left_stick_deadzone", 0.01},
    {"Anti Dead Zone", "input_left_stick_anti_deadzone", 0.01},
    {"Outer Dead Zone", "input_left_stick_outer_deadzone", 0.01},
    {"Response Curve", "input_left_stick_curve", 0.05},
};
// Those of the custom colour correction: their cvars already carry the list of values.
const std::pair<const char*, const char*> kFinoColor[] = {
    {"Brightness", "nfsmw_posproceso_brillo"},      {"Contrast", "nfsmw_posproceso_contraste"},
    {"Saturation", "nfsmw_posproceso_saturacion"},  {"Vibrance", "nfsmw_posproceso_vibracion"},
    {"Temperature", "nfsmw_posproceso_temperatura"}, {"Gamma", "nfsmw_posproceso_gamma"},
    {"Vignette", "nfsmw_posproceso_vineta"},        {"TV Lines", "nfsmw_posproceso_lineas"},
};

enum Pestana { kIdioma, kRendimiento, kGraficos, kImagen, kControles, kMusica, kPartidas, kPestanas };
constexpr const char* kNombres[kPestanas] = {"Menu Language", "Performance", "Graphics", "Picture",
                                             "Controls",      "Music",       "Saves"};

const std::vector<Fila>& FilasDe(int pestana) {
  static const std::vector<Fila> filas[kPestanas] = {
      // Menu Language
      {{"Language", "nfsmw_menu_idioma",
        {{"auto", "Auto (Console)"},
         {"en", "English"},
         {"es", "Español"},
         {"pl", "Polish"},
         {"fr", "French"},
         {"de", "German"},
         {"it", "Italian"},
         {"ru", "Russian"},
         {"pt-BR", "Portuguese (Brazil)"},
         {"ko", "Korean"},
         {"zh-Hant", "Chinese (Traditional)"},
         {"ja", "Japanese"}},
        "Changes the language of this menu but not the language of the game.",
        true}},
      // Performance
      {{"Frame Rate Limit", "nfsmw_limite_fps", {{"30", "30 FPS"}, {"60", "60 FPS"}}, "Changes the frame rate limit.", true},
       {"Frame Pacing", "nfsmw_intervalo_swap",
        {{"0", "Automatic"}, {"1", "Up to 60"}, {"2", "Locked to 30"}},
        "How often a new picture reaches the screen."}},
      // Graphics
      {{"Resolution", "nfsmw_resolucion_interna",
        {{"automatico", "Auto"},
         {"1280x720", "720p"},
         {"1920x1080", "1080p"},
         {"1024x576", "1024x576"},
         {"640x360", "640x360"},
         {"640x480", "640x480"},
#if NFSMW_DEKO3D
         {"escena_1120x630", "1120x630"},
         {"escena_1024x576", "1024x576 (Scene)"},
         {"escena_960x540", "960x540"},
#endif
        },
        "Auto uses 720p in handheld and 1080p docked. Lower values can run faster.",
        true},
       {"Motion Blur", "nfsmw_nativo_sin_desenfoque",
        {{"false", "On"}, {"true", "Off"}},
        "Blurs the screen edges at speed and with nitrous. Off gives a sharper picture."},
#if NFSMW_DEKO3D_D3D
       // MSAA of the scene; applied after a restart.
       {"Anti-Aliasing (MSAA)", "nfsmw_msaa",
        {{"0", "Off"}, {"2", "2x"}, {"4", "4x (Xbox 360)"}},
        "Smooths edges, foliage and fences like the Xbox 360. 4x looks best; uses more graphics power.",
        true},
       // The deko3d renderer has no FXAA; its anti-aliasing is SMAA.
       {"Smooth Edges (SMAA)", "nfsmw_smaa",
        {{"false", "Off"}, {"true", "On"}},
        "Softens jagged edges of the 3D picture, not the HUD. Uses some graphics power."},
       {"SMAA Quality", "nfsmw_smaa_calidad",
        {{"1", "Medium"}, {"2", "High"}},
        "High finds more edges, also diagonal ones. Uses a little more graphics power."},
#else
       {"Smooth Edges (FXAA)", "nfsmw_antialiasing",
        {{"apagado", "Off"}, {"fxaa", "On"}},
        "Softens jagged edges. Uses a little more power."},
#endif
       {"Sky Glow", "nfsmw_resplandor_cielo",
        {{"original", "Original"}, {"natural", "Natural"}, {"suave", "Soft"}},
        "The glow of the bright sky around trees and roofs."},
       {"Lighter Grass Shadows", "nfsmw_hierba_sombra_barata",
        {{"false", "Off"}, {"true", "On"}},
        "Simpler shadows on grass. Can run a little faster."}},
      // Picture
      {{"Yellow Filter", "nfsmw_tratamiento_visual",
        {{"original", "Original"}, {"suave", "Soft"}, {"apagado", "Off"}},
        "The yellow tone of the original game. Off removes it."},
       {"Color Correction", "nfsmw_posproceso",
        {{"apagado", "Off"},
         {"cine", "Cinema"},
         {"sepia", "Sepia"},
         {"noir", "Noir"},
         {"frio", "Cool"},
         {"calido", "Warm"},
         {"vivo", "Vivid"},
         {"matrix", "Matrix"},
         {"crt", "CRT"},
         {"personalizado", "Custom"}},
        "Changes the colors of the whole picture. Custom shows more settings."}},
      // Controls (Steering is a row apart: it moves four cvars)
      {{"Button Layout", "input_xbox_layout",
        {{"false", "Switch"}, {"true", "Xbox 360"}},
        "Switch uses A to accept and B to go back. Xbox 360 swaps them."},
       {"Vibration", "input_vibracion", {{"false", "Off"}, {"true", "On"}}, "Makes the controller rumble with the game."}},
      // Music
      {{"Your Own Songs", "nfsmw_musica_propia",
        {{"true", "On"}, {"false", "Off"}},
        "Plays music.nfsmw or the MP3 files in the music folder."},
       {"Song Mix", "nfsmw_musica_modo",
        {{"mezclar", "Mix Both"}, {"propias", "Only Mine"}, {"juego", "Only Game"}},
        "Which songs play during races."}},
      // Saves: lo dibuja nfsmw_copias_partidas.cpp
      {},
  };
  return filas[pestana];
}

// The rows: label on the left, value in the middle of its box and - and + at the sides. Each is one whole Selectable:
// so controller navigation goes row by row and the horizontal D-pad finds no other target.
const char* g_ayuda = nullptr;
int FilaComun(const char* id, const char* etiqueta, const char* valor, const char* ayuda) {
  ImGui::PushID(id);
  const float alto = ImGui::GetFrameHeight();
  const bool pulsada = ImGui::Selectable("##fila", false, ImGuiSelectableFlags_None, ImVec2(0, alto));
  const ImVec2 a = ImGui::GetItemRectMin();
  const ImVec2 b = ImGui::GetItemRectMax();
  const bool foco = ImGui::IsItemFocused();
  const float ancho_valor = (b.x - a.x) * 0.36f;
  const float x_mas = b.x - alto;
  const float x_valor = x_mas - ancho_valor - 4.0f;
  const float x_menos = x_valor - alto - 4.0f;

  ImDrawList* lista = ImGui::GetWindowDrawList();
  const ImU32 texto = ImGui::GetColorU32(ImGuiCol_Text);
  const ImU32 caja = ImGui::GetColorU32(ImGuiCol_FrameBg);
  const float y_texto = a.y + (alto - ImGui::GetTextLineHeight()) * 0.5f;
  lista->AddText(ImVec2(a.x + 6.0f, y_texto), texto, etiqueta);
  lista->AddRectFilled(ImVec2(x_menos, a.y), ImVec2(x_menos + alto, b.y), caja);
  lista->AddRectFilled(ImVec2(x_valor, a.y), ImVec2(x_valor + ancho_valor, b.y), caja);
  lista->AddRectFilled(ImVec2(x_mas, a.y), ImVec2(x_mas + alto, b.y), caja);
  const auto centrado = [&](float x, float w, const char* t) {
    lista->AddText(ImVec2(x + (w - ImGui::CalcTextSize(t).x) * 0.5f, y_texto), texto, t);
  };
  centrado(x_menos, alto, "-");
  centrado(x_valor, ancho_valor, valor);
  centrado(x_mas, alto, "+");

  int delta = 0;
  if (pulsada) {
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
      // With the finger or the mouse only - and + count; touching the rest of the row only selects it.
      const float x = ImGui::GetIO().MousePos.x;
      if (x >= x_menos && x < x_menos + alto) {
        delta = -1;
      } else if (x >= x_mas) {
        delta = 1;
      }
    } else {
      delta = 1;  // A on the controller
    }
  }
  if (foco) {
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft) ||
        ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
      delta = -1;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) || ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight) ||
        ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
      delta = 1;
    }
    g_ayuda = ayuda;
  }
  ImGui::PopID();
  return delta;
}

// What shows in the box when the cvar's value is not in the list (a toml written by hand).
void DibujarFila(const Fila& fila) {
  const std::string actual = Leer(fila.cvar);
  int indice = -1;
  for (size_t i = 0; i < fila.valores.size(); ++i) {
    if (actual == fila.valores[i].cvar) {
      indice = int(i);
      break;
    }
  }
  const int delta = FilaComun(fila.cvar, T(fila.etiqueta), indice >= 0 ? T(fila.valores[indice].texto) : actual.c_str(),
                              T(fila.ayuda));
  if (delta != 0 && !fila.valores.empty()) {
    const int n = int(fila.valores.size());
    const int nuevo = indice < 0 ? 0 : (indice + delta + n) % n;
    Poner(fila.cvar, fila.valores[nuevo].cvar);
  }
}

// A row over the values its cvar already lists (those of the custom colour).
void DibujarFilaDeLista(const char* etiqueta, const char* cvar, const char* ayuda) {
  const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(cvar);
  if (!info) {
    return;
  }
  const auto& opciones = info->constraints.allowed_values;
  const std::string actual = Leer(cvar);
  const int delta = FilaComun(cvar, etiqueta, actual.c_str(), ayuda);
  if (delta != 0 && !opciones.empty()) {
    const int n = int(opciones.size());
    int indice = 0;
    for (int i = 0; i < n; ++i) {
      if (opciones[i] == actual) {
        indice = i;
      }
    }
    Poner(cvar, opciones[(indice + delta + n) % n]);
  }
}

void DibujarFilaNumero(const FilaNumero& fila) {
  const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(fila.cvar);
  if (!info) {
    return;
  }
  double v = std::atof(Leer(fila.cvar).c_str());
  char texto[32];
  std::snprintf(texto, sizeof(texto), "%.2f", v);
  const int delta = FilaComun(fila.cvar, T(fila.etiqueta), texto, T("Fine tuning for the left stick."));
  if (delta != 0) {
    v += delta * fila.paso;
    if (info->constraints.min) {
      v = std::max(v, *info->constraints.min);
    }
    if (info->constraints.max) {
      v = std::min(v, *info->constraints.max);
    }
    std::snprintf(texto, sizeof(texto), "%.2f", v);
    Poner(fila.cvar, texto);
  }
}

// Music Gain. Like a number row, but in dB and with its own help.
void DibujarGananciaMusica() {
  constexpr const char* kCvar = "nfsmw_musica_ganancia_db";
  const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(kCvar);
  if (!info) {
    return;
  }
  double v = std::atof(Leer(kCvar).c_str());
  char texto[32];
  std::snprintf(texto, sizeof(texto), "%+.1f dB", v);
  const int delta = FilaComun(kCvar, T("Music Gain"), texto,
                              T("Raises or lowers the music during races. It doesn't move the game's own volume bars."));
  if (delta != 0) {
    v = std::round((v + delta * 0.5) * 2.0) / 2.0;
    if (info->constraints.min) {
      v = std::max(v, *info->constraints.min);
    }
    if (info->constraints.max) {
      v = std::min(v, *info->constraints.max);
    }
    std::snprintf(texto, sizeof(texto), "%.1f", v);
    Poner(kCvar, texto);
  }
}

// Steering: Original leaves the stick as it comes; Responsive are the values RandomTask-1 recommends, the cvars'
// default.
struct Direccion {
  double zona, anti, exterior, curva;
};
constexpr Direccion kOriginal{0.0, 0.0, 0.0, 1.0};
constexpr Direccion kSensible{0.06, 0.22, 0.0, 1.0};
bool g_direccion_a_medida = false;

bool Igual(const Direccion& d) {
  const auto cerca = [](const char* cvar, double v) { return std::abs(std::atof(Leer(cvar).c_str()) - v) < 0.0001; };
  return cerca("input_left_stick_deadzone", d.zona) && cerca("input_left_stick_anti_deadzone", d.anti) &&
         cerca("input_left_stick_outer_deadzone", d.exterior) && cerca("input_left_stick_curve", d.curva);
}

void PonerDireccion(const Direccion& d) {
  char t[32];
  const auto poner = [&](const char* cvar, double v) {
    std::snprintf(t, sizeof(t), "%.2f", v);
    Poner(cvar, t);
  };
  poner("input_left_stick_deadzone", d.zona);
  poner("input_left_stick_anti_deadzone", d.anti);
  poner("input_left_stick_outer_deadzone", d.exterior);
  poner("input_left_stick_curve", d.curva);
}

void DibujarDireccion() {
  int indice = 2;
  if (!g_direccion_a_medida) {
    indice = Igual(kOriginal) ? 0 : Igual(kSensible) ? 1 : 2;
  }
  static const char* const kTextosDireccion[] = {"Original", "Responsive", "Custom"};
  const int delta = FilaComun("direccion", T("Steering"), T(kTextosDireccion[indice]),
                              T("Responsive makes small corrections easier. Custom shows more settings."));
  if (delta != 0) {
    const int nuevo = (indice + delta + 3) % 3;
    g_direccion_a_medida = nuevo == 2;
    if (nuevo == 0) {
      PonerDireccion(kOriginal);
    } else if (nuevo == 1) {
      PonerDireccion(kSensible);
    }
    indice = nuevo;
  }
  if (indice == 2) {
    ImGui::Indent(16.0f);
    for (const FilaNumero& fila : kFinoStick) {
      DibujarFilaNumero(fila);
    }
    ImGui::Unindent(16.0f);
  }
}

// What needs a restart is compared with its value when the game opened: the notice only shows if there is a real
// change.
std::map<std::string, std::string>& ValoresIniciales() {
  static std::map<std::string, std::string> valores;
  return valores;
}

void RecordarValoresIniciales() {
  static bool hecho = false;
  if (hecho) {
    return;
  }
  hecho = true;
  for (int p = 0; p < kPestanas; ++p) {
    for (const Fila& fila : FilasDe(p)) {
      if (fila.reiniciar) {
        ValoresIniciales()[fila.cvar] = Leer(fila.cvar);
      }
    }
  }
}

std::string AvisoDeReinicio() {
  std::string lista;
  for (int p = 0; p < kPestanas; ++p) {
    for (const Fila& fila : FilasDe(p)) {
      if (fila.reiniciar && ValoresIniciales()[fila.cvar] != Leer(fila.cvar)) {
        lista += (lista.empty() ? "" : ", ");
        lista += T(fila.etiqueta);
      }
    }
  }
  return lista.empty() ? lista : std::string(T("Restart the Game to Apply")) + ": " + lista;
}

// Restore All Defaults: this menu's options, not the whole toml. It does not touch the saves.
void RestaurarValores() {
  const auto volver = [](const char* cvar) {
    if (const rex::cvar::FlagEntry* info = rex::cvar::GetFlagInfo(cvar)) {
      Poner(cvar, info->default_value);
    }
  };
  for (int p = 0; p < kPestanas; ++p) {
    for (const Fila& fila : FilasDe(p)) {
      volver(fila.cvar);
    }
  }
  for (const FilaNumero& fila : kFinoStick) {
    volver(fila.cvar);
  }
  for (const auto& fila : kFinoColor) {
    volver(fila.second);
  }
  volver("nfsmw_musica_ganancia_db");
  g_direccion_a_medida = false;
}

void AplicarTema() {
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.05f, 0.07f, 0.09f, 0.96f));
  ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.17f, 0.31f, 0.52f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_TitleBg, ImVec4(0.15f, 0.29f, 0.51f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_TitleBgActive, ImVec4(0.15f, 0.29f, 0.51f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_Tab, ImVec4(0.10f, 0.20f, 0.34f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_TabHovered, ImVec4(0.20f, 0.47f, 0.84f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_TabSelected, ImVec4(0.20f, 0.47f, 0.84f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, ImVec4(0.20f, 0.47f, 0.84f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.10f, 0.20f, 0.34f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.09f, 0.17f, 0.29f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.09f, 0.17f, 0.29f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.12f, 0.24f, 0.40f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.10f, 0.20f, 0.34f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.20f, 0.47f, 0.84f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.20f, 0.47f, 0.84f, 1.0f));
  ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0.20f, 0.47f, 0.84f, 1.0f));
}
constexpr int kColoresTema = 16;

int g_pestana = kRendimiento;
int g_pestana_pedida = -1;
bool g_entrar_en_filas = false;
bool g_foco_en_pestana = false;
bool g_solo_l = false;
bool g_solo_r = false;
bool g_confirma_restaurar = false;
bool g_confirma_salir = false;
const char* g_mensaje = nullptr;

// L and R change tab ON RELEASE and only if the other was not pressed: L and R together are the driver's shortcuts,
// and opening or closing the menu must not change tab.
void CambiarDePestanaConLR() {
  const bool l = ImGui::IsKeyDown(ImGuiKey_GamepadL1);
  const bool r = ImGui::IsKeyDown(ImGuiKey_GamepadR1);
  if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) {
    g_solo_l = !r;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) {
    g_solo_r = !l;
  }
  if (l && r) {
    g_solo_l = g_solo_r = false;
  }
  if (g_solo_l && ImGui::IsKeyReleased(ImGuiKey_GamepadL1)) {
    g_solo_l = false;
    g_pestana_pedida = (g_pestana + kPestanas - 1) % kPestanas;
    g_entrar_en_filas = true;
  }
  if (g_solo_r && ImGui::IsKeyReleased(ImGuiKey_GamepadR1)) {
    g_solo_r = false;
    g_pestana_pedida = (g_pestana + 1) % kPestanas;
    g_entrar_en_filas = true;
  }
}

void DibujarPestana(int pestana) {
  g_ayuda = nullptr;
  for (const Fila& fila : FilasDe(pestana)) {
    DibujarFila(fila);
  }
  if (pestana == kImagen && Leer("nfsmw_posproceso") == "personalizado") {
    ImGui::Indent(16.0f);
    for (const auto& fila : kFinoColor) {
      DibujarFilaDeLista(T(fila.first), fila.second, T("Used by Custom color correction."));
    }
    ImGui::Unindent(16.0f);
  }
  if (pestana == kControles) {
    DibujarDireccion();
  }
  if (pestana == kMusica) {
    DibujarGananciaMusica();
  }
  if (pestana == kPartidas) {
    rex::ui::DrawMenuSection("Save");
  }
}

bool Dibujar(const std::filesystem::path& config) {
  if (REXCVAR_GET(nfsmw_menu_antiguo)) {
    return false;
  }
  RecordarValoresIniciales();
  ImGuiIO& io = ImGui::GetIO();
  const bool con_fuente = g_fuente != nullptr;
  if (con_fuente) {
    ImGui::PushFont(g_fuente, g_fuente->LegacySize);
  }
  AplicarTema();
  const ImVec2 tamano(std::min(780.0f, io.DisplaySize.x - 40.0f), std::min(560.0f, io.DisplaySize.y - 40.0f));
  ImGui::SetNextWindowSize(tamano, ImGuiCond_Always);
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  const std::string titulo = std::string("Need For Speed Most Wanted (2005) - ") + T("Settings") + "###nfsmw_menu";
  if (ImGui::Begin(titulo.c_str(), nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
    // On opening, the cursor starts on the visible category, so the others can be looked at without going up with the
    // D-pad.
    const bool apareciendo = ImGui::IsWindowAppearing();
    if (apareciendo) {
      g_foco_en_pestana = true;
    }
    CambiarDePestanaConLR();
    const float alto_pie = ImGui::GetFrameHeightWithSpacing() * 2.0f + ImGui::GetTextLineHeightWithSpacing() * 3.0f + 18.0f;
    int cambio = -1;
    if (ImGui::BeginTabBar("##pestanas", ImGuiTabBarFlags_FittingPolicyShrink)) {
      for (int p = 0; p < kPestanas; ++p) {
        const ImGuiTabItemFlags marcas = g_pestana_pedida == p ? ImGuiTabItemFlags_SetSelected : 0;
        if (ImGui::BeginTabItem(T(kNombres[p]), nullptr, marcas)) {
          if (g_pestana != p) {
            cambio = p;
          }
          // A frame after opening: in the first the tab bar has not placed its own yet and ImGui then picks its first
          // item. The tab is the last one that went through BeginTabItem.
          if (g_foco_en_pestana && !apareciendo) {
            g_foco_en_pestana = false;
            ImGuiTabBar* barra = ImGui::GetCurrentTabBar();
            ImGui::SetFocusID(barra->Tabs[barra->LastTabItemIdx].ID, ImGui::GetCurrentWindow());
            ImGui::SetNavCursorVisible(true);
          }
          // A panel a tab: the controller enters at its first row and not at a remembered one that is no longer
          // visible. Only with L/R: when a tab is chosen with A, the cursor stays on it so the others can be looked
          // at.
          ImGui::PushID(p);
          ImGui::BeginChild("##filas", ImVec2(0, -alto_pie), ImGuiChildFlags_NavFlattened);
          if (ImGui::IsWindowAppearing()) {
            if (g_entrar_en_filas) {
              ImGui::SetKeyboardFocusHere();
            }
            g_entrar_en_filas = false;
          }
          DibujarPestana(p);
          ImGui::EndChild();
          ImGui::PopID();
          ImGui::EndTabItem();
        }
      }
      ImGui::EndTabBar();
    }
    g_pestana_pedida = -1;
    if (cambio >= 0) {
      g_pestana = cambio;
      g_mensaje = nullptr;
      g_confirma_restaurar = g_confirma_salir = false;
    }

    ImGui::Separator();
    ImGui::TextWrapped("%s", g_ayuda ? g_ayuda : "");
    const std::string aviso = g_mensaje ? std::string(T(g_mensaje)) : AvisoDeReinicio();
    ImGui::TextColored(ImVec4(0.94f, 0.76f, 0.35f, 1.0f), "%s", aviso.c_str());

    // A fixed ID with ###: the ID changes with the text, and without it the cursor left the button when it asked for
    // confirmation.
    const std::string restaurar = std::string(T(g_confirma_restaurar ? "Sure? Press Again to Restore" : "Restore All Defaults")) + "###restaurar";
    if (ImGui::Button(restaurar.c_str())) {
      g_confirma_salir = false;
      if (g_confirma_restaurar) {
        RestaurarValores();
        g_mensaje = "Settings restored. Your saves were not changed.";
      } else {
        g_mensaje = nullptr;
      }
      g_confirma_restaurar = !g_confirma_restaurar;
    }
    const char* salir = T(g_confirma_salir ? "Sure? Press Again to Quit" : "Quit Game");
    ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(salir).x - ImGui::GetStyle().FramePadding.x * 2.0f);
    if (ImGui::Button((std::string(salir) + "###salir").c_str())) {
      g_confirma_restaurar = false;
      if (g_confirma_salir) {
        if (g_sucio) {
          rex::cvar::SaveConfig(config);
          g_sucio = false;
        }
        rex::ui::RequestQuitGame();
      }
      g_confirma_salir = !g_confirma_salir;
    }
    ImGui::TextDisabled("%s     %s     %s", T("L / R: Tab"), T("Left / Right: Change"), T("B: Close"));

    // B closes. It goes the same way as the shortcut, and deferred: the dialog cannot be deleted while it is drawn.
    const ImGuiKey atras = io.ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceDown : ImGuiKey_GamepadFaceRight;
    if (ImGui::IsKeyPressed(atras, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      rex::ui::RequestCloseSettings();
    }
  }
  ImGui::End();
  ImGui::PopStyleColor(kColoresTema);
  if (con_fuente) {
    ImGui::PopFont();
  }

  // It saves by itself: two seconds after the last change and on closing (AlCerrar).
  if (g_sucio && std::chrono::steady_clock::now() - g_ultimo_cambio > std::chrono::seconds(2)) {
    rex::cvar::SaveConfig(config);
    g_sucio = false;
  }
  return true;
}

void AlCerrar(const std::filesystem::path& config) {
  if (g_sucio) {
    rex::cvar::SaveConfig(config);
    g_sucio = false;
  }
  g_mensaje = nullptr;
  g_confirma_restaurar = g_confirma_salir = false;
}

}  // namespace

const char* T(std::string_view ingles) {
  static const std::unordered_map<std::string_view, const FilaTexto*> tabla = [] {
    std::unordered_map<std::string_view, const FilaTexto*> t;
    for (const FilaTexto& fila : kTextos) {
      t.emplace(fila[0], &fila);
    }
    return t;
  }();
  const auto it = tabla.find(ingles);
  // What is not in the table (language names, 720p, CRT) shows as it is. The key is always a literal.
  return it != tabla.end() ? (*it->second)[Idioma()] : ingles.data();
}

ImFont* FuenteDelMenu() { return g_fuente; }

int FilaSelector(const char* id, const char* etiqueta, const char* valor) {
  return FilaComun(id, etiqueta, valor, T("To move a profile to another console, copy its folder inside saves."));
}

void ConfigurarFuente(ImFontAtlas* atlas) {
#if REX_PLATFORM_SWITCH
  // The console's font, without copying it into the NRO: the standard one has Latin and Cyrillic; Korean and Chinese,
  // their own.
  const size_t idioma = Idioma();
  const PlSharedFontType tipo = idioma == 8   ? PlSharedFontType_KO
                                : idioma == 9 ? PlSharedFontType_ChineseTraditional
                                              : PlSharedFontType_Standard;
  PlFontData datos{};
  if (R_FAILED(plInitialize(PlServiceType_User)) || R_FAILED(plGetSharedFontByType(&datos, tipo)) || !datos.address) {
    REXLOG_ERROR("[menu] sin la fuente de la consola: el menu usa la fuente pequena del SDK");
    return;
  }
  // Only this language's characters and those of the language names: whole Chinese, Korean or Japanese do not fit in
  // the atlas.
  ImFontGlyphRangesBuilder rangos;
  rangos.AddRanges(atlas->GetGlyphRangesDefault());
  for (const FilaTexto& fila : kTextos) {
    rangos.AddText(fila[idioma]);
  }
  rangos.AddText("Español");
  static ImVector<ImWchar> resultado;
  resultado.clear();  // the base's menu rebuilds the atlas when its font changes
  rangos.BuildRanges(&resultado);
  ImFontConfig configuracion;
  configuracion.FontDataOwnedByAtlas = false;
  configuracion.OversampleH = configuracion.OversampleV = 1;
  configuracion.PixelSnapH = true;
  configuracion.GlyphRanges = resultado.Data;
  g_fuente = atlas->AddFontFromMemoryTTF(datos.address, int(datos.size), 19.0f, &configuracion);
  REXLOG_INFO("[menu] idioma {}, fuente de la consola tipo {}: {}", kCodigos[idioma], int(tipo), g_fuente ? "cargada" : "FALLO");
#else
  (void)atlas;
#endif
}

void Registrar() {
  rex::ui::RegisterMainMenu(Dibujar, AlCerrar);
}

}  // namespace nfsmw::menu

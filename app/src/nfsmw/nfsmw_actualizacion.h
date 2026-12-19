// nfsmw - new version notice and update from the console.
#pragma once

#include <filesystem>
#include <functional>
#include <string>

namespace rex::ui {
class ImGuiDialog;
class ImGuiDrawer;
}  // namespace rex::ui

namespace nfsmw::actualizacion {

// The window (notice, card, download and end). idioma: the row of game_menu_text.h; cerrar: closes the game.
rex::ui::ImGuiDialog* CrearDialogo(rex::ui::ImGuiDrawer* dibujante, std::filesystem::path config,
                                   std::function<int()> idioma, std::function<void()> cerrar);

// The thread that asks for the new version (when the game reaches the menus) and the download.
void Arrancar(std::filesystem::path config);

// Switch: false when there are no game shaders (deko3d_glsl.bin, made by the web installer), after saying so on
// screen.
bool HayShaders(int idioma);

// The buttons every window uses.
enum class BotonComun { kSeguir, kCerrar, kVolver, kReintentar, kCancelar };
const char* TextoBoton(BotonComun b, int idioma);

// Every text, for the menu's font.
std::string Textos();

// The new version's toml with what the player had changed in theirs. "referencia": the toml the installed version
// shipped with (inside the NRO). No dependencies: it is tested on the PC (tools/tests/actualizacion_toml.cpp).
std::string MezclarToml(const std::string& nuevo, const std::string& instalado, const std::string& referencia);

// true when a is later than b ("1.10.0" > "1.9.2"; the leading "v" does not count). false for anything that is not a
// version.
bool VersionPosterior(const std::string& a, const std::string& b);

}  // namespace nfsmw::actualizacion

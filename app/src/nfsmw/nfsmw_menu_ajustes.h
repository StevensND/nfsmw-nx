// nfsmw - the app's settings menu (L + R + Right), in tabs and with names for any player. It takes the place on
// screen of the SDK's cvar tree, still available with nfsmw_menu_antiguo = true in the toml. Options not shown here
// are still read from the toml. Only what is seen changes: each row writes its cvar.
#pragma once

#include <cstdint>
#include <string_view>

struct ImFont;
struct ImFontAtlas;

namespace nfsmw::menu {

// In OnConfigureFonts: loads the console's font with only the chosen language's characters.
void ConfigurarFuente(ImFontAtlas* atlas);
// Once, at the start: hooks the menu to the SDK's settings dialog.
void Registrar();
// The text in the menu's language; the key is the English text (nfsmw_menu_textos.inc).
const char* T(std::string_view ingles);

// The menu's font, for the performance panels too; nullptr if it could not be loaded.
ImFont* FuenteDelMenu();

// For the saves section: a row with - and +, like the others. Returns -1, 0 or +1.
int FilaSelector(const char* id, const char* etiqueta, const char* valor);

}  // namespace nfsmw::menu

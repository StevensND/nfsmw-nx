// nfsmw - link the MEGA music with a code or a QR, without typing the link.
#pragma once

#include "../game_menu.h"

#include <filesystem>
#include <functional>
#include <string>

namespace nfsmw::vincular {

// idioma: the row of game_menu_text.h; menu: opens or closes the menu; cerrar: closes the game.
rex::ui::ImGuiDialog* CrearDialogo(rex::ui::ImGuiDrawer* dibujante, std::filesystem::path config,
                                   std::function<int()> idioma, std::function<void()> menu, std::function<void()> cerrar);

// "Link with MEGA", with what there is now ("Not linked", "Linked (songs: 42)").
blur::GameMenuDialog::Setting FilaDelMenu(int idioma);

// Every text, for the menu's font.
std::string Textos();

}  // namespace nfsmw::vincular

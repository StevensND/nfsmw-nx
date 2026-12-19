// nfsmw - what other files ask of the player's own music.
#pragma once

#include <string>

namespace nfsmw::musica_propia {
bool EnMenus();  // the game is in its menus (neither the intro nor a race)

// Reads the MEGA folder again, at most every 15 s (the Music tab, while it is on show).
void PedirRefresco();

// The link just saved ("" when unlinked): if it is not this session's, nothing is read again until the game is
// reopened.
void CarpetaVinculada(const std::string& enlace);
}  // namespace nfsmw::musica_propia

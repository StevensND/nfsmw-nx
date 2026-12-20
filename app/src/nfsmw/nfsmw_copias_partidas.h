//nfsmw - backups of the saves, by hand, from the menu's Saves tab.
//
//   saves/backups/<profile folder>/<date_time>/          a copy: what was in saves/<profile folder>
//   saves/backups/<profile>/<date_time>.achievements.toml  the achievements there were then (a restore adds them)
//   saves/backups/restore.txt                            a pending restore (applied at the start)
//
// Nothing is automatic: the player makes the copy, chooses to restore it (when the game is opened again, with the state
// of that moment put aside first as another copy) or deletes it.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace nfsmw::copias {

// At the start, before the game reads the saves: finishes or applies the pending restore and removes what half-made
// copies left. What it does goes in avisos (there is no log yet).
void AplicarRestauracionPendiente(const std::filesystem::path& saves, std::vector<std::string>& avisos);

// Registers the menu's Saves tab (game_menu.h, SetGameMenuSavesRows).
void RegistrarApartadoSave(const std::filesystem::path& saves);

// The tab's texts in every language: their characters go in the menu's font.
std::string TextosDelMenu();

}  // namespace nfsmw::copias

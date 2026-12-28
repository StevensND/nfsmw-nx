//nfsmw - backups of the saves, by hand, from the menu's Saves tab.
//
//   saves/backups/<profile folder>/<date_time>/          a copy: what was in saves/<profile folder>
//   saves/backups/<profile>/<date_time>.achievements.toml  the achievements there were then (a restore adds them)
//   saves/backups/restore.txt                            a pending restore (applied at the start)
//
// Only the cheat menu copies by itself (CopiarPartidas); otherwise the player makes the copy, chooses to restore it (when the game is opened again, with the state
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

// Copies every profile's save now, for the cheat menu (nfsmw_trucos.cpp). UI thread. false: a save there is has no copy
// (the game is using it, or none could be copied). true with no saves yet.
bool CopiarPartidas();

// The tab's texts in every language: their characters go in the menu's font.
std::string TextosDelMenu();

}  // namespace nfsmw::copias

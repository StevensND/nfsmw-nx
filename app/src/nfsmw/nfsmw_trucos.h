//nfsmw - the cheat menu (L + R + Left): heat level, money, bounty and never busted. See nfsmw_trucos.cpp.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

struct PPCContext;

namespace nfsmw::trucos {

// Once per game frame, on the game's own thread (the hook of sub_824411B8, nfsmw_prueba_entrada.cpp): does what the
// menu asked for.
void EnFotograma(PPCContext& ctx, uint8_t* base);

// Registers the menu's rows and the button combo. config: the player's file. abrir: opens the menu; called on the
// input thread, so it has to go to the UI thread by itself.
void Arrancar(const std::filesystem::path& config, std::function<void()> abrir);

// The texts in every language: their characters go in the menu's font.
std::string Textos();

}  // namespace nfsmw::trucos

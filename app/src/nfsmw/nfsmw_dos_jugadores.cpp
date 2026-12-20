// nfsmw - split screen (issue 37).
//
// With input_single_player every controller is player 1, and the game never saw a second one: in player 2's screen
// (PressStart.fng, uiQRPressStart) Start always came as controller 0, player 1's, and nobody could join. The SDK asks
// here whether the game is in split screen; only then is there one player per controller. This is
// cFrontendDatabase::IsSplitScreenMode: the game mode (+0x12C) with bit 4, quick race, and two players (+0).
// FEDatabase is at 0x82A2C684 (sub_82167570 and 13 other equal checks). The other editions are moved into the layout of
// the Spanish PAL one (nfsmw_ediciones.cpp): the address holds for all of them.

#include "nfsmw/nfsmw_dos_jugadores.h"

#include <rex/input/device_assignment.h>
#include <rex/memory.h>
#include <rex/system/kernel_state.h>

#include <cstdint>

namespace nfsmw::dos_jugadores {
namespace {

constexpr uint32_t kFEDatabase = 0x82A2C684;
constexpr uint32_t kModoDeJuego = 0x12C;
constexpr uint32_t kCarreraRapida = 4;

bool PantallaPartida() {
  auto* nucleo = REX_KERNEL_STATE();
  auto* memoria = nucleo ? nucleo->memory() : nullptr;
  if (!memoria) return false;
  const uint32_t db = rex::memory::load_and_swap<uint32_t>(memoria->TranslateVirtual(kFEDatabase));
  if (!db) return false;
  const uint8_t* p = memoria->TranslateVirtual<const uint8_t*>(db);
  return p[0] == 2 && (rex::memory::load_and_swap<uint32_t>(p + kModoDeJuego) & kCarreraRapida);
}

}  // namespace

void Registrar() { rex::input::SetLocalMultiplayerQuery(&PantallaPartida); }

}  // namespace nfsmw::dos_jugadores

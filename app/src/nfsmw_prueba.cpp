// nfsmw-nx (2026-12-02): the 287's race test helper (its app/src/nfsmw_prueba_entrada.cpp), the part the PC census runs
// need: the game's own AI drives the player's car, so a scripted race follows the track instead of hitting a wall with
// the throttle held, and every game state change is logged.
// The rest of that file (the position autopilot, the car dumps, the scripted menus) comes with the app graft.
//
// The game has a script command "ForceAIControl" (registered with sub_8237B858 at 0x8235ED28; handler sub_82367128):
// with r3 = 0 it takes player 1 from the list at 0x82C74BA0 (sub_82366FB0), finds its AI interface (sub_8231AF38) and,
// unless it has it already, turns AI control on (virtual function +16 with 1). The game does it when the player crosses
// the finish line: the AI drives the player's car along the racing line.

#include <chrono>
#include <cstdint>
#include <cstring>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging/macros.h>
#include <rex/ppc/context.h>

REXCVAR_DEFINE_BOOL(nfsmw_prueba_ia_conduce, false, "NFSMW",
                    "Tests: in every race the game's AI drives the player's car (the ForceAIControl command), so it "
                    "follows the track")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
// The 287's c7_ia_conduce_1 (AI 30 frames after entering the race, during the intro, with the script's A presses
// inside the race) left the car upside down off the track: it takes over after the countdown. Ironwood Estates: intro
// about 7 s, then "3" at +7.2 s, "2" at +8.2, "1" at +9.2, the start at +10.2; 8.7 takes over at the "2".
REXCVAR_DEFINE_DOUBLE(nfsmw_prueba_ia_conduce_retraso_s, 8.7, "NFSMW",
                      "Tests: seconds from the start of the race (game state 6) until the AI takes the player's car "
                      "(nfsmw_prueba_ia_conduce)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_824411B8);
REX_EXTERN(__imp__sub_82367128);

namespace nfsmw::prueba {
namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kGameState = 0x82A39AD8;  // 6 = in a race
constexpr uint32_t kStateRace = 6;

uint32_t Read32(const uint8_t* base, uint32_t address) {
  uint32_t v = 0;
  std::memcpy(&v, base + address, sizeof(v));
  return __builtin_bswap32(v);
}

// Calls a game function for player 1 in the middle of another: the volatile registers and LR are put back.
uint32_t CommandPlayer1(PPCContext& ctx, uint8_t* base, void (*function)(PPCContext&, uint8_t*)) {
  const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64, r6 = ctx.r6.u64;
  const uint64_t r7 = ctx.r7.u64, r8 = ctx.r8.u64, r9 = ctx.r9.u64, r10 = ctx.r10.u64;
  const uint64_t lr = ctx.lr;
  ctx.r3.u64 = 0;  // player 1
  function(ctx, base);
  const uint32_t result = ctx.r3.u32;
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  ctx.r5.u64 = r5;
  ctx.r6.u64 = r6;
  ctx.r7.u64 = r7;
  ctx.r8.u64 = r8;
  ctx.r9.u64 = r9;
  ctx.r10.u64 = r10;
  ctx.lr = lr;
  return result;
}

// The game's main thread only.
uint32_t g_last_state = UINT32_MAX;
Clock::time_point g_state_since{};
bool g_in_race = false;
bool g_ai_on = false;
Clock::time_point g_race_start{};

// One line per game state change (a few per race) with how long the previous state lasted: the loads are the states
// between the menu and the race.
void LogState(uint32_t state) {
  if (state == g_last_state) {
    return;
  }
  const auto now = Clock::now();
  if (g_last_state != UINT32_MAX) {
    REXLOG_INFO("[prueba] game state {} -> {}: {:.2f} s in state {}", g_last_state, state,
                std::chrono::duration<double>(now - g_state_since).count(), g_last_state);
  }
  g_last_state = state;
  g_state_since = now;
}

// Once a race, nfsmw_prueba_ia_conduce_retraso_s after the race state begins: ForceAIControl for player 1. Armed again
// when the race state ends.
void AiDrives(PPCContext& ctx, uint8_t* base, uint32_t state) {
  if (state != kStateRace) {
    g_in_race = false;
    g_ai_on = false;
    return;
  }
  if (!g_in_race) {
    g_in_race = true;
    g_race_start = Clock::now();
    return;
  }
  if (g_ai_on) {
    return;
  }
  const double seconds = std::chrono::duration<double>(Clock::now() - g_race_start).count();
  if (seconds < REXCVAR_GET(nfsmw_prueba_ia_conduce_retraso_s)) {
    return;
  }
  CommandPlayer1(ctx, base, __imp__sub_82367128);
  g_ai_on = true;
  REXLOG_INFO("[prueba] race: the game's AI drives the player's car (ForceAIControl, {:.1f} s into the race)", seconds);
}

}  // namespace
}  // namespace nfsmw::prueba

// The game's frame render (main thread): the clock for the AI takeover.
REX_HOOK_RAW(sub_824411B8) {
  const uint32_t state = nfsmw::prueba::Read32(base, nfsmw::prueba::kGameState);
  nfsmw::prueba::LogState(state);
  if (REXCVAR_GET(nfsmw_prueba_ia_conduce)) {
    nfsmw::prueba::AiDrives(ctx, base, state);
  }
  __imp__sub_824411B8(ctx, base);
}

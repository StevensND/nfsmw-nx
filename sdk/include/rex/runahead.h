// renut-ultimate (2026-12-17, the redesign table's T14): a game thread's loops fetched ahead of it
// by a helper on another core, from where the loop is NOW (the trail, rex/trail.h, replays where it was last frame).
//
// At a `run` rule's load (tools/prefetch_ahead.py: `<address> run <step> <count> <skip> <mode> <offset> ...`) the game's thread
// posts one 64-bit word into its run ring: the load's guest address and the rule's number + 1 (REX_PF_RUN; the trail visit's four
// instructions, no test: a thread nobody follows posts into a shared idle ring). The ring is 256 words, written in order like the
// trail, so the helper reads lines the game has moved past and no line bounces between the cores at every post. A helper thread at
// the lowest priority on the cores memory_runahead_cores names (core 3 by default, the one the game's threads leave mostly idle)
// reads the new words, and for each asks for what the loop will read `skip` to `skip + count` entries further on: entry k is `step`
// bytes after entry k - 1; mode 0 (stride): the lines at the offsets from each entry's address; mode 1 (array of pointers): the entry
// is a guest pointer, read through the same fault-safe look the prefetch rules use (sdk/src/core/exception_handler_switch.cpp's
// rex_spec_load table: a fault gives 0), and the lines at the offsets from where it points. The helper only asks (PRFM into the L2,
// which the cores share): it can never change the game.
//
// Off unless asked for: CMake RENUT_RUNAHEAD (OFF; without it REX_PF_RUN is nothing), and the cvar memory_runahead (false).
#pragma once

#include <atomic>
#include <cstdint>

struct PPCContext;

namespace rex::runahead {

// One `run` rule, as tools/prefetch_ahead.py writes it into the generated pch (REX_PF_RUNS) and the app hands it over (Rules).
struct Rule {
  static constexpr uint32_t kOffsets = 12, kMost = 64;
  int32_t step = 0;     // bytes from one entry to the next
  uint16_t count = 0;   // how many entries ahead to ask for
  uint16_t skip = 0;    // the first entry asked for (from the one the game is at)
  uint8_t mode = 0;     // 0: stride, 1: array of guest pointers
  uint8_t offsets = 0;  // how many of `off`
  int16_t off[kOffsets]{};
};

// A thread's run ring: kRing 64-bit words on 2 * kRing * 8 bytes, so the post's wrap is one bit cleared (as the trail's).
constexpr uint32_t kRing = 256, kRingBytes = kRing * 8, kWrapBit = 11;  // (2 KB of ring, the pointer's bit 11 cleared after it)
static_assert(kRingBytes == 1u << kWrapBit);

// The app's rules (from REX_PF_RUNS); without a call no helper is made.
void Rules(const Rule* rules, uint32_t n);
// A guest thread's start and end (sdk/src/system/xthread.cpp, beside rex::trail's): its own box while the helper follows it.
void ThreadStarts(PPCContext* ctx, const char* name);
void ThreadEnds(PPCContext* ctx);

// The entries a rule asks for from a posted address, as the helper computes them (also what tools/tests/runahead_test.cpp checks).
// `peek` reads a guest word (big-endian, as the game wrote it) and returns 0 where nothing is; `ask` gets each guest address.
// lo / hi: where a peeked element may point for it to be followed (memory_runahead_from / _to; the first form: 0xA0000000 to 0xFFD00000).
template <class Peek, class Ask>
inline uint32_t Expand(const Rule& r, uint32_t ea, Peek&& peek, Ask&& ask, uint32_t lo = 0xA0000000u, uint32_t hi = 0xFFD00000u) {
  uint32_t asked = 0;
  uint32_t last_line = 0xFFFFFFFFu;
  for (uint32_t k = r.skip; k < uint32_t(r.skip) + r.count; ++k) {
    const uint32_t at = ea + uint32_t(int64_t(r.step) * int64_t(k));
    uint32_t from = at;
    if (r.mode == 1) {
      if (at & 3) break;
      from = peek(at);
      // only where a guest object can lie (the views 0xA0000000 to 0xFFCFFFFF, aligned), as the prefetch rules' look-ahead
      if (from < lo || from >= hi || (from & 3)) continue;
    }
    for (uint32_t o = 0; o < r.offsets && o < Rule::kOffsets; ++o) {
      const uint32_t a = from + uint32_t(int32_t(r.off[o]));
      if ((a >> 6) == last_line) continue;  // (neighbouring offsets in one line: one ask)
      last_line = a >> 6;
      ask(a);
      ++asked;
    }
  }
  return asked;
}

}  // namespace rex::runahead

// The idle box every thread's context starts with (never null on the Switch, so the post needs no test); nullptr elsewhere.
#ifndef REX_RUNAHEAD_IDLE_BOX  // (also in rex/ppc/context.h)
#if defined(__SWITCH__)
extern "C" uint64_t* rex_runahead_idle_box(void) noexcept;
#define REX_RUNAHEAD_IDLE_BOX() rex_runahead_idle_box()
#else
#define REX_RUNAHEAD_IDLE_BOX() nullptr
#endif
#endif

/**
 * @file    rex/kernel/guest_random.h
 * @brief   Port 522 (lp3-nx, 2026-11-30): random bytes for the guest's XNetRandom and XeCryptRandom.
 *
 * The SDK filled both with a constant (0xBB, 0xFD), so every GUID a game made from them was the same. Unreal Engine 3's
 * appCreateGuid uses them, and its checkpoints keep actors by GUID: a reload mixed Lost Planet 3's actors up (the player
 * respawned inside the rock at the ice cave's entrance). The console gives random bytes; so does Xenia.
 *
 * A generator per thread (xoshiro256**), seeded once from std::random_device (inside try: a library whose device is
 * missing throws), the clock and the thread, so a fill makes no system call and cannot throw. Not for cryptography: the
 * guest's own uses are GUIDs, nonces and session ids of a single-player run. `lp3_guest_random` (on) turns it off: the
 * constant fills again (xboxkrnl_crypt.cpp). tools/tests/guest_random_test.cpp checks the pure parts below.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace rex::kernel {

struct GuestRandomState {
  uint64_t s[4] = {0, 0, 0, 0};
};

inline uint64_t GuestRandomSplitMix(uint64_t &x) {
  uint64_t z = (x += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

// Any seed gives a usable state (splitmix64 never makes all four words zero from one 64-bit seed in practice; an all-zero
// state is caught anyway).
inline void GuestRandomSeed(GuestRandomState &g, uint64_t seed) {
  uint64_t x = seed;
  for (uint64_t &v : g.s)
    v = GuestRandomSplitMix(x);
  if (!(g.s[0] | g.s[1] | g.s[2] | g.s[3]))
    g.s[0] = 1;
}

inline uint64_t GuestRandomNext(GuestRandomState &g) {
  auto rotl = [](uint64_t v, int k) { return (v << k) | (v >> (64 - k)); };
  const uint64_t result = rotl(g.s[1] * 5, 7) * 9;
  const uint64_t t = g.s[1] << 17;
  g.s[2] ^= g.s[0];
  g.s[3] ^= g.s[1];
  g.s[1] ^= g.s[2];
  g.s[0] ^= g.s[3];
  g.s[2] ^= t;
  g.s[3] = rotl(g.s[3], 45);
  return result;
}

// Exactly 'n' bytes at 'out' (none when it is null).
inline void GuestRandomFill(GuestRandomState &g, uint8_t *out, size_t n) {
  if (!out)
    return;
  while (n >= 8) {
    const uint64_t v = GuestRandomNext(g);
    std::memcpy(out, &v, 8);
    out += 8;
    n -= 8;
  }
  if (n) {
    const uint64_t v = GuestRandomNext(g);
    std::memcpy(out, &v, n);
  }
}

// xboxkrnl_crypt.cpp: whether the guest gets random bytes (lp3_guest_random), and the fill from this thread's
// generator (seeded on its first use). With the key off, the callers keep their constant fills.
bool GuestRandomOn();
void FillGuestRandom(void *out, size_t n);

}  // namespace rex::kernel

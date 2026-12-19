// nfsmw - a 64-bit fingerprint of some content with the A57's CRC32 instructions.
//
// Why. Content fingerprints (raw textures, texture data, lines of the geometry store) only decide whether bytes seen
// again are the same as before. They are never saved to disk and are no table's key. With XXH3 the A57 does some 3
// bytes a cycle (its NEON loop).
//
// What. Two lanes over the 8-byte words (even to 0, odd to 1). Each lane goes through BOTH of the hardware's
// polynomials, CRC32C (crc32cx) and CRC32 (crc32x): four independent chains, ~4 bytes a cycle and no setup cost. They
// are folded to 64 bits with an invertible mix a lane and the length.
//
// Collisions. Within a lane the pair of CRCs is the remainder modulo the product of two different polynomials of
// degree 32 (degree 64): any change of under 64 bits in a lane (a changed word, a burst) is always detected. Other
// changes escape with probability ~2^-64, as with XXH3. The data are the game's own.
//
// On the PC (without the instructions) and with nfsmw_huellas_crc = false: XXH3. Fingerprints saved to disk (shader
// and pipeline caches) use XXH3.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <rex/cvar.h>
#include <xxhash.h>

#if defined(__ARM_FEATURE_CRC32) && defined(__aarch64__)
#include <arm_acle.h>
#define NFSMW_HUELLA_CRC 1
#else
#define NFSMW_HUELLA_CRC 0
#endif

REXCVAR_DECLARE(bool, nfsmw_huellas_crc);  // nfsmw_nativo_sistema.cpp

namespace nfsmw {

#if NFSMW_HUELLA_CRC
namespace detalle_crc {

// Bijective in v0 with v1 fixed and in v1 with v0 fixed.
inline uint64_t Mezclar(uint64_t v0, uint64_t v1, uint64_t bytes) {
  uint64_t h = v0 * 0x9E3779B97F4A7C15ull;
  h ^= h >> 32;
  h += v1 * 0xC2B2AE3D27D4EB4Full;
  h ^= h >> 29;
  h *= 0x165667B19E3779F9ull;
  h ^= h >> 32;
  h ^= bytes * 0xFF51AFD7ED558CCDull;
  h ^= h >> 31;
  return h;
}

inline uint64_t Huella(const uint8_t* p, size_t n, uint64_t semilla) {
  const size_t bytes = n;
  uint32_t c0 = uint32_t(semilla), i0 = uint32_t(semilla >> 32);    // carril 0: CRC32C, CRC32
  uint32_t c1 = ~uint32_t(semilla), i1 = ~uint32_t(semilla >> 32);  // carril 1
  while (n >= 16) {
    uint64_t a, b;
    std::memcpy(&a, p, 8);
    std::memcpy(&b, p + 8, 8);
    c0 = __crc32cd(c0, a);
    i0 = __crc32d(i0, a);
    c1 = __crc32cd(c1, b);
    i1 = __crc32d(i1, b);
    p += 16;
    n -= 16;
  }
  if (n >= 8) {
    uint64_t a;
    std::memcpy(&a, p, 8);
    c0 = __crc32cd(c0, a);
    i0 = __crc32d(i0, a);
    p += 8;
    n -= 8;
  }
  if (n >= 4) {
    uint32_t a;
    std::memcpy(&a, p, 4);
    c1 = __crc32cw(c1, a);
    i1 = __crc32w(i1, a);
    p += 4;
    n -= 4;
  }
  while (n) {
    c1 = __crc32cb(c1, *p);
    i1 = __crc32b(i1, *p);
    ++p;
    --n;
  }
  return Mezclar(uint64_t(c0) | (uint64_t(i0) << 32), uint64_t(c1) | (uint64_t(i1) << 32), uint64_t(bytes));
}

}  // namespace detalle_crc
#endif

// The fingerprint of [datos, datos + bytes), chained from `semilla` (0 = a new one). Only to compare in memory within
// a session: the value depends on the platform and on the cvar.
inline uint64_t HuellaContenido(const void* datos, size_t bytes, uint64_t semilla = 0) {
#if NFSMW_HUELLA_CRC
  static const bool crc = REXCVAR_GET(nfsmw_huellas_crc);
  if (crc) {
    return detalle_crc::Huella(static_cast<const uint8_t*>(datos), bytes, semilla);
  }
#endif
  return XXH3_64bits_withSeed(datos, bytes, semilla);
}

}  // namespace nfsmw

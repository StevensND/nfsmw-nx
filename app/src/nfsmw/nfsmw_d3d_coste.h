#pragma once

/*
 * WHAT THE GAME'S THREAD PAYS TO WRITE THE PM4, AND WHICH PATH THE Draw* TAKE.
 *
 * 1 of every 64 Draw* is timed whole (inclusive), less the waits for the ring that fall inside (sub_825A5D18 and
 * sub_82597690, nfsmw_espera_anillo.cpp). Apart, its FlushState and, inside it, the streams and the shaders (game
 * code, 825A2D80 and 825A3AF0). The rest of the Draw* is the DRAW_INDX and its packets. Also the split of
 * DrawVertices and DrawIndexedVertices by the block bits of dev+0x28C0, with a query open, of several runs, and
 * those F1 can make natively.
 *
 * Only the game's thread that uses the D3D touches this (no atomics). One "[d3d_coste]" line every 10 s. Measures
 * only.
 */

#include <array>
#include <atomic>
#include <cstdint>

#include "nfsmw_dibujo_f1.h"

namespace nfsmw::espera_anillo {
// Nanoseconds the game's D3D has slept waiting for the ring (the two hooked waits), since the start.
extern std::atomic<uint64_t> g_ns_d3d;
}  // namespace nfsmw::espera_anillo

namespace nfsmw::d3d_coste {

// The paths: nfsmw::f1::Camino (nfsmw_dibujo_f1.h).
constexpr uint32_t kCaminos = 6;

struct Estado {
  uint32_t turno = 0;
  bool midiendo = false;      // the Draw* in progress is being timed
  uint64_t ns_flush = 0;      // FlushState of the Draw* in progress (inclusive, without waits)
  uint64_t ns_juego = 0;      // streams and shaders inside that FlushState
  // Totals of the interval.
  uint64_t dibujos = 0, medidos = 0;
  uint64_t ns_total = 0, ns_flush_total = 0, ns_juego_total = 0, ns_esperas = 0;
  std::array<uint64_t, kCaminos> caminos{};
  uint64_t no_indexados = 0;
  int64_t siguiente_ms = 0;
  uint64_t fotogramas_informe = 0;
};
inline Estado g_estado;

inline uint64_t NsEsperas() { return espera_anillo::g_ns_d3d.load(std::memory_order_relaxed); }

}  // namespace nfsmw::d3d_coste

#pragma once

/*
 * THE Draw* WITHOUT THE ORIGINAL: WHAT IS COMPUTED. Used by NfsmwDibujoF1 (nfsmw_d3d_registros_nativo.cpp).
 *
 * Normal path (dev+0x28C0 & 0x3F == 0, without a query and one run):
 *   DrawVertices(dev r3, primitive r4, start r5, count r6):
 *     if [dev+0x2D14] != start: [dev+0x2D14] = start and bit 1<<61 in [dev+0x28]. FlushState. A 3-word DRAW_INDX:
 *     C0012201, visibility, count<<16 | primitive & 0x3F | 0x80 (automatic indices).
 *   DrawIndexedVertices(dev r3, -, -, start r6, count r7):
 *     if [dev+0x2D14] != 0: to 0 and the same bit. FlushState. A 5-word DRAW_INDX: C0032201, visibility, count<<16 |
 *     4 (| 0x800 with 32-bit indices), VGT_DMA_BASE and VGT_DMA_SIZE of the index object.
 *   Visibility: byte [dev+12234+c] with c = [dev+12299] (0: no query), bit 8 if c != 0, without bits 6-7.
 *   After FlushState: if [dev+0] > [dev+8], a segment change (82597268, which returns the write in r3); the words go
 *   from write+4 and [dev+0] is left at the last.
 */

#include <cstdint>

#include "nfsmw_nativo_ganchos.h"

namespace nfsmw::f1 {

constexpr uint32_t kIndiceBase = 0x2D14;     // VGT_INDX_OFFSET in the mirror (11540)
constexpr uint32_t kSucios28 = 0x28;         // su bit sucio: 1 << 61
constexpr uint32_t kBloques = 0x28C0;        // the D3D's block byte (10432)
constexpr uint32_t kByteConsulta = 12299;    // consulta de oclusion activa (8258F3D8 / 8258F3F8)
constexpr uint32_t kTablaConsultas = 12234;  // the per-query visibility word
constexpr uint32_t kObjetoIndices = 12532;   // SetIndices' (8258DA60)

// Which path the Draw* would take (the report uses the same numbers: nfsmw_d3d_coste.h).
enum Camino : uint32_t { kNormal, kExtensiones, kBloque, kConsulta, kVariosTramos, kSinIndices };

// Mem: L8, L32 and L64 (big-endian guest reads), E32 and E64 (writes).
template <typename Mem>
Camino CaminoDe(bool indexado, uint32_t dev, uint32_t cuenta, Mem& m) {
  const uint32_t bloques = m.L8(dev + kBloques) & 0x3Fu;
  if (bloques & ~0x04u) {
    return kBloque;
  }
  if (bloques) {
    return kExtensiones;
  }
  if (m.L8(dev + kByteConsulta)) {
    return kConsulta;
  }
  if (cuenta > 0xFFFFu) {
    return kVariosTramos;
  }
  if (indexado && !m.L32(dev + kObjetoIndices)) {
    return kSinIndices;
  }
  return kNormal;
}

// The words of the original's DRAW_INDX on the normal path (CaminoDe == kNormal).
template <typename Mem>
void CalcularDrawIndx(bool indexado, uint32_t dev, uint32_t r4, uint32_t r6, uint32_t r7, Mem& m,
                      nativo::DrawIndxNativo& d) {
  const uint32_t visibilidad = m.L8(dev + kTablaConsultas) & 0x3Fu;  // no query: entry 0, without bits 6-8
  if (indexado) {
    const uint32_t objeto = m.L32(dev + kObjetoIndices);
    const uint32_t formato = m.L32(objeto);
    const uint32_t direccion = m.L32(objeto + 12);
    const uint32_t inicio = r6, cuenta = r7;
    uint32_t a = 0, iniciador = (cuenta << 16) | 4u, tamano = 0;
    if (formato & 0x80000000u) {  // 32-bit indices
      a = (inicio << 2) + direccion;
      iniciador |= 0x800u;
      tamano = ((cuenta << 1) & 0xFFFFFEu) | 0x80000000u;
    } else {
      a = (inicio << 1) + direccion;
      tamano = (cuenta & 0xFFFFFFu) | 0x40000000u;
    }
    d.n = 5;
    d.palabras[0] = 0xC0032201u;  // DRAW_INDX with a predicate, 4 payload words
    d.palabras[1] = visibilidad;
    d.palabras[2] = iniciador;
    d.palabras[3] = ((((a >> 20) & 0xFFFu) + 512u) & 0x1000u) + (a & 0x1FFFFFFFu);
    d.palabras[4] = tamano;
  } else {
    const uint32_t cuenta = r6;
    d.n = 3;
    d.palabras[0] = 0xC0012201u;  // DRAW_INDX with a predicate, 2 payload words
    d.palabras[1] = visibilidad;
    d.palabras[2] = (cuenta << 16) | (r4 & 0x3Fu) | 0x80u;
    d.palabras[3] = d.palabras[4] = 0;
  }
}

// Before FlushState: VGT_INDX_OFFSET in the mirror, as the original.
template <typename Mem>
void PrevioAlFlush(bool indexado, uint32_t dev, uint32_t r5, Mem& m) {
  const uint32_t indice = indexado ? 0u : r5;
  if (m.L32(dev + kIndiceBase) != indice) {
    m.E32(dev + kIndiceBase, indice);
    m.E64(dev + kSucios28, m.L64(dev + kSucios28) | (uint64_t(1) << 61));
  }
}

// After FlushState: the segment change if needed (cambio() calls 82597268 and returns its r3) and, if the marker did
// not take the DRAW_INDX, its words. Returns whether it wrote the words. If the marker carries it, the write is 1 + n
// words further on: the segment change is decided with the one the original would have (prueba_f1).
template <typename Mem, typename Cambio>
bool TrasFlush(uint32_t dev, const nativo::DrawIndxNativo& d, bool en_marcador, Mem& m, Cambio cambio) {
  uint32_t escritura = m.L32(dev + 0);
  const uint32_t como_la_original = en_marcador ? escritura - 4u * (1u + d.n) : escritura;
  if (como_la_original > m.L32(dev + 8)) {
    escritura = cambio();
  }
  if (en_marcador) {
    return false;
  }
  for (uint32_t i = 0; i < d.n; ++i) {
    m.E32(escritura + 4u * (i + 1u), d.palabras[i]);
  }
  m.E32(dev + 0, escritura + 4u * d.n);
  return true;
}

}  // namespace nfsmw::f1

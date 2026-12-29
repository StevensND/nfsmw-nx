// nfsmw-nx (2026-12-29, Saja): the front end's full-screen backgrounds end short of the screen's edges and the garage or the race
// shows round them (the statistics, the Rap Sheet, a rival's bio, the results photo, the car viewer, the fades to black). The
// game's own: a 360 puts out the same border, and a TV of the time hid it in its overscan.
//
// The rules, their thresholds and what each one does are SpeedBreaker's (runtime/gpu/edge_bars.h, v0.2.4, GPL-3.0-or-later,
// https://github.com/SpeedBreakerProject/speedbreaker), for a 16:9 picture:
//   Blackout  one flat black quad, centred, 0.90..0.99 of the screen each way: black to the edges
//   Backdrop  an opaque picture as wide as the screen and nearly as tall: kept as it is, the rows above and below it black
//   Vignette  a translucent picture, clear in its middle, 0.90..0.99 of the screen: stretched to the edges
//   Layer     one flat colour (any alpha), 0.95 of the screen or more but short of an edge: stretched to the edges
// SpeedBreaker draws a black quad again over the outside of it; here its own corners move out, which is the same picture: the quad
// is one colour, so there is nothing in it to stretch.
//
// No game, no renderer: tools/tests/bordes_menu_test.cpp checks this file alone.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace deko3d_nfsmw::bordes {

enum class Fondo : uint8_t { Ninguno, Negro, Foto, Vineta, Capa };

// A vertex in clip space (w = 1), with its colour (ARGB).
struct Vertice {
  float x, y;
  uint32_t argb;
};
struct Caja {
  float x0, x1, y0, y1;
};

constexpr float kBorde = 1.02f;         // where a stretched quad ends, a little past the screen's edge
constexpr float kTolerancia = 1e-3f;    // a vertex on its box's corner
constexpr uint32_t kTexelsBlanca = 32;  // the game's white texture is 32x32
constexpr uint32_t kTexelsFoto = 128;   // a picture is at least this wide and tall

// The box of a quad that is one rectangle along x and y, its corners in order round it.
inline bool CajaRectangulo(const Vertice v[4], Caja &b) {
  b = {v[0].x, v[0].x, v[0].y, v[0].y};
  for (int i = 1; i < 4; ++i) {
    b.x0 = std::min(b.x0, v[i].x);
    b.x1 = std::max(b.x1, v[i].x);
    b.y0 = std::min(b.y0, v[i].y);
    b.y1 = std::max(b.y1, v[i].y);
  }
  const auto igual = [](float a, float c) { return std::fabs(a - c) <= kTolerancia; };
  uint32_t esquinas = 0;
  for (int i = 0; i < 4; ++i) {
    const bool lx = igual(v[i].x, b.x0), hx = igual(v[i].x, b.x1), ly = igual(v[i].y, b.y0), hy = igual(v[i].y, b.y1);
    if (lx == hx || ly == hy)
      return false;
    esquinas |= 1u << ((hx ? 1 : 0) | (hy ? 2 : 0));
    const Vertice &n = v[(i + 1) & 3];
    if (igual(n.x, v[i].x) == igual(n.y, v[i].y))
      return false;
  }
  return esquinas == 0xF;
}

// What the quad is, from its corners and its texture's size. 'mezcla': alpha blending (else opaque). A Vineta is one only if the
// middle of its texture is clear too, which the caller asks (MuestraCentro).
inline Fondo Clasificar(const Vertice v[4], uint32_t ancho, uint32_t alto, bool mezcla, Caja &b) {
  if (!CajaRectangulo(v, b))
    return Fondo::Ninguno;
  const float medio_x = std::fabs(b.x0 + b.x1) * 0.5f, medio_y = std::fabs(b.y0 + b.y1) * 0.5f;
  const float mitad_x = (b.x1 - b.x0) * 0.5f, mitad_y = (b.y1 - b.y0) * 0.5f;
  const bool un_color = v[1].argb == v[0].argb && v[2].argb == v[0].argb && v[3].argb == v[0].argb;
  const auto entre = [](float a, float lo, float hi) { return a >= lo && a <= hi; };
  if (ancho <= kTexelsBlanca && alto <= kTexelsBlanca) {
    if (!un_color)
      return Fondo::Ninguno;
    if ((v[0].argb & 0xFFFFFFu) == 0 && (v[0].argb >> 24) >= 0xF0 && medio_x <= 0.02f && medio_y <= 0.02f &&
        entre(mitad_x, 0.90f, 0.99f) && entre(mitad_y, 0.90f, 0.99f))
      return Fondo::Negro;
    const float llega_x = std::min(-b.x0, b.x1), llega_y = std::min(-b.y0, b.y1);
    if ((llega_x >= 1.0f || medio_x <= 0.01f) && (llega_y >= 1.0f || medio_y <= 0.01f) && mitad_x >= 0.95f && mitad_y >= 0.95f &&
        (llega_x < 1.0f - 1e-3f || llega_y < 1.0f - 1e-3f))
      return Fondo::Capa;
    return Fondo::Ninguno;
  }
  if (ancho < kTexelsFoto || alto < kTexelsFoto || medio_x > 0.01f || medio_y > 0.01f)
    return Fondo::Ninguno;
  bool opaca = true;
  for (int i = 0; i < 4; ++i)
    opaca = opaca && (v[i].argb >> 24) >= 0xF0;
  if (opaca && mitad_x >= 0.99f && mitad_x < 1.20f && mitad_y >= 0.95f && mitad_y < 1.20f)
    return Fondo::Foto;
  if (mezcla && un_color && entre(mitad_x, 0.90f, 0.99f) && entre(mitad_y, 0.90f, 0.99f))
    return Fondo::Vineta;
  return Fondo::Ninguno;
}

// The texels a Vineta has clear: the middle, and halfway from it to each edge.
constexpr uint32_t kMuestras = 5;
inline void MuestraCentro(uint32_t i, uint32_t ancho, uint32_t alto, uint32_t &x, uint32_t &y) {
  const uint32_t xs[kMuestras] = {ancho / 2, ancho / 4, ancho * 3 / 4, ancho / 2, ancho / 2};
  const uint32_t ys[kMuestras] = {alto / 2, alto / 2, alto / 2, alto / 4, alto * 3 / 4};
  x = xs[i % kMuestras];
  y = ys[i % kMuestras];
}

// The byte offset of a texel of a 32-bit texture: Xenos tiling, or rows of 'paso' texels.
inline uint32_t Texel32(uint32_t x, uint32_t y, uint32_t paso, bool mosaico) {
  if (!mosaico)
    return (y * paso + x) * 4u;
  const uint32_t fuera = (((y >> 5) * (paso >> 5)) + (x >> 5)) << 6;
  const uint32_t dentro = (((y >> 1) & 7u) << 3) | (x & 7u);
  const uint32_t oi = (fuera | dentro) << 2;
  const uint32_t banco = (y >> 4) & 1u;
  const uint32_t tubo = ((x >> 3) & 3u) ^ (((y >> 3) & 1u) << 1);
  return ((y & 1u) << 4) | (tubo << 6) | (banco << 11) | (oi & 0xFu) | (((oi >> 4) & 1u) << 5) | (((oi >> 5) & 7u) << 8) |
         ((oi >> 8) << 12);
}

// Where a corner goes. Never inwards: an axis past the edge stays as it is.
inline float Estirado(float valor, float bajo, float alto) {
  const bool es_alto = std::fabs(valor - alto) <= std::fabs(valor - bajo);
  return es_alto ? std::max(alto, kBorde) : std::min(bajo, -kBorde);
}

// The rows of a target 'alto' pixels tall that a Foto leaves above [0, arriba) and below [abajo, alto) it.
inline void FilasFuera(const Caja &b, uint32_t alto, int32_t &arriba, int32_t &abajo) {
  const auto fila = [alto](float y) { return (1.0f - y) * 0.5f * float(alto); };
  arriba = std::clamp(int32_t(std::ceil(fila(b.y1) - 0.5f)), 0, int32_t(alto));
  abajo = std::clamp(int32_t(std::ceil(fila(b.y0) - 0.5f)), 0, int32_t(alto));
}

}  // namespace deko3d_nfsmw::bordes

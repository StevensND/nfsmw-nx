// nfsmw - a QR code of one size only (to link the MEGA music): version 5 (37 x 37), correction M, byte mode: up to 84
// characters. Written from ISO/IEC 18004. No dependencies: it is tested on the PC (tools/tests/qr.cpp).
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace nfsmw::qr {

constexpr int kLado = 37;
constexpr int kMaximo = 84;
using Codigo = std::array<std::array<bool, kLado>, kLado>;  // [fila][columna], true = negro

namespace detalle {

constexpr int kDatos = 86, kBloques = 2, kDatosBloque = 43, kCorreccion = 24;

inline uint8_t Por(uint8_t a, uint8_t b) {  // GF(256), polinomio 0x11D
  int r = 0;
  for (int i = 7; i >= 0; --i) {
    r = (r << 1) ^ ((r >> 7) * 0x11D);
    r ^= ((b >> i) & 1) * a;
  }
  return uint8_t(r);
}

inline std::array<uint8_t, kCorreccion> Correccion(const uint8_t* datos, int n) {
  std::array<uint8_t, kCorreccion> g{}, r{};
  g[kCorreccion - 1] = 1;  // the generator: product of (x - 2^i)
  uint8_t raiz = 1;
  for (int i = 0; i < kCorreccion; ++i) {
    for (int j = 0; j < kCorreccion; ++j) {
      g[j] = Por(g[j], raiz);
      if (j + 1 < kCorreccion) g[j] ^= g[j + 1];
    }
    raiz = Por(raiz, 2);
  }
  for (int k = 0; k < n; ++k) {
    const uint8_t f = uint8_t(datos[k] ^ r[0]);
    for (int j = 0; j + 1 < kCorreccion; ++j) r[j] = r[j + 1];
    r[kCorreccion - 1] = 0;
    for (int j = 0; j < kCorreccion; ++j) r[j] ^= Por(g[j], f);
  }
  return r;
}

inline bool Mascara(int m, int f, int c) {
  switch (m) {
    case 0: return (f + c) % 2 == 0;
    case 1: return f % 2 == 0;
    case 2: return c % 3 == 0;
    case 3: return (f + c) % 3 == 0;
    case 4: return (f / 2 + c / 3) % 2 == 0;
    case 5: return f * c % 2 + f * c % 3 == 0;
    case 6: return (f * c % 2 + f * c % 3) % 2 == 0;
    default: return ((f + c) % 2 + f * c % 3) % 2 == 0;
  }
}

inline void Formato(Codigo& q, int mascara) {
  int r = mascara;  // correccion M = 00
  for (int i = 0; i < 10; ++i) r = (r << 1) ^ ((r >> 9) * 0x537);
  const int bits = (mascara << 10 | r) ^ 0x5412;
  auto bit = [&](int i) { return ((bits >> i) & 1) != 0; };
  for (int i = 0; i <= 5; ++i) q[i][8] = bit(i);
  q[7][8] = bit(6);
  q[8][8] = bit(7);
  q[8][7] = bit(8);
  for (int i = 9; i < 15; ++i) q[8][14 - i] = bit(i);
  for (int i = 0; i < 8; ++i) q[8][kLado - 1 - i] = bit(i);
  for (int i = 8; i < 15; ++i) q[kLado - 15 + i][8] = bit(i);
  q[kLado - 8][8] = true;
}

inline int Castigo(const Codigo& q) {  // runs of 5 or more, 2 x 2 blocks and the share of black
  int total = 0, negros = 0;
  for (int giro = 0; giro < 2; ++giro)
    for (int a = 0; a < kLado; ++a)
      for (int b = 0, tira = 0; b < kLado; ++b) {
        auto v = [&](int x) { return giro ? q[x][a] : q[a][x]; };
        tira = b && v(b) == v(b - 1) ? tira + 1 : 1;
        if (tira == 5) total += 3;
        else if (tira > 5) ++total;
      }
  for (int f = 0; f < kLado; ++f)
    for (int c = 0; c < kLado; ++c) {
      negros += q[f][c];
      if (f && c && q[f][c] == q[f - 1][c] && q[f][c] == q[f][c - 1] && q[f][c] == q[f - 1][c - 1]) total += 3;
    }
  return total + std::abs(negros * 20 - kLado * kLado * 10) / (kLado * kLado) * 10;
}

}  // namespace detalle

inline bool Hacer(const std::string& texto, Codigo& mejor) {
  using namespace detalle;
  if (texto.empty() || texto.size() > size_t(kMaximo)) return false;
  // The data: byte mode (0100), the count in 8 bits, the text, the end and the padding.
  std::vector<uint8_t> d;
  uint32_t resto = 0x4;
  auto medio = [&](uint8_t b) {  // everything is shifted by half a byte
    d.push_back(uint8_t(resto << 4 | b >> 4));
    resto = b & 15;
  };
  medio(uint8_t(texto.size()));
  for (const char ch : texto) medio(uint8_t(ch));
  d.push_back(uint8_t(resto << 4));
  for (uint8_t r = 0xEC; d.size() < size_t(kDatos); r ^= 0xEC ^ 0x11) d.push_back(r);
  std::vector<uint8_t> todo;
  for (int i = 0; i < kDatosBloque; ++i)
    for (int b = 0; b < kBloques; ++b) todo.push_back(d[size_t(b * kDatosBloque + i)]);
  std::array<std::array<uint8_t, kCorreccion>, kBloques> e;
  for (int b = 0; b < kBloques; ++b) e[size_t(b)] = Correccion(d.data() + b * kDatosBloque, kDatosBloque);
  for (int i = 0; i < kCorreccion; ++i)
    for (int b = 0; b < kBloques; ++b) todo.push_back(e[size_t(b)][size_t(i)]);

  Codigo q{}, fijo{};
  auto pon = [&](int f, int c, bool v) {
    if (f < 0 || c < 0 || f >= kLado || c >= kLado) return;
    q[size_t(f)][size_t(c)] = v;
    fijo[size_t(f)][size_t(c)] = true;
  };
  for (int i = 0; i < kLado; ++i) {
    pon(6, i, i % 2 == 0);
    pon(i, 6, i % 2 == 0);
  }
  for (const auto& [f0, c0] : {std::array<int, 2>{3, 3}, {3, kLado - 4}, {kLado - 4, 3}})
    for (int f = -4; f <= 4; ++f)
      for (int c = -4; c <= 4; ++c) {
        const int l = std::max(std::abs(f), std::abs(c));
        pon(f0 + f, c0 + c, l != 2 && l != 4);
      }
  for (int f = -2; f <= 2; ++f)
    for (int c = -2; c <= 2; ++c) pon(30 + f, 30 + c, std::max(std::abs(f), std::abs(c)) != 1);
  for (int i = 0; i < 9; ++i) fijo[8][size_t(i)] = fijo[size_t(i)][8] = true;
  for (int i = 0; i < 8; ++i) fijo[8][size_t(kLado - 1 - i)] = fijo[size_t(kLado - 1 - i)][8] = true;

  size_t n = 0;
  for (int derecha = kLado - 1; derecha >= 1; derecha -= 2) {
    if (derecha == 6) derecha = 5;
    for (int v = 0; v < kLado; ++v)
      for (int j = 0; j < 2; ++j) {
        const size_t c = size_t(derecha - j), f = size_t(((derecha + 1) & 2) == 0 ? kLado - 1 - v : v);
        if (fijo[f][c]) continue;
        if (n < todo.size() * 8) q[f][c] = (todo[n >> 3] >> (7 - (n & 7))) & 1;
        ++n;
      }
  }
  int menor = -1;
  for (int m = 0; m < 8; ++m) {
    Codigo x = q;
    for (int f = 0; f < kLado; ++f)
      for (int c = 0; c < kLado; ++c)
        if (!fijo[size_t(f)][size_t(c)]) x[size_t(f)][size_t(c)] ^= Mascara(m, f, c);
    Formato(x, m);
    const int p = Castigo(x);
    if (menor < 0 || p < menor) {
      menor = p;
      mejor = x;
    }
  }
  return true;
}

}  // namespace nfsmw::qr

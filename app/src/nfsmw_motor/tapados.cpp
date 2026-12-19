// nfsmw-nx (2026-12-08, nfsmw_tapados): see tapados.h and docs/diseno-recorte-tapados.md.
#include "tapados.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

#include <rex/cvar.h>

#include "renut_engine/gpu/guest/guest_memory.h"
#include "renut_engine/gpu/log.h"

// 0 by default. Mode 2 saves 9-20 % of the scene's draws in the heaviest places, but the previous frame's depth hid
// objects that are seen: the car's licence plate and badge at the start of cutscenes (after a camera cut) and distant
// buildings and landscape that popped in. Being 1:1 with the Xbox 360 comes before the draws it saved. Mode 1 only
// counts, and still costs the depth reduction on the GPU.
REXCVAR_DEFINE_INT32(nfsmw_tapados, 0, "NFSMW",
                     "Objetos del escenario tapados por otros (docs/diseno-recorte-tapados.md): 0 apagado, 1 solo "
                     "contar (la imagen es la misma; linea [tapados] cada 10 s), 2 no dibujarlos")
    .range(0, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace renut::gpu::tapados {

namespace {

constexpr uint32_t kMaxCeldasX = 256, kMaxCeldasY = 160;
// A box covering more cells than this is not tested (rarely hidden whole, and its test would cost).
// (600 left 20-25 % of the visible objects untested in nfsmw_251-252; the test stops at the first cell that shows it.)
// (2026-12-12: 4000 still left ~8,000 objects every 10 s untested at Heritage's gas station, nfsmw_366, where the game
// thread is the wall: a visible one stops at its first showing cell, a hidden one costs its cells but saves its whole
// draw. 16000 is past the screen's 160x92 cells at 1280x736.)
constexpr uint32_t kMaxCeldasCaja = 16000;
// Margins against an object uncovered a frame late: the box grows by this share of its size on each side, and its
// cell rectangle by one cell on each side.
constexpr float kMargenCaja = 0.10f;
// Depth difference an object must be behind a cell's farthest point by.
constexpr float kMargenProfundidad = 2e-5f;
// Objects nearer the camera than this (view depth, the game's units: metres) are not tested.
// (2026-12-08: 30 m left most objects out, nfsmw_253: 4-9 % cut against 15-25 %. What moves with the camera is now
// kept by the second test with the current matrix, see Tapado.)
constexpr float kDistanciaMinima = 1.0f;

struct Profundidad {
  uint32_t cx = 0, cy = 0;
  float vp[16] = {};
  std::vector<float> celdas;  // largest, smallest
};
// Per view, three buffers: the render thread writes the one after the published one; the game thread reads the
// published one for microseconds, far less than the frame between two publications.
struct PorVista {
  Profundidad buf[3];
  std::atomic<int> publicado{-1};
  int siguiente = 0;  // render thread
  std::atomic<uint32_t> platinfo{0};
  std::atomic<uint64_t> probados{0}, tapados{0};
};
PorVista g_vistas[kVistas];

// The other views (not the scene) the game has asked about since the last resolve that clears a depth (bit = view
// index): exactly one names the view that resolve belongs to.
std::atomic<uint32_t> g_otras_consultadas{0};

std::atomic<int> g_convencion{-1};  // matrix layout found by the guard: 0 rows (p * M), 1 columns (M * p)
std::atomic<int> g_votos_directa{0};  // depth grows with distance (> 0) or shrinks (< 0)

std::atomic<uint64_t> g_sin_profundidad{0}, g_cerca{0}, g_grandes{0}, g_sin_convencion{0};
std::atomic<uint64_t> g_vp_leidas{0}, g_vp_mal{0}, g_publicaciones{0}, g_salvados{0}, g_ambiguas{0}, g_saltos{0};
std::atomic<int64_t> g_siguiente_informe{0};
std::atomic<float> g_giro_coseno{1.0f}, g_giro_metros{0.0f};  // CamaraSalta: the largest change that still culled

inline float FlotanteBE(const uint8_t *p) {
  uint32_t bits;
  std::memcpy(&bits, p, 4);
  bits = __builtin_bswap32(bits);
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}

inline void Sumar(std::atomic<uint64_t> &a, uint64_t n = 1) { a.fetch_add(n, std::memory_order_relaxed); }

// Element (row i, column j) of the matrix as p * M (convencion 0) or M * p (1, the transpose).
inline float M(const float *vp, int conv, int i, int j) { return conv == 0 ? vp[i * 4 + j] : vp[j * 4 + i]; }

// Whether the six planes taken from the matrix (inward, w + x >= 0 and so on) are the six the game keeps, in any
// order, up to a positive scale.
bool PlanosCoinciden(const float *vp, int conv, const float planos[6][4]) {
  float sacados[6][4];
  for (int k = 0; k < 4; ++k) {
    const float c0 = M(vp, conv, k, 0), c1 = M(vp, conv, k, 1), c2 = M(vp, conv, k, 2), c3 = M(vp, conv, k, 3);
    sacados[0][k] = c3 + c0;
    sacados[1][k] = c3 - c0;
    sacados[2][k] = c3 + c1;
    sacados[3][k] = c3 - c1;
    sacados[4][k] = c2;
    sacados[5][k] = c3 - c2;
  }
  float normal[6][4];
  for (int p = 0; p < 6; ++p) {
    const float l = std::sqrt(sacados[p][0] * sacados[p][0] + sacados[p][1] * sacados[p][1] + sacados[p][2] * sacados[p][2]);
    if (!(l > 0.0f))
      return false;
    for (int k = 0; k < 4; ++k)
      normal[p][k] = sacados[p][k] / l;
  }
  for (int q = 0; q < 6; ++q) {
    const float l = std::sqrt(planos[q][0] * planos[q][0] + planos[q][1] * planos[q][1] + planos[q][2] * planos[q][2]);
    if (!(l > 0.0f))
      return false;
    bool hallado = false;
    for (int p = 0; p < 6 && !hallado; ++p) {
      const float coseno =
          (normal[p][0] * planos[q][0] + normal[p][1] * planos[q][1] + normal[p][2] * planos[q][2]) / l;
      const float d = planos[q][3] / l;
      hallado = coseno > 0.9999f && std::fabs(normal[p][3] - d) <= 0.01f * std::max(1.0f, std::fabs(d));
    }
    if (!hallado)
      return false;
  }
  return true;
}

inline bool Valida(int v) { return v >= 0 && v < int(kVistas); }

}  // namespace

int Modo() {
  static const int modo = REXCVAR_GET(nfsmw_tapados);
  return modo;
}

void Vista(int v, uint32_t platinfo_va) {
  if (!Valida(v))
    return;
  g_vistas[v].platinfo.store(platinfo_va, std::memory_order_relaxed);
  if (v > 0)
    g_otras_consultadas.fetch_or(1u << v, std::memory_order_relaxed);
}

int VistaDelBorrado() {
  const uint32_t mascara = g_otras_consultadas.exchange(0, std::memory_order_relaxed);
  if (!mascara)
    return -1;
  if (mascara & (mascara - 1)) {  // several: the game culled them together, which one this is cannot be told
    Sumar(g_ambiguas);
    return -1;
  }
  return __builtin_ctz(mascara);
}

bool LeerVP(int v, float vp[16]) {
  if (!Modo() || !Valida(v))
    return false;
  const uint32_t platinfo = g_vistas[v].platinfo.load(std::memory_order_relaxed);
  const auto *p = platinfo ? GuestPtr<const uint8_t>(platinfo) : nullptr;
  if (!p)
    return false;
  for (int i = 0; i < 16; ++i)
    vp[i] = FlotanteBE(p + 128 + 4 * i);
  float planos[6][4];
  for (int q = 0; q < 6; ++q)
    for (int k = 0; k < 4; ++k)
      planos[q][k] = FlotanteBE(p + 192 + 16 * q + 4 * k);
  Sumar(g_vp_leidas);
  int conv = g_convencion.load(std::memory_order_relaxed);
  if (conv < 0 || !PlanosCoinciden(vp, conv, planos)) {
    conv = PlanosCoinciden(vp, 0, planos) ? 0 : PlanosCoinciden(vp, 1, planos) ? 1 : -1;
    if (conv < 0) {
      Sumar(g_vp_mal);
      return false;
    }
    g_convencion.store(conv, std::memory_order_relaxed);
  }
  return true;
}

void Publicar(int v, uint32_t cells_x, uint32_t cells_y, const float *cells, const float vp[16]) {
  if (!Valida(v) || !cells_x || !cells_y || cells_x > kMaxCeldasX || cells_y > kMaxCeldasY)
    return;
  PorVista &pv = g_vistas[v];
  Profundidad &b = pv.buf[pv.siguiente];
  b.cx = cells_x;
  b.cy = cells_y;
  std::memcpy(b.vp, vp, sizeof(b.vp));
  b.celdas.assign(cells, cells + size_t(cells_x) * cells_y * 2);
  pv.publicado.store(pv.siguiente, std::memory_order_release);
  pv.siguiente = (pv.siguiente + 1) % 3;
  Sumar(g_publicaciones);
}

namespace {

// Whether the box [lo, hi] (margins already added), projected with 'vp', is behind every cell of 'b' it covers.
// 'votar': the depth convention takes a vote from this projection (the one with the depth's own matrix).
bool Detras(const Profundidad &b, const float *vp, int conv, const float lo[3], const float hi[3], bool votar) {
  float x_min = 1e30f, x_max = -1e30f, y_min = 1e30f, y_max = -1e30f;
  float w_min = 1e30f, w_max = -1e30f, z_en_wmin = 0.0f, z_en_wmax = 0.0f, z_min = 1e30f, z_max = -1e30f;
  for (int k = 0; k < 8; ++k) {
    const float p[3] = {(k & 1) ? hi[0] : lo[0], (k & 2) ? hi[1] : lo[1], (k & 4) ? hi[2] : lo[2]};
    float clip[4];
    for (int j = 0; j < 4; ++j)
      clip[j] = p[0] * M(vp, conv, 0, j) + p[1] * M(vp, conv, 1, j) + p[2] * M(vp, conv, 2, j) + M(vp, conv, 3, j);
    if (!(clip[3] > kDistanciaMinima) || !(clip[2] >= 0.0f) || !(clip[2] <= clip[3])) {  // near, or out of range
      Sumar(g_cerca);
      return false;
    }
    const float x = clip[0] / clip[3], y = clip[1] / clip[3], z = clip[2] / clip[3];
    x_min = std::min(x_min, x);
    x_max = std::max(x_max, x);
    y_min = std::min(y_min, y);
    y_max = std::max(y_max, y);
    z_min = std::min(z_min, z);
    z_max = std::max(z_max, z);
    if (clip[3] < w_min) {
      w_min = clip[3];
      z_en_wmin = z;
    }
    if (clip[3] > w_max) {
      w_max = clip[3];
      z_en_wmax = z;
    }
  }
  int votos = g_votos_directa.load(std::memory_order_relaxed);
  if (votar && w_max - w_min > 1e-2f * w_max && votos > -100000 && votos < 100000)
    votos = g_votos_directa.fetch_add(z_en_wmax > z_en_wmin ? 1 : -1, std::memory_order_relaxed);
  if (votos > -1000 && votos < 1000) {  // the convention is not clear yet
    Sumar(g_sin_convencion);
    return false;
  }
  const bool directa = votos > 0;
  const float z_cercana = directa ? z_min : z_max;
  const int u0 = std::max(0, int(std::floor((x_min * 0.5f + 0.5f) * float(b.cx))) - 1);
  const int u1 = std::min(int(b.cx) - 1, int(std::floor((x_max * 0.5f + 0.5f) * float(b.cx))) + 1);
  const int v0 = std::max(0, int(std::floor((0.5f - y_max * 0.5f) * float(b.cy))) - 1);
  const int v1 = std::min(int(b.cy) - 1, int(std::floor((0.5f - y_min * 0.5f) * float(b.cy))) + 1);
  if (u1 < u0 || v1 < v0)
    return false;
  if (uint32_t(u1 - u0 + 1) * uint32_t(v1 - v0 + 1) > kMaxCeldasCaja) {
    Sumar(g_grandes);
    return false;
  }
  for (int v = v0; v <= v1; ++v) {
    const float *fila = b.celdas.data() + size_t(v) * b.cx * 2;
    for (int u = u0; u <= u1; ++u) {
      const float lejana = directa ? fila[2 * u] : fila[2 * u + 1];
      if (directa ? !(z_cercana > lejana + kMargenProfundidad) : !(z_cercana < lejana - kMargenProfundidad))
        return false;
    }
  }
  return true;
}

// The four side planes and the near one of the matrix, normalized (unit normal, distance in the game's units).
void PlanosNormalizados(const float *vp, int conv, float out[5][4]) {
  for (int k = 0; k < 4; ++k) {
    const float c0 = M(vp, conv, k, 0), c1 = M(vp, conv, k, 1), c2 = M(vp, conv, k, 2), c3 = M(vp, conv, k, 3);
    out[0][k] = c3 + c0;
    out[1][k] = c3 - c0;
    out[2][k] = c3 + c1;
    out[3][k] = c3 - c1;
    out[4][k] = c2;
  }
  for (int p = 0; p < 5; ++p) {
    const float l = std::sqrt(out[p][0] * out[p][0] + out[p][1] * out[p][1] + out[p][2] * out[p][2]);
    const float inv = l > 0.0f ? 1.0f / l : 0.0f;
    for (int k = 0; k < 4; ++k)
      out[p][k] *= inv;
  }
}

// The point where three of the side planes (left, right, bottom) meet: the camera. false if they are near parallel.
bool PosicionCamara(const float pl[5][4], float out[3]) {
  const float *p0 = pl[0], *p1 = pl[1], *p2 = pl[2];
  // n_i . x = -d_i, by Cramer's rule.
  const float c12[3] = {p1[1] * p2[2] - p1[2] * p2[1], p1[2] * p2[0] - p1[0] * p2[2], p1[0] * p2[1] - p1[1] * p2[0]};
  const float det = p0[0] * c12[0] + p0[1] * c12[1] + p0[2] * c12[2];
  if (!(std::fabs(det) > 1e-6f))
    return false;
  const float c20[3] = {p2[1] * p0[2] - p2[2] * p0[1], p2[2] * p0[0] - p2[0] * p0[2], p2[0] * p0[1] - p2[1] * p0[0]};
  const float c01[3] = {p0[1] * p1[2] - p0[2] * p1[1], p0[2] * p1[0] - p0[0] * p1[2], p0[0] * p1[1] - p0[1] * p1[0]};
  for (int k = 0; k < 3; ++k)
    out[k] = -(p0[3] * c12[k] + p1[3] * c20[k] + p2[3] * c01[k]) / det;
  return true;
}

// nfsmw-nx (2026-12-11): whether the camera jumped between the published depth's frame and now (a cut in a NIS, a
// camera change, a restart). Then the depth belongs to another viewpoint and neither test means anything: the user saw
// the plate, the exhaust and the badge of the player's car missing for a moment after a cut of the race's intro (with
// the old camera the body hid them). Turned more than 30 degrees or moved more than 25 m. (First ~10 degrees and 8 m:
// the depth is published a few frames late and in a race that fired at nearly every frame, nfsmw_364: the scene's cut
// share fell from 6-26 % to 0.1-2 % and Heritage's 40 worst seconds from 27.9 to 26.0 FPS. A cut turns 90 degrees or
// jumps tens of metres; a chase camera at 300 km/h moves ~3 m and turns a few degrees a frame.)
// Cached: the game tests hundreds of objects against the same two matrices.
bool CamaraSalta(const float *vp_profundidad, const float *vp_actual, int conv) {
  thread_local float cache_a[16], cache_b[16];
  thread_local int cache_conv = -1;
  thread_local bool cache_salta = false;
  if (cache_conv == conv && !std::memcmp(cache_a, vp_profundidad, sizeof(cache_a)) &&
      !std::memcmp(cache_b, vp_actual, sizeof(cache_b)))
    return cache_salta;
  float a[5][4], b[5][4];
  PlanosNormalizados(vp_profundidad, conv, a);
  PlanosNormalizados(vp_actual, conv, b);
  float peor_coseno = 1.0f;
  for (int p = 0; p < 5; ++p)
    peor_coseno = std::min(peor_coseno, a[p][0] * b[p][0] + a[p][1] * b[p][1] + a[p][2] * b[p][2]);
  // The camera's position (where the side planes meet) compared, not the planes' distances: those are from the world's
  // origin, and with the camera ~1 km away half a degree changed them by ~9 m (nfsmw_365: 25 m at every frame).
  float pa[3], pb[3];
  float peor_metros = 0.0f;  // (no point where the planes meet, an orthographic view: the angle alone decides)
  if (PosicionCamara(a, pa) && PosicionCamara(b, pb))
    peor_metros = std::sqrt((pa[0] - pb[0]) * (pa[0] - pb[0]) + (pa[1] - pb[1]) * (pa[1] - pb[1]) +
                            (pa[2] - pb[2]) * (pa[2] - pb[2]));
  const bool salta = !(peor_coseno > 0.866f) || !(peor_metros <= 25.0f);
  if (!salta) {  // the largest change that still culled, for the [tapados] line (races between threads: a report only)
    if (peor_coseno < g_giro_coseno.load(std::memory_order_relaxed))
      g_giro_coseno.store(peor_coseno, std::memory_order_relaxed);
    if (peor_metros > g_giro_metros.load(std::memory_order_relaxed))
      g_giro_metros.store(peor_metros, std::memory_order_relaxed);
  }
  std::memcpy(cache_a, vp_profundidad, sizeof(cache_a));
  std::memcpy(cache_b, vp_actual, sizeof(cache_b));
  cache_conv = conv;
  cache_salta = salta;
  return salta;
}

}  // namespace

// Hidden only if behind the view's published depth with BOTH matrices: the one of the depth's frame (right for what
// stands still in the world) and the view's current one (right for what moves with the camera: the player's car, whose
// plate the first test alone cut in nfsmw_252, flickering black). An object uncovered on a fast turn shows with the
// first; one riding with the camera shows with the second.
bool Tapado(int v, const float lo_in[3], const float hi_in[3]) {
  if (!Valida(v))
    return false;
  PorVista &pv = g_vistas[v];
  Sumar(pv.probados);
  const int indice = pv.publicado.load(std::memory_order_acquire);
  const int conv = g_convencion.load(std::memory_order_relaxed);
  if (indice < 0) {
    Sumar(g_sin_profundidad);
    return false;
  }
  if (conv < 0) {
    Sumar(g_sin_convencion);
    return false;
  }
  const Profundidad &b = pv.buf[indice];
  float lo[3], hi[3];
  for (int j = 0; j < 3; ++j) {
    const float m = (hi_in[j] - lo_in[j]) * kMargenCaja;
    lo[j] = lo_in[j] - m;
    hi[j] = hi_in[j] + m;
  }
  if (!Detras(b, b.vp, conv, lo, hi, true))
    return false;
  const uint32_t platinfo = pv.platinfo.load(std::memory_order_relaxed);
  const auto *p = platinfo ? GuestPtr<const uint8_t>(platinfo) : nullptr;
  if (!p)
    return false;
  float actual[16];
  for (int i = 0; i < 16; ++i)
    actual[i] = FlotanteBE(p + 128 + 4 * i);
  if (CamaraSalta(b.vp, actual, conv)) {
    Sumar(g_saltos);
    return false;
  }
  if (!Detras(b, actual, conv, lo, hi, false)) {
    Sumar(g_salvados);
    return false;
  }
  Sumar(pv.tapados);
  return true;
}

void Informe() {
  if (!Modo())
    return;
  const int64_t ahora = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
  int64_t siguiente = g_siguiente_informe.load(std::memory_order_relaxed);
  if (ahora < siguiente || !g_siguiente_informe.compare_exchange_strong(siguiente, ahora + 10000))
    return;
  uint64_t probados[kVistas], tapados[kVistas];
  for (uint32_t v = 0; v < kVistas; ++v) {
    probados[v] = g_vistas[v].probados.exchange(0);
    tapados[v] = g_vistas[v].tapados.exchange(0);
  }
  const auto pct = [&](uint32_t v) { return probados[v] ? 100.0 * double(tapados[v]) / double(probados[v]) : 0.0; };
  uint64_t cubo_p = 0, cubo_t = 0;
  for (uint32_t v = 2; v < kVistas; ++v) {
    cubo_p += probados[v];
    cubo_t += tapados[v];
  }
  RGPU_INFO("[tapados] ultimos 10 s {}: escena {} de {} ({:.1f} %), reflejo de la carretera {} de {} ({:.1f} %), cubo "
            "{} de {} ({:.1f} %); sin profundidad {}, sin convencion {}, tocando el plano cercano {}, demasiado "
            "grandes {}; matriz leida {} veces ({} sin coincidir con los planos, disposicion {}), profundidad "
            "publicada {} veces, borrados de vista dudosa {}; votos de profundidad directa {}; salvados por la matriz "
            "actual (se mueven con la camara) {}; sin probar por salto de camara {} (mayor cambio sin salto: {:.1f} "
            "grados, {:.1f} m)",
            Modo() == 2 ? "(no dibujados)" : "(solo contados)", tapados[0], probados[0], pct(0), tapados[1],
            probados[1], pct(1), cubo_t, cubo_p, cubo_p ? 100.0 * double(cubo_t) / double(cubo_p) : 0.0,
            g_sin_profundidad.exchange(0), g_sin_convencion.exchange(0), g_cerca.exchange(0), g_grandes.exchange(0),
            g_vp_leidas.exchange(0), g_vp_mal.exchange(0), g_convencion.load(), g_publicaciones.exchange(0),
            g_ambiguas.exchange(0), g_votos_directa.load(), g_salvados.exchange(0), g_saltos.exchange(0),
            std::acos(std::clamp(g_giro_coseno.exchange(1.0f), -1.0f, 1.0f)) * 57.29578f, g_giro_metros.exchange(0.0f));
}

}  // namespace renut::gpu::tapados

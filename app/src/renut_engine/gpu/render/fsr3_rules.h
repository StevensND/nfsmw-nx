// Ports 1340-1343 (FSR 3.1, 2026-12-27): the rules of the temporal upscaler that need no renderer: the jitter, which matrix
// is a scene's view-projection, the camera's motion between two frames out of the draws' own matrices, a game's description
// (renut_fsr3_scene). Pure: tools/tests/fsr3_rules_test.cpp. render/fsr3_scene.cpp keeps the frames, render/fsr3.cpp draws.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace renut::gpu::fsr3 {

// AMD's jitter: Halton (2, 3) less one half, 8 phases times the square of the scale, in the scene's pixels.
inline float Halton(uint32_t index, uint32_t base) {
  float f = 1.0f, r = 0.0f;
  for (; index > 0; index /= base) {
    f /= float(base);
    r += f * float(index % base);
  }
  return r;
}
inline uint32_t JitterPhases(uint32_t render_width, uint32_t output_width) {
  if (!render_width || !output_width)
    return 1;
  const double r = double(output_width) / double(render_width);
  return uint32_t(std::clamp(8.0 * r * r, 1.0, 128.0));
}
inline std::array<float, 2> Jitter(uint32_t index, uint32_t phases) {
  const uint32_t i = index % std::max(phases, 1u) + 1;
  return {Halton(i, 2) - 0.5f, Halton(i, 3) - 0.5f};
}

// The sharpening's share of AMD's. Where the picture moves the original's strong sharpening makes up for the blur of its bilinear
// history, which ours (Catmull-Rom) has not: less of it. Where it stands neither history blurs, and it is the picture's sharpness
// itself. By the offline harness, at every enlargement from 1 to 2: as much of the truth's detail as the original's picture has.
// The shader (fsr3_sharpen_ps) takes the first and goes to the second by how much a pixel moves.
constexpr float kMovingShare = 0.70f, kStillShare = 0.92f;

// The number of a frame in pass 1's buffer (fsr3_prepare_ps): a key is the number << 15 | the depth's 15 bits, the least one stays.
// It counts down, so a key of an earlier frame, of whatever size of picture, never hides one of this frame, and the buffer is
// cleared (every key all ones) only when it is new and when the numbers are used up: half an hour at 60 frames.
struct MovedFrame {
  static constexpr uint32_t kTop = 0x1FFFE;  // (0x1FFFF: cleared)
  uint32_t number = 0;
  // The next frame; true: the buffer has to be cleared before it.
  bool Next() {
    const bool clear = !number;
    number = clear ? kTop : number - 1;
    return clear;
  }
};

// Port 1990: the lumas' logarithms are a pair like the lumas, written by half 'w' only in the frames that want them (an A/B half
// or the menu may turn them off and on again).
struct ToneHalves {
  bool written[2] = {};
  // A frame that writes half w, with its logarithms when 'on': whether its change pass may compare them. The frame before must have
  // written its own, or nothing of that frame is taken ('fresh').
  bool Frame(uint32_t w, bool on, bool fresh) {
    written[w & 1] = on;
    return on && (fresh || written[~w & 1]);
  }
};

// ---- matrices: clip = m * (position, 1), m[row][column]

using Mat4 = std::array<std::array<double, 4>, 4>;

inline Mat4 Mul(const Mat4 &a, const Mat4 &b) {
  Mat4 r{};
  for (int i = 0; i < 4; ++i)
    for (int k = 0; k < 4; ++k)
      for (int j = 0; j < 4; ++j)
        r[i][j] += a[i][k] * b[k][j];
  return r;
}

inline bool Finite(const Mat4 &m) {
  for (const auto &row : m)
    for (double v : row)
      if (!std::isfinite(v))
        return false;
  return true;
}

// Gauss-Jordan with row pivots; false: singular.
inline bool Inverse(const Mat4 &m, Mat4 &out) {
  double a[4][8] = {};
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j)
      a[i][j] = m[i][j];
    a[i][4 + i] = 1.0;
  }
  for (int c = 0; c < 4; ++c) {
    int p = c;
    for (int i = c + 1; i < 4; ++i)
      if (std::fabs(a[i][c]) > std::fabs(a[p][c]))
        p = i;
    if (!(std::fabs(a[p][c]) > 1e-30))
      return false;
    if (p != c)
      for (int j = 0; j < 8; ++j)
        std::swap(a[p][j], a[c][j]);
    const double d = 1.0 / a[c][c];
    for (int j = 0; j < 8; ++j)
      a[c][j] *= d;
    for (int i = 0; i < 4; ++i) {
      if (i == c || a[i][c] == 0.0)
        continue;
      const double f = a[i][c];
      for (int j = 0; j < 8; ++j)
        a[i][j] -= f * a[c][j];
    }
  }
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j)
      out[i][j] = a[i][4 + j];
  return Finite(out);
}

// How a shader holds its matrix in four registers: kRows, register i is clip component i's row (dp4), or kColumns, register
// i is the i-th position component's column (clip = x * c0 + y * c1 + z * c2 + c3).
enum class Form : uint8_t { kRows, kColumns };

inline Mat4 FromRegisters(const float r[16], Form form) {
  Mat4 m;
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j)
      m[i][j] = form == Form::kRows ? r[i * 4 + j] : r[j * 4 + i];
  return m;
}

// Whether the matrix is a perspective view-projection (with any world matrix before it): w grows along a direction, and z is
// w's own row but for a constant: z = a w + b. No other matrix a game hands a vertex shader has that form: an affine one has
// no direction in w, a shadow map's or the HUD's orthographic one neither. 'a' and 'b' are the projection's (depth = a + b / w).
struct Perspective {
  bool ok = false;
  double a = 0.0, b = 0.0;
};
inline Perspective PerspectiveOf(const Mat4 &m) {
  Perspective p;
  if (!Finite(m))
    return p;
  const auto &z = m[2], &w = m[3];
  const double ww = w[0] * w[0] + w[1] * w[1] + w[2] * w[2], zz = z[0] * z[0] + z[1] * z[1] + z[2] * z[2];
  if (!(ww > 1e-12))
    return p;
  const double a = (z[0] * w[0] + z[1] * w[1] + z[2] * w[2]) / ww;
  double rest = 0.0;
  for (int i = 0; i < 3; ++i)
    rest += (z[i] - a * w[i]) * (z[i] - a * w[i]);
  if (rest > 1e-10 * ww + 1e-8 * zz)  // (32-bit constants: the rows agree to about 1e-6 of their length)
    return p;
  // x and y must be rows of their own (not w's again, not zero), or it is no picture
  const auto area = [&](const std::array<double, 4> &r) {
    const double rr = r[0] * r[0] + r[1] * r[1] + r[2] * r[2], d = r[0] * w[0] + r[1] * w[1] + r[2] * w[2];
    return rr > 1e-12 * ww && rr * ww - d * d > 1e-6 * rr * ww;
  };
  if (!area(m[0]) || !area(m[1]))
    return p;
  const double b = z[3] - a * w[3];
  // depth in 0..1 from the near to the far plane: a about 1 with b below 0, or (reversed) a about 0 with b above 0
  if (!(a > -0.5 && a < 1.5) || !(std::fabs(b) > 1e-9) || (a > 0.5) != (b < 0.0))
    return p;
  p.ok = true;
  p.a = a;
  p.b = b;
  return p;
}
// Two draws of one scene: the same projection.
inline bool SameProjection(const Perspective &x, const Perspective &y) {
  return x.ok && y.ok && std::fabs(x.a - y.a) < 2e-3 && std::fabs(x.b - y.b) < 2e-2 * (std::fabs(x.b) + std::fabs(y.b));
}

// The host's viewport of the scene, as a part of its target (0..1), and its depth range.
struct Window {
  double x = 0.0, y = 0.0, w = 1.0, h = 1.0, z0 = 0.0, z1 = 1.0;
};
inline Window WindowOf(const std::array<float, 6> &rect, double width, double height) {
  return {rect[0] / width, rect[1] / height, rect[2] / width, rect[3] / height, rect[4], rect[5]};
}
// The same place in the picture (its size may have changed: port 1345).
inline bool SamePlace(const Window &a, const Window &b) {
  return std::fabs(a.x - b.x) < 0.01 && std::fabs(a.y - b.y) < 0.01 && std::fabs(a.w - b.w) < 0.01 && std::fabs(a.h - b.h) < 0.01;
}

// The three rows pass 1 takes: (u, v, host depth, 1) of now to (u, v, 1) * w of the frame before.
// 'clip': clip coordinates of now to those of the frame before.
inline bool MotionRows(const Mat4 &before, const Mat4 &now, const Window &v, float rows[12], Mat4 *clip = nullptr) {
  Mat4 inv;
  if (!(v.w > 0.0) || !(v.h > 0.0) || v.z0 == v.z1 || !Inverse(now, inv))
    return false;
  Mat4 ndc{};  // (u, v, depth, 1) to normalized device coordinates
  ndc[0] = {2.0 / v.w, 0.0, 0.0, -2.0 * v.x / v.w - 1.0};
  ndc[1] = {0.0, -2.0 / v.h, 0.0, 2.0 * v.y / v.h + 1.0};
  ndc[2] = {0.0, 0.0, 1.0 / (v.z1 - v.z0), -v.z0 / (v.z1 - v.z0)};
  ndc[3] = {0.0, 0.0, 0.0, 1.0};
  const Mat4 to = Mul(before, inv), m = Mul(to, ndc);
  if (clip)
    *clip = to;
  if (!Finite(m))
    return false;
  // scaled so that w is about 1 in the middle of the picture (floats in the shader)
  double scale = std::fabs(m[3][0] * 0.5 + m[3][1] * 0.5 + m[3][2] * (v.z0 + v.z1) * 0.5 + m[3][3]);
  scale = scale > 1e-30 && std::isfinite(scale) ? 1.0 / scale : 1.0;
  for (int j = 0; j < 4; ++j) {
    rows[j] = float((0.5 * v.w * m[0][j] + (v.x + 0.5 * v.w) * m[3][j]) * scale);
    rows[4 + j] = float((-0.5 * v.h * m[1][j] + (v.y + 0.5 * v.h) * m[3][j]) * scale);
    rows[8 + j] = float(m[3][j] * scale);
  }
  return true;
}
// No motion (a still camera, or none known): the rows of the identity.
inline void StillRows(float rows[12]) {
  static constexpr float kStill[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1};
  std::copy(std::begin(kStill), std::end(kStill), rows);
}
// Where the rows take a point (u, v, depth), as a motion in uv.
inline std::array<double, 2> MotionAt(const float rows[12], double u, double v, double d) {
  const auto dot = [&](int r) { return rows[r * 4] * u + rows[r * 4 + 1] * v + rows[r * 4 + 2] * d + rows[r * 4 + 3]; };
  const double w = dot(2);
  return {dot(0) / w - u, dot(1) / w - v};
}

// Pass 1's depth constants: view depth = y / (host depth - x), in units of the near plane's distance (so that a half holds
// it whatever the game's unit is); z: 0.05 of a metre in that unit (AMD narrows the colour box for what is nearer than 15
// metres), or so large that the rule does nothing when the game's unit is not known (units_per_metre 0).
struct DepthTerms {
  bool ok = false;
  float x = 0.0f, y = 0.0f, z = 0.0f;
  float near_plane = 0.0f;  // the near plane's distance in the game's units
};
// w at the two ends of the depth range: the nearer one that is in front of the eye is the near plane. 0: neither.
inline double NearPlaneOf(const Perspective &p) {
  double near_plane = 0.0;
  for (double d : {0.0, 1.0}) {
    const double w = p.b / (d - p.a);
    if (std::isfinite(w) && w > 0.0 && (near_plane == 0.0 || w < near_plane))
      near_plane = w;
  }
  return near_plane;
}
inline DepthTerms DepthTermsOf(const Perspective &p, const Window &v, double units_per_metre) {
  DepthTerms t;
  const double range = v.z1 - v.z0;
  if (!p.ok || range == 0.0)
    return t;
  const double near_plane = NearPlaneOf(p);
  if (!(near_plane > 0.0))
    return t;
  double x = v.z0 + p.a * range, y = p.b * range / near_plane;
  // the far end (the clear's depth) must stay in front of the eye: an infinite far plane has it at x itself
  const double end = y < 0.0 ? std::max(v.z0, v.z1) : std::min(v.z0, v.z1);
  const double least = std::fabs(y) * 1e-5;  // (100000 near planes away)
  if (y < 0.0 ? x < end + least : x > end - least)
    x = y < 0.0 ? end + least : end - least;
  t.x = float(x);
  t.y = float(y);
  t.near_plane = float(near_plane);
  t.z = units_per_metre > 0.0 ? float(0.05 * near_plane / units_per_metre) : 1e6f;
  t.ok = std::isfinite(t.x) && std::isfinite(t.y) && t.y != 0.0f;
  return t;
}

// ---- the camera's motion out of the draws

// A draw met in both frames: its matrices, and what tells meshes apart.
struct Pair {
  Mat4 now, before;
  uint64_t mesh = 0;    // the vertex buffer
  bool world = false;   // a shader the game's description says draws only what never moves
};
// Where a motion takes the picture's quarters at two depths, in pixels: what two motions are told apart by.
struct MotionPlaces {
  std::array<double, 16> v{};
};
inline MotionPlaces PlacesOf(const float rows[12], const DepthTerms &t, double width, double height) {
  MotionPlaces p;
  double *out = p.v.data();
  for (double w : {8.0, 200.0}) {  // near planes away
    const double d = t.x + t.y / w;
    for (double u : {0.25, 0.75})
      for (double v : {0.25, 0.75}) {
        const auto m = MotionAt(rows, u, v, d);
        *out++ = m[0] * width;
        *out++ = m[1] * height;
      }
  }
  return p;
}
// Nowhere as far as 'tolerance' pixels from each other (a place that is no number: they are).
inline bool SameMotion(const MotionPlaces &a, const MotionPlaces &b, double tolerance) {
  for (size_t i = 0; i < a.v.size(); i += 2) {
    const double x = a.v[i] - b.v[i], y = a.v[i + 1] - b.v[i + 1];
    if (!(x * x + y * y < tolerance * tolerance))
      return false;
  }
  return true;
}
struct Camera {
  bool ok = false;
  float rows[12] = {};
  uint32_t agree = 0;     // draws that moved as the camera says
  uint32_t groups = 0;    // different motions met (at most the ones kept)
  uint32_t second = 0;    // the score of the next best, and the best's
  uint32_t score = 0;
  Mat4 clip{};            // clip coordinates of now to those of the frame before (rows is this, for the pass)
  MotionPlaces places;    // of rows
};
// The camera's motion is the one that most of the world shares. Every draw of a thing that stands still gives the same
// motion (its world matrix falls out of before * now^-1); a thing that moves gives its own, and so does everything carried by
// it (a rolling ball with a hundred things stuck to it outnumbers the scenery): so a motion is not weighed by its draws but
// by how much of the world shares it: the places its draws are at (cells of the picture and of the distance), and the meshes
// drawn with one and the same matrix (scenery made in the world's own coordinates; a moving thing's parts have one buffer).
// A shader the description names as the world's decides alone.
// Motions are taken together up to 'tolerance' pixels apart (rounding). A sky that turns slowly falls in with the scenery then:
// of the winner's draws the motion that most of them have to 0.02 pixels is the camera's, not the first one's.
inline Camera CameraMotion(const std::vector<Pair> &pairs, const Window &window, const DepthTerms &depth, double width,
                           double height, double tolerance = 0.35) {
  struct Group {
    MotionPlaces places;
    uint32_t draws = 0, world = 0, shared = 0;
    struct Member {
      const Pair *pair = nullptr;
      MotionPlaces places;
      uint32_t draws = 0;
    };
    std::array<Member, 8> members;
    uint32_t member_count = 0;
    std::vector<uint32_t> cells;
    std::vector<std::pair<uint64_t, uint64_t>> matrices;  // (matrix, mesh)
  };
  Camera out;
  std::vector<Group> groups;
  if (!depth.ok)
    return out;
  groups.reserve(32);
  const Pair *last = nullptr;
  Group *g = nullptr;
  uint64_t h = 0;
  for (const Pair &p : pairs) {
    // (the pieces of one thing come one after the other with the same matrices: the same motion, the same place)
    const bool again = last && p.now == last->now && p.before == last->before;
    last = &p;
    if (!again) {
      g = nullptr;
      float rows[12];
      if (!MotionRows(p.before, p.now, window, rows))
        continue;
      const MotionPlaces places = PlacesOf(rows, depth, width, height);
      for (Group &k : groups)
        if (SameMotion(places, k.places, tolerance)) {
          g = &k;
          break;
        }
      if (!g) {
        if (groups.size() >= 32)
          continue;
        groups.emplace_back();
        g = &groups.back();
        g->places = places;
      }
      uint32_t m = 0;
      while (m < g->member_count && !SameMotion(places, g->members[m].places, 0.02))
        ++m;
      if (m == g->member_count && m < g->members.size())
        g->members[g->member_count++] = {&p, places, 0};
      if (m < g->member_count)
        g->members[m].draws += p.world ? 1000 : 1;
    }
    if (!g)
      continue;
    ++g->draws;
    g->world += p.world;
    if (!again) {
      // where the draw's own origin is
      const double w = p.now[3][3], x = p.now[0][3], y = p.now[1][3];
      const auto cell = [](double v, double by) { return uint32_t(int32_t(std::floor(std::clamp(v * by, -100.0, 100.0))) + 128); };
      const double aw = std::max(std::fabs(w), 1e-6);
      const uint32_t c = cell(x / aw, 2.0) | cell(y / aw, 2.0) << 8 | cell(std::log2(aw), 1.0) << 16 | uint32_t(w > 0.0) << 24;
      if (std::find(g->cells.begin(), g->cells.end(), c) == g->cells.end())
        g->cells.push_back(c);
      h = 1469598103934665603ull;
      for (const auto &row : p.now)
        for (double v : row) {
          const float f = float(v);
          uint32_t u;
          static_assert(sizeof(u) == sizeof(f));
          std::copy_n(reinterpret_cast<const char *>(&f), sizeof(u), reinterpret_cast<char *>(&u));
          h = (h ^ u) * 1099511628211ull;
        }
    }
    bool same = false, known = false;
    for (const auto &[matrix, mesh] : g->matrices) {
      same |= matrix == h;
      known |= matrix == h && mesh == p.mesh;
    }
    if (!known) {
      g->shared += same;
      g->matrices.emplace_back(h, p.mesh);
    }
  }
  const auto score = [](const Group &g) { return uint32_t(g.cells.size()) + g.shared + (g.world ? 100000u + g.world : 0u); };
  const Group *best = nullptr;
  for (const Group &g : groups)
    if (!best || score(g) > score(*best) || (score(g) == score(*best) && g.draws > best->draws))
      best = &g;
  if (!best)
    return out;
  out.groups = uint32_t(groups.size());
  out.score = score(*best);
  for (const Group &g : groups)
    if (&g != best)
      out.second = std::max(out.second, score(g));
  out.agree = best->draws;
  const auto *most = &best->members[0];
  for (uint32_t m = 1; m < best->member_count; ++m)
    if (best->members[m].draws > most->draws)
      most = &best->members[m];
  MotionRows(most->pair->before, most->pair->now, window, out.rows);  // (it had them, and so the inverse)
  out.places = most->places;
  if (Mat4 inv; Inverse(most->pair->now, inv))
    out.clip = Mul(most->pair->before, inv);
  // a motion nothing else confirms is none (one draw in one place), unless there is no other
  out.ok = out.score >= 2 || pairs.size() == 1;
  return out;
}

// ---- the draws that move by themselves (port 1344)

// How far a draw met in both frames moved otherwise than the camera alone would have it, in pixels: where its origin, and the
// points a tenth of its distance from there along its three axes, came to lie, from where the camera's motion takes them; the
// first distance past 'enough', or the largest. A draw whose origin is not well in front of the eye (scenery in the world's own coordinates) is asked
// at points of the picture instead.
// Whether a draw's own origin tells where it is: in front of the eye in both frames, and not right at it (scenery in the
// world's coordinates has its origin anywhere).
inline bool OriginTells(const Mat4 &now, const Mat4 &before, const DepthTerms &depth) {
  return now[3][3] > 4.0 * depth.near_plane && before[3][3] > 0.0;
}
inline double OwnMotion(const Mat4 &now, const Mat4 &before, const Camera &camera, const Window &window, const DepthTerms &depth,
                          double width, double height, double enough) {
  const double w0 = now[3][3];
  if (!OriginTells(now, before, depth)) {
    float rows[12];
    if (!MotionRows(before, now, window, rows))
      return 0.0;
    const MotionPlaces own = PlacesOf(rows, depth, width, height);
    double most = 0.0;
    for (size_t i = 0; i < own.v.size() && !(most > enough); i += 2) {
      const double g = std::hypot(own.v[i] - camera.places.v[i], own.v[i + 1] - camera.places.v[i + 1]);
      most = std::isfinite(g) ? std::max(most, g) : 1e9;
    }
    return most;
  }
  const Mat4 expect = Mul(camera.clip, now);
  double most = 0.0;
  for (int axis = -1; axis < 3; ++axis) {
    double a[4], b[4];
    double s = 0.0;
    if (axis >= 0) {
      const double l = std::sqrt(now[0][axis] * now[0][axis] + now[1][axis] * now[1][axis] + now[3][axis] * now[3][axis]);
      if (!(l > 0.0))
        continue;
      s = 0.1 * w0 / l;
    }
    for (int i = 0; i < 4; ++i) {
      a[i] = expect[i][3] + (axis >= 0 ? s * expect[i][axis] : 0.0);
      b[i] = before[i][3] + (axis >= 0 ? s * before[i][axis] : 0.0);
    }
    if (!(a[3] > 0.0) || !(b[3] > 0.0))
      continue;
    const double x = 0.5 * window.w * width * (a[0] / a[3] - b[0] / b[3]), y = 0.5 * window.h * height * (a[1] / a[3] - b[1] / b[3]);
    most = std::max(most, x * x + y * y);
    if (most > enough * enough)
      break;
  }
  return std::sqrt(most);
}
// The least motion that counts is small: what drifts slower than that keeps the camera's motion, and its outline then stands
// still in the history and jumps when a sample finds it moved (offline, slow things lost 0.5 to 2.6 dB with a limit of 0.3 pixels a frame, 2026-12-27).
// Rounding alone moves a still draw by 0 with a still camera, by under 0.013 pixels in 99 of 100 with a moving one 2000 units from
// the world's origin; a draw taken for a moving one costs its vectors, no more. Where the origin does not tell, the measure is
// coarser (up to 0.5 pixels by rounding) and so is the limit: else all of such scenery was drawn twice whenever the camera moves.
constexpr double kLeastMotion = 0.02, kLeastMotionElsewhere = 0.3;
inline bool MovesByItself(const Mat4 &now, const Mat4 &before, const Camera &camera, const Window &window, const DepthTerms &depth,
                          double width, double height, double least = kLeastMotion) {
  const double tolerance = OriginTells(now, before, depth) ? least : std::max(least, kLeastMotionElsewhere);
  return OwnMotion(now, before, camera, window, depth, width, height, tolerance) > tolerance;
}

// Port 1978 (renut_taa_marks_together): things that move together have one number (Things, below). All that sticks to a rolling ball gives the ball's
// motion, but for the rounding of its own matrices: a draw whose origin, and the points a tenth of its distance from there along its three axes, an
// earlier thing's motion takes to where they were, to 'kSame' of a pixel, is of that thing. (One whose origin does not tell where it is never is.)
// The last few that were met are asked, the last one first: most of them by their origin alone, and the next draw's inverse is saved with a yes.
struct SameMotions {
  static constexpr uint32_t kMost = 4;
  static constexpr double kSame = 0.04;
  struct One {
    Mat4 clip;
    uint32_t number;
  };
  std::array<One, kMost> of;
  std::array<uint8_t, kMost> order;  // by when they were last met
  uint32_t count = 0, met = 0;
  void Begin() { count = met = 0; }
  // 'width', 'height': the viewport's, in pixels. 0: none of them.
  uint32_t Find(const Mat4 &now, const Mat4 &before, double near_plane, double width, double height) {
    if (!(now[3][3] > 4.0 * near_plane) || !(before[3][3] > 0.0))  // (OriginTells)
      return 0;
    const double most = 4.0 * kSame * kSame;
    double steps[3];
    bool measured = false;
    for (uint32_t k = 0; k < count; ++k) {
      const One &one = of[order[k]];
      bool same = true;
      for (int axis = -1; axis < 3 && same; ++axis) {
        if (axis == 0 && !measured)
          for (int i = 0; i < 3; ++i) {
            const double l = std::sqrt(now[0][i] * now[0][i] + now[1][i] * now[1][i] + now[3][i] * now[3][i]);
            steps[i] = l > 0.0 ? 0.1 * now[3][3] / l : 0.0;
            measured = true;
          }
        const double s = axis < 0 ? 0.0 : steps[axis];
        double p[4], a[4], b[4];
        for (int i = 0; i < 4; ++i) {
          p[i] = axis < 0 ? now[i][3] : now[i][3] + s * now[i][axis];
          b[i] = axis < 0 ? before[i][3] : before[i][3] + s * before[i][axis];
        }
        for (int i : {0, 1, 3})
          a[i] = one.clip[i][0] * p[0] + one.clip[i][1] * p[1] + one.clip[i][2] * p[2] + one.clip[i][3] * p[3];
        // (twice the distance in pixels, times both w: no division)
        const double x = width * (a[0] * b[3] - b[0] * a[3]), y = height * (a[1] * b[3] - b[1] * a[3]), ww = a[3] * b[3];
        same = a[3] > 0.0 && b[3] > 0.0 && x * x + y * y <= most * (ww * ww);
      }
      if (!same)
        continue;
      const uint8_t at = order[k];
      std::copy_backward(order.begin(), order.begin() + k, order.begin() + k + 1);
      order[0] = at;
      ++met;
      return one.number;
    }
    return 0;
  }
  void Add(const Mat4 &clip, uint32_t number) {
    const uint8_t at = count < kMost ? uint8_t(count++) : order[kMost - 1];
    std::copy_backward(order.begin(), order.begin() + (count - 1), order.begin() + count);
    order[0] = at;
    of[at] = {clip, number};
  }
};

// The keys of the draws that moved by themselves in the last frame, each with its draws' places in that frame's list in
// their order: the n-th draw of a key now finds the n-th of it then. Small: 'kMost' keys at most.
struct MovingKeys {
  static constexpr uint32_t kMost = 256, kSlots = 1024, kNone = ~0u;
  struct Key {
    uint64_t key = 0;
    uint32_t next = 0;               // which of its draws comes next
    uint8_t age = 0;                 // frames since it last moved
    std::vector<uint32_t> draws;
  };
  std::vector<Key> keys;
  uint32_t count = 0;                // of 'keys' in use (the rest keep their memory)
  std::array<uint16_t, kSlots> slots{};  // 1 + the index, 0: free

  static uint32_t Slot(uint64_t key) { return uint32_t((key ^ key >> 29) * 0x9E3779B97F4A7C15ull >> 48) & (kSlots - 1); }
  void Clear() {
    count = 0;
    slots.fill(0);
  }
  Key *Find(uint64_t key) {
    for (uint32_t s = Slot(key); slots[s]; s = (s + 1) & (kSlots - 1))
      if (keys[slots[s] - 1].key == key)
        return &keys[slots[s] - 1];
    return nullptr;
  }
  Key *Add(uint64_t key, uint8_t age) {
    if (Key *k = Find(key)) {
      k->age = std::min(k->age, age);
      return k;
    }
    if (count == kMost)
      return nullptr;
    if (count == keys.size())
      keys.emplace_back();
    Key &k = keys[count++];
    k.key = key;
    k.next = 0;
    k.age = age;
    k.draws.clear();
    uint32_t s = Slot(key);
    while (slots[s])
      s = (s + 1) & (kSlots - 1);
    slots[s] = uint16_t(count);
    return &k;
  }
  // A frame begins: every key's first draw comes next again.
  void Rewind() {
    for (uint32_t i = 0; i < count; ++i)
      keys[i].next = 0;
  }
  // The place in the last frame's list of this key's next draw, or kNone.
  uint32_t Next(uint64_t key) {
    if (!count)
      return kNone;
    Key *k = Find(key);
    return k && k->next < k->draws.size() ? k->draws[k->next++] : kNone;
  }
};
// How long a draw is still taken for one that moves after it came to rest (it may start again, and its first frame has no
// vectors of its own).
constexpr uint8_t kRestFrames = 30;

// A skinned shader's bone: three registers, the rows of a 3x4 matrix. False: they are none (not finite, or not a rotation
// with one scale, as far as 32 bits tell).
inline bool BoneOf(const float r[12], Mat4 &out) {
  double l[3];
  for (int i = 0; i < 3; ++i) {
    out[i] = {r[i * 4], r[i * 4 + 1], r[i * 4 + 2], r[i * 4 + 3]};
    l[i] = out[i][0] * out[i][0] + out[i][1] * out[i][1] + out[i][2] * out[i][2];
  }
  out[3] = {0.0, 0.0, 0.0, 1.0};
  if (!Finite(out) || !(l[0] > 1e-8) || !(l[0] < 1e8))
    return false;
  for (int i = 0; i < 3; ++i) {
    const auto &a = out[i], &b = out[(i + 1) % 3];
    if (std::fabs(l[i] - l[0]) > 0.05 * l[0] || std::fabs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) > 0.02 * l[0])
      return false;
  }
  return true;
}

// ---- the frame's views and its draws

// A depth target's views in a frame: a viewport (x, y, width, height, depth range) with a projection, and how many draws each
// had. The one with the most is the scene's; a sky with planes of its own, a portrait in a corner, a weapon's narrow view are
// others.
struct Views {
  struct View {
    std::array<float, 6> rect{};
    Perspective projection;
    uint32_t draws = 0;
  };
  static constexpr uint32_t kMost = 12, kNone = 255;  // (6 until port 1867: four players, each with a weapon's projection)
  std::array<View, kMost> views;
  uint32_t count = 0, total = 0;

  uint32_t Add(const std::array<float, 6> &rect, const Perspective &p) {
    ++total;
    for (uint32_t i = 0; i < count; ++i)
      if (views[i].rect == rect && SameProjection(views[i].projection, p)) {
        ++views[i].draws;
        return i;
      }
    if (count == kMost)
      return kNone;
    views[count] = {rect, p, 1};
    return count++;
  }
  // The scene's, or kNone.
  uint32_t Main() const {
    uint32_t best = kNone;
    for (uint32_t i = 0; i < count; ++i)
      if (best == kNone || views[i].draws > views[best].draws)
        best = i;
    return best;
  }
  // Draws whose viewport is another one than the scene's (more than a quarter of all: two pictures in one).
  bool Split() const {
    const uint32_t main = Main();
    uint32_t same = 0;
    for (uint32_t i = 0; i < count; ++i)
      same += main != kNone && std::equal(views[i].rect.begin(), views[i].rect.begin() + 4, views[main].rect.begin()) ? views[i].draws : 0;
    return (total - same) * 4 > total;
  }
};
// Port 1867: the views that are pictures of their own, each with its own camera (split screen): the one with the most draws and those beside it, none over another;
// by their place, so that each player's stays the same one from frame to frame. The draws of every other view (a model in a corner, a weapon with its own
// projection) are no picture of their own: they get their own motion each.
inline constexpr uint32_t kMostParts = 4;
inline uint32_t PartsOf(const Views &v, std::array<uint8_t, kMostParts> &parts) {
  const auto over = [&](uint32_t a, uint32_t b) {
    const auto &p = v.views[a].rect, &q = v.views[b].rect;
    return std::min(p[0] + p[2], q[0] + q[2]) - std::max(p[0], q[0]) > 1.0f && std::min(p[1] + p[3], q[1] + q[3]) - std::max(p[1], q[1]) > 1.0f;
  };
  uint32_t count = 0, taken = 0;
  while (count < kMostParts) {
    uint32_t best = Views::kNone;
    for (uint32_t i = 0; i < v.count; ++i) {
      if (taken >> i & 1 || (count && (v.views[i].draws < 8 || !(v.views[i].rect[2] >= 32.0f) || !(v.views[i].rect[3] >= 32.0f))) ||
          (best != Views::kNone && v.views[i].draws <= v.views[best].draws))
        continue;
      bool free = true;
      for (uint32_t k = 0; k < count && free; ++k)
        free = !over(i, parts[k]);
      if (free)
        best = i;
    }
    if (best == Views::kNone)
      break;
    taken |= 1u << best;
    parts[count++] = uint8_t(best);
  }
  std::sort(parts.begin(), parts.begin() + count, [&](uint8_t a, uint8_t b) {
    const auto &p = v.views[a].rect, &q = v.views[b].rect;
    return p[1] != q[1] ? p[1] < q[1] : p[0] < q[0];
  });
  return count;
}

// ---- the scene's depth, where the frame is upscaled

// A pass: the draws into one image of a depth target until all of that is cleared.
struct DepthPass {
  uint64_t image = 0;    // the image's number (HostSurface::generation)
  uint64_t taken = 0;    // the same, once a texture the pass was resolved to took that image (the depth hand-over); 0: none did
  bool cleared = false;  // whole, since its last draw, still in the target

  // A draw into the target, whose image this is: the same pass?
  bool Goes(uint64_t now) const { return image == now && !cleared; }
  // The target, whose image this was until now, is cleared whole; or gives the image away.
  void Cleared(uint64_t now) { cleared = cleared || image == now; }
  void Taken(uint64_t now) {
    if (image == now)
      taken = cleared ? 0 : image;
  }
};
// Where the pass's depth is: still in the target ('now': its image); in the image the texture took ('held': that one's number as it
// is now, 0 for none: it may have gone back to a target); cleared; or in none this knows of.
enum class DepthPlace : uint8_t { kTarget, kTaken, kCleared, kGone };
inline DepthPlace DepthPlaceOf(const DepthPass &p, uint64_t now, uint64_t held) {
  if (p.image == now)
    return p.cleared ? DepthPlace::kCleared : DepthPlace::kTarget;
  return p.taken && p.taken == held ? DepthPlace::kTaken : DepthPlace::kGone;
}

// The draws met in both frames: the n-th of a key now with the n-th of it before. 'out': (now, before). 'table' is kept for
// its memory.
inline void MatchKeys(const std::vector<uint64_t> &now, const std::vector<uint64_t> &before, std::vector<uint32_t> &table,
                      std::vector<std::pair<uint32_t, uint32_t>> &out) {
  constexpr uint32_t kEmpty = ~0u, kTaken = 0x80000000u;
  uint32_t slots = 64;
  while (slots < before.size() * 2)
    slots *= 2;
  table.assign(slots, kEmpty);
  out.clear();
  const auto slot = [&](uint64_t key) { return uint32_t((key ^ key >> 29) * 0x9E3779B97F4A7C15ull >> 40) & (slots - 1); };
  for (uint32_t i = 0; i < before.size(); ++i) {
    uint32_t s = slot(before[i]);
    while (table[s] != kEmpty)
      s = (s + 1) & (slots - 1);
    table[s] = i;
  }
  for (uint32_t i = 0; i < now.size(); ++i)
    for (uint32_t s = slot(now[i]); table[s] != kEmpty; s = (s + 1) & (slots - 1)) {
      if ((table[s] & kTaken) || before[table[s]] != now[i])
        continue;
      out.emplace_back(i, table[s]);
      table[s] |= kTaken;
      break;
    }
}

// How many swaps may lie between two frames with a scene for the second to go on from the first (a game that shows each
// picture twice, a frame without one).
constexpr uint64_t kGap = 4;

// Port 1345: the largest size a target of 'width' x 'height' has while the internal height, 'now' here, goes up to 'top' (0: it
// does not change): {0, 0} without a range. A few pixels more, for the rounding of each size.
struct Extent {
  uint32_t width = 0, height = 0;
};
inline Extent MostSize(uint32_t width, uint32_t height, int32_t now, int32_t top) {
  if (top <= 0 || now <= 0 || !width || !height)
    return {};
  const uint64_t t = uint64_t(std::max(top, now)), n = uint64_t(now);
  return {uint32_t((width * t + n - 1) / n) + 4, uint32_t((height * t + n - 1) / n) + 4};
}

// Port 1345: whether the history goes on from a frame of the sizes 'before' (render width and height, output width and height)
// to one of 'now'. The output's must be the same; the render size may be another of the same shape where dynamic resolution
// changes it ('steps'): the passes read the frame before by its place in the picture. Not right after a history that began anew
// (mf2_nx: back from a menu the first frame is of the full size, and the picture shimmered when the next went on from it).
inline bool SizesGoOn(const uint32_t (&now)[4], const uint32_t (&before)[4], bool steps, bool anew_before) {
  if (now[2] != before[2] || now[3] != before[3])
    return false;
  if (now[0] == before[0] && now[1] == before[1])
    return true;
  if (!steps || anew_before || !before[0] || !before[1] || !now[0] || !now[1])
    return false;
  const int64_t cross = int64_t(now[0]) * before[1] - int64_t(now[1]) * before[0];
  return std::abs(cross) <= int64_t(now[0]) + now[1] + before[0] + before[1];  // (a pixel of rounding each)
}

// RCAS's weight for a sharpness in stops, times the size's share. Its filter divides by 1 - 4 * 0.1875 * weight: nothing is left of
// that at 1.33 and the picture breaks (offline: 1.25 costs 4 dB, 1.43 thirteen), so it ends before; AMD's own range ends at 1, the
// peers' setting is 1.19.
inline float SharpenWeight(double stops, float share, float most = 1.1f) {
  if (!(stops >= -4.0))  // (a NaN too)
    stops = -4.0;
  return std::clamp(float(std::exp2(-stops)) * share, 0.0f, most);
}

// Which of a frame's scenes is the one with the history, where a frame has more than one upscale (Beautiful Katamari: the stage,
// then the small Earth of the HUD): the one most of the frame's draws are for. That is known only once the frame is over, so it is
// told from the frames before: the first, until another had half as many draws again kFrames frames running.
struct SceneTurn {
  static constexpr uint32_t kScenes = 4, kFrames = 8;
  uint32_t turn = 0, other = 0, wins = 0;
  // 'draws' of each scene of the frame that is over, in their order. True: the turn is another one now, the history is lost.
  bool Next(const std::array<uint32_t, kScenes> &draws, uint32_t scenes) {
    if (!scenes)
      return false;  // (a frame without a scene says nothing)
    const uint32_t n = std::min(scenes, kScenes), best = uint32_t(std::max_element(draws.begin(), draws.begin() + n) - draws.begin());
    const uint32_t mine = turn < n ? draws[turn] : 0;
    if (best == turn || uint64_t(draws[best]) * 2 <= uint64_t(mine) * 3) {
      wins = 0;
      return false;
    }
    wins = wins && best == other ? wins + 1 : 1;
    other = best;
    if (wins < kFrames)
      return false;
    turn = best;
    wins = 0;
    return true;
  }
};

// The log's line on whether the upscaler runs: once a change; where it changes all the time, after 1, 2, 4 ... 64 seconds.
struct StateLine {
  const char *said = nullptr;  // the reason last logged; null: it runs
  double at = -1e9, wait = 1.0;
  bool Changed(const char *why) const { return (why == nullptr) != (said == nullptr) || (why && std::strcmp(why, said) != 0); }
  // 'now' in seconds. True: say it.
  bool Tell(const char *why, double now) {
    if (!Changed(why) || now - at < wait)
      return false;
    wait = now - at < 2.0 * wait + 1.0 ? std::min(wait * 2.0, 64.0) : 1.0;
    said = why;
    at = now;
    return true;
  }
};

// Whether the history is thrown away: no frame before, a cut (most of the scene's draws were not in the frame before, or no
// motion of the camera could be found), a pause of the upscaler, another size.
struct FrameFacts {
  bool ran_before = false;     // the upscaler ran in the frame before this one
  bool same_sizes = false;     // with the same sizes, or ones the history goes on over (SizesGoOn)
  uint32_t draws = 0;          // the scene's draws with a matrix
  uint32_t matched = 0;        // of them, met in the frame before too
  bool camera = false;         // the camera's motion was found
};
inline bool StartAnew(const FrameFacts &f) {
  if (!f.ran_before || !f.same_sizes || !f.camera)
    return true;
  return f.draws >= 16 && f.matched * 2 < f.draws;  // (mf2_nx's rule for a cut)
}

// The part of the picture some draws can have touched, by their viewports: whole pixels, inside the picture. Port 1866: a frame's other scene (a
// portrait drawn after the main one) is smoothed there alone.
struct Bounds {
  float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
  void Add(float x, float y, float w, float h) {
    x0 = std::min(x0, std::min(x, x + w)), x1 = std::max(x1, std::max(x, x + w));
    y0 = std::min(y0, std::min(y, y + h)), y1 = std::max(y1, std::max(y, y + h));
  }
  struct Rect {
    int32_t left = 0, top = 0, right = 0, bottom = 0;
    bool Empty() const { return right <= left || bottom <= top; }
    int64_t Texels() const { return Empty() ? 0 : int64_t(right - left) * (bottom - top); }
  };
  Rect Inside(uint32_t width, uint32_t height) const {
    const float w = float(width), h = float(height);
    if (!(x1 > x0) || !(y1 > y0))
      return {};
    return {int32_t(std::floor(std::clamp(x0, 0.0f, w))), int32_t(std::floor(std::clamp(y0, 0.0f, h))),
            int32_t(std::ceil(std::clamp(x1, 0.0f, w))), int32_t(std::ceil(std::clamp(y1, 0.0f, h)))};
  }
};
// Port 1973: 'b' lies in 'a'; the smallest that has both; and what of 'all' is not in 'in' (which lies in it, or is empty): up to four, their number.
inline bool Holds(const Bounds::Rect &a, const Bounds::Rect &b) {
  return b.Empty() || (a.left <= b.left && a.top <= b.top && a.right >= b.right && a.bottom >= b.bottom);
}
inline Bounds::Rect Around(const Bounds::Rect &a, const Bounds::Rect &b) {
  if (a.Empty() || b.Empty())
    return a.Empty() ? b : a;
  return {std::min(a.left, b.left), std::min(a.top, b.top), std::max(a.right, b.right), std::max(a.bottom, b.bottom)};
}
inline uint32_t Beside(const Bounds::Rect &in, const Bounds::Rect &all, Bounds::Rect (&out)[4]) {
  if (in.Empty()) {
    out[0] = all;
    return all.Empty() ? 0 : 1;
  }
  uint32_t n = 0;
  for (const Bounds::Rect &r : {Bounds::Rect{all.left, all.top, all.right, in.top}, Bounds::Rect{all.left, in.bottom, all.right, all.bottom},
                                Bounds::Rect{all.left, in.top, in.left, in.bottom}, Bounds::Rect{in.right, in.top, all.right, in.bottom}})
    if (!r.Empty())
      out[n++] = r;
  return n;
}
// The part of the vectors' target nothing of another scene is left in. Also: what is to be cleared for 'want' to be in it; no draw of this scene has been
// there, for each asks for its place first.
struct Emptied {
  Bounds::Rect in;
  uint32_t Also(const Bounds::Rect &want, Bounds::Rect (&parts)[4]) {
    if (Holds(in, want))
      return 0;
    const Bounds::Rect all = Around(in, want);
    const uint32_t n = Beside(in, all, parts);
    in = all;
    return n;
  }
};

// Whether a draw gets the jitter. In the scene's target, with the picture's own viewport, everything that is not laid out in
// pixels: a draw with a perspective matrix always, another one when it is tested against the scene's depth (a shader whose
// matrix is not where it was looked for; without the jitter it would shake against the rest).
struct DrawFacts {
  bool scene_target = false;   // the scene's depth target is bound
  bool screen_space = false;   // positions in pixels (the viewport transform off)
  bool rectangles = false;     // a rectangle list
  bool whole_viewport = false; // the scene's viewport
  bool perspective = false;    // its matrix was found
  bool flat = false;           // the description's list of flat shaders
  bool depth_test = false;     // tests depth with another function than always
  bool depth_write = false;    // writes it, tested or not
  bool over = false;           // port 1867: of a scene laid over the frame's main one
};
// Over the main scene (port 1867) only what is smoothed there may be shifted, and that is what the scene's depth covers: a draw with a perspective
// matrix that writes depth. The rest is the interface drawn between, and would shake.
inline bool TakesJitter(const DrawFacts &d) {
  if (!d.scene_target || d.screen_space || d.rectangles || !d.whole_viewport || d.flat)
    return false;
  return d.over ? d.perspective && d.depth_write : d.perspective || d.depth_test;
}

// Port 1867: the frame's whole clears of depth targets. A scene laid over another says by its depth which pixels are its own; that holds only when
// nothing but its own draws can be in it: when the target was cleared whole behind the last draw of a scene before that wrote to it.
struct WholeClears {
  static constexpr uint32_t kMost = 8, kNobody = ~0u;
  struct Clear {
    const void *target = nullptr;
    uint64_t image = 0;
    float depth = 0.0f;
    uint32_t user = kNobody;  // the scene whose draw wrote depth there first since
  };
  std::array<Clear, kMost> list;
  uint32_t count = 0;
  void Forget() { count = 0; }
  void Add(const void *target, uint64_t image, float depth) {
    for (uint32_t i = 0; i < count; ++i)
      if (list[i].target == target) {
        list[i] = {target, image, depth};
        return;
      }
    if (count < kMost)  // (more: those are not known, and such a scene is left to what stands in)
      list[count++] = {target, image, depth};
  }
  // A draw of scene number 'scene' that writes depth.
  void Use(const void *target, uint32_t scene) {
    for (uint32_t i = 0; i < count; ++i)
      if (list[i].target == target && list[i].user == kNobody)
        list[i].user = scene;
  }
  // What the image was cleared to for this scene; negative: not whole, or another scene's draws are in it.
  float DepthOf(const void *target, uint64_t image, uint32_t scene) const {
    for (uint32_t i = 0; i < count; ++i)
      if (list[i].target == target && list[i].image == image)
        return list[i].user == kNobody || list[i].user == scene ? list[i].depth : -1.0f;
    return -1.0f;
  }
};
// Whether that is the far end of a depth whose larger values are the nearer ones ('reversed') or not.
inline bool ClearedFar(float depth, bool reversed) { return depth == (reversed ? 0.0f : 1.0f); }

// ---- the things' numbers in the stencil (port 1976, renut_taa_marks)

// Which of a frame's passes into one depth target a draw is of: one ends with a clear of the whole target, or when it gets another image.
struct PassCount {
  uint64_t image = 0;
  uint32_t number = 0;  // 0: none yet
  bool over = true;
  uint32_t Of(uint64_t now) {
    if (over || image != now) {
      ++number;
      image = now;
      over = false;
    }
    return number;
  }
  void Cleared(uint64_t now) { over = over || image == now; }
};

// How a scene's things get their motion. The marks are only told to be lost once the frame is played, some frames later: so they are made beside the
// second draws, which the picture is of, until so many scenes in a row kept them, and alone from then on. A game that asks for its stencil in the scene
// loses them: the second draws alone again, for longer each time, up to a minute or two (another scene may keep them); a long time without a loss, and
// the next wait is a short one.
struct MarksTrial {
  enum class Way : uint8_t { kDraws, kBoth, kMarks };
  static constexpr uint32_t kProof = 8, kWait = 60, kMostLost = 6, kSettled = 900;
  // Port 1978: lost in a scene that has draws with a stencil test: tried again at once with the game's counts beside them ('shared', from then on), as soon
  // as the frames that were under way are out.
  static constexpr uint32_t kUnderWay = 16;
  bool shared = false, full = false;
  uint32_t kept = 0, lost = 0;
  uint64_t again = 0;  // the frame they are tried again in
  Way At(uint64_t frame) const { return frame < again ? Way::kDraws : kept >= kProof ? Way::kMarks : Way::kBoth; }
  // (what comes while it waits is of the frames before it knew)
  void Kept(uint64_t frame, uint32_t scenes) {
    if (frame >= again && (kept = std::min(kept + scenes, kSettled)) == kSettled)
      lost = 0;
  }
  // More things moved in it than there are numbers for: of this frame alone, and the next ones may have fewer. (true: the first in a while, for the log)
  bool Full(uint64_t frame) {
    if (frame < again)
      return false;
    const bool first = kept >= kProof || !full;
    full = true;
    kept = 0;
    again = frame + kWait;
    return first;
  }
  void Lost(uint64_t frame, bool counts = false) {
    if (frame < again)
      return;
    kept = 0;
    if (counts && !shared) {
      shared = true;
      again = frame + kUnderWay;
      return;
    }
    again = frame + (uint64_t(kWait) << lost);
    lost = std::min(lost + 1, kMostLost);
  }
};

// The scene's things, a number each from 1 on: where a pixel of it was the frame before, out of its place in the picture (u, v: as it is drawn, shifted)
// and its depth, as the pass that reads it wants it: (u, v, depth, 1) to (u, v, 1) times w, shifted as well.
struct Things {
  static constexpr uint32_t kMost = 255;
  uint32_t count = 0, most = kMost;
  bool full = false;  // there were more
  std::array<std::array<float, 12>, kMost> rows;
  void Begin(uint32_t numbers) { count = 0, most = numbers, full = false; }
  static std::array<float, 12> RowsOf(const float (&r)[12], float jitter_u, float jitter_v) {
    std::array<float, 12> to;
    std::copy(std::begin(r), std::end(r), to.begin());
    for (uint32_t i = 0; i < 12; i += 4)
      to[i + 3] = r[i + 3] - r[i] * jitter_u - r[i + 1] * jitter_v;
    for (uint32_t i = 0; i < 4; ++i) {
      to[i] += jitter_u * to[8 + i];
      to[4 + i] += jitter_v * to[8 + i];
    }
    return to;
  }
  // The number of a draw with this motion: the last one's, whose next piece it is, or a new one; 0: there is none left, it goes with the camera.
  uint32_t Of(const std::array<float, 12> &r) {
    if (count && rows[count - 1] == r)
      return count;
    if (count >= most) {
      full = true;
      return 0;
    }
    rows[count] = r;
    return ++count;
  }
};

// ---- a game's description (renut_fsr3_scene)
//
//   wvp=FIRST[ rows| columns]      the registers of the view-projection (with the world matrix) of every vertex shader
//   vs=HASH:FIRST[ rows| columns]  a vertex shader that has it elsewhere
//   flat=HASH[,HASH...]            vertex shaders that draw no scene (never jittered, whatever they test)
//   world=HASH[,HASH...]           vertex shaders that draw only what never moves (they alone say how the camera moved)
//   bones=FIRST-LAST               the registers of a skinned shader's bones
//   metre=UNITS                    the game's units in a metre
//
// separated by semicolons. Nothing given: every shader's registers are searched for a matrix of the form, once a shader.
struct Place {
  int16_t first = -1;
  Form form = Form::kColumns;
  bool form_known = false;
};
struct SceneText {
  Place wvp;
  std::vector<std::pair<uint64_t, Place>> vs;
  std::vector<uint64_t> flat, world;
  int bones_first = -1, bones_last = -1;
  double metre = 0.0;
  std::vector<std::string> bad;  // the items left out

  const Place *PlaceOf(uint64_t hash) const {
    for (const auto &[h, p] : vs)
      if (h == hash)
        return &p;
    return wvp.first >= 0 ? &wvp : nullptr;
  }
};

namespace detail {
inline std::string_view Trim(std::string_view t) {
  while (!t.empty() && (t.front() == ' ' || t.front() == '\t'))
    t.remove_prefix(1);
  while (!t.empty() && (t.back() == ' ' || t.back() == '\t'))
    t.remove_suffix(1);
  return t;
}
inline bool Int(std::string_view t, int &out) {
  t = Trim(t);
  if (!t.empty() && (t.front() == 'c' || t.front() == 'C'))
    t.remove_prefix(1);
  if (t.empty() || t.size() > 4)
    return false;
  int v = 0;
  for (char c : t) {
    if (c < '0' || c > '9')
      return false;
    v = v * 10 + (c - '0');
  }
  out = v;
  return true;
}
inline bool Hash(std::string_view t, uint64_t &out) {
  t = Trim(t);
  if (t.empty() || t.size() > 16)
    return false;
  uint64_t v = 0;
  for (char c : t) {
    const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0)
      return false;
    v = v << 4 | uint64_t(d);
  }
  out = v;
  return true;
}
inline bool PlaceText(std::string_view t, Place &out) {
  t = Trim(t);
  Place p;
  if (const size_t at = t.find(' '); at != std::string_view::npos) {
    const std::string_view form = Trim(t.substr(at));
    if (form == "rows")
      p.form = Form::kRows;
    else if (form != "columns")
      return false;
    p.form_known = true;
    t = t.substr(0, at);
  }
  int first = 0;
  if (!Int(t, first) || first > 252)
    return false;
  p.first = int16_t(first);
  out = p;
  return true;
}
inline bool Hashes(std::string_view t, std::vector<uint64_t> &out) {
  std::vector<uint64_t> list;
  while (true) {
    const size_t at = t.find(',');
    uint64_t h = 0;
    if (!Hash(t.substr(0, at), h))
      return false;
    list.push_back(h);
    if (at == std::string_view::npos)
      break;
    t = t.substr(at + 1);
  }
  out.insert(out.end(), list.begin(), list.end());
  return true;
}
}  // namespace detail

inline SceneText ParseScene(std::string_view text) {
  SceneText s;
  while (!text.empty()) {
    const size_t at = text.find(';');
    const std::string_view item = detail::Trim(text.substr(0, at));
    text = at == std::string_view::npos ? std::string_view() : text.substr(at + 1);
    if (item.empty())
      continue;
    const size_t eq = item.find('=');
    const std::string_view name = detail::Trim(item.substr(0, eq));
    const std::string_view value = eq == std::string_view::npos ? std::string_view() : detail::Trim(item.substr(eq + 1));
    bool ok = false;
    if (name == "wvp") {
      ok = detail::PlaceText(value, s.wvp);
    } else if (name == "vs") {
      const size_t colon = value.find(':');
      uint64_t h = 0;
      Place p;
      ok = colon != std::string_view::npos && detail::Hash(value.substr(0, colon), h) &&
           detail::PlaceText(value.substr(colon + 1), p);
      if (ok)
        s.vs.emplace_back(h, p);
    } else if (name == "flat") {
      ok = detail::Hashes(value, s.flat);
    } else if (name == "world") {
      ok = detail::Hashes(value, s.world);
    } else if (name == "bones") {
      const size_t dash = value.find('-');
      int a = 0, b = 0;
      ok = dash != std::string_view::npos && detail::Int(value.substr(0, dash), a) && detail::Int(value.substr(dash + 1), b) &&
           a <= b && b <= 255;
      if (ok)
        s.bones_first = a, s.bones_last = b;
    } else if (name == "metre") {
      const std::string number(value);
      char *end = nullptr;
      const double v = std::strtod(number.c_str(), &end);
      ok = !number.empty() && end && *end == 0 && std::isfinite(v) && v > 0.0;
      if (ok)
        s.metre = v;
    }
    if (!ok)
      s.bad.emplace_back(item);
  }
  return s;
}

inline bool Listed(const std::vector<uint64_t> &list, uint64_t hash) {
  return std::find(list.begin(), list.end(), hash) != list.end();
}

}  // namespace renut::gpu::fsr3

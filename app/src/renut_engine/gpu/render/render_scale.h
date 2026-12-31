/**
 * @file    gpu/render/render_scale.h
 * @brief   Render resolution: host pixels per guest pixel.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace renut::gpu {

#if defined(PLUME_DEKO3D)
// Port 1438 (host code round, 2026-12-27): a scale code's figures side by side (three tables before, so three addresses for each
// size, each written out in line), with the reciprocal RenderScale::Coord multiplies by where it divided.
struct alignas(32) ScaleFigures {
  uint32_t numerator, denominator;
  uint64_t reciprocal;  // 2^64 / (2 * denominator), rounded up past it (HalfReciprocal)
  // sasrt-nx (2026-11-12, batch C/D, item C13; port 93): Factor()'s quotient per code, kept with the ratios (SetRatio:
  // the same single float division, done when a ratio is set instead of at every call; the initial ones folded the
  // same way, round to nearest).
  float factor;
  constexpr ScaleFigures(uint32_t n, uint32_t d)
      : numerator(n), denominator(d), reciprocal(HalfReciprocal(d)), factor(float(n) / float(d)) {}

  // floor(2^64 / D) + 1 for D = 2 * denominator: x / D, rounded down, is the high word of x times it for every x under
  // 2^64 / D (the product is x * 2^64 / D and a part under x, which cannot carry it over the next whole number while
  // x * D < 2^64). Coord's x is at most 2^32 * numerator + denominator.
  static constexpr uint64_t HalfReciprocal(uint32_t denominator) {
    const uint64_t divisor = uint64_t(denominator) * 2;
    return ~uint64_t(0) / divisor + (~uint64_t(0) % divisor == divisor - 1 ? 2 : 1);
  }
};
#endif

// Host pixels per guest pixel of a render target, and of what resolves from
// it, as one of a fixed set of ratios: the render resolutions
// (renut_resolution: 1x, 480p, 1080p, 1440p, 4K) and the targets that render
// finer than the rest (graphics_options.h: shadow maps at 4x, ambient
// occlusion at twice the resolution: 4/3, 6x). Code 0 is 1x, the scale of all
// content that is not rendered (guest textures). Shaders get the code in the
// descriptor index (kResolutionScaleShift) and have the same factors
// (renutTextureScale in shader_common.h).
// banjo-nx (2026-10-21, internal resolution, the user's request): on deko3d codes 4 and 6 are the internal resolutions
// of handheld and docked mode instead of 3 (4K) and 6 (ambient occlusion at twice 4K), which the Switch never draws: any
// height (banjo_renut_render_height_handheld / _docked), height / 720 reduced, set once by LatchResolutionScaleLocked
// (SetInternalHeights) before any target is made. The shaders read the same heights from SharedConstants (v[84].w:
// handheld | docked << 16; tools/deko3d_glsl_opt.py pass scalecodes). The PC's back ends keep Renut's table (their
// shaders are made from shader_common.h).
struct RenderScale {
  static constexpr uint32_t kCount = 8;
#if defined(PLUME_DEKO3D)
  static constinit inline ScaleFigures kRatios[kCount] = {{1, 1}, {2, 3}, {3, 2}, {2, 1}, {9, 10}, {4, 1}, {5, 4}, {4, 3}};
  // (by the names the tables had)
  struct Numerators {
    uint32_t operator[](uint32_t code) const { return kRatios[code].numerator; }
  };
  struct Denominators {
    uint32_t operator[](uint32_t code) const { return kRatios[code].denominator; }
  };
  static constexpr Numerators kNumerators{};
  static constexpr Denominators kDenominators{};
  static void SetRatio(uint32_t code, uint32_t numerator, uint32_t denominator) {
    kRatios[code] = ScaleFigures(numerator, denominator);
  }
#else
  static constexpr uint32_t kNumerators[kCount] = {1, 2, 3, 2, 3, 4, 6, 4};
  static constexpr uint32_t kDenominators[kCount] = {1, 3, 2, 1, 1, 1, 1, 3};
#endif
  // banjo-nx (2026-10-21): the codes of the internal resolutions (deko3d; on the PC 3x and 6x, as Renut's).
  static constexpr uint32_t kHandheldCode = 4, kDockedCode = 6;

  uint32_t code = 0;

#if defined(PLUME_DEKO3D)
  float Factor() const { return kRatios[code].factor; }  // sasrt-nx (2026-11-12, batch C/D, item C13; port 93)
#else
  float Factor() const { return float(kNumerators[code]) / float(kDenominators[code]); }
#endif
  // Port 482 (sleeping-dogs-nx v1.0.5, 13ecffb8; sd_renut_scale_ratio_keys): the code's ratio as one word, numerator
  // high. On deko3d SetRatio gives codes 4 and 6 another ratio at run time (dynamic resolution), so a cache keyed on
  // the code alone keeps an answer made at the old one; the PC's ratios never change.
  uint64_t Ratio() const { return uint64_t(kNumerators[code]) << 32 | kDenominators[code]; }
  bool operator==(const RenderScale &) const = default;

  // A guest pixel edge in host pixels, to the nearest: rects that share an
  // edge in guest pixels share it in host pixels.
  // sasrt-nx (2026-11-12, batch C/D, item D4; port 93): in integers, round half away from zero of guest * n / d: what
  // lround of the double quotient gave (its error, under 2^-20, cannot cross a .5, as a quotient that is not a half is
  // at least 1/(2d) from one), without the libm call and the double division. sasrt-nx checked 675 ratios x 2,451
  // values (1.65 M cases, random 32-bit guests among them): 0 differences.
  int32_t Coord(int32_t guest) const {
#if defined(PLUME_DEKO3D)
    // Port 1438: the same quotient by the reciprocal (tools/tests/scale_reciprocal_test.cpp has the proof's bounds).
    const ScaleFigures &r = kRatios[code];
    // (the sign as 64-bit numbers, as below: GCC makes two conditional negations of it, and with 32-bit ones two ways)
    const int64_t size = guest < 0 ? -int64_t(guest) : int64_t(guest);
    const uint64_t x = 2 * (uint64_t(size) * r.numerator) + r.denominator;
    const int64_t q = int64_t(uint64_t(static_cast<unsigned __int128>(x) * r.reciprocal >> 64));
    return int32_t(guest < 0 ? -q : q);
#else
    const int64_t n = kNumerators[code], d = kDenominators[code];
    const int64_t a = (guest < 0 ? -int64_t(guest) : int64_t(guest)) * n;
    const int64_t q = (2 * a + d) / (2 * d);
    return int32_t(guest < 0 ? -q : q);
#endif
  }

  // A guest size in host pixels, 1 at least.
  uint32_t Size(uint32_t guest) const {
    return std::max<uint32_t>(uint32_t(Coord(int32_t(guest))), 1u);
  }

  // The scale of ratio numerator / denominator, if it is one of them.
  static bool FromRatio(uint32_t numerator, uint32_t denominator, RenderScale &out) {
    for (uint32_t c = 0; c < kCount; ++c) {
      if (uint64_t(numerator) * kDenominators[c] == uint64_t(kNumerators[c]) * denominator) {
        out.code = c;
        return true;
      }
    }
    return false;
  }

  // This scale times 'multiplier', or this one when that is not among them.
  RenderScale Times(uint32_t multiplier) const {
    RenderScale out = *this;
    FromRatio(kNumerators[code] * multiplier, kDenominators[code], out);
    return out;
  }
};

} // namespace renut::gpu

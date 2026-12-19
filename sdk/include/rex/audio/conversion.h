/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

#include <rex/assert.h>
#include <rex/audio/downmix.h>
#include <rex/platform.h>
#include <rex/types.h>

#if defined(__aarch64__)
#include <arm_neon.h>  // port 457: the stereo folds four samples at a time
#endif

namespace rex::audio::conversion {

#if defined(__aarch64__)
// Port 457 (2026-11-30; found by the review of the day's ports): port 399's NaN-safe folds four samples at a time on
// AArch64 (the scalar forms below did 72 instructions a sample, 24 of them the finite tests). The same operations in
// the same order on the same values: each channel byte-swapped, a non-finite one +0.0f and counted (sanitize_finite),
// the products and sums one rounding each (the SDK builds with -ffp-contract=off: nothing fused, here or there), the
// clamp as std::clamp's two compares (NaN and -0 kept as it keeps them). AArch64's vector and scalar arithmetic read
// the same FPCR. tools/tests/stereo_fold_neon_test.cpp checks both against the scalar forms, bit for bit.
namespace fold_neon {
// The lanes' words byte-swapped; a non-finite one (exponent all ones) as +0.0f, counted in 'bad' (one a lane).
inline float32x4_t LoadSanitized(const float* p, uint32x4_t& bad) {
  const uint32x4_t b = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(reinterpret_cast<const uint8_t*>(p))));
  const uint32x4_t finite = vcltq_u32(vshlq_n_u32(b, 1), vdupq_n_u32(0xFF000000u));
  bad = vsubq_u32(bad, vmvnq_u32(finite));  // ~finite is all ones (-1) for a non-finite lane
  return vreinterpretq_f32_u32(vandq_u32(b, finite));
}
// std::clamp(v, lo, hi): lo where v < lo, else hi where hi < v, else v.
inline float32x4_t Clamp(float32x4_t v, float32x4_t lo, float32x4_t hi) {
  v = vbslq_f32(vcltq_f32(v, lo), lo, v);
  return vbslq_f32(vcltq_f32(hi, v), hi, v);
}
}  // namespace fold_neon
#endif

inline float sanitize_finite(float v, uint32_t* non_finite_out) {
  if (!std::isfinite(v)) [[unlikely]] {
    if (non_finite_out) {
      ++(*non_finite_out);
    }
    return 0.0f;
  }
  return v;
}

#if REX_ARCH_AMD64
inline void sequential_6_BE_to_interleaved_6_LE(float* output, const float* input,
                                                size_t ch_sample_count, const SurroundMix& mix,
                                                float gain) {
  // The gain pass below walks the output four floats at a time, and its weight
  // table assumes 6 channels divide evenly into those windows.
  assert_true(ch_sample_count % 2 == 0);

  const uint32_t* in = reinterpret_cast<const uint32_t*>(input);
  uint32_t* out = reinterpret_cast<uint32_t*>(output);
  const __m128i byte_swap_shuffle =
      _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
  for (size_t sample = 0; sample < ch_sample_count; sample++) {
    __m128i sample0 =
        _mm_set_epi32(in[3 * ch_sample_count + sample], in[2 * ch_sample_count + sample],
                      in[1 * ch_sample_count + sample], in[0 * ch_sample_count + sample]);
    uint32_t sample1 = in[4 * ch_sample_count + sample];
    uint32_t sample2 = in[5 * ch_sample_count + sample];
    sample0 = _mm_shuffle_epi8(sample0, byte_swap_shuffle);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(&out[sample * 6]), sample0);
    sample1 = rex::byte_swap(sample1);
    out[sample * 6 + 4] = sample1;
    sample2 = rex::byte_swap(sample2);
    out[sample * 6 + 5] = sample2;
  }

  // Second pass rather than fusing into the shuffle above, which stores as integers.
  // 6 KB per 5.33 ms frame, so skipping it at unity gain is not worth the asymmetry.
  //
  // Six interleaved channels across four-float windows repeat every 12 floats,
  // so three weight vectors cover every alignment the loop ever sees. The
  // assert above makes the sample count even, which makes the float count a
  // multiple of 12, so the cycle closes with no tail to handle.
  const float c = mix.center * gain;
  const float s = mix.surround * gain;
  const float l = mix.lfe * gain;
  const __m128 w[3] = {_mm_setr_ps(gain, gain, c, l), _mm_setr_ps(s, s, gain, gain),
                       _mm_setr_ps(c, l, s, s)};
  const __m128 lo = _mm_set1_ps(-1.0f);
  const __m128 hi = _mm_set1_ps(1.0f);
  const size_t count = ch_sample_count * 6;
  for (size_t i = 0, phase = 0; i < count; i += 4, phase = (phase + 1) % 3) {
    const __m128 v = _mm_mul_ps(_mm_loadu_ps(&output[i]), w[phase]);
    _mm_storeu_ps(&output[i], _mm_min_ps(_mm_max_ps(v, lo), hi));
  }
}

inline void sequential_6_BE_to_interleaved_2_LE(float* output, const float* input,
                                                size_t ch_sample_count, const StereoFold& fold,
                                                float gain, uint32_t* non_finite_out = nullptr) {
  assert_true(ch_sample_count % 4 == 0);

  const __m128i byte_swap_shuffle =
      _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
  const __m128 center = _mm_set1_ps(fold.center);
  const __m128 lfe = _mm_set1_ps(fold.lfe);
  const __m128 surround = _mm_set1_ps(fold.surround);
  const __m128 scale = _mm_set1_ps(fold.scale * gain);
  const __m128 lo = _mm_set1_ps(-1.0f);
  const __m128 hi = _mm_set1_ps(1.0f);
  const __m128 abs_mask = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
  const __m128 inf_vec = _mm_set1_ps(std::numeric_limits<float>::infinity());
  auto sanitize_vec = [&](__m128 v) -> __m128 {
    const __m128 finite_mask =
        _mm_and_ps(_mm_cmpord_ps(v, v), _mm_cmplt_ps(_mm_and_ps(v, abs_mask), inf_vec));
    if (non_finite_out) {
      int bad = (~_mm_movemask_ps(finite_mask)) & 0xF;
      while (bad) {
        ++(*non_finite_out);
        bad &= bad - 1;
      }
    }
    return _mm_and_ps(v, finite_mask);
  };

  for (size_t sample = 0; sample < ch_sample_count; sample += 4) {
    // load 4 samples from 6 channels each
    __m128 fl = _mm_loadu_ps(&input[0 * ch_sample_count + sample]);
    __m128 fr = _mm_loadu_ps(&input[1 * ch_sample_count + sample]);
    __m128 fc = _mm_loadu_ps(&input[2 * ch_sample_count + sample]);
    __m128 lf = _mm_loadu_ps(&input[3 * ch_sample_count + sample]);
    __m128 bl = _mm_loadu_ps(&input[4 * ch_sample_count + sample]);
    __m128 br = _mm_loadu_ps(&input[5 * ch_sample_count + sample]);
    // byte swap and sanitize each channel before folding so one non-finite channel cannot poison both speakers
    fl = sanitize_vec(_mm_castsi128_ps(_mm_shuffle_epi8(_mm_castps_si128(fl), byte_swap_shuffle)));
    fr = sanitize_vec(_mm_castsi128_ps(_mm_shuffle_epi8(_mm_castps_si128(fr), byte_swap_shuffle)));
    fc = sanitize_vec(_mm_castsi128_ps(_mm_shuffle_epi8(_mm_castps_si128(fc), byte_swap_shuffle)));
    lf = sanitize_vec(_mm_castsi128_ps(_mm_shuffle_epi8(_mm_castps_si128(lf), byte_swap_shuffle)));
    bl = sanitize_vec(_mm_castsi128_ps(_mm_shuffle_epi8(_mm_castps_si128(bl), byte_swap_shuffle)));
    br = sanitize_vec(_mm_castsi128_ps(_mm_shuffle_epi8(_mm_castps_si128(br), byte_swap_shuffle)));

    // Center and LFE land on both sides.
    const __m128 mid = _mm_add_ps(_mm_mul_ps(fc, center), _mm_mul_ps(lf, lfe));
    __m128 left = _mm_mul_ps(_mm_add_ps(_mm_add_ps(fl, mid), _mm_mul_ps(bl, surround)), scale);
    __m128 right = _mm_mul_ps(_mm_add_ps(_mm_add_ps(fr, mid), _mm_mul_ps(br, surround)), scale);
    left = _mm_min_ps(_mm_max_ps(left, lo), hi);
    right = _mm_min_ps(_mm_max_ps(right, lo), hi);

    _mm_storeu_ps(&output[sample * 2], _mm_unpacklo_ps(left, right));
    _mm_storeu_ps(&output[(sample + 2) * 2], _mm_unpackhi_ps(left, right));
  }
}

// blur-nx (2026-11-13, #62 of Blur's docs/cpu-near-exact-50-1113.md, exact): sequential_6_BE_to_interleaved_2_LE for a
// frame whose channels 2-5 are all +-0 (StereoFrameGain's rest_silent): the fold adds only zeros to the front pair, so
// its result is front-left / front-right times the scale (a zero's sign aside, which the +0 mix it is added to drops),
// clamped the same way.
inline void front_2_of_6_BE_to_interleaved_2_LE(float* output, const float* input, size_t ch_sample_count,
                                                float scale, uint32_t* non_finite_out = nullptr) {
  assert_true(ch_sample_count % 4 == 0);
  const __m128i byte_swap_shuffle =
      _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
  const __m128 s = _mm_set1_ps(scale);
  const __m128 lo = _mm_set1_ps(-1.0f);
  const __m128 hi = _mm_set1_ps(1.0f);
  const __m128 abs_mask = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
  const __m128 inf_vec = _mm_set1_ps(std::numeric_limits<float>::infinity());
  auto sanitize_vec = [&](__m128 v) -> __m128 {
    const __m128 finite_mask =
        _mm_and_ps(_mm_cmpord_ps(v, v), _mm_cmplt_ps(_mm_and_ps(v, abs_mask), inf_vec));
    if (non_finite_out) {
      int bad = (~_mm_movemask_ps(finite_mask)) & 0xF;
      while (bad) {
        ++(*non_finite_out);
        bad &= bad - 1;
      }
    }
    return _mm_and_ps(v, finite_mask);
  };
  for (size_t sample = 0; sample < ch_sample_count; sample += 4) {
    __m128 fl = _mm_loadu_ps(&input[sample]);
    __m128 fr = _mm_loadu_ps(&input[ch_sample_count + sample]);
    fl = sanitize_vec(_mm_castsi128_ps(_mm_shuffle_epi8(_mm_castps_si128(fl), byte_swap_shuffle)));
    fr = sanitize_vec(_mm_castsi128_ps(_mm_shuffle_epi8(_mm_castps_si128(fr), byte_swap_shuffle)));
    const __m128 left = _mm_min_ps(_mm_max_ps(_mm_mul_ps(fl, s), lo), hi);
    const __m128 right = _mm_min_ps(_mm_max_ps(_mm_mul_ps(fr, s), lo), hi);
    _mm_storeu_ps(&output[sample * 2], _mm_unpacklo_ps(left, right));
    _mm_storeu_ps(&output[(sample + 2) * 2], _mm_unpackhi_ps(left, right));
  }
}
#else
inline void sequential_6_BE_to_interleaved_6_LE(float* output, const float* input,
                                                size_t ch_sample_count, const SurroundMix& mix,
                                                float gain) {
  const float w[6] = {
      gain, gain, mix.center * gain, mix.lfe * gain, mix.surround * gain, mix.surround * gain};
  for (size_t sample = 0; sample < ch_sample_count; sample++) {
    for (size_t channel = 0; channel < 6; channel++) {
      const float v = rex::byte_swap(input[channel * ch_sample_count + sample]) * w[channel];
      output[sample * 6 + channel] = std::clamp(v, -1.0f, 1.0f);
    }
  }
}

inline void sequential_6_BE_to_interleaved_2_LE(float* output, const float* input,
                                                size_t ch_sample_count, const StereoFold& fold,
                                                float gain, uint32_t* non_finite_out = nullptr) {
  // Default 5.1 channel mapping is fl, fr, fc, lf, bl, br
  // https://docs.microsoft.com/en-us/windows/win32/xaudio2/xaudio2-default-channel-mapping
  const float scale = fold.scale * gain;
  size_t sample = 0;
#if defined(__aarch64__)
  {  // port 457: four samples at a time, the rest below
    uint32x4_t bad = vdupq_n_u32(0);
    const float32x4_t center = vdupq_n_f32(fold.center), lfe = vdupq_n_f32(fold.lfe);
    const float32x4_t surround = vdupq_n_f32(fold.surround), k = vdupq_n_f32(scale);
    const float32x4_t lo = vdupq_n_f32(-1.0f), hi = vdupq_n_f32(1.0f);
    for (; sample + 4 <= ch_sample_count; sample += 4) {
      const float32x4_t fl = fold_neon::LoadSanitized(input + 0 * ch_sample_count + sample, bad);
      const float32x4_t fr = fold_neon::LoadSanitized(input + 1 * ch_sample_count + sample, bad);
      const float32x4_t fc = fold_neon::LoadSanitized(input + 2 * ch_sample_count + sample, bad);
      const float32x4_t lf = fold_neon::LoadSanitized(input + 3 * ch_sample_count + sample, bad);
      const float32x4_t bl = fold_neon::LoadSanitized(input + 4 * ch_sample_count + sample, bad);
      const float32x4_t br = fold_neon::LoadSanitized(input + 5 * ch_sample_count + sample, bad);
      const float32x4_t mid = vaddq_f32(vmulq_f32(fc, center), vmulq_f32(lf, lfe));
      float32x4x2_t out;
      out.val[0] = fold_neon::Clamp(vmulq_f32(vaddq_f32(vaddq_f32(fl, mid), vmulq_f32(bl, surround)), k), lo, hi);
      out.val[1] = fold_neon::Clamp(vmulq_f32(vaddq_f32(vaddq_f32(fr, mid), vmulq_f32(br, surround)), k), lo, hi);
      vst2q_f32(output + sample * 2, out);
    }
    if (non_finite_out)
      *non_finite_out += vaddvq_u32(bad);
  }
#endif
  for (; sample < ch_sample_count; sample++) {
    const float fl = sanitize_finite(rex::byte_swap(input[0 * ch_sample_count + sample]), non_finite_out);
    const float fr = sanitize_finite(rex::byte_swap(input[1 * ch_sample_count + sample]), non_finite_out);
    const float fc = sanitize_finite(rex::byte_swap(input[2 * ch_sample_count + sample]), non_finite_out);
    const float lf = sanitize_finite(rex::byte_swap(input[3 * ch_sample_count + sample]), non_finite_out);
    const float bl = sanitize_finite(rex::byte_swap(input[4 * ch_sample_count + sample]), non_finite_out);
    const float br = sanitize_finite(rex::byte_swap(input[5 * ch_sample_count + sample]), non_finite_out);
    // Center and LFE land on both sides.
    const float mid = fc * fold.center + lf * fold.lfe;
    output[sample * 2] = std::clamp((fl + mid + bl * fold.surround) * scale, -1.0f, 1.0f);
    output[sample * 2 + 1] = std::clamp((fr + mid + br * fold.surround) * scale, -1.0f, 1.0f);
  }
}

// blur-nx (2026-11-13, #62): the AMD64 branch's front_2_of_6_BE_to_interleaved_2_LE, as this branch clamps.
inline void front_2_of_6_BE_to_interleaved_2_LE(float* output, const float* input, size_t ch_sample_count,
                                                float scale, uint32_t* non_finite_out = nullptr) {
  size_t sample = 0;
#if defined(__aarch64__)
  {  // port 457: four samples at a time, the rest below
    uint32x4_t bad = vdupq_n_u32(0);
    const float32x4_t k = vdupq_n_f32(scale), lo = vdupq_n_f32(-1.0f), hi = vdupq_n_f32(1.0f);
    for (; sample + 4 <= ch_sample_count; sample += 4) {
      float32x4x2_t out;
      out.val[0] = fold_neon::Clamp(vmulq_f32(fold_neon::LoadSanitized(input + sample, bad), k), lo, hi);
      out.val[1] = fold_neon::Clamp(vmulq_f32(fold_neon::LoadSanitized(input + ch_sample_count + sample, bad), k), lo, hi);
      vst2q_f32(output + sample * 2, out);
    }
    if (non_finite_out)
      *non_finite_out += vaddvq_u32(bad);
  }
#endif
  for (; sample < ch_sample_count; sample++) {
    const float fl = sanitize_finite(rex::byte_swap(input[sample]), non_finite_out);
    const float fr = sanitize_finite(rex::byte_swap(input[ch_sample_count + sample]), non_finite_out);
    output[sample * 2] = std::clamp(fl * scale, -1.0f, 1.0f);
    output[sample * 2 + 1] = std::clamp(fr * scale, -1.0f, 1.0f);
  }
}
#endif

}  // namespace rex::audio::conversion

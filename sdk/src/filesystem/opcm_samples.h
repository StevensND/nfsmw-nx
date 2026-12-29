// Port 1478 (host code round, 2026-12-27): the last two loops of a NAME.opcm's read (opus_pcm.cpp), which every game with Opus music runs all
// the time: the decoded samples as 16 bits, and those as the game's bytes. Both went sample by sample and byte by byte with a test for each.
// Test: tools/tests/opcm_samples_test.cpp.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "opus_resample.h"

#if defined(__aarch64__) && !defined(REX_OPCM_NEON)
#include <arm_neon.h>
#define REX_OPCM_NEON
#endif

namespace rex::filesystem::opus_resample {

inline void ToS16(const float* in, int16_t* out, size_t count) {
#if defined(REX_OPCM_NEON)
  // Eight at a time. vrndiq: in the thread's rounding mode, as SampleToS16; a NaN goes through both limits and becomes 0, as there.
  const float32x4_t full = vdupq_n_f32(32768.0f), lowest = vdupq_n_f32(-32768.0f), highest = vdupq_n_f32(32767.0f);
  const auto four = [&](const float* p) {
    return vcvtq_s32_f32(vrndiq_f32(vminq_f32(vmaxq_f32(vmulq_f32(vld1q_f32(p), full), lowest), highest)));
  };
  for (; count >= 8; count -= 8, in += 8, out += 8) vst1q_s16(out, vmovn_high_s32(vmovn_s32(four(in)), four(in + 4)));
#endif
  for (; count; --count) *out++ = SampleToS16(*in++);
}

// `length` bytes from byte `skip` on of the samples' `have` bytes (even), the high byte of a sample first when `big`; zeroes behind them.
inline void CopySamples(const int16_t* samples, size_t have, size_t skip, bool big, uint8_t* out, size_t length) {
  const uint8_t* const src = reinterpret_cast<const uint8_t*>(samples);  // (every host of ours is little-endian)
  const size_t n = skip < have ? std::min(length, have - skip) : 0;
  if (!big) {
    if (n) std::memcpy(out, src + skip, n);
  } else {
    size_t i = 0;
    if ((skip & 1) && n) out[i++] = src[skip - 1];
    const uint8_t* from = src + skip + i;
#if defined(REX_OPCM_NEON)
    for (; i + 16 <= n; i += 16, from += 16) vst1q_u8(out + i, vrev16q_u8(vld1q_u8(from)));
#endif
    for (; i + 2 <= n; i += 2, from += 2) {
      uint16_t v;
      std::memcpy(&v, from, 2);
      v = uint16_t((v >> 8) | (v << 8));
      std::memcpy(out + i, &v, 2);
    }
    if (i < n) out[i] = from[1];
  }
  if (length > n) std::memset(out + n, 0, length - n);
}

}  // namespace rex::filesystem::opus_resample

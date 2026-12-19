// Port 607 (kanelynch-nx, de2a0c1, 2026-12-05): the .opcm resampler's inner loop (opus_pcm.cpp), in a header of its own so
// tools/opcm_resample_test.cpp checks the code the decoder runs against the loop it replaced, bit for bit.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace rex::filesystem::opus_resample {

constexpr int kHalf = 32;
constexpr int kTaps = 2 * kHalf;

// kanelynch-nx: the resampler's inner loop for CH channels (1, 2, 4, 6, 8), the channel count known to the compiler
// (the 4-8 channel music took a generic per-tap, per-channel loop: more than half the console's Opus cost). Two
// output frames are made side by side (two independent sums: the mono sum is one chain of 64 dependent adds).
// Every sum is the same products added in the same order as before, so the samples are bit for bit the same.
// Frames whose taps reach outside the decoded samples go to `edge(f, out)`.
template <int CH, typename F, typename Edge>
void ResampleFrames(const F& filt, const float* buf, int64_t have, int64_t base, uint64_t f0, uint64_t f1,
                    int16_t* out, Edge edge) {
  auto to16 = [](float v) -> int16_t {
    const float s = v * 32768.0f;
    return int16_t(std::lrint(std::clamp(s, -32768.0f, 32767.0f)));
  };
  // Frame f's coefficients and first input sample (relative to buf), and whether all its taps lie in buf.
  auto place = [&](uint64_t f, const float** h, int64_t* k0) {
    const uint64_t q = f * filt.M;
    *h = filt.h.data() + size_t(q % filt.L) * kTaps;
    *k0 = int64_t(q / filt.L) - kHalf + 1 + base;
    return *k0 >= 0 && *k0 + kTaps <= have;
  };
  uint64_t f = f0;
  while (f < f1) {
    const float* ha;
    int64_t ka;
    if (!place(f, &ha, &ka)) {
      edge(f, out);
      out += CH;
      ++f;
      continue;
    }
    const float* hb;
    int64_t kb;
    if (f + 1 < f1 && place(f + 1, &hb, &kb)) {
      const float* xa = buf + size_t(ka) * CH;
      const float* xb = buf + size_t(kb) * CH;
      float a[CH] = {}, b[CH] = {};
      for (int t = 0; t < kTaps; ++t)
        for (int c = 0; c < CH; ++c) {
          a[c] += ha[t] * xa[t * CH + c];
          b[c] += hb[t] * xb[t * CH + c];
        }
      for (int c = 0; c < CH; ++c) out[c] = to16(a[c]);
      for (int c = 0; c < CH; ++c) out[CH + c] = to16(b[c]);
      out += 2 * CH;
      f += 2;
      continue;
    }
    const float* xa = buf + size_t(ka) * CH;
    float a[CH] = {};
    for (int t = 0; t < kTaps; ++t)
      for (int c = 0; c < CH; ++c) a[c] += ha[t] * xa[t * CH + c];
    for (int c = 0; c < CH; ++c) out[c] = to16(a[c]);
    out += CH;
    ++f;
  }
}

}  // namespace rex::filesystem::opus_resample

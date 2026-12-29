// Port 952 (hydro-thunder-nx, 2026-12-15): renut_rcas, AMD FidelityFX FSR 1's RCAS (robust contrast adaptive sharpening) on its own at
// the scan-out, for a frame shown one to one (no upscale to sharpen). present.cpp's PlanScanOut turns the texel-load form of
// present_ps.hlsl (sampler index all ones) into the RCAS form (all ones but the lowest bit) when the rule below says so; the
// four floats of the push block the texel load does not read carry the source's last texel and RCAS's two numbers.
// The rules here are pure (tools/tests/rcas_rule_test.cpp); the shader's constants are checked by tools/tests/rcas_present_test.py.
#pragma once

#include <cmath>
#include <cstdint>

namespace banjo::renut_gpu {

constexpr uint32_t kPresentTexelLoadSampler = 0xFFFFFFFFu;  // present_ps.hlsl: one texel for each output pixel
constexpr uint32_t kPresentRcasSampler = 0xFFFFFFFEu;       // present_ps.hlsl: the same, sharpened

// RCAS's strength scale 2^-stops: 0 stops is the strongest (1), each stop halves it. The key's range is 0 to 2 (down to 1/4); a value
// outside it is held there, and a NaN is the key's default of 1 stop (1/2), so a bad toml never gives the shader a NaN or a weight
// that makes (1 - 4 w) zero.
inline float RcasScale(double stops) {
  if (!(stops == stops))
    stops = 1.0;
  if (stops < 0.0)
    stops = 0.0;
  if (stops > 2.0)
    stops = 2.0;
  return float(std::exp2(-stops));
}

// FSR's flat-area test value: a negative or NaN one (a bad toml) is zero, which never takes the early out.
inline float RcasFlat(float flat) {
  return flat >= 0.0f && flat < 1.0f ? flat : 0.0f;
}

// Whether the frame goes through RCAS: the key is on, the frame is shown one to one by the texel load, it is not a diagnostic view
// (image_gamma > 0 is banjo_renut_diag_show_texture's), the upscale filter is not FSR Full (2) nor FSR 3.1 (7, port 1341): their own
// RCAS already ran, and one that ran twice would oversharpen; and the source has pixels.
constexpr bool RcasApplies(bool key_on, uint32_t sampler_index, bool diagnostic_view, int upscale_filter, uint32_t src_w,
                           uint32_t src_h) {
  return key_on && sampler_index == kPresentTexelLoadSampler && !diagnostic_view && upscale_filter != 2 &&
         upscale_filter != 7 && src_w >= 1 && src_h >= 1;
}

}  // namespace banjo::renut_gpu

// Port 1210 (fh1-nx, KazekiKitten, GPL-3.0-or-later, 2026-12-26; its fh1_dk_lsfg_olas.h and fh1_dk_lsfg.cpp): LSFG's light
// form (renut_lsfg_light): 33 of the chain's 100 dispatches, and the generated frame drawn by one fragment shader straight
// into the swap image.
//
// What the light form leaves out:
//   - "generate": the chain's last pass, which blends the two real frames along the motion field. The present thread draws
//     that blend itself into the swap image, so neither the pass nor the copy of its image is needed.
//   - every "delta" pass: a second motion field and its blend weights for what one frame covers and the other does not.
//     Two thirds of the network's texels.
//   - the motion search's coarsest levels ("alpha" and "gamma" of the first steps). The first step kept starts from an
//     image nothing writes: zero, no motion, which is what the graph gives its own coarsest step. The cells of the first
//     kept step cover 64 pixels of the frame whatever the flow scale.
// The generated frame is NOT the upstream chain's. fh1-nx measured it against the real middle frame of three recordings
// (720p, both networks): PSNR and SSIM a little above the whole chain's (+0.05 to +0.18 dB), clearly worse without
// "beta" too, which is why that one stays. Its author's console (their pull request 27; handheld at 460 MHz, performance
// at a quarter): 2.2 to 2.6 ms of GPU a real frame; the whole chain took 5.13 on this base's (port 902, handheld 720p).
//
// The peer took the motion field's image by its place ("the third binding of the last dispatch"). Here the plan is refused
// unless the graph is the one this was made for, piece by piece (MakePlan): the whole chain runs then, as without the key.
//
// No deko3d here: tools/tests/lsfg_light_test.cpp builds it on the PC with lsfg-deko3d's own graph.
#pragma once

#include "renut_engine/gpu/backend/lsfg_order.h"

#include <lsfg/common/image_graph.hpp>
#include <lsfg/common/shader_set.hpp>

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace renut::gpu::lsfg_light {

struct Plan {
  lsfg_order::Skip skip;   // by dispatch: 1 not run
  uint32_t kept = 0;       // dispatches that run
  uint32_t motion = 0;     // the graph's image of the motion field (xy towards the frame before, zw towards the new one)
  const char *why = "";    // when refused
};

// The motion search's steps left out at a flow scale of numerator / denominator: two at the full size, three at a half,
// four at a quarter, so that the first one kept has cells of the same size on the screen. A fraction between two of them
// (port 1112's) takes the lower number: a step more than needed, never one less.
constexpr uint32_t StepsLeftOut(uint32_t numerator, uint32_t denominator) {
  if (numerator == 0)
    numerator = 1;
  return uint64_t(denominator) >= 4ull * numerator ? 4u : uint64_t(denominator) >= 2ull * numerator ? 3u : 2u;
}

inline std::string_view PassName(const ::lsfg::graph::Graph &g, uint32_t dispatch) {
  const auto slots = ::lsfg::shaders::chain_slots();
  const uint32_t slot = dispatch < g.dispatches.size() ? g.dispatches[dispatch].slot : ~0u;
  return slot < slots.size() ? slots[slot].name : std::string_view{};
}

// What runs, and where the motion field is. false: this graph is not the one the light form was made for (out.why).
[[gnu::cold]] inline bool MakePlan(const ::lsfg::graph::Graph &g, Plan &out) {
  out = Plan{};
  const auto refuse = [&](const char *why) {
    out = Plan{};
    out.why = why;
    return false;
  };
  const uint32_t n = uint32_t(g.dispatches.size());
  if (g.config.generated_frames != 1 || n < 2)
    return refuse("not a chain of one generated frame");
  // The last pass and its inputs: the frame before, the new one, the motion field.
  const uint32_t last = n - 1;
  if (PassName(g, last) != "generate" || g.dispatches[last].variant_count != ::lsfg::graph::history_image_count)
    return refuse("its last pass is not the blend this knows");
  const uint32_t steps_out = StepsLeftOut(g.config.flow_numerator, g.config.flow_denominator);
  int32_t alpha = -1, gamma = -1, motion_pass = -1;
  uint32_t coarse_result = ~0u;  // the last left-out step's motion: what the first kept step starts from
  out.skip.assign(n, 0);
  for (uint32_t d = 0; d < n; ++d) {
    const std::string_view name = PassName(g, d);
    if (name.empty())
      return refuse("a pass without a name");
    alpha += name == "alpha.0";
    gamma += name == "gamma.0";
    const bool left_out = name == "generate" || name.starts_with("delta") ||
                          (name.starts_with("alpha") && alpha < int32_t(steps_out)) ||
                          (name.starts_with("gamma") && gamma < int32_t(steps_out));
    out.skip[d] = left_out;
    out.kept += !left_out;
    if (name == "gamma.4") {
      lsfg_order::Access a;
      if (!lsfg_order::AccessOf(g, d, 0, a) || a.write_count != 1)
        return refuse("a motion step with other outputs");
      if (left_out)
        coarse_result = a.writes[0];
      else {
        motion_pass = int32_t(d);
        out.motion = a.writes[0];
      }
    }
  }
  if (alpha != gamma || alpha < int32_t(steps_out) || motion_pass < 0 || coarse_result == ~0u)
    return refuse("a motion search of another depth");
  for (uint32_t phase = 0; phase < ::lsfg::graph::history_image_count; ++phase) {
    lsfg_order::Access a;
    if (!lsfg_order::AccessOf(g, last, phase, a) || a.read_count < 3 || a.reads[0] != 1u - phase || a.reads[1] != phase ||
        a.reads[2] != out.motion)
      return refuse("the blend's inputs are others");
  }
  // Every image a kept pass samples is one a kept pass stores (in this frame or an earlier one) or nothing stores (the real
  // frames, the constant black), but for the start of the first kept step, which stays zero. The motion field and the
  // new frame's image are read by no kept pass, so each frame's motion may go into an image of its own.
  std::vector<uint8_t> kept_store(g.images.size(), 0), left_out_store(g.images.size(), 0);
  const auto each = [&](const auto &use) {
    for (uint32_t d = 0; d < n; ++d)
      for (uint32_t v = 0; v < g.dispatches[d].variant_count; ++v) {
        lsfg_order::Access a;
        if (!lsfg_order::AccessOf(g, d, v, a) || !use(d, a))
          return false;
      }
    return true;
  };
  if (!each([&](uint32_t d, const lsfg_order::Access &a) {
        for (uint32_t i = 0; i < a.write_count; ++i)
          (out.skip[d] ? left_out_store : kept_store)[a.writes[i]] = 1;
        return true;
      }))
    return refuse("its tables cannot be read");
  if (!each([&](uint32_t d, const lsfg_order::Access &a) {
        if (out.skip[d])
          return true;
        for (uint32_t i = 0; i < a.read_count; ++i) {
          const uint32_t image = a.reads[i];
          if (image == out.motion || (left_out_store[image] && !kept_store[image] && image != coarse_result))
            return false;
        }
        return true;
      }))
    return refuse("a pass that stays reads what one left out makes");
  if (kept_store[coarse_result])
    return refuse("the first step's start is written");
  return true;
}

// The blend's constants (lsfg_light_ps): 1 / the target's size, and the motion's unit over the generator's size.
inline std::array<float, 4> Constants(const ::lsfg::graph::Config &config, uint32_t target_w, uint32_t target_h,
                                      uint32_t generator_w, uint32_t generator_h) {
  const float scale = ::lsfg::graph::constant_buffer(1, config).resolution_inverse_scale;
  return {1.0f / float(target_w), 1.0f / float(target_h), scale / float(generator_w), scale / float(generator_h)};
}

}  // namespace renut::gpu::lsfg_light

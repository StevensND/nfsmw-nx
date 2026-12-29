// Port 1531: how a depth resolve is drawn (render/draw.cpp ResolveDepth): which pipeline, and with it which framebuffer. The two must
// agree on the number of targets: a pipeline of one target in the framebuffer of the float and its words would leave the words'
// blend and mask to whatever was bound before. tools/tests/depth_resolve_form_test.cpp.
#pragma once

namespace renut::gpu {

enum class DepthResolveForm {
  Words,       // the float and the guest's words
  Masked,      // the same shader, the words not written
  Float,       // the float-only shader (sasrt-nx; port 1290 multisampled), the words bound and not written
  FloatAlone,  // the float-only shader into the framebuffer of the float alone (dmc_devil-nx; port 1531 multisampled)
};

struct DepthResolveHas {
  bool masked = false, float_only = false, one_target = false;  // the pipelines made for this source's sample count
};

// 'words': something reads them. 'float_on': sasrt_gpu_depth_resolve_float_ps (and its A/B). 'one_on': the form of one target is
// wanted for this sample count. 'slice': a layer's own framebuffer is bound, which has both targets.
constexpr DepthResolveForm DepthResolveFormOf(bool words, const DepthResolveHas &has, bool float_on, bool one_on, bool slice) {
  if (words || !has.masked)
    return DepthResolveForm::Words;
  if (!float_on || !has.float_only)
    return DepthResolveForm::Masked;
  return one_on && has.one_target && !slice ? DepthResolveForm::FloatAlone : DepthResolveForm::Float;
}

}  // namespace renut::gpu

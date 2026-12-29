#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=1
// Port 1341 (2026-12-27): our form of FSR 3.1, pass 3 (a quarter, then an eighth of the scene's size): AMD's
// shading_change_pyramid, its next levels: the mean of 2x2. AMD FidelityFX Super Resolution 3.1, MIT.
//#include "fsr3_common.glsli"
layout(binding = 0) uniform sampler2D t_gap;  // linear: at the corner of four, their mean
layout(location = 0) out vec2 o_gap;  // rg16f

void main()
{
    o_gap = textureLod(t_gap, (floor(gl_FragCoord.xy) * 2.0 + 1.0) / vec2(textureSize(t_gap, 0)), 0.0).xy;
}

#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=4
// Port 1341 (2026-12-27): our form of FSR 3.1, pass 4 (half the scene's size), AMD's shading_change: the greatest of the three
// levels, each times its sign's mean: a change of light keeps its sign over a place, noise does not. Beside it four pixels' farthest
// depths, their mean (AMD's farthest_depth_mip1, for pass 7). AMD FidelityFX Super
// Resolution 3.1, MIT.
//#include "fsr3_common.glsli"
layout(binding = 0) uniform sampler2D t_gap;
layout(binding = 1) uniform sampler2D t_gap4;
layout(binding = 2) uniform sampler2D t_gap8;
layout(binding = 3) uniform sampler2D t_mvz;  // point
layout(location = 0) out vec2 o_change;  // rg16f: the change, the depth in 20 metres

void main()
{
    vec2 h = gl_FragCoord.xy + jit.xy * 0.5;
    vec2 a = textureLod(t_gap, h * k2.xy, 0.0).xy, b = textureLod(t_gap4, h * 0.5 * k2.zw, 0.0).xy, c = textureLod(t_gap8, h * 0.25 * k1.xz, 0.0).xy;
    vec4 far = textureGather(t_mvz, (floor(gl_FragCoord.xy) * 2.0 + 1.0) * lr.zw, 3);
    o_change = vec2(max(abs(a.x * a.y), max(abs(b.x * b.y), abs(c.x * c.y))), dot(far, vec4(0.25)) * dep.z);
}

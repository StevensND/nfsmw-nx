#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=3
// Port 1341 (2026-12-27): our form of FSR 3.1, pass 1 (the scene's size), AMD's prepare_inputs: the nearest depth of the 3x3 with
// its motion, the farthest, the colour as YCoCg, the luma as AMD weighs it. (That depth carried to where its surface was the frame
// before, the rest of AMD's pass: fsr3_moved_cs.) The algorithm is AMD's FidelityFX Super Resolution 3.1 (MIT, Copyright (C) 2024
// Advanced Micro Devices, Inc.: THIRD_PARTY_NOTICES.md).
// Port 1990: this is fsr3_prepare_ps and one target more, the luma's logarithm for fsr3_change_half_ps.
//#include "fsr3_common.glsli"
layout(binding = 0) uniform sampler2D t_depth;
layout(binding = 1) uniform sampler2D t_color;
layout(binding = 2) uniform sampler2D t_motion;  // fsr3_object_ps's: the draws that move by themselves (w 0: none here)
layout(location = 0) out vec4 o_mvz;   // rgba16f: the motion (uv, to the frame before), the nearest and the farthest view depth of the 3x3
layout(location = 1) out vec4 o_ycc;   // rgb10a2
layout(location = 2) out vec4 o_luma;  // r16f
layout(location = 3) out vec4 o_tone;  // r16f: its logarithm, turned round, a fourteenth of it, less 0.2 (-0.2 to 0.8)

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    // Each depth's bits with its place in the lowest four: one unsigned minimum finds both. (dep.y > 0, a depth that grows
    // towards the viewer: the bits turned round.) The places are numbered in AMD's order, the pixel itself first: on flat ground a
    // row has one depth, and which of three equals is taken says whose motion the pixel gets.
    uint turn = dep.y > 0.0 ? 0x7FFFFFF0u : 0u;
    vec2 g = vec2(p) * lr.zw;
    vec4 ga = textureGather(t_depth, g), gb = textureGather(t_depth, g + lr.zw);
    uvec4 a = ((floatBitsToUint(ga) ^ turn) & ~15u) | uvec4(4, 0, 3, 7);  // (-1,0) (0,0) (0,-1) (-1,-1)
    uvec4 b = ((floatBitsToUint(gb) ^ turn) & ~15u) | uvec4(2, 6, 1, 0);  // (0,1) (1,1) (1,0) (0,0)
    // (a fetch outside the picture is 0, the nearest or the farthest there is: held to its edge)
    ivec2 top = ivec2(lr.xy) - 1;
    uint c = ((floatBitsToUint(texelFetch(t_depth, ivec2(min(p.x + 1, top.x), max(p.y - 1, 0)), 0).x) ^ turn) & ~15u) | 8u;  // (1,-1)
    uint d = ((floatBitsToUint(texelFetch(t_depth, ivec2(max(p.x - 1, 0), min(p.y + 1, top.y)), 0).x) ^ turn) & ~15u) | 5u;  // (-1,1)
    uvec2 m2 = min(min(a.xy, a.zw), min(b.xy, b.zw));
    uint m = min(min(m2.x, m2.y), min(c, d));
    uvec2 f2 = max(max(a.xy, a.zw), max(b.xy, b.zw));
    uint far = (max(max(f2.x, f2.y), max(c, d)) & ~15u) ^ turn;
    ivec2 q = clamp(p + ivec2((uvec2(0x22059u, 0x2925u) >> (2u * (m & 15u))) & 3u) - 1, ivec2(0), top);  // (two bits a place: x + 1, y + 1)
    float dn = uintBitsToFloat((m & ~15u) ^ turn), z = dep.y / (dn - dep.x);
    vec4 h = vec4((vec2(q) + 0.5 - jit.xy) * lr.zw, dn, 1.0);
    vec2 mv = vec2(dot(cam0, h), dot(cam1, h)) / dot(cam2, h) - h.xy;
    if (dep.w != 0.0) {
        // (of the depth that is there now: a thing drawn later may be in front)
        vec4 own = texelFetch(t_motion, q, 0);
        float at = dn > 0.5 ? dn - 1.0 : dn;
        if (own.w > 0.0 && abs(own.z - at) <= abs(at) * 0.002 + 1e-6)
            mv = own.xy;
    }
    z = min(z, 65504.0);
    o_mvz = vec4(mv, z, min(dep.y / (uintBitsToFloat(far) - dep.x), 65504.0));
    vec3 t = texelFetch(t_color, p, 0).rgb;
    o_ycc = vec4(0.25 * t.r + 0.5 * t.g + 0.25 * t.b, 0.5 * t.r - 0.5 * t.b + 0.5,
                 -0.25 * t.r + 0.5 * t.g - 0.25 * t.b + 0.5, 0.0);
    float l = dot(t, vec3(0.2125999927520751953125, 0.715200006961822509765625, 0.072200000286102294921875));
    o_luma = vec4(l);
    o_tone = vec4(log2(max(l, 6.1e-5)) * (-1.0 / 14.0) - 0.2);  // (0 at a luma of 0.14: a half is the finest there)
}

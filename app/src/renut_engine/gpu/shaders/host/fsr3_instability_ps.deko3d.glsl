#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=4
// Port 1341 (2026-12-27): our form of FSR 3.1, pass 6 (the scene's size), AMD's luma_instability: a luma that came back to a value it
// had some frames ago flickers with the jitter, and its history is held less to the new picture's colours. It reads pass 5's
// result at the jittered place, between the pixels: in pass 5 itself, at the pixel, it left a pale rim on what moves. AMD
// FidelityFX Super Resolution 3.1, MIT.
//#include "fsr3_common.glsli"
layout(binding = 0) uniform sampler2D t_mvz;  // point
layout(binding = 1) uniform sampler2D t_sig;
layout(binding = 2) uniform sampler2D t_luma;
layout(binding = 3) uniform sampler2D t_hist_before;
layout(location = 0) out vec4 o_li;    // r8
layout(location = 1) out vec4 o_hist;  // rgba8: the luma of the last frames

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec2 uv = gl_FragCoord.xy * lr.zw, mv = texelFetch(t_mvz, p, 0).xy, at = uv + jit.xy * lr.zw, pu = uv + jit.zw * lr.zw + mv;
    vec4 m = textureLod(t_sig, at, 0.0);
    float li = 0.0;
    o_hist = vec4(0.0);
    vec2 n = abs(pu - 0.5);
    if (max(n.x, n.y) <= 0.5 && m.w > 0.9) {
        float l = textureLod(t_luma, at, 0.0).x;
        vec4 h = textureLod(t_hist_before, pu, 0.0), d = l - h;
        o_hist = vec4(l, h.xyz);
        d *= sign(d.x);
        if (h.z != 0.0 && ((d.y > 0.0 && d.y < d.x) || (d.z > 0.0 && d.z < d.x) || (d.w > 0.0 && d.w < d.x)))
            li = clamp(1.0 - length(mv * vec2(3840.0, 2160.0)) * 0.05, 0.0, 1.0) * (1.0 - m.x) * (1.0 - m.y) * (1.0 - m.z);
    }
    o_li = vec4(li);
}

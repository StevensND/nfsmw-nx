#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=1
// Port 1341 (2026-12-27): our form of FSR 3.1, pass 8 (the output's size): AMD's RCAS with its noise term and the
// peers' adaptive form (none on an edge that is steep from top to bottom only: fsr3_rcas_adapt_cs), drawn straight into the
// target the HUD is drawn over (no copy after it). The luma alone is sharpened. How far it may go is AMD's rule: no colour of
// the four neighbours is driven past 0 or 1, by the darkest and the brightest of their three colours (by the luma alone a dark
// pole before a blue sky gets a pale edge). Where the picture moves (the history's alpha) the share is smaller: there the
// original's makes up for the blur of its bilinear history, which ours has not. AMD FidelityFX Super Resolution 3.1, MIT.
//#include "fsr3_common.glsli"
layout(binding = 0) uniform sampler2D t_c;  // point; Y Co Cg, chroma + 0.5
layout(location = 0) out vec4 o;

float mn4(vec4 v) { return min(min(v.x, v.y), min(v.z, v.w)); }
float mx4(vec4 v) { return max(max(v.x, v.y), max(v.z, v.w)); }

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 e = texelFetch(t_c, p, 0);
    vec3 a0 = texelFetchOffset(t_c, p, 0, ivec2(0, -1)).xyz, a1 = texelFetchOffset(t_c, p, 0, ivec2(0, 1)).xyz;
    vec3 a2 = texelFetchOffset(t_c, p, 0, ivec2(-1, 0)).xyz, a3 = texelFetchOffset(t_c, p, 0, ivec2(1, 0)).xyz;
    vec4 L = vec4(a0.x, a1.x, a2.x, a3.x), co = abs(vec4(a0.y, a1.y, a2.y, a3.y) - 0.5), cg = vec4(a0.z, a1.z, a2.z, a3.z) - 0.5;
    vec4 rb = L - cg, bright = max(L + cg, rb + co), dark = min(L + cg, rb - co);  // (green; red and blue)
    float l = e.x, mn = mn4(L), mx = mx4(L);
    float lobe = clamp(0.25 * min(mn4(dark) / mx4(dark), (1.0 - mx4(bright)) / (1.0 - mn4(bright))), 0.0, 0.1875);
    lobe *= min(k1.y * (1.0 + 0.3143 * e.a), 1.1);
    float ln = min(mn, l), lx = max(mx, l);
    vec4 g = abs(L - l); float v = g.x + g.y, w = g.z + g.w;
    float s = (L.x + L.y) + (L.z + L.w);
    lobe *= 1.0 - 0.5 * clamp(abs(0.25 * s - l) / (lx - ln), 0.0, 1.0);
    float keep = clamp((v - w) / (v + w + 1e-6) * 4.0, 0.0, 1.0);
    float k = lobe / (1.0 - 4.0 * lobe) * (1.0 - keep);
    vec3 r = vec3(l + (4.0 * l - s) * k, e.yz);
    r.yz -= 0.5; float a = r.x - r.z;
    o = vec4(a + r.y, r.x + r.z, a - r.y, 1.0);
}

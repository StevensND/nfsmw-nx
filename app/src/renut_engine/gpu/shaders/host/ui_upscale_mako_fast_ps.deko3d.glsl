#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=1
// The user (2026-12-18, "I want it to be as cheap as FSR 1 full at minimum ... do all 4 on by default"): MAKO Scaler's fast
// form for the deko3d back end, by hand (tools/deko3d_host_shader.py takes this file in place of
// ui_upscale_mako_fast_ps.hlsl's chain; the PC back ends keep the HLSL). ui_upscale_mako_ps.hlsl's filter (MAKO's
// spatial_scaling.comp, github.com/eugeniosegala/MAKO, GPL-3.0-or-later) with:
//  - the source a BOUND texture (binding 0; render/ui_scale.cpp binds it with record::BindFragmentTextures, its handle
//    carrying the linear clamp sampler): uam's short TEXS / TLDS forms, where the bindless ones wanted moves before each of
//    the twelve loads;
//  - the middle tap of the nine (the two inner lobes of each axis folded into one bilinear sample) worked out from the four
//    texels the filter loads anyway: eight samples instead of nine, the same weights (without the texture unit's 8-bit
//    weight steps);
//  - the flat test (renut_mako_flat, param1; 0 never): where the 2x2 texels' range in R, G and B is below it, the
//    bilinear sample of those four, as FSR 1's renut_fsr_flat does. MAKO's result there lies within the range of those
//    texels widened by its bounded sharpening (at most 1.8 times the range), so the two differ by less than twice the
//    threshold, nearly always far less (NOT exact: off with 0);
//  - the colour arithmetic in FP32: 304 instructions and 53 registers (the plain port: 316 and 72). Its FP16 form,
//    ui_upscale_mako_fp16_ps.deko3d.glsl (renut_mako_fp16, the default), sums the eight samples in packed halves through uam
//    patch 19 (TEXS.F16): 292 and 48. Without that patch the packs cost two instructions a sample (356). (Counted with uam's
//    raw output, NOPs left out; the flat test's early exit is about 40.)
//   scale      1 / the source's size        param0  the sharpness, 0 to 1 (renut_mako_sharpness)
//   translate  the source's size            param1  the flat threshold (renut_mako_flat)

layout(std140, binding = 5) uniform type_ConstantBuffer_UtilityPush
{
    vec2 scale;
    vec2 translate;
    uint textureIndex;
    uint samplerIndex;
    float param0;
    float param1;
} g_Push;

layout(binding = 0) uniform sampler2D dk_src;

layout(location = 0) in vec2 in_var_TEXCOORD0;
layout(location = 0) out vec4 out_var_SV_Target0;

float makoLuma(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// MAKO's sharpenedCubicWeights (tension 0.8) for the taps at -1, 0, 1, 2.
vec4 makoCubicWeights(float f)
{
    const float t = 0.8;
    float f2 = f * f;
    float f3 = f2 * f;
    return vec4(t * (-f + 2.0 * f2 - f3),
                1.0 + (t - 3.0) * f2 + (2.0 - t) * f3,
                t * f + (3.0 - 2.0 * t) * f2 + (t - 2.0) * f3,
                t * (-f2 + f3));
}

void main()
{
    vec2 sourceSize = g_Push.translate;
    vec2 inv = g_Push.scale;
    vec2 pos = in_var_TEXCOORD0 * sourceSize - 0.5;
    vec2 bf = floor(pos);
    vec2 fr = pos - bf;
    ivec2 b = ivec2(bf);
    ivec2 mx = ivec2(sourceSize) - 1;
    ivec2 c0 = clamp(b, ivec2(0), mx);
    ivec2 c1 = clamp(b + 1, ivec2(0), mx);
    vec4 t00 = texelFetch(dk_src, c0, 0);
    vec4 t10 = texelFetch(dk_src, ivec2(c1.x, c0.y), 0);
    vec4 t01 = texelFetch(dk_src, ivec2(c0.x, c1.y), 0);
    vec4 t11 = texelFetch(dk_src, c1, 0);
    vec4 lmin = min(min(t00, t10), min(t01, t11));
    vec4 lmax = max(max(t00, t10), max(t01, t11));
    vec4 bilinear = mix(mix(t00, t10, fr.x), mix(t01, t11, fr.x), fr.y);
    vec3 range = lmax.rgb - lmin.rgb;
    if (max(max(range.r, range.g), range.b) < g_Push.param1) {
        out_var_SV_Target0 = bilinear;
        return;
    }

    vec4 wx = makoCubicWeights(fr.x);
    vec4 wy = makoCubicWeights(fr.y);
    float hw1 = wx.y + wx.z;  // 1 + 0.8 f (1 - f): at least 1
    float vw1 = wy.y + wy.z;
    float tx = wx.z / hw1;
    float ty = wy.z / vw1;
    // The middle tap: the bilinear sample at (b + tx, b + ty), from the four texels.
    vec4 centre = mix(mix(t00, t10, tx), mix(t01, t11, tx), ty);
    vec3 hc = (vec3(bf.x - 1.0, bf.x + tx, bf.x + 2.0) + 0.5) * inv.x;
    vec3 vc = (vec3(bf.y - 1.0, bf.y + ty, bf.y + 2.0) + 0.5) * inv.y;
    vec4 rec = centre * (hw1 * vw1);
    rec += textureLod(dk_src, vec2(hc.x, vc.x), 0.0) * (wx.x * wy.x);
    rec += textureLod(dk_src, vec2(hc.y, vc.x), 0.0) * (hw1 * wy.x);
    rec += textureLod(dk_src, vec2(hc.z, vc.x), 0.0) * (wx.w * wy.x);
    rec += textureLod(dk_src, vec2(hc.x, vc.y), 0.0) * (wx.x * vw1);
    rec += textureLod(dk_src, vec2(hc.z, vc.y), 0.0) * (wx.w * vw1);
    rec += textureLod(dk_src, vec2(hc.x, vc.z), 0.0) * (wx.x * wy.w);
    rec += textureLod(dk_src, vec2(hc.y, vc.z), 0.0) * (hw1 * wy.w);
    rec += textureLod(dk_src, vec2(hc.z, vc.z), 0.0) * (wx.w * wy.w);
    rec = clamp(rec, lmin, lmax);

    float l00 = makoLuma(t00.rgb);
    float l10 = makoLuma(t10.rgb);
    float l01 = makoLuma(t01.rgb);
    float l11 = makoLuma(t11.rgb);
    float contrast = max(max(l00, l10), max(l01, l11)) - min(min(l00, l10), min(l01, l11));
    float ringingRisk = smoothstep(0.06, 0.30, contrast);
    vec3 baseColor = mix(rec.rgb, bilinear.rgb, ringingRisk * 0.22);
    vec3 localAverage = 0.25 * (t00.rgb + t10.rgb + t01.rgb + t11.rgb);
    float horizontalEdge = abs(l10 - l00) + abs(l11 - l01);
    float verticalEdge = abs(l01 - l00) + abs(l11 - l10);
    float confidence = abs(horizontalEdge - verticalEdge) / (horizontalEdge + verticalEdge + 0.0001);
    float gain = 3.0 * g_Push.param0 * mix(0.18, 0.32, confidence) * mix(1.0, 0.55, ringingRisk);
    vec3 sharpened = baseColor + (baseColor - localAverage) * gain;
    float envelope = 3.0 * (0.02 + contrast * 0.08);
    sharpened = clamp(sharpened, lmin.rgb - envelope, lmax.rgb + envelope);
    out_var_SV_Target0 = vec4(max(sharpened, 0.0), clamp(rec.a, 0.0, 1.0));
}

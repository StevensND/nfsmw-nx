#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=1
// The user (2026-12-18: "do all 4 on by default", then "yeah write the uam patch"): MAKO Scaler's FP16 form for the deko3d
// back end (renut_mako_fp16, on; the PC back ends take ui_upscale_mako_fp16_ps.hlsl, the fast form's HLSL). It is
// ui_upscale_mako_fast_ps.deko3d.glsl (the source bound, the middle tap from the four loads, the flat test) with the eight
// samples summed in packed halves: each textureLod's PACKs make it a TEXS.F16 (uam patch 19, app/thirdparty/uam/PATCHES.md:
// red and green in one register, blue and alpha in another, no conversion), one HMUL2 / HFMA2 per pair and tap; the sum back
// to f32 for MAKO's clamps (the Tegra X1 has no half min / max) and the middle tap added there. uam: 292 instructions and 48
// registers, against the FP32 fast form's 304 and 53 and the plain port's 316 and 72 (without patch 19 this file is 356).
// Halves carry 11 bits of mantissa: an 8-bit source's taps exactly, their weighted sum to about 1/2048 of its size.
// MAKO: github.com/eugeniosegala/MAKO, engine/mako-render/src/shaders/spatial_scaling.comp, GPL-3.0-or-later.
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

// dk_h2op(ctl, a, b, c): one HADD2 / HMUL2 / HFMA2 on two halves packed in a uint (uam patch 15; fsr_easu_ps.deko3d.glsl)
#define H2_ADD 0u
#define H2_MUL 1u
#define H2_FMA 2u
#define H2_F32 1u
#define H2_YY 3u
#define H2_SWA(s) ((s) << 2)
#define H2_SWB(s) ((s) << 4)
#define H2_OUTF 16384u
#define H2_PACK 32768u
#define FU(x) floatBitsToUint(x)
#define UF(x) uintBitsToFloat(x)
float h2x(uint p) { return UF(dk_h2op(H2_ADD | H2_OUTF, p, 0u, 0u)); }
float h2y(uint p) { return UF(dk_h2op(H2_ADD | H2_OUTF | H2_SWA(H2_YY), p, 0u, 0u)); }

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
    uint rg = 0u, ba = 0u;
    { vec4 s = textureLod(dk_src, vec2(hc.x, vc.x), 0.0); uint prg = dk_h2op(H2_PACK, FU(s.r), FU(s.g), 0u), pba = dk_h2op(H2_PACK, FU(s.b), FU(s.a), 0u);
      rg = dk_h2op(H2_MUL | H2_SWB(H2_F32), prg, FU(wx.x * wy.x), 0u); ba = dk_h2op(H2_MUL | H2_SWB(H2_F32), pba, FU(wx.x * wy.x), 0u); }
    { vec4 s = textureLod(dk_src, vec2(hc.y, vc.x), 0.0); uint prg = dk_h2op(H2_PACK, FU(s.r), FU(s.g), 0u), pba = dk_h2op(H2_PACK, FU(s.b), FU(s.a), 0u);
      rg = dk_h2op(H2_FMA | H2_SWB(H2_F32), prg, FU(hw1 * wy.x), rg); ba = dk_h2op(H2_FMA | H2_SWB(H2_F32), pba, FU(hw1 * wy.x), ba); }
    { vec4 s = textureLod(dk_src, vec2(hc.z, vc.x), 0.0); uint prg = dk_h2op(H2_PACK, FU(s.r), FU(s.g), 0u), pba = dk_h2op(H2_PACK, FU(s.b), FU(s.a), 0u);
      rg = dk_h2op(H2_FMA | H2_SWB(H2_F32), prg, FU(wx.w * wy.x), rg); ba = dk_h2op(H2_FMA | H2_SWB(H2_F32), pba, FU(wx.w * wy.x), ba); }
    { vec4 s = textureLod(dk_src, vec2(hc.x, vc.y), 0.0); uint prg = dk_h2op(H2_PACK, FU(s.r), FU(s.g), 0u), pba = dk_h2op(H2_PACK, FU(s.b), FU(s.a), 0u);
      rg = dk_h2op(H2_FMA | H2_SWB(H2_F32), prg, FU(wx.x * vw1), rg); ba = dk_h2op(H2_FMA | H2_SWB(H2_F32), pba, FU(wx.x * vw1), ba); }
    { vec4 s = textureLod(dk_src, vec2(hc.z, vc.y), 0.0); uint prg = dk_h2op(H2_PACK, FU(s.r), FU(s.g), 0u), pba = dk_h2op(H2_PACK, FU(s.b), FU(s.a), 0u);
      rg = dk_h2op(H2_FMA | H2_SWB(H2_F32), prg, FU(wx.w * vw1), rg); ba = dk_h2op(H2_FMA | H2_SWB(H2_F32), pba, FU(wx.w * vw1), ba); }
    { vec4 s = textureLod(dk_src, vec2(hc.x, vc.z), 0.0); uint prg = dk_h2op(H2_PACK, FU(s.r), FU(s.g), 0u), pba = dk_h2op(H2_PACK, FU(s.b), FU(s.a), 0u);
      rg = dk_h2op(H2_FMA | H2_SWB(H2_F32), prg, FU(wx.x * wy.w), rg); ba = dk_h2op(H2_FMA | H2_SWB(H2_F32), pba, FU(wx.x * wy.w), ba); }
    { vec4 s = textureLod(dk_src, vec2(hc.y, vc.z), 0.0); uint prg = dk_h2op(H2_PACK, FU(s.r), FU(s.g), 0u), pba = dk_h2op(H2_PACK, FU(s.b), FU(s.a), 0u);
      rg = dk_h2op(H2_FMA | H2_SWB(H2_F32), prg, FU(hw1 * wy.w), rg); ba = dk_h2op(H2_FMA | H2_SWB(H2_F32), pba, FU(hw1 * wy.w), ba); }
    { vec4 s = textureLod(dk_src, vec2(hc.z, vc.z), 0.0); uint prg = dk_h2op(H2_PACK, FU(s.r), FU(s.g), 0u), pba = dk_h2op(H2_PACK, FU(s.b), FU(s.a), 0u);
      rg = dk_h2op(H2_FMA | H2_SWB(H2_F32), prg, FU(wx.w * wy.w), rg); ba = dk_h2op(H2_FMA | H2_SWB(H2_F32), pba, FU(wx.w * wy.w), ba); }
    vec4 rec = vec4(h2x(rg), h2y(rg), h2x(ba), h2y(ba)) + centre * (hw1 * vw1);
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

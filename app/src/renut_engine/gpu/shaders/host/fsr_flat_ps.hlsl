// pgr4-nx (2026-12-11, the user: FSR 1 at 2.5-3.0 ms): FSR 1's first pass of three (renut_fsr_masked,
// render/ui_scale.cpp): every output pixel's bilinear sample into EASU's texture and the UI target both, and a depth mask
// of where the other two passes are needed: 1 EASU and RCAS, 0.5 RCAS alone, 0 neither. EASU (fsr_easu_ps at 0.75, the
// test LESS) then runs on those pixels alone and RCAS (fsr_rcas_ps at 0.25) likewise: the GPU's depth test drops the
// rest before they are shaded, so neither pass's warps wait on pixels that take its early exit.
//   EASU is needed where its own flat test fails: here fsr_easu_ps.hlsl's (the 12 taps' green, its position and
//   gathers to the letter); the deko3d form (fsr_flat_ps.deko3d.glsl) has fsr_easu_ps.deko3d.glsl's (f g j k in R, G, B).
//   RCAS is needed where the 12 taps' green spans the threshold less 1/512 or more, and at the image's edge pixels (its
//   loads past the edge read zero). Elsewhere the five EASU colours RCAS reads (this pixel's and its four neighbours')
//   each lie in their own four nearest taps' range (EASU's deringing clamp, or the bilinear sample), and at an upscale
//   (the source no larger than the output: render/ui_scale.cpp checks) those taps are among these 12, so RCAS's own flat
//   test (the five's green range below the threshold) passes and it would return the pixel as it is. The 1/512 covers
//   rounding (the deko3d form's halves, the stored colours'). EASU needed implies RCAS needed (1 > 0.5).
//   scale     1 / the source's size     translate the source's size / the output's     param0 the flat threshold
//     b c
//   e f g h
//   i j k l
//     n o
#include "utility.hlsli"

struct FlatOutput
{
    float4 easu : SV_Target0;  // EASU's texture
    float4 ui : SV_Target1;    // the UI target
    float depth : SV_Depth;
};

FlatOutput main(float4 position : SV_Position, float2 uv : TEXCOORD0)
{
    Texture2D<float4> tex = g_Textures[g_Push.textureIndex];
    SamplerState smp = g_Samplers[g_Push.samplerIndex];
    const float2 rcpIn = g_Push.scale;
    const float flat = g_Push.param0;
    // fsr_easu_ps.hlsl's: con0 .. con3, pp, the four green gathers and their range.
    const uint4 con0 = asuint(float4(g_Push.translate, 0.5 * g_Push.translate - 0.5));
    const uint4 con1 = asuint(float4(rcpIn, rcpIn.x, -rcpIn.y));
    const uint4 con2 = asuint(float4(-rcpIn.x, 2.0 * rcpIn.y, rcpIn.x, 2.0 * rcpIn.y));
    const uint4 con3 = asuint(float4(0.0, 4.0 * rcpIn.y, 0.0, 0.0));
    const float2 pp = float2(uint2(position.xy)) * asfloat(con0.xy) + asfloat(con0.zw);
    const float2 fp = floor(pp);
    const float2 p0 = fp * asfloat(con1.xy) + asfloat(con1.zw);
    const float2 p1 = p0 + asfloat(con2.xy);
    const float2 p2 = p0 + asfloat(con2.zw);
    const float2 p3 = p0 + asfloat(con3.xy);
    const float4 bczzG = tex.GatherGreen(smp, p0);
    const float4 ijfeG = tex.GatherGreen(smp, p1);
    const float4 klhgG = tex.GatherGreen(smp, p2);
    const float4 zzonG = tex.GatherGreen(smp, p3);
    const float gMax = max(max(max(max(bczzG.x, bczzG.y), max(zzonG.z, zzonG.w)), max(ijfeG.x, ijfeG.y)),
                           max(max(ijfeG.z, ijfeG.w), max(max(klhgG.x, klhgG.y), max(klhgG.z, klhgG.w))));
    const float gMin = min(min(min(min(bczzG.x, bczzG.y), min(zzonG.z, zzonG.w)), min(ijfeG.x, ijfeG.y)),
                           min(min(ijfeG.z, ijfeG.w), min(min(klhgG.x, klhgG.y), min(klhgG.z, klhgG.w))));
    const bool easu = !(gMax - gMin < flat);
    // The output's size from the push (1 / (scale * translate), within a hundredth): its edge pixels.
    const float2 outSize = 1.0 / (rcpIn * g_Push.translate);
    const bool edge = position.x < 1.0 || position.y < 1.0 || position.x > outSize.x - 1.0 || position.y > outSize.y - 1.0;
    const bool rcas = edge || !(gMax - gMin < flat - (1.0 / 512.0));
    FlatOutput output;
    output.easu = tex.SampleLevel(smp, uv, 0);
    output.ui = output.easu;
    output.depth = easu ? 1.0 : (rcas ? 0.5 : 0.0);
    return output;
}

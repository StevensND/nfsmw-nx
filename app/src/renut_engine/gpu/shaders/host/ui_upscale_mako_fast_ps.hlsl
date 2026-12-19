// MAKO Scaler's fast form (banjo_renut_upscale_filter 6 with renut_mako_fast, the default; the user, 2026-12-18: "I want it to
// be as cheap as FSR 1 full at minimum ... do all 4 on by default"): ui_upscale_mako_ps.hlsl's filter (MAKO's
// spatial_scaling.comp, github.com/eugeniosegala/MAKO, GPL-3.0-or-later) with
//  - the middle tap of the nine worked out from the four texels the filter loads anyway (eight samples, the same weights);
//  - the flat test (renut_mako_flat, param1; 0 never): where the 2x2 texels' range in R, G and B is below it, their
//    bilinear sample (NOT exact: MAKO's result there differs from it by less than twice the threshold).
// The deko3d back end takes ui_upscale_mako_fast_ps.deko3d.glsl instead (the same, with the source bound).
//   param0  the sharpness, 0 to 1 (renut_mako_sharpness)     param1  the flat threshold (renut_mako_flat)
#include "utility.hlsli"

float MakoLuma(float3 c)
{
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

// MAKO's sharpenedCubicWeights: the cubic of tension 0.8 for the four taps at -1, 0, 1, 2.
float4 MakoCubicWeights(float f)
{
    const float t = 0.8;
    const float f2 = f * f;
    const float f3 = f2 * f;
    return float4(t * (-f + 2.0 * f2 - f3),
                  1.0 + (t - 3.0) * f2 + (2.0 - t) * f3,
                  t * f + (3.0 - 2.0 * t) * f2 + (t - 2.0) * f3,
                  t * (-f2 + f3));
}

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    Texture2D<float4> source = g_Textures[g_Push.textureIndex];
    SamplerState linearClamp = g_Samplers[g_Push.samplerIndex];
    const float2 sourceSize = g_Push.translate;
    const float2 inverseSourceSize = g_Push.scale;

    // uv is (the output pixel + 0.5) / the output's size: MAKO's sourcePosition.
    const float2 sourcePosition = uv * sourceSize - 0.5;
    const float2 baseF = floor(sourcePosition);
    const int2 sourceBase = int2(baseF);
    const float2 fraction = sourcePosition - baseF;
    const float4 wx = MakoCubicWeights(fraction.x);
    const float4 wy = MakoCubicWeights(fraction.y);

    // The two inner taps of each axis folded into one bilinear sample (their weights sum to 1 + 0.8 f (1 - f) >= 1):
    // three positions an axis, nine samples, the same separable 4x4 filter.
    const float3 hw = float3(wx.x, wx.y + wx.z, wx.w);
    const float3 vw = float3(wy.x, wy.y + wy.z, wy.w);
    // The 2x2 texels around the position, clamped to the image (first: the flat test and the middle tap read them).
    const int2 maxCoord = int2(sourceSize) - 1;
    const int2 c0 = clamp(sourceBase, int2(0, 0), maxCoord);
    const int2 c1 = clamp(sourceBase + 1, int2(0, 0), maxCoord);
    const float4 center00 = source.Load(int3(c0.x, c0.y, 0));
    const float4 center10 = source.Load(int3(c1.x, c0.y, 0));
    const float4 center01 = source.Load(int3(c0.x, c1.y, 0));
    const float4 center11 = source.Load(int3(c1.x, c1.y, 0));
    const float4 bilinear = lerp(lerp(center00, center10, fraction.x), lerp(center01, center11, fraction.x), fraction.y);
    const float4 localMinimum = min(min(center00, center10), min(center01, center11));
    const float4 localMaximum = max(max(center00, center10), max(center01, center11));
    const float3 range = localMaximum.rgb - localMinimum.rgb;
    if (max(max(range.r, range.g), range.b) < g_Push.param1)
        return bilinear;  // the flat test (renut_mako_flat)

    const float tx = wx.z / hw.y;
    const float ty = wy.z / vw.y;
    const float3 hc = (float3(baseF.x - 1.0, baseF.x + tx, baseF.x + 2.0) + 0.5) * inverseSourceSize.x;
    const float3 vc = (float3(baseF.y - 1.0, baseF.y + ty, baseF.y + 2.0) + 0.5) * inverseSourceSize.y;
    // The middle tap: the bilinear sample at (base + tx, base + ty), from the four texels.
    float4 reconstructed = lerp(lerp(center00, center10, tx), lerp(center01, center11, tx), ty) * (hw.y * vw.y);
    reconstructed += source.SampleLevel(linearClamp, float2(hc.x, vc.x), 0) * (hw.x * vw.x);
    reconstructed += source.SampleLevel(linearClamp, float2(hc.y, vc.x), 0) * (hw.y * vw.x);
    reconstructed += source.SampleLevel(linearClamp, float2(hc.z, vc.x), 0) * (hw.z * vw.x);
    reconstructed += source.SampleLevel(linearClamp, float2(hc.x, vc.y), 0) * (hw.x * vw.y);
    reconstructed += source.SampleLevel(linearClamp, float2(hc.z, vc.y), 0) * (hw.z * vw.y);
    reconstructed += source.SampleLevel(linearClamp, float2(hc.x, vc.z), 0) * (hw.x * vw.z);
    reconstructed += source.SampleLevel(linearClamp, float2(hc.y, vc.z), 0) * (hw.y * vw.z);
    reconstructed += source.SampleLevel(linearClamp, float2(hc.z, vc.z), 0) * (hw.z * vw.z);
    reconstructed = clamp(reconstructed, localMinimum, localMaximum);

    const float l00 = MakoLuma(center00.rgb);
    const float l10 = MakoLuma(center10.rgb);
    const float l01 = MakoLuma(center01.rgb);
    const float l11 = MakoLuma(center11.rgb);
    const float contrast = max(max(l00, l10), max(l01, l11)) - min(min(l00, l10), min(l01, l11));
    const float ringingRisk = smoothstep(0.06, 0.30, contrast);
    const float3 baseColor = lerp(reconstructed.rgb, bilinear.rgb, ringingRisk * 0.22);

    const float3 localAverage = 0.25 * (center00.rgb + center10.rgb + center01.rgb + center11.rgb);
    const float horizontalEdge = abs(l10 - l00) + abs(l11 - l01);
    const float verticalEdge = abs(l01 - l00) + abs(l11 - l10);
    const float edgeDirectionConfidence = abs(horizontalEdge - verticalEdge) / (horizontalEdge + verticalEdge + 0.0001);
    const float sharpeningBaseline = 3.0;
    const float sharpeningGain = sharpeningBaseline * g_Push.param0 * lerp(0.18, 0.32, edgeDirectionConfidence) *
                                 lerp(1.0, 0.55, ringingRisk);
    float3 sharpened = baseColor + (baseColor - localAverage) * sharpeningGain;
    // MAKO's envelope: the sharpening may overshoot the neighbourhood's range only by this much (no bright halos).
    const float envelope = sharpeningBaseline * (0.02 + contrast * 0.08);
    sharpened = clamp(sharpened, localMinimum.rgb - envelope, localMaximum.rgb + envelope);
    return float4(max(sharpened, 0.0), saturate(reconstructed.a));
}

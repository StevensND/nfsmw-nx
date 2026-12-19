// pgr4-nx (2026-12-11, "make sure FXAA is cheaper then SMAA since
// that's the whole point"): fast approximate anti-aliasing on the frame's final composite (render/fxaa.cpp), written
// for this renderer after the published FXAA algorithm's console form (Lottes, FXAA 3.11, the one made for the
// Xbox 360 and PS3): a luma contrast test, the edge's direction from the four corners' luma, and a blur along it of
// two taps (or four, kept unless they overshoot the neighbourhood). No search along the edge: e161's console runs had
// the quality form's search (preset 12) at 3.25 ms a frame in handheld mode against SMAA's 2.74.
// Made cheap for the Tegra X1:
//   - luma is the green channel (no luma pass, no extra target): FXAA's own "green as luma" form;
//   - the four direct neighbours and the centre come from two textureGather of green (the 2x2 quads to the pixel's
//     upper left and lower right), so a pixel with no edge costs two gathers and leaves at once (in place: discarded,
//     so it writes nothing either);
//   - an edge pixel's corner lumas are its quads' averages: those two from the gathers, the other two one bilinear
//     sample each (the average of their 2x2); then two or four filtered taps of colour along the edge.
// The pass draws at the source's size: uv is the pixel's centre in the source.
//   scale        1 / the source's size (one texel)
//   textureIndex the source
//   samplerIndex the linear clamp sampler
//   param0       the contrast an edge needs, against its brightest luma (renut_fxaa_threshold; the console form's 0.125)
//   param1       ... and at least this (renut_fxaa_threshold_min; dark areas)
// FXAA_IN_PLACE (fxaa_inplace_ps.hlsl): the source is a copy of the target the pass writes; a pixel FXAA leaves as it
// is is discarded (the target already holds it), and only red, green and blue are written (the pipeline's mask: the
// target keeps its alpha). Otherwise (fxaa_ps.hlsl) every pixel is written, alpha included: the upscale reads it next.
#include "utility.hlsli"

static const float kFxaaEdgeSharpness = 8.0;      // the console form's: how far the second taps may stretch

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    Texture2D<float4> tex = g_Textures[g_Push.textureIndex];
    SamplerState smp = g_Samplers[g_Push.samplerIndex];
    const float2 rcp = g_Push.scale;

    // Gather order (both APIs): x (left, bottom), y (right, bottom), z (right, top), w (left, top) of the 2x2 texels
    // around the position. At the pixel's upper-left corner that is W, M, N, NW; at its lower-right corner S, SE, E, M.
    const float4 ul = tex.GatherGreen(smp, uv - 0.5 * rcp);
    const float4 lr = tex.GatherGreen(smp, uv + 0.5 * rcp);
    const float lumaM = ul.y;
    const float lumaMax5 = max(max(max(ul.z, lr.x), max(ul.x, lr.z)), lumaM);
    const float lumaMin5 = min(min(min(ul.z, lr.x), min(ul.x, lr.z)), lumaM);
    [branch] if (lumaMax5 - lumaMin5 < max(g_Push.param1, lumaMax5 * g_Push.param0))
    {
#if defined(FXAA_IN_PLACE)
        discard;
        return 0.0;
#else
        return tex.SampleLevel(smp, uv, 0);
#endif
    }

    // An edge: the corners' luma (each its 2x2 quad's average), the direction across the luma's change.
    const float lumaNw = dot(ul, 0.25);
    const float lumaSe = dot(lr, 0.25);
    const float lumaNe = tex.SampleLevel(smp, uv + 0.5 * float2(rcp.x, -rcp.y), 0).g + (1.0 / 384.0);
    const float lumaSw = tex.SampleLevel(smp, uv + 0.5 * float2(-rcp.x, rcp.y), 0).g;
    const float lumaMax = max(max(lumaNw, lumaSw), max(lumaNe, lumaSe));
    const float lumaMin = min(min(lumaNw, lumaSw), min(lumaNe, lumaSe));
    const float dirSwMinusNe = lumaSw - lumaNe;
    const float dirSeMinusNw = lumaSe - lumaNw;
    float2 dir = float2(dirSwMinusNe + dirSeMinusNw, dirSwMinusNe - dirSeMinusNw);
    const float dirLen2 = dot(dir, dir);
    [branch] if (dirLen2 < 1e-12)  // no direction (a lone pixel): as the console form's normalize would give NaN
    {
#if defined(FXAA_IN_PLACE)
        discard;
        return 0.0;
#else
        return tex.SampleLevel(smp, uv, 0);
#endif
    }
    const float2 dir1 = dir * rsqrt(dirLen2);
    // Two taps half a texel either way along the edge; two more up to two texels, stretched where the edge is long
    // and straight (its direction near an axis).
    const float4 rgbyN1 = tex.SampleLevel(smp, uv - dir1 * (0.5 * rcp), 0);
    const float4 rgbyP1 = tex.SampleLevel(smp, uv + dir1 * (0.5 * rcp), 0);
    // (at least a tiny value: an edge along an axis stretches to +-2 along it and stays 0 across, not 0 / 0)
    const float dirAbsMinTimesC = max(min(abs(dir1.x), abs(dir1.y)) * kFxaaEdgeSharpness, 1e-6);
    const float2 dir2 = clamp(dir1 / dirAbsMinTimesC, -2.0, 2.0);
    const float4 rgbyN2 = tex.SampleLevel(smp, uv - dir2 * (2.0 * rcp), 0);
    const float4 rgbyP2 = tex.SampleLevel(smp, uv + dir2 * (2.0 * rcp), 0);
    const float4 rgbyA = rgbyN1 + rgbyP1;
    float4 rgbyB = (rgbyN2 + rgbyP2) * 0.25 + rgbyA * 0.25;
    // The four taps overshoot the corners' range: the two near ones alone.
    if (rgbyB.g < lumaMin || rgbyB.g > lumaMax)
        rgbyB = rgbyA * 0.5;
#if defined(FXAA_IN_PLACE)
    return float4(rgbyB.rgb, 1.0);  // (alpha masked off: the target keeps its own)
#else
    return float4(rgbyB.rgb, tex.SampleLevel(smp, uv, 0).a);
#endif
}

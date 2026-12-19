// pgr4-nx (2026-12-11, the user: FXAA at half SMAA's cost at least): FXAA's first pass of two (renut_fxaa_copy 4,
// render/fxaa.cpp FxaaMaskedLocked): every pixel copied from the composite into the UI target, and FXAA's early-exit test
// (fxaa.hlsli's, two gathers of green) into the depth mask: 1 where the pixel is an edge, 0 elsewhere. The second pass
// (fxaa_ps.hlsl at depth 0.5, the test LESS) runs FXAA's edge path on the marked pixels alone: the GPU's depth test
// drops the rest before they are shaded, so its warps are edge pixels only (one pass ran the edge path for every pixel
// of a warp holding one; e170's run: 56 % of the warps). It reads the composite and writes the UI target, so the edge
// pixels it changes are never read again.
//   scale        1 / the image's size         textureIndex the composite (linear sampler)
//   param0/1     FXAA's thresholds (relative, minimum)
#include "utility.hlsli"

struct MarkOutput
{
    float4 color : SV_Target0;
    float depth : SV_Depth;
};

MarkOutput main(float4 position : SV_Position, float2 uv : TEXCOORD0)
{
    Texture2D<float4> tex = g_Textures[g_Push.textureIndex];
    SamplerState smp = g_Samplers[g_Push.samplerIndex];
    const float2 rcp = g_Push.scale;
    const float4 ul = tex.GatherGreen(smp, uv - 0.5 * rcp);  // W, M, N, NW (fxaa.hlsli's order)
    const float4 lr = tex.GatherGreen(smp, uv + 0.5 * rcp);  // S, SE, E, M
    const float lumaM = ul.y;
    const float lumaMax5 = max(max(max(ul.z, lr.x), max(ul.x, lr.z)), lumaM);
    const float lumaMin5 = min(min(min(ul.z, lr.x), min(ul.x, lr.z)), lumaM);
    MarkOutput output;
    output.color = tex.SampleLevel(smp, uv, 0);  // the pixel itself (1:1)
    output.depth = lumaMax5 - lumaMin5 < max(g_Push.param1, lumaMax5 * g_Push.param0) ? 0.0 : 1.0;
    return output;
}

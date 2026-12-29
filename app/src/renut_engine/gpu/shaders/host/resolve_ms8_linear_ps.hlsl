// Port 1982 (renut_ms8_resolve_filtered): resolve_ms8_ps.hlsl's mean of the eight samples in two filtered reads, not eight loads. The
// target is read through a view that takes its samples for texels (Deko3DViewSamplesAsTexels): a pixel is 4 x 2 of them there. The
// linear filter gives the mean of 2 x 2 texels where four of them meet: one read for the left half of the pixel, one for the right.
//   g_Push.translate     : the destination pixel plus this is the source pixel
//   g_Push.param0 / 1    : one texel of that view: 1 / (4 x the target's width), 1 / (2 x its height)
#include "utility.hlsli"

float4 main(float4 position : SV_Position) : SV_Target0
{
    const float2 corner = (floor(position.xy) + g_Push.translate) * float2(4.0, 2.0) + 1.0;
    const float2 texel = float2(g_Push.param0, g_Push.param1);
    return (SampleBindless(g_Push.textureIndex, g_Push.samplerIndex, corner * texel) +
            SampleBindless(g_Push.textureIndex, g_Push.samplerIndex, (corner + float2(2.0, 0.0)) * texel)) * 0.5;
}

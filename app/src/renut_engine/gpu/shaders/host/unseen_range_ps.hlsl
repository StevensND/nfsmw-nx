// Port 1538 (renut_unseen_passes; render/unseen_rule.h): one texel a tile of a depth texture: the least and the greatest depth of the
// tile and of the texels around it that a pixel of the tile can be read from.
//   g_Push.textureIndex : the depth (its first component)
//   g_Push.samplerIndex : a point sampler
//   g_Push.scale        : a tile's side and the border around it, in texels, both even
//   g_Push.translate    : the depth's size in texels, even. Past an edge it goes on at the other: a pass whose sampler wraps reads
//                         there, for any other it is more than is needed
#include "utility.hlsli"

float2 main(float4 position : SV_Position) : SV_Target0
{
    Texture2D<float4> depth = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)];
    SamplerState point_sampler = g_Samplers[NonUniformResourceIndex(g_Push.samplerIndex)];
    const float2 size = g_Push.translate;
    const float2 texel = 1.0 / size;
    // The corner that four texels meet in: a gather there takes them.
    const float2 first = floor(position.xy) * g_Push.scale.x - g_Push.scale.y + 1.0;
    const float count = g_Push.scale.x + 2.0 * g_Push.scale.y;
    float2 range = float2(2.0, -1.0);
    [loop] for (float y = 0.0; y < count; y += 2.0)
    {
        float v = first.y + y;
        v += v < 0.0 ? size.y : v > size.y ? -size.y : 0.0;
        [loop] for (float x = 0.0; x < count; x += 2.0)
        {
            float u = first.x + x;
            u += u < 0.0 ? size.x : u > size.x ? -size.x : 0.0;
            const float4 d = depth.GatherRed(point_sampler, float2(u, v) * texel);
            range.x = min(range.x, min(min(d.x, d.y), min(d.z, d.w)));
            range.y = max(range.y, max(max(d.x, d.y), max(d.z, d.w)));
        }
    }
    return range;
}

// Port 1974 (8x MSAA): an 8x multisampled colour resolve drawn (render/draw.cpp, DrawMsResolveLocked): the eight samples'
// mean, as resolve_ms4_ps.hlsl's four. deko3d's 2D engine filters 2 x 2 texels only, and eight samples are stored 4 x 2: its
// resolve would leave half of them out. The destination pixel plus g_Push.translate is the source texel.
#define UTILITY_OWN_TEXTURE_TABLE
#include "utility.hlsli"

Texture2DMS<float4> g_Source[] : register(t0, space0);

float4 main(float4 position : SV_Position) : SV_Target0
{
    const int2 texel = int2(position.xy) + int2(g_Push.translate);
    const uint index = NonUniformResourceIndex(g_Push.textureIndex);
    return (g_Source[index].Load(texel, 0) + g_Source[index].Load(texel, 1) +
            g_Source[index].Load(texel, 2) + g_Source[index].Load(texel, 3) +
            g_Source[index].Load(texel, 4) + g_Source[index].Load(texel, 5) +
            g_Source[index].Load(texel, 6) + g_Source[index].Load(texel, 7)) * 0.125;
}

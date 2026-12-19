// Port 752 (Project G.E.C.K., robzilla10001, with its author's permission, 2026-11-07): a 4x multisampled colour
// resolve drawn (render/draw.cpp, DrawMsResolveLocked): the four samples' mean, as the Xenos resolve averages them.
// The destination pixel plus g_Push.translate is the source texel; present_vs draws the fullscreen triangle.
#define UTILITY_OWN_TEXTURE_TABLE
#include "utility.hlsli"

Texture2DMS<float4> g_Source[] : register(t0, space0);

float4 main(float4 position : SV_Position) : SV_Target0
{
    const int2 texel = int2(position.xy) + int2(g_Push.translate);
    const uint index = NonUniformResourceIndex(g_Push.textureIndex);
    return (g_Source[index].Load(texel, 0) + g_Source[index].Load(texel, 1) +
            g_Source[index].Load(texel, 2) + g_Source[index].Load(texel, 3)) * 0.25;
}

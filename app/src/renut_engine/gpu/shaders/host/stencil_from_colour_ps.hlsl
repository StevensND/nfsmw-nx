// Port 550 (fnxf_xiii-2, 2026-11-26, its stencil_from_colour_ps.glsl; renut_edram_stencil): one bit of a depth target's
// stencil from the colour target the game drew over the same EDRAM (render/draw.cpp EdramStencilFromColourLocked). On
// the 360 a D24S8 word keeps its stencil in the low byte, which a k_8_8_8_8 colour word holds its red in: the stencil
// reads the red as 0-255. Drawn once per bit (param0) with that bit's stencil write mask and REPLACE 0xFF: a pixel whose
// red lacks the bit is discarded (the stencil was cleared to 0 before the first pass). present_vs draws the triangle.
#include "utility.hlsli"

void main(float4 position : SV_Position)
{
    const float4 colour = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(int2(position.xy), 0));
    const uint red = uint(saturate(colour.x) * 255.0 + 0.5);
    if ((red & (1u << (uint(g_Push.param0) & 7u))) == 0u)
        discard;
}

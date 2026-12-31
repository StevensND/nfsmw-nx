// Port 1543 (renut_diag_blend_exact; render/blend_probe.cpp): 2^20 colours at an alpha of exactly 1, one a pixel of 1024x1024.
// Red: 0 to 1 evenly. Green and blue: around the middle between two steps of an 8-bit and of a 10-bit channel, where a colour
// rounded twice shows. The numbers are floats as a game's shader leaves them, not the target's own steps. The first 4096 pixels'
// red is every sign and exponent instead (what is below 0, above 1, infinite and no number).
//   g_Push.param0 : 0 those colours, 1 others (what the target holds before), 2 one flat colour
#include "utility.hlsli"

float4 main(float4 position : SV_Position) : SV_Target0
{
    const uint n = ((uint(position.y) & 1023u) << 10) | (uint(position.x) & 1023u);
    if (g_Push.param0 == 1.0)
    {
        const uint h = n * 2654435761u;
        return float4(float(h >> 24), float((h >> 16) & 255u), float((h >> 8) & 255u), 128.0) / 255.0;
    }
    if (g_Push.param0 == 2.0)
        return float4(0.25, 0.5, 0.75, 1.0);
    const uint eighth = n / 255u, tenth = n / 1023u;
    const float even = n < 4096u ? asfloat(n << 20) : float(n) / 1048575.0;
    const float at8 = (float(n - eighth * 255u) + 0.5) / 255.0 + (float(eighth) - 2056.0) / 8388608.0;
    const float at10 = (float(n - tenth * 1023u) + 0.5) / 1023.0 + (float(tenth) - 512.0) / 8388608.0;
    return float4(even, at8, at10, 1.0);
}

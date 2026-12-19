#include "utility.hlsli"

struct PSInput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

// Port 952 (hydro-thunder-nx): AMD FidelityFX FSR 1's RCAS (ffx/ffx_fsr1.h, MIT, ffx/LICENSE.txt) on the one-to-one frame. A sampler
// index of all ones but the lowest bit (present.cpp, backend/rcas_rule.h): scale = the source's last texel, translate.x = the weight
// scale (2^-stops), translate.y = the flat test (renut_fsr_flat). The taps are clamped to the image, as the border of an upscale's.
float3 RcasTap(int2 p)
{
    return g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(p, 0)).rgb;
}

float3 Rcas(int2 p)
{
    int2 last = int2(g_Push.scale);
    float3 e = RcasTap(p);
    float3 b = RcasTap(int2(p.x, max(0, p.y - 1)));
    float3 d = RcasTap(int2(max(0, p.x - 1), p.y));
    float3 f = RcasTap(int2(min(last.x, p.x + 1), p.y));
    float3 h = RcasTap(int2(p.x, min(last.y, p.y + 1)));
    float3 lo = min(min(b, d), min(f, h));
    float3 hi = max(max(b, d), max(f, h));
    [branch] if (max(hi.g, e.g) - min(lo.g, e.g) < g_Push.translate.y)
        return e;

    // Avoid 0/0 on channels with fully black or white neighbours.
    float3 black = min(lo, e) / max(4.0 * hi, 1e-6);
    float3 white = (1.0 - max(hi, e)) / max(4.0 * (1.0 - lo), 1e-6);
    float3 limit = min(black, white);
    float weight = clamp(min(min(limit.r, limit.g), limit.b), 0.0, 0.1875) * g_Push.translate.x;
    return (e - weight * (b + d + f + h)) / (1.0 - 4.0 * weight);
}

float4 main(PSInput input) : SV_Target0
{
    // kameo-nx (2026-11-03): all ones in the sampler index: the frame covers the output one to one (present.cpp), so
    // this pixel is that texel, what the filter gives at its centre. Port 952: all ones but the lowest bit, the same sharpened.
    float4 color;
    [branch] if (g_Push.samplerIndex == 0xFFFFFFFEu)
        color = float4(Rcas(int2(input.position.xy)), 1.0);
    else if (g_Push.samplerIndex == 0xFFFFFFFFu)
        color = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(int2(input.position.xy), 0));
    else
        color = SampleBindless(g_Push.textureIndex, g_Push.samplerIndex, input.uv);
    // param0 = output gamma exponent. kameo-nx (2026-11-03): exactly 1 skips the pow: an 8-bit value goes through it within
    // far less than half a level, and the ramp's index and the output are 8-bit. Negative: its size, with the pow.
    color.rgb = saturate(color.rgb);
    if (g_Push.param0 != 1.0)
        color.rgb = pow(color.rgb, abs(g_Push.param0));
    // banjo-nx (2026-10-20, banjo_renut_game_gamma): param1's bits = the bindless slot of the gamma ramp the game loaded
    // (256 x 1, its red, green and blue entries over 1023; 0 = none), looked up by the 8-bit value as the 360's display
    // does. The slot goes in as raw bits: Ryujinx follows a bindless handle only back to a constant buffer load, so one
    // computed from a float read zero (black) there (the SA2 port's finding).
    // sasrt-nx (2026-11-08, sasrt_gpu_identity_ramp), this renderer's 1024-entry form: 1 = an identity ramp: the texel
    // its lookup would load, level(v) = round(v * 255 / 1023) as present.cpp makes the texels, computed instead.
    const uint ramp = asuint(g_Push.param1);
    if (ramp == 1u)
    {
        const uint3 v = uint3(round(saturate(color.rgb) * 1023.0));
        color.rgb = float3((min(v, 1023u) * 510u + 1023u) / 2046u) / 255.0;
    }
    else if (ramp != 0u)
    {
        const int3 v = int3(round(saturate(color.rgb) * 1023.0));  // halo3-nx: by the 10-bit value (1024 entries)
        color.r = g_Textures[NonUniformResourceIndex(ramp)].Load(int3(v.r, 0, 0)).r;
        color.g = g_Textures[NonUniformResourceIndex(ramp)].Load(int3(v.g, 0, 0)).g;
        color.b = g_Textures[NonUniformResourceIndex(ramp)].Load(int3(v.b, 0, 0)).b;
    }
    return float4(color.rgb, 1.0);
}

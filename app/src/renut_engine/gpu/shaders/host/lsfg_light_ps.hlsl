// Port 1210 (fh1-nx, KazekiKitten, 2026-12-26; its kFsGenerado): the generated frame of LSFG's light form, drawn by the
// present thread straight into the swap image (backend/lsfg_light_draw.cpp): the frame before and the new one, each sampled
// where the motion field says this pixel comes from, half and half. On the console lsfg_light_ps.deko3d.glsl takes this
// file's place; this form is what the other back ends would compile (none has frame generation).
//   scale  1 / the target's size     translate  the motion's unit over the generator's size
//   textureIndex  the frame before   param0  the new one   param1  the motion field   (all with the linear clamp sampler)
#include "utility.hlsli"

float4 main(float4 position : SV_Position) : SV_Target0
{
    SamplerState smp = g_Samplers[g_Push.samplerIndex];
    const float2 p = position.xy * g_Push.scale;
    const float4 m = g_Textures[asuint(g_Push.param1)].SampleLevel(smp, p, 0.0) * g_Push.translate.xyxy + p.xyxy;
    const float3 before = g_Textures[g_Push.textureIndex].SampleLevel(smp, m.xy, 0.0).rgb;
    const float3 now = g_Textures[asuint(g_Push.param0)].SampleLevel(smp, m.zw, 0.0).rgb;
    return float4((before + now) * 0.5, 1.0);
}

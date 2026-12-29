// Port 1263 (MPayne3-nx, maafeu, 2026-12-26; renut_restore_stencil_adaptive): present_vs.hlsl's fullscreen triangle for the
// EDRAM depth restore's passes, each drawn only when the summary of the words says it changes something
// (restore_select.hlsli): the GPU decides, nothing waits for the CPU. A pass not drawn has its corners at one point outside
// the view: nothing is rasterized.
//   g_Push.samplerIndex : the slot of the summary (one texel: restore_stencil_cs.hlsl's word); depth_restore_ps.hlsl reads
//                         no sampler
//   g_Push.scale.y      : restore_select.hlsli's code (below 2^24: exact in a float); depth_restore_ps.hlsl reads scale.x only
//   g_Push.param1       : depth_restore_ps.hlsl's: -1 to -8 the set pass, -9 to -16 the clear pass of a bit
#include "utility.hlsli"
#include "restore_select.hlsli"

struct VSOutput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOutput main(uint vertexId : SV_VertexID)
{
    VSOutput output;
    float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    output.uv = uv;
    const float4 summary = g_Textures[NonUniformResourceIndex(g_Push.samplerIndex)].Load(int3(0, 0, 0));
    const uint4 q = uint4(round(saturate(summary) * 255.0));
    const uint bit = g_Push.param1 < 0.0 ? uint(-g_Push.param1 - 1.0) & 7u : 0u;
    if (!RestorePassDrawn(uint(g_Push.scale.y), bit, q.x, q.y, q.z, q.w))
        output.position = float4(-2.0, -2.0, 0.0, 1.0);
    return output;
}

// sasrt-nx (2026-12-03, sasrt_gpu_smaa_quad_verify, diagnostic): smaa_edge_ps.hlsl's edges (five samples, as before),
// and the in-quad steps smaa_edge_quad_ps.hlsl takes from the fine derivatives checked against the fetched neighbours:
// a pixel whose horizontal step differs is written red, its vertical step green (blue: both parities odd), so
// banjo_renut_diag_smaa_compare_s counts them and its capture shows where they are. The first console run of the quad
// edges (c1203_sf_smaaquad) found no edges at all.
#define SMAA_THRESHOLD g_Push.param0
#define SMAA_POINT_FROM_PUSH 1
#include "smaa.hlsli"

struct EdgeOutput
{
    float4 edges : SV_Target0;
    float4 color : SV_Target1;
    float depth : SV_Depth;
};

EdgeOutput main(SmaaPSInput input)
{
    float4 offset[3];
    SMAAEdgeDetectionVS(input.uv, offset);
    EdgeOutput output;
    output.color = SMAASamplePoint(SmaaTexture(g_Push.textureIndex), input.uv);

    const float2 threshold = float2(SMAA_THRESHOLD, SMAA_THRESHOLD);
    const float3 weights = float3(0.2126, 0.7152, 0.0722);
    const float L = dot(output.color.rgb, weights);
    const float stepX = ddx_fine(L);
    const float stepY = ddy_fine(L);
    const uint2 pixel = uint2(input.position.xy);
    const bool oddX = (pixel.x & 1u) != 0u;
    const bool oddY = (pixel.y & 1u) != 0u;

    const float Lleft = dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), offset[0].xy).rgb, weights);
    const float Ltop = dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), offset[0].zw).rgb, weights);
    const float Lright = dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), offset[1].xy).rgb, weights);
    const float Lbottom = dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), offset[1].zw).rgb, weights);
    float4 delta;
    delta.xy = abs(L - float2(Lleft, Ltop));
    delta.zw = abs(L - float2(Lright, Lbottom));
    const bool badX = abs(stepX) != (oddX ? delta.x : delta.z);
    const bool badY = abs(stepY) != (oddY ? delta.y : delta.w);

    float2 edges = step(threshold, delta.xy);
    const bool neighbour = dot(step(threshold, delta.zw), float2(1.0, 1.0)) != 0.0;
    [branch]
    if (dot(edges, float2(1.0, 1.0)) != 0.0)
    {
        float2 maxDelta = max(delta.xy, delta.zw);
        const float Lleftleft = dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), offset[2].xy).rgb, weights);
        const float Ltoptop = dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), offset[2].zw).rgb, weights);
        delta.zw = abs(float2(Lleft, Ltop) - float2(Lleftleft, Ltoptop));
        maxDelta = max(maxDelta.xy, delta.zw);
        const float finalDelta = max(maxDelta.x, maxDelta.y);
        edges.xy *= step(finalDelta, SMAA_LOCAL_CONTRAST_ADAPTATION_FACTOR * delta.xy);
    }
    const bool edge = dot(edges, float2(1.0, 1.0)) != 0.0;
    output.edges = float4(edges, 0.0, 0.0);
    output.depth = edge ? 1.0 : (neighbour ? 0.5 : 0.0);
    // A marked pixel is drawn by the blend pass (mask 1: its weights are 0 without an edge, so it writes the copy).
    if (badX || badY) {
        output.color = float4(badX ? 1.0 : 0.0, badY ? 1.0 : 0.0, (oddX && oddY) ? 1.0 : 0.0, 1.0);
        output.depth = 1.0;
    }
    return output;
}

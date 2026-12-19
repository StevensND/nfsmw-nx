// pgr3-nx (2026-12-15, pgr3_gpu_smaa_quad_rows): smaa_edge_quad_ps.hlsl with three samples a pixel instead of four: the
// vertical step inside the 2x2 quad from ddy_fine, as it takes the horizontal one from ddx_fine (its note says why each is
// SMAA's own subtraction, bit for bit). Its note also says why it could not: uam multiplied dFdy's operand by a word of the
// driver's constant buffer that deko3d leaves 0. Uam patch 17 takes that multiply out (the row below minus the row above, as
// HLSL has it; only the step's size is used here). The same edges, copy and mask: banjo_renut_diag_smaa_compare_s.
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
    // The in-quad steps: odd lane minus even lane, in every lane of the quad.
    const float stepX = ddx_fine(L);
    const float stepY = ddy_fine(L);
    const uint2 odd = uint2(input.position.xy) & 1u;
    const bool oddX = odd.x != 0u, oddY = odd.y != 0u;
    // The neighbours outside the quad: left for an even column, right for an odd one; top for an even row, bottom for an
    // odd one.
    const float Lx = dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), oddX ? offset[1].xy : offset[0].xy).rgb, weights);
    const float Ly = dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), oddY ? offset[1].zw : offset[0].zw).rgb, weights);
    const float outX = abs(L - Lx), outY = abs(L - Ly);
    float4 delta;  // left, top, right, bottom: SMAA's delta.xy and its delta.zw
    delta.x = oddX ? abs(stepX) : outX;
    delta.z = oddX ? outX : abs(stepX);
    delta.y = oddY ? abs(stepY) : outY;
    delta.w = oddY ? outY : abs(stepY);
    float2 edges = step(threshold, delta.xy);
    const bool neighbour = dot(step(threshold, delta.zw), float2(1.0, 1.0)) != 0.0;

    [branch]
    if (dot(edges, float2(1.0, 1.0)) != 0.0)
    {
        float2 maxDelta = max(delta.xy, delta.zw);
        // The left and top lumas themselves: fetched already for an even column or row, else (in the quad) here.
        const float Lleft = oddX ? dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), offset[0].xy).rgb, weights) : Lx;
        const float Ltop = oddY ? dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), offset[0].zw).rgb, weights) : Ly;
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
    return output;
}

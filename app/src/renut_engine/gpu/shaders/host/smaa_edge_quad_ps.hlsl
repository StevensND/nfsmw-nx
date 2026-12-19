// sasrt-nx (2026-12-03, sasrt_gpu_smaa_quad_edges): smaa_edge_ps.hlsl with four samples a pixel instead of five. The
// same outputs bit for bit (the target's edges, the copy of the pixel, the depth mask), checked on the console with
// banjo_renut_diag_smaa_compare_s.
//
// SMAA's luma edge detection takes the luma steps to the left, top, right and bottom neighbours: |L - Ln| for each.
// In a 2x2 pixel quad each pixel has one horizontal and one vertical neighbour in its own quad, and the fine derivatives
// give their step: ddx_fine(L) is L(odd column) - L(even column) of the quad's row, the same IEEE single-precision
// subtraction SMAA does (rounding to nearest is the same for b - a and -(a - b)), so |ddx_fine(L)| is the step to the
// in-quad neighbour, bit for bit; the neighbour's L is the same code on the same texel in its own lane. Only the
// horizontal neighbour outside the quad is fetched: the left one for an even column, the right one for an odd column;
// the top and bottom ones are fetched as before. The local contrast adaptation (edge pixels only) still needs the left
// luma itself: for an odd column (in the quad) it is fetched there.
// Not the vertical step: uam compiles dFdy(x) as dFdy(x * c), c being Mesa's window-origin sign read from word 0 of
// constant buffer 0, which deko3d's driver buffer holds as gl_BaseVertex (0 here): every vertical step came out 0
// (sasrt_gpu_smaa_quad_verify, console run c1203_sf_smaaverify: the horizontal steps matched on every pixel, the
// vertical ones on none that had one). The game's shaders never use dFdy.
// The derivatives are taken before any branch, in every lane of the quad. At the image's right or bottom edge a quad
// may have a helper lane outside it (an odd size): its sample is clamped to the last texel, as SMAA's clamped sample
// of the missing neighbour is, so the step is the same 0.
// banjo-nx's note on the derivatives (smaa_edge_ps.hlsl: "the result differed from SMAA's own", emulator run 141) is
// most likely the vertical step above: its three-sample form took both steps from the derivatives, and Ryujinx runs
// the same uam-compiled shader, so its dFdy read the same 0. The console's hardware takes the horizontal difference
// of the two lanes' values exactly (port 519, base: the four-sample form, the vertical neighbours still fetched).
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
    const bool oddX = (uint(input.position.x) & 1u) != 0u;
    // The horizontal neighbour outside the quad: left for an even column, right for an odd one; top and bottom.
    const float Lx = dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), oddX ? offset[1].xy : offset[0].xy).rgb, weights);
    const float Ltop = dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), offset[0].zw).rgb, weights);
    const float Lbottom = dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), offset[1].zw).rgb, weights);
    const float outX = abs(L - Lx);
    float4 delta;  // left, top, right, bottom: SMAA's delta.xy and its delta.zw
    delta.x = oddX ? abs(stepX) : outX;
    delta.z = oddX ? outX : abs(stepX);
    delta.y = abs(L - Ltop);
    delta.w = abs(L - Lbottom);
    float2 edges = step(threshold, delta.xy);
    const bool neighbour = dot(step(threshold, delta.zw), float2(1.0, 1.0)) != 0.0;

    [branch]
    if (dot(edges, float2(1.0, 1.0)) != 0.0)
    {
        float2 maxDelta = max(delta.xy, delta.zw);
        // The left luma itself: fetched already for an even column, else (in the quad) here.
        const float Lleft = oddX ? dot(SMAASamplePoint(SmaaTexture(g_Push.textureIndex), offset[0].xy).rgb, weights) : Lx;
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

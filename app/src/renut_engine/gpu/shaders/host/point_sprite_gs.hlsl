// Xenos point sprites: a point list draws a screen-aligned square per point,
// the size the vertex shader exports (oPts.x) or else the render state's,
// clamped to the render state's minimum and maximum, with the coordinate
// across the square (0,0 top left to 1,1 bottom right) in the pixel shader's
// generated register (iPointCoord in XenosRecomp's pixel shaders). The host
// draws them as points through this shader, which emits each as a strip.
//
// The vertex layout is what XenosRecomp (RENUT_RECOMP) writes for every vertex
// shader and pixel shader (see rectangle_list_gs.hlsl). A vertex shader that
// killed its vertex exports a negative size.

#include "../../../../../thirdparty/reblue-XenosRecomp/XenosRecomp/renut_interpolators.h"  // port 576: RENUT_INTERPOLATOR_TANGENT1

struct Vertex
{
    float4 position : SV_Position;
    float4 texcoord[16] : TEXCOORD0;
    float4 color[2] : COLOR0;
    float4 normal[3] : NORMAL0;
    float4 tangent : TANGENT0;
    float4 binormal : BINORMAL0;
    float4 fog : FOG0;  // kameo-nx (2026-11-04, from vivapinata-nx 952a38c2): XenosRecomp's FOG0 moved the coordinate and size up one
    float4 position2 : POSITION2;  // renut-ultimate (halo3-nx's POSITION2 interpolator, after FOG0): up one more
#if RENUT_INTERPOLATOR_POSITION1  // port 1108: XenosRecomp's POSITION1, after POSITION2
    float4 position1 : POSITION1;
#endif
#if RENUT_INTERPOLATOR_TANGENT1  // port 576 (pgr4-nx): XenosRecomp's TANGENT1 interpolator, after POSITION2: up one more
    float4 tangent1 : TANGENT1;
#endif
#if RENUT_INTERPOLATOR_COLOR2_4  // port 609 (kanelynch-nx): XenosRecomp's COLOR2-4, after TANGENT1
    float4 color2_4[3] : COLOR2;
#endif
    float2 pointCoord : POINTCOORD;
    float pointSize : POINTSIZE;
    // renut-ultimate (the user clip plane, every vertex shader writes it): passed through, so the GPU clips the sprite with it.
    float clipDistance : SV_ClipDistance0;
};

// ilomilo-nx (2026-11-25, ilomilo_renut_gs_no_clip): point_sprite_noclip_gs.hlsl defines RENUT_GS_NO_CLIP and includes
// this file: the same sprites with no clip distance written, for the draws whose vertex shader writes none (see
// rectangle_list_gs.hlsl). The fields are Vertex's, in its order, without clipDistance.
//
// Port 1148 (gracemeria-nx, 2026-12-26; renut_point_lean_gs): point_sprite_lean{,_noclip}_gs.hlsl define RENUT_GS_LEAN: the same
// sprites with only the position, the fog and the point coordinate written, at the locations the pixel shader has them, for the
// draws whose pixel shader reads no other interpolator (render/pipeline.cpp). The usual one writes 25 more registers a
// corner, which the GPU stores and carries to the rasteriser for nobody. deko3d alone picks them (it knows what a shader reads).
#if defined(RENUT_GS_LEAN)
struct OutVertex
{
    float4 position : SV_Position;
    [[vk::location(RENUT_LOCATION_FOG0)]] float4 fog : FOG0;
    [[vk::location(RENUT_LOCATION_POINTCOORD)]] float2 pointCoord : POINTCOORD;
#if !defined(RENUT_GS_NO_CLIP)
    float clipDistance : SV_ClipDistance0;
#endif
};

OutVertex Out(Vertex v)
{
    OutVertex o;
    o.position = v.position;
    o.fog = v.fog;
    o.pointCoord = v.pointCoord;
#if !defined(RENUT_GS_NO_CLIP)
    o.clipDistance = v.clipDistance;
#endif
    return o;
}
#elif defined(RENUT_GS_NO_CLIP)
struct OutVertex
{
    float4 position : SV_Position;
    float4 texcoord[16] : TEXCOORD0;
    float4 color[2] : COLOR0;
    float4 normal[3] : NORMAL0;
    float4 tangent : TANGENT0;
    float4 binormal : BINORMAL0;
    float4 fog : FOG0;
    float4 position2 : POSITION2;
#if RENUT_INTERPOLATOR_POSITION1  // port 1108: XenosRecomp's POSITION1, after POSITION2
    float4 position1 : POSITION1;
#endif
#if RENUT_INTERPOLATOR_TANGENT1  // port 576
    float4 tangent1 : TANGENT1;
#endif
#if RENUT_INTERPOLATOR_COLOR2_4  // port 609 (kanelynch-nx): XenosRecomp's COLOR2-4, after TANGENT1
    float4 color2_4[3] : COLOR2;
#endif
    float2 pointCoord : POINTCOORD;
    float pointSize : POINTSIZE;
};

OutVertex Out(Vertex v)
{
    OutVertex o;
    o.position = v.position;
    o.texcoord = v.texcoord;
    o.color = v.color;
    o.normal = v.normal;
    o.tangent = v.tangent;
    o.binormal = v.binormal;
    o.fog = v.fog;
    o.position2 = v.position2;
#if RENUT_INTERPOLATOR_POSITION1  // port 1108: XenosRecomp's POSITION1, after POSITION2
    o.position1 = v.position1;
#endif
#if RENUT_INTERPOLATOR_TANGENT1  // port 576
    o.tangent1 = v.tangent1;
#endif
#if RENUT_INTERPOLATOR_COLOR2_4  // port 609
    o.color2_4 = v.color2_4;
#endif
    o.pointCoord = v.pointCoord;
    o.pointSize = v.pointSize;
    return o;
}
#else
typedef Vertex OutVertex;
Vertex Out(Vertex v) { return v; }
#endif

// SharedConstants (draw.cpp): at 1312 the render state's point width and
// height and minimum and maximum size, at 1328 the size of the host viewport
// (what clip space spans), all in guest pixels (the host viewport is the
// render resolution scale times that, so sprites scale with it).
#if defined(__spirv__) && defined(BANJO_DEKO3D)
// banjo-nx (deko3d renderer): SharedConstants as the game shaders read them (the dynamic UBO of set 7), and D3D's
// clip space (no -fvk-invert-y for deko3d).
struct BanjoSharedConstants { float4 v[84]; };
[[vk::binding(0, 7)]] ConstantBuffer<BanjoSharedConstants> g_BanjoShared;

float4 PointState() { return g_BanjoShared.v[82]; }
float4 ViewportState() { return g_BanjoShared.v[83]; }

static const float kUp = 1.0;
#elif defined(__spirv__)
struct PushConstants
{
    uint64_t VertexShaderConstants;
    uint64_t PixelShaderConstants;
    uint64_t SharedConstants;
};
[[vk::push_constant]] ConstantBuffer<PushConstants> g_PushConstants;

float4 PointState() { return vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + 1312, 16); }
float4 ViewportState() { return vk::RawBufferLoad<float4>(g_PushConstants.SharedConstants + 1328, 16); }

// The vertex shaders' clip space has y flipped (-fvk-invert-y).
static const float kUp = -1.0;
#else
cbuffer SharedConstants : register(b2, space4)
{
    float4 g_PointState : packoffset(c82);
    float4 g_ViewportState : packoffset(c83);
};

float4 PointState() { return g_PointState; }
float4 ViewportState() { return g_ViewportState; }

static const float kUp = 1.0;
#endif

[maxvertexcount(4)]
void main(point Vertex input[1], inout TriangleStream<OutVertex> output)
{
    const Vertex v = input[0];
    if (v.pointSize < 0.0)
        return;

    const float4 state = PointState();
    float2 size = v.pointSize > 0.0 ? v.pointSize.xx : state.xy;
    if (state.w > 0.0)
        size = min(size, state.w);
    size = max(size, state.z);

    // Half the size in clip space: a pixel is 2 / viewport of the NDC range.
    const float2 half_size = size / ViewportState().xy * v.position.w;
    const float2 corners[4] = { float2(-1.0, 1.0), float2(1.0, 1.0), float2(-1.0, -1.0), float2(1.0, -1.0) };
    const float2 coords[4] = { float2(0.0, 0.0), float2(1.0, 0.0), float2(0.0, 1.0), float2(1.0, 1.0) };
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        OutVertex corner = Out(v);
        corner.position.xy += corners[i] * float2(1.0, kUp) * half_size;
        corner.pointCoord = coords[i];
        output.Append(corner);
    }
}

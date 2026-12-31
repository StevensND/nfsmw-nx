// Port 1538 (renut_unseen_passes): the tiles a pass is needed in, as two triangles each at depth 1: an instance a row of tiles, six
// vertices a tile. A tile whose depths all lie in the interval 'unseen' is a point outside the view: nothing.
//   g_Push.textureIndex : unseen_range_ps.hlsl's tiles
//   g_Push.scale        : a tile's side in clip space
//   unseen              : from a buffer the CPU writes until the list is sent; its ends the other way round: every tile
#include "utility.hlsli"

float4 main(float2 unseen : TEXCOORD0, uint vertex : SV_VertexID, uint row : SV_InstanceID) : SV_Position
{
    const uint column = (vertex * 43691u) >> 18;  // vertex / 6, for less than 98,304
    const uint corner = vertex - column * 6u;
    const float2 range = g_Textures[NonUniformResourceIndex(g_Push.textureIndex)].Load(int3(column, row, 0)).xy;
    if (range.x >= unseen.x && range.y <= unseen.y)
        return float4(-2.0, -2.0, 1.0, 1.0);
    const uint which = (3492u >> (corner * 2u)) & 3u;  // 0 1 2, 2 1 3: two bits a corner, right and below
    const float2 at = float2(float(column + (which & 1u)), float(row + (which >> 1)));
    return float4(at.x * g_Push.scale.x - 1.0, 1.0 - at.y * g_Push.scale.y, 1.0, 1.0);
}

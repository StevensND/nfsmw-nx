#version 460
// banjo-dk ubo=0x20 ssbo=0x1000 tex=1
// Port 2060 (CMAA2): what there is to draw. A pixel of this pass is a cell of 4 x 4 pixels that lies two pixels right of and below the middle of four
// blocks of edges, so that one gather has all that the shapes in it can ask for. It notes the cell when a pixel in it has a corner of edges (Intel's
// candidates), and each Z of edges with how far its two arms go. It draws nothing itself.
//#include "cmaa2_common.glsli"
layout(binding = 0) uniform usampler2D t_edges;  // with an empty block all round
layout(binding = 12, std430) buffer Cmaa2Found { uint head[8]; uint found[]; };
//#include "cmaa2_shapes.glsli"
void main()
{
    uvec4 g = textureGather(t_edges, (gl_FragCoord.xy + 0.5) * edg.xy);  // left below, right below, right above, left above
    if ((g.x | g.y | g.z | g.w) == 0u)
        return;
    uint vt, vb, ht, hb, z;
    window(g, vt, vb, ht, hb);
    uint corners = corners_of(vt, vb, ht, hb, z);
    if (corners == 0u)
        return;
    ivec2 cell = ivec2(gl_FragCoord.xy) * 4 - 2;
    {
        uint n = atomicAdd(head[0], CMAA2_CORNERS) / CMAA2_CORNERS;
        if (n < most.x)
        {
            n *= 6u;
            found[n] = uint(cell.x + 2) | uint(cell.y + 2) << 16;
            found[n + 1u] = corners >> 2;
            found[n + 2u] = vt; found[n + 3u] = vb; found[n + 4u] = ht; found[n + 5u] = hb;
        }
    }
    while (z != 0u)
    {
        int k = findLSB(z);
        z &= z - 1u;
        follow(cell, k, vt, vb, ht, hb);
    }
}

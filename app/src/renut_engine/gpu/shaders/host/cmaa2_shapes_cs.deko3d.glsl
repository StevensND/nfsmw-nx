#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 2065 (CMAA2): what there is to draw, by a compute pass, a thread a cell (cmaa2_shapes_ps says what a cell is). Each pixel with a corner of edges is
// noted alone, as a point to draw: its place, and the edges around it that its share is made of. Each pixel that is the middle of a Z goes on another list,
// for cmaa2_zs_cs: few cells have one, and here all threads of a group would wait for those that follow its arms.
#define CMAA2_AT 0
//#include "cmaa2_common.glsli"
layout(local_size_x = 8, local_size_y = 4, local_size_z = 1) in;
layout(binding = 0) uniform usampler2D t_edges;  // with an empty block all round
layout(binding = 0, std430) buffer Cmaa2Found { uint head[8]; uint found[]; };
//#include "cmaa2_shapes.glsli"
void main()
{
    uint vt, vb, ht, hb, z;
    window(textureGather(t_edges, (vec2(gl_GlobalInvocationID.xy) + 1.0) * edg.xy), vt, vb, ht, hb);  // left below, right below, right above, left above
    uint corners = corners_of(vt, vb, ht, hb, z);
    if (corners != 0u && all(lessThan(gl_GlobalInvocationID.xy, rest.zw)))
    {
        ivec2 cell = ivec2(gl_GlobalInvocationID.xy) * 4 - 2;
        uint n = atomicAdd(head[0], uint(bitCount(corners)));
        if (z != 0u)
        {
            uint m = atomicAdd(found[most.w], uint(bitCount(z))) + 1u;
            while (z != 0u)
            {
                int k = findLSB(z);
                z &= z - 1u;
                if (m <= most.y)
                    found[most.w + m] = gl_GlobalInvocationID.x | gl_GlobalInvocationID.y << 11 | uint(k) << 22;
                m++;
            }
        }
        while (corners != 0u)
        {
            int k = findLSB(corners), row = k >> 3, col = (k & 7) - 2;
            corners &= corners - 1u;
            if (n < most.x)
            {
                // (cmaa2_corner_vs: the rows from two above the pixel to one below; a byte's bit 1 is the pixel's column)
                uint v = (row == 0 ? vt : FROM(vt, vb, row)) >> uint(col), h = (row == 0 ? ht : FROM(ht, hb, row)) >> uint(col + 1);
                found[n * CMAA2_CORNER_WORDS] = uint(cell.x + col) | uint(cell.y + row) << 16;
                found[n * CMAA2_CORNER_WORDS + 1u] = (v & 0x060F0600u) | (h & 0x02070702u) << 4;
            }
            n++;
        }
    }
}

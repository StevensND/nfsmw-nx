#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 2065 (CMAA2): the Zs: each middle that cmaa2_shapes_cs noted is looked at (Intel's score) and its two arms followed. So many threads for however many
// there are: each takes every THREADS-th.
#define CMAA2_AT 0
//#include "cmaa2_common.glsli"
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
#define THREADS 2048u
layout(binding = 0) uniform usampler2D t_edges;  // with an empty block all round
layout(binding = 0, std430) buffer Cmaa2Found { uint head[8]; uint found[]; };
//#include "cmaa2_shapes.glsli"
void main()
{
    uint many = min(found[most.w], most.y);
    for (uint i = gl_GlobalInvocationID.x; i < many; i += THREADS)
    {
        uint which = found[most.w + 1u + i], vt, vb, ht, hb;
        ivec2 id = ivec2(which & 0x7FFu, which >> 11 & 0x7FFu);
        window(textureGather(t_edges, (vec2(id) + 1.0) * edg.xy), vt, vb, ht, hb);
        follow(id * 4 - 2, int(which >> 22), vt, vb, ht, hb);
    }
}

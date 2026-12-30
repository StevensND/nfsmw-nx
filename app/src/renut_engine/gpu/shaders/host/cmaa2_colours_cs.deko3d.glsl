#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 2067 (CMAA2): the pixels with a corner of edges get their share of the blend here, 0.8 times their colour, where a draw of points had added it into the sum:
// a point costs the Tegra X1 three to four clocks however little it shades. So many threads for however many there are: each takes every THREADS-th.
#define CMAA2_AT 0
//#include "cmaa2_common.glsli"
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;
#define THREADS 8192u
layout(binding = 0) uniform sampler2D t_colour;  // linear, clamped
layout(binding = 0, std430) buffer Cmaa2Found { uint head[8]; uint found[]; };
#define CORNER_COLOUR
//#include "cmaa2_corner.glsli"
void main()
{
    uint many = min(head[0], most.x);
    for (uint i = gl_GlobalInvocationID.x; i < many; i += THREADS)
    {
        uint n = i * CMAA2_CORNER_WORDS, at = found[n];
        vec3 colour = corner_colour(corner_takes(found[n + 1u]), (vec2(at & 0xFFFFu, at >> 16) + 0.5) * pic.zw) * 0.8;
        found[n + 1u] = packHalf2x16(colour.rg);
        found[n + 2u] = packHalf2x16(vec2(colour.b, 0.0));
    }
}

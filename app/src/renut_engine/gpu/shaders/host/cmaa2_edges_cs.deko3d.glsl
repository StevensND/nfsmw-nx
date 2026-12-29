#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 2065 (CMAA2): cmaa2_edges_ps's bits by a compute pass: a pixel shader with this many values at hand has few pixels under way at a time, and waits.
// A thread a block of 4 x 4 pixels, the empty blocks around the picture too. The bits are added up as numbers: four instructions an edge, no branch.
#define CMAA2_AT 0
//#include "cmaa2_common.glsli"
layout(local_size_x = 8, local_size_y = 4, local_size_z = 1) in;
layout(binding = 0) uniform sampler2D t_colour;  // point, clamped
layout(binding = 0, r32ui) uniform writeonly uimage2D u_edges;
layout(binding = 0, std430) writeonly buffer Cmaa2Found { uint head[8]; uint found[]; };
#define FOUR(x, y) (textureGatherOffset(t_colour, at, ivec2(x, y), 1) * 0.587 + textureGatherOffset(t_colour, at, ivec2(x, y), 0) * 0.299 + textureGatherOffset(t_colour, at, ivec2(x, y), 2) * 0.114)
void main()
{
    vec2 block = vec2(gl_GlobalInvocationID.xy) + 0.5;
    vec2 at = block * pic.xy - pic.xy;  // the block's middle (an empty block lies before the first)
    if (gl_GlobalInvocationID.x + gl_GlobalInvocationID.y == 0u)  // the two draws of what will be found (DkDrawIndirectData), and how many middles of Zs
    {
        head[0] = 0u; head[1] = 1u; head[2] = 0u; head[3] = 0u;
        head[4] = 0u; head[5] = 1u; head[6] = 0u; head[7] = 0u;
        found[most.w] = 0u;
    }
    // the pixels -1 to 4 across and down: a gather is (left below, right below, right above, left above)
    vec4 g00 = FOUR(-2, -2), g10 = FOUR(0, -2), g20 = FOUR(2, -2);
    vec4 g01 = FOUR(-2, 0), g11 = FOUR(0, 0), g21 = FOUR(2, 0);
    vec4 g02 = FOUR(-2, 2), g12 = FOUR(0, 2), g22 = FOUR(2, 2);
#define ROW(n, a, b, c, l, r) float n##0 = a.l, n##1 = a.r, n##2 = b.l, n##3 = b.r, n##4 = c.l, n##5 = c.r;
    ROW(a, g00, g10, g20, w, z) ROW(b, g00, g10, g20, x, y)
    ROW(c, g01, g11, g21, w, z) ROW(d, g01, g11, g21, x, y)
    ROW(e, g02, g12, g22, w, z) ROW(f, g02, g12, g22, x, y)
    // v: from a pixel to the one at its right; h: to the one below
#define V(n) float v##n##0 = abs(n##1 - n##0), v##n##1 = abs(n##2 - n##1), v##n##2 = abs(n##3 - n##2), v##n##3 = abs(n##4 - n##3), v##n##4 = abs(n##5 - n##4);
    V(b) V(c) V(d) V(e) V(f)
#define H(m, n) float h##m##1 = abs(n##1 - m##1), h##m##2 = abs(n##2 - m##2), h##m##3 = abs(n##3 - m##3), h##m##4 = abs(n##4 - m##4), h##m##5 = abs(n##5 - m##5);
    H(a, b) H(b, c) H(c, d) H(d, e) H(e, f)
    // the greater of the two steps down that meet at a pixel (p), and of the two across (q)
#define P(m, n) float p##n##1 = max(h##m##1, h##n##1), p##n##2 = max(h##m##2, h##n##2), p##n##3 = max(h##m##3, h##n##3), p##n##4 = max(h##m##4, h##n##4), p##n##5 = max(h##m##5, h##n##5);
    P(a, b) P(b, c) P(c, d) P(d, e)
#define Q(n) float q##n##1 = max(v##n##0, v##n##1), q##n##2 = max(v##n##1, v##n##2), q##n##3 = max(v##n##2, v##n##3), q##n##4 = max(v##n##3, v##n##4);
    Q(b) Q(c) Q(d) Q(e) Q(f)
    // no edge: 1, times the bit's number
#define NONE(step, m, n, bit) float(step <= max(m, n) * edg.w + edg.z) * bit
#define ACROSS(n, bit) (NONE(v##n##1, p##n##1, p##n##2, bit) + NONE(v##n##2, p##n##2, p##n##3, (bit * 2.0)) + NONE(v##n##3, p##n##3, p##n##4, (bit * 4.0)) + NONE(v##n##4, p##n##4, p##n##5, (bit * 8.0)))
#define DOWN(m, n, bit) (NONE(h##m##1, q##m##1, q##n##1, bit) + NONE(h##m##2, q##m##2, q##n##2, (bit * 2.0)) + NONE(h##m##3, q##m##3, q##n##3, (bit * 4.0)) + NONE(h##m##4, q##m##4, q##n##4, (bit * 8.0)))
    float right = ACROSS(b, 1.0) + ACROSS(c, 16.0) + ACROSS(d, 256.0) + ACROSS(e, 4096.0);
    float below = DOWN(b, c, 1.0) + DOWN(c, d, 16.0) + DOWN(d, e, 256.0) + DOWN(e, f, 4096.0);
    uint edges = ~(uint(right) | uint(below) << 16);
    if (block.x > end.x)
        edges &= rest.x;
    if (block.y > end.y)
        edges &= rest.y;
    // (nothing outside of the picture; rest.zw: as many cells as blocks, and one)
    if (any(equal(gl_GlobalInvocationID.xy, uvec2(0u))) || any(greaterThanEqual(gl_GlobalInvocationID.xy, rest.zw)))
        edges = 0u;
    imageStore(u_edges, ivec2(gl_GlobalInvocationID.xy), uvec4(edges));
}

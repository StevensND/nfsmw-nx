#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 2068 (CMAA2): cmaa2_edges_cs's bits, with each pixel read once for a group of 8 x 4 blocks and shared by its threads. Nearly all of
// that pass's 0.89 ms on the Tegra X1 were its reads, by threads whose blocks lie four pixels apart; this one takes about 0.69.
#define CMAA2_AT 0
//#include "cmaa2_common.glsli"
layout(local_size_x = 8, local_size_y = 4, local_size_z = 1) in;
layout(binding = 0) uniform sampler2D t_colour;  // point, clamped
layout(binding = 0, r32ui) uniform writeonly uimage2D u_edges;
layout(binding = 0, std430) writeonly buffer Cmaa2Found { uint head[8]; uint found[]; };
#define ACROSS_GROUP 40
shared float bright[20 * ACROSS_GROUP];  // the group's pixels, from four to the left of its first block and one above it on
void main()
{
    if (gl_GlobalInvocationID.x + gl_GlobalInvocationID.y == 0u)  // the two draws of what will be found (DkDrawIndirectData), and how many middles of Zs
    {
        head[0] = 0u; head[1] = 1u; head[2] = 0u; head[3] = 0u;
        head[4] = 0u; head[5] = 1u; head[6] = 0u; head[7] = 0u;
        found[most.w] = 0u;
    }
    // 25 times 8 x 4 pixels, a pixel a thread; four threads that follow each other have 2 x 2 of them
    int i = int(gl_LocalInvocationIndex);
    ivec2 lane = ivec2((i & 1) | (i >> 1 & 2) | (i >> 2 & 4), (i >> 1 & 1) | (i >> 2 & 2));
    vec2 uv = (vec2(ivec2(gl_WorkGroupID.xy) * ivec2(32, 16) + lane - ivec2(8, 5)) + 0.5) * pic.zw;
    int to = lane.y * ACROSS_GROUP + lane.x;
#define READ(m, n) { vec3 c = textureLod(t_colour, vec2(u##m, v##n), 0.0).rgb; bright[to + n * 4 * ACROSS_GROUP + m * 8] = c.g * 0.587 + c.r * 0.299 + c.b * 0.114; }
    float u0 = uv.x, u1 = uv.x + 8.0 * pic.z, u2 = uv.x + 16.0 * pic.z, u3 = uv.x + 24.0 * pic.z, u4 = uv.x + 32.0 * pic.z;
    float v0 = uv.y, v1 = uv.y + 4.0 * pic.w, v2 = uv.y + 8.0 * pic.w, v3 = uv.y + 12.0 * pic.w, v4 = uv.y + 16.0 * pic.w;
#define READS(n) READ(0, n) READ(1, n) READ(2, n) READ(3, n) READ(4, n)
    READS(0) READS(1) READS(2) READS(3) READS(4)
    memoryBarrierShared();
    barrier();
    // the pixels -1 to 4 across and down of the thread's block
    int from = int(gl_LocalInvocationID.y) * 4 * ACROSS_GROUP + int(gl_LocalInvocationID.x) * 4;
#define ROW(n, at) float n##0 = bright[from + at * ACROSS_GROUP + 3], n##1 = bright[from + at * ACROSS_GROUP + 4], n##2 = bright[from + at * ACROSS_GROUP + 5], n##3 = bright[from + at * ACROSS_GROUP + 6], n##4 = bright[from + at * ACROSS_GROUP + 7], n##5 = bright[from + at * ACROSS_GROUP + 8];
    // v: from a pixel to the one at its right; h: to the one below; p, q: the greater of the two steps down that meet at a pixel, of the two across
#define V(n) float v##n##0 = abs(n##1 - n##0), v##n##1 = abs(n##2 - n##1), v##n##2 = abs(n##3 - n##2), v##n##3 = abs(n##4 - n##3), v##n##4 = abs(n##5 - n##4);
#define H(m, n) float h##m##1 = abs(n##1 - m##1), h##m##2 = abs(n##2 - m##2), h##m##3 = abs(n##3 - m##3), h##m##4 = abs(n##4 - m##4), h##m##5 = abs(n##5 - m##5);
#define P(m, n) float p##n##1 = max(h##m##1, h##n##1), p##n##2 = max(h##m##2, h##n##2), p##n##3 = max(h##m##3, h##n##3), p##n##4 = max(h##m##4, h##n##4), p##n##5 = max(h##m##5, h##n##5);
#define Q(n) float q##n##1 = max(v##n##0, v##n##1), q##n##2 = max(v##n##1, v##n##2), q##n##3 = max(v##n##2, v##n##3), q##n##4 = max(v##n##3, v##n##4);
    // no edge: 1, times the bit's number
#define NONE(step, m, n, bit) float(step <= max(m, n) * edg.w + edg.z) * bit
#define ACROSS(n, bit) (NONE(v##n##1, p##n##1, p##n##2, bit) + NONE(v##n##2, p##n##2, p##n##3, (bit * 2.0)) + NONE(v##n##3, p##n##3, p##n##4, (bit * 4.0)) + NONE(v##n##4, p##n##4, p##n##5, (bit * 8.0)))
#define DOWN(m, n, bit) (NONE(h##m##1, q##m##1, q##n##1, bit) + NONE(h##m##2, q##m##2, q##n##2, (bit * 2.0)) + NONE(h##m##3, q##m##3, q##n##3, (bit * 4.0)) + NONE(h##m##4, q##m##4, q##n##4, (bit * 8.0)))
    ROW(a, 0) ROW(b, 1) ROW(c, 2) ROW(d, 3) ROW(e, 4) ROW(f, 5)
    V(b) V(c) V(d) V(e) V(f)
    H(a, b) H(b, c) H(c, d) H(d, e) H(e, f)
    P(a, b) P(b, c) P(c, d) P(d, e)
    Q(b) Q(c) Q(d) Q(e) Q(f)
    float right = ACROSS(b, 1.0) + ACROSS(c, 16.0) + ACROSS(d, 256.0) + ACROSS(e, 4096.0);
    float below = DOWN(b, c, 1.0) + DOWN(c, d, 16.0) + DOWN(d, e, 256.0) + DOWN(e, f, 4096.0);
    vec2 block = vec2(gl_GlobalInvocationID.xy) + 0.5;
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

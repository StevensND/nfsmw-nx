#version 460
// banjo-dk ubo=0x20 ssbo=0x1000 tex=0
// Port 2060 (CMAA2): the row of pixels that a Z of edges changes, half of each of its two arms.
//#include "cmaa2_common.glsli"
layout(binding = 12, std430) readonly buffer Cmaa2Found { uint head[8]; uint found[]; };
layout(location = 0) flat out vec4 o_line;  // how much of the pixel past the edge: x + y * the pixel's place along the line; damped by z; w: the side it lies on
layout(location = 1) flat out vec2 o_from;  // the middle pixel's place along the line; 1: a lying line, 0: a standing one
out gl_PerVertex { vec4 gl_Position; };
void main()
{
    uint corner = uint(gl_VertexID) % CMAA2_CORNERS, n = uint(gl_VertexID) / CMAA2_CORNERS;
    corner = corner < 3u ? corner : corner == 3u ? 2u : corner == 4u ? 1u : 3u;
    // more were counted than there was room for (a cell may have more than one): those were not kept, and nothing is read behind the buffer
    bool none = n >= most.y;
    n = min(n, most.y - 1u) * 2u + most.z;
    uint at = found[n], what = found[n + 1u];
    int left = int(what & 0xFFu), right = int(what >> 8 & 0xFFu), doubt = int(what >> 16 & 3u);
    bool lying = (what & 1u << 18) != 0u;
    float odd_left = float(left & 1) * 0.22, odd_right = float(right & 1) * 0.22;  // Intel's correction of symmetry
    int first = 1 - (left + 1) / 2, last = (right + 1) / 2;
    float each = 1.0 / (float(last - first + 1) - odd_left - odd_right);
    vec2 middle = vec2(at & 0xFFFFu, at >> 16);
    o_line = vec4((0.5 - odd_left - float(first)) * each, each, min(float(left + right - doubt) * 0.15, 1.0), (what & 1u << 19) != 0u ? 1.0 : -1.0);
    o_from = vec2(lying ? middle.x + 0.5 : middle.y + 0.5, lying);
    // along the line: a lying one's right arm goes to the right, a standing one's up
    vec2 low = middle + (lying ? vec2(first, 0) : vec2(0, -last)), high = middle + 1.0 + (lying ? vec2(last, 0) : vec2(0, -first));
    vec2 p = vec2((corner & 1u) != 0u ? high.x : low.x, corner >= 2u ? high.y : low.y);
    if (none)
        p = vec2(0.0);
    gl_Position = vec4(p * pic.zw * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);
}

#version 460
// banjo-dk ubo=0x20 ssbo=0x1000 tex=0
// Port 2060 (CMAA2): a rectangle around the corners of edges of each cell that cmaa2_shapes_ps noted.
//#include "cmaa2_common.glsli"
layout(binding = 12, std430) readonly buffer Cmaa2Found { uint head[8]; uint found[]; };
layout(location = 0) flat out uvec4 o_rows;
layout(location = 1) flat out uvec2 o_cell;
out gl_PerVertex { vec4 gl_Position; };
void main()
{
    uint corner = uint(gl_VertexID) % CMAA2_CORNERS, n = uint(gl_VertexID) / CMAA2_CORNERS;
    corner = corner < 3u ? corner : corner == 3u ? 2u : corner == 4u ? 1u : 3u;  // 0 1 2, 2 1 3: left above, right above, left below, right below
    bool none = n >= most.x;  // (there is room for every cell: never so, but nothing may be read behind the buffer)
    n = min(n, most.x - 1u) * 6u;
    uint cell = found[n], corners = found[n + 1u];
    uint columns = corners | corners >> 16;
    columns = (columns | columns >> 8) & 15u;
    ivec2 first = ivec2(findLSB(columns), findLSB(corners) >> 3), end = ivec2(findMSB(columns), findMSB(corners) >> 3) + 1;
    ivec2 at = ivec2(cell & 0xFFFFu, cell >> 16) - 2;  // (the first cells begin outside the picture)
    o_rows = uvec4(found[n + 2u], found[n + 3u], found[n + 4u], found[n + 5u]);
    o_cell = uvec2(uint(at.x + 2), uint(at.y + 2));
    at += ivec2((corner & 1u) != 0u ? end.x : first.x, corner >= 2u ? end.y : first.y);
    if (none)
        at = ivec2(0);
    gl_Position = vec4(vec2(at) * pic.zw * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);
}

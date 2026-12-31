#version 460
// banjo-dk ubo=0x20 ssbo=0x1000 tex=0
// Port 2067 (CMAA2): a pixel with a corner of edges, as a point, with its share of the blend (cmaa2_colours_cs).
//#include "cmaa2_common.glsli"
layout(binding = 12, std430) readonly buffer Cmaa2Found { uint head[8]; uint found[]; };
layout(location = 0) flat out vec3 o_colour;
out gl_PerVertex { vec4 gl_Position; float gl_PointSize; };
void main()
{
    uint n = uint(gl_VertexID);
    bool none = n >= most.x;  // (more were counted than there was room for)
    n = min(n, most.x - 1u) * CMAA2_CORNER_WORDS;
    uint at = found[n];
    o_colour = vec3(unpackHalf2x16(found[n + 1u]), unpackHalf2x16(found[n + 2u]).x);
    gl_PointSize = 1.0;
    gl_Position = none ? vec4(2.0, 2.0, 0.0, 1.0) : vec4((vec2(at & 0xFFFFu, at >> 16) + 0.5) * pic.zw * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);
}

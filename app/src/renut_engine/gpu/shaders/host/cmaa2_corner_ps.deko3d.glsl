#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=1
// Port 2065 (CMAA2): Intel's simple shapes: a pixel with a corner of edges takes a little of its neighbours past them (cmaa2_corner_vs).
//#include "cmaa2_common.glsli"
layout(binding = 0) uniform sampler2D t_colour;  // linear, clamped
layout(location = 0) flat in vec4 i_from;
layout(location = 0) out vec4 o_sum;
#define CORNER_COLOUR
//#include "cmaa2_corner.glsli"
void main()
{
    o_sum = vec4(corner_colour(i_from, gl_FragCoord.xy * pic.zw) * 0.8, 0.8);
}

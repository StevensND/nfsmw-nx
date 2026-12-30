#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=1
// Port 2067 (CMAA2): cmaa2_apply_ps for a pixel with a corner of edges: its share, and what the Zs over it have added up.
layout(binding = 0) uniform sampler2D t_sum;
layout(location = 0) flat in vec3 i_colour;
layout(location = 0) out vec4 o_colour;
void main()
{
    vec4 sum = texelFetch(t_sum, ivec2(gl_FragCoord.xy), 0) + vec4(i_colour, 0.7998046875);  // (0.8 as a 16-bit float keeps it)
    o_colour = vec4(sum.rgb / sum.a, 1.0);
}

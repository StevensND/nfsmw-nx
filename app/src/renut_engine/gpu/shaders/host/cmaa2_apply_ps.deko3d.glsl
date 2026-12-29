#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=1
// Port 2060 (CMAA2): the sum of what a pixel was given, into the picture; a pixel that was given nothing stays as it is.
layout(binding = 0) uniform sampler2D t_sum;
layout(location = 0) out vec4 o_colour;
void main()
{
    vec4 sum = texelFetch(t_sum, ivec2(gl_FragCoord.xy), 0);
    if (sum.a == 0.0)
        discard;
    o_colour = vec4(sum.rgb / sum.a, 1.0);
}

#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=1
// Port 2060 (CMAA2): a pixel of a Z's arm takes a part of the one past the edge, the more the nearer the middle (Intel's BlendZs); one read between the two.
//#include "cmaa2_common.glsli"
layout(binding = 0) uniform sampler2D t_colour;  // linear, clamped
layout(location = 0) flat in vec4 i_line;
layout(location = 1) flat in vec2 i_from;
layout(location = 0) out vec4 o_sum;
void main()
{
    bool lying = i_from.y != 0.0;
    float place = lying ? gl_FragCoord.x - i_from.x : i_from.x - gl_FragCoord.y;
    float part = i_line.x + i_line.y * place;
    // the right arm takes from the other side
    part = (place > 0.25 ? part - 1.0 : part) * i_line.z * i_line.w;
    vec2 p = gl_FragCoord.xy;
    if (lying) p.y += part; else p.x += part;
    o_sum = vec4(textureLod(t_colour, p * pic.zw, 0.0).rgb * 1.8, 1.8);
}

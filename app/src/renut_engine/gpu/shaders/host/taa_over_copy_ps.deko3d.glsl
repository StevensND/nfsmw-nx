#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=1
// Port 1867 (TAA of a scene laid over another): its own pixels back into the target; the others stay (the interface beside a portrait).
layout(binding = 0) uniform sampler2D t_new;
layout(location = 0) out vec3 o;
void main()
{
    vec4 c = texelFetch(t_new, ivec2(gl_FragCoord.xy), 0);
    if (c.a == 0.0)
        discard;
    o = c.rgb;
}

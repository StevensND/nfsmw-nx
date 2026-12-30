#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=0
// Port 1866 (TAA): a triangle over the picture, and where its pixels are in the history's texture.
//#include "taa_common.glsli"
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) noperspective out vec2 v0;
void main()
{
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);
    v0 = p * lr.xy;
}

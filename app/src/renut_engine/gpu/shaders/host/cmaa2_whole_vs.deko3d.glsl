#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 2060 (CMAA2): a triangle over all of what is drawn into.
//#include "cmaa2_common.glsli"
out gl_PerVertex { vec4 gl_Position; };
void main()
{
    gl_Position = vec4((gl_VertexID & 1) * 4 - 1, (gl_VertexID & 2) * 2 - 1, 0.0, 1.0);
}

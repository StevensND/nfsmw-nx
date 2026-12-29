#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=0
// Port 1866 (TAA): a triangle over the picture, and everything of taa_resolve.glsli that is linear over it.
//#include "taa_common.glsli"
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) noperspective out vec4 v0;
layout(location = 1) noperspective out vec2 v1;
layout(location = 2) noperspective out vec3 v2;
void main()
{
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);
    // three quarters of a pixel: the point sampler takes the neighbour, and a gather there the four between it and the middle
    v0 = vec4(p, p - 0.75 * lr.zw);
    v1 = p + 0.75 * lr.zw;
    vec3 h = vec3(p - jit.xy, 1.0);
    float w = dot(cam2.xyw, h);
    v2 = vec3(dot(cam0.xyw, h) + jit.x * w, dot(cam1.xyw, h) + jit.y * w, w);
}

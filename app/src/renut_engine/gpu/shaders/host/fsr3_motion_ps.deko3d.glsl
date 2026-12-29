#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=2
// Port 1340 (2026-12-27): the motion the original FSR 3.1 passes read (render/fsr3_original.cpp), the camera's, from the
// scene's depth: where each pixel was in the frame before, less where it is, in uv. (mf2_nx draws it with the scene, by a
// second run of every vertex shader; our chain has it in its first pass.)
//#include "fsr3_common.glsli"
layout(binding = 0) uniform sampler2D t_depth;
layout(binding = 1) uniform sampler2D t_motion;  // as fsr3_prepare_ps has it
layout(location = 0) out vec2 o_motion;

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 h = vec4((vec2(p) + 0.5 - jit.xy) * lr.zw, texelFetch(t_depth, p, 0).x, 1.0);
    o_motion = vec2(dot(cam0, h), dot(cam1, h)) / dot(cam2, h) - h.xy;
    if (dep.w != 0.0) {
        vec4 own = texelFetch(t_motion, p, 0);
        float at = h.z > 0.5 ? h.z - 1.0 : h.z;
        if (own.w > 0.0 && abs(own.z - at) <= abs(at) * 0.002 + 1e-6)
            o_motion = own.xy;
    }
}

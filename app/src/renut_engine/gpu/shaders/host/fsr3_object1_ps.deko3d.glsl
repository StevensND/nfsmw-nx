#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=0
// Port 1344 (FSR 3.1, 2026-12-27): the vectors of a draw that moves by itself (render/fsr3_objects.cpp): drawn once more, with
// the vertex shader it has, where its own depth is in front. Where the pixel was the frame before comes out of its place and
// depth by the thing's two matrices, as the camera's motion does by the camera's: no second run of its vertices with the
// frame before's constants (mf2_nx, tw2de_nx). This is fsr3_object_ps with the vectors as the second target, beside the scene's
// colour (renut_fsr3_objects_wide).
layout(std140, binding = 5) uniform Fsr3Object
{
    vec4 guest[2];  // the draw's own push constants, left as they are
    vec4 place;     // 1 / the scene's size, the jitter times that and -1
    vec4 row0;      // (u, v, depth, 1) of now to where it was the frame before (u, v and w, times w)
    vec4 row1;
    vec4 row2;
};
layout(location = 1) out vec4 o_motion;  // rgba16f: the motion in uv; the depth it is of, from the nearer end; 1

void main()
{
    vec4 h = vec4(gl_FragCoord.xy * place.xy + place.zw, gl_FragCoord.z, 1.0);
    o_motion = vec4(vec2(dot(row0, h), dot(row1, h)) / dot(row2, h) - h.xy, h.z > 0.5 ? h.z - 1.0 : h.z, 1.0);
}

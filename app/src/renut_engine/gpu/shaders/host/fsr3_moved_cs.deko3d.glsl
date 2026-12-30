#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 1341 (2026-12-27): our form of FSR 3.1, the end of pass 1, from AMD's prepare_inputs: each pixel's depth carried to where its
// surface was the frame before; of all that land on a pixel the nearest stays. The key begins with the frame's number, which counts
// down: what earlier frames left is always the larger, and the buffer needs no clear a frame. A compute pass, as in AMD's port.
// No early return and no loop in main(): uam loses the shader's end when a return follows a loop, and the GPU hangs
// (tools/deko3d_host_shader.py checks for it). Bindings: Deko3DDispatchRaw's. AMD FidelityFX Super Resolution 3.1, MIT.
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(binding = 0, std140) uniform Fsr3MovedSize { uvec4 size; };  // the scene's size, the frame's number
layout(binding = 0) uniform sampler2D t_mvz;                        // point
layout(binding = 0, std430) buffer Fsr3Moved { uint moved[]; };

void put(ivec2 q, float w, uint key)
{
    if (w > 0.00061 && all(lessThan(uvec2(q), size.xy)))  // (below 0: a great number)
        atomicMin(moved[uint(q.y) * size.x + uint(q.x)], key);
}

void main()
{
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (all(lessThan(uvec2(p), size.xy))) {
        vec3 s = texelFetch(t_mvz, p, 0).xyz;
        // (a move of a quarter to three quarters of a pixel of 3840 x 2160, by its depth, is none)
        vec2 at = vec2(p);
        if (length(s.xy * vec2(3840.0, 2160.0)) > mix(0.25, 0.75, clamp(s.z * 0.01, 0.0, 1.0)))
            at += s.xy * vec2(size.xy);
        vec2 f = fract(at);
        ivec2 i = ivec2(floor(at));
        uint key = (size.z << 15) | (packHalf2x16(vec2(s.z, 0.0)) & 0x7FFFu);
        put(i, (1.0 - f.x) * (1.0 - f.y), key);
        put(i + ivec2(1, 0), f.x * (1.0 - f.y), key);
        put(i + ivec2(0, 1), (1.0 - f.x) * f.y, key);
        put(i + ivec2(1), f.x * f.y, key);
    }
}

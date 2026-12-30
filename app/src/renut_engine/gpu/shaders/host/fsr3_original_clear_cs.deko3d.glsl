#version 460
// banjo-dk ubo=0x0 ssbo=0x0 tex=0
// Port 1340 (from tw2de_nx, 2026-12-27; render/fsr3_original.cpp): FSR 3's own textures cleared to a value (image 0, a float format), the
// rectangle of uniform buffer 0's size from its corner.
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
layout(binding = 0, std140) uniform Fsr3Clear
{
    vec4 value;
    uvec4 size;  // xy: width, height
} g_Clear;
layout(binding = 0) uniform writeonly image2D g_Image;
void main()
{
    if (gl_GlobalInvocationID.x < g_Clear.size.x && gl_GlobalInvocationID.y < g_Clear.size.y)
        imageStore(g_Image, ivec2(gl_GlobalInvocationID.xy), g_Clear.value);
}

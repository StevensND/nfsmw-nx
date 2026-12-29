#version 460
// banjo-dk ubo=0x20 ssbo=0x1000 tex=0
// Port 1971 (TAA of a scene laid over another): a rectangle for each row of tiles, from the first that taa_tiles_ps found something in to the last; none in
// a row without. Its passes take all they need from the pixel's place, so the pixels come out as by a triangle over the whole picture.
//#include "taa_common.glsli"
layout(binding = 12, std430) readonly buffer TaaTiles { uvec4 tile[]; };
out gl_PerVertex { vec4 gl_Position; };
void main()
{
    int corner = gl_VertexID % 6, row = gl_VertexID / 6, wide = int(til.z & 0xFFFFu), first = 0, end = 0, at = row * (wide >> 2);
    // eight tiles a turn ('wide' is a multiple of that), a bit each
    for (int i = 0; i < wide; i += 8)
    {
        vec4 a = vec4(equal(tile[at], til.wwww)), b = vec4(equal(tile[at + 1], til.wwww));
        uint found = uint(dot(a, vec4(1.0, 2.0, 4.0, 8.0)) + dot(b, vec4(16.0, 32.0, 64.0, 128.0)));
        if (found != 0u)
        {
            first = end == 0 ? i + findLSB(found) : first;
            end = i + findMSB(found) + 1;
        }
        at += 2;
    }
    // corners 0 1 2, 2 1 3: left above, right above, left below, right below
    corner = corner < 3 ? corner : corner == 3 ? 2 : corner == 4 ? 1 : 3;
    vec2 p = (vec2(til.xy) + vec2(float((corner & 1) != 0 ? end : first), float(row + (corner >> 1)))) * 16.0 * lr.zw;
    gl_Position = vec4(p * vec2(2.0, -2.0) + vec2(-1.0, 1.0), 0.0, 1.0);
}

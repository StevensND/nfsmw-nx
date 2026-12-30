#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=1
// Port 2060 (CMAA2): Intel's simple shapes: a pixel with a corner of edges takes a little of its neighbours past them.
//#include "cmaa2_common.glsli"
layout(binding = 0) uniform sampler2D t_colour;  // linear, clamped
layout(location = 0) flat in uvec4 i_rows;  // eight rows of eight pixels: the edges at their right (x, y), those below them (z, w)
layout(location = 1) flat in uvec2 i_cell;
layout(location = 0) out vec4 o_sum;
void main()
{
    ivec2 at = ivec2(gl_FragCoord.xy) - ivec2(i_cell) + 2;  // in the cell
    // rows from two above the pixel to one below; a byte's bit 1 is the pixel's column, 0 and 2 those beside it
    uint shift = uint(at.y * 8);
    uvec2 w = at.y == 0 ? i_rows.xz : i_rows.xz >> shift | i_rows.yw << (32u - shift);
    uint v = w.x >> uint(at.x), h = w.y >> uint(at.x + 1);  // v: bit 0 two to the left, 1 left, 2 the pixel, 3 right; h: 0 left, 1 the pixel, 2 right
    // the pixel's own edges, at its right, below, left, above
    bool r = (v & 0x040000u) != 0u, g = (h & 0x020000u) != 0u, b = (v & 0x020000u) != 0u, a = (h & 0x0200u) != 0u;
    if (!((r || b) && (g || a)))
        discard;
    vec4 from = vec4(r, g, b, a);
    float blur = 0.10;
    if (from.x + from.y + from.z + from.w == 2.0)
    {
        // a corner of two edges, one of which goes on past the pixel's side: a little more, from the side it does not reach
        const float K = 0.9;
#define IF(x, y) ((x) && (y) ? K : 0.0)
        bool left_g = (h & 0x010000u) != 0u, left_a = (h & 0x0100u) != 0u, right_g = (h & 0x040000u) != 0u, right_a = (h & 0x0400u) != 0u;
        bool top_r = (v & 0x0400u) != 0u, top_b = (v & 0x0200u) != 0u, under_r = (v & 0x04000000u) != 0u, under_b = (v & 0x02000000u) != 0u;
        blur *= 0.75;
        from.x += IF(g && top_r, !left_g) + IF(a && under_r, !left_a);
        from.y += IF(b && right_g, !top_b) + IF(r && left_g, !top_r);
        from.z += IF(a && under_b, !right_a) + IF(g && top_b, !right_g);
        from.w += IF(r && left_a, !under_r) + IF(b && right_a, !under_b);
    }
    // less where there are many edges around: text and texture stay sharp
    int around = bitCount(v & 0x06090600u) + bitCount(h & 0x02050502u);
    blur *= clamp(1.30 - float(around) * 0.1, 0.0, 1.0);
    from *= blur;
    vec2 p = gl_FragCoord.xy * pic.zw;
    vec3 colour;
    if (from.x * from.z == 0.0 && from.y * from.w == 0.0)
        // one side across and one along: two reads, each between the pixel and that neighbour
        colour = 0.5 * (textureLod(t_colour, p + vec2(2.0 * (from.x - from.z) * pic.z, 0.0), 0.0).rgb + textureLod(t_colour, p + vec2(0.0, 2.0 * (from.y - from.w) * pic.w), 0.0).rgb);
    else
        colour = textureLod(t_colour, p, 0.0).rgb * (1.0 - from.x - from.y - from.z - from.w) + textureLodOffset(t_colour, p, 0.0, ivec2(1, 0)).rgb * from.x +
                 textureLodOffset(t_colour, p, 0.0, ivec2(0, 1)).rgb * from.y + textureLodOffset(t_colour, p, 0.0, ivec2(-1, 0)).rgb * from.z +
                 textureLodOffset(t_colour, p, 0.0, ivec2(0, -1)).rgb * from.w;
    o_sum = vec4(colour * 0.8, 0.8);
}

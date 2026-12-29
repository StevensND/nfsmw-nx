#version 460
// banjo-dk ubo=0x60 ssbo=0x0 tex=4
// Port 1976, a diagnostic (renut_taa_marks_check): the marks against the vectors of the second draws, in the place of the picture. Green: both say the
// same of a pixel, to a twentieth of a pixel; red: they say different things; blue: only the marks say that it moves by itself; yellow: only the
// vectors do; grey, the picture itself: neither. The number of the thing in the shade of the green and the blue.
//#include "taa_common.glsli"
layout(binding = 0) uniform sampler2D t_color;   // point
layout(binding = 1) uniform sampler2D t_depth;   // point
layout(binding = 2) uniform sampler2D t_motion;  // point
layout(binding = 3) uniform usampler2D t_marks;  // point
struct Thing { vec4 r0, r1, r2; };
layout(std140, binding = 6) uniform TaaThings
{
    uvec4 things;
    uvec4 none[2];
    Thing thing[255];
};
layout(location = 0) out vec4 o;
void main()
{
    vec2 uv = gl_FragCoord.xy * lr.zw;
    vec4 c = texture(t_color, uv * lr.xy);
    float d = texture(t_depth, uv).x, at = d > 0.5 ? d - 1.0 : d, grey = dot(c.xyz, vec3(0.15, 0.3, 0.05));
    vec4 own = texture(t_motion, uv);
    uint n = texture(t_marks, uv).x;
    bool marked = n - 1u < things.x && d != jit.z, drawn = own.w > 0.5 && abs(own.z - at) < abs(at * 0.002);
    float shade = 0.4 + 0.6 * fract(float(n) * 0.61803398875);
    vec2 by_mark = own.xy;
    if (marked)
    {
        Thing t = thing[n - 1u];
        vec4 q = vec4(uv, d, 1.0);
        by_mark = vec2(dot(t.r0, q), dot(t.r1, q)) / dot(t.r2, q) - uv;
    }
    vec2 apart = abs(by_mark - own.xy) / lr.zw;
    if (!marked && !drawn)
        o = vec4(grey, grey, grey, 1.0);
    else if (marked && !drawn)
        o = vec4(0.0, 0.0, shade, 1.0);
    else if (!marked)
        o = vec4(1.0, 1.0, 0.0, 1.0);
    else if (max(apart.x, apart.y) < 0.05)
        o = vec4(0.0, shade, 0.0, 1.0);
    else
        o = vec4(1.0, 0.0, 0.0, 1.0);
}

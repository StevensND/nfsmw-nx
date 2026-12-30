#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=3
// Port 1341 (2026-12-27): our form of FSR 3.1, pass 2 (half the scene's size), AMD's shading_change_pyramid, its first level: for
// each of four pixels of the scene the five lumas around it (a plus) and the five of where it was, sorted; walking both lists,
// the least relative gap, with its sign; the mean of the four. (All of it in the lumas' logarithms: a pair's relative gap, 1 - least /
// greatest, grows with their difference, so one subtraction a pair finds the least.) (The peers' pass covers a quarter of the picture; this one, as
// AMD's own, all of it.) AMD FidelityFX Super Resolution 3.1, MIT.
//#include "fsr3_common.glsli"
layout(binding = 0) uniform sampler2D t_luma;
layout(binding = 1) uniform sampler2D t_luma_before;
layout(binding = 2) uniform sampler2D t_mvz;  // point
layout(location = 0) out vec2 o_gap;  // rg16f

const float E = 6.1e-5;

// one step for both lists: the least of the pair, then the greatest
#define ORDER(a, b) { float t_ = min(a, b); b = max(a, b); a = t_; }

// five lumas in ascending order: the middle y, left, right, up, down
void sort5(inout vec4 v, inout float y)
{
    // (v: left, right, up, down; after it y, v.x .. v.w)
    ORDER(y, v.z) ORDER(v.x, v.w)
    ORDER(y, v.y) ORDER(v.x, v.z)
    ORDER(y, v.x) ORDER(v.y, v.w)
    ORDER(v.x, v.y) ORDER(v.z, v.w)
    ORDER(v.y, v.z)
}

vec2 one(vec2 at, float a0, vec4 a)
{
    vec2 v = textureLod(t_mvz, at, 0.0).xy, pu = at + jit.zw * lr.zw + v, c = floor(pu * lr.xy);
    vec4 g = textureGather(t_luma_before, c * lr.zw), h = textureGather(t_luma_before, (c + 1.0) * lr.zw), b = log2(max(vec4(g.x, h.z, g.z, h.x), E));
    float b0 = log2(max(g.y, E));
    sort5(a, a0);
    sort5(b, b0);
    // Walking both lists from their least: the least gap of all the pairs met. (The lists move up in place of an index: it would put
    // them in memory.)
    float d, least = a0 - b0;
    bool s;
#define NEXT d = a0 - b0; least = abs(d) < abs(least) ? d : least;
    s = a0 < b0; a0 = s ? a.x : a0; a = s ? a.yzww : a;
    s = a0 >= b0; b0 = s ? b.x : b0; b = s ? b.yzww : b;
    NEXT
    s = a0 < b0; a0 = s ? a.x : a0; a.xy = s ? a.yz : a.xy;
    s = a0 >= b0; b0 = s ? b.x : b0; b.xy = s ? b.yz : b.xy;
    NEXT
    s = a0 < b0; a0 = s ? a.x : a0; a.x = s ? a.y : a.x;
    s = a0 >= b0; b0 = s ? b.x : b0; b.x = s ? b.y : b.x;
    NEXT
    s = a0 < b0; a0 = s ? a.x : a0;
    s = a0 >= b0; b0 = s ? b.x : b0;
    NEXT
    pu = abs(pu - 0.5);
    float sg = max(pu.x, pu.y) <= 0.5 ? sign(least) : 0.0;
    return vec2(sg - sg * exp2(-abs(least)), sg);
}

void main()
{
    o_gap = vec2(0.0);
    if (k0.x == 0.0) {
        // the 4x4 around the four pixels, but for its corners
        // (n, the second column and row, held to the picture: with an odd size the last ones have none, and would count half)
        vec2 c = floor(gl_FragCoord.xy) * 2.0 * lr.zw, m = c + 0.5 * lr.zw, n = min(m + lr.zw, 1.0 - 0.5 * lr.zw), e = c + 2.0 * lr.zw;
        vec4 q0 = log2(max(textureGather(t_luma, c), E)), q1 = log2(max(textureGather(t_luma, vec2(e.x, c.y)), E));
        vec4 q2 = log2(max(textureGather(t_luma, vec2(c.x, e.y)), E)), q3 = log2(max(textureGather(t_luma, e), E));
        // (a gather: x lower left, y lower right, z upper right, w upper left)
        o_gap = 0.25 * (one(m, q0.y, vec4(q0.x, q1.x, q0.z, q2.z)) + one(vec2(n.x, m.y), q1.x, vec4(q0.y, q1.y, q1.w, q3.w)) +
                        one(vec2(m.x, n.y), q2.z, vec4(q2.w, q3.w, q0.y, q2.y)) + one(n, q3.w, vec4(q2.z, q3.z, q1.x, q3.x)));
    }
}

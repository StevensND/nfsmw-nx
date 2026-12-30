#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=1
// Port 1989 (2026-12-28): our form of FSR 3.1, pass 8 as in fsr3_sharpen_ps (what it does and why is said there), two 16-bit numbers
// an instruction (uam patches 15 and 19) wherever a colour or a share is worked out: 99 instructions in place of 125, and 2 of
// the least and greatest in place of 31, which this GPU does at half its rate. There is none of those for two 16-bit numbers,
// but a difference held to 0..1 tells both at once: with d = sat(b - a), a + d is the greater and b - d the less. The history has
// ten bits a channel, a 16-bit float eleven. The picture's own luma and colour, and all that is divided, stay in 32 bits.
// AMD FidelityFX Super Resolution 3.1, MIT.
//#include "fsr3_common.glsli"
layout(binding = 0) uniform sampler2D t_c;  // linear, 0 outside the picture (as a fetch there: no sharpening at the rim); Y Co Cg, chroma + 0.5
layout(location = 0) out vec4 o;

#define FU(x) floatBitsToUint(x)
#define F(x) uintBitsToFloat(x)
#define TEXEL2(x, y) dk_h2op(0x8000u, FU(x), FU(y), 0u)  // of a fetch: it writes halves itself
#define ADD2(a, b) dk_h2op(0u, a, b, 0u)
#define SUB2(a, b) dk_h2op(0x80u, a, b, 0u)
#define OVER2(a, b) dk_h2op(0x10080u, a, b, 0u)  // how far a is over b, or 0 (up to 1)

const uint ONE = 0xBC003C00u;  // (1, -1)
const uint TWO = 0xC0004000u;  // (2, -2)

// a neighbour: how far its luma is over and under the pixel's own (e); the least and the greatest of its red, green and blue (m):
// green + (-1, 1) * sat(|co| + (2, -2) * cg)
#define NEIGHBOUR(n, X, Y) uint e##n, m##n; { \
    vec4 t_ = textureLod(t_c, vec2(X, Y), 0.0); uint p_ = TEXEL2(t_.x, t_.y), q_ = TEXEL2(t_.z, t_.w); \
    e##n = dk_h2op(0x1000Au, p_, ONE, l2); \
    uint c_ = dk_h2op(0x9Cu, p_, FU(0.5), 0u), g_ = dk_h2op(0x100Au, q_, TWO, ONE); \
    uint s_ = dk_h2op(0x10100u, c_, g_, 0u); \
    g_ = dk_h2op(0x81Au, g_, FU(0.5), p_); \
    m##n = dk_h2op(0x42u, s_, ONE, g_); }

void main()
{
    vec2 p = gl_FragCoord.xy * hr.zw;
    vec4 e = textureLod(t_c, p, 0.0);
    uint l2 = dk_h2op(0x51u, ONE, FU(e.x), 0u);  // (-l, l)
    NEIGHBOUR(0, p.x, p.y - hr.w)
    NEIGHBOUR(1, p.x, p.y + hr.w)
    NEIGHBOUR(2, p.x - hr.z, p.y)
    NEIGHBOUR(3, p.x + hr.z, p.y)
    // the darkest (a) and the brightest (b) of the four, of the least and of the greatest
    uint d = OVER2(m1, m0), a = SUB2(m1, d), b = ADD2(m0, d);
    d = OVER2(m3, m2);
    uint a1 = SUB2(m3, d), b1 = ADD2(m2, d);
    a = SUB2(a, OVER2(a, a1));
    b = ADD2(b, OVER2(b1, b));
    float dark = F(dk_h2op(0x4008u, a, 0u, 0u)) / F(dk_h2op(0x4008u, b, 0u, 0u));
    float bright = F(dk_h2op(0x406Cu, b, ONE, 0u)) / F(dk_h2op(0x406Cu, a, ONE, 0u));
    float lobe = clamp(min(dark, bright) * (4.0 / 3.0), 0.0, 1.0);  // (0.25 of it, 0.1875 at most: four times that, over 0.75)
    lobe *= min(k1.y * (0.75 + 0.2357177734375 * e.a), 0.824951171875);  // (four times it; 0.3143 and 1.1 of 0.75)
    // the noise term: how far the pixel is from the four's mean, in the range of all five
    uint v = ADD2(e0, e1), w = ADD2(e2, e3), s = ADD2(v, w);
    e0 = ADD2(e0, OVER2(e1, e0));
    e2 = ADD2(e2, OVER2(e3, e2));
    e0 = ADD2(e0, OVER2(e2, e0));
#define SUM(x) F(dk_h2op(0x4038u, x, x, 0u))
    float over = F(dk_h2op(0x40B8u, s, s, 0u));  // the neighbours' lumas less four times the pixel's
    lobe *= clamp(1.0 - abs(over / SUM(e0) * 0.125), 0.0, 1.0);
    v = SUB2(v, w);
    float keep = clamp(SUM(v) / SUM(s) * 4.0, 0.0, 1.0);
    float k = lobe / (1.0 - lobe) * 0.25;
    k = fma(-k, keep, k);
    float y = fma(-over, k, e.x), r = y - e.z;
    o = vec4(r + e.y, y + e.z - 0.5, r - e.y + 1.0, 1.0);
}

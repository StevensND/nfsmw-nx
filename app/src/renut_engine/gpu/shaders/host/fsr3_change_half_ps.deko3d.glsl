#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=3
// Port 1990 (2026-12-28): our form of FSR 3.1, pass 2 as in fsr3_change_ps (what it does and why is said there), two of its four
// pixels at a time in 16-bit numbers (uam patches 15 and 19): 384 instructions in place of 592, and 23 of the kind this GPU does at
// half its rate (least, greatest, compare) in place of 267. It reads the lumas' logarithms, which pass 1 writes for it
// (fsr3_prepare_tone_ps: turned round, a fourteenth, 0 at a luma of 0.14: with 0 at white more spots of a picture got worse); 48 were
// taken here in every four pixels. A pair in order: with d = sat(b - a), a + d and b - d. AMD FidelityFX Super Resolution 3.1, MIT.
//#include "fsr3_common.glsli"
layout(binding = 0) uniform sampler2D t_tone;  // r16f
layout(binding = 1) uniform sampler2D t_tone_before;
layout(binding = 2) uniform sampler2D t_mvz;  // point
layout(location = 0) out vec2 o_gap;  // rg16f

#define FU(x) floatBitsToUint(x)
#define F(x) uintBitsToFloat(x)
#define PACK(x, y) dk_h2op(0x8000u, FU(x), FU(y), 0u)
#define SUB2(a, b) dk_h2op(0x80u, a, b, 0u)
#define ADD2(a, b) dk_h2op(0u, a, b, 0u)
#define OVER2(a, b) dk_h2op(0x10080u, a, b, 0u)          // how far a is over b, or 0
#define FARTHER2(a, b) dk_h2op(0x380u, a, b, 0u)         // |a| - |b|
#define POSITIVE2(a) dk_h2op(0x10011u, a, FU(65504.0), 0u)            // 1 where a > 0, 0 where not
#define NEGATIVE2(a) dk_h2op(0x10051u, a, FU(65504.0), 0u)            // 1 where a < 0
#define NOTNEGATIVE2(a) dk_h2op(0x10012u, a, FU(65504.0), 0x3C003C00u)  // 1 where a >= 0
#define PICK2(s, x, y) dk_h2op(2u, y, s, dk_h2op(0x42u, x, s, x))     // y where s is 1, x where it is 0: exact
#define TIMESX(a, f) F(dk_h2op(0x4011u, a, FU(f), 0u))
#define TIMESY(a, f) F(dk_h2op(0x401Du, a, FU(f), 0u))
#define SIGN2(a) dk_h2op(0x12u, dk_h2op(0x10012u, a, FU(65504.0), 0x38003800u), FU(2.0), 0xBC00BC00u)  // 1, 0 or -1
#define ZIPX(a, b) bitfieldInsert(a, b, 16, 16)
#define ZIPY(a, b) bitfieldInsert(b, a >> 16, 0, 16)

#define ORDER(a, b) { uint t_ = OVER2(b, a); a = ADD2(a, t_); b = SUB2(b, t_); }
// five in order, the greatest (the darkest) first
void sort5(inout uint y, inout uint l, inout uint r, inout uint u, inout uint d)
{
    ORDER(y, u) ORDER(l, d)
    ORDER(y, r) ORDER(l, u)
    ORDER(y, l) ORDER(r, d)
    ORDER(l, r) ORDER(u, d)
    ORDER(r, u)
}

// Walking both lists from their darkest: the least gap of all the pairs met, before less now, for two pixels.
uint walk(uint a0, uint a1, uint a2, uint a3, uint a4, uint b0, uint b1, uint b2, uint b3, uint b4)
{
    sort5(a0, a1, a2, a3, a4);
    sort5(b0, b1, b2, b3, b4);
    uint d = SUB2(b0, a0), least = d, s;
#define NEXT d = SUB2(b0, a0); s = FARTHER2(least, d); s = POSITIVE2(s); least = PICK2(s, least, d);
    s = NEGATIVE2(d); a0 = PICK2(s, a0, a1); a1 = PICK2(s, a1, a2); a2 = PICK2(s, a2, a3); a3 = PICK2(s, a3, a4);
    s = SUB2(b0, a0); s = NOTNEGATIVE2(s); b0 = PICK2(s, b0, b1); b1 = PICK2(s, b1, b2); b2 = PICK2(s, b2, b3); b3 = PICK2(s, b3, b4);
    NEXT
    s = NEGATIVE2(d); a0 = PICK2(s, a0, a1); a1 = PICK2(s, a1, a2); a2 = PICK2(s, a2, a3);
    s = SUB2(b0, a0); s = NOTNEGATIVE2(s); b0 = PICK2(s, b0, b1); b1 = PICK2(s, b1, b2); b2 = PICK2(s, b2, b3);
    NEXT
    s = NEGATIVE2(d); a0 = PICK2(s, a0, a1); a1 = PICK2(s, a1, a2);
    s = SUB2(b0, a0); s = NOTNEGATIVE2(s); b0 = PICK2(s, b0, b1); b1 = PICK2(s, b1, b2);
    NEXT
    s = NEGATIVE2(d); a0 = PICK2(s, a0, a1);
    s = SUB2(b0, a0); s = NOTNEGATIVE2(s); b0 = PICK2(s, b0, b1);
    NEXT
    return least;
}

#define GATHER(n, t, q) uint n##0, n##1; { vec4 t_ = textureGather(t, q); n##0 = PACK(t_.x, t_.y); n##1 = PACK(t_.z, t_.w); }
// a gap's sign, 0 where its place before was outside the picture; the least of the pair over the greatest, with that sign
#define GAP(w, TIMES, SIGN, p) { vec2 a_ = abs(p + middle); float s_ = SIGN(sg, float(max(a_.x, a_.y) <= 0.5)); signs += s_; o_gap.x -= s_ * exp2(-abs(TIMES(w, 14.0))); }

void main()
{
    o_gap = vec2(0.0);
    if (k0.x == 0.0) {
        // (m and n: the upper left corners of the first and of the second column and row, held to the picture: with an odd size the
        // last ones have none, and would count half; then with the jitter. p0 to p3: such a corner where the pixel was before.)
        vec2 c = floor(gl_FragCoord.xy) * 2.0 * lr.zw, e = c + lr.zw, j = jit.zw * lr.zw, m = c + j, n = min(e, 1.0 - lr.zw) + j, middle = 0.5 * lr.zw - 0.5;
        vec4 vx = textureGather(t_mvz, e, 0), vy = textureGather(t_mvz, e, 1);  // (a gather: lower left, lower right, upper right, upper left)
        vec2 p0 = m + vec2(vx.w, vy.w), p1 = vec2(n.x, m.y) + vec2(vx.z, vy.z), p2 = vec2(m.x, n.y) + vec2(vx.x, vy.x), p3 = n + vec2(vx.y, vy.y);
        GATHER(y, t_tone, e)
        GATHER(l, t_tone, vec2(c.x, e.y))
        GATHER(r, t_tone, vec2(e.x + lr.z, e.y))
        GATHER(u, t_tone, vec2(e.x, c.y))
        GATHER(d, t_tone, vec2(e.x, e.y + lr.w))
// the four texels around that corner, and around the lower right one: the pixel, and the four beside it
#define BEFORE(n, p) GATHER(n##g, t_tone_before, p) GATHER(n##h, t_tone_before, p + lr.zw)
        BEFORE(a, p2) BEFORE(b, p3)
        uint w0 = walk(y0, l0, r0, u0, d0, ZIPY(ag0, bg0), ZIPX(ag0, bg0), ZIPX(ah1, bh1), ZIPX(ag1, bg1), ZIPX(ah0, bh0));
        BEFORE(f, p1) BEFORE(q, p0)
        uint w1 = walk(y1, l1, r1, u1, d1, ZIPY(fg0, qg0), ZIPX(fg0, qg0), ZIPX(fh1, qh1), ZIPX(fg1, qg1), ZIPX(fh0, qh0));
        float signs = 0.0;
        uint sg = SIGN2(w0);
        GAP(w0, TIMESX, TIMESX, p2)
        GAP(w0, TIMESY, TIMESY, p3)
        sg = SIGN2(w1);
        GAP(w1, TIMESX, TIMESX, p1)
        GAP(w1, TIMESY, TIMESY, p0)
        o_gap = 0.25 * vec2(o_gap.x + signs, signs);
    }
}

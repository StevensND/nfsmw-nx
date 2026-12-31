#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=10
// Port 1341 (2026-12-27): our form of FSR 3.1, pass 7 (the output's size), AMD's accumulate term for term: the new colour from nine
// samples of the scene (Lanczos, its width by what is known of the pixel) and their clamp, the box of their weighted mean and
// deviation the history is held to, the locks and the weights. Ours: the history is moved by Catmull-Rom (five bilinear taps; AMD's
// is Lanczos, the peers' bilinear) and is Y Co Cg in 10 bits, its rounding another in every frame, so that what the frames add is
// right on average; the locks have a texture of their own (AMD: the history's alpha), here as halves of AMD's 0 to 2. The nine
// samples' sums are made two channels at a time in halves, as differences from the middle one. AMD FidelityFX Super Resolution 3.1, MIT.
//#include "fsr3_common.glsli"
layout(binding = 0) uniform sampler2D t_ycc;
layout(binding = 1) uniform sampler2D t_history;
layout(binding = 2) uniform sampler2D t_mvz;  // point
layout(binding = 3) uniform sampler2D t_sig;
layout(binding = 4) uniform sampler2D t_li;
layout(binding = 5) uniform sampler2D t_lock;  // point; the new ones, at the scene's size
layout(binding = 6) uniform sampler2D t_held;  // the locks after the frame before
layout(binding = 7) uniform sampler2D t_change;
layout(binding = 8) uniform sampler2D t_lo;  // point; the range of the nine samples
layout(binding = 9) uniform sampler2D t_hi;
layout(location = 0) out vec4 o;       // rgb10a2: Y Co Cg, chroma + 0.5; 1 where the picture stands (for the sharpening)
layout(location = 1) out float o_held;  // r16: half the lock (0 to 2)

// dk_h2op(ctl, a, b, c): one HADD2 / HMUL2 / HFMA2 on two halves packed in a uint (uam patches 15 and 19)
#define FU(x) floatBitsToUint(x)
#define TEXEL2(x, y) dk_h2op(0x8000u, FU(x), FU(y), 0u)  // of a fetch: it writes halves itself
#define FIRST(x) dk_h2op(5u, FU(x), 0x3C00u, 0u)         // (x, 0)
#define PAIR(x, y) dk_h2op(6u, FU(y), 0x3C000000u, FIRST(x))
#define ADD2(a, b) dk_h2op(0u, a, b, 0u)
#define SUB2(a, b) dk_h2op(0x80u, a, b, 0u)
#define MUL2(a, b) dk_h2op(1u, a, b, 0u)
#define MUL2F(a, f) dk_h2op(0x11u, a, FU(f), 0u)     // f: a float for both
#define FMA2(a, b, c) dk_h2op(2u, a, b, c)
#define FMA2F(a, f, c) dk_h2op(0x12u, a, FU(f), c)
#define FMA2X(a, b, c) dk_h2op(0x22u, a, b, c)       // b's first for both
#define FMA2Y(a, b, c) dk_h2op(0x32u, a, b, c)
#define LESS2(c, a) dk_h2op(0x42u, a, a, c)          // c - a * a
#define SAT2F(a, f) dk_h2op(0x10010u, a, FU(f), 0u)  // a + f, 0 to 1
#define FX(p) uintBitsToFloat(dk_h2op(0x4000u, p, 0u, 0u))
#define FY(p) uintBitsToFloat(dk_h2op(0x400Cu, p, 0u, 0u))

float sat(float x) { return clamp(x, 0.0, 1.0); }

void main()
{
    vec2 fc = gl_FragCoord.xy, uv = fc * hr.zw, c = fc * acc2.xy, cj = c + acc0.xy;
    // (at 1.5 times every third pixel's middle lies between two of the scene's: the later one's samples, as AMD's rounding has it)
    vec2 b = floor(c + 0.001), m = (b + 0.5) * lr.zw, d0 = b - cj;
    vec2 v = textureLod(t_mvz, m, 0.0).xy;
    vec4 r = textureLod(t_sig, uv + acc1.xy, 0.0);
    float li = textureLod(t_li, uv, 0.0).x, far = textureLod(t_change, (c + jit.xy) * 0.5 * k2.xy, 0.0).y;
    vec2 pu = uv + v, v4 = v * vec2(3840.0, 2160.0);
    float vel = sqrt(dot(v4, v4)), react = r.x, dis = r.y, sc = r.z, acc = r.w * float(r.w > 0.015);
    // Catmull-Rom without its four corners (the two middle taps of an axis are one bilinear tap); p, n3, nm: the outer weights, negative
    vec2 x = pu * hr.xy - 0.5, fl = floor(x), g = x - fl, cc = (fl + 0.5) * hr.zw;
    vec2 p = g * (0.5 - 0.5 * g), n3 = p * -g, nm = -p - n3, w12 = 1.0 + p;
    vec2 t12 = cc + g * (0.5 + g * (2.0 - 1.5 * g)) / w12 * hr.zw, t0 = cc - hr.zw, t3 = (fl + 2.5) * hr.zw;
    float inv = 1.0 / (1.0 - p.x * p.y);
    vec2 wi = w12 * inv;
    vec3 h = textureLod(t_history, t12, 0.0).rgb * (w12.x * wi.y);
    h = textureLod(t_history, vec2(t0.x, t12.y), 0.0).rgb * (nm.x * wi.y) + h;
    h = textureLod(t_history, vec2(t3.x, t12.y), 0.0).rgb * (n3.x * wi.y) + h;
    h = textureLod(t_history, vec2(t12.x, t0.y), 0.0).rgb * (nm.y * wi.x) + h;
    h = textureLod(t_history, vec2(t12.x, t3.y), 0.0).rgb * (n3.y * wi.x) + h;
    // (AMD's deringing, for the luma: no further than the four middle samples, or a dark pole gets a pale edge)
    vec4 mid = textureGather(t_history, cc + 0.5 * hr.zw, 0);
    h.x = min(max(h.x, min(min(mid.x, mid.y), min(mid.z, mid.w))), max(max(mid.x, mid.y), max(mid.z, mid.w)));
    // the lock: what is left of the old one, and a new one if a sample of the scene that has one falls on this very pixel
    vec2 n = abs(pu - 0.5), n1 = abs(uv - v - 0.5);
    float live = float(max(n.x, n.y) + k0.x <= 0.5);  // (0: no history here)
    float less = max(sc, max(react, dis)), held = sat(textureLod(t_held, pu, 0.0).x - less) * live, old = sat(held * 2.0 - 1.0);
    vec2 e0 = cj + acc0.zw, q = ceil(e0);
    float lock = texelFetch(t_lock, ivec2(q), 0).x * (0.5 - 0.5 * react);
    q -= e0;
    held = sat(held + (q.x < acc2.x && q.y < acc2.y ? lock : 0.0));
    o_held = max(n1.x, n1.y) > 0.5 ? 0.0 : sat(held - k0.y * (0.5 - 0.5 * less));
    float hw = min(acc, acc + (0.15 - acc) * sat(vel * 2.0));
    // the nine samples around. The box's weights, exp(-2.3 d^2), by the middle one's; the Lanczos' window, 1 - (k d / 2)^2, held to 0
    float k = 1.0 + acc1.z * min(min(1.0 - sc, sat(hw * 5.0)), 1.0 - dis * 0.5), kk = k * k * -0.25;
    vec4 e = exp2(vec4(d0, -d0) * 6.6363991 - 3.3181996);
    vec2 da = 1.0 - 2.0 * d0, l1 = d0 * d0 * kk + vec2(1.0, 0.0), la = da * kk + l1, lb = (2.0 - da) * kk + l1;
    vec2 ma = m - lr.zw, mb = m + lr.zw;
    // (differences from the middle sample: it adds nothing itself, and the deviation keeps its bits)
    vec3 t = textureLod(t_ycc, m, 0.0).xyz;
    uint ta = PAIR(t.x, t.y), tb = FIRST(t.z), lx = PAIR(la.x, l1.x), ly = PAIR(la.y, l1.y), z2;
    uint z0 = SAT2F(lx, la.y), z1 = SAT2F(lx, l1.y), zb = SAT2F(lx, lb.y), zr = SAT2F(ly, lb.x);
    float zc = sat(lb.x + lb.y), zz = zc * zc;
#define LANCZOS(z) z2 = MUL2(z, z); z = MUL2(z2, FMA2F(z, -0.75, z2));
    LANCZOS(z0) LANCZOS(z1) LANCZOS(zb) LANCZOS(zr)
    zc = zz * (zc * -0.75 + zz);
#define SAMPLE(i, X, Y, W) vec4 y##i = textureLod(t_ycc, vec2(X, Y), 0.0); \
    uint a##i = SUB2(TEXEL2(y##i.x, y##i.y), ta), b##i = SUB2(TEXEL2(y##i.z, y##i.w), tb), wa##i = MUL2F(a##i, W), wb##i = MUL2F(b##i, W);
    SAMPLE(0, ma.x, ma.y, e.x * e.y)
    SAMPLE(1, m.x, ma.y, e.y)
    uint m1a = ADD2(wa0, wa1), m1b = ADD2(wb0, wb1), m2a = FMA2(wa1, a1, MUL2(wa0, a0)), m2b = FMA2(wb1, b1, MUL2(wb0, b0));
    uint sa = FMA2Y(a1, z0, dk_h2op(0x21u, a0, z0, 0u)), sb = FMA2Y(b1, z0, dk_h2op(0x21u, b0, z0, 0u));
#define ADD(i, LANE, Z) m1a = ADD2(m1a, wa##i); m1b = ADD2(m1b, wb##i); m2a = FMA2(wa##i, a##i, m2a); m2b = FMA2(wb##i, b##i, m2b); sa = LANE(a##i, Z, sa); sb = LANE(b##i, Z, sb);
    SAMPLE(2, mb.x, ma.y, e.z * e.y) ADD(2, FMA2X, zr)
    SAMPLE(3, ma.x, m.y, e.x) ADD(3, FMA2X, z1)
    SAMPLE(4, mb.x, m.y, e.z) ADD(4, FMA2Y, zr)
    SAMPLE(5, ma.x, mb.y, e.x * e.w) ADD(5, FMA2X, zb)
    SAMPLE(6, m.x, mb.y, e.w) ADD(6, FMA2Y, zb)
    SAMPLE(7, mb.x, mb.y, e.z * e.w) ADD(7, FMA2F, zc)
    uint zs = ADD2(ADD2(z0, z1), ADD2(zb, zr));
    float lw = FX(zs) + FY(zs) + zc, bi = 1.0 / ((e.x + 1.0 + e.z) * (e.y + 1.0 + e.w)), si = 1.0 / max(lw, 1.5234375e-5);
    m1a = MUL2F(m1a, bi);
    m1b = MUL2F(m1b, bi);
    m2a = LESS2(MUL2F(m2a, bi), m1a);
    m2b = LESS2(MUL2F(m2b, bi), m1b);
    vec3 m1 = vec3(FX(m1a), FY(m1a), FX(m1b)) + t, var = abs(vec3(FX(m2a), FY(m2a), FX(m2b)));
    vec3 col = vec3(FX(sa), FY(sa), FX(sb)) * si + t;
    col = min(max(col, textureLod(t_lo, m, 0.0).xyz), textureLod(t_hi, m, 0.0).xyz);
    float cw = lw * 0.185;
    if (acc * live == 0.0) {
        col = m1;
        cw = 1.0;
        hw = 0.0;
    }
    // out of the box: back to its edge, less so where the luma is unstable or locked
    float bs = 3.0 - 2.0 * max(max(sat(vel * 0.05), sat(0.75 - far)), max(1.0 - acc, max(sqrt(react), sc)));
    bs *= bs;
    vec3 off = h - m1, vi = 1.0 / vec3(var.x * 2.89 * bs + 1e-7, var.yz * bs + 1e-7);
    float l2 = off.x * off.x * vi.x + off.y * off.y * vi.y + off.z * off.z * vi.z, f = min(inversesqrt(l2), 1.0);
    f += (1.0 - f) * sat(max(li, old) * acc * (1.0 - dis));
    h = off * f + m1;
    h += (col - h) * sat(cw / max(hw + cw, 6.1e-5));
    float nz = dot(fc, vec2(0.754877666, 0.569840296)) + k0.z;
    nz = nz - floor(nz) - 0.5;
    o = vec4(nz * (1.0 / 1023.0) + h.x, (abs(nz) * 2.0 - 0.5) * (1.0 / 1023.0) + h.y, nz * (-1.0 / 1023.0) + h.z, sat(1.25 - vel * 0.8333));
}

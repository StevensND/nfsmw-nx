#version 460
// banjo-dk ubo=0x20 ssbo=0x1000 tex=5
// Port 1341 (2026-12-27): our form of FSR 3.1, pass 5 (the scene's size): AMD's disocclusion, motion divergence, accumulation and new
// locks in one, and the range of the 3x3's colours for the accumulation (every output pixel over one of the scene has the same).
// AMD FidelityFX Super Resolution 3.1, MIT.
// Port 1991 (2026-12-28): this is fsr3_state_ps, the range of the nine colours in 16-bit numbers (uam patches 15 and 19): 66
// instructions at the full rate in place of 48 of the least and greatest at half of it, 26 registers in place of 43.
//#include "fsr3_common.glsli"
layout(binding = 0) uniform sampler2D t_mvz;  // point
layout(binding = 1) uniform sampler2D t_luma;
layout(binding = 2) uniform sampler2D t_change;
layout(binding = 3) uniform sampler2D t_acc_before;
layout(binding = 4) uniform sampler2D t_ycc;
layout(binding = 12, std430) readonly buffer Fsr3Moved { uint moved[]; };
layout(location = 0) out vec4 o_sig;    // rgba8: divergence, disocclusion, shading change, accumulation
layout(location = 1) out float o_acc;   // r8: the accumulation + 1/3
layout(location = 2) out float o_lock;  // r8: the new lock
layout(location = 3) out vec4 o_lo;     // rgb10a2: the least and
layout(location = 4) out vec4 o_hi;     // the greatest of the nine Y Co Cg

float mx4(vec4 v) { return max(max(v.x, v.y), max(v.z, v.w)); }
float mn4(vec4 v) { return min(min(v.x, v.y), min(v.z, v.w)); }
float sat(float x) { return clamp(x, 0.0, 1.0); }
#define HALF(key) uintBitsToFloat(dk_h2op(0x4100u, key, 0u, 0u))  // the low half without its sign (uam patch 15): the key's depth

#define PACK(x, y) dk_h2op(0x8000u, floatBitsToUint(x), floatBitsToUint(y), 0u)
#define ADD2(a, b) dk_h2op(0u, a, b, 0u)
#define SUB2(a, b) dk_h2op(0x80u, a, b, 0u)
#define OVER2(a, b) dk_h2op(0x10080u, a, b, 0u)  // how far a is over b, or 0
#define FX(p) uintBitsToFloat(dk_h2op(0x4000u, p, 0u, 0u))
#define FY(p) uintBitsToFloat(dk_h2op(0x400Cu, p, 0u, 0u))

void main()
{
    vec2 fc = gl_FragCoord.xy, uv = fc * lr.zw;
    vec4 s = textureLod(t_mvz, uv, 0.0);
    vec2 pu = uv + s.xy, v4 = s.xy * vec2(3840.0, 2160.0);
    float z = s.z, vel = sqrt(dot(v4, v4));
    // disocclusion: all of this frame's surfaces that were at this place the frame before were nearer (the pass before carried them
    // there; its frames count down, so a key of this one is below every other's). A surface that was not makes the sum great: none.
    vec2 at = clamp(fc - 0.5 + s.xy * lr.xy * float(vel > 0.25 + 0.5 * sat(z * 0.01)), vec2(0.0), lr.xy - 1.0005), fl = floor(at), f = at - fl;
    uint i = uint(fl.y * lr.x + fl.x), row = i + uint(lr.x), below = (uint(k0.w) + 1u) << 15;
    vec4 w = vec4(1.0 - f.x, f.x, 1.0 - f.x, f.x) * vec4(1.0 - f.y, 1.0 - f.y, f.y, f.y);
    float kz = k1.w * z, sum = 0.0, all_w = 0.0;
#define ONE(I, W) { uint key = moved[I]; float gap = key < below ? z - HALF(key) : 0.0, on = W > 0.00061 ? W : 0.0; sum += (gap > 0.0 ? sat(kz / gap) : 1e6) * on; all_w += on; }
    ONE(i, w.x) ONE(i + 1u, w.y) ONE(row, w.z) ONE(row + 1u, w.w)
    float dis = sat(1.0 - sum / all_w);
    float sc = textureLod(t_change, (fc - jit.xy) * 0.5 * k2.xy, 0.0).x;
    // motion divergence: what is there now moves slower than this
    vec3 q = textureLod(t_mvz, pu, 0.0).xyz;
    vec2 q4 = q.xy * vec2(3840.0, 2160.0);
    float react = sat(1.0 - sqrt(dot(q4, q4)) / (vel + 1e-6)) * (min(q.z, z) / max(q.z, z)) * sat(vel * 0.1);
    vec2 n = abs(pu - 0.5);
    float acc = textureLod(t_acc_before, pu, 0.0).x * float(max(n.x, n.y) + k0.x <= 0.5);
    acc -= acc * sc;
    acc += (min(-1.0 / 3.0, acc) - acc) * dis;
    acc *= float(acc > 0.015);  // (what is below 0 too: it builds up from the next frame on)
    // locks: a pixel far (0.9 of the 3x3's range) from one of its neighbours, with no 2x2 around it all like it
    vec2 a = uv - lr.zw, b = uv + lr.zw;
    vec4 Ya = textureGather(t_luma, uv - 0.5 * lr.zw, 0), Yb = textureGather(t_luma, uv + 0.5 * lr.zw, 0);
    float tr = textureLod(t_luma, vec2(b.x, a.y), 0.0).x, bl = textureLod(t_luma, vec2(a.x, b.y), 0.0).x, y = Ya.y;
    vec4 qn = vec4(min(min(Ya.x, Ya.z), Ya.w), min(min(Yb.x, Yb.z), Yb.y), min(min(Ya.z, Yb.z), tr), min(min(Ya.x, Yb.x), bl));
    vec4 qx = vec4(max(max(Ya.x, Ya.z), Ya.w), max(max(Yb.x, Yb.z), Yb.y), max(max(Ya.z, Yb.z), tr), max(max(Ya.x, Yb.x), bl));
    float mn = min(mn4(qn), y), mx = max(mx4(qx), y), th = 0.9 * (mx - mn);
    float lock = max(min(y - mn, y - mx4(qn)), min(mx - y, mn4(qx) - y)) >= th ? 1.0 - mn / max(mx, 1e-4) : 0.0;
    o_lock = lock > 0.01 ? lock : 0.0;
    o_acc = acc + 1.0 / 3.0;
    o_sig = vec4(react, dis, sc, acc);
    // (two of a colour's numbers an instruction, 16 bits each: nine of ten bits' numbers come through that whole)
#define TEXEL(n, X, Y) uint n##p, n##q; { vec4 t_ = textureLod(t_ycc, vec2(X, Y), 0.0); n##p = PACK(t_.x, t_.y); n##q = PACK(t_.z, t_.w); }
#define PAIR(a, b, lo, hi) { uint d_ = OVER2(a, b); lo = SUB2(a, d_); hi = ADD2(b, d_); }
#define WIDEN(a, b) { uint l_, h_; PAIR(a, b, l_, h_) lo = SUB2(lo, OVER2(lo, l_)); hi = ADD2(hi, OVER2(h_, hi)); }
#define ALL(k, lo_, hi_) { uint lo, hi; PAIR(t0##k, t1##k, lo, hi) WIDEN(t2##k, t3##k) WIDEN(t4##k, t5##k) WIDEN(t6##k, t7##k) lo_ = SUB2(lo, OVER2(lo, t8##k)); hi_ = ADD2(hi, OVER2(t8##k, hi)); }
    TEXEL(t0, a.x, a.y) TEXEL(t1, uv.x, a.y) TEXEL(t2, b.x, a.y) TEXEL(t3, a.x, uv.y) TEXEL(t4, uv.x, uv.y) TEXEL(t5, b.x, uv.y) TEXEL(t6, a.x, b.y) TEXEL(t7, uv.x, b.y) TEXEL(t8, b.x, b.y)
    uint lop, hip, loq, hiq;
    ALL(p, lop, hip)
    ALL(q, loq, hiq)
    o_lo.xyz = vec3(FX(lop), FY(lop), FX(loq));
    o_hi.xyz = vec3(FX(hip), FY(hip), FX(hiq));
}

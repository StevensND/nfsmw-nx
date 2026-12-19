#version 460
// banjo-dk ubo=0x20 ssbo=0x0 tex=1
// pgr4-nx (2026-12-11, the user: FSR 1 at 2.5-3.0 ms): fsr_flat_ps.hlsl's pass for the deko3d back end, by hand
// (tools/deko3d_host_shader.py takes this file in place of the HLSL's chain): the bilinear sample into EASU's texture and
// the UI target, and the mask (1 EASU and RCAS, 0.5 RCAS alone, 0 neither). EASU's test is fsr_easu_ps.deko3d.glsl's
// own, the same code (the same position, gathers, packed halves and compare), so a pixel EASU's pass skips is one EASU
// would have given the bilinear sample. RCAS's test is on the 12 taps' green (fsr_flat_ps.hlsl says why it is enough),
// in these halves, less 1/512 for the halves' rounding and the stored colours'; the image's edge pixels always take RCAS
// (its loads past the edge read zero). The source is BOUND (binding 0, the linear clamp sampler; render/ui_scale.cpp).

layout(std140, binding = 5) uniform type_ConstantBuffer_UtilityPush
{
    vec2 scale;      // 1 / the source's size
    vec2 translate;  // the source's size / the output's
    uint textureIndex;
    uint samplerIndex;
    float param0;    // the flat threshold (renut_fsr_flat)
    float param1;
} g_Push;

layout(binding = 0) uniform sampler2D dk_src;

layout(location = 0) in vec2 in_var_TEXCOORD0;
layout(location = 0) out vec4 out_var_SV_Target0;  // EASU's texture
layout(location = 1) out vec4 out_var_SV_Target1;  // the UI target

#define H2_ADD 0u
#define H2_YY 3u
#define H2_SWA(s) ((s) << 2)
#define H2_OUTF 16384u
#define H2_PACK 32768u
#define FU(x) floatBitsToUint(x)
#define UF(x) uintBitsToFloat(x)
float h2x(uint p) { return UF(dk_h2op(H2_ADD | H2_OUTF, p, 0u, 0u)); }
float h2y(uint p) { return UF(dk_h2op(H2_ADD | H2_OUTF | H2_SWA(H2_YY), p, 0u, 0u)); }

void main()
{
    vec4 bilinear = textureLod(dk_src, in_var_TEXCOORD0, 0.0);
    vec2 rcpIn = g_Push.scale;
    vec2 pp = gl_FragCoord.xy * g_Push.translate - 0.5;  // (fsr_easu_ps.deko3d.glsl's, to the letter)
    vec2 fp = floor(pp);
    vec2 p0 = (fp + vec2(1.0, -1.0)) * rcpIn;  // b c (x y)
    vec2 p1 = (fp + vec2(0.0, 1.0)) * rcpIn;   // i j f e
    vec2 p2 = (fp + vec2(2.0, 1.0)) * rcpIn;   // k l h g
    vec2 p3 = (fp + vec2(1.0, 2.0)) * rcpIn;   // n o (x y)
#define GH(P, C, LO, HI) uint LO = 0u, HI = 0u; { vec4 q = textureGather(dk_src, P, C); \
    LO = dk_h2op(H2_PACK, FU(q.x), FU(q.y), 0u); HI = dk_h2op(H2_PACK, FU(q.z), FU(q.w), 0u); }
#define GH1(P, C, LO) uint LO = 0u; { vec4 q = textureGather(dk_src, P, C); LO = dk_h2op(H2_PACK, FU(q.x), FU(q.y), 0u); }
    GH(p1, 1, ijG, feG)
    GH(p2, 1, klG, hgG)
    GH(p1, 0, ijR, feR)
    GH(p1, 2, ijB, feB)
    GH(p2, 0, klR, hgR)
    GH(p2, 2, klB, hgB)
    GH1(p0, 1, bcG)
    GH1(p3, 1, noG)
    // EASU's flat test (fsr_easu_ps.deko3d.glsl's lines, f g j k in R, G and B).
    vec3 f3 = vec3(h2x(feR), h2x(feG), h2x(feB)), g3 = vec3(h2y(hgR), h2y(hgG), h2y(hgB));
    vec3 j3 = vec3(h2y(ijR), h2y(ijG), h2y(ijB)), k3 = vec3(h2x(klR), h2x(klG), h2x(klB));
    vec3 min4 = min(min(f3, g3), min(j3, k3));
    vec3 max4 = max(max(f3, g3), max(j3, k3));
    vec3 range4 = max4 - min4;
    bool easu = !(max(max(range4.r, range4.g), range4.b) < g_Push.param0);
    // RCAS's: the 12 taps' green.
    float gMax = max(max(max(h2x(bcG), h2y(bcG)), max(h2x(noG), h2y(noG))),
                     max(max(h2y(feG), h2x(ijG)), max(h2x(hgG), h2y(klG))));
    float gMin = min(min(min(h2x(bcG), h2y(bcG)), min(h2x(noG), h2y(noG))),
                     min(min(h2y(feG), h2x(ijG)), min(h2x(hgG), h2y(klG))));
    gMax = max(gMax, max4.g);
    gMin = min(gMin, min4.g);
    // The output's size from the push (1 / (scale * translate), within a hundredth): its edge pixels.
    vec2 outSize = 1.0 / (rcpIn * g_Push.translate);
    bool edge = gl_FragCoord.x < 1.0 || gl_FragCoord.y < 1.0 || gl_FragCoord.x > outSize.x - 1.0 ||
                gl_FragCoord.y > outSize.y - 1.0;
    bool rcas = edge || !(gMax - gMin < g_Push.param0 - (1.0 / 512.0));
    out_var_SV_Target0 = bilinear;
    out_var_SV_Target1 = bilinear;
    gl_FragDepth = easu ? 1.0 : (rcas ? 0.5 : 0.0);
}

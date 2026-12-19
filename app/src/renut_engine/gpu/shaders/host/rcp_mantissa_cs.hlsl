// ssasr-nx (2026-12-01, the shader work's second set): the GPU's reciprocal of every single's significand, made once at
// start (render/draw.cpp, backend/video.cpp RequestRcpTableLocked): with it the CPU makes MUFU.RCP of any single bit for
// bit (the significand's from the table, the exponent its own), so the preshader (tools/deko3d_glsl_opt.py, constant
// 1408) can take reciprocals of uniform values. Then test values the CPU's model is checked against before it is used:
// reciprocals across the exponents, of zeros, infinities, NaN, denormals and tiny results, and min / max of NaN, zeros
// and infinities (the preshader's FMNMX).
//   set 0 : bindless Texture2D table (t0, space0), not read
//   set 1 : RWByteAddressBuffer      (u0, space1): words [0, 2^23) the significands' reciprocals, then kRcpTests test
//           reciprocals, then 2 x kMinMaxTests min / max results
//   push  : in target_readback_cs's layout (TargetReadbackPush), unused

struct RcpMantissaPush
{
    uint pad0;
    uint pad1;
    uint pad2;
    uint pad3;
    uint pad4;
    uint pad5;
    uint pad6;
    uint pad7;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<RcpMantissaPush> g_Push;
#else
ConstantBuffer<RcpMantissaPush> g_Push : register(b0, space2);
#endif

RWByteAddressBuffer g_Words : register(u0, space1);

static const uint kMantissas = 8388608u;  // 2^23
static const uint kRcpTests = 4096u;
static const uint kMinMaxTests = 16u;

// The test inputs, as render/draw.cpp's RcpTestInput makes them: 32 special values, then hashed ones.
static const uint kSpecial[32] = {
    0x00000000u, 0x80000000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7FFFFFFFu, 0x00000001u, 0x807FFFFFu,
    0x00800000u, 0x80800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x7E800000u, 0x7EC00000u, 0x7F000000u, 0x7F400000u,
    0x3F800000u, 0xBF800000u, 0x40000000u, 0x3F000000u, 0x40400000u, 0x3FC00000u, 0x00FFFFFFu, 0x01000000u,
    0x7E7FFFFFu, 0x7EFFFFFFu, 0x3F7FFFFFu, 0x3F800001u, 0x447A0000u, 0x3A83126Fu, 0x4B800000u, 0x34000000u};
static const uint kMinMaxA[16] = {
    0x7FC00000u, 0x3F800000u, 0x00000000u, 0x80000000u, 0x7FC00000u, 0xFF7FFFFFu, 0x7F800000u, 0xFF800000u,
    0x00000001u, 0x80000001u, 0x3F800000u, 0xBF800000u, 0x7FC00000u, 0x7F7FFFFFu, 0x80000000u, 0x3F000000u};
static const uint kMinMaxB[16] = {
    0x3F800000u, 0x7FC00000u, 0x80000000u, 0x00000000u, 0xFF7FFFFFu, 0x7FC00000u, 0x7F7FFFFFu, 0xFF7FFFFFu,
    0x00000000u, 0x00000000u, 0x40000000u, 0x3F800000u, 0x7FC00000u, 0x7F800000u, 0x3F800000u, 0xBF000000u};

uint RcpTestInput(uint k)
{
    if (k < 32u)
        return kSpecial[k];
    const uint h = k * 2654435761u;
    const uint e = 1u + (h >> 24) % 254u;
    const uint m = (h * 2246822519u) >> 9;
    return ((k & 1u) << 31) | (e << 23) | (m & 0x7FFFFFu);
}

[numthreads(256, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x;
    if (i < kMantissas)
    {
        const float m = asfloat(0x3F800000u | i);
        g_Words.Store(i * 4u, asuint(1.0f / m));
        return;
    }
    const uint k = i - kMantissas;
    if (k < kRcpTests)
    {
        g_Words.Store(i * 4u, asuint(1.0f / asfloat(RcpTestInput(k))));
        return;
    }
    const uint t = k - kRcpTests;
    if (t < kMinMaxTests)
    {
        const float a = asfloat(kMinMaxA[t]), b = asfloat(kMinMaxB[t]);
        g_Words.Store((kMantissas + kRcpTests + 2u * t) * 4u, asuint(min(a, b)));
        g_Words.Store((kMantissas + kRcpTests + 2u * t + 1u) * 4u, asuint(max(a, b)));
    }
}

// ssasr-nx (2026-12-01, the Sunshine Tour shader work): the GPU's own reciprocals of 1 .. count, made once (render/
// draw.cpp RequestRcpTableLocked): word n - 1 is the bits of 1.0 / n as this GPU's division gives them (deko3d: uam
// lowers x / y to MUFU.RCP of y times x, so 1.0 / n is MUFU.RCP of n). The game shaders' texel steps K / size then take
// these bits (tools/deko3d_glsl_opt.py pass rcptab): the same reciprocal, so the same pixels.
//   set 0 : bindless Texture2D table (t0, space0), not read
//   set 1 : RWByteAddressBuffer      (u0, space1), the table
//   push  : in target_readback_cs's layout (TargetReadbackPush): word 0 the count

struct RcpTablePush
{
    uint count;
    uint pad0;
    uint pad1;
    uint pad2;
    uint pad3;
    uint pad4;
    uint pad5;
    uint pad6;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<RcpTablePush> g_Push;
#else
ConstantBuffer<RcpTablePush> g_Push : register(b0, space2);
#endif

RWByteAddressBuffer g_Words : register(u0, space1);

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_Push.count)
        return;
    const float n = float(id.x + 1u);
    g_Words.Store(id.x * 4u, asuint(1.0f / n));
}

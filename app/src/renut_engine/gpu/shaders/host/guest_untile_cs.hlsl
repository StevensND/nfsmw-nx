// Port 1187 (mf2_nx, MasaGratoR, 2026-12-26; its stream_convert_cs.glsl UntileBlocks, 2026-11-05): a large level of a
// tiled 2D or cube texture untiled and byte-swapped by the GPU: the render thread copies the level's tiled bytes as they
// are into the upload ring, one thread here a block writes them as rows of host blocks (4, 8 or 16 bytes a block, kept as
// they are), which are then copied into the image. A shader of its own, not a mode of stream_convert_cs (which is on the
// draws' path). See render/gpu_untile.cpp.
//   set 0 : RWByteAddressBuffer[2] (u0, space0): the upload chunk, the slot's rows buffer
//   push  : GuestUntilePush         (b0, space1)
// Must match BuildGuestUntilePipeline in video.cpp and GuestUntilePush in video.h.
#include "guest_untile_math.hlsli"

struct GuestUntilePush
{
    uint sourceOffset;  // bytes, the level's tiled storage in the upload chunk
    uint destOffset;    // bytes, the first row in the rows buffer
    uint blocksW;
    uint blocksH;
    uint pitchBlocks;   // the tiling pitch
    uint origin;        // the level's first block: x | y << 16
    uint rowPitch;      // bytes a row of the destination
    uint format;        // endian | log2(block bytes) << 8
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<GuestUntilePush> g_Push;
#else
ConstantBuffer<GuestUntilePush> g_Push : register(b0, space1);
#endif

RWByteAddressBuffer g_Buffers[2] : register(u0, space0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_Push.blocksW || id.y >= g_Push.blocksH)
        return;
    uint endian = g_Push.format & 3u;
    uint log2Bytes = (g_Push.format >> 8u) & 7u;
    uint from = g_Push.sourceOffset + GuestTiledOffset2D(id.x + (g_Push.origin & 0xFFFFu), id.y + (g_Push.origin >> 16u),
                                                         g_Push.pitchBlocks, log2Bytes);
    uint to = g_Push.destOffset + id.y * g_Push.rowPitch + (id.x << log2Bytes);
    // (a block's words written out one by one: the loads of a block are one tiled run)
    g_Buffers[1].Store(to, GuestSwapWord(g_Buffers[0].Load(from), endian));
    [branch] if (log2Bytes >= 3u)
        g_Buffers[1].Store(to + 4u, GuestSwapWord(g_Buffers[0].Load(from + 4u), endian));
    [branch] if (log2Bytes >= 4u)
    {
        g_Buffers[1].Store(to + 8u, GuestSwapWord(g_Buffers[0].Load(from + 8u), endian));
        g_Buffers[1].Store(to + 12u, GuestSwapWord(g_Buffers[0].Load(from + 12u), endian));
    }
}

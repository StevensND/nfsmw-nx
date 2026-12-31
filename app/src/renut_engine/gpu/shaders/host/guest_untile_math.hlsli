// Port 1187 (mf2_nx, MasaGratoR, 2026-12-26; its stream_convert_cs.glsl UntileOffset2D / UntileSwap, 2026-11-05): the
// arithmetic of guest_untile_cs.hlsl in the part of HLSL that is C++ too: tools/tests/guest_untile_test.cpp compares it
// with the CPU's TiledOffset2D (render/texture_layout.cpp) and byte swaps block by block.
#ifndef GUEST_UNTILE_MATH_HLSLI
#define GUEST_UNTILE_MATH_HLSLI

// XGAddress2DTiledOffset in bytes: TiledOffset2D (render/texture_layout.cpp), line for line.
uint GuestTiledOffset2D(uint x, uint y, uint pitchBlocks, uint log2BlockBytes)
{
    uint tilesPerRow = ((pitchBlocks + 31u) & ~31u) >> 5u;
    uint shift = log2BlockBytes + 6u;
    uint tile = (((x >> 5u) + (y >> 5u) * tilesPerRow) << shift) & 0x1FFFFFFFu;
    uint micro = (((x & 7u) + ((y << 2u) & 0x18u)) << shift) >> 6u;
    uint a = 2u * (tile + (micro & ~0xFu)) + (micro & 0xFu) + (((y >> 3u) & 1u) << shift) + ((y & 1u) << 4u);
    uint b = ((2u * ((x >> 3u) + ((y >> 2u) & 2u))) & 6u) + ((y >> 4u) & 1u);
    return ((b & 1u) << 11u) + (((a >> 6u) & 7u) << 8u) + ((b & ~1u) << 5u) + ((a & ~0x1FFu) << 3u) + (a & 0x3Fu);
}

// SwapEndian (render/format.cpp) of one word: 0 as it is, 1 8in16, 2 8in32, 3 16in32.
uint GuestSwapWord(uint v, uint endian)
{
    if (endian == 1u)
        return ((v & 0x00FF00FFu) << 8u) | ((v >> 8u) & 0x00FF00FFu);
    if (endian == 2u)
        return (v << 24u) | ((v << 8u) & 0x00FF0000u) | ((v >> 8u) & 0x0000FF00u) | (v >> 24u);
    if (endian == 3u)
        return (v << 16u) | (v >> 16u);
    return v;
}

#endif

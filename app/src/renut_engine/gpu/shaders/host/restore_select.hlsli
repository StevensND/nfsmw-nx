// Port 1263 (MPayne3-nx, maafeu, 2026-12-26; its restore_select_vs.hlsl, reworked): which of the EDRAM depth restore's
// passes (render/draw.cpp, RestoreDepthFromColorLocked) are drawn, from the stencil bytes the restore is about to write.
// In the C++ subset too: tools/tests/restore_select_test.cpp includes this file and checks every byte set's result.
//   zero_ors, zero_nands   : the OR of the stencil bytes of the texels whose 24 depth bits are 0, and the OR of their
//                            complements (both 0: no such texel)
//   other_ors, other_nands : the same of the other texels
//   code                   : the pass's kind in bits 0-3 (below), bit 4: renut_restore_stencil_by_depth is set, its two
//                            values in bits 5-12 (depth bits 0) and 13-20 (the others)
//   bit                    : the bit of kinds 3 and 4
// Kinds: 1 the depth pass that starts the stencil at 00; 2 the one that starts it at FF; 3 writes 1 where the word's bit is
// set; 4 writes 0 where it is clear; 5 the depth pass that starts the stencil at the first value; 6 writes the second
// value where the depth just written is above 0.
// One depth pass is drawn. "By depth" (5 and 6) when every texel holds the value of its kind. Otherwise the start with fewer
// passes: from 00 a bit set at no texel stays 0, from FF a bit set at every texel stays 1, every other bit gets its pass.
#ifndef RESTORE_SELECT_HLSLI
#define RESTORE_SELECT_HLSLI

bool RestoreHolds(uint ors, uint nands, uint value)
{
    return (ors == 0u && nands == 0u) || (ors == value && nands == (~value & 0xFFu));
}

bool RestorePassDrawn(uint code, uint bit, uint zero_ors, uint zero_nands, uint other_ors, uint other_nands)
{
    const uint kind = code & 15u;
    const bool by_depth = (code & 16u) != 0u && RestoreHolds(zero_ors, zero_nands, (code >> 5) & 0xFFu) &&
                          RestoreHolds(other_ors, other_nands, (code >> 13) & 0xFFu);
    if (kind >= 5u)
        return by_depth;
    if (by_depth)
        return false;
    const uint ors = zero_ors | other_ors;
    const uint nands = zero_nands | other_nands;
    const bool from_ff = countbits(nands) < countbits(ors);
    if (kind == 1u)
        return !from_ff;
    if (kind == 2u)
        return from_ff;
    if (kind == 3u)
        return !from_ff && ((ors >> bit) & 1u) != 0u;
    return from_ff && ((nands >> bit) & 1u) != 0u;
}

#endif

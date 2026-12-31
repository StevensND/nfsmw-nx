//
// Port 1308 (PES18-NX, JohnJames29, 2026-12-27): when a texture over the first 'rows' rows of an image of 'height' has every
// texel where the image has it (Deko3DRowAlias). A block-linear image lies in tiles of 16 GOBs (128 rows of texels), row after
// row of them, whatever its height; only one of 64 rows or less has lower tiles. So the first rows are a prefix of the
// memory for any two heights from 256 up. The first rule asked for the same number of tile rows, which PES 2018's 1248 and 1080
// rows (its 832-line target and 720-line frame at 1.5x) are not.
// Tested by tools/tests/row_alias_rule_test.cpp.
//
#pragma once

#include <cstdint>

namespace plume {
    constexpr bool RowAliasFits(uint32_t rows, uint32_t height, bool anyRows) {
        if (rows < 256 || rows >= height)
            return false;
        return anyRows || (rows + 127) / 128 == (height + 127) / 128;
    }
}

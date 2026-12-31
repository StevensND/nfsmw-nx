// Port 1285 (2026-12-27; the user's picture: Beautiful Katamari's ball vanishes behind a tree's leaves in the emulator).
// A fragment program that tests depth before it runs (layout(early_fragment_tests), constant 909) and the same program
// without that are often the same machine code: the difference is one byte of the DKSH's program header, a state deko3d sets
// as it binds the program. The console does as the state says. An emulator that finds a program it has translated by its code
// alone hands out the first one it met: the leaves, which write depth and discard their holes, then ran with the early test,
// so the holes wrote depth too and hid what stood behind them.
//
// Deko3DEarlyProgramMark finds the change that gives the early program code of its own: the first instruction whose stall
// count is 1 to 10 waits one cycle more. A longer stall never changes a result. No deko3d here: tools/tests/program_mark_test.py runs it on the PC.
#pragma once

#include <cstdint>
#include <cstring>

namespace plume {
    // dksh: a whole DKSH file (uam's dksh.h), only read. The offset of the 8 byte control word to write 'changed' over, or 0:
    // not a fragment program with early_fragment_tests, or nothing in it that can be changed safely.
    inline uint32_t Deko3DEarlyProgramMark(const uint8_t *dksh, uint64_t size, uint64_t &changed) {
        uint32_t head[6];
        if (size < 256)
            return 0;
        memcpy(head, dksh, sizeof(head));
        const uint64_t controlSz = head[2], codeSz = head[3], programsOff = head[4];
        if (head[0] != 0x48534B44u || head[5] != 1 || programsOff + 64 > controlSz || controlSz + codeSz > size)
            return 0;
        uint32_t type = 0, entry = 0;
        memcpy(&type, dksh + programsOff, 4);
        memcpy(&entry, dksh + programsOff + 4, 4);
        if (type != 1 || dksh[programsOff + 25] == 0)  // DkshProgramType_Fragment, frag.early_fragment_tests
            return 0;
        const uint64_t sph = controlSz + entry;  // the shader program header, 0x50 bytes, then the code
        uint32_t w0 = 0;
        if (sph + 0x50 + 32 > controlSz + codeSz)
            return 0;
        memcpy(&w0, dksh + sph, 4);
        if ((w0 & 0x1F) != 2 || ((w0 >> 10) & 0xF) != 5)  // SPH type 2 (pixel), shader type 5
            return 0;
        // The code: groups of 32 bytes, a control word (three times 21 bits: stall 4, no yield 1, ...) and three instructions.
        // Only the first two groups: a program's first instructions always run, and no data can lie there.
        for (uint64_t at = sph + 0x50; at < sph + 0x50 + 64 && at + 32 <= controlSz + codeSz; at += 32) {
            uint64_t control = 0;
            memcpy(&control, dksh + at, 8);
            if (control >> 63)
                return 0;  // not a control word (63 bits are used)
            for (uint32_t i = 0; i < 3; i++) {
                const uint32_t stall = uint32_t(control >> (21 * i)) & 0xF;
                if (stall >= 1 && stall <= 10) {  // 0: issued with the next one; 11 and up: read together with the yield bit
                    changed = control + (uint64_t(1) << (21 * i));
                    return uint32_t(at);
                }
            }
        }
        return 0;
    }
}

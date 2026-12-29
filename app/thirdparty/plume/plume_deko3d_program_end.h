// Whether a shader's code ends (28 December 2026, behind port 1759). uam lost the last block of a shader with a return behind a loop in
// main(): no EXIT, the jumps to it went to the code's start, the GPU ran for ever and the console had to be switched off. The
// compiler is mended, but a DKSH cache keeps what an older one made (a port's release, a player's card, an installer's page with the
// older uam), under the same key and the same tag. So each program is looked at as it is loaded: a cached one that never ends is made
// again, and none is given to the GPU.
//
// The same question as tools/deko3d_host_shader.py's lost_end, which looks at the host's shaders when the program is built: is there an
// EXIT, does every jump land inside the code, and none on its first instruction. No deko3d here: tools/tests/program_end_test.py
// runs it on the PC, beside that one.
#pragma once

#include <cstdint>
#include <cstring>

namespace plume {
    // dksh: a whole DKSH file (uam's dksh.h), only read. False too for one whose code does not lie inside it.
    [[gnu::cold]] inline bool Deko3DProgramEnds(const uint8_t *dksh, uint64_t size) {
        uint32_t head[6], program[5];
        if (size < sizeof(head))
            return false;
        memcpy(head, dksh, sizeof(head));
        const uint64_t controlSz = head[2], codeSz = head[3], programsOff = head[4];
        if (head[0] != 0x48534B44u || programsOff + sizeof(program) > size)
            return false;
        memcpy(program, dksh + programsOff, sizeof(program));  // type, entrypoint, registers, constants' place and size
        const uint64_t start = controlSz + program[1] + (program[0] == 5 ? 0 : 0x50);  // (a graphics stage's program header; 5: compute)
        const uint64_t end = controlSz + (program[4] ? program[3] : codeSz);
        if (end > size || start + 16 > end)
            return false;
        const int64_t words = int64_t((end - start) / 8);
        bool ends = false;
        for (int64_t i = 1; i < words; i++) {
            if ((i & 3) == 0)
                continue;  // three instructions behind each word of scheduling
            uint64_t w = 0;
            memcpy(&w, dksh + start + 8 * uint64_t(i), 8);
            const uint32_t op = uint32_t(w >> 52);
            if (op == 0xE30) {
                ends = true;
            }
            else if (op == 0xE24 || op == 0xE27 || op == 0xE29 || op == 0xE2A || op == 0xE2B) {  // BRA, PRET, SSY, PBK, PCNT
                const int64_t to = 8 * i + 8 + (int64_t((w >> 20 & 0xFFFFFF) ^ 0x800000) - 0x800000);
                if (to <= 8 || to >= 8 * words)
                    return false;
            }
        }
        return ends;
    }
}
